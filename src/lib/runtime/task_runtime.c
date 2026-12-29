#include "ink/runtime/runtime.h"

#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define INK_THREAD_LOCAL __declspec(thread)
typedef DWORD InkOsThreadId;
typedef HANDLE InkOsThread;
typedef SRWLOCK InkOsLock;
typedef CONDITION_VARIABLE InkOsCond;

static InkOsThreadId osCurrentThreadId(void)
{
    return GetCurrentThreadId();
}

static bool osThreadEq(InkOsThreadId Left, InkOsThreadId Right)
{
    return Left == Right;
}

static void osLockInit(InkOsLock* Lock)
{
    InitializeSRWLock(Lock);
}

static void osLockDestroy(InkOsLock* Lock)
{
    (void)Lock;
}

static void osLockAcquire(InkOsLock* Lock)
{
    AcquireSRWLockExclusive(Lock);
}

static void osLockRelease(InkOsLock* Lock)
{
    ReleaseSRWLockExclusive(Lock);
}

static void osCondInit(InkOsCond* Cond)
{
    InitializeConditionVariable(Cond);
}

static void osCondDestroy(InkOsCond* Cond)
{
    (void)Cond;
}

static void osCondWait(InkOsCond* Cond, InkOsLock* Lock)
{
    SleepConditionVariableSRW(Cond, Lock, INFINITE, 0);
}

static void osCondWaitMs(InkOsCond* Cond, InkOsLock* Lock, uint64_t Millis)
{
    const DWORD Timeout = Millis > 0xFFFFFFFEULL ? 0xFFFFFFFEU : (DWORD)Millis;
    SleepConditionVariableSRW(Cond, Lock, Timeout, 0);
}

static void osCondSignalAll(InkOsCond* Cond)
{
    WakeAllConditionVariable(Cond);
}

static uint64_t osMonotonicNowNs(void)
{
    static LARGE_INTEGER Freq = {0};
    if (Freq.QuadPart == 0)
    {
        QueryPerformanceFrequency(&Freq);
    }
    LARGE_INTEGER Counter = {0};
    QueryPerformanceCounter(&Counter);
    const uint64_t Sec = (uint64_t)Counter.QuadPart / (uint64_t)Freq.QuadPart;
    const uint64_t Rem = (uint64_t)Counter.QuadPart % (uint64_t)Freq.QuadPart;
    return Sec * 1000000000ULL + (Rem * 1000000000ULL) / (uint64_t)Freq.QuadPart;
}
#else
#include <errno.h>
#include <pthread.h>
#include <time.h>
#define INK_THREAD_LOCAL _Thread_local
typedef pthread_t InkOsThreadId;
typedef pthread_t InkOsThread;
typedef pthread_mutex_t InkOsLock;
typedef pthread_cond_t InkOsCond;

static InkOsThreadId osCurrentThreadId(void)
{
    return pthread_self();
}

static bool osThreadEq(InkOsThreadId Left, InkOsThreadId Right)
{
    return pthread_equal(Left, Right) != 0;
}

static void osLockInit(InkOsLock* Lock)
{
    if (pthread_mutex_init(Lock, NULL) != 0)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
}

static void osLockDestroy(InkOsLock* Lock)
{
    pthread_mutex_destroy(Lock);
}

static void osLockAcquire(InkOsLock* Lock)
{
    pthread_mutex_lock(Lock);
}

static void osLockRelease(InkOsLock* Lock)
{
    pthread_mutex_unlock(Lock);
}

static void osCondInit(InkOsCond* Cond)
{
    pthread_condattr_t Attr;
    pthread_condattr_init(&Attr);
#if defined(CLOCK_MONOTONIC) && !defined(__APPLE__)
    pthread_condattr_setclock(&Attr, CLOCK_MONOTONIC);
#endif
    const int Rc = pthread_cond_init(Cond, &Attr);
    pthread_condattr_destroy(&Attr);
    if (Rc != 0)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
}

static void osCondDestroy(InkOsCond* Cond)
{
    pthread_cond_destroy(Cond);
}

static void osCondWait(InkOsCond* Cond, InkOsLock* Lock)
{
    pthread_cond_wait(Cond, Lock);
}

static void osCondWaitMs(InkOsCond* Cond, InkOsLock* Lock, uint64_t Millis)
{
    struct timespec Ts;
#if defined(CLOCK_MONOTONIC) && !defined(__APPLE__)
    clock_gettime(CLOCK_MONOTONIC, &Ts);
#else
    clock_gettime(CLOCK_REALTIME, &Ts);
#endif
    const uint64_t AddSec = Millis / 1000ULL;
    const uint64_t AddNs = (Millis % 1000ULL) * 1000000ULL;
    Ts.tv_sec += (time_t)AddSec;
    Ts.tv_nsec += (long)AddNs;
    if (Ts.tv_nsec >= 1000000000L)
    {
        Ts.tv_sec += 1;
        Ts.tv_nsec -= 1000000000L;
    }
    pthread_cond_timedwait(Cond, Lock, &Ts);
}

static void osCondSignalAll(InkOsCond* Cond)
{
    pthread_cond_broadcast(Cond);
}

static uint64_t osMonotonicNowNs(void)
{
    struct timespec Ts;
    clock_gettime(CLOCK_MONOTONIC, &Ts);
    return (uint64_t)Ts.tv_sec * 1000000000ULL + (uint64_t)Ts.tv_nsec;
}
#endif

static void* rtAlloc(size_t Size)
{
    void* Ptr = calloc(1U, Size == 0U ? 1U : Size);
    if (Ptr == NULL)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    return Ptr;
}

typedef struct InkLocalExecutor InkLocalExecutor;
typedef struct InkDriverRecord InkDriverRecord;
typedef struct InkTaskGroup InkTaskGroup;
typedef struct InkGroupMember InkGroupMember;

typedef struct InkWakeRecord
{
        InkLocalExecutor* Executor;
        InkDriverRecord* TargetDriver;
        InkGroupMember* TargetMember;
        uint64_t Generation;
        size_t RefCount;
        bool Closed;
        bool PendingNotify;
        bool QueuedInInbox;
        struct InkWakeRecord* NextInbox;
} InkWakeRecord;

typedef struct InkTimerNode
{
        InkLocalExecutor* Executor;
        InkWakeRecord* Wake;
        uint64_t DeadlineNs;
        bool Active;
        struct InkTimerNode* Prev;
        struct InkTimerNode* Next;
} InkTimerNode;

struct InkDriverRecord
{
        InkLocalExecutor* Executor;
        InkDriverRecord* Parent;
        InkDriverRecord* ChildSlot;
        InkWakeRecord* Wake;
        InkGroupMember* GroupMember;
        InkTaskGroup* RegisteredGroups;
        void* Frame;
        const InkTaskDispatch* Dispatch;
        uint64_t Generation;
        uint8_t Cancelling;
        uint8_t GroupsCancelRequested;
        uint8_t GroupsDrained;
        uint8_t Exited;
};

struct InkGroupMember
{
        InkTaskGroup* Group;
        InkDriverRecord Driver;
        void* Frame;
        const InkTaskDispatch* Dispatch;
        void* ResultSlot;
        size_t ResultSize;
        size_t ResultAlign;
        void (*ResultDrop)(void*);
        size_t RefCount;
        uint8_t ResultInitialized;
        uint8_t Finished;
        uint8_t Succeeded;
        uint8_t CancelRequested;
        uint8_t QueuedNextRound;
        InkWakeRecord* WaiterWake;
        struct InkGroupMember* NextInGroup;
        struct InkGroupMember* NextReady;
};

struct InkTaskGroup
{
        InkDriverRecord* Owner;
        uint64_t OwnerGeneration;
        InkGroupMember* Members;
        size_t ActiveCount;
        uint8_t Registered;
        uint8_t Closed;
        uint8_t FinishStarted;
        uint8_t CancelRequested;
        InkWakeRecord* FinishWake;
        struct InkTaskGroup* NextOnOwner;
};

struct InkLocalExecutor
{
        InkOsThreadId OwnerThread;
        InkOsLock Lock;
        InkOsCond Cond;
        uint64_t NextGeneration;
        InkDriverRecord* RootDriver;
        void* RootFrame;
        const InkTaskDispatch* RootDispatch;
        uint8_t Idle;
        uint8_t Driving;
        uint8_t HostMode;
        uint8_t RootCancelRequested;
        uint8_t RootQueuedNextRound;
        uint8_t RootReadyNow;
        InkWakeRecord* InboxHead;
        InkWakeRecord* InboxTail;
        InkTimerNode* TimerHead;
        InkGroupMember* NextRoundMembersHead;
        InkGroupMember* NextRoundMembersTail;
        InkGroupMember* ReadyMembersHead;
        InkGroupMember* ReadyMembersTail;
};

