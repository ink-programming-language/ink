#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

#include "ink/runtime/runtime.h"
#include "os_sync.h"
#include "pal_internal.h"
#include "pal_utf.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)

typedef int(WSAAPI* FnWSAStartup)(WORD, LPWSADATA);
typedef int(WSAAPI* FnWSAGetLastError)(void);
typedef SOCKET(WSAAPI* FnSocket)(int, int, int);
typedef int(WSAAPI* FnBind)(SOCKET, const struct sockaddr*, int);
typedef int(WSAAPI* FnListen)(SOCKET, int);
typedef SOCKET(WSAAPI* FnAccept)(SOCKET, struct sockaddr*, int*);
typedef int(WSAAPI* FnConnect)(SOCKET, const struct sockaddr*, int);
typedef int(WSAAPI* FnRecv)(SOCKET, char*, int, int);
typedef int(WSAAPI* FnSend)(SOCKET, const char*, int, int);
typedef int(WSAAPI* FnRecvFrom)(SOCKET, char*, int, int, struct sockaddr*, int*);
typedef int(WSAAPI* FnSendTo)(SOCKET, const char*, int, int, const struct sockaddr*, int);
typedef int(WSAAPI* FnShutdown)(SOCKET, int);
typedef int(WSAAPI* FnClosesocket)(SOCKET);
typedef int(WSAAPI* FnGetsockname)(SOCKET, struct sockaddr*, int*);
typedef int(WSAAPI* FnGetpeername)(SOCKET, struct sockaddr*, int*);
typedef int(WSAAPI* FnSetsockopt)(SOCKET, int, int, const char*, int);
typedef int(WSAAPI* FnGetsockopt)(SOCKET, int, int, char*, int*);
typedef int(WSAAPI* FnIoctlsocket)(SOCKET, long, u_long*);
typedef int(WSAAPI* FnGetAddrInfoW)(PCWSTR, PCWSTR, const ADDRINFOW*, PADDRINFOW*);
typedef void(WSAAPI* FnFreeAddrInfoW)(PADDRINFOW);
typedef int(WSAAPI* FnWSAPoll)(LPWSAPOLLFD, ULONG, INT);

typedef SOCKET(WSAAPI* FnWSASocketW)(int, int, int, LPWSAPROTOCOL_INFOW, GROUP, DWORD);
typedef int(WSAAPI* FnSelect)(int, fd_set*, fd_set*, fd_set*, const struct timeval*);

typedef struct InkWinsockTable
{
        bool Ready;
        FnWSAStartup WsaStartup;
        FnWSAGetLastError WsaGetLastError;
        FnSocket Socket;
        FnWSASocketW WsaSocketW;
        FnBind Bind;
        FnListen Listen;
        FnAccept Accept;
        FnConnect Connect;
        FnRecv Recv;
        FnSend Send;
        FnRecvFrom RecvFrom;
        FnSendTo SendTo;
        FnShutdown Shutdown;
        FnClosesocket Closesocket;
        FnGetsockname Getsockname;
        FnGetpeername Getpeername;
        FnSetsockopt Setsockopt;
        FnGetsockopt Getsockopt;
        FnIoctlsocket Ioctlsocket;
        FnGetAddrInfoW GetAddrInfoW;
        FnFreeAddrInfoW FreeAddrInfoW;
        FnWSAPoll WsaPoll;
        FnSelect Select;
} InkWinsockTable;

static InkOsOnce WinsockOnce = INK_OS_ONCE_INIT;
static InkWinsockTable Ws;

static void initWinsockOnce(void)
{
    HMODULE Mod = palLoadSystemLibrary(L"ws2_32.dll");
    if (Mod == NULL)
    {
        return;
    }
    Ws.WsaStartup = (FnWSAStartup)(void*)GetProcAddress(Mod, "WSAStartup");
    Ws.WsaGetLastError = (FnWSAGetLastError)(void*)GetProcAddress(Mod, "WSAGetLastError");
    Ws.Socket = (FnSocket)(void*)GetProcAddress(Mod, "socket");
    Ws.WsaSocketW = (FnWSASocketW)(void*)GetProcAddress(Mod, "WSASocketW");
    Ws.Bind = (FnBind)(void*)GetProcAddress(Mod, "bind");
    Ws.Listen = (FnListen)(void*)GetProcAddress(Mod, "listen");
    Ws.Accept = (FnAccept)(void*)GetProcAddress(Mod, "accept");
    Ws.Connect = (FnConnect)(void*)GetProcAddress(Mod, "connect");
    Ws.Recv = (FnRecv)(void*)GetProcAddress(Mod, "recv");
    Ws.Send = (FnSend)(void*)GetProcAddress(Mod, "send");
    Ws.RecvFrom = (FnRecvFrom)(void*)GetProcAddress(Mod, "recvfrom");
    Ws.SendTo = (FnSendTo)(void*)GetProcAddress(Mod, "sendto");
    Ws.Shutdown = (FnShutdown)(void*)GetProcAddress(Mod, "shutdown");
    Ws.Closesocket = (FnClosesocket)(void*)GetProcAddress(Mod, "closesocket");
    Ws.Getsockname = (FnGetsockname)(void*)GetProcAddress(Mod, "getsockname");
    Ws.Getpeername = (FnGetpeername)(void*)GetProcAddress(Mod, "getpeername");
    Ws.Setsockopt = (FnSetsockopt)(void*)GetProcAddress(Mod, "setsockopt");
    Ws.Getsockopt = (FnGetsockopt)(void*)GetProcAddress(Mod, "getsockopt");
    Ws.Ioctlsocket = (FnIoctlsocket)(void*)GetProcAddress(Mod, "ioctlsocket");
    Ws.GetAddrInfoW = (FnGetAddrInfoW)(void*)GetProcAddress(Mod, "GetAddrInfoW");
    Ws.FreeAddrInfoW = (FnFreeAddrInfoW)(void*)GetProcAddress(Mod, "FreeAddrInfoW");
    Ws.WsaPoll = (FnWSAPoll)(void*)GetProcAddress(Mod, "WSAPoll");
    Ws.Select = (FnSelect)(void*)GetProcAddress(Mod, "select");

    const bool AllLoaded = Ws.WsaStartup != NULL && Ws.WsaGetLastError != NULL && Ws.Socket != NULL && Ws.Bind != NULL && Ws.Listen != NULL && Ws.Accept != NULL && Ws.Connect != NULL && Ws.Recv != NULL && Ws.Send != NULL && Ws.RecvFrom != NULL && Ws.SendTo != NULL && Ws.Shutdown != NULL && Ws.Closesocket != NULL && Ws.Getsockname != NULL && Ws.Getpeername != NULL && Ws.Setsockopt != NULL && Ws.Getsockopt != NULL && Ws.Ioctlsocket != NULL && Ws.GetAddrInfoW != NULL && Ws.FreeAddrInfoW != NULL && Ws.WsaPoll != NULL && Ws.Select != NULL;
    if (!AllLoaded)
    {
        FreeLibrary(Mod);
        return;
    }
    WSADATA Data;
    if (Ws.WsaStartup(MAKEWORD(2, 2), &Data) != 0)
    {
        FreeLibrary(Mod);
        return;
    }
    Ws.Ready = true;
}

