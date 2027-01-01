#include "task_internal.h"

#include <string.h>

// ============================================================================
// ThreadPool & submit
// ============================================================================

enum InkJobStage
{
    INK_JOB_COLD = 0,
    INK_JOB_QUEUED = 1,
    INK_JOB_RUNNING = 2,
    INK_JOB_DONE = 3,
    INK_JOB_CANCELLED_BEFORE_RUN = 4,
};

typedef struct InkThreadPool InkThreadPool;

typedef struct InkPoolJob
{
        InkThreadPool* Pool;
        void* InputSlot;
        size_t InputSize;
        size_t InputAlign;
        void (*InputDrop)(void*);
        void* ResultSlot;
        size_t ResultSize;
        size_t ResultAlign;
        void (*ResultDrop)(void*);
        void (*InvokeTrampoline)(void*, void*);
        enum InkJobStage Stage;
        size_t RefCount;
        uint8_t InputInitialized;
        uint8_t ResultInitialized;
        InkWakeRecord* WaiterWake;
        struct InkPoolJob* NextJob;
} InkPoolJob;

struct InkThreadPool
{
        InkOsLock Lock;
        InkOsCond WorkCond;    // Signaled when work is queued or pool is stopping.
        InkOsCond JobDoneCond; // Signaled when a worker finishes a job (prevents JobDestroy waking idle workers).
        InkOsThread* Threads;
        InkOsThreadId* WorkerIds;
        size_t WorkerCount;
        size_t StartedWorkers;
        size_t RefCount;
        uint8_t Stopping;
        InkPoolJob* QueueHead;
        InkPoolJob* QueueTail;
};

static bool isPoolWorkerThread(const InkThreadPool* Pool)
{
    const InkOsThreadId Self = osCurrentThreadId();
    for (size_t I = 0U; I < Pool->WorkerCount; ++I)
    {
        if (osThreadEq(Pool->WorkerIds[I], Self))
        {
            return true;
        }
    }
    return false;
}

static void poolRetain(InkThreadPool* Pool)
{
    osLockAcquire(&Pool->Lock);
    ++Pool->RefCount;
    osLockRelease(&Pool->Lock);
}