static INK_THREAD_LOCAL InkDriverRecord* CurrentDriver = NULL;

static InkWakeRecord* wakeCreate(InkLocalExecutor* Exec, InkDriverRecord* Driver, InkGroupMember* Member, uint64_t Gen)
{
    InkWakeRecord* W = (InkWakeRecord*)rtAlloc(sizeof(InkWakeRecord));
    W->Executor = Exec;
    W->TargetDriver = Driver;
    W->TargetMember = Member;
    W->Generation = Gen;
    W->RefCount = 1U;
    return W;
}

static void wakeReleaseLocked(InkWakeRecord* W)
{
    if (W == NULL)
    {
        return;
    }
    if (W->RefCount == 0U)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    --W->RefCount;
    if (W->RefCount == 0U)
    {
        free(W);
    }
}

static void wakeCloseAndRelease(InkWakeRecord* W)
{
    if (W == NULL)
    {
        return;
    }
    InkLocalExecutor* Exec = W->Executor;
    osLockAcquire(&Exec->Lock);
    W->Closed = true;
    W->TargetDriver = NULL;
    W->TargetMember = NULL;
    if (!W->QueuedInInbox)
    {
        wakeReleaseLocked(W);
    }
    else
    {
        // Inbox owns an extra ref until drained; drop owner's ref now.
        if (W->RefCount > 0U)
        {
            --W->RefCount;
        }
    }
    osLockRelease(&Exec->Lock);
}

static void enqueueMemberNextRound(InkLocalExecutor* Exec, InkGroupMember* Member)
{
    if (Member->Finished || Member->QueuedNextRound)
    {
        return;
    }
    Member->QueuedNextRound = 1U;
    Member->NextReady = NULL;
    if (Exec->NextRoundMembersTail == NULL)
    {
        Exec->NextRoundMembersHead = Member;
        Exec->NextRoundMembersTail = Member;
    }
    else
    {
        Exec->NextRoundMembersTail->NextReady = Member;
        Exec->NextRoundMembersTail = Member;
    }
}

static void scheduleRootNextRound(InkLocalExecutor* Exec)
{
    if (Exec != NULL && !Exec->Idle)
    {
        Exec->RootQueuedNextRound = 1U;
    }
}

void* __ink_wait_token_retain(void* WakeToken)
{
    InkWakeRecord* W = (InkWakeRecord*)WakeToken;
    if (W == NULL)
    {
        return NULL;
    }
    osLockAcquire(&W->Executor->Lock);
    ++W->RefCount;
    osLockRelease(&W->Executor->Lock);
    return W;
}

void __ink_wait_token_notify(void* WakeRef)
{
    InkWakeRecord* W = (InkWakeRecord*)WakeRef;
    if (W == NULL)
    {
        return;
    }
    InkLocalExecutor* Exec = W->Executor;
    osLockAcquire(&Exec->Lock);
    if (!W->Closed)
    {
        W->PendingNotify = true;
        if (!W->QueuedInInbox)
        {
            W->QueuedInInbox = true;
            ++W->RefCount;
            W->NextInbox = NULL;
            if (Exec->InboxTail == NULL)
            {
                Exec->InboxHead = W;
                Exec->InboxTail = W;
            }
            else
            {
                Exec->InboxTail->NextInbox = W;
                Exec->InboxTail = W;
            }
        }
        osCondSignalAll(&Exec->Cond);
    }
    osLockRelease(&Exec->Lock);
}

void __ink_wait_token_release(void* WakeRef)
{
    InkWakeRecord* W = (InkWakeRecord*)WakeRef;
    if (W == NULL)
    {
        return;
    }
    InkLocalExecutor* Exec = W->Executor;
    osLockAcquire(&Exec->Lock);
    wakeReleaseLocked(W);
    osLockRelease(&Exec->Lock);
}

uint64_t __ink_clock_now_ns(void)
{
    return osMonotonicNowNs();
}

