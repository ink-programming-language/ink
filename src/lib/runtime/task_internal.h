#ifndef INK_LIB_RUNTIME_TASK_INTERNAL_H
#define INK_LIB_RUNTIME_TASK_INTERNAL_H

#include "os_sync.h"

#include <stdlib.h>

typedef struct InkLocalExecutor InkLocalExecutor;
typedef struct InkMtExecutor InkMtExecutor;
typedef struct InkMtWorker InkMtWorker;
typedef struct InkDriverRecord InkDriverRecord;
typedef struct InkTaskGroup InkTaskGroup;
typedef struct InkGroupMember InkGroupMember;
typedef struct InkWakeRecord InkWakeRecord;
typedef struct InkTimerNode InkTimerNode;
typedef struct InkMtNode InkMtNode;

enum InkMtRunState
{
    INK_MT_IDLE = 0U,
    INK_MT_SCHEDULED = 1U,
    INK_MT_RUNNING = 2U,
    INK_MT_RUNNING_NOTIFIED = 3U,
    INK_MT_FINISHED = 4U,
};

enum InkMtNodeKind
{
    INK_MT_NODE_TASK = 0,
    INK_MT_NODE_GROUP_MEMBER = 1,
};

enum
{
    INK_TASK_FREELIST_MAX = 32U,
};

// Intrusive lock-free scheduling header embedded in both InkMtTask and InkGroupMember.
struct InkMtNode
{
        enum InkMtNodeKind Kind;
        InkAtomicU32 State;
        void* Owner;
        InkAtomicPtr InboxHead; // Lock-free MPSC Treiber stack of InkWakeRecord*
        struct InkMtNode* NextReady;
};

// Ref-counted synchronization hub shared by wakes and either a LocalExecutor or an MtExecutor.
// Retained wake tokens may outlive the executor, but never keep a closed driver or frame alive.
typedef struct InkWakeQueue
{
        InkOsLock Lock;
        InkOsCond Cond;
        InkMtExecutor* MtExec;       // Non-null while owned by an active InkMtExecutor; cleared on destroy.
        InkLocalExecutor* LocalExec; // Non-null while owned by an active InkLocalExecutor; cleared on destroy.
        InkWakeRecord* InboxHead;
        InkWakeRecord* InboxTail;
        InkAtomicSize RefCount;
        InkAtomicU32 Waiting;
} InkWakeQueue;

struct InkWakeRecord
{
        InkWakeQueue* Queue;
        InkDriverRecord* TargetDriver;
        InkMtNode* MtNode;
        uint64_t Generation;
        InkAtomicSize RefCount;
        InkAtomicU32 NotifyState; // bit 0 = Closed, upper bits = active notifier pin count (+2 per notifier)
        InkAtomicU32 PendingNotify;
        InkAtomicU32 QueuedInInbox;
        struct InkWakeRecord* NextInbox;
        struct InkWakeRecord* NextFree;
};

typedef struct InkTimerHeap
{
        InkTimerNode** Items;
        size_t Count;
        size_t Capacity;
} InkTimerHeap;

struct InkTimerNode
{
        InkLocalExecutor* LocalExec;
        InkWakeQueue* MtQueue; // Retained reference when registered on an InkMtExecutor.
        InkWakeRecord* Wake;
        uint64_t DeadlineNs;
        size_t HeapIndex;
        bool Active;
};

struct InkDriverRecord
{
        InkLocalExecutor* Executor;
        InkMtExecutor* MtExecutor;
        InkMtNode* MtNode;
        InkDriverRecord* Parent;
        InkDriverRecord* ChildSlot;
        InkDriverRecord* FirstChild;
        InkDriverRecord* NextSibling;
        InkWakeRecord* Wake;
        InkGroupMember* GroupMember;
        InkTaskGroup* RegisteredGroups;
        void* Frame;
        const InkTaskDispatch* Dispatch;
        uint64_t Generation;
        bool Ready;
        uint8_t Cancelling;
        uint8_t GroupsCancelRequested;
        uint8_t Exited;
        struct InkDriverRecord* NextFree;
};

