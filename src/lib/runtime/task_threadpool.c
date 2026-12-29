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
        void* EntryFn;
        void* InputSlot;
        size_t InputSize;
        size_t InputAlign;
        void (*InputDrop)(void*);
        void* ResultSlot;
        size_t ResultSize;
        size_t ResultAlign;
        void (*ResultDrop)(void*);
        void (*InvokeTrampoline)(void*, void*, void*);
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
        InkOsCond Cond;
        InkOsThread* Threads;
        size_t WorkerCount;
        size_t RefCount;
        uint8_t Stopping;
        InkPoolJob* QueueHead;
        InkPoolJob* QueueTail;
};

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
    const size_t Left = --Pool->RefCount;
    if (Left == 0U)
    {
        Pool->Stopping = 1U;
        osCondSignalAll(&Pool->Cond);
    }
    osLockRelease(&Pool->Lock);
    if (Left == 0U)
    {
        for (size_t I = 0U; I < Pool->WorkerCount; ++I)
        {
            osThreadJoin(Pool->Threads[I]);
        }
        free(Pool->Threads);
        osCondDestroy(&Pool->Cond);
        osLockDestroy(&Pool->Lock);
        free(Pool);
    }
}

static void poolJobFreeNow(InkPoolJob* Job)
{
    InkThreadPool* Pool = Job->Pool;
    if (Job->InputSlot != NULL)
    {
        if (Job->InputInitialized && Job->InputDrop != NULL)
        {
            InkDriverRecord* Saved = inkTaskGetCurrentDriver();
            inkTaskSetCurrentDriver(NULL);
            Job->InputDrop(Job->InputSlot);
            inkTaskSetCurrentDriver(Saved);
        }
        if (Job->InputSize > 0U)
        {
            __ink_heap_free(Job->InputSlot, Job->InputSize, Job->InputAlign);
        }
    }
    if (Job->ResultSlot != NULL)
    {
        if (Job->ResultInitialized && Job->ResultDrop != NULL)
        {
            InkDriverRecord* Saved = inkTaskGetCurrentDriver();
            inkTaskSetCurrentDriver(NULL);
            Job->ResultDrop(Job->ResultSlot);
            inkTaskSetCurrentDriver(Saved);
        }
        if (Job->ResultSize > 0U)
        {
            __ink_heap_free(Job->ResultSlot, Job->ResultSize, Job->ResultAlign);
        }
    }
    free(Job);
    poolRelease(Pool);
}

static void poolJobRun(InkPoolJob* Job)
{
    InkDriverRecord* Saved = inkTaskGetCurrentDriver();
    inkTaskSetCurrentDriver(NULL);
    Job->InvokeTrampoline(Job->EntryFn, Job->InputSlot, Job->ResultSlot);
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
        __ink_wait_token_retain(W);
    }
    const bool ShouldFree = (--Job->RefCount == 0U);
    osLockRelease(&Pool->Lock);

    if (W != NULL)
    {
        __ink_wait_token_notify(W);
        __ink_wait_token_release(W);
    }
    if (ShouldFree)
    {
        poolJobFreeNow(Job);
    }
}

static INK_OS_THREAD_RETURN poolWorkerMain(INK_OS_THREAD_ARG Arg)
{
    InkThreadPool* Pool = (InkThreadPool*)Arg;
    for (;;)
    {
        osLockAcquire(&Pool->Lock);
        while (Pool->QueueHead == NULL && !Pool->Stopping)
        {
            osCondWait(&Pool->Cond, &Pool->Lock);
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
            const bool ShouldFree = (--Job->RefCount == 0U);
            osLockRelease(&Pool->Lock);
            if (ShouldFree)
            {
                poolJobFreeNow(Job);
            }
            continue;
        }
        Job->Stage = INK_JOB_RUNNING;
        osLockRelease(&Pool->Lock);
        poolJobRun(Job);
    }
    return INK_OS_THREAD_RETVAL;
}