void* __ink_timer_register(void* WakeToken, uint64_t StartNs, uint64_t DelayMs)
{
    InkWakeRecord* W = (InkWakeRecord*)__ink_wait_token_retain(WakeToken);
    if (W == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkLocalExecutor* Exec = W->Executor;
    uint64_t Deadline = UINT64_MAX;
    if (DelayMs <= (UINT64_MAX - StartNs) / 1000000ULL)
    {
        Deadline = StartNs + DelayMs * 1000000ULL;
    }
    InkTimerNode* Node = (InkTimerNode*)rtAlloc(sizeof(InkTimerNode));
    Node->Executor = Exec;
    Node->Wake = W;
    Node->DeadlineNs = Deadline;
    Node->Active = true;
    Node->Next = Exec->TimerHead;
    if (Exec->TimerHead != NULL)
    {
        Exec->TimerHead->Prev = Node;
    }
    Exec->TimerHead = Node;
    return Node;
}

void __ink_timer_unregister(void* TimerHandle)
{
    InkTimerNode* Node = (InkTimerNode*)TimerHandle;
    if (Node == NULL)
    {
        return;
    }
    InkLocalExecutor* Exec = Node->Executor;
    if (Node->Active)
    {
        Node->Active = false;
        if (Node->Prev != NULL)
        {
            Node->Prev->Next = Node->Next;
        }
        else if (Exec->TimerHead == Node)
        {
            Exec->TimerHead = Node->Next;
        }
        if (Node->Next != NULL)
        {
            Node->Next->Prev = Node->Prev;
        }
    }
    if (Node->Wake != NULL)
    {
        __ink_wait_token_release(Node->Wake);
        Node->Wake = NULL;
    }
    free(Node);
}

void* __ink_current_driver(void)
{
    return CurrentDriver;
}

static void memberRelease(InkGroupMember* M)
{
    if (M == NULL)
    {
        return;
    }
    if (M->RefCount == 0U)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    --M->RefCount;
    if (M->RefCount == 0U)
    {
        if (M->ResultSlot != NULL)
        {
            if (M->ResultInitialized && M->ResultDrop != NULL)
            {
                InkDriverRecord* Saved = CurrentDriver;
                CurrentDriver = NULL;
                M->ResultDrop(M->ResultSlot);
                CurrentDriver = Saved;
            }
            if (M->ResultSize > 0U)
            {
                __ink_heap_free(M->ResultSlot, M->ResultSize, M->ResultAlign == 0U ? 1U : M->ResultAlign);
            }
            M->ResultSlot = NULL;
        }
        free(M);
    }
}

static void groupCancelInternal(InkTaskGroup* Group)
{
    if (Group == NULL)
    {
        return;
    }
    Group->Closed = 1U;
    Group->CancelRequested = 1U;
    for (InkGroupMember* M = Group->Members; M != NULL; M = M->NextInGroup)
    {
        if (!M->Finished)
        {
            M->CancelRequested = 1U;
            if (Group->Owner != NULL && Group->Owner->Executor != NULL)
            {
                enqueueMemberNextRound(Group->Owner->Executor, M);
            }
        }
    }
}

static void groupUnlinkFromOwner(InkTaskGroup* Group)
{
    if (Group == NULL || !Group->Registered || Group->Owner == NULL)
    {
        return;
    }
    InkTaskGroup** Cursor = &Group->Owner->RegisteredGroups;
    while (*Cursor != NULL)
    {
        if (*Cursor == Group)
        {
            *Cursor = Group->NextOnOwner;
            break;
        }
        Cursor = &(*Cursor)->NextOnOwner;
    }
    Group->NextOnOwner = NULL;
    Group->Registered = 0U;
}

static void driveGroupMember(InkLocalExecutor* Exec, InkGroupMember* M)
{
    if (M->Finished)
    {
        return;
    }
    if (M->Driver.Wake == NULL)
    {
        M->Driver.Generation = ++Exec->NextGeneration;
        M->Driver.Wake = wakeCreate(Exec, &M->Driver, M, M->Driver.Generation);
    }
    const uint8_t Cancel = (M->CancelRequested != 0U || (M->Group != NULL && M->Group->CancelRequested != 0U)) ? 1U : 0U;
    M->Driver.Cancelling = Cancel;

    InkDriverRecord* Saved = CurrentDriver;
    CurrentDriver = &M->Driver;
    const InkPollContext Ctx = {M->Driver.Wake, &M->Driver, Cancel};
    const uint8_t Status = M->Dispatch->poll(M->Frame, &Ctx, M->ResultSlot);
    CurrentDriver = Saved;

    if (Status == INK_POLL_PENDING)
    {
        return;
    }

    // Terminal state: close wake record, destroy task frame, publish result, wake waiter & group.
    wakeCloseAndRelease(M->Driver.Wake);
    M->Driver.Wake = NULL;
    if (M->Frame != NULL && M->Dispatch != NULL && M->Dispatch->destroy != NULL)
    {
        InkDriverRecord* SavedDestroy = CurrentDriver;
        CurrentDriver = NULL;
        M->Dispatch->destroy(M->Frame);
        CurrentDriver = SavedDestroy;
    }
    M->Frame = NULL;
    M->Dispatch = NULL;
    M->Finished = 1U;
    if (Status == INK_POLL_READY)
    {
        M->Succeeded = 1U;
        if (M->ResultSize > 0U)
        {
            M->ResultInitialized = 1U;
        }
    }
    else
    {
        M->Succeeded = 0U;
    }
    if (M->WaiterWake != NULL)
    {
        __ink_wait_token_notify(M->WaiterWake);
        __ink_wait_token_release(M->WaiterWake);
        M->WaiterWake = NULL;
    }
    if (M->Group != NULL)
    {
        InkTaskGroup* G = M->Group;
        if (G->ActiveCount > 0U)
        {
            --G->ActiveCount;
        }
        if (G->ActiveCount == 0U)
        {
            if (G->FinishWake != NULL)
            {
                __ink_wait_token_notify(G->FinishWake);
                __ink_wait_token_release(G->FinishWake);
                G->FinishWake = NULL;
            }
            if (G->Owner != NULL && G->Owner->Wake != NULL)
            {
                __ink_wait_token_notify(G->Owner->Wake);
            }
            scheduleRootNextRound(Exec);
        }
    }
}

uint8_t __ink_task_poll_child(void* Owner, void* Frame, const InkTaskDispatch* Dispatch, uint8_t Cancel, void* Out)
{
    InkDriverRecord* Parent = (InkDriverRecord*)Owner;
    if (Parent == NULL || Parent != CurrentDriver || Parent->Exited || Frame == NULL || Dispatch == NULL || Cancel > 1U)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkDriverRecord* Child = Parent->ChildSlot;
    if (Child == NULL)
    {
        Child = (InkDriverRecord*)rtAlloc(sizeof(InkDriverRecord));
        Child->Executor = Parent->Executor;
        Child->Parent = Parent;
        Child->Frame = Frame;
        Child->Dispatch = Dispatch;
        Child->Generation = Parent->Executor != NULL ? ++Parent->Executor->NextGeneration : 1ULL;
        Child->Wake = Parent->Wake != NULL ? (InkWakeRecord*)__ink_wait_token_retain(Parent->Wake) : NULL;
        Parent->ChildSlot = Child;
    }
    else if (Child->Frame != Frame || Child->Dispatch != Dispatch || Child->Cancelling > Cancel)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    Child->Cancelling = Cancel;

    InkDriverRecord* Saved = CurrentDriver;
    CurrentDriver = Child;
    const InkPollContext Ctx = {Child->Wake, Child, Cancel};
    const uint8_t Status = Dispatch->poll(Frame, &Ctx, Out);
    CurrentDriver = Saved;

    if (Status != INK_POLL_PENDING)
    {
        if (Child->Wake != NULL)
        {
            __ink_wait_token_release(Child->Wake);
            Child->Wake = NULL;
        }
        Parent->ChildSlot = NULL;
        free(Child);
    }
    return Status;
}

void __ink_groups_pending(void* Owner)
{
    InkDriverRecord* Driver = (InkDriverRecord*)Owner;
    if (Driver == NULL || Driver != CurrentDriver || Driver->Exited)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
}

void __ink_groups_cancel(void* Owner)
{
    InkDriverRecord* Driver = (InkDriverRecord*)Owner;
    if (Driver == NULL || Driver != CurrentDriver || Driver->Exited)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    Driver->GroupsCancelRequested = 1U;
    for (InkTaskGroup* G = Driver->RegisteredGroups; G != NULL; G = G->NextOnOwner)
    {
        groupCancelInternal(G);
    }
}

uint8_t __ink_groups_drained(void* Owner)
{
    InkDriverRecord* Driver = (InkDriverRecord*)Owner;
    if (Driver == NULL || Driver != CurrentDriver || Driver->Exited)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (!Driver->GroupsCancelRequested)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    for (InkTaskGroup* G = Driver->RegisteredGroups; G != NULL; G = G->NextOnOwner)
    {
        if (G->ActiveCount > 0U)
        {
            return 0U;
        }
    }
    while (Driver->RegisteredGroups != NULL)
    {
        groupUnlinkFromOwner(Driver->RegisteredGroups);
    }
    Driver->GroupsDrained = 1U;
    return 1U;
}

void __ink_groups_check_exit(void* Owner)
{
    InkDriverRecord* Driver = (InkDriverRecord*)Owner;
    if (Driver == NULL || Driver != CurrentDriver || Driver->Exited)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (Driver->ChildSlot != NULL || Driver->RegisteredGroups != NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    Driver->Exited = 1U;
}

void __ink_task_destroy(void* Frame, const void* DispatchRaw)
{
    if (Frame == NULL || DispatchRaw == NULL)
    {
        return;
    }
    const InkTaskDispatch* Dispatch = (const InkTaskDispatch*)DispatchRaw;
    if (Dispatch->destroy != NULL)
    {
        InkDriverRecord* Saved = CurrentDriver;
        CurrentDriver = NULL;
        Dispatch->destroy(Frame);
        CurrentDriver = Saved;
    }
}

void* __ink_executor_create(void)
{
    InkLocalExecutor* Exec = (InkLocalExecutor*)rtAlloc(sizeof(InkLocalExecutor));
    Exec->OwnerThread = osCurrentThreadId();
    osLockInit(&Exec->Lock);
    osCondInit(&Exec->Cond);
    Exec->Idle = 1U;
    Exec->NextGeneration = 1ULL;
    return Exec;
}

static void mergeReadyBatch(InkLocalExecutor* Exec, uint64_t NowNs)
{
    // 1. Fire expired timers.
    InkTimerNode* T = Exec->TimerHead;
    while (T != NULL)
    {
        InkTimerNode* Next = T->Next;
        if (T->Active && T->DeadlineNs <= NowNs)
        {
            T->Active = false;
            if (T->Prev != NULL)
            {
                T->Prev->Next = T->Next;
            }
            else
            {
                Exec->TimerHead = T->Next;
            }
            if (T->Next != NULL)
            {
                T->Next->Prev = T->Prev;
            }
            T->Prev = NULL;
            T->Next = NULL;
            if (T->Wake != NULL)
            {
                __ink_wait_token_notify(T->Wake);
            }
        }
        T = Next;
    }

    // 2. Drain cross-thread inbox under lock.
    osLockAcquire(&Exec->Lock);
    InkWakeRecord* Inbox = Exec->InboxHead;
    Exec->InboxHead = NULL;
    Exec->InboxTail = NULL;
    while (Inbox != NULL)
    {
        InkWakeRecord* Next = Inbox->NextInbox;
        Inbox->NextInbox = NULL;
        Inbox->QueuedInInbox = false;
        const bool Active = !Inbox->Closed && Inbox->PendingNotify;
        Inbox->PendingNotify = false;
        InkDriverRecord* Drv = Inbox->TargetDriver;
        InkGroupMember* Mem = Inbox->TargetMember;
        const uint64_t Gen = Inbox->Generation;
        wakeReleaseLocked(Inbox);
        if (Active)
        {
            if (Mem != NULL && !Mem->Finished && Mem->Driver.Generation == Gen)
            {
                enqueueMemberNextRound(Exec, Mem);
            }
            else if (Drv != NULL && Drv == Exec->RootDriver && Drv->Generation == Gen)
            {
                Exec->RootQueuedNextRound = 1U;
            }
        }
        Inbox = Next;
    }
    osLockRelease(&Exec->Lock);

    // 3. Freeze current batch from NextRound queues.
    Exec->RootReadyNow = Exec->RootQueuedNextRound;
    Exec->RootQueuedNextRound = 0U;
    Exec->ReadyMembersHead = Exec->NextRoundMembersHead;
    Exec->ReadyMembersTail = Exec->NextRoundMembersTail;
    Exec->NextRoundMembersHead = NULL;
    Exec->NextRoundMembersTail = NULL;
}

static void propagateRootCancelToSubtree(InkLocalExecutor* Exec)
{
    if (!Exec->RootCancelRequested || Exec->RootDriver == NULL)
    {
        return;
    }
    Exec->RootReadyNow = 1U;
    for (InkTaskGroup* G = Exec->RootDriver->RegisteredGroups; G != NULL; G = G->NextOnOwner)
    {
        groupCancelInternal(G);
    }
}

static uint8_t executeOneBatch(InkLocalExecutor* Exec, void* OutSlot, bool* OutProgressed)
{
    const uint64_t NowNs = osMonotonicNowNs();
    mergeReadyBatch(Exec, NowNs);
    propagateRootCancelToSubtree(Exec);

    bool Progressed = false;
    // Drive ready group members first if root isn't cancelling; if root IS cancelling, drive root first so cancellation propagates cleanly.
    if (Exec->RootCancelRequested && Exec->RootReadyNow)
    {
        Exec->RootReadyNow = 0U;
        Progressed = true;
        Exec->RootDriver->Cancelling = 1U;
        InkDriverRecord* Saved = CurrentDriver;
        CurrentDriver = Exec->RootDriver;
        const InkPollContext Ctx = {Exec->RootDriver->Wake, Exec->RootDriver, 1U};
        const uint8_t Status = Exec->RootDispatch->poll(Exec->RootFrame, &Ctx, OutSlot);
        CurrentDriver = Saved;
        if (Status != INK_POLL_PENDING)
        {
            if (OutProgressed != NULL)
            {
                *OutProgressed = true;
            }
            return Status;
        }
    }

    InkGroupMember* Mem = Exec->ReadyMembersHead;
    Exec->ReadyMembersHead = NULL;
    Exec->ReadyMembersTail = NULL;
    while (Mem != NULL)
    {
        InkGroupMember* Next = Mem->NextReady;
        Mem->NextReady = NULL;
        Mem->QueuedNextRound = 0U;
        Progressed = true;
        driveGroupMember(Exec, Mem);
        Mem = Next;
    }

    if (!Exec->RootCancelRequested && Exec->RootReadyNow)
    {
        Exec->RootReadyNow = 0U;
        Progressed = true;
        InkDriverRecord* Saved = CurrentDriver;
        CurrentDriver = Exec->RootDriver;
        const InkPollContext Ctx = {Exec->RootDriver->Wake, Exec->RootDriver, 0U};
        const uint8_t Status = Exec->RootDispatch->poll(Exec->RootFrame, &Ctx, OutSlot);
        CurrentDriver = Saved;
        if (Status != INK_POLL_PENDING)
        {
            if (OutProgressed != NULL)
            {
                *OutProgressed = true;
            }
            return Status;
        }
    }

    if (OutProgressed != NULL)
    {
        *OutProgressed = Progressed;
    }
    return INK_POLL_PENDING;
}

static void finishExecutorRoot(InkLocalExecutor* Exec)
{
    if (Exec->RootDriver != NULL)
    {
        if (Exec->RootDriver->Wake != NULL)
        {
            wakeCloseAndRelease(Exec->RootDriver->Wake);
            Exec->RootDriver->Wake = NULL;
        }
        free(Exec->RootDriver);
        Exec->RootDriver = NULL;
    }
    if (Exec->RootFrame != NULL && Exec->RootDispatch != NULL && Exec->RootDispatch->destroy != NULL)
    {
        InkDriverRecord* Saved = CurrentDriver;
        CurrentDriver = NULL;
        Exec->RootDispatch->destroy(Exec->RootFrame);
        CurrentDriver = Saved;
    }
    Exec->RootFrame = NULL;
    Exec->RootDispatch = NULL;
    Exec->Idle = 1U;
    Exec->HostMode = 0U;
    Exec->RootCancelRequested = 0U;
    Exec->RootQueuedNextRound = 0U;
    Exec->RootReadyNow = 0U;
}

static void waitForEventsOrTimer(InkLocalExecutor* Exec)
{
    uint64_t Earliest = UINT64_MAX;
    for (InkTimerNode* T = Exec->TimerHead; T != NULL; T = T->Next)
    {
        if (T->Active && T->DeadlineNs < Earliest)
        {
            Earliest = T->DeadlineNs;
        }
    }
    osLockAcquire(&Exec->Lock);
    if (Exec->InboxHead == NULL)
    {
        if (Earliest == UINT64_MAX)
        {
            osCondWait(&Exec->Cond, &Exec->Lock);
        }
        else
        {
            const uint64_t Now = osMonotonicNowNs();
            if (Earliest > Now)
            {
                const uint64_t RemNs = Earliest - Now;
                const uint64_t WaitMs = (RemNs + 999999ULL) / 1000000ULL;
                osCondWaitMs(&Exec->Cond, &Exec->Lock, WaitMs == 0ULL ? 1ULL : WaitMs);
            }
        }
    }
    osLockRelease(&Exec->Lock);
}

static void validateExecutorOwner(const InkLocalExecutor* Exec)
{
    if (Exec == NULL || !osThreadEq(Exec->OwnerThread, osCurrentThreadId()))
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
}

void __ink_executor_run(void* ExecRaw, void* Frame, const void* DispatchRaw, void* Out)
{
    InkLocalExecutor* Exec = (InkLocalExecutor*)ExecRaw;
    validateExecutorOwner(Exec);
    if (!Exec->Idle || Exec->Driving || Frame == NULL || DispatchRaw == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    Exec->Idle = 0U;
    Exec->Driving = 1U;
    Exec->HostMode = 0U;
    Exec->RootCancelRequested = 0U;
    Exec->RootFrame = Frame;
    Exec->RootDispatch = (const InkTaskDispatch*)DispatchRaw;
    Exec->RootDriver = (InkDriverRecord*)rtAlloc(sizeof(InkDriverRecord));
    Exec->RootDriver->Executor = Exec;
    Exec->RootDriver->Frame = Frame;
    Exec->RootDriver->Dispatch = Exec->RootDispatch;
    Exec->RootDriver->Generation = ++Exec->NextGeneration;
    Exec->RootDriver->Wake = wakeCreate(Exec, Exec->RootDriver, NULL, Exec->RootDriver->Generation);
    Exec->RootQueuedNextRound = 1U;

    uint8_t FinalStatus = INK_POLL_PENDING;
    while (FinalStatus == INK_POLL_PENDING)
    {
        bool Progressed = false;
        FinalStatus = executeOneBatch(Exec, Out, &Progressed);
        if (FinalStatus != INK_POLL_PENDING)
        {
            break;
        }
        if (Exec->RootQueuedNextRound == 0U && Exec->NextRoundMembersHead == NULL)
        {
            waitForEventsOrTimer(Exec);
        }
    }
    finishExecutorRoot(Exec);
    Exec->Driving = 0U;
    if (FinalStatus != INK_POLL_READY)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
}

void __ink_executor_start(void* ExecRaw, void* Frame, const void* DispatchRaw)
{
    InkLocalExecutor* Exec = (InkLocalExecutor*)ExecRaw;
    validateExecutorOwner(Exec);
    if (!Exec->Idle || Exec->Driving || Frame == NULL || DispatchRaw == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    Exec->Idle = 0U;
    Exec->HostMode = 1U;
    Exec->RootCancelRequested = 0U;
    Exec->RootFrame = Frame;
    Exec->RootDispatch = (const InkTaskDispatch*)DispatchRaw;
    Exec->RootDriver = (InkDriverRecord*)rtAlloc(sizeof(InkDriverRecord));
    Exec->RootDriver->Executor = Exec;
    Exec->RootDriver->Frame = Frame;
    Exec->RootDriver->Dispatch = Exec->RootDispatch;
    Exec->RootDriver->Generation = ++Exec->NextGeneration;
    Exec->RootDriver->Wake = wakeCreate(Exec, Exec->RootDriver, NULL, Exec->RootDriver->Generation);
    Exec->RootQueuedNextRound = 1U;
}

uint8_t __ink_executor_tick(void* ExecRaw)
{
    InkLocalExecutor* Exec = (InkLocalExecutor*)ExecRaw;
    validateExecutorOwner(Exec);
    if (Exec->Idle || !Exec->HostMode || Exec->Driving)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    Exec->Driving = 1U;
    const uint8_t Status = executeOneBatch(Exec, NULL, NULL);
    if (Status != INK_POLL_PENDING)
    {
        finishExecutorRoot(Exec);
    }
    Exec->Driving = 0U;
    if (Status == INK_POLL_READY)
    {
        return INK_RUN_STATE_COMPLETED;
    }
    if (Status == INK_POLL_CANCELLED)
    {
        return INK_RUN_STATE_CANCELLED;
    }
    return INK_RUN_STATE_PENDING;
}

void __ink_executor_request_cancel(void* ExecRaw)
{
    InkLocalExecutor* Exec = (InkLocalExecutor*)ExecRaw;
    validateExecutorOwner(Exec);
    if (Exec->Idle || !Exec->HostMode || Exec->Driving)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    Exec->RootCancelRequested = 1U;
    Exec->RootQueuedNextRound = 1U;
}

void __ink_executor_destroy(void* ExecRaw)
{
    if (ExecRaw == NULL)
    {
        return;
    }
    InkLocalExecutor* Exec = (InkLocalExecutor*)ExecRaw;
    validateExecutorOwner(Exec);
    if (Exec->Driving)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (!Exec->Idle)
    {
        Exec->RootCancelRequested = 1U;
        Exec->RootQueuedNextRound = 1U;
        Exec->Driving = 1U;
        uint8_t Status = INK_POLL_PENDING;
        while (Status == INK_POLL_PENDING)
        {
            Status = executeOneBatch(Exec, NULL, NULL);
            if (Status == INK_POLL_PENDING && Exec->RootQueuedNextRound == 0U && Exec->NextRoundMembersHead == NULL)
            {
                waitForEventsOrTimer(Exec);
            }
        }
        finishExecutorRoot(Exec);
        Exec->Driving = 0U;
    }
    // Drain any remaining inbox wakes cleanly.
    osLockAcquire(&Exec->Lock);
    InkWakeRecord* W = Exec->InboxHead;
    Exec->InboxHead = NULL;
    Exec->InboxTail = NULL;
    while (W != NULL)
    {
        InkWakeRecord* Next = W->NextInbox;
        W->QueuedInInbox = false;
        wakeReleaseLocked(W);
        W = Next;
    }
    osLockRelease(&Exec->Lock);
    osCondDestroy(&Exec->Cond);
    osLockDestroy(&Exec->Lock);
    free(Exec);
}

// ============================================================================
// Built-in wait sources: yieldNow & sleep
// ============================================================================

typedef struct InkYieldFrame
{
        uint8_t Yielded;
} InkYieldFrame;

static uint8_t yieldPoll(void* FrameRaw, const InkPollContext* Ctx, void* Out)
{
    (void)Out;
    InkYieldFrame* F = (InkYieldFrame*)FrameRaw;
    if (Ctx->cancel)
    {
        return INK_POLL_CANCELLED;
    }
    if (!F->Yielded)
    {
        F->Yielded = 1U;
        InkWakeRecord* W = (InkWakeRecord*)Ctx->wake_token;
        if (W != NULL && W->Executor != NULL)
        {
            if (W->TargetMember != NULL)
            {
                enqueueMemberNextRound(W->Executor, W->TargetMember);
            }
            else
            {
                scheduleRootNextRound(W->Executor);
            }
        }
        return INK_POLL_PENDING;
    }
    return INK_POLL_READY;
}

static void yieldDestroy(void* FrameRaw)
{
    free(FrameRaw);
}

static const InkTaskDispatch YieldDispatch = {yieldPoll, yieldDestroy};

void __ink_yield_now_create(void** OutFrame, const void** OutDispatch)
{
    *OutFrame = rtAlloc(sizeof(InkYieldFrame));
    *OutDispatch = &YieldDispatch;
}

typedef struct InkSleepFrame
{
        uint64_t DelayMs;
        uint64_t StartNs;
        void* TimerHandle;
        uint8_t Started;
} InkSleepFrame;

static uint8_t sleepPoll(void* FrameRaw, const InkPollContext* Ctx, void* Out)
{
    (void)Out;
    InkSleepFrame* F = (InkSleepFrame*)FrameRaw;
    if (Ctx->cancel)
    {
        if (F->TimerHandle != NULL)
        {
            __ink_timer_unregister(F->TimerHandle);
            F->TimerHandle = NULL;
        }
        return INK_POLL_CANCELLED;
    }
    if (F->DelayMs == 0ULL)
    {
        return INK_POLL_READY;
    }
    const uint64_t Now = osMonotonicNowNs();
    if (!F->Started)
    {
        F->Started = 1U;
        F->StartNs = Now;
        F->TimerHandle = __ink_timer_register(Ctx->wake_token, Now, F->DelayMs);
        return INK_POLL_PENDING;
    }
    const uint64_t ElapsedNs = Now >= F->StartNs ? (Now - F->StartNs) : 0ULL;
    if (ElapsedNs / 1000000ULL >= F->DelayMs)
    {
        if (F->TimerHandle != NULL)
        {
            __ink_timer_unregister(F->TimerHandle);
            F->TimerHandle = NULL;
        }
        return INK_POLL_READY;
    }
    return INK_POLL_PENDING;
}

static void sleepDestroy(void* FrameRaw)
{
    InkSleepFrame* F = (InkSleepFrame*)FrameRaw;
    if (F->TimerHandle != NULL)
    {
        __ink_timer_unregister(F->TimerHandle);
        F->TimerHandle = NULL;
    }
    free(F);
}

static const InkTaskDispatch SleepDispatch = {sleepPoll, sleepDestroy};

void __ink_sleep_create(uint64_t Milliseconds, void** OutFrame, const void** OutDispatch)
{
    InkSleepFrame* F = (InkSleepFrame*)rtAlloc(sizeof(InkSleepFrame));
    F->DelayMs = Milliseconds;
    *OutFrame = F;
    *OutDispatch = &SleepDispatch;
}

// ============================================================================
// TaskGroup & JoinHandle & wait & finish
// ============================================================================

void* __ink_group_create(void)
{
    if (CurrentDriver == NULL || CurrentDriver->Exited)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkTaskGroup* G = (InkTaskGroup*)rtAlloc(sizeof(InkTaskGroup));
    G->Owner = CurrentDriver;
    G->OwnerGeneration = CurrentDriver->Generation;
    return G;
}

static void checkGroupOwner(const InkTaskGroup* G)
{
    if (G == NULL || CurrentDriver == NULL || CurrentDriver != G->Owner || CurrentDriver->Generation != G->OwnerGeneration || CurrentDriver->Exited)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
}

void* __ink_group_spawn(void* GroupRaw, void* Frame, const void* DispatchRaw, size_t ResultSize, size_t ResultAlign, void (*ResultDrop)(void*))
{
    InkTaskGroup* G = (InkTaskGroup*)GroupRaw;
    checkGroupOwner(G);
    if (G->Closed || G->CancelRequested || CurrentDriver->Cancelling || Frame == NULL || DispatchRaw == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (!G->Registered)
    {
        G->Registered = 1U;
        G->NextOnOwner = G->Owner->RegisteredGroups;
        G->Owner->RegisteredGroups = G;
    }
    InkGroupMember* M = (InkGroupMember*)rtAlloc(sizeof(InkGroupMember));
    M->Group = G;
    M->Driver.Executor = G->Owner->Executor;
    M->Driver.Parent = G->Owner;
    M->Driver.GroupMember = M;
    M->Driver.Frame = Frame;
    M->Driver.Dispatch = (const InkTaskDispatch*)DispatchRaw;
    M->Frame = Frame;
    M->Dispatch = (const InkTaskDispatch*)DispatchRaw;
    M->ResultSize = ResultSize;
    M->ResultAlign = ResultAlign == 0U ? 1U : ResultAlign;
    M->ResultDrop = ResultDrop;
    if (ResultSize > 0U)
    {
        M->ResultSlot = __ink_heap_alloc(ResultSize, M->ResultAlign);
    }
    // RefCount = 2: one held by TaskGroup, one held by returned JoinHandle.
    M->RefCount = 2U;
    M->NextInGroup = G->Members;
    G->Members = M;
    ++G->ActiveCount;
    if (G->Owner->Executor != NULL)
    {
        enqueueMemberNextRound(G->Owner->Executor, M);
    }
    return M;
}

void __ink_group_request_cancel(void* GroupRaw)
{
    InkTaskGroup* G = (InkTaskGroup*)GroupRaw;
    checkGroupOwner(G);
    groupCancelInternal(G);
}

typedef struct InkGroupFinishFrame
{
        InkTaskGroup* Group;
        uint8_t Started;
} InkGroupFinishFrame;

static uint8_t groupFinishPoll(void* FrameRaw, const InkPollContext* Ctx, void* Out)
{
    (void)Out;
    InkGroupFinishFrame* F = (InkGroupFinishFrame*)FrameRaw;
    InkTaskGroup* G = F->Group;
    if (Ctx->cancel)
    {
        if (G->FinishWake != NULL)
        {
            __ink_wait_token_release(G->FinishWake);
            G->FinishWake = NULL;
        }
        return INK_POLL_CANCELLED;
    }
    if (!F->Started)
    {
        if (G->FinishStarted)
        {
            __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
        }
        F->Started = 1U;
        G->FinishStarted = 1U;
        G->Closed = 1U;
    }
    if (G->ActiveCount == 0U)
    {
        if (G->FinishWake != NULL)
        {
            __ink_wait_token_release(G->FinishWake);
            G->FinishWake = NULL;
        }
        groupUnlinkFromOwner(G);
        return INK_POLL_READY;
    }
    if (G->FinishWake != NULL)
    {
        __ink_wait_token_release(G->FinishWake);
    }
    G->FinishWake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
    return INK_POLL_PENDING;
}

static void groupFinishDestroy(void* FrameRaw)
{
    InkGroupFinishFrame* F = (InkGroupFinishFrame*)FrameRaw;
    if (F->Group != NULL && F->Group->FinishWake != NULL && F->Started)
    {
        __ink_wait_token_release(F->Group->FinishWake);
        F->Group->FinishWake = NULL;
    }
    free(F);
}

static const InkTaskDispatch GroupFinishDispatch = {groupFinishPoll, groupFinishDestroy};

void __ink_group_finish_create(void* GroupRaw, void** OutFrame, const void** OutDispatch)
{
    InkTaskGroup* G = (InkTaskGroup*)GroupRaw;
    checkGroupOwner(G);
    InkGroupFinishFrame* F = (InkGroupFinishFrame*)rtAlloc(sizeof(InkGroupFinishFrame));
    F->Group = G;
    *OutFrame = F;
    *OutDispatch = &GroupFinishDispatch;
}

void __ink_group_destroy(void* GroupRaw)
{
    if (GroupRaw == NULL)
    {
        return;
    }
    InkTaskGroup* G = (InkTaskGroup*)GroupRaw;
    if (G->Registered || G->ActiveCount > 0U)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkGroupMember* M = G->Members;
    while (M != NULL)
    {
        InkGroupMember* Next = M->NextInGroup;
        M->Group = NULL;
        memberRelease(M);
        M = Next;
    }
    free(G);
}

void __ink_join_handle_request_cancel(void* HandleRaw)
{
    InkGroupMember* M = (InkGroupMember*)HandleRaw;
    if (M == NULL || M->Finished)
    {
        return;
    }
    M->CancelRequested = 1U;
    if (M->Driver.Executor != NULL)
    {
        enqueueMemberNextRound(M->Driver.Executor, M);
    }
}

void __ink_join_handle_destroy(void* HandleRaw)
{
    memberRelease((InkGroupMember*)HandleRaw);
}

typedef struct InkWaitHandleFrame
{
        InkGroupMember* Member;
        uint8_t Started;
} InkWaitHandleFrame;

static uint8_t waitHandlePoll(void* FrameRaw, const InkPollContext* Ctx, void* Out)
{
    InkWaitHandleFrame* F = (InkWaitHandleFrame*)FrameRaw;
    InkGroupMember* M = F->Member;
    if (Ctx->cancel)
    {
        if (!F->Started)
        {
            return INK_POLL_CANCELLED;
        }
        if (!M->Finished)
        {
            M->CancelRequested = 1U;
            if (M->Driver.Executor != NULL)
            {
                enqueueMemberNextRound(M->Driver.Executor, M);
            }
            if (M->WaiterWake != NULL)
            {
                __ink_wait_token_release(M->WaiterWake);
            }
            M->WaiterWake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
            return INK_POLL_PENDING;
        }
        return INK_POLL_CANCELLED;
    }
    F->Started = 1U;
    if (M->Finished)
    {
        if (M->Succeeded)
        {
            if (M->ResultSize > 0U && Out != NULL && M->ResultSlot != NULL)
            {
                memcpy(Out, M->ResultSlot, M->ResultSize);
                M->ResultInitialized = 0U;
            }
            return INK_POLL_READY;
        }
        return INK_POLL_CANCELLED;
    }
    if (M->WaiterWake != NULL)
    {
        __ink_wait_token_release(M->WaiterWake);
    }
    M->WaiterWake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
    return INK_POLL_PENDING;
}

static void waitHandleDestroy(void* FrameRaw)
{
    InkWaitHandleFrame* F = (InkWaitHandleFrame*)FrameRaw;
    if (F->Member != NULL)
    {
        if (F->Member->WaiterWake != NULL)
        {
            __ink_wait_token_release(F->Member->WaiterWake);
            F->Member->WaiterWake = NULL;
        }
        memberRelease(F->Member);
        F->Member = NULL;
    }
    free(F);
}

static const InkTaskDispatch WaitHandleDispatch = {waitHandlePoll, waitHandleDestroy};

void __ink_join_handle_wait_create(void* HandleRaw, void** OutFrame, const void** OutDispatch)
{
    InkWaitHandleFrame* F = (InkWaitHandleFrame*)rtAlloc(sizeof(InkWaitHandleFrame));
    F->Member = (InkGroupMember*)HandleRaw;
    *OutFrame = F;
    *OutDispatch = &WaitHandleDispatch;
}

// ============================================================================
// Timeout adapter (dual-branch business + monotonic timer)
// ============================================================================

typedef struct InkTimeoutFrame
{
        void* ChildFrame;
        const InkTaskDispatch* ChildDispatch;
        uint64_t DelayMs;
        uint64_t StartNs;
        void* TimerHandle;
        size_t ResultSize;
        size_t ResultAlign;
        void (*ResultDrop)(void*);
        void* CapturedResult;
        uint8_t ChildStarted;
        uint8_t ChildDone;
        uint8_t ChildSucceeded;
        uint8_t TimedOutWon;
        uint8_t OuterCancelling;
} InkTimeoutFrame;

static void timeoutCleanupChildAndResult(InkTimeoutFrame* F)
{
    if (F->TimerHandle != NULL)
    {
        __ink_timer_unregister(F->TimerHandle);
        F->TimerHandle = NULL;
    }
    if (F->ChildFrame != NULL && F->ChildDispatch != NULL)
    {
        __ink_task_destroy(F->ChildFrame, F->ChildDispatch);
        F->ChildFrame = NULL;
        F->ChildDispatch = NULL;
    }
    if (F->CapturedResult != NULL)
    {
        if (F->ChildSucceeded && F->ResultDrop != NULL)
        {
            InkDriverRecord* Saved = CurrentDriver;
            CurrentDriver = NULL;
            F->ResultDrop(F->CapturedResult);
            CurrentDriver = Saved;
        }
        if (F->ResultSize > 0U)
        {
            __ink_heap_free(F->CapturedResult, F->ResultSize, F->ResultAlign == 0U ? 1U : F->ResultAlign);
        }
        F->CapturedResult = NULL;
        F->ChildSucceeded = 0U;
    }
}

static uint8_t timeoutPoll(void* FrameRaw, const InkPollContext* Ctx, void* Out)
{
    InkTimeoutFrame* F = (InkTimeoutFrame*)FrameRaw;
    if (Ctx->cancel)
    {
        F->OuterCancelling = 1U;
        if (F->TimerHandle != NULL)
        {
            __ink_timer_unregister(F->TimerHandle);
            F->TimerHandle = NULL;
        }
        if (!F->ChildStarted || F->ChildDone)
        {
            timeoutCleanupChildAndResult(F);
            return INK_POLL_CANCELLED;
        }
        void* Scratch = F->ResultSize > 0U ? __ink_heap_alloc(F->ResultSize, F->ResultAlign) : NULL;
        const uint8_t S = __ink_task_poll_child(Ctx->owner, F->ChildFrame, F->ChildDispatch, 1U, Scratch);
        if (S == INK_POLL_PENDING)
        {
            if (Scratch != NULL)
            {
                __ink_heap_free(Scratch, F->ResultSize, F->ResultAlign);
            }
            return INK_POLL_PENDING;
        }
        F->ChildDone = 1U;
        if (S == INK_POLL_READY && Scratch != NULL)
        {
            if (F->ResultDrop != NULL)
            {
                InkDriverRecord* Saved = CurrentDriver;
                CurrentDriver = NULL;
                F->ResultDrop(Scratch);
                CurrentDriver = Saved;
            }
            __ink_heap_free(Scratch, F->ResultSize, F->ResultAlign);
        }
        else if (Scratch != NULL)
        {
            __ink_heap_free(Scratch, F->ResultSize, F->ResultAlign);
        }
        timeoutCleanupChildAndResult(F);
        return INK_POLL_CANCELLED;
    }

    const uint64_t Now = osMonotonicNowNs();
    if (!F->ChildStarted)
    {
        F->ChildStarted = 1U;
        F->StartNs = Now;
        if (F->ResultSize > 0U)
        {
            F->CapturedResult = __ink_heap_alloc(F->ResultSize, F->ResultAlign);
        }
    }

    if (!F->TimedOutWon && !F->ChildDone)
    {
        const uint8_t S = __ink_task_poll_child(Ctx->owner, F->ChildFrame, F->ChildDispatch, 0U, F->CapturedResult);
        if (S == INK_POLL_READY)
        {
            F->ChildDone = 1U;
            F->ChildSucceeded = 1U;
            if (F->TimerHandle != NULL)
            {
                __ink_timer_unregister(F->TimerHandle);
                F->TimerHandle = NULL;
            }
            // Deliver CapturedResult pointer into TimeoutResult.state (Out is void**).
            if (Out != NULL)
            {
                void* Token = F->CapturedResult != NULL ? F->CapturedResult : (void*)(uintptr_t)1U;
                memcpy(Out, &Token, sizeof(void*));
                F->CapturedResult = NULL;
                F->ChildSucceeded = 0U;
            }
            return INK_POLL_READY;
        }
        if (S == INK_POLL_CANCELLED)
        {
            F->ChildDone = 1U;
            timeoutCleanupChildAndResult(F);
            return INK_POLL_CANCELLED;
        }
    }

    // Check timer expiration.
    const uint64_t ElapsedNs = Now >= F->StartNs ? (Now - F->StartNs) : 0ULL;
    if (!F->TimedOutWon && (F->DelayMs == 0ULL || ElapsedNs / 1000000ULL >= F->DelayMs))
    {
        F->TimedOutWon = 1U;
        if (F->TimerHandle != NULL)
        {
            __ink_timer_unregister(F->TimerHandle);
            F->TimerHandle = NULL;
        }
    }
    else if (!F->TimedOutWon && F->TimerHandle == NULL)
    {
        F->TimerHandle = __ink_timer_register(Ctx->wake_token, F->StartNs, F->DelayMs);
    }

    if (F->TimedOutWon)
    {
        if (!F->ChildDone)
        {
            const uint8_t S = __ink_task_poll_child(Ctx->owner, F->ChildFrame, F->ChildDispatch, 1U, F->CapturedResult);
            if (S == INK_POLL_PENDING)
            {
                return INK_POLL_PENDING;
            }
            F->ChildDone = 1U;
            F->ChildSucceeded = (S == INK_POLL_READY) ? 1U : 0U;
        }
        timeoutCleanupChildAndResult(F);
        if (Out != NULL)
        {
            void* NullState = NULL;
            memcpy(Out, &NullState, sizeof(void*));
        }
        return INK_POLL_READY;
    }

    return INK_POLL_PENDING;
}

static void timeoutDestroy(void* FrameRaw)
{
    InkTimeoutFrame* F = (InkTimeoutFrame*)FrameRaw;
    timeoutCleanupChildAndResult(F);
    free(F);
}

static const InkTaskDispatch TimeoutDispatch = {timeoutPoll, timeoutDestroy};

void __ink_timeout_create(void* Frame, const void* DispatchRaw, uint64_t Milliseconds, size_t ResultSize, size_t ResultAlign, void (*ResultDrop)(void*), void** OutFrame, const void** OutDispatch)
{
    InkTimeoutFrame* F = (InkTimeoutFrame*)rtAlloc(sizeof(InkTimeoutFrame));
    F->ChildFrame = Frame;
    F->ChildDispatch = (const InkTaskDispatch*)DispatchRaw;
    F->DelayMs = Milliseconds;
    F->ResultSize = ResultSize;
    F->ResultAlign = ResultAlign == 0U ? 1U : ResultAlign;
    F->ResultDrop = ResultDrop;
    *OutFrame = F;
    *OutDispatch = &TimeoutDispatch;
}

// ============================================================================
// CompletionSource / fromCallback shared record
// ============================================================================

enum InkCompletionStage
{
    INK_COMP_WAITING = 0,
    INK_COMP_PUBLISHING = 1,
    INK_COMP_PUBLISHED = 2,
    INK_COMP_CANCELLING = 3,
    INK_COMP_STOPPED = 4,
    INK_COMP_CLOSED = 5,
};

typedef struct InkCompletionState
{
        InkOsLock Lock;
        size_t RefCount;
        enum InkCompletionStage Stage;
        void* ResultSlot;
        size_t ResultSize;
        size_t ResultAlign;
        void (*ResultDrop)(void*);
        uint8_t ResultInitialized;
        InkWakeRecord* ObserverWake;
} InkCompletionState;

void* __ink_completion_source_retain(void* StateRaw)
{
    InkCompletionState* S = (InkCompletionState*)StateRaw;
    if (S == NULL)
    {
        return NULL;
    }
    osLockAcquire(&S->Lock);
    ++S->RefCount;
    osLockRelease(&S->Lock);
    return S;
}

void __ink_completion_source_release(void* StateRaw)
{
    InkCompletionState* S = (InkCompletionState*)StateRaw;
    if (S == NULL)
    {
        return;
    }
    osLockAcquire(&S->Lock);
    const size_t Left = --S->RefCount;
    osLockRelease(&S->Lock);
    if (Left == 0U)
    {
        if (S->ObserverWake != NULL)
        {
            __ink_wait_token_release(S->ObserverWake);
            S->ObserverWake = NULL;
        }
        if (S->ResultSlot != NULL)
        {
            if (S->ResultInitialized && S->ResultDrop != NULL)
            {
                InkDriverRecord* Saved = CurrentDriver;
                CurrentDriver = NULL;
                S->ResultDrop(S->ResultSlot);
                CurrentDriver = Saved;
            }
            if (S->ResultSize > 0U)
            {
                __ink_heap_free(S->ResultSlot, S->ResultSize, S->ResultAlign);
            }
        }
        osLockDestroy(&S->Lock);
        free(S);
    }
}

uint8_t __ink_completion_source_try_acquire_publish(void* StateRaw, void** OutSlot)
{
    InkCompletionState* S = (InkCompletionState*)StateRaw;
    osLockAcquire(&S->Lock);
    if (S->Stage == INK_COMP_WAITING || S->Stage == INK_COMP_CANCELLING)
    {
        S->Stage = INK_COMP_PUBLISHING;
        if (OutSlot != NULL)
        {
            *OutSlot = S->ResultSlot;
        }
        osLockRelease(&S->Lock);
        return 1U;
    }
    osLockRelease(&S->Lock);
    return 0U;
}

void __ink_completion_source_finish_publish(void* StateRaw)
{
    InkCompletionState* S = (InkCompletionState*)StateRaw;
    osLockAcquire(&S->Lock);
    if (S->ResultSize > 0U)
    {
        S->ResultInitialized = 1U;
    }
    S->Stage = INK_COMP_PUBLISHED;
    InkWakeRecord* W = S->ObserverWake;
    if (W != NULL)
    {
        __ink_wait_token_retain(W);
    }
    osLockRelease(&S->Lock);
    if (W != NULL)
    {
        __ink_wait_token_notify(W);
        __ink_wait_token_release(W);
    }
}

void __ink_completion_source_confirm_stopped(void* StateRaw)
{
    InkCompletionState* S = (InkCompletionState*)StateRaw;
    osLockAcquire(&S->Lock);
    InkWakeRecord* W = NULL;
    if (S->Stage == INK_COMP_CANCELLING)
    {
        S->Stage = INK_COMP_STOPPED;
        W = S->ObserverWake;
        if (W != NULL)
        {
            __ink_wait_token_retain(W);
        }
    }
    osLockRelease(&S->Lock);
    if (W != NULL)
    {
        __ink_wait_token_notify(W);
        __ink_wait_token_release(W);
    }
}

typedef struct InkCallbackFrame
{
        void* StartCtx;
        void (*StartTrampoline)(void*, void*, void**, void (**)(void*), void (**)(void*));
        void (*StartDrop)(void*);
        void* CancelCtx;
        void (*CancelFn)(void*);
        void (*CancelDrop)(void*);
        InkCompletionState* Shared;
        uint8_t Started;
        uint8_t CancelInvoked;
} InkCallbackFrame;

static uint8_t callbackPoll(void* FrameRaw, const InkPollContext* Ctx, void* Out)
{
    InkCallbackFrame* F = (InkCallbackFrame*)FrameRaw;
    InkCompletionState* S = F->Shared;
    if (!F->Started)
    {
        if (Ctx->cancel)
        {
            return INK_POLL_CANCELLED;
        }
        F->Started = 1U;
        osLockAcquire(&S->Lock);
        S->ObserverWake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
        osLockRelease(&S->Lock);

        void* SrcRef = __ink_completion_source_retain(S);
        InkDriverRecord* Saved = CurrentDriver;
        CurrentDriver = NULL;
        F->StartTrampoline(F->StartCtx, SrcRef, &F->CancelCtx, &F->CancelFn, &F->CancelDrop);
        CurrentDriver = Saved;
    }

    if (Ctx->cancel)
    {
        bool NeedCancelCall = false;
        void (*CancelFnLocal)(void*) = NULL;
        void* CancelCtxLocal = NULL;

        osLockAcquire(&S->Lock);
        if (S->Stage == INK_COMP_WAITING)
        {
            S->Stage = INK_COMP_CANCELLING;
            if (!F->CancelInvoked && F->CancelFn != NULL)
            {
                F->CancelInvoked = 1U;
                NeedCancelCall = true;
                CancelFnLocal = F->CancelFn;
                CancelCtxLocal = F->CancelCtx;
            }
        }
        if (S->ObserverWake != NULL)
        {
            __ink_wait_token_release(S->ObserverWake);
        }
        S->ObserverWake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
        const enum InkCompletionStage St = S->Stage;
        osLockRelease(&S->Lock);

        if (NeedCancelCall)
        {
            InkDriverRecord* Saved = CurrentDriver;
            CurrentDriver = NULL;
            CancelFnLocal(CancelCtxLocal);
            CurrentDriver = Saved;
        }

        osLockAcquire(&S->Lock);
        const enum InkCompletionStage After = S->Stage;
        if (After == INK_COMP_PUBLISHED || After == INK_COMP_STOPPED)
        {
            S->Stage = INK_COMP_CLOSED;
            if (S->ObserverWake != NULL)
            {
                __ink_wait_token_release(S->ObserverWake);
                S->ObserverWake = NULL;
            }
            const bool DropVal = (S->ResultInitialized != 0U);
            S->ResultInitialized = 0U;
            osLockRelease(&S->Lock);
            if (DropVal && S->ResultDrop != NULL && S->ResultSlot != NULL)
            {
                InkDriverRecord* Saved = CurrentDriver;
                CurrentDriver = NULL;
                S->ResultDrop(S->ResultSlot);
                CurrentDriver = Saved;
            }
            return INK_POLL_CANCELLED;
        }
        osLockRelease(&S->Lock);
        (void)St;
        return INK_POLL_PENDING;
    }

    osLockAcquire(&S->Lock);
    if (S->Stage == INK_COMP_PUBLISHED)
    {
        S->Stage = INK_COMP_CLOSED;
        if (S->ObserverWake != NULL)
        {
            __ink_wait_token_release(S->ObserverWake);
            S->ObserverWake = NULL;
        }
        if (S->ResultSize > 0U && Out != NULL && S->ResultSlot != NULL)
        {
            memcpy(Out, S->ResultSlot, S->ResultSize);
            S->ResultInitialized = 0U;
        }
        osLockRelease(&S->Lock);
        return INK_POLL_READY;
    }
    if (S->ObserverWake != NULL)
    {
        __ink_wait_token_release(S->ObserverWake);
    }
    S->ObserverWake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
    osLockRelease(&S->Lock);
    return INK_POLL_PENDING;
}

static void callbackDestroy(void* FrameRaw)
{
    InkCallbackFrame* F = (InkCallbackFrame*)FrameRaw;
    if (F->CancelDrop != NULL && F->CancelCtx != NULL)
    {
        InkDriverRecord* Saved = CurrentDriver;
        CurrentDriver = NULL;
        F->CancelDrop(F->CancelCtx);
        CurrentDriver = Saved;
    }
    if (F->StartDrop != NULL && F->StartCtx != NULL)
    {
        InkDriverRecord* Saved = CurrentDriver;
        CurrentDriver = NULL;
        F->StartDrop(F->StartCtx);
        CurrentDriver = Saved;
    }
    if (F->Shared != NULL)
    {
        __ink_completion_source_release(F->Shared);
    }
    free(F);
}

static const InkTaskDispatch CallbackDispatch = {callbackPoll, callbackDestroy};

void __ink_callback_task_create(void* StartCtx, void (*StartTrampoline)(void*, void*, void**, void (**)(void*), void (**)(void*)), void (*StartDrop)(void*), size_t ResultSize, size_t ResultAlign, void (*ResultDrop)(void*), void** OutFrame, const void** OutDispatch)
{
    InkCompletionState* S = (InkCompletionState*)rtAlloc(sizeof(InkCompletionState));
    osLockInit(&S->Lock);
    S->RefCount = 1U;
    S->Stage = INK_COMP_WAITING;
    S->ResultSize = ResultSize;
    S->ResultAlign = ResultAlign == 0U ? 1U : ResultAlign;
    S->ResultDrop = ResultDrop;
    if (ResultSize > 0U)
    {
        S->ResultSlot = __ink_heap_alloc(ResultSize, S->ResultAlign);
    }

    InkCallbackFrame* F = (InkCallbackFrame*)rtAlloc(sizeof(InkCallbackFrame));
    F->StartCtx = StartCtx;
    F->StartTrampoline = StartTrampoline;
    F->StartDrop = StartDrop;
    F->Shared = S;
    *OutFrame = F;
    *OutDispatch = &CallbackDispatch;
}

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

static void poolJobRun(InkPoolJob* Job)
{
    InkDriverRecord* Saved = CurrentDriver;
    CurrentDriver = NULL;
    Job->InvokeTrampoline(Job->EntryFn, Job->InputSlot, Job->ResultSlot);
    CurrentDriver = Saved;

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
    osLockRelease(&Pool->Lock);
    if (W != NULL)
    {
        __ink_wait_token_notify(W);
        __ink_wait_token_release(W);
    }
}

#if defined(_WIN32)
static DWORD WINAPI poolWorkerMain(LPVOID Arg)
#else
static void* poolWorkerMain(void* Arg)
#endif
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
            osLockRelease(&Pool->Lock);
            continue;
        }
        Job->Stage = INK_JOB_RUNNING;
        osLockRelease(&Pool->Lock);
        poolJobRun(Job);
    }
#if defined(_WIN32)
    return 0;
#else
    return NULL;
#endif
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
#if defined(_WIN32)
            WaitForSingleObject(Pool->Threads[I], INFINITE);
            CloseHandle(Pool->Threads[I]);
#else
            pthread_join(Pool->Threads[I], NULL);
#endif
        }
        free(Pool->Threads);
        osCondDestroy(&Pool->Cond);
        osLockDestroy(&Pool->Lock);
        free(Pool);
    }
}