struct InkGroupMember
{
        InkMtNode MtNode;
        InkWakeQueue* MtQueue; // Retained reference when spawned on InkMtExecutor so JoinHandle can outlive executor.
        InkTaskGroup* Group;
        InkDriverRecord Driver;
        void* Frame;
        const InkTaskDispatch* Dispatch;
        void* ResultSlot;
        size_t ResultSize;
        size_t ResultAlign;
        void (*ResultDrop)(void*);
        InkAtomicSize RefCount;
        InkAtomicU32 CancelRequested;
        uint8_t ResultInitialized;
        uint8_t ReceiverAbandoned;
        uint8_t Finished;
        uint8_t Succeeded;
        uint8_t QueuedNextRound;
        InkWakeRecord* WaiterWake;
        struct InkGroupMember* NextInGroup;
        struct InkGroupMember* NextReady;
};

struct InkTaskGroup
{
        InkDriverRecord* Owner;
        InkMtExecutor* MtExec;
        uint64_t OwnerGeneration;
        InkGroupMember* Members;
        size_t ActiveCount;
        uint8_t Registered;
        uint8_t Closed;
        uint8_t FinishStarted;
        InkAtomicU32 CancelRequested;
        InkWakeRecord* FinishWake;
        struct InkTaskGroup* NextOnOwner;
};

struct InkLocalExecutor
{
        InkOsThreadId OwnerThread;
        InkWakeQueue* Queue;
        uint64_t NextGeneration;
        InkDriverRecord* RootDriver;
        void* RootFrame;
        const InkTaskDispatch* RootDispatch;
        uint8_t Idle;
        uint8_t Driving;
        uint8_t HostMode;
        uint8_t RootCancelRequested;
        uint8_t RootCancelPropagated;
        uint8_t RootQueuedNextRound;
        uint8_t RootReadyNow;
        InkTimerHeap Timers;
        InkGroupMember* NextRoundMembersHead;
        InkGroupMember* NextRoundMembersTail;
        InkGroupMember* ReadyMembersHead;
        InkGroupMember* ReadyMembersTail;
        InkDriverRecord* DriverFreeList;
        size_t DriverFreeCount;
        InkWakeRecord* WakeFreeList;
        size_t WakeFreeCount;
};

static inline size_t inkNormalizeAlign(size_t Align)
{
    return Align == 0U ? 1U : Align;
}

static inline void* inkRtAlloc(size_t Size)
{
    void* Ptr = calloc(1U, Size == 0U ? 1U : Size);
    if (Ptr == NULL)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    return Ptr;
}

InkDriverRecord* inkTaskGetCurrentDriver(void);
void inkTaskSetCurrentDriver(InkDriverRecord* Driver);

static inline void inkInvokeOutsideDriver(void (*Fn)(void*), void* Arg)
{
    InkDriverRecord* Saved = inkTaskGetCurrentDriver();
    if (Saved != NULL)
    {
        inkTaskSetCurrentDriver(NULL);
        Fn(Arg);
        inkTaskSetCurrentDriver(Saved);
    }
    else
    {
        Fn(Arg);
    }
}

static inline void inkOwnedSlotDropAndFree(void** SlotPtr, size_t Size, size_t Align, void (*DropFn)(void*), uint8_t Initialized)
{
    if (*SlotPtr == NULL)
    {
        return;
    }
    if (Initialized && DropFn != NULL)
    {
        inkInvokeOutsideDriver(DropFn, *SlotPtr);
    }
    if (Size > 0U)
    {
        __ink_heap_free(*SlotPtr, Size, inkNormalizeAlign(Align));
    }
    *SlotPtr = NULL;
}

static inline void inkWakeRelease(InkWakeRecord** Slot)
{
    if (*Slot != NULL)
    {
        InkWakeRecord* W = *Slot;
        *Slot = NULL;
        __ink_wait_token_release(W);
    }
}

static inline void inkWakeReplace(InkWakeRecord** Slot, void* WakeToken)
{
    if (*Slot == (InkWakeRecord*)WakeToken)
    {
        return;
    }
    InkWakeRecord* Prev = *Slot;
    *Slot = (InkWakeRecord*)__ink_wait_token_retain(WakeToken);
    if (Prev != NULL)
    {
        __ink_wait_token_release(Prev);
    }
}

