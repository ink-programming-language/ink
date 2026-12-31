#ifndef INK_LIB_RUNTIME_TASK_INTERNAL_H
#define INK_LIB_RUNTIME_TASK_INTERNAL_H

#include "os_sync.h"

#include <stdlib.h>

typedef struct InkLocalExecutor InkLocalExecutor;
typedef struct InkDriverRecord InkDriverRecord;
typedef struct InkTaskGroup InkTaskGroup;
typedef struct InkGroupMember InkGroupMember;

// One reference per wake record and one for the executor. Retained tokens may
// outlive the executor, but never keep a closed driver or frame alive.
typedef struct InkWakeQueue
{
        InkOsLock Lock;
        InkOsCond Cond;
        struct InkWakeRecord* InboxHead;
        struct InkWakeRecord* InboxTail;
        size_t RefCount;
} InkWakeQueue;

typedef struct InkWakeRecord
{
        InkWakeQueue* Queue;
        InkDriverRecord* TargetDriver;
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
        size_t HeapIndex;
        bool Active;
} InkTimerNode;

struct InkDriverRecord
{
        InkLocalExecutor* Executor;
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
        uint8_t RootQueuedNextRound;
        uint8_t RootReadyNow;
        InkTimerNode** TimerHeap;
        size_t TimerHeapCount;
        size_t TimerHeapCapacity;
        InkGroupMember* NextRoundMembersHead;
        InkGroupMember* NextRoundMembersTail;
        InkGroupMember* ReadyMembersHead;
        InkGroupMember* ReadyMembersTail;
};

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
        __ink_heap_free(*SlotPtr, Size, Align == 0U ? 1U : Align);
    }
    *SlotPtr = NULL;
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

InkWakeRecord* inkWakeCreate(InkLocalExecutor* Exec, InkDriverRecord* Driver);
void inkWakeCloseAndRelease(InkWakeRecord* W);
void inkEnqueueMemberNextRound(InkLocalExecutor* Exec, InkGroupMember* Member);
void inkScheduleRootNextRound(InkLocalExecutor* Exec);
uint8_t inkTaskPollChildSlot(InkDriverRecord* Parent, InkDriverRecord** Slot, void* Frame, const InkTaskDispatch* Dispatch, uint8_t Cancel, void* Out);

void inkPropagateDriverCancel(InkDriverRecord* Driver);
void inkGroupCancelInternal(InkTaskGroup* Group);
void inkGroupUnlinkFromOwner(InkTaskGroup* Group);
void inkDriveGroupMember(InkLocalExecutor* Exec, InkGroupMember* M);

#endif