void* __ink_threadpool_create(size_t Workers)
{
    if (Workers == 0U)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkThreadPool* Pool = (InkThreadPool*)rtAlloc(sizeof(InkThreadPool));
    osLockInit(&Pool->Lock);
    osCondInit(&Pool->Cond);
    Pool->WorkerCount = Workers;
    Pool->RefCount = 1U;
    Pool->Threads = (InkOsThread*)rtAlloc(sizeof(InkOsThread) * Workers);
    for (size_t I = 0U; I < Workers; ++I)
    {
#if defined(_WIN32)
        Pool->Threads[I] = CreateThread(NULL, 0, poolWorkerMain, Pool, 0, NULL);
        if (Pool->Threads[I] == NULL)
        {
            __ink_trap(INK_TRAP_OUT_OF_MEMORY);
        }
#else
        if (pthread_create(&Pool->Threads[I], NULL, poolWorkerMain, Pool) != 0)
        {
            __ink_trap(INK_TRAP_OUT_OF_MEMORY);
        }
#endif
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
        osCondSignalAll(&Pool->Cond);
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
                break;
            }
            Prev = *Cur;
            Cur = &(*Cur)->NextJob;
        }
    }
    osLockRelease(&Pool->Lock);

    if (Job->InputSlot != NULL)
    {
        if (Job->InputInitialized && Job->InputDrop != NULL)
        {
            InkDriverRecord* Saved = CurrentDriver;
            CurrentDriver = NULL;
            Job->InputDrop(Job->InputSlot);
            CurrentDriver = Saved;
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
            InkDriverRecord* Saved = CurrentDriver;
            CurrentDriver = NULL;
            Job->ResultDrop(Job->ResultSlot);
            CurrentDriver = Saved;
        }
        if (Job->ResultSize > 0U)
        {
            __ink_heap_free(Job->ResultSlot, Job->ResultSize, Job->ResultAlign);
        }
    }
    poolRelease(Pool);
    free(Job);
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
    InkPoolJob* Job = (InkPoolJob*)rtAlloc(sizeof(InkPoolJob));
    Job->Pool = Pool;
    Job->EntryFn = EntryFn;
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

// ============================================================================
// Synchronous Generator runtime helpers for std.iter
// ============================================================================

uint8_t __ink_generator_sync_next(void* Frame, const void* DispatchRaw, void* Out)
{
    if (Frame == NULL || DispatchRaw == NULL)
    {
        return INK_GEN_EXHAUSTED;
    }
    const InkGeneratorDispatch* Dispatch = (const InkGeneratorDispatch*)DispatchRaw;
    InkDriverRecord* Saved = CurrentDriver;
    CurrentDriver = NULL;
    Dispatch->set_active(Frame, 1U);
    const uint8_t Status = Dispatch->resume(Frame, NULL, Out);
    Dispatch->set_active(Frame, 0U);
    CurrentDriver = Saved;
    return Status;
}

void __ink_generator_destroy(void* Frame, const void* DispatchRaw)
{
    if (Frame == NULL || DispatchRaw == NULL)
    {
        return;
    }
    const InkGeneratorDispatch* Dispatch = (const InkGeneratorDispatch*)DispatchRaw;
    if (Dispatch->destroy != NULL)
    {
        InkDriverRecord* Saved = CurrentDriver;
        CurrentDriver = NULL;
        Dispatch->destroy(Frame);
        CurrentDriver = Saved;
    }
}