static inline void inkWakeNotifyAndRelease(InkWakeRecord** Slot)
{
    if (*Slot != NULL)
    {
        InkWakeRecord* W = *Slot;
        *Slot = NULL;
        __ink_wait_token_notify(W);
        __ink_wait_token_release(W);
    }
}

// Shared timer heap helpers (implemented in task_executor.c, reused by task_mt_executor.c).
void inkTimerHeapPush(InkTimerHeap* Heap, InkTimerNode* Node);
void inkTimerHeapRemoveAt(InkTimerHeap* Heap, size_t Index);
void inkTimerHeapDeactivateAllLocked(InkTimerHeap* Heap);
void* inkTimerRegisterNs(void* WakeToken, uint64_t DeadlineNs);
void inkTimerUpdateWake(void* TimerHandle, void* WakeToken);
void inkTimerUnregister(void* TimerHandle);

// Shared wake queue helpers (implemented in task_executor.c, reused by task_mt_executor.c).
InkWakeQueue* inkWakeQueueCreate(InkLocalExecutor* LocalExec, InkMtExecutor* MtExec);
void inkWakeQueueRetain(InkWakeQueue* Queue);
void inkWakeQueueRelease(InkWakeQueue* Queue);
InkWakeRecord* inkWakeCreate(InkLocalExecutor* Exec, InkMtExecutor* MtExec, InkDriverRecord* Driver);
void inkWakeCloseAndRelease(InkWakeRecord* W);

// Local executor helpers.
void inkEnqueueMemberNextRound(InkLocalExecutor* Exec, InkGroupMember* Member);
void inkScheduleRootNextRound(InkLocalExecutor* Exec);
uint8_t inkTaskPollChildSlot(InkDriverRecord* Parent, InkDriverRecord** Slot, void* Frame, const InkTaskDispatch* Dispatch, uint8_t Cancel, void* Out);
void inkPropagateDriverCancel(InkDriverRecord* Driver);

// TaskGroup helpers (implemented in task_group.c).
void inkGroupMemberRetain(InkGroupMember* M);
void inkGroupMemberRelease(InkGroupMember* M);
void inkGroupCancelInternal(InkTaskGroup* Group);
void inkGroupUnlinkFromOwner(InkTaskGroup* Group);
void inkDriveGroupMember(InkLocalExecutor* Exec, InkGroupMember* M);
void inkDriveMtGroupMember(InkMtExecutor* MtExec, InkGroupMember* M);

// Multi-threaded executor internal bridges (implemented in task_mt_executor.c).
InkWakeQueue* inkMtExecutorQueue(InkMtExecutor* MtExec);
uint64_t inkMtExecutorNextGeneration(InkMtExecutor* MtExec);
void inkMtWakeNotifyPinned(InkMtExecutor* MtExec, InkWakeRecord* W);
void inkMtTimerPushLocked(InkMtExecutor* MtExec, InkTimerNode* Node);
void inkMtTimerRemoveLocked(InkMtExecutor* MtExec, InkTimerNode* Node);
void inkMtScheduleNode(InkMtExecutor* MtExec, InkMtNode* Node);
void inkMtScheduleNodeLocked(InkMtExecutor* MtExec, InkMtNode* Node);
void inkMtEnqueueScheduledNode(InkMtExecutor* Exec, InkMtNode* Node);
void inkMtDrainNodeInbox(InkMtNode* Node, bool MarkDriversReady);
InkDriverRecord* inkMtWorkerAllocDriver(InkMtExecutor* MtExec);
void inkMtWorkerFreeDriver(InkMtExecutor* MtExec, InkDriverRecord* Drv);
InkWakeRecord* inkMtWorkerAllocWake(InkMtExecutor* MtExec);
bool inkMtWorkerTryRecycleWake(InkMtExecutor* MtExec, InkWakeRecord* W);

// Exit service internal late-cleanup registration (runs at process exit after global destructors).
void inkExitRegisterLateCleanup(void (*Fn)(void));

#endif
