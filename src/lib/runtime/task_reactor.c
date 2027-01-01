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
#include <unistd.h>
#endif

// ============================================================================
// Production OS I/O Reactor (WSAPoll on Windows, epoll on Linux, kqueue on BSD/macOS)
// ============================================================================

typedef struct InkReactorEntry
{
        int64_t Sock;
        uint32_t Events;
        uint32_t Revents;
        int32_t OsErr;
        uint8_t Completed; // 0 = active, 1 = ready, 2 = cancelled
        size_t RefCount;
        InkWakeRecord* Wake;
        struct InkReactorEntry* Next;
} InkReactorEntry;

typedef struct InkIoReactor
{
        InkOsLock Lock;
        InkOsThread Thread;
        bool Running;
        bool Stopping;
        InkReactorEntry* Entries;
#if defined(_WIN32)
        int64_t WakeReadSock;
        int64_t WakeWriteSock;
#elif defined(__linux__)
        int EpollFd;
        int WakeEventFd;
#else
        int KqFd;
        int WakePipe[2];
#endif
} InkIoReactor;

static InkOsOnce ReactorOnce = INK_OS_ONCE_INIT;
static InkIoReactor Reactor;

static void reactorEntryRelease(InkReactorEntry* Entry)
{
    if (Entry == NULL)
    {
        return;
    }
    osLockAcquire(&Reactor.Lock);
    const size_t Left = --Entry->RefCount;
    InkWakeRecord* WakeToDrop = NULL;
    if (Left == 0U)
    {
        WakeToDrop = Entry->Wake;
        Entry->Wake = NULL;
    }
    osLockRelease(&Reactor.Lock);
    if (Left == 0U)
    {
        inkWakeRelease(&WakeToDrop);
        free(Entry);
    }
}

static bool reactorUnlinkEntryLocked(InkReactorEntry* Target)
{
    InkReactorEntry** Cur = &Reactor.Entries;
    while (*Cur != NULL)
    {
        if (*Cur == Target)
        {
            *Cur = Target->Next;
            Target->Next = NULL;
            return true;
        }
        Cur = &(*Cur)->Next;
    }
    return false;
}

static void reactorSignalWake(void)
{
#if defined(_WIN32)
    palNetWakeLoopback(Reactor.WakeWriteSock);
#elif defined(__linux__)
    if (Reactor.WakeEventFd >= 0)
    {
        const uint64_t One = 1ULL;
        (void)write(Reactor.WakeEventFd, &One, sizeof(One));
    }
#else
    if (Reactor.WakePipe[1] >= 0)
    {
        const uint8_t Byte = 1U;
        (void)write(Reactor.WakePipe[1], &Byte, sizeof(Byte));
    }
#endif
}