bool palNetEnsureReady(void)
{
    osCallOnce(&WinsockOnce, initWinsockOnce);
    return Ws.Ready;
}

static bool ensureNetInit(int32_t* OutErr)
{
    if (!palNetEnsureReady())
    {
        palSetErr(OutErr, (int32_t)ERROR_NOT_SUPPORTED);
        return false;
    }
    return true;
}

static int32_t netLastError(void)
{
    return Ws.WsaGetLastError != NULL ? (int32_t)Ws.WsaGetLastError() : (int32_t)GetLastError();
}

static SOCKET openWinSocket(int Family, int Type, int Proto)
{
    if (Ws.WsaSocketW != NULL)
    {
#ifndef WSA_FLAG_NO_HANDLE_INHERIT
#define WSA_FLAG_NO_HANDLE_INHERIT 0x80
#endif
        SOCKET S = Ws.WsaSocketW(Family, Type, Proto, NULL, 0U, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
        if (S != INVALID_SOCKET)
        {
            return S;
        }
        const int Err = netLastError();
        if (Err == WSAEPROTOTYPE || Err == WSAEINVAL)
        {
            S = Ws.WsaSocketW(Family, Type, Proto, NULL, 0U, WSA_FLAG_OVERLAPPED);
            if (S != INVALID_SOCKET)
            {
                (void)SetHandleInformation((HANDLE)S, HANDLE_FLAG_INHERIT, 0);
            }
            return S;
        }
        return INVALID_SOCKET;
    }
    SOCKET S = Ws.Socket(Family, Type, Proto);
    if (S != INVALID_SOCKET)
    {
        (void)SetHandleInformation((HANDLE)S, HANDLE_FLAG_INHERIT, 0);
    }
    return S;
}

bool palNetCreateLoopbackPair(int64_t* OutReadSock, int64_t* OutWriteSock)
{
    if (OutReadSock == NULL || OutWriteSock == NULL || !palNetEnsureReady())
    {
        return false;
    }
    *OutReadSock = -1;
    *OutWriteSock = -1;

    SOCKET Listener = openWinSocket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (Listener == INVALID_SOCKET)
    {
        return false;
    }
    struct sockaddr_in LoopAddr;
    memset(&LoopAddr, 0, sizeof(LoopAddr));
    LoopAddr.sin_family = AF_INET;
    LoopAddr.sin_addr.s_addr = 0x0100007FUL; // 127.0.0.1 in network byte order (little-endian Windows)
    LoopAddr.sin_port = 0;
    if (Ws.Bind(Listener, (const struct sockaddr*)&LoopAddr, (int)sizeof(LoopAddr)) != 0 || Ws.Listen(Listener, 1) != 0)
    {
        Ws.Closesocket(Listener);
        return false;
    }
    int AddrLen = (int)sizeof(LoopAddr);
    if (Ws.Getsockname(Listener, (struct sockaddr*)&LoopAddr, &AddrLen) != 0)
    {
        Ws.Closesocket(Listener);
        return false;
    }

    SOCKET Writer = openWinSocket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (Writer == INVALID_SOCKET)
    {
        Ws.Closesocket(Listener);
        return false;
    }
    if (Ws.Connect(Writer, (const struct sockaddr*)&LoopAddr, AddrLen) != 0)
    {
        Ws.Closesocket(Writer);
        Ws.Closesocket(Listener);
        return false;
    }
    struct sockaddr_in WriterLocal;
    memset(&WriterLocal, 0, sizeof(WriterLocal));
    int WriterLen = (int)sizeof(WriterLocal);
    if (Ws.Getsockname(Writer, (struct sockaddr*)&WriterLocal, &WriterLen) != 0)
    {
        Ws.Closesocket(Writer);
        Ws.Closesocket(Listener);
        return false;
    }
    struct sockaddr_in PeerAddr;
    memset(&PeerAddr, 0, sizeof(PeerAddr));
    int PeerLen = (int)sizeof(PeerAddr);
    SOCKET Reader = Ws.Accept(Listener, (struct sockaddr*)&PeerAddr, &PeerLen);
    Ws.Closesocket(Listener);
    if (Reader == INVALID_SOCKET)
    {
        Ws.Closesocket(Writer);
        return false;
    }
    (void)SetHandleInformation((HANDLE)Reader, HANDLE_FLAG_INHERIT, 0);
    if (PeerAddr.sin_family != AF_INET || PeerAddr.sin_addr.s_addr != WriterLocal.sin_addr.s_addr || PeerAddr.sin_port != WriterLocal.sin_port)
    {
        Ws.Closesocket(Reader);
        Ws.Closesocket(Writer);
        return false;
    }
    int One = 1;
    (void)Ws.Setsockopt(Writer, IPPROTO_TCP, TCP_NODELAY, (const char*)&One, (int)sizeof(One));
    u_long NonBlock = 1UL;
    if (Ws.Ioctlsocket(Reader, FIONBIO, &NonBlock) != 0 || Ws.Ioctlsocket(Writer, FIONBIO, &NonBlock) != 0)
    {
        Ws.Closesocket(Reader);
        Ws.Closesocket(Writer);
        return false;
    }
    *OutReadSock = (int64_t)Reader;
    *OutWriteSock = (int64_t)Writer;
    return true;
}

void palNetWakeLoopback(int64_t WriteSock)
{
    if (WriteSock < 0 || !palNetEnsureReady())
    {
        return;
    }
    const char Byte = 1;
    (void)Ws.Send((SOCKET)WriteSock, &Byte, 1, 0);
}

void palNetDrainLoopback(int64_t ReadSock)
{
    if (ReadSock < 0 || !palNetEnsureReady())
    {
        return;
    }
    char Sink[64];
    for (;;)
    {
        const int N = Ws.Recv((SOCKET)ReadSock, Sink, (int)sizeof(Sink), 0);
        if (N <= 0)
        {
            break;
        }
    }
}

typedef struct InkWinDynFdSet
{
        u_int fd_count;
        SOCKET fd_array[1];
} InkWinDynFdSet;

static InkWinDynFdSet* winAllocFdSet(uint32_t Cap)
{
    const size_t Slots = Cap == 0U ? 1U : (size_t)Cap;
    if (Slots > (SIZE_MAX - sizeof(InkWinDynFdSet)) / sizeof(SOCKET))
    {
        return NULL;
    }
    InkWinDynFdSet* Set = (InkWinDynFdSet*)malloc(sizeof(InkWinDynFdSet) + (Slots - 1U) * sizeof(SOCKET));
    if (Set != NULL)
    {
        Set->fd_count = 0U;
    }
    return Set;
}

static bool winFdSetContains(const InkWinDynFdSet* Set, SOCKET S)
{
    if (Set == NULL)
    {
        return false;
    }
    for (u_int I = 0U; I < Set->fd_count; ++I)
    {
        if (Set->fd_array[I] == S)
        {
            return true;
        }
    }
    return false;
}

// Use Winsock select(read, write, except) with dynamically sized fd_sets instead of WSAPoll so
// refused non-blocking connect() sockets always report POLLERR via exceptfds across all Windows versions.
int32_t palNetWsaPollMany(void* PfdsRaw, uint32_t Count, int32_t TimeoutMs, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (!ensureNetInit(OutErr))
    {
        return -1;
    }
    if (Count == 0U)
    {
        return 0;
    }
    WSAPOLLFD* Pfds = (WSAPOLLFD*)PfdsRaw;
    struct
    {
            u_int fd_count;
            SOCKET fd_array[64];
    } StackRd, StackWr, StackEx;

    InkWinDynFdSet* Rd = (Count <= 64U) ? (InkWinDynFdSet*)&StackRd : winAllocFdSet(Count);
    InkWinDynFdSet* Wr = (Count <= 64U) ? (InkWinDynFdSet*)&StackWr : winAllocFdSet(Count);
    InkWinDynFdSet* Ex = (Count <= 64U) ? (InkWinDynFdSet*)&StackEx : winAllocFdSet(Count);
    if (Rd == NULL || Wr == NULL || Ex == NULL)
    {
        if (Count > 64U)
        {
            free(Rd);
            free(Wr);
            free(Ex);
        }
        palSetErr(OutErr, INK_OS_ENOMEM);
        return -1;
    }
    Rd->fd_count = 0U;
    Wr->fd_count = 0U;
    Ex->fd_count = 0U;

    uint32_t InvalidCount = 0U;
    for (uint32_t I = 0U; I < Count; ++I)
    {
        Pfds[I].revents = 0;
        if (Pfds[I].fd == INVALID_SOCKET)
        {
            Pfds[I].revents = POLLNVAL;
            ++InvalidCount;
            continue;
        }
        if ((Pfds[I].events & POLLRDNORM) != 0)
        {
            Rd->fd_array[Rd->fd_count++] = Pfds[I].fd;
        }
        if ((Pfds[I].events & POLLWRNORM) != 0)
        {
            Wr->fd_array[Wr->fd_count++] = Pfds[I].fd;
            Ex->fd_array[Ex->fd_count++] = Pfds[I].fd;
        }
    }
    if (InvalidCount > 0U)
    {
        if (Count > 64U)
        {
            free(Rd);
            free(Wr);
            free(Ex);
        }
        return (int32_t)InvalidCount;
    }
    if (Rd->fd_count == 0U && Wr->fd_count == 0U && Ex->fd_count == 0U)
    {
        if (Count > 64U)
        {
            free(Rd);
            free(Wr);
            free(Ex);
        }
        return 0;
    }

    struct timeval Tv;
    struct timeval* TvPtr = NULL;
    if (TimeoutMs >= 0)
    {
        Tv.tv_sec = TimeoutMs / 1000;
        Tv.tv_usec = (TimeoutMs % 1000) * 1000;
        TvPtr = &Tv;
    }
    const int Rc = Ws.Select(0, Rd->fd_count > 0U ? (fd_set*)Rd : NULL, Wr->fd_count > 0U ? (fd_set*)Wr : NULL, Ex->fd_count > 0U ? (fd_set*)Ex : NULL, TvPtr);
    if (Rc < 0)
    {
        const int32_t Err = netLastError();
        if (Count > 64U)
        {
            free(Rd);
            free(Wr);
            free(Ex);
        }
        palSetErr(OutErr, Err);
        return -1;
    }
    int32_t ReadyCount = 0;
    if (Rc > 0)
    {
        for (uint32_t I = 0U; I < Count; ++I)
        {
            SHORT Rev = 0;
            if ((Pfds[I].events & POLLRDNORM) != 0 && winFdSetContains(Rd, Pfds[I].fd))
            {
                Rev |= POLLRDNORM;
            }
            if ((Pfds[I].events & POLLWRNORM) != 0)
            {
                if (winFdSetContains(Wr, Pfds[I].fd))
                {
                    Rev |= POLLWRNORM;
                }
                if (winFdSetContains(Ex, Pfds[I].fd))
                {
                    Rev |= POLLERR;
                }
            }
            Pfds[I].revents = Rev;
            if (Rev != 0)
            {
                ++ReadyCount;
            }
        }
    }
    if (Count > 64U)
    {
        free(Rd);
        free(Wr);
        free(Ex);
    }
    return ReadyCount;
}

static uint16_t netHtons(uint16_t Host)
{
    return (uint16_t)(((Host & 0x00FFU) << 8U) | ((Host & 0xFF00U) >> 8U));
}

static uint16_t netNtohs(uint16_t Net)
{
    return netHtons(Net);
}

typedef SOCKET InkSock;
#define INK_INVALID_SOCK INVALID_SOCKET
typedef int InkSockLen;
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

bool palNetEnsureReady(void)
{
    return true;
}

static bool ensureNetInit(int32_t* OutErr)
{
    (void)OutErr;
    return true;
}

static int32_t netLastError(void)
{
    return errno;
}

static uint16_t netHtons(uint16_t Host)
{
    return htons(Host);
}

static uint16_t netNtohs(uint16_t Net)
{
    return ntohs(Net);
}

typedef int InkSock;
#define INK_INVALID_SOCK (-1)
typedef socklen_t InkSockLen;

static int posixSendFlags(void)
{
#ifdef MSG_NOSIGNAL
    return MSG_NOSIGNAL;
#else
    return 0;
#endif
}
#endif

static inline InkSock palI64ToSock(int64_t Raw)
{
    if (Raw < 0)
    {
        return INK_INVALID_SOCK;
    }
#if defined(_WIN32)
    return (InkSock)Raw;
#else
    return palI64ToPosixFd(Raw);
#endif
}

#if !defined(_WIN32)
static void posixConfigureNewSocket(InkSock S, bool HasCloexec)
{
    if (!HasCloexec)
    {
        palSetCloexec(S);
    }
#ifdef SO_NOSIGPIPE
    int One = 1;
    (void)setsockopt(S, SOL_SOCKET, SO_NOSIGPIPE, &One, (socklen_t)sizeof(One));
#elif !defined(MSG_NOSIGNAL)
    palIgnoreSigpipeOnce();
#endif
}
#endif

static InkSock openSocket(int Family, int Type, int Proto)
{
#if defined(_WIN32)
    return openWinSocket(Family, Type, Proto);
#else
    int SockType = Type;
    bool HasCloexec = false;
#ifdef SOCK_CLOEXEC
    SockType |= SOCK_CLOEXEC;
    HasCloexec = true;
#endif
    InkSock S = socket(Family, SockType, Proto);
    if (S != INK_INVALID_SOCK)
    {
        posixConfigureNewSocket(S, HasCloexec);
    }
    return S;
#endif
}

static InkSockLen fillSockAddr(const uint8_t* IpBytes, uint8_t IsV6, uint16_t Port, struct sockaddr_storage* Storage)
{
    memset(Storage, 0, sizeof(*Storage));
    if (IsV6 != 0U)
    {
        struct sockaddr_in6* Sa6 = (struct sockaddr_in6*)Storage;
        Sa6->sin6_family = AF_INET6;
        Sa6->sin6_port = netHtons(Port);
        memcpy(&Sa6->sin6_addr, IpBytes, 16U);
        return (InkSockLen)sizeof(struct sockaddr_in6);
    }
    struct sockaddr_in* Sa4 = (struct sockaddr_in*)Storage;
    Sa4->sin_family = AF_INET;
    Sa4->sin_port = netHtons(Port);
    memcpy(&Sa4->sin_addr, IpBytes, 4U);
    return (InkSockLen)sizeof(struct sockaddr_in);
}

static bool extractSockAddr(const struct sockaddr_storage* Storage, uint8_t* OutIp, uint8_t* OutIsV6, uint16_t* OutPort)
{
    if (Storage->ss_family == AF_INET)
    {
        const struct sockaddr_in* Sa4 = (const struct sockaddr_in*)Storage;
        if (OutIp != NULL)
        {
            memset(OutIp, 0, 16U);
            memcpy(OutIp, &Sa4->sin_addr, 4U);
        }
        if (OutIsV6 != NULL)
        {
            *OutIsV6 = 0U;
        }
        if (OutPort != NULL)
        {
            *OutPort = netNtohs(Sa4->sin_port);
        }
        return true;
    }
    if (Storage->ss_family == AF_INET6)
    {
        const struct sockaddr_in6* Sa6 = (const struct sockaddr_in6*)Storage;
        if (OutIp != NULL)
        {
            memcpy(OutIp, &Sa6->sin6_addr, 16U);
        }
        if (OutIsV6 != NULL)
        {
            *OutIsV6 = 1U;
        }
        if (OutPort != NULL)
        {
            *OutPort = netNtohs(Sa6->sin6_port);
        }
        return true;
    }
    return false;
}

static void closeSockRaw(InkSock S)
{
#if defined(_WIN32)
    Ws.Closesocket(S);
#else
    close(S);
#endif
}

int64_t __ink_net_tcp_listen(const uint8_t* IpBytes, uint8_t IsV6, uint16_t Port, int32_t Backlog, uint16_t* OutBoundPort, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (!ensureNetInit(OutErr))
    {
        return -1;
    }
    if (IpBytes == NULL)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
    const int Family = IsV6 != 0U ? AF_INET6 : AF_INET;
    InkSock S = openSocket(Family, SOCK_STREAM, IPPROTO_TCP);
    if (S == INK_INVALID_SOCK)
    {
        palSetErr(OutErr, netLastError());
        return -1;
    }
#if !defined(_WIN32)
    // On POSIX, SO_REUSEADDR permits rebinding TIME_WAIT sockets without hijacking active listeners.
    int One = 1;
    (void)setsockopt(S, SOL_SOCKET, SO_REUSEADDR, &One, (socklen_t)sizeof(One));
#endif
    struct sockaddr_storage Addr;
    const InkSockLen AddrLen = fillSockAddr(IpBytes, IsV6, Port, &Addr);
#if defined(_WIN32)
    if (Ws.Bind(S, (const struct sockaddr*)&Addr, AddrLen) != 0 || Ws.Listen(S, Backlog > 0 ? Backlog : 128) != 0)
#else
    if (bind(S, (const struct sockaddr*)&Addr, AddrLen) != 0 || listen(S, Backlog > 0 ? Backlog : 128) != 0)
#endif
    {
        palSetErr(OutErr, netLastError());
        closeSockRaw(S);
        return -1;
    }
    if (OutBoundPort != NULL)
    {
        struct sockaddr_storage Bound;
        memset(&Bound, 0, sizeof(Bound));
        InkSockLen BoundLen = (InkSockLen)sizeof(Bound);
#if defined(_WIN32)
        if (Ws.Getsockname(S, (struct sockaddr*)&Bound, &BoundLen) == 0)
#else
        if (getsockname(S, (struct sockaddr*)&Bound, &BoundLen) == 0)
#endif
        {
            extractSockAddr(&Bound, NULL, NULL, OutBoundPort);
        }
    }
    return (int64_t)S;
}

int64_t __ink_net_tcp_accept(int64_t Listener, uint8_t* OutPeerIp, uint8_t* OutPeerIsV6, uint16_t* OutPeerPort, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (!ensureNetInit(OutErr))
    {
        return -1;
    }
    const InkSock ListenSock = palI64ToSock(Listener);
    if (ListenSock == INK_INVALID_SOCK)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
    struct sockaddr_storage Peer;
    memset(&Peer, 0, sizeof(Peer));
    InkSockLen PeerLen = (InkSockLen)sizeof(Peer);
#if defined(_WIN32)
    InkSock Client = Ws.Accept(ListenSock, (struct sockaddr*)&Peer, &PeerLen);
    if (Client != INK_INVALID_SOCK)
    {
        (void)SetHandleInformation((HANDLE)Client, HANDLE_FLAG_INHERIT, 0);
    }
#else
    InkSock Client = -1;
    bool HasCloexec = false;
    do
    {
#if defined(__linux__) && defined(SOCK_CLOEXEC)
        Client = accept4(ListenSock, (struct sockaddr*)&Peer, &PeerLen, SOCK_CLOEXEC);
        HasCloexec = true;
#else
        Client = accept(ListenSock, (struct sockaddr*)&Peer, &PeerLen);
#endif
    } while (Client < 0 && errno == EINTR);
    if (Client >= 0)
    {
        posixConfigureNewSocket(Client, HasCloexec);
    }
#endif
    if (Client == INK_INVALID_SOCK)
    {
        palSetErr(OutErr, netLastError());
        return -1;
    }
    extractSockAddr(&Peer, OutPeerIp, OutPeerIsV6, OutPeerPort);
    return (int64_t)Client;
}

int64_t __ink_net_tcp_connect_start(const uint8_t* IpBytes, uint8_t IsV6, uint16_t Port, uint8_t* OutConnected, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (OutConnected != NULL)
    {
        *OutConnected = 0U;
    }
    if (!ensureNetInit(OutErr))
    {
        return -1;
    }
    if (IpBytes == NULL)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
    const int Family = IsV6 != 0U ? AF_INET6 : AF_INET;
    InkSock S = openSocket(Family, SOCK_STREAM, IPPROTO_TCP);
    if (S == INK_INVALID_SOCK)
    {
        palSetErr(OutErr, netLastError());
        return -1;
    }
    if (__ink_net_sock_set_nonblocking((int64_t)S, 1U, OutErr) != 0)
    {
        closeSockRaw(S);
        return -1;
    }
    struct sockaddr_storage Addr;
    const InkSockLen AddrLen = fillSockAddr(IpBytes, IsV6, Port, &Addr);
#if defined(_WIN32)
    const int Rc = Ws.Connect(S, (const struct sockaddr*)&Addr, AddrLen);
    const int32_t Err = Rc != 0 ? netLastError() : 0;
    const bool InProgress = (Rc != 0 && (Err == WSAEWOULDBLOCK || Err == WSAEINPROGRESS));
#else
    const int Rc = connect(S, (const struct sockaddr*)&Addr, AddrLen);
    const int32_t Err = Rc != 0 ? netLastError() : 0;
    const bool InProgress = (Rc != 0 && (Err == EINPROGRESS || Err == EINTR));
#endif
    if (Rc == 0)
    {
        if (OutConnected != NULL)
        {
            *OutConnected = 1U;
        }
        return (int64_t)S;
    }
    if (InProgress)
    {
        return (int64_t)S;
    }
    palSetErr(OutErr, Err);
    closeSockRaw(S);
    return -1;
}

int32_t __ink_net_tcp_connect_finish(int64_t Sock, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (!ensureNetInit(OutErr))
    {
        return -1;
    }
    const InkSock S = palI64ToSock(Sock);
    if (S == INK_INVALID_SOCK)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
    int SoErr = 0;
    InkSockLen SoLen = (InkSockLen)sizeof(SoErr);
#if defined(_WIN32)
    if (Ws.Getsockopt(S, SOL_SOCKET, SO_ERROR, (char*)&SoErr, &SoLen) != 0)
#else
    if (getsockopt(S, SOL_SOCKET, SO_ERROR, &SoErr, &SoLen) != 0)
#endif
    {
        palSetErr(OutErr, netLastError());
        return -1;
    }
    if (SoErr != 0)
    {
        palSetErr(OutErr, SoErr);
        return -1;
    }
    return 0;
}

int64_t __ink_net_tcp_connect(const uint8_t* IpBytes, uint8_t IsV6, uint16_t Port, uint64_t TimeoutMs, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (!ensureNetInit(OutErr))
    {
        return -1;
    }
    if (IpBytes == NULL)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
    if (TimeoutMs > 0U)
    {
        uint8_t Connected = 0U;
        const int64_t S = __ink_net_tcp_connect_start(IpBytes, IsV6, Port, &Connected, OutErr);
        if (S < 0)
        {
            return -1;
        }
        if (Connected == 0U)
        {
#if defined(_WIN32)
            // Use select(write + except) so non-blocking connect failures report immediately on all Windows versions.
            fd_set WriteFds;
            fd_set ExceptFds;
            FD_ZERO(&WriteFds);
            FD_ZERO(&ExceptFds);
            FD_SET((SOCKET)S, &WriteFds);
            FD_SET((SOCKET)S, &ExceptFds);
            struct timeval Tv;
            const uint64_t ClampedMs = TimeoutMs > 0x7FFFFFFFULL ? 0x7FFFFFFFULL : TimeoutMs;
            Tv.tv_sec = (long)(ClampedMs / 1000ULL);
            Tv.tv_usec = (long)((ClampedMs % 1000ULL) * 1000ULL);
            const int Ready = Ws.Select(0, NULL, &WriteFds, &ExceptFds, &Tv);
            if (Ready <= 0)
            {
                palSetErr(OutErr, Ready == 0 ? WSAETIMEDOUT : netLastError());
                closeSockRaw((InkSock)S);
                return -1;
            }
#else
            uint32_t Revents = 0U;
            int32_t PollErr = 0;
            const int32_t TimeoutI32 = TimeoutMs > 0x7FFFFFFFULL ? 0x7FFFFFFF : (int32_t)TimeoutMs;
            const int32_t Ready = palNetPollOnce(S, INK_POLL_EVENT_WRITE, TimeoutI32, &Revents, &PollErr);
            if (Ready <= 0)
            {
                palSetErr(OutErr, Ready == 0 ? ETIMEDOUT : PollErr);
                closeSockRaw((InkSock)S);
                return -1;
            }
#endif
            if (__ink_net_tcp_connect_finish(S, OutErr) != 0)
            {
                closeSockRaw((InkSock)S);
                return -1;
            }
        }
        if (__ink_net_sock_set_nonblocking(S, 0U, OutErr) != 0)
        {
            closeSockRaw((InkSock)S);
            return -1;
        }
        return S;
    }

    const int Family = IsV6 != 0U ? AF_INET6 : AF_INET;
    InkSock S = openSocket(Family, SOCK_STREAM, IPPROTO_TCP);
    if (S == INK_INVALID_SOCK)
    {
        palSetErr(OutErr, netLastError());
        return -1;
    }
    struct sockaddr_storage Addr;
    const InkSockLen AddrLen = fillSockAddr(IpBytes, IsV6, Port, &Addr);
#if defined(_WIN32)
    if (Ws.Connect(S, (const struct sockaddr*)&Addr, AddrLen) != 0)
    {
        palSetErr(OutErr, netLastError());
        closeSockRaw(S);
        return -1;
    }
#else
    if (connect(S, (const struct sockaddr*)&Addr, AddrLen) != 0)
    {
        const int Err = errno;
        if (Err == EINTR)
        {
            uint32_t Revents = 0U;
            int32_t PollErr = 0;
            const int32_t Ready = palNetPollOnce((int64_t)S, INK_POLL_EVENT_WRITE, -1, &Revents, &PollErr);
            if (Ready <= 0)
            {
                palSetErr(OutErr, PollErr != 0 ? PollErr : EINTR);
                closeSockRaw(S);
                return -1;
            }
            if (__ink_net_tcp_connect_finish((int64_t)S, OutErr) != 0)
            {
                closeSockRaw(S);
                return -1;
            }
            return (int64_t)S;
        }
        palSetErr(OutErr, Err);
        closeSockRaw(S);
        return -1;
    }
#endif
    return (int64_t)S;
}

ptrdiff_t __ink_net_sock_read(int64_t Sock, uint8_t* Buf, size_t Len, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (Len == 0U)
    {
        return 0;
    }
    if (!ensureNetInit(OutErr))
    {
        return -1;
    }
    const InkSock S = palI64ToSock(Sock);
    if (S == INK_INVALID_SOCK || Buf == NULL)
    {
        palSetErr(OutErr, S == INK_INVALID_SOCK ? INK_OS_EBADF : INK_OS_EINVAL);
        return -1;
    }
#if defined(_WIN32)
    const int Chunk = Len > 0x7FFFFFFFU ? 0x7FFFFFFF : (int)Len;
    const int N = Ws.Recv(S, (char*)Buf, Chunk, 0);
    if (N < 0)
    {
        palSetErr(OutErr, netLastError());
        return -1;
    }
    return (ptrdiff_t)N;
#else
    const size_t Chunk = Len > (size_t)INT_MAX ? (size_t)INT_MAX : Len;
    for (;;)
    {
        const ssize_t N = recv(S, Buf, Chunk, 0);
        if (N < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            palSetErr(OutErr, errno);
            return -1;
        }
        return (ptrdiff_t)N;
    }
#endif
}

ptrdiff_t __ink_net_sock_write(int64_t Sock, const uint8_t* Buf, size_t Len, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (Len == 0U)
    {
        return 0;
    }
    if (!ensureNetInit(OutErr))
    {
        return -1;
    }
    const InkSock S = palI64ToSock(Sock);
    if (S == INK_INVALID_SOCK || Buf == NULL)
    {
        palSetErr(OutErr, S == INK_INVALID_SOCK ? INK_OS_EBADF : INK_OS_EINVAL);
        return -1;
    }
#if defined(_WIN32)
    const int Chunk = Len > 0x7FFFFFFFU ? 0x7FFFFFFF : (int)Len;
    const int N = Ws.Send(S, (const char*)Buf, Chunk, 0);
    if (N < 0)
    {
        palSetErr(OutErr, netLastError());
        return -1;
    }
    return (ptrdiff_t)N;
#else
    const size_t Chunk = Len > (size_t)INT_MAX ? (size_t)INT_MAX : Len;
    for (;;)
    {
        const ssize_t N = send(S, Buf, Chunk, posixSendFlags());
        if (N < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            palSetErr(OutErr, errno);
            return -1;
        }
        return (ptrdiff_t)N;
    }
#endif
}

int32_t __ink_net_sock_shutdown(int64_t Sock, uint32_t How, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (!ensureNetInit(OutErr))
    {
        return -1;
    }
    const InkSock S = palI64ToSock(Sock);
    if (S == INK_INVALID_SOCK || How > 2U)
    {
        palSetErr(OutErr, S == INK_INVALID_SOCK ? INK_OS_EBADF : INK_OS_EINVAL);
        return -1;
    }
#if defined(_WIN32)
    const int Mode = How == 0U ? SD_RECEIVE : (How == 1U ? SD_SEND : SD_BOTH);
    if (Ws.Shutdown(S, Mode) != 0)
#else
    const int Mode = How == 0U ? SHUT_RD : (How == 1U ? SHUT_WR : SHUT_RDWR);
    if (shutdown(S, Mode) != 0)
#endif
    {
        palSetErr(OutErr, netLastError());
        return -1;
    }
    return 0;
}

void palNetCloseRawNoReactor(int64_t Sock)
{
    if (!palNetEnsureReady())
    {
        return;
    }
    const InkSock S = palI64ToSock(Sock);
    if (S == INK_INVALID_SOCK)
    {
        return;
    }
    closeSockRaw(S);
}

void __ink_net_sock_close(int64_t Sock)
{
    if (!palNetEnsureReady())
    {
        return;
    }
    const InkSock S = palI64ToSock(Sock);
    if (S == INK_INVALID_SOCK)
    {
        return;
    }
    // Wake and detach any reactor entries waiting on this socket before closing the OS handle/fd
    // so epoll/kqueue/select waiters never hang indefinitely or race with FD reuse.
    inkReactorNotifySocketClosing(Sock);
    closeSockRaw(S);
}

int32_t __ink_net_sock_local_addr(int64_t Sock, uint8_t* OutIp, uint8_t* OutIsV6, uint16_t* OutPort, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (!ensureNetInit(OutErr))
    {
        return -1;
    }
    const InkSock S = palI64ToSock(Sock);
    if (S == INK_INVALID_SOCK)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
    struct sockaddr_storage Addr;
    memset(&Addr, 0, sizeof(Addr));
    InkSockLen Len = (InkSockLen)sizeof(Addr);
#if defined(_WIN32)
    if (Ws.Getsockname(S, (struct sockaddr*)&Addr, &Len) != 0)
#else
    if (getsockname(S, (struct sockaddr*)&Addr, &Len) != 0)
#endif
    {
        palSetErr(OutErr, netLastError());
        return -1;
    }
    if (!extractSockAddr(&Addr, OutIp, OutIsV6, OutPort))
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
    return 0;
}

int32_t __ink_net_sock_peer_addr(int64_t Sock, uint8_t* OutIp, uint8_t* OutIsV6, uint16_t* OutPort, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (!ensureNetInit(OutErr))
    {
        return -1;
    }
    const InkSock S = palI64ToSock(Sock);
    if (S == INK_INVALID_SOCK)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
    struct sockaddr_storage Addr;
    memset(&Addr, 0, sizeof(Addr));
    InkSockLen Len = (InkSockLen)sizeof(Addr);
#if defined(_WIN32)
    if (Ws.Getpeername(S, (struct sockaddr*)&Addr, &Len) != 0)
#else
    if (getpeername(S, (struct sockaddr*)&Addr, &Len) != 0)
#endif
    {
        palSetErr(OutErr, netLastError());
        return -1;
    }
    if (!extractSockAddr(&Addr, OutIp, OutIsV6, OutPort))
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
    return 0;
}

int32_t __ink_net_sock_set_nodelay(int64_t Sock, uint8_t On, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (!ensureNetInit(OutErr))
    {
        return -1;
    }
    const InkSock S = palI64ToSock(Sock);
    if (S == INK_INVALID_SOCK)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
    int Val = On != 0U ? 1 : 0;
#if defined(_WIN32)
    if (Ws.Setsockopt(S, IPPROTO_TCP, TCP_NODELAY, (const char*)&Val, (int)sizeof(Val)) != 0)
#else
    if (setsockopt(S, IPPROTO_TCP, TCP_NODELAY, &Val, (socklen_t)sizeof(Val)) != 0)
#endif
    {
        palSetErr(OutErr, netLastError());
        return -1;
    }
    return 0;
}

int32_t __ink_net_sock_set_nonblocking(int64_t Sock, uint8_t On, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (!ensureNetInit(OutErr))
    {
        return -1;
    }
    const InkSock S = palI64ToSock(Sock);
    if (S == INK_INVALID_SOCK)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
#if defined(_WIN32)
    u_long Mode = On != 0U ? 1UL : 0UL;
    if (Ws.Ioctlsocket(S, FIONBIO, &Mode) != 0)
    {
        palSetErr(OutErr, netLastError());
        return -1;
    }
    return 0;
#else
    const int Flags = fcntl(S, F_GETFL, 0);
    if (Flags < 0)
    {
        palSetErr(OutErr, errno);
        return -1;
    }
    const int Next = On != 0U ? (Flags | O_NONBLOCK) : (Flags & ~O_NONBLOCK);
    if (fcntl(S, F_SETFL, Next) != 0)
    {
        palSetErr(OutErr, errno);
        return -1;
    }
    return 0;
#endif
}

int32_t __ink_net_sock_set_timeout(int64_t Sock, uint8_t IsRead, uint64_t Millis, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (!ensureNetInit(OutErr))
    {
        return -1;
    }
    const InkSock S = palI64ToSock(Sock);
    if (S == INK_INVALID_SOCK)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
    const int Opt = IsRead != 0U ? SO_RCVTIMEO : SO_SNDTIMEO;
#if defined(_WIN32)
    DWORD Val = Millis > 0xFFFFFFFFULL ? 0xFFFFFFFFU : (DWORD)Millis;
    if (Ws.Setsockopt(S, SOL_SOCKET, Opt, (const char*)&Val, (int)sizeof(Val)) != 0)
#else
    const uint64_t RawSecs = Millis / INK_MS_PER_SEC;
    // macOS XNU rejects tv_sec * hz > INT32_MAX with EDOM; clamp safely to 100M seconds (~3.17 years) on macOS.
#if defined(__APPLE__)
    const uint64_t MaxSecs = 100000000ULL;
#else
    const uint64_t MaxSecs = (uint64_t)INT32_MAX;
#endif
    struct timeval Tv;
    if (RawSecs > MaxSecs)
    {
        Tv.tv_sec = (time_t)MaxSecs;
        Tv.tv_usec = 0;
    }
    else
    {
        Tv.tv_sec = (time_t)RawSecs;
        Tv.tv_usec = (suseconds_t)((Millis % INK_MS_PER_SEC) * 1000ULL);
    }
    if (setsockopt(S, SOL_SOCKET, Opt, &Tv, (socklen_t)sizeof(Tv)) != 0)
#endif
    {
        palSetErr(OutErr, netLastError());
        return -1;
    }
    return 0;
}

int64_t __ink_net_udp_bind(const uint8_t* IpBytes, uint8_t IsV6, uint16_t Port, uint16_t* OutBoundPort, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (!ensureNetInit(OutErr))
    {
        return -1;
    }
    if (IpBytes == NULL)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
    const int Family = IsV6 != 0U ? AF_INET6 : AF_INET;
    InkSock S = openSocket(Family, SOCK_DGRAM, IPPROTO_UDP);
    if (S == INK_INVALID_SOCK)
    {
        palSetErr(OutErr, netLastError());
        return -1;
    }
    struct sockaddr_storage Addr;
    const InkSockLen AddrLen = fillSockAddr(IpBytes, IsV6, Port, &Addr);
#if defined(_WIN32)
    if (Ws.Bind(S, (const struct sockaddr*)&Addr, AddrLen) != 0)
#else
    if (bind(S, (const struct sockaddr*)&Addr, AddrLen) != 0)
#endif
    {
        palSetErr(OutErr, netLastError());
        closeSockRaw(S);
        return -1;
    }
    if (OutBoundPort != NULL)
    {
        struct sockaddr_storage Bound;
        memset(&Bound, 0, sizeof(Bound));
        InkSockLen BoundLen = (InkSockLen)sizeof(Bound);
#if defined(_WIN32)
        if (Ws.Getsockname(S, (struct sockaddr*)&Bound, &BoundLen) == 0)
#else
        if (getsockname(S, (struct sockaddr*)&Bound, &BoundLen) == 0)
#endif
        {
            extractSockAddr(&Bound, NULL, NULL, OutBoundPort);
        }
    }
    return (int64_t)S;
}

ptrdiff_t __ink_net_udp_send_to(int64_t Sock, const uint8_t* Buf, size_t Len, const uint8_t* IpBytes, uint8_t IsV6, uint16_t Port, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (!ensureNetInit(OutErr))
    {
        return -1;
    }
    const InkSock S = palI64ToSock(Sock);
    if (S == INK_INVALID_SOCK || IpBytes == NULL || (Len > 0U && Buf == NULL))
    {
        palSetErr(OutErr, S == INK_INVALID_SOCK ? INK_OS_EBADF : INK_OS_EINVAL);
        return -1;
    }
    uint8_t DummyByte = 0U;
    const uint8_t* SafeBuf = Buf != NULL ? Buf : &DummyByte;
    struct sockaddr_storage Addr;
    const InkSockLen AddrLen = fillSockAddr(IpBytes, IsV6, Port, &Addr);
#if defined(_WIN32)
    const int Chunk = Len > 0x7FFFFFFFU ? 0x7FFFFFFF : (int)Len;
    const int N = Ws.SendTo(S, (const char*)SafeBuf, Chunk, 0, (const struct sockaddr*)&Addr, AddrLen);
    if (N < 0)
    {
        palSetErr(OutErr, netLastError());
        return -1;
    }
    return (ptrdiff_t)N;
#else
    const size_t Chunk = Len > (size_t)INT_MAX ? (size_t)INT_MAX : Len;
    for (;;)
    {
        const ssize_t N = sendto(S, SafeBuf, Chunk, posixSendFlags(), (const struct sockaddr*)&Addr, AddrLen);
        if (N < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            palSetErr(OutErr, errno);
            return -1;
        }
        return (ptrdiff_t)N;
    }
#endif
}

ptrdiff_t __ink_net_udp_recv_from(int64_t Sock, uint8_t* Buf, size_t Len, uint8_t* OutIp, uint8_t* OutIsV6, uint16_t* OutPort, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (!ensureNetInit(OutErr))
    {
        return -1;
    }
    const InkSock S = palI64ToSock(Sock);
    if (S == INK_INVALID_SOCK || (Len > 0U && Buf == NULL))
    {
        palSetErr(OutErr, S == INK_INVALID_SOCK ? INK_OS_EBADF : INK_OS_EINVAL);
        return -1;
    }
    uint8_t DummyByte = 0U;
    uint8_t* SafeBuf = Buf != NULL ? Buf : &DummyByte;
    struct sockaddr_storage Peer;
    memset(&Peer, 0, sizeof(Peer));
    InkSockLen PeerLen = (InkSockLen)sizeof(Peer);
#if defined(_WIN32)
    const int Chunk = Len > 0x7FFFFFFFU ? 0x7FFFFFFF : (int)Len;
    const int N = Ws.RecvFrom(S, (char*)SafeBuf, Chunk, 0, (struct sockaddr*)&Peer, &PeerLen);
    if (N < 0)
    {
        palSetErr(OutErr, netLastError());
        return -1;
    }
    extractSockAddr(&Peer, OutIp, OutIsV6, OutPort);
    return (ptrdiff_t)N;
#else
    const size_t Chunk = Len > (size_t)INT_MAX ? (size_t)INT_MAX : Len;
    for (;;)
    {
        const ssize_t N = recvfrom(S, SafeBuf, Chunk, 0, (struct sockaddr*)&Peer, &PeerLen);
        if (N < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            palSetErr(OutErr, errno);
            return -1;
        }
        extractSockAddr(&Peer, OutIp, OutIsV6, OutPort);
        return (ptrdiff_t)N;
    }
#endif
}

int32_t __ink_net_resolve_host(const uint8_t* HostPtr, size_t HostLen, uint16_t Port, uint8_t* OutIps, uint8_t* OutIsV6s, uint16_t* OutPorts, size_t MaxAddrs, size_t* OutCount, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (OutCount != NULL)
    {
        *OutCount = 0U;
    }
    if (!ensureNetInit(OutErr))
    {
        return -1;
    }
    if (HostPtr == NULL || HostLen == 0U || (MaxAddrs > 0U && (OutIps == NULL || OutIsV6s == NULL || OutPorts == NULL)))
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
    char PortStr[16];
    snprintf(PortStr, sizeof(PortStr), "%u", (unsigned)Port);

#if defined(_WIN32)
    wchar_t StackHost[260];
    int32_t ConvErr = 0;
    wchar_t* WideHost = palUtf8ToWideBuf(HostPtr, HostLen, StackHost, sizeof(StackHost) / sizeof(StackHost[0]), &ConvErr);
    if (WideHost == NULL)
    {
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
        return -1;
    }
    wchar_t WidePort[16];
    for (size_t I = 0U; I < sizeof(PortStr); ++I)
    {
        WidePort[I] = (wchar_t)(unsigned char)PortStr[I];
        if (PortStr[I] == '\0')
        {
            break;
        }
    }
    ADDRINFOW Hints;
    memset(&Hints, 0, sizeof(Hints));
    Hints.ai_family = AF_UNSPEC;
    Hints.ai_socktype = SOCK_STREAM;
    PADDRINFOW Res = NULL;
    const int Rc = Ws.GetAddrInfoW(WideHost, WidePort, &Hints, &Res);
    palFreeWideBuf(WideHost, StackHost);
    if (Rc != 0)
    {
        palSetErr(OutErr, Rc);
        return -1;
    }
    size_t Total = 0U;
    for (PADDRINFOW Cur = Res; Cur != NULL; Cur = Cur->ai_next)
    {
        if ((Cur->ai_family == AF_INET || Cur->ai_family == AF_INET6) && Cur->ai_addr != NULL && Cur->ai_addrlen <= sizeof(struct sockaddr_storage))
        {
            struct sockaddr_storage Tmp;
            memset(&Tmp, 0, sizeof(Tmp));
            memcpy(&Tmp, Cur->ai_addr, Cur->ai_addrlen);
            if (Total < MaxAddrs)
            {
                if (extractSockAddr(&Tmp, OutIps + Total * 16U, OutIsV6s + Total, OutPorts + Total))
                {
                    ++Total;
                }
            }
            else if (extractSockAddr(&Tmp, NULL, NULL, NULL))
            {
                ++Total;
            }
        }
    }
    Ws.FreeAddrInfoW(Res);
    if (OutCount != NULL)
    {
        *OutCount = Total;
    }
    return 0;
#else
    char StackHost[260];
    int32_t ConvErr = 0;
    char* Host = palUtf8ToCStrBuf(HostPtr, HostLen, StackHost, sizeof(StackHost), &ConvErr);
    if (Host == NULL)
    {
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
        return -1;
    }
    struct addrinfo Hints;
    memset(&Hints, 0, sizeof(Hints));
    Hints.ai_family = AF_UNSPEC;
    Hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* Res = NULL;
    const int Rc = getaddrinfo(Host, PortStr, &Hints, &Res);
    palFreeCStrBuf(Host, StackHost);
    if (Rc != 0)
    {
        int Mapped = ENOENT;
        if (Rc == EAI_SYSTEM && errno != 0)
        {
            Mapped = errno;
        }
        else if (Rc == EAI_MEMORY)
        {
            Mapped = ENOMEM;
        }
        else if (Rc == EAI_AGAIN)
        {
            Mapped = EAGAIN;
        }
        palSetErr(OutErr, Mapped);
        return -1;
    }
    size_t Total = 0U;
    for (struct addrinfo* Cur = Res; Cur != NULL; Cur = Cur->ai_next)
    {
        if ((Cur->ai_family == AF_INET || Cur->ai_family == AF_INET6) && Cur->ai_addr != NULL && Cur->ai_addrlen <= sizeof(struct sockaddr_storage))
        {
            struct sockaddr_storage Tmp;
            memset(&Tmp, 0, sizeof(Tmp));
            memcpy(&Tmp, Cur->ai_addr, Cur->ai_addrlen);
            if (Total < MaxAddrs)
            {
                if (extractSockAddr(&Tmp, OutIps + Total * 16U, OutIsV6s + Total, OutPorts + Total))
                {
                    ++Total;
                }
            }
            else if (extractSockAddr(&Tmp, NULL, NULL, NULL))
            {
                ++Total;
            }
        }
    }
    freeaddrinfo(Res);
    if (OutCount != NULL)
    {
        *OutCount = Total;
    }
    return 0;
#endif
}

int32_t palNetPollOnce(int64_t Sock, uint32_t Events, int32_t TimeoutMs, uint32_t* OutRevents, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (OutRevents != NULL)
    {
        *OutRevents = 0U;
    }
    if (!ensureNetInit(OutErr))
    {
        return -1;
    }
    const InkSock S = palI64ToSock(Sock);
    if (S == INK_INVALID_SOCK)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
    if (TimeoutMs < -1)
    {
        TimeoutMs = -1;
    }
#if defined(_WIN32)
    WSAPOLLFD Pfd;
    Pfd.fd = S;
    Pfd.events = 0;
    if ((Events & INK_POLL_EVENT_READ) != 0U)
    {
        Pfd.events |= POLLRDNORM;
    }
    if ((Events & INK_POLL_EVENT_WRITE) != 0U)
    {
        Pfd.events |= POLLWRNORM;
    }
    Pfd.revents = 0;
    const int32_t Rc = palNetWsaPollMany(&Pfd, 1U, TimeoutMs, OutErr);
    if (Rc < 0)
    {
        return -1;
    }
    uint32_t Out = 0U;
    if ((Pfd.revents & (POLLRDNORM | POLLHUP)) != 0)
    {
        Out |= INK_POLL_EVENT_READ;
    }
    if ((Pfd.revents & (POLLWRNORM | POLLHUP)) != 0)
    {
        Out |= INK_POLL_EVENT_WRITE;
    }
    if ((Pfd.revents & (POLLERR | POLLNVAL)) != 0)
    {
        Out |= INK_POLL_EVENT_ERR;
    }
    if (OutRevents != NULL)
    {
        *OutRevents = Out;
    }
    return Rc;
#else
    struct pollfd Pfd;
    Pfd.fd = S;
    Pfd.events = 0;
    if ((Events & INK_POLL_EVENT_READ) != 0U)
    {
        Pfd.events |= POLLIN;
    }
    if ((Events & INK_POLL_EVENT_WRITE) != 0U)
    {
        Pfd.events |= POLLOUT;
    }
    const uint64_t DeadlineNs = TimeoutMs > 0 ? osMonotonicNowNs() + (uint64_t)TimeoutMs * INK_NS_PER_MS : 0ULL;
    int RemMs = TimeoutMs;
    int Rc = 0;
    for (;;)
    {
        Pfd.revents = 0;
        Rc = poll(&Pfd, 1U, RemMs);
        if (Rc >= 0 || errno != EINTR)
        {
            break;
        }
        if (TimeoutMs > 0)
        {
            const uint64_t NowNs = osMonotonicNowNs();
            if (NowNs >= DeadlineNs)
            {
                Rc = 0;
                break;
            }
            const uint64_t RemNs = DeadlineNs - NowNs;
            const uint64_t NextMs = (RemNs + (INK_NS_PER_MS - 1ULL)) / INK_NS_PER_MS;
            RemMs = NextMs > (uint64_t)INT32_MAX ? INT32_MAX : (int)NextMs;
        }
    }
    if (Rc < 0)
    {
        palSetErr(OutErr, errno);
        return -1;
    }
    uint32_t Out = 0U;
    if ((Pfd.revents & (POLLIN | POLLHUP)) != 0)
    {
        Out |= INK_POLL_EVENT_READ;
    }
    if ((Pfd.revents & (POLLOUT | POLLHUP)) != 0)
    {
        Out |= INK_POLL_EVENT_WRITE;
    }
    if ((Pfd.revents & (POLLERR | POLLNVAL)) != 0)
    {
        Out |= INK_POLL_EVENT_ERR;
    }
    if (OutRevents != NULL)
    {
        *OutRevents = Out;
    }
    return Rc;
#endif
}