static void poolRelease(InkThreadPool* Pool)
{
    if (Pool == NULL)
    {
        return;
    }
    osLockAcquire(&Pool->Lock);
    if (Pool->RefCount == 0U)
    {
        osLockRelease(&Pool->Lock);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (Pool->RefCount == 1U && isPoolWorkerThread(Pool))
    {
        osLockRelease(&Pool->Lock);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    const size_t Left = --Pool->RefCount;
    if (Left == 0U)
    {
        Pool->Stopping = 1U;
        osCondSignalAll(&Pool->WorkCond);
    }
    osLockRelease(&Pool->Lock);
    if (Left == 0U)
    {
        for (size_t I = 0U; I < Pool->WorkerCount; ++I)
        {
            (void)osThreadJoin(Pool->Threads[I]);
        }
        free(Pool->Threads);
        free(Pool->WorkerIds);
        osCondDestroy(&Pool->JobDoneCond);
        osCondDestroy(&Pool->WorkCond);
        osLockDestroy(&Pool->Lock);
        free(Pool);
    }
}

static bool unlinkQueuedJobLocked(InkThreadPool* Pool, InkPoolJob* Job)
{
    InkPoolJob** Cur = &Pool->QueueHead;
    InkPoolJob* Prev = NULL;
    while (*Cur != NULL)
    {
        if (*Cur == Job)
        {
            *Cur = Job->NextJob;
            if (Pool->QueueTail == Job)
            {
                Pool->QueueTail = Prev;
            }
            Job->NextJob = NULL;
            --Job->RefCount;
            return true;
        }
        Prev = *Cur;
        Cur = &(*Cur)->NextJob;
    }
    return false;
}

static void poolJobFreeNow(InkPoolJob* Job)
{
    InkThreadPool* Pool = Job->Pool;
    inkOwnedSlotDropAndFree(&Job->InputSlot, Job->InputSize, Job->InputAlign, Job->InputDrop, Job->InputInitialized);
    inkOwnedSlotDropAndFree(&Job->ResultSlot, Job->ResultSize, Job->ResultAlign, Job->ResultDrop, Job->ResultInitialized);
    free(Job);
    poolRelease(Pool);
}

static void poolJobRun(InkPoolJob* Job)
{
    InkDriverRecord* Saved = inkTaskGetCurrentDriver();
    inkTaskSetCurrentDriver(NULL);
    Job->InvokeTrampoline(Job->InputSlot, Job->ResultSlot);
    inkTaskSetCurrentDriver(Saved);

    InkThreadPool* Pool = Job->Pool;
    osLockAcquire(&Pool->Lock);
    Job->InputInitialized = 0U;
    if (Job->ResultSize > 0U)
    {
        Job->ResultInitialized = 1U;
    }
    Job->Stage = INK_JOB_DONE;
    InkWakeRecord* W = Job->WaiterWake;
    if (W != NULL)
    {
        W = (InkWakeRecord*)__ink_wait_token_retain(W);
    }
    --Job->RefCount;
    osCondSignalAll(&Pool->JobDoneCond);
    osLockRelease(&Pool->Lock);

    if (W != NULL)
    {
        __ink_wait_token_notify(W);
        __ink_wait_token_release(W);
    }
}

typedef struct InkPoolWorkerStart
{
        InkThreadPool* Pool;
        size_t Index;
} InkPoolWorkerStart;

static INK_OS_THREAD_RETURN poolWorkerMain(INK_OS_THREAD_ARG Arg)
{
    InkPoolWorkerStart* Start = (InkPoolWorkerStart*)Arg;
    InkThreadPool* Pool = Start->Pool;
    const size_t Idx = Start->Index;
    free(Start);

    osLockAcquire(&Pool->Lock);
    Pool->WorkerIds[Idx] = osCurrentThreadId();
    ++Pool->StartedWorkers;
    osCondSignalAll(&Pool->JobDoneCond);
    for (;;)
    {
        while (Pool->QueueHead == NULL && !Pool->Stopping)
        {
            osCondWait(&Pool->WorkCond, &Pool->Lock);
        }
        if (Pool->QueueHead == NULL && Pool->Stopping)
        {
            osLockRelease(&Pool->Lock);
            break;
        }
        InkPoolJob* Job = Pool->QueueHead;
        Pool->QueueHead = Job->NextJob;
        if (Pool->QueueHead == NULL)
        {
            Pool->QueueTail = NULL;
        }
        Job->NextJob = NULL;
        if (Job->Stage != INK_JOB_QUEUED)
        {
            --Job->RefCount;
            osCondSignalAll(&Pool->JobDoneCond);
            continue;
        }
        Job->Stage = INK_JOB_RUNNING;
        osLockRelease(&Pool->Lock);
        poolJobRun(Job);
        osLockAcquire(&Pool->Lock);
    }
    return INK_OS_THREAD_RETVAL;
}

void* __ink_threadpool_create(size_t Workers)
{
    if (Workers == 0U)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (Workers > SIZE_MAX / sizeof(InkOsThread) || Workers > SIZE_MAX / sizeof(InkOsThreadId))
    {
        __ink_trap(INK_TRAP_CAPACITY_OVERFLOW);
    }
    InkThreadPool* Pool = (InkThreadPool*)inkRtAlloc(sizeof(InkThreadPool));
    osLockInit(&Pool->Lock);
    osCondInit(&Pool->WorkCond);
    osCondInit(&Pool->JobDoneCond);
    Pool->WorkerCount = Workers;
    Pool->RefCount = 1U;
    Pool->Threads = (InkOsThread*)inkRtAlloc(sizeof(InkOsThread) * Workers);
    Pool->WorkerIds = (InkOsThreadId*)inkRtAlloc(sizeof(InkOsThreadId) * Workers);
    for (size_t I = 0U; I < Workers; ++I)
    {
        InkPoolWorkerStart* Start = (InkPoolWorkerStart*)inkRtAlloc(sizeof(InkPoolWorkerStart));
        Start->Pool = Pool;
        Start->Index = I;
        if (osThreadCreate(&Pool->Threads[I], poolWorkerMain, Start) != 0)
        {
            free(Start);
            __ink_trap(INK_TRAP_OUT_OF_MEMORY);
        }
    }
    osLockAcquire(&Pool->Lock);
    while (Pool->StartedWorkers < Workers)
    {
        osCondWait(&Pool->JobDoneCond, &Pool->Lock);
    }
    osLockRelease(&Pool->Lock);
    return Pool;
}

void __ink_threadpool_destroy(void* PoolRaw)
{
    poolRelease((InkThreadPool*)PoolRaw);
}

static uint8_t poolJobPoll(void* FrameRaw, const InkPollContext* Ctx, void* Out)
{
    InkPoolJob* Job = (InkPoolJob*)FrameRaw;
    InkThreadPool* Pool = Job->Pool;
    InkWakeRecord* NewWake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
    InkWakeRecord* OldWake = NULL;

    osLockAcquire(&Pool->Lock);
    if (Job->Stage == INK_JOB_COLD)
    {
        if (Ctx->cancel)
        {
            Job->Stage = INK_JOB_CANCELLED_BEFORE_RUN;
            osLockRelease(&Pool->Lock);
            inkWakeRelease(&NewWake);
            return INK_POLL_CANCELLED;
        }
        Job->Stage = INK_JOB_QUEUED;
        ++Job->RefCount;
        OldWake = Job->WaiterWake;
        Job->WaiterWake = NewWake;
        NewWake = NULL;
        Job->NextJob = NULL;
        if (Pool->QueueTail == NULL)
        {
            Pool->QueueHead = Job;
            Pool->QueueTail = Job;
        }
        else
        {
            Pool->QueueTail->NextJob = Job;
            Pool->QueueTail = Job;
        }
        osCondSignalOne(&Pool->WorkCond);
        osLockRelease(&Pool->Lock);
        inkWakeRelease(&OldWake);
        return INK_POLL_PENDING;
    }

    if (Ctx->cancel)
    {
        if (Job->Stage == INK_JOB_QUEUED)
        {
            Job->Stage = INK_JOB_CANCELLED_BEFORE_RUN;
            OldWake = Job->WaiterWake;
            Job->WaiterWake = NULL;
            (void)unlinkQueuedJobLocked(Pool, Job);
            void* InputSlot = Job->InputSlot;
            const uint8_t InputInitialized = Job->InputInitialized;
            Job->InputSlot = NULL;
            Job->InputInitialized = 0U;
            osLockRelease(&Pool->Lock);
            inkWakeRelease(&NewWake);
            inkWakeRelease(&OldWake);
            inkOwnedSlotDropAndFree(&InputSlot, Job->InputSize, Job->InputAlign, Job->InputDrop, InputInitialized);
            return INK_POLL_CANCELLED;
        }
        if (Job->Stage == INK_JOB_RUNNING)
        {
            OldWake = Job->WaiterWake;
            Job->WaiterWake = NewWake;
            NewWake = NULL;
            osLockRelease(&Pool->Lock);
            inkWakeRelease(&OldWake);
            return INK_POLL_PENDING;
        }
        OldWake = Job->WaiterWake;
        Job->WaiterWake = NULL;
        osLockRelease(&Pool->Lock);
        inkWakeRelease(&NewWake);
        inkWakeRelease(&OldWake);
        return INK_POLL_CANCELLED;
    }

    if (Job->Stage == INK_JOB_DONE)
    {
        OldWake = Job->WaiterWake;
        Job->WaiterWake = NULL;
        if (Job->ResultSize > 0U && Out != NULL && Job->ResultSlot != NULL)
        {
            memcpy(Out, Job->ResultSlot, Job->ResultSize);
            Job->ResultInitialized = 0U;
        }
        osLockRelease(&Pool->Lock);
        inkWakeRelease(&NewWake);
        inkWakeRelease(&OldWake);
        return INK_POLL_READY;
    }

    OldWake = Job->WaiterWake;
    Job->WaiterWake = NewWake;
    NewWake = NULL;
    osLockRelease(&Pool->Lock);
    inkWakeRelease(&OldWake);
    return INK_POLL_PENDING;
}

static void poolJobDestroy(void* FrameRaw)
{
    InkPoolJob* Job = (InkPoolJob*)FrameRaw;
    InkThreadPool* Pool = Job->Pool;
    osLockAcquire(&Pool->Lock);
    InkWakeRecord* OldWake = Job->WaiterWake;
    Job->WaiterWake = NULL;
    if (Job->Stage == INK_JOB_QUEUED || Job->Stage == INK_JOB_CANCELLED_BEFORE_RUN)
    {
        (void)unlinkQueuedJobLocked(Pool, Job);
    }
    while (Job->RefCount > 1U)
    {
        osCondWait(&Pool->JobDoneCond, &Pool->Lock);
    }
    --Job->RefCount;
    osLockRelease(&Pool->Lock);
    inkWakeRelease(&OldWake);
    poolJobFreeNow(Job);
}

static const InkTaskDispatch PoolJobDispatch = {poolJobPoll, poolJobDestroy};

void __ink_threadpool_submit_create(void* PoolRaw, void* InputPtr, size_t InputSize, size_t InputAlign, void (*InputDrop)(void*), size_t ResultSize, size_t ResultAlign, void (*ResultDrop)(void*), void (*InvokeTrampoline)(void*, void*), void** OutFrame, const InkTaskDispatch** OutDispatch)
{
    InkThreadPool* Pool = (InkThreadPool*)PoolRaw;
    if (Pool == NULL || InvokeTrampoline == NULL || OutFrame == NULL || OutDispatch == NULL || (InputSize > 0U && InputPtr == NULL))
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    poolRetain(Pool);
    InkPoolJob* Job = (InkPoolJob*)inkRtAlloc(sizeof(InkPoolJob));
    Job->Pool = Pool;
    Job->RefCount = 1U;
    Job->InputSize = InputSize;
    Job->InputAlign = inkNormalizeAlign(InputAlign);
    Job->InputDrop = InputDrop;
    if (InputSize > 0U)
    {
        Job->InputSlot = __ink_heap_alloc(InputSize, Job->InputAlign);
        memcpy(Job->InputSlot, InputPtr, InputSize);
        Job->InputInitialized = 1U;
    }
    Job->ResultSize = ResultSize;
    Job->ResultAlign = inkNormalizeAlign(ResultAlign);
    Job->ResultDrop = ResultDrop;
    if (ResultSize > 0U)
    {
        Job->ResultSlot = __ink_heap_alloc(ResultSize, Job->ResultAlign);
    }
    Job->InvokeTrampoline = InvokeTrampoline;
    Job->Stage = INK_JOB_COLD;
    *OutFrame = Job;
    *OutDispatch = &PoolJobDispatch;
}