void* __ink_threadpool_create(size_t Workers)
{
    if (Workers == 0U)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (Workers > SIZE_MAX / sizeof(InkOsThread))
    {
        __ink_trap(INK_TRAP_CAPACITY_OVERFLOW);
    }
    InkThreadPool* Pool = (InkThreadPool*)inkRtAlloc(sizeof(InkThreadPool));
    osLockInit(&Pool->Lock);
    osCondInit(&Pool->Cond);
    Pool->WorkerCount = Workers;
    Pool->RefCount = 1U;
    Pool->Threads = (InkOsThread*)inkRtAlloc(sizeof(InkOsThread) * Workers);
    for (size_t I = 0U; I < Workers; ++I)
    {
        if (!osThreadCreate(&Pool->Threads[I], poolWorkerMain, Pool))
        {
            __ink_trap(INK_TRAP_OUT_OF_MEMORY);
        }
    }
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
    osLockAcquire(&Pool->Lock);
    if (Job->Stage == INK_JOB_COLD)
    {
        if (Ctx->cancel)
        {
            Job->Stage = INK_JOB_CANCELLED_BEFORE_RUN;
            osLockRelease(&Pool->Lock);
            return INK_POLL_CANCELLED;
        }
        Job->Stage = INK_JOB_QUEUED;
        // Queue/worker holds a second reference until it dequeues and finishes the job.
        ++Job->RefCount;
        Job->WaiterWake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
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
        osCondSignalOne(&Pool->Cond);
        osLockRelease(&Pool->Lock);
        return INK_POLL_PENDING;
    }

    if (Ctx->cancel)
    {
        if (Job->Stage == INK_JOB_QUEUED)
        {
            Job->Stage = INK_JOB_CANCELLED_BEFORE_RUN;
            if (Job->WaiterWake != NULL)
            {
                __ink_wait_token_release(Job->WaiterWake);
                Job->WaiterWake = NULL;
            }
            osLockRelease(&Pool->Lock);
            return INK_POLL_CANCELLED;
        }
        if (Job->Stage == INK_JOB_RUNNING)
        {
            if (Job->WaiterWake != NULL)
            {
                __ink_wait_token_release(Job->WaiterWake);
            }
            Job->WaiterWake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
            osLockRelease(&Pool->Lock);
            return INK_POLL_PENDING;
        }
        if (Job->WaiterWake != NULL)
        {
            __ink_wait_token_release(Job->WaiterWake);
            Job->WaiterWake = NULL;
        }
        osLockRelease(&Pool->Lock);
        return INK_POLL_CANCELLED;
    }

    if (Job->Stage == INK_JOB_DONE)
    {
        if (Job->WaiterWake != NULL)
        {
            __ink_wait_token_release(Job->WaiterWake);
            Job->WaiterWake = NULL;
        }
        if (Job->ResultSize > 0U && Out != NULL && Job->ResultSlot != NULL)
        {
            memcpy(Out, Job->ResultSlot, Job->ResultSize);
            Job->ResultInitialized = 0U;
        }
        osLockRelease(&Pool->Lock);
        return INK_POLL_READY;
    }

    if (Job->WaiterWake != NULL)
    {
        __ink_wait_token_release(Job->WaiterWake);
    }
    Job->WaiterWake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
    osLockRelease(&Pool->Lock);
    return INK_POLL_PENDING;
}

static void poolJobDestroy(void* FrameRaw)
{
    InkPoolJob* Job = (InkPoolJob*)FrameRaw;
    InkThreadPool* Pool = Job->Pool;
    // Remove from queue if still queued (never started or cancelled before run).
    osLockAcquire(&Pool->Lock);
    if (Job->WaiterWake != NULL)
    {
        __ink_wait_token_release(Job->WaiterWake);
        Job->WaiterWake = NULL;
    }
    if (Job->Stage == INK_JOB_QUEUED || Job->Stage == INK_JOB_CANCELLED_BEFORE_RUN)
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
                // Reclaim the queue's reference since we unlinked it before any worker popped it.
                --Job->RefCount;
                break;
            }
            Prev = *Cur;
            Cur = &(*Cur)->NextJob;
        }
    }
    const bool ShouldFree = (--Job->RefCount == 0U);
    osLockRelease(&Pool->Lock);

    if (ShouldFree)
    {
        poolJobFreeNow(Job);
    }
}

static const InkTaskDispatch PoolJobDispatch = {poolJobPoll, poolJobDestroy};

void __ink_threadpool_submit_create(void* PoolRaw, void* EntryFn, void* InputPtr, size_t InputSize, size_t InputAlign, void (*InputDrop)(void*), size_t ResultSize, size_t ResultAlign, void (*ResultDrop)(void*), void (*InvokeTrampoline)(void*, void*, void*), void** OutFrame, const void** OutDispatch)
{
    InkThreadPool* Pool = (InkThreadPool*)PoolRaw;
    if (Pool == NULL || EntryFn == NULL || InvokeTrampoline == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    poolRetain(Pool);
    InkPoolJob* Job = (InkPoolJob*)inkRtAlloc(sizeof(InkPoolJob));
    Job->Pool = Pool;
    Job->EntryFn = EntryFn;
    Job->RefCount = 1U;
    Job->InputSize = InputSize;
    Job->InputAlign = InputAlign == 0U ? 1U : InputAlign;
    Job->InputDrop = InputDrop;
    if (InputSize > 0U && InputPtr != NULL)
    {
        Job->InputSlot = __ink_heap_alloc(InputSize, Job->InputAlign);
        memcpy(Job->InputSlot, InputPtr, InputSize);
        Job->InputInitialized = 1U;
    }
    Job->ResultSize = ResultSize;
    Job->ResultAlign = ResultAlign == 0U ? 1U : ResultAlign;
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
