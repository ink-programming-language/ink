#ifndef INK_LIB_RUNTIME_TASK_INTERNAL_H
#define INK_LIB_RUNTIME_TASK_INTERNAL_H

#include "os_sync.h"

#include <stdlib.h>

typedef struct InkLocalExecutor InkLocalExecutor;
typedef struct InkMtExecutor InkMtExecutor;
typedef struct InkDriverRecord InkDriverRecord;
typedef struct InkTaskGroup InkTaskGroup;
typedef struct InkGroupMember InkGroupMember;
typedef struct InkWakeRecord InkWakeRecord;
typedef struct InkTimerNode InkTimerNode;
typedef struct InkMtNode InkMtNode;

enum InkMtRunState
{
    INK_MT_IDLE = 0,
    INK_MT_SCHEDULED = 1,
    INK_MT_RUNNING = 2,
    INK_MT_RUNNING_NOTIFIED = 3,
    INK_MT_FINISHED = 4,
};

enum InkMtNodeKind
{
    INK_MT_NODE_TASK = 0,
    INK_MT_NODE_GROUP_MEMBER = 1,
};

// Intrusive scheduling header embedded in both InkMtTask and InkGroupMember.
struct InkMtNode
{
        enum InkMtNodeKind Kind;
        enum InkMtRunState State;
        void* Owner;
        InkWakeRecord* InboxHead;
        InkWakeRecord* InboxTail;
        struct InkMtNode* NextReady;
};

// Ref-counted synchronization hub shared by wakes and either a LocalExecutor or an MtExecutor.
// Retained wake tokens may outlive the executor, but never keep a closed driver or frame alive.
typedef struct InkWakeQueue
{
        InkOsLock Lock;
        InkOsCond Cond;
        InkMtExecutor* MtExec; // Non-null while owned by an active InkMtExecutor; cleared on destroy.
        InkWakeRecord* InboxHead;
        InkWakeRecord* InboxTail;
        size_t RefCount;
} InkWakeQueue;

struct InkWakeRecord
{
        InkWakeQueue* Queue;
        InkDriverRecord* TargetDriver;
        InkMtNode* MtNode;
        uint64_t Generation;
        size_t RefCount;
        bool Closed;
        bool PendingNotify;
        bool QueuedInInbox;
        struct InkWakeRecord* NextInbox;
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
        size_t RefCount;
        uint8_t ResultInitialized;
        uint8_t ReceiverAbandoned;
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
        InkMtExecutor* MtExec;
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
    inkTaskSetCurrentDriver(NULL);
    Fn(Arg);
    inkTaskSetCurrentDriver(Saved);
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
void inkTimerHeapDeactivateAllLocked(InkTimerHeap* Heap, bool ReleaseWakesLocked);
void* inkTimerRegisterNs(void* WakeToken, uint64_t DeadlineNs);
void inkTimerUnregister(void* TimerHandle);

// Shared wake queue helpers (implemented in task_executor.c, reused by task_mt_executor.c).
InkWakeQueue* inkWakeQueueCreate(InkMtExecutor* MtExec);
void inkWakeReleaseLocked(InkWakeRecord* W);
void inkWakeQueueUnlockAndCollect(InkWakeQueue* Queue);
void inkWakeNotifyLocked(InkWakeRecord* W);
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
void inkMtWakeNotifyLocked(InkMtExecutor* MtExec, InkWakeRecord* W);
void inkMtTimerPushLocked(InkMtExecutor* MtExec, InkTimerNode* Node);
void inkMtTimerRemoveLocked(InkMtExecutor* MtExec, InkTimerNode* Node);
void inkMtScheduleNodeLocked(InkMtExecutor* MtExec, InkMtNode* Node);
void inkMtDrainNodeInboxLocked(InkMtNode* Node, bool MarkDriversReady);

// Exit service internal late-cleanup registration (runs at process exit after global destructors).
void inkExitRegisterLateCleanup(void (*Fn)(void));

#endif
