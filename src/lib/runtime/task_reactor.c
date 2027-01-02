#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

#include "pal_internal.h"
#include "task_internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#if defined(__linux__)
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <unistd.h>
#elif !defined(_WIN32)
#include <fcntl.h>
#include <sys/event.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>
#endif

// ============================================================================
// Production O(1) OS I/O Reactor (WSAPoll on Windows, generation-tagged epoll/kqueue on POSIX)
// ============================================================================

typedef struct InkReactorEntry
{
        int64_t Sock;
        uint32_t Events;
        uint32_t Revents;
        int32_t OsErr;
        uint8_t Completed; // 0 = active, 1 = ready, 2 = cancelled
        uint8_t InPoll;
        InkAtomicSize RefCount;
        InkWakeRecord* Wake;
#if defined(_WIN32)
        size_t ActiveIndex;
#else
        struct InkReactorEntry* NextInSlot;
#endif
} InkReactorEntry;

#if !defined(_WIN32)
typedef struct InkFdSlot
{
        InkReactorEntry* Head;
        uint32_t Gen;
        uint32_t Mask;
} InkFdSlot;
#endif

typedef struct InkIoReactor
{
        InkOsLock Lock;
        InkOsCond PollDoneCond;
        InkOsThread Thread;
        bool Running;
        bool Stopping;
#if defined(_WIN32)
        InkReactorEntry** ActiveEntries;
        size_t ActiveCount;
        size_t ActiveCap;
        int64_t WakeReadSock;
        int64_t WakeWriteSock;
#elif defined(__linux__)
        InkFdSlot* FdSlots;
        size_t FdSlotsCap;
        int EpollFd;
        int WakeEventFd;
#else
        InkFdSlot* FdSlots;
        size_t FdSlotsCap;
        int KqFd;
        int WakePipe[2];
#endif
} InkIoReactor;

static InkOsLock ReactorInitLock = INK_OS_LOCK_INIT;
static bool ReactorLocksReady = false;
static bool ReactorExitRegistered = false;
static InkIoReactor Reactor;

static inline void reactorEntryRetain(InkReactorEntry* Entry)
{
    (void)inkAtomicFetchAddSizeRelaxed(&Entry->RefCount, 1U);
}

static void reactorEntryRelease(InkReactorEntry* Entry)
{
    if (Entry == NULL)
    {
        return;
    }
    const size_t Prev = inkAtomicFetchSubSizeAcqRel(&Entry->RefCount, 1U);
    if (Prev == 0U)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (Prev == 1U)
    {
        inkWakeRelease(&Entry->Wake);
        free(Entry);
    }
}

static void reactorSignalWake(void)
{
#if defined(_WIN32)
    palNetWakeLoopback(Reactor.WakeWriteSock);
#elif defined(__linux__)
    if (Reactor.WakeEventFd >= 0)
    {
        const uint64_t One = 1ULL;
        const ssize_t Ignored = write(Reactor.WakeEventFd, &One, sizeof(One));
        (void)Ignored;
    }
#else
    if (Reactor.WakePipe[1] >= 0)
    {
        const uint8_t Byte = 1U;
        const ssize_t Ignored = write(Reactor.WakePipe[1], &Byte, sizeof(Byte));
        (void)Ignored;
    }
#endif
}

static void reactorNotifyList(InkWakeRecord** Wakes, size_t Count)
{
    for (size_t I = 0U; I < Count; ++I)
    {
        if (Wakes[I] != NULL)
        {
            __ink_wait_token_notify(Wakes[I]);
            __ink_wait_token_release(Wakes[I]);
        }
    }
}

#if defined(_WIN32)
static bool winPushActiveLocked(InkReactorEntry* Entry)
{
    if (Reactor.ActiveCount == Reactor.ActiveCap)
    {
        const size_t NextCap = Reactor.ActiveCap == 0U ? 32U : Reactor.ActiveCap * 2U;
        if (NextCap < Reactor.ActiveCap || NextCap > SIZE_MAX / sizeof(InkReactorEntry*))
        {
            return false;
        }
        InkReactorEntry** Grown = (InkReactorEntry**)realloc(Reactor.ActiveEntries, NextCap * sizeof(InkReactorEntry*));
        if (Grown == NULL)
        {
            return false;
        }
        Reactor.ActiveEntries = Grown;
        Reactor.ActiveCap = NextCap;
    }
    Entry->ActiveIndex = Reactor.ActiveCount;
    Reactor.ActiveEntries[Reactor.ActiveCount++] = Entry;
    return true;
}

static bool winUnlinkActiveLocked(InkReactorEntry* Entry)
{
    const size_t Idx = Entry->ActiveIndex;
    if (Idx >= Reactor.ActiveCount || Reactor.ActiveEntries[Idx] != Entry)
    {
        return false;
    }
    const size_t Last = --Reactor.ActiveCount;
    if (Idx < Last)
    {
        InkReactorEntry* Moved = Reactor.ActiveEntries[Last];
        Reactor.ActiveEntries[Idx] = Moved;
        Moved->ActiveIndex = Idx;
    }
    Entry->ActiveIndex = SIZE_MAX;
    return true;
}

static uint32_t mapWinRevents(SHORT Revents)
{
    uint32_t Out = 0U;
    if ((Revents & POLLRDNORM) != 0)
    {
        Out |= INK_POLL_EVENT_READ;
    }
    if ((Revents & POLLWRNORM) != 0)
    {
        Out |= INK_POLL_EVENT_WRITE;
    }
    if ((Revents & POLLHUP) != 0)
    {
        Out |= INK_POLL_EVENT_READ | INK_POLL_EVENT_WRITE;
    }
    if ((Revents & (POLLERR | POLLNVAL)) != 0)
    {
        Out |= INK_POLL_EVENT_ERR;
    }
    return Out;
}