#if defined(__linux__)
static void linuxUpdateFdInterestLocked(int Fd)
{
    uint32_t Mask = 0U;
    for (InkReactorEntry* E = Reactor.Entries; E != NULL; E = E->Next)
    {
        if (E->Completed == 0U && (int)E->Sock == Fd)
        {
            Mask |= E->Events;
        }
    }
    if (Mask == 0U)
    {
        (void)epoll_ctl(Reactor.EpollFd, EPOLL_CTL_DEL, Fd, NULL);
        return;
    }
    struct epoll_event Ev;
    memset(&Ev, 0, sizeof(Ev));
    Ev.data.fd = Fd;
    Ev.events = EPOLLONESHOT;
    if ((Mask & INK_POLL_EVENT_READ) != 0U)
    {
        Ev.events |= EPOLLIN;
    }
    if ((Mask & INK_POLL_EVENT_WRITE) != 0U)
    {
        Ev.events |= EPOLLOUT;
    }
    if (epoll_ctl(Reactor.EpollFd, EPOLL_CTL_MOD, Fd, &Ev) != 0 && errno == ENOENT)
    {
        (void)epoll_ctl(Reactor.EpollFd, EPOLL_CTL_ADD, Fd, &Ev);
    }
}
#elif !defined(_WIN32)
static void bsdRegisterEntryLocked(int Fd, uint32_t Events)
{
    struct kevent Changes[2];
    int Count = 0;
    if ((Events & INK_POLL_EVENT_READ) != 0U)
    {
        EV_SET(&Changes[Count++], (uintptr_t)Fd, EVFILT_READ, EV_ADD | EV_ONESHOT, 0, 0, NULL);
    }
    if ((Events & INK_POLL_EVENT_WRITE) != 0U)
    {
        EV_SET(&Changes[Count++], (uintptr_t)Fd, EVFILT_WRITE, EV_ADD | EV_ONESHOT, 0, 0, NULL);
    }
    if (Count > 0)
    {
        (void)kevent(Reactor.KqFd, Changes, Count, NULL, 0, NULL);
    }
}
#endif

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
static uint32_t mapWinRevents(SHORT Revents)
{
    uint32_t Out = 0U;
    if ((Revents & (POLLRDNORM | POLLHUP)) != 0)
    {
        Out |= INK_POLL_EVENT_READ;
    }
    if ((Revents & POLLWRNORM) != 0)
    {
        Out |= INK_POLL_EVENT_WRITE;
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
    size_t Cap = 32U;
    WSAPOLLFD* Pfds = (WSAPOLLFD*)malloc(Cap * sizeof(WSAPOLLFD));
    InkReactorEntry** Snap = (InkReactorEntry**)malloc(Cap * sizeof(InkReactorEntry*));
    InkWakeRecord** ToNotify = (InkWakeRecord**)malloc(Cap * sizeof(InkWakeRecord*));
    if (Pfds == NULL || Snap == NULL || ToNotify == NULL)
    {
        free(Pfds);
        free(Snap);
        free(ToNotify);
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
        size_t Count = 0U;
        for (InkReactorEntry* E = Reactor.Entries; E != NULL; E = E->Next)
        {
            if (E->Completed == 0U)
            {
                ++Count;
            }
        }
        if (Count + 1U > Cap)
        {
            size_t NextCap = Cap;
            while (NextCap < Count + 1U)
            {
                NextCap *= 2U;
            }
            WSAPOLLFD* NewPfds = (WSAPOLLFD*)realloc(Pfds, NextCap * sizeof(WSAPOLLFD));
            InkReactorEntry** NewSnap = (InkReactorEntry**)realloc(Snap, NextCap * sizeof(InkReactorEntry*));
            InkWakeRecord** NewNotify = (InkWakeRecord**)realloc(ToNotify, NextCap * sizeof(InkWakeRecord*));
            if (NewPfds == NULL || NewSnap == NULL || NewNotify == NULL)
            {
                if (NewPfds != NULL)
                {
                    Pfds = NewPfds;
                }
                if (NewSnap != NULL)
                {
                    Snap = NewSnap;
                }
                if (NewNotify != NULL)
                {
                    ToNotify = NewNotify;
                }
                osLockRelease(&Reactor.Lock);
                __ink_time_sleep_ns(INK_NS_PER_MS);
                continue;
            }
            Pfds = NewPfds;
            Snap = NewSnap;
            ToNotify = NewNotify;
            Cap = NextCap;
        }

        Pfds[0].fd = (SOCKET)Reactor.WakeReadSock;
        Pfds[0].events = POLLRDNORM;
        Pfds[0].revents = 0;

        size_t Index = 0U;
        for (InkReactorEntry* E = Reactor.Entries; E != NULL; E = E->Next)
        {
            if (E->Completed != 0U)
            {
                continue;
            }
            ++E->RefCount;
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
        if (Rc > 0 && Pfds[0].revents != 0)
        {
            palNetDrainLoopback(Reactor.WakeReadSock);
        }

        size_t NotifyCount = 0U;
        if (Rc < 0)
        {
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
                    if (E->Completed == 0U)
                    {
                        E->Revents = SingleRc < 0 ? INK_POLL_EVENT_ERR : mapWinRevents(One.revents);
                        E->OsErr = SingleRc < 0 ? SingleErr : 0;
                        E->Completed = 1U;
                        if (reactorUnlinkEntryLocked(E))
                        {
                            --E->RefCount;
                        }
                        if (E->Wake != NULL)
                        {
                            ToNotify[NotifyCount++] = E->Wake;
                            E->Wake = NULL;
                        }
                    }
                    osLockRelease(&Reactor.Lock);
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
                    if (reactorUnlinkEntryLocked(E))
                    {
                        --E->RefCount;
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

        reactorNotifyList(ToNotify, NotifyCount);
        for (size_t I = 0U; I < Index; ++I)
        {
            reactorEntryRelease(Snap[I]);
        }
    }

    free(Pfds);
    free(Snap);
    free(ToNotify);
    return INK_OS_THREAD_RETVAL;
}
#elif defined(__linux__)
static INK_OS_THREAD_RETURN reactorWorkerMain(INK_OS_THREAD_ARG Arg)
{
    (void)Arg;
    struct epoll_event Events[64];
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
        InkWakeRecord* ToNotify[128];
        size_t NotifyCount = 0U;
        bool ShouldStop = false;

        osLockAcquire(&Reactor.Lock);
        for (int I = 0; I < Ready; ++I)
        {
            const int Fd = Events[I].data.fd;
            if (Fd == Reactor.WakeEventFd)
            {
                uint64_t Drain = 0ULL;
                while (read(Reactor.WakeEventFd, &Drain, sizeof(Drain)) > 0)
                {
                }
                continue;
            }
            const uint32_t Ev = Events[I].events;
            uint32_t Mapped = 0U;
            if ((Ev & (EPOLLIN | EPOLLHUP | EPOLLRDHUP)) != 0U)
            {
                Mapped |= INK_POLL_EVENT_READ;
            }
            if ((Ev & EPOLLOUT) != 0U)
            {
                Mapped |= INK_POLL_EVENT_WRITE;
            }
            if ((Ev & EPOLLERR) != 0U)
            {
                Mapped |= INK_POLL_EVENT_ERR;
            }

            InkReactorEntry** Cur = &Reactor.Entries;
            while (*Cur != NULL)
            {
                InkReactorEntry* E = *Cur;
                if (E->Completed == 0U && (int)E->Sock == Fd && ((Mapped & (E->Events | INK_POLL_EVENT_ERR)) != 0U))
                {
                    *Cur = E->Next;
                    E->Next = NULL;
                    E->Revents = Mapped;
                    E->OsErr = 0;
                    E->Completed = 1U;
                    if (E->Wake != NULL && NotifyCount < 128U)
                    {
                        ToNotify[NotifyCount++] = E->Wake;
                        E->Wake = NULL;
                    }
                    const size_t Left = --E->RefCount;
                    if (Left == 0U)
                    {
                        free(E);
                    }
                    continue;
                }
                Cur = &(*Cur)->Next;
            }
            linuxUpdateFdInterestLocked(Fd);
        }
        ShouldStop = Reactor.Stopping;
        osLockRelease(&Reactor.Lock);

        reactorNotifyList(ToNotify, NotifyCount);
        if (ShouldStop)
        {
            break;
        }
    }
    return INK_OS_THREAD_RETVAL;
}
#else
static INK_OS_THREAD_RETURN reactorWorkerMain(INK_OS_THREAD_ARG Arg)
{
    (void)Arg;
    struct kevent Events[64];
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
        InkWakeRecord* ToNotify[128];
        size_t NotifyCount = 0U;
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
                Mapped |= INK_POLL_EVENT_READ;
            }
            if ((Events[I].flags & EV_ERROR) != 0)
            {
                Mapped |= INK_POLL_EVENT_ERR;
            }

            InkReactorEntry** Cur = &Reactor.Entries;
            while (*Cur != NULL)
            {
                InkReactorEntry* E = *Cur;
                if (E->Completed == 0U && (int)E->Sock == Fd && ((Mapped & (E->Events | INK_POLL_EVENT_ERR)) != 0U))
                {
                    *Cur = E->Next;
                    E->Next = NULL;
                    E->Revents = Mapped;
                    E->OsErr = (Events[I].flags & EV_ERROR) != 0 ? (int32_t)Events[I].data : 0;
                    E->Completed = 1U;
                    if (E->Wake != NULL && NotifyCount < 128U)
                    {
                        ToNotify[NotifyCount++] = E->Wake;
                        E->Wake = NULL;
                    }
                    const size_t Left = --E->RefCount;
                    if (Left == 0U)
                    {
                        free(E);
                    }
                    continue;
                }
                Cur = &(*Cur)->Next;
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
    return INK_OS_THREAD_RETVAL;
}
#endif

static void reactorShutdownAtExit(void)
{
    osLockAcquire(&Reactor.Lock);
    if (!Reactor.Running)
    {
        osLockRelease(&Reactor.Lock);
        return;
    }
    Reactor.Stopping = true;
    osLockRelease(&Reactor.Lock);

    reactorSignalWake();
    (void)osThreadJoin(Reactor.Thread);

    osLockAcquire(&Reactor.Lock);
    Reactor.Running = false;
    while (Reactor.Entries != NULL)
    {
        InkReactorEntry* E = Reactor.Entries;
        Reactor.Entries = E->Next;
        E->Next = NULL;
        E->Completed = 2U;
        InkWakeRecord* W = E->Wake;
        E->Wake = NULL;
        const size_t Left = --E->RefCount;
        osLockRelease(&Reactor.Lock);
        inkWakeRelease(&W);
        if (Left == 0U)
        {
            free(E);
        }
        osLockAcquire(&Reactor.Lock);
    }
    osLockRelease(&Reactor.Lock);

#if defined(_WIN32)
    __ink_net_sock_close(Reactor.WakeReadSock);
    __ink_net_sock_close(Reactor.WakeWriteSock);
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

static void reactorStartOnce(void)
{
    osLockInit(&Reactor.Lock);
#if defined(_WIN32)
    Reactor.WakeReadSock = -1;
    Reactor.WakeWriteSock = -1;
    if (!palNetCreateLoopbackPair(&Reactor.WakeReadSock, &Reactor.WakeWriteSock))
    {
        return;
    }
#elif defined(__linux__)
    Reactor.EpollFd = epoll_create1(EPOLL_CLOEXEC);
    Reactor.WakeEventFd = eventfd(0U, EFD_NONBLOCK | EFD_CLOEXEC);
    if (Reactor.EpollFd < 0 || Reactor.WakeEventFd < 0)
    {
        if (Reactor.EpollFd >= 0)
        {
            close(Reactor.EpollFd);
            Reactor.EpollFd = -1;
        }
        if (Reactor.WakeEventFd >= 0)
        {
            close(Reactor.WakeEventFd);
            Reactor.WakeEventFd = -1;
        }
        return;
    }
    struct epoll_event WakeEv;
    memset(&WakeEv, 0, sizeof(WakeEv));
    WakeEv.events = EPOLLIN;
    WakeEv.data.fd = Reactor.WakeEventFd;
    if (epoll_ctl(Reactor.EpollFd, EPOLL_CTL_ADD, Reactor.WakeEventFd, &WakeEv) != 0)
    {
        close(Reactor.WakeEventFd);
        close(Reactor.EpollFd);
        Reactor.WakeEventFd = -1;
        Reactor.EpollFd = -1;
        return;
    }
#else
    Reactor.KqFd = kqueue();
    Reactor.WakePipe[0] = -1;
    Reactor.WakePipe[1] = -1;
    if (Reactor.KqFd < 0 || pipe(Reactor.WakePipe) != 0)
    {
        if (Reactor.KqFd >= 0)
        {
            close(Reactor.KqFd);
            Reactor.KqFd = -1;
        }
        return;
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
        close(Reactor.WakePipe[0]);
        close(Reactor.WakePipe[1]);
        close(Reactor.KqFd);
        Reactor.WakePipe[0] = -1;
        Reactor.WakePipe[1] = -1;
        Reactor.KqFd = -1;
        return;
    }
#endif
    if (osThreadCreate(&Reactor.Thread, reactorWorkerMain, NULL) != 0)
    {
        return;
    }
    Reactor.Running = true;
    (void)atexit(reactorShutdownAtExit);
}

static bool ensureReactorStarted(void)
{
    osCallOnce(&ReactorOnce, reactorStartOnce);
    return Reactor.Running;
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
    bool NeedWakeReactor = false;

    osLockAcquire(&Reactor.Lock);
    if (Entry->Completed == 0U)
    {
        Entry->Completed = 2U;
        WakeToDrop = Entry->Wake;
        Entry->Wake = NULL;
        if (reactorUnlinkEntryLocked(Entry))
        {
            --Entry->RefCount;
            NeedWakeReactor = true;
        }
#if defined(__linux__)
        linuxUpdateFdInterestLocked((int)Entry->Sock);
#endif
    }
    osLockRelease(&Reactor.Lock);

    inkWakeRelease(&WakeToDrop);
    if (NeedWakeReactor)
    {
        reactorSignalWake();
    }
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
    if (F->Sock < 0 || (F->Events & (INK_POLL_EVENT_READ | INK_POLL_EVENT_WRITE)) == 0U)
    {
        if (Out != NULL)
        {
            const InkNetWaitResult Res = {INK_POLL_EVENT_ERR, F->Sock < 0 ? INK_OS_EBADF : INK_OS_EINVAL};
            memcpy(Out, &Res, sizeof(Res));
        }
        return INK_POLL_READY;
    }

    if (F->Entry == NULL)
    {
        // Fast non-blocking readiness probe before registering with the reactor thread.
        uint32_t FastRevents = 0U;
        int32_t FastErr = 0;
        const int32_t FastRc = __ink_net_poll_once(F->Sock, F->Events, 0, &FastRevents, &FastErr);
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
        Entry->RefCount = 2U; // 1 for frame, 1 for reactor list.
        Entry->Wake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
        F->Entry = Entry;

        osLockAcquire(&Reactor.Lock);
        Entry->Next = Reactor.Entries;
        Reactor.Entries = Entry;
#if defined(__linux__)
        linuxUpdateFdInterestLocked((int)Entry->Sock);
#elif !defined(_WIN32)
        bsdRegisterEntryLocked((int)Entry->Sock, Entry->Events);
#endif
        osLockRelease(&Reactor.Lock);
        reactorSignalWake();
        return INK_POLL_PENDING;
    }

    InkWakeRecord* NewWake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
    InkWakeRecord* OldWake = NULL;
    osLockAcquire(&Reactor.Lock);
    if (F->Entry->Completed == 1U)
    {
        const InkNetWaitResult Res = {F->Entry->Revents, F->Entry->OsErr};
        osLockRelease(&Reactor.Lock);
        inkWakeRelease(&NewWake);
        reactorEntryRelease(F->Entry);
        F->Entry = NULL;
        if (Out != NULL)
        {
            memcpy(Out, &Res, sizeof(Res));
        }
        return INK_POLL_READY;
    }
    OldWake = F->Entry->Wake;
    F->Entry->Wake = NewWake;
    NewWake = NULL;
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