static INK_OS_THREAD_RETURN reactorWorkerMain(INK_OS_THREAD_ARG Arg)
{
    (void)Arg;
    size_t PfdsCap = 32U;
    size_t SnapCap = 32U;
    size_t NotifyCap = 32U;
    WSAPOLLFD* Pfds = (WSAPOLLFD*)malloc(PfdsCap * sizeof(WSAPOLLFD));
    InkReactorEntry** Snap = (InkReactorEntry**)malloc(SnapCap * sizeof(InkReactorEntry*));
    InkWakeRecord** ToNotify = (InkWakeRecord**)malloc(NotifyCap * sizeof(InkWakeRecord*));
    if (Pfds == NULL || Snap == NULL || ToNotify == NULL)
    {
        free(Pfds);
        free(Snap);
        free(ToNotify);
        osLockAcquire(&Reactor.Lock);
        Reactor.Running = false;
        osCondSignalAll(&Reactor.PollDoneCond);
        osLockRelease(&Reactor.Lock);
        return INK_OS_THREAD_RETVAL;
    }

    for (;;)
    {
        osLockAcquire(&Reactor.Lock);
        if (Reactor.Stopping)
        {
            osLockRelease(&Reactor.Lock);
            break;
        }
        const size_t Count = Reactor.ActiveCount;
        const size_t Needed = Count + 1U;
        if (Needed > (size_t)UINT32_MAX || Needed > SIZE_MAX / sizeof(WSAPOLLFD))
        {
            osLockRelease(&Reactor.Lock);
            __ink_time_sleep_ns(INK_NS_PER_MS);
            continue;
        }
        if (Needed > PfdsCap || Needed > SnapCap || Needed > NotifyCap)
        {
            size_t NextCap = PfdsCap;
            while (NextCap < Needed)
            {
                if (NextCap > SIZE_MAX / 2U / sizeof(WSAPOLLFD))
                {
                    NextCap = Needed;
                    break;
                }
                NextCap *= 2U;
            }
            if (Needed > PfdsCap)
            {
                WSAPOLLFD* NewPfds = (WSAPOLLFD*)realloc(Pfds, NextCap * sizeof(WSAPOLLFD));
                if (NewPfds != NULL)
                {
                    Pfds = NewPfds;
                    PfdsCap = NextCap;
                }
            }
            if (Needed > SnapCap)
            {
                InkReactorEntry** NewSnap = (InkReactorEntry**)realloc(Snap, NextCap * sizeof(InkReactorEntry*));
                if (NewSnap != NULL)
                {
                    Snap = NewSnap;
                    SnapCap = NextCap;
                }
            }
            if (Needed > NotifyCap)
            {
                InkWakeRecord** NewNotify = (InkWakeRecord**)realloc(ToNotify, NextCap * sizeof(InkWakeRecord*));
                if (NewNotify != NULL)
                {
                    ToNotify = NewNotify;
                    NotifyCap = NextCap;
                }
            }
            if (Needed > PfdsCap || Needed > SnapCap || Needed > NotifyCap)
            {
                osLockRelease(&Reactor.Lock);
                __ink_time_sleep_ns(INK_NS_PER_MS);
                continue;
            }
        }

        Pfds[0].fd = (SOCKET)Reactor.WakeReadSock;
        Pfds[0].events = POLLRDNORM;
        Pfds[0].revents = 0;

        size_t Index = 0U;
        for (size_t I = 0U; I < Count; ++I)
        {
            InkReactorEntry* E = Reactor.ActiveEntries[I];
            if (E->Completed != 0U)
            {
                continue;
            }
            reactorEntryRetain(E);
            E->InPoll = 1U;
            Snap[Index] = E;
            Pfds[Index + 1U].fd = (SOCKET)E->Sock;
            Pfds[Index + 1U].events = 0;
            if ((E->Events & INK_POLL_EVENT_READ) != 0U)
            {
                Pfds[Index + 1U].events |= POLLRDNORM;
            }
            if ((E->Events & INK_POLL_EVENT_WRITE) != 0U)
            {
                Pfds[Index + 1U].events |= POLLWRNORM;
            }
            Pfds[Index + 1U].revents = 0;
            ++Index;
        }
        osLockRelease(&Reactor.Lock);

        int32_t PollErr = 0;
        const int32_t Rc = palNetWsaPollMany(Pfds, (uint32_t)(Index + 1U), -1, &PollErr);
        bool WakeSockBroken = false;
        if (Rc > 0 && Pfds[0].revents != 0)
        {
            if ((Pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0)
            {
                WakeSockBroken = true;
            }
            if ((Pfds[0].revents & POLLRDNORM) != 0)
            {
                palNetDrainLoopback(Reactor.WakeReadSock);
            }
        }

        size_t NotifyCount = 0U;
        if (Rc < 0)
        {
            int32_t WakeErr = 0;
            WSAPOLLFD WakeOne = Pfds[0];
            WakeOne.revents = 0;
            const int32_t WakeRc = palNetWsaPollMany(&WakeOne, 1U, 0, &WakeErr);
            if (WakeRc < 0 || (WakeOne.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0)
            {
                WakeSockBroken = true;
            }
            // Probe individually so one invalid socket cannot disrupt unrelated waiters.
            for (size_t I = 0U; I < Index; ++I)
            {
                int32_t SingleErr = 0;
                WSAPOLLFD One = Pfds[I + 1U];
                One.revents = 0;
                const int32_t SingleRc = palNetWsaPollMany(&One, 1U, 0, &SingleErr);
                if (SingleRc < 0 || One.revents != 0)
                {
                    osLockAcquire(&Reactor.Lock);
                    InkReactorEntry* E = Snap[I];
                    bool DropReactorRef = false;
                    if (E->Completed == 0U)
                    {
                        E->Revents = SingleRc < 0 ? INK_POLL_EVENT_ERR : mapWinRevents(One.revents);
                        E->OsErr = SingleRc < 0 ? SingleErr : 0;
                        E->Completed = 1U;
                        DropReactorRef = winUnlinkActiveLocked(E);
                        if (E->Wake != NULL)
                        {
                            ToNotify[NotifyCount++] = E->Wake;
                            E->Wake = NULL;
                        }
                    }
                    osLockRelease(&Reactor.Lock);
                    if (DropReactorRef)
                    {
                        reactorEntryRelease(E);
                    }
                }
            }
        }
        else if (Rc > 0)
        {
            osLockAcquire(&Reactor.Lock);
            for (size_t I = 0U; I < Index; ++I)
            {
                if (Pfds[I + 1U].revents == 0)
                {
                    continue;
                }
                InkReactorEntry* E = Snap[I];
                if (E->Completed == 0U)
                {
                    E->Revents = mapWinRevents(Pfds[I + 1U].revents);
                    E->OsErr = 0;
                    E->Completed = 1U;
                    if (winUnlinkActiveLocked(E))
                    {
                        // Release reactor's own reference (Snap[I] still holds >= 1 ref until released below).
                        (void)inkAtomicFetchSubSizeAcqRel(&E->RefCount, 1U);
                    }
                    if (E->Wake != NULL)
                    {
                        ToNotify[NotifyCount++] = E->Wake;
                        E->Wake = NULL;
                    }
                }
            }
            osLockRelease(&Reactor.Lock);
        }

        if (Index > 0U)
        {
            osLockAcquire(&Reactor.Lock);
            for (size_t I = 0U; I < Index; ++I)
            {
                Snap[I]->InPoll = 0U;
            }
            osCondSignalAll(&Reactor.PollDoneCond);
            osLockRelease(&Reactor.Lock);
        }

        reactorNotifyList(ToNotify, NotifyCount);
        for (size_t I = 0U; I < Index; ++I)
        {
            reactorEntryRelease(Snap[I]);
        }
        if (WakeSockBroken)
        {
            osLockAcquire(&Reactor.Lock);
            const bool StopNow = Reactor.Stopping;
            osLockRelease(&Reactor.Lock);
            if (StopNow)
            {
                break;
            }
            // Attempt to recreate the loopback wake pair instead of spinning at 1000 Hz forever.
            int64_t NewRd = -1;
            int64_t NewWr = -1;
            if (palNetCreateLoopbackPair(&NewRd, &NewWr))
            {
                osLockAcquire(&Reactor.Lock);
                const int64_t OldRd = Reactor.WakeReadSock;
                const int64_t OldWr = Reactor.WakeWriteSock;
                Reactor.WakeReadSock = NewRd;
                Reactor.WakeWriteSock = NewWr;
                osLockRelease(&Reactor.Lock);
                palNetCloseRawNoReactor(OldRd);
                palNetCloseRawNoReactor(OldWr);
            }
            else
            {
                __ink_time_sleep_ns(INK_NS_PER_MS);
            }
        }
    }

    osLockAcquire(&Reactor.Lock);
    Reactor.Running = false;
    osCondSignalAll(&Reactor.PollDoneCond);
    osLockRelease(&Reactor.Lock);

    free(Pfds);
    free(Snap);
    free(ToNotify);
    return INK_OS_THREAD_RETVAL;
}
#else
static bool posixEnsureFdSlotLocked(int Fd)
{
    if (Fd < 0)
    {
        return false;
    }
    const size_t Need = (size_t)Fd + 1U;
    if (Need <= Reactor.FdSlotsCap)
    {
        return true;
    }
    size_t NextCap = Reactor.FdSlotsCap == 0U ? 64U : Reactor.FdSlotsCap;
    while (NextCap < Need)
    {
        if (NextCap > SIZE_MAX / 2U / sizeof(InkFdSlot))
        {
            NextCap = Need;
            break;
        }
        NextCap *= 2U;
    }
    if (NextCap > SIZE_MAX / sizeof(InkFdSlot))
    {
        return false;
    }
    InkFdSlot* Grown = (InkFdSlot*)realloc(Reactor.FdSlots, NextCap * sizeof(InkFdSlot));
    if (Grown == NULL)
    {
        return false;
    }
    memset(Grown + Reactor.FdSlotsCap, 0, (NextCap - Reactor.FdSlotsCap) * sizeof(InkFdSlot));
    Reactor.FdSlots = Grown;
    Reactor.FdSlotsCap = NextCap;
    return true;
}

static bool posixUnlinkEntryLocked(InkReactorEntry* Target)
{
    const int Fd = (int)Target->Sock;
    if (Fd < 0 || (size_t)Fd >= Reactor.FdSlotsCap)
    {
        return false;
    }
    InkReactorEntry** Cur = &Reactor.FdSlots[Fd].Head;
    while (*Cur != NULL)
    {
        if (*Cur == Target)
        {
            *Cur = Target->NextInSlot;
            Target->NextInSlot = NULL;
            return true;
        }
        Cur = &(*Cur)->NextInSlot;
    }
    return false;
}

static bool reactorPushWake(InkWakeRecord*** Wakes, size_t* Count, size_t* Cap, InkWakeRecord* W)
{
    if (*Count == *Cap)
    {
        const size_t NextCap = (*Cap == 0U) ? 128U : (*Cap <= (SIZE_MAX / 2U) / sizeof(InkWakeRecord*) ? *Cap * 2U : 0U);
        if (NextCap == 0U)
        {
            return false;
        }
        InkWakeRecord** Grown = (InkWakeRecord**)realloc(*Wakes, NextCap * sizeof(InkWakeRecord*));
        if (Grown == NULL)
        {
            return false;
        }
        *Wakes = Grown;
        *Cap = NextCap;
    }
    (*Wakes)[(*Count)++] = W;
    return true;
}

#if defined(__linux__)
static int linuxUpdateFdInterestLocked(int Fd)
{
    if (Fd < 0 || (size_t)Fd >= Reactor.FdSlotsCap)
    {
        return 0;
    }
    InkFdSlot* Slot = &Reactor.FdSlots[Fd];
    uint32_t Mask = 0U;
    for (InkReactorEntry* E = Slot->Head; E != NULL; E = E->NextInSlot)
    {
        if (E->Completed == 0U)
        {
            Mask |= E->Events;
        }
    }
    // Bump generation on every registration change so stale in-flight epoll events from closed/reused FDs are ignored.
    ++Slot->Gen;
    if (Slot->Gen == 0U)
    {
        Slot->Gen = 1U;
    }
    if (Mask == 0U)
    {
        if (Slot->Mask != 0U)
        {
            (void)epoll_ctl(Reactor.EpollFd, EPOLL_CTL_DEL, Fd, NULL);
            Slot->Mask = 0U;
        }
        return 0;
    }
    struct epoll_event Ev;
    memset(&Ev, 0, sizeof(Ev));
    Ev.data.u64 = ((uint64_t)Slot->Gen << 32U) | (uint64_t)(uint32_t)Fd;
    Ev.events = EPOLLONESHOT;
    if ((Mask & INK_POLL_EVENT_READ) != 0U)
    {
        Ev.events |= EPOLLIN;
    }
    if ((Mask & INK_POLL_EVENT_WRITE) != 0U)
    {
        Ev.events |= EPOLLOUT;
    }
    int Rc = -1;
    if (Slot->Mask != 0U)
    {
        Rc = epoll_ctl(Reactor.EpollFd, EPOLL_CTL_MOD, Fd, &Ev);
        if (Rc != 0 && errno == ENOENT)
        {
            Rc = epoll_ctl(Reactor.EpollFd, EPOLL_CTL_ADD, Fd, &Ev);
        }
    }
    else
    {
        Rc = epoll_ctl(Reactor.EpollFd, EPOLL_CTL_ADD, Fd, &Ev);
        if (Rc != 0 && errno == EEXIST)
        {
            Rc = epoll_ctl(Reactor.EpollFd, EPOLL_CTL_MOD, Fd, &Ev);
        }
    }
    if (Rc == 0)
    {
        Slot->Mask = Mask;
        return 0;
    }
    Slot->Mask = 0U;
    return errno != 0 ? errno : EINVAL;
}

static INK_OS_THREAD_RETURN reactorWorkerMain(INK_OS_THREAD_ARG Arg)
{
    (void)Arg;
    struct epoll_event Events[64];
    InkWakeRecord** ToNotify = NULL;
    size_t NotifyCap = 0U;
    for (;;)
    {
        const int Ready = epoll_wait(Reactor.EpollFd, Events, 64, -1);
        if (Ready < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            break;
        }
        size_t NotifyCount = 0U;
        bool ShouldStop = false;

        osLockAcquire(&Reactor.Lock);
        for (int I = 0; I < Ready; ++I)
        {
            const uint64_t Tag = Events[I].data.u64;
            if (Tag == UINT64_MAX)
            {
                uint64_t Drain = 0ULL;
                while (read(Reactor.WakeEventFd, &Drain, sizeof(Drain)) > 0)
                {
                }
                continue;
            }
            const int Fd = (int)(uint32_t)(Tag & 0xFFFFFFFFULL);
            const uint32_t EventGen = (uint32_t)(Tag >> 32U);
            if (Fd < 0 || (size_t)Fd >= Reactor.FdSlotsCap)
            {
                continue;
            }
            InkFdSlot* Slot = &Reactor.FdSlots[Fd];
            // Reject stale ABA events from a previously closed/reused FD.
            if (Slot->Gen != EventGen)
            {
                continue;
            }
            const uint32_t Ev = Events[I].events;
            uint32_t Mapped = 0U;
            if ((Ev & (EPOLLIN | EPOLLRDHUP)) != 0U)
            {
                Mapped |= INK_POLL_EVENT_READ;
            }
            if ((Ev & EPOLLOUT) != 0U)
            {
                Mapped |= INK_POLL_EVENT_WRITE;
            }
            if ((Ev & EPOLLHUP) != 0U)
            {
                Mapped |= INK_POLL_EVENT_READ | INK_POLL_EVENT_WRITE;
            }
            if ((Ev & EPOLLERR) != 0U)
            {
                Mapped |= INK_POLL_EVENT_ERR;
            }

            InkReactorEntry** Cur = &Slot->Head;
            bool SlotStale = false;
            while (*Cur != NULL)
            {
                InkReactorEntry* E = *Cur;
                if (E->Completed == 0U && ((Mapped & (E->Events | INK_POLL_EVENT_ERR)) != 0U))
                {
                    *Cur = E->NextInSlot;
                    E->NextInSlot = NULL;
                    E->Revents = Mapped;
                    E->OsErr = 0;
                    E->Completed = 1U;
                    InkWakeRecord* W = E->Wake;
                    E->Wake = NULL;
                    reactorEntryRelease(E);
                    if (W != NULL && !reactorPushWake(&ToNotify, &NotifyCount, &NotifyCap, W))
                    {
                        osLockRelease(&Reactor.Lock);
                        reactorNotifyList(ToNotify, NotifyCount);
                        NotifyCount = 0U;
                        __ink_wait_token_notify(W);
                        __ink_wait_token_release(W);
                        osLockAcquire(&Reactor.Lock);
                        Slot = (size_t)Fd < Reactor.FdSlotsCap ? &Reactor.FdSlots[Fd] : NULL;
                        if (Slot == NULL || Slot->Gen != EventGen)
                        {
                            SlotStale = true;
                            break;
                        }
                        Cur = &Slot->Head;
                    }
                    continue;
                }
                Cur = &(*Cur)->NextInSlot;
            }
            if (!SlotStale)
            {
                (void)linuxUpdateFdInterestLocked(Fd);
            }
        }
        ShouldStop = Reactor.Stopping;
        osLockRelease(&Reactor.Lock);

        reactorNotifyList(ToNotify, NotifyCount);
        if (ShouldStop)
        {
            break;
        }
    }
    osLockAcquire(&Reactor.Lock);
    Reactor.Running = false;
    osLockRelease(&Reactor.Lock);
    free(ToNotify);
    return INK_OS_THREAD_RETVAL;
}
#else
static int bsdUpdateFdInterestLocked(int Fd)
{
    if (Fd < 0 || (size_t)Fd >= Reactor.FdSlotsCap)
    {
        return 0;
    }
    InkFdSlot* Slot = &Reactor.FdSlots[Fd];
    uint32_t Mask = 0U;
    for (InkReactorEntry* E = Slot->Head; E != NULL; E = E->NextInSlot)
    {
        if (E->Completed == 0U)
        {
            Mask |= E->Events;
        }
    }
    ++Slot->Gen;
    if (Slot->Gen == 0U)
    {
        Slot->Gen = 1U;
    }
    void* GenPtr = (void*)(uintptr_t)Slot->Gen;
    const uint32_t PrevMask = Slot->Mask;
    uint32_t AppliedMask = 0U;
    bool AddedNewRead = false;
    int Err = 0;

    if ((Mask & INK_POLL_EVENT_READ) != 0U)
    {
        struct kevent Ev;
        EV_SET(&Ev, (uintptr_t)Fd, EVFILT_READ, EV_ADD | EV_ONESHOT, 0, 0, GenPtr);
        if (kevent(Reactor.KqFd, &Ev, 1, NULL, 0, NULL) < 0)
        {
            Err = errno != 0 ? errno : EINVAL;
        }
        else
        {
            AppliedMask |= INK_POLL_EVENT_READ;
            AddedNewRead = ((PrevMask & INK_POLL_EVENT_READ) == 0U);
        }
    }
    else if ((PrevMask & INK_POLL_EVENT_READ) != 0U)
    {
        struct kevent Ev;
        EV_SET(&Ev, (uintptr_t)Fd, EVFILT_READ, EV_DELETE, 0, 0, NULL);
        (void)kevent(Reactor.KqFd, &Ev, 1, NULL, 0, NULL);
    }

    if (Err == 0 && (Mask & INK_POLL_EVENT_WRITE) != 0U)
    {
        struct kevent Ev;
        EV_SET(&Ev, (uintptr_t)Fd, EVFILT_WRITE, EV_ADD | EV_ONESHOT, 0, 0, GenPtr);
        if (kevent(Reactor.KqFd, &Ev, 1, NULL, 0, NULL) < 0)
        {
            Err = errno != 0 ? errno : EINVAL;
            // Only roll back EVFILT_READ if this call newly added it; preserve pre-existing READ waiters.
            if (AddedNewRead)
            {
                struct kevent Rollback;
                EV_SET(&Rollback, (uintptr_t)Fd, EVFILT_READ, EV_DELETE, 0, 0, NULL);
                (void)kevent(Reactor.KqFd, &Rollback, 1, NULL, 0, NULL);
                AppliedMask &= ~INK_POLL_EVENT_READ;
            }
        }
        else
        {
            AppliedMask |= INK_POLL_EVENT_WRITE;
        }
    }
    else if ((PrevMask & INK_POLL_EVENT_WRITE) != 0U)
    {
        struct kevent Ev;
        EV_SET(&Ev, (uintptr_t)Fd, EVFILT_WRITE, EV_DELETE, 0, 0, NULL);
        (void)kevent(Reactor.KqFd, &Ev, 1, NULL, 0, NULL);
    }

    Slot->Mask = AppliedMask;
    return Mask == 0U ? 0 : Err;
}

static INK_OS_THREAD_RETURN reactorWorkerMain(INK_OS_THREAD_ARG Arg)
{
    (void)Arg;
    struct kevent Events[64];
    int DirtyFds[64];
    InkWakeRecord** ToNotify = NULL;
    size_t NotifyCap = 0U;
    for (;;)
    {
        const int Ready = kevent(Reactor.KqFd, NULL, 0, Events, 64, NULL);
        if (Ready < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            break;
        }
        size_t NotifyCount = 0U;
        size_t DirtyCount = 0U;
        bool ShouldStop = false;

        osLockAcquire(&Reactor.Lock);
        for (int I = 0; I < Ready; ++I)
        {
            const int Fd = (int)Events[I].ident;
            if (Fd == Reactor.WakePipe[0])
            {
                uint8_t Sink[64];
                while (read(Reactor.WakePipe[0], Sink, sizeof(Sink)) > 0)
                {
                }
                continue;
            }
            if (Fd < 0 || (size_t)Fd >= Reactor.FdSlotsCap)
            {
                continue;
            }
            const uint32_t EventGen = (uint32_t)(uintptr_t)Events[I].udata;
            InkFdSlot* Slot = &Reactor.FdSlots[Fd];
            if (Slot->Gen != EventGen)
            {
                continue;
            }
            uint32_t Mapped = 0U;
            if (Events[I].filter == EVFILT_READ)
            {
                Mapped |= INK_POLL_EVENT_READ;
            }
            if (Events[I].filter == EVFILT_WRITE)
            {
                Mapped |= INK_POLL_EVENT_WRITE;
            }
            if ((Events[I].flags & EV_EOF) != 0)
            {
                Mapped |= (Events[I].filter == EVFILT_WRITE) ? INK_POLL_EVENT_WRITE : INK_POLL_EVENT_READ;
            }
            if ((Events[I].flags & EV_ERROR) != 0)
            {
                Mapped |= INK_POLL_EVENT_ERR;
            }

            InkReactorEntry** Cur = &Slot->Head;
            bool SlotStale = false;
            while (*Cur != NULL)
            {
                InkReactorEntry* E = *Cur;
                if (E->Completed == 0U && ((Mapped & (E->Events | INK_POLL_EVENT_ERR)) != 0U))
                {
                    *Cur = E->NextInSlot;
                    E->NextInSlot = NULL;
                    E->Revents = Mapped;
                    E->OsErr = (Events[I].flags & EV_ERROR) != 0 ? (int32_t)Events[I].data : 0;
                    E->Completed = 1U;
                    InkWakeRecord* W = E->Wake;
                    E->Wake = NULL;
                    reactorEntryRelease(E);
                    if (W != NULL && !reactorPushWake(&ToNotify, &NotifyCount, &NotifyCap, W))
                    {
                        osLockRelease(&Reactor.Lock);
                        reactorNotifyList(ToNotify, NotifyCount);
                        NotifyCount = 0U;
                        __ink_wait_token_notify(W);
                        __ink_wait_token_release(W);
                        osLockAcquire(&Reactor.Lock);
                        Slot = (size_t)Fd < Reactor.FdSlotsCap ? &Reactor.FdSlots[Fd] : NULL;
                        if (Slot == NULL || Slot->Gen != EventGen)
                        {
                            SlotStale = true;
                            break;
                        }
                        Cur = &Slot->Head;
                    }
                    continue;
                }
                Cur = &(*Cur)->NextInSlot;
            }
            // Defer bsdUpdateFdInterestLocked until the entire kevent batch is processed so
            // simultaneous EVFILT_READ and EVFILT_WRITE for the same Fd share the same Slot->Gen.
            if (!SlotStale)
            {
                bool AlreadyDirty = false;
                for (size_t D = 0U; D < DirtyCount; ++D)
                {
                    if (DirtyFds[D] == Fd)
                    {
                        AlreadyDirty = true;
                        break;
                    }
                }
                if (!AlreadyDirty && DirtyCount < 64U)
                {
                    DirtyFds[DirtyCount++] = Fd;
                }
            }
        }
        for (size_t D = 0U; D < DirtyCount; ++D)
        {
            (void)bsdUpdateFdInterestLocked(DirtyFds[D]);
        }
        ShouldStop = Reactor.Stopping;
        osLockRelease(&Reactor.Lock);

        reactorNotifyList(ToNotify, NotifyCount);
        if (ShouldStop)
        {
            break;
        }
    }
    osLockAcquire(&Reactor.Lock);
    Reactor.Running = false;
    osLockRelease(&Reactor.Lock);
    free(ToNotify);
    return INK_OS_THREAD_RETVAL;
}
#endif
#endif

static void reactorCloseOsHandles(void)
{
#if defined(_WIN32)
    palNetCloseRawNoReactor(Reactor.WakeReadSock);
    palNetCloseRawNoReactor(Reactor.WakeWriteSock);
    Reactor.WakeReadSock = -1;
    Reactor.WakeWriteSock = -1;
#elif defined(__linux__)
    if (Reactor.WakeEventFd >= 0)
    {
        close(Reactor.WakeEventFd);
        Reactor.WakeEventFd = -1;
    }
    if (Reactor.EpollFd >= 0)
    {
        close(Reactor.EpollFd);
        Reactor.EpollFd = -1;
    }
#else
    if (Reactor.WakePipe[0] >= 0)
    {
        close(Reactor.WakePipe[0]);
        Reactor.WakePipe[0] = -1;
    }
    if (Reactor.WakePipe[1] >= 0)
    {
        close(Reactor.WakePipe[1]);
        Reactor.WakePipe[1] = -1;
    }
    if (Reactor.KqFd >= 0)
    {
        close(Reactor.KqFd);
        Reactor.KqFd = -1;
    }
#endif
}

static void reactorShutdownAtExit(void)
{
    osLockAcquire(&Reactor.Lock);
    if (!Reactor.Running)
    {
        osLockRelease(&Reactor.Lock);
        return;
    }
    Reactor.Stopping = true;
    osCondSignalAll(&Reactor.PollDoneCond);
    osLockRelease(&Reactor.Lock);

    reactorSignalWake();
    (void)osThreadJoin(Reactor.Thread);

    osLockAcquire(&Reactor.Lock);
    Reactor.Running = false;
#if defined(_WIN32)
    while (Reactor.ActiveCount > 0U)
    {
        InkReactorEntry* E = Reactor.ActiveEntries[--Reactor.ActiveCount];
        E->ActiveIndex = SIZE_MAX;
        E->Completed = 2U;
        InkWakeRecord* W = E->Wake;
        E->Wake = NULL;
        osLockRelease(&Reactor.Lock);
        inkWakeRelease(&W);
        reactorEntryRelease(E);
        osLockAcquire(&Reactor.Lock);
    }
    free(Reactor.ActiveEntries);
    Reactor.ActiveEntries = NULL;
    Reactor.ActiveCap = 0U;
#else
    for (size_t Fd = 0U; Fd < Reactor.FdSlotsCap; ++Fd)
    {
        while (Reactor.FdSlots[Fd].Head != NULL)
        {
            InkReactorEntry* E = Reactor.FdSlots[Fd].Head;
            Reactor.FdSlots[Fd].Head = E->NextInSlot;
            E->NextInSlot = NULL;
            E->Completed = 2U;
            InkWakeRecord* W = E->Wake;
            E->Wake = NULL;
            osLockRelease(&Reactor.Lock);
            inkWakeRelease(&W);
            reactorEntryRelease(E);
            osLockAcquire(&Reactor.Lock);
        }
    }
    free(Reactor.FdSlots);
    Reactor.FdSlots = NULL;
    Reactor.FdSlotsCap = 0U;
#endif
    osLockRelease(&Reactor.Lock);

    reactorCloseOsHandles();
}

static bool ensureReactorStarted(void)
{
    osLockAcquire(&ReactorInitLock);
    if (!ReactorLocksReady)
    {
        osLockInit(&Reactor.Lock);
        osCondInit(&Reactor.PollDoneCond);
        ReactorLocksReady = true;
    }
    osLockAcquire(&Reactor.Lock);
    if (Reactor.Running && !Reactor.Stopping)
    {
        osLockRelease(&Reactor.Lock);
        osLockRelease(&ReactorInitLock);
        return true;
    }
    if (Reactor.Stopping)
    {
        osLockRelease(&Reactor.Lock);
        osLockRelease(&ReactorInitLock);
        return false;
    }
    osLockRelease(&Reactor.Lock);

#if defined(_WIN32)
    Reactor.WakeReadSock = -1;
    Reactor.WakeWriteSock = -1;
    if (!palNetCreateLoopbackPair(&Reactor.WakeReadSock, &Reactor.WakeWriteSock))
    {
        osLockRelease(&ReactorInitLock);
        return false;
    }
#elif defined(__linux__)
    Reactor.EpollFd = epoll_create1(EPOLL_CLOEXEC);
    Reactor.WakeEventFd = eventfd(0U, EFD_NONBLOCK | EFD_CLOEXEC);
    if (Reactor.EpollFd < 0 || Reactor.WakeEventFd < 0)
    {
        reactorCloseOsHandles();
        osLockRelease(&ReactorInitLock);
        return false;
    }
    struct epoll_event WakeEv;
    memset(&WakeEv, 0, sizeof(WakeEv));
    WakeEv.events = EPOLLIN;
    WakeEv.data.u64 = UINT64_MAX;
    if (epoll_ctl(Reactor.EpollFd, EPOLL_CTL_ADD, Reactor.WakeEventFd, &WakeEv) != 0)
    {
        reactorCloseOsHandles();
        osLockRelease(&ReactorInitLock);
        return false;
    }
#else
    Reactor.KqFd = kqueue();
    Reactor.WakePipe[0] = -1;
    Reactor.WakePipe[1] = -1;
    if (Reactor.KqFd < 0 || pipe(Reactor.WakePipe) != 0)
    {
        reactorCloseOsHandles();
        osLockRelease(&ReactorInitLock);
        return false;
    }
    palSetCloexec(Reactor.KqFd);
    palSetCloexec(Reactor.WakePipe[0]);
    palSetCloexec(Reactor.WakePipe[1]);
    (void)fcntl(Reactor.WakePipe[0], F_SETFL, O_NONBLOCK);
    (void)fcntl(Reactor.WakePipe[1], F_SETFL, O_NONBLOCK);
    struct kevent WakeEv;
    EV_SET(&WakeEv, (uintptr_t)Reactor.WakePipe[0], EVFILT_READ, EV_ADD, 0, 0, NULL);
    if (kevent(Reactor.KqFd, &WakeEv, 1, NULL, 0, NULL) < 0)
    {
        reactorCloseOsHandles();
        osLockRelease(&ReactorInitLock);
        return false;
    }
#endif
    osLockAcquire(&Reactor.Lock);
    Reactor.Running = true;
    osLockRelease(&Reactor.Lock);
    if (osThreadCreate(&Reactor.Thread, reactorWorkerMain, NULL) != 0)
    {
        osLockAcquire(&Reactor.Lock);
        Reactor.Running = false;
        osLockRelease(&Reactor.Lock);
        reactorCloseOsHandles();
        osLockRelease(&ReactorInitLock);
        return false;
    }
    if (!ReactorExitRegistered)
    {
        ReactorExitRegistered = true;
        inkExitRegisterLateCleanup(reactorShutdownAtExit);
    }
    osLockRelease(&ReactorInitLock);
    return true;
}

void inkReactorNotifySocketClosing(int64_t Sock)
{
    if (Sock < 0)
    {
        return;
    }
    osLockAcquire(&ReactorInitLock);
    const bool Ready = ReactorLocksReady;
    osLockRelease(&ReactorInitLock);
    if (!Ready)
    {
        return;
    }

    InkWakeRecord* StackWakes[16];
    InkWakeRecord** Wakes = StackWakes;
    size_t WakeCount = 0U;
    size_t WakeCap = 16U;

    osLockAcquire(&Reactor.Lock);
    if (!Reactor.Running || Reactor.Stopping)
    {
        osLockRelease(&Reactor.Lock);
        return;
    }
#if defined(_WIN32)
    bool AnyMatched = false;
    bool AnyInPoll = false;
    size_t I = 0U;
    while (I < Reactor.ActiveCount)
    {
        InkReactorEntry* E = Reactor.ActiveEntries[I];
        if (E->Sock == Sock && E->Completed == 0U)
        {
            AnyMatched = true;
            if (E->InPoll != 0U)
            {
                AnyInPoll = true;
            }
            E->Completed = 1U;
            E->Revents = INK_POLL_EVENT_ERR;
            E->OsErr = INK_OS_EBADF;
            InkWakeRecord* W = E->Wake;
            E->Wake = NULL;
            const bool Unlinked = winUnlinkActiveLocked(E);
            if (W != NULL)
            {
                if (WakeCount < WakeCap)
                {
                    Wakes[WakeCount++] = W;
                }
                else
                {
                    osLockRelease(&Reactor.Lock);
                    __ink_wait_token_notify(W);
                    __ink_wait_token_release(W);
                    osLockAcquire(&Reactor.Lock);
                }
            }
            if (Unlinked)
            {
                reactorEntryRelease(E);
            }
            continue;
        }
        ++I;
    }
    osLockRelease(&Reactor.Lock);
    if (AnyMatched)
    {
        reactorSignalWake();
        if (AnyInPoll)
        {
            osLockAcquire(&Reactor.Lock);
            for (;;)
            {
                bool StillPolling = false;
                for (size_t K = 0U; K < Reactor.ActiveCount; ++K)
                {
                    if (Reactor.ActiveEntries[K]->Sock == Sock && Reactor.ActiveEntries[K]->InPoll != 0U)
                    {
                        StillPolling = true;
                        break;
                    }
                }
                if (!StillPolling || !Reactor.Running || Reactor.Stopping)
                {
                    break;
                }
                osCondWait(&Reactor.PollDoneCond, &Reactor.Lock);
            }
            osLockRelease(&Reactor.Lock);
        }
    }
#else
    const int Fd = palI64ToPosixFd(Sock);
    if (Fd >= 0 && (size_t)Fd < Reactor.FdSlotsCap)
    {
        InkFdSlot* Slot = &Reactor.FdSlots[Fd];
        while (Slot->Head != NULL)
        {
            InkReactorEntry* E = Slot->Head;
            Slot->Head = E->NextInSlot;
            E->NextInSlot = NULL;
            if (E->Completed == 0U)
            {
                E->Completed = 1U;
                E->Revents = INK_POLL_EVENT_ERR;
                E->OsErr = INK_OS_EBADF;
                InkWakeRecord* W = E->Wake;
                E->Wake = NULL;
                if (W != NULL)
                {
                    if (WakeCount < WakeCap)
                    {
                        Wakes[WakeCount++] = W;
                    }
                    else
                    {
                        osLockRelease(&Reactor.Lock);
                        __ink_wait_token_notify(W);
                        __ink_wait_token_release(W);
                        osLockAcquire(&Reactor.Lock);
                    }
                }
            }
            reactorEntryRelease(E);
        }
#if defined(__linux__)
        (void)linuxUpdateFdInterestLocked(Fd);
#else
        (void)bsdUpdateFdInterestLocked(Fd);
#endif
    }
    osLockRelease(&Reactor.Lock);
#endif
    reactorNotifyList(Wakes, WakeCount);
}

typedef struct InkNetWaitFrame
{
        int64_t Sock;
        uint32_t Events;
        InkReactorEntry* Entry;
} InkNetWaitFrame;

static void netWaitCancelEntry(InkNetWaitFrame* F)
{
    if (F->Entry == NULL)
    {
        return;
    }
    InkReactorEntry* Entry = F->Entry;
    F->Entry = NULL;
    InkWakeRecord* WakeToDrop = NULL;
    bool DropReactorRef = false;
#if defined(_WIN32)
    bool NeedWakeReactor = false;
    bool MustWaitPoll = false;
#endif

    osLockAcquire(&Reactor.Lock);
    if (Entry->Completed == 0U)
    {
        Entry->Completed = 2U;
        WakeToDrop = Entry->Wake;
        Entry->Wake = NULL;
#if defined(_WIN32)
        if (winUnlinkActiveLocked(Entry))
        {
            DropReactorRef = true;
            NeedWakeReactor = true;
        }
#else
        if (posixUnlinkEntryLocked(Entry))
        {
            DropReactorRef = true;
        }
#if defined(__linux__)
        (void)linuxUpdateFdInterestLocked((int)Entry->Sock);
#else
        (void)bsdUpdateFdInterestLocked((int)Entry->Sock);
#endif
#endif
    }
#if defined(_WIN32)
    MustWaitPoll = (Entry->InPoll != 0U && Reactor.Running && !Reactor.Stopping);
#endif
    osLockRelease(&Reactor.Lock);

    inkWakeRelease(&WakeToDrop);
    if (DropReactorRef)
    {
        reactorEntryRelease(Entry);
    }
#if defined(_WIN32)
    if (NeedWakeReactor || MustWaitPoll)
    {
        reactorSignalWake();
    }
    if (MustWaitPoll)
    {
        osLockAcquire(&Reactor.Lock);
        while (Entry->InPoll != 0U && Reactor.Running && !Reactor.Stopping)
        {
            osCondWait(&Reactor.PollDoneCond, &Reactor.Lock);
        }
        osLockRelease(&Reactor.Lock);
    }
#endif
    reactorEntryRelease(Entry);
}

static uint8_t netWaitPoll(void* FrameRaw, const InkPollContext* Ctx, void* Out)
{
    InkNetWaitFrame* F = (InkNetWaitFrame*)FrameRaw;
    if (Ctx->cancel)
    {
        netWaitCancelEntry(F);
        return INK_POLL_CANCELLED;
    }
    const bool InvalidSock = (F->Sock < 0)
#if !defined(_WIN32)
                             || (palI64ToPosixFd(F->Sock) < 0)
#endif
        ;
    if (InvalidSock || (F->Events & (INK_POLL_EVENT_READ | INK_POLL_EVENT_WRITE)) == 0U)
    {
        if (Out != NULL)
        {
            const InkNetWaitResult Res = {INK_POLL_EVENT_ERR, InvalidSock ? INK_OS_EBADF : INK_OS_EINVAL};
            memcpy(Out, &Res, sizeof(Res));
        }
        return INK_POLL_READY;
    }

    if (F->Entry == NULL)
    {
        // Fast non-blocking readiness probe before registering with the reactor thread.
        uint32_t FastRevents = 0U;
        int32_t FastErr = 0;
        const int32_t FastRc = palNetPollOnce(F->Sock, F->Events, 0, &FastRevents, &FastErr);
        if (FastRc != 0)
        {
            if (Out != NULL)
            {
                const InkNetWaitResult Res = {FastRc < 0 ? INK_POLL_EVENT_ERR : FastRevents, FastRc < 0 ? FastErr : 0};
                memcpy(Out, &Res, sizeof(Res));
            }
            return INK_POLL_READY;
        }

        if (!ensureReactorStarted())
        {
            if (Out != NULL)
            {
                const InkNetWaitResult Res = {INK_POLL_EVENT_ERR, INK_OS_ENOMEM};
                memcpy(Out, &Res, sizeof(Res));
            }
            return INK_POLL_READY;
        }

        InkReactorEntry* Entry = (InkReactorEntry*)inkRtAlloc(sizeof(InkReactorEntry));
        Entry->Sock = F->Sock;
        Entry->Events = F->Events;
        inkAtomicInitSize(&Entry->RefCount, 2U); // 1 for frame, 1 for reactor table.
        Entry->Wake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
#if defined(_WIN32)
        Entry->ActiveIndex = SIZE_MAX;
#endif
        F->Entry = Entry;

        osLockAcquire(&Reactor.Lock);
        // Re-check reactor lifecycle under lock to close the shutdown TOCTOU window.
        if (!Reactor.Running || Reactor.Stopping)
        {
            Entry->Completed = 2U;
            InkWakeRecord* WakeToDrop = Entry->Wake;
            Entry->Wake = NULL;
            osLockRelease(&Reactor.Lock);
            inkWakeRelease(&WakeToDrop);
            reactorEntryRelease(Entry);
            reactorEntryRelease(Entry);
            F->Entry = NULL;
            return INK_POLL_CANCELLED;
        }
        int RegErr = 0;
#if defined(_WIN32)
        if (!winPushActiveLocked(Entry))
        {
            RegErr = INK_OS_ENOMEM;
        }
#else
        const int Fd = (int)Entry->Sock;
        if (!posixEnsureFdSlotLocked(Fd))
        {
            RegErr = ENOMEM;
        }
        else
        {
            Entry->NextInSlot = Reactor.FdSlots[Fd].Head;
            Reactor.FdSlots[Fd].Head = Entry;
#if defined(__linux__)
            RegErr = linuxUpdateFdInterestLocked(Fd);
#else
            RegErr = bsdUpdateFdInterestLocked(Fd);
#endif
            if (RegErr != 0)
            {
                (void)posixUnlinkEntryLocked(Entry);
#if defined(__linux__)
                (void)linuxUpdateFdInterestLocked(Fd);
#else
                (void)bsdUpdateFdInterestLocked(Fd);
#endif
            }
        }
#endif
        if (RegErr != 0)
        {
            Entry->Completed = 1U;
            InkWakeRecord* WakeToDrop = Entry->Wake;
            Entry->Wake = NULL;
            osLockRelease(&Reactor.Lock);
            inkWakeRelease(&WakeToDrop);
            reactorEntryRelease(Entry);
            reactorEntryRelease(Entry);
            F->Entry = NULL;
            if (Out != NULL)
            {
                const InkNetWaitResult Res = {INK_POLL_EVENT_ERR, (int32_t)RegErr};
                memcpy(Out, &Res, sizeof(Res));
            }
            return INK_POLL_READY;
        }
        osLockRelease(&Reactor.Lock);
#if defined(_WIN32)
        // Windows WSAPoll needs explicit loopback wakeup to rebuild its pollfd list; epoll/kqueue wake automatically.
        reactorSignalWake();
#endif
        return INK_POLL_PENDING;
    }

    InkWakeRecord* OldWake = NULL;
    osLockAcquire(&Reactor.Lock);
    const uint8_t State = F->Entry->Completed;
    if (State == 1U)
    {
        const InkNetWaitResult Res = {F->Entry->Revents, F->Entry->OsErr};
        osLockRelease(&Reactor.Lock);
        reactorEntryRelease(F->Entry);
        F->Entry = NULL;
        if (Out != NULL)
        {
            memcpy(Out, &Res, sizeof(Res));
        }
        return INK_POLL_READY;
    }
    if (State == 2U)
    {
        osLockRelease(&Reactor.Lock);
        reactorEntryRelease(F->Entry);
        F->Entry = NULL;
        return INK_POLL_CANCELLED;
    }
    if (F->Entry->Wake != (InkWakeRecord*)Ctx->wake_token)
    {
        OldWake = F->Entry->Wake;
        F->Entry->Wake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
    }
    osLockRelease(&Reactor.Lock);
    inkWakeRelease(&OldWake);
    return INK_POLL_PENDING;
}

static void netWaitDestroy(void* FrameRaw)
{
    InkNetWaitFrame* F = (InkNetWaitFrame*)FrameRaw;
    netWaitCancelEntry(F);
    free(F);
}

static const InkTaskDispatch NetWaitDispatch = {netWaitPoll, netWaitDestroy};

void __ink_net_wait_ready_create(int64_t Sock, uint32_t Events, void** OutFrame, const InkTaskDispatch** OutDispatch)
{
    if (OutFrame == NULL || OutDispatch == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkNetWaitFrame* F = (InkNetWaitFrame*)inkRtAlloc(sizeof(InkNetWaitFrame));
    F->Sock = Sock;
    F->Events = Events;
    *OutFrame = F;
    *OutDispatch = &NetWaitDispatch;
}
