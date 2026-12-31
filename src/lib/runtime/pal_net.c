#include "ink/runtime/runtime.h"
#include "os_sync.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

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
typedef int(WSAAPI* FnGetaddrinfo)(PCSTR, PCSTR, const ADDRINFOA*, PADDRINFOA*);
typedef void(WSAAPI* FnFreeaddrinfo)(PADDRINFOA);
typedef int(WSAAPI* FnWSAPoll)(LPWSAPOLLFD, ULONG, INT);

typedef struct InkWinsockTable
{
        bool Ready;
        FnWSAStartup WsaStartup;
        FnWSAGetLastError WsaGetLastError;
        FnSocket Socket;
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
        FnGetaddrinfo Getaddrinfo;
        FnFreeaddrinfo Freeaddrinfo;
        FnWSAPoll WsaPoll;
} InkWinsockTable;

static InkOsLock WinsockLock = INK_OS_LOCK_INIT;
static bool WinsockInitAttempted = false;
static InkWinsockTable Ws;

static bool ensureNetInit(int32_t* OutErr)
{
    osLockAcquire(&WinsockLock);
    if (!WinsockInitAttempted)
    {
        WinsockInitAttempted = true;
        HMODULE Mod = LoadLibraryW(L"ws2_32.dll");
        if (Mod != NULL)
        {
            Ws.WsaStartup = (FnWSAStartup)(void*)GetProcAddress(Mod, "WSAStartup");
            Ws.WsaGetLastError = (FnWSAGetLastError)(void*)GetProcAddress(Mod, "WSAGetLastError");
            Ws.Socket = (FnSocket)(void*)GetProcAddress(Mod, "socket");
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
            Ws.Getaddrinfo = (FnGetaddrinfo)(void*)GetProcAddress(Mod, "getaddrinfo");
            Ws.Freeaddrinfo = (FnFreeaddrinfo)(void*)GetProcAddress(Mod, "freeaddrinfo");
            Ws.WsaPoll = (FnWSAPoll)(void*)GetProcAddress(Mod, "WSAPoll");
            if (Ws.WsaStartup != NULL && Ws.Socket != NULL && Ws.Bind != NULL && Ws.Listen != NULL && Ws.Accept != NULL && Ws.Connect != NULL && Ws.Recv != NULL && Ws.Send != NULL && Ws.Closesocket != NULL)
            {
                WSADATA Data;
                if (Ws.WsaStartup(MAKEWORD(2, 2), &Data) == 0)
                {
                    Ws.Ready = true;
                }
            }
        }
    }
    const bool Ready = Ws.Ready;
    osLockRelease(&WinsockLock);
    if (!Ready && OutErr != NULL)
    {
        *OutErr = (int32_t)ERROR_NOT_SUPPORTED;
    }
    return Ready;
}

static int32_t netLastError(void)
{
    return Ws.WsaGetLastError != NULL ? (int32_t)Ws.WsaGetLastError() : (int32_t)GetLastError();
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
#endif

static void setNetErr(int32_t* OutErr, int32_t Code)
{
    if (OutErr != NULL)
    {
        *OutErr = Code;
    }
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
    setNetErr(OutErr, 0);
    if (!ensureNetInit(OutErr) || IpBytes == NULL)
    {
        return -1;
    }
    const int Family = IsV6 != 0U ? AF_INET6 : AF_INET;
#if defined(_WIN32)
    InkSock S = Ws.Socket(Family, SOCK_STREAM, IPPROTO_TCP);
#else
    InkSock S = socket(Family, SOCK_STREAM, IPPROTO_TCP);
#endif
    if (S == INK_INVALID_SOCK)
    {
        setNetErr(OutErr, netLastError());
        return -1;
    }
    int One = 1;
#if defined(_WIN32)
    Ws.Setsockopt(S, SOL_SOCKET, SO_REUSEADDR, (const char*)&One, (int)sizeof(One));
#else
    setsockopt(S, SOL_SOCKET, SO_REUSEADDR, &One, (socklen_t)sizeof(One));
#endif
    struct sockaddr_storage Addr;
    const InkSockLen AddrLen = fillSockAddr(IpBytes, IsV6, Port, &Addr);
#if defined(_WIN32)
    if (Ws.Bind(S, (const struct sockaddr*)&Addr, AddrLen) != 0 || Ws.Listen(S, Backlog > 0 ? Backlog : 128) != 0)
#else
    if (bind(S, (const struct sockaddr*)&Addr, AddrLen) != 0 || listen(S, Backlog > 0 ? Backlog : 128) != 0)
#endif
    {
        setNetErr(OutErr, netLastError());
        closeSockRaw(S);
        return -1;
    }
    if (OutBoundPort != NULL)
    {
        struct sockaddr_storage Bound;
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
    setNetErr(OutErr, 0);
    if (!ensureNetInit(OutErr) || Listener < 0)
    {
        return -1;
    }
    struct sockaddr_storage Peer;
    InkSockLen PeerLen = (InkSockLen)sizeof(Peer);
#if defined(_WIN32)
    InkSock Client = Ws.Accept((InkSock)Listener, (struct sockaddr*)&Peer, &PeerLen);
#else
    InkSock Client = -1;
    do
    {
        Client = accept((InkSock)Listener, (struct sockaddr*)&Peer, &PeerLen);
    } while (Client < 0 && errno == EINTR);
#endif
    if (Client == INK_INVALID_SOCK)
    {
        setNetErr(OutErr, netLastError());
        return -1;
    }
    extractSockAddr(&Peer, OutPeerIp, OutPeerIsV6, OutPeerPort);
    return (int64_t)Client;
}

int64_t __ink_net_tcp_connect(const uint8_t* IpBytes, uint8_t IsV6, uint16_t Port, uint64_t TimeoutMs, int32_t* OutErr)
{
    setNetErr(OutErr, 0);
    if (!ensureNetInit(OutErr) || IpBytes == NULL)
    {
        return -1;
    }
    const int Family = IsV6 != 0U ? AF_INET6 : AF_INET;
#if defined(_WIN32)
    InkSock S = Ws.Socket(Family, SOCK_STREAM, IPPROTO_TCP);
#else
    InkSock S = socket(Family, SOCK_STREAM, IPPROTO_TCP);
#endif
    if (S == INK_INVALID_SOCK)
    {
        setNetErr(OutErr, netLastError());
        return -1;
    }
    struct sockaddr_storage Addr;
    const InkSockLen AddrLen = fillSockAddr(IpBytes, IsV6, Port, &Addr);
    if (TimeoutMs > 0U)
    {
        (void)__ink_net_sock_set_nonblocking((int64_t)S, 1U, NULL);
    }
#if defined(_WIN32)
    const int Rc = Ws.Connect(S, (const struct sockaddr*)&Addr, AddrLen);
    const int32_t Err = Rc != 0 ? netLastError() : 0;
    const bool InProgress = (Rc != 0 && (Err == WSAEWOULDBLOCK || Err == WSAEINPROGRESS));
#else
    const int Rc = connect(S, (const struct sockaddr*)&Addr, AddrLen);
    const int32_t Err = Rc != 0 ? netLastError() : 0;
    const bool InProgress = (Rc != 0 && Err == EINPROGRESS);
#endif
    if (Rc != 0 && !InProgress)
    {
        setNetErr(OutErr, Err);
        closeSockRaw(S);
        return -1;
    }
    if (InProgress)
    {
        uint32_t Revents = 0U;
        int32_t PollErr = 0;
        const int32_t TimeoutI32 = TimeoutMs > 0x7FFFFFFFULL ? 0x7FFFFFFF : (int32_t)TimeoutMs;
        const int32_t Ready = __ink_net_poll_once((int64_t)S, 2U, TimeoutI32, &Revents, &PollErr);
        if (Ready <= 0)
        {
#if defined(_WIN32)
            setNetErr(OutErr, Ready == 0 ? WSAETIMEDOUT : PollErr);
#else
            setNetErr(OutErr, Ready == 0 ? ETIMEDOUT : PollErr);
#endif
            closeSockRaw(S);
            return -1;
        }
        int SoErr = 0;
        InkSockLen SoLen = (InkSockLen)sizeof(SoErr);
#if defined(_WIN32)
        Ws.Getsockopt(S, SOL_SOCKET, SO_ERROR, (char*)&SoErr, &SoLen);
#else
        getsockopt(S, SOL_SOCKET, SO_ERROR, &SoErr, &SoLen);
#endif
        if (SoErr != 0)
        {
            setNetErr(OutErr, SoErr);
            closeSockRaw(S);
            return -1;
        }
    }
    if (TimeoutMs > 0U)
    {
        (void)__ink_net_sock_set_nonblocking((int64_t)S, 0U, NULL);
    }
    return (int64_t)S;
}

ptrdiff_t __ink_net_sock_read(int64_t Sock, uint8_t* Buf, size_t Len, int32_t* OutErr)
{
    setNetErr(OutErr, 0);
    if (Len == 0U)
    {
        return 0;
    }
    if (!ensureNetInit(OutErr) || Sock < 0 || Buf == NULL)
    {
        return -1;
    }
#if defined(_WIN32)
    const int Chunk = Len > 0x7FFFFFFFU ? 0x7FFFFFFF : (int)Len;
    const int N = Ws.Recv((InkSock)Sock, (char*)Buf, Chunk, 0);
    if (N < 0)
    {
        setNetErr(OutErr, netLastError());
        return -1;
    }
    return (ptrdiff_t)N;
#else
    for (;;)
    {
        const ssize_t N = recv((InkSock)Sock, Buf, Len, 0);
        if (N < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            setNetErr(OutErr, errno);
            return -1;
        }
        return (ptrdiff_t)N;
    }
#endif
}

ptrdiff_t __ink_net_sock_write(int64_t Sock, const uint8_t* Buf, size_t Len, int32_t* OutErr)
{
    setNetErr(OutErr, 0);
    if (Len == 0U)
    {
        return 0;
    }
    if (!ensureNetInit(OutErr) || Sock < 0 || Buf == NULL)
    {
        return -1;
    }
#if defined(_WIN32)
    const int Chunk = Len > 0x7FFFFFFFU ? 0x7FFFFFFF : (int)Len;
    const int N = Ws.Send((InkSock)Sock, (const char*)Buf, Chunk, 0);
    if (N < 0)
    {
        setNetErr(OutErr, netLastError());
        return -1;
    }
    return (ptrdiff_t)N;
#else
    for (;;)
    {
        const ssize_t N = send((InkSock)Sock, Buf, Len, 0);
        if (N < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            setNetErr(OutErr, errno);
            return -1;
        }
        return (ptrdiff_t)N;
    }
#endif
}

int32_t __ink_net_sock_shutdown(int64_t Sock, uint32_t How, int32_t* OutErr)
{
    setNetErr(OutErr, 0);
    if (!ensureNetInit(OutErr) || Sock < 0)
    {
        return -1;
    }
#if defined(_WIN32)
    const int Mode = How == 0U ? SD_RECEIVE : (How == 1U ? SD_SEND : SD_BOTH);
    if (Ws.Shutdown((InkSock)Sock, Mode) != 0)
#else
    const int Mode = How == 0U ? SHUT_RD : (How == 1U ? SHUT_WR : SHUT_RDWR);
    if (shutdown((InkSock)Sock, Mode) != 0)
#endif
    {
        setNetErr(OutErr, netLastError());
        return -1;
    }
    return 0;
}

void __ink_net_sock_close(int64_t Sock)
{
    if (Sock < 0 || !ensureNetInit(NULL))
    {
        return;
    }
    closeSockRaw((InkSock)Sock);
}

int32_t __ink_net_sock_local_addr(int64_t Sock, uint8_t* OutIp, uint8_t* OutIsV6, uint16_t* OutPort, int32_t* OutErr)
{
    setNetErr(OutErr, 0);
    if (!ensureNetInit(OutErr) || Sock < 0)
    {
        return -1;
    }
    struct sockaddr_storage Addr;
    InkSockLen Len = (InkSockLen)sizeof(Addr);
#if defined(_WIN32)
    if (Ws.Getsockname((InkSock)Sock, (struct sockaddr*)&Addr, &Len) != 0)
#else
    if (getsockname((InkSock)Sock, (struct sockaddr*)&Addr, &Len) != 0)
#endif
    {
        setNetErr(OutErr, netLastError());
        return -1;
    }
    return extractSockAddr(&Addr, OutIp, OutIsV6, OutPort) ? 0 : -1;
}

int32_t __ink_net_sock_peer_addr(int64_t Sock, uint8_t* OutIp, uint8_t* OutIsV6, uint16_t* OutPort, int32_t* OutErr)
{
    setNetErr(OutErr, 0);
    if (!ensureNetInit(OutErr) || Sock < 0)
    {
        return -1;
    }
    struct sockaddr_storage Addr;
    InkSockLen Len = (InkSockLen)sizeof(Addr);
#if defined(_WIN32)
    if (Ws.Getpeername((InkSock)Sock, (struct sockaddr*)&Addr, &Len) != 0)
#else
    if (getpeername((InkSock)Sock, (struct sockaddr*)&Addr, &Len) != 0)
#endif
    {
        setNetErr(OutErr, netLastError());
        return -1;
    }
    return extractSockAddr(&Addr, OutIp, OutIsV6, OutPort) ? 0 : -1;
}

int32_t __ink_net_sock_set_nodelay(int64_t Sock, uint8_t On, int32_t* OutErr)
{
    setNetErr(OutErr, 0);
    if (!ensureNetInit(OutErr) || Sock < 0)
    {
        return -1;
    }
    int Val = On != 0U ? 1 : 0;
#if defined(_WIN32)
    if (Ws.Setsockopt((InkSock)Sock, IPPROTO_TCP, TCP_NODELAY, (const char*)&Val, (int)sizeof(Val)) != 0)
#else
    if (setsockopt((InkSock)Sock, IPPROTO_TCP, TCP_NODELAY, &Val, (socklen_t)sizeof(Val)) != 0)
#endif
    {
        setNetErr(OutErr, netLastError());
        return -1;
    }
    return 0;
}

int32_t __ink_net_sock_set_nonblocking(int64_t Sock, uint8_t On, int32_t* OutErr)
{
    setNetErr(OutErr, 0);
    if (!ensureNetInit(OutErr) || Sock < 0)
    {
        return -1;
    }
#if defined(_WIN32)
    u_long Mode = On != 0U ? 1UL : 0UL;
    if (Ws.Ioctlsocket((InkSock)Sock, FIONBIO, &Mode) != 0)
    {
        setNetErr(OutErr, netLastError());
        return -1;
    }
    return 0;
#else
    const int Flags = fcntl((InkSock)Sock, F_GETFL, 0);
    if (Flags < 0)
    {
        setNetErr(OutErr, errno);
        return -1;
    }
    const int Next = On != 0U ? (Flags | O_NONBLOCK) : (Flags & ~O_NONBLOCK);
    if (fcntl((InkSock)Sock, F_SETFL, Next) != 0)
    {
        setNetErr(OutErr, errno);
        return -1;
    }
    return 0;
#endif
}

int32_t __ink_net_sock_set_timeout(int64_t Sock, uint8_t IsRead, uint64_t Millis, int32_t* OutErr)
{
    setNetErr(OutErr, 0);
    if (!ensureNetInit(OutErr) || Sock < 0)
    {
        return -1;
    }
    const int Opt = IsRead != 0U ? SO_RCVTIMEO : SO_SNDTIMEO;
#if defined(_WIN32)
    DWORD Val = Millis > 0xFFFFFFFFULL ? 0xFFFFFFFFU : (DWORD)Millis;
    if (Ws.Setsockopt((InkSock)Sock, SOL_SOCKET, Opt, (const char*)&Val, (int)sizeof(Val)) != 0)
#else
    struct timeval Tv;
    Tv.tv_sec = (time_t)(Millis / 1000ULL);
    Tv.tv_usec = (suseconds_t)((Millis % 1000ULL) * 1000ULL);
    if (setsockopt((InkSock)Sock, SOL_SOCKET, Opt, &Tv, (socklen_t)sizeof(Tv)) != 0)
#endif
    {
        setNetErr(OutErr, netLastError());
        return -1;
    }
    return 0;
}

int64_t __ink_net_udp_bind(const uint8_t* IpBytes, uint8_t IsV6, uint16_t Port, uint16_t* OutBoundPort, int32_t* OutErr)
{
    setNetErr(OutErr, 0);
    if (!ensureNetInit(OutErr) || IpBytes == NULL)
    {
        return -1;
    }
    const int Family = IsV6 != 0U ? AF_INET6 : AF_INET;
#if defined(_WIN32)
    InkSock S = Ws.Socket(Family, SOCK_DGRAM, IPPROTO_UDP);
#else
    InkSock S = socket(Family, SOCK_DGRAM, IPPROTO_UDP);
#endif
    if (S == INK_INVALID_SOCK)
    {
        setNetErr(OutErr, netLastError());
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
        setNetErr(OutErr, netLastError());
        closeSockRaw(S);
        return -1;
    }
    if (OutBoundPort != NULL)
    {
        struct sockaddr_storage Bound;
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
    setNetErr(OutErr, 0);
    if (!ensureNetInit(OutErr) || Sock < 0 || IpBytes == NULL)
    {
        return -1;
    }
    struct sockaddr_storage Addr;
    const InkSockLen AddrLen = fillSockAddr(IpBytes, IsV6, Port, &Addr);
#if defined(_WIN32)
    const int Chunk = Len > 0x7FFFFFFFU ? 0x7FFFFFFF : (int)Len;
    const int N = Ws.SendTo((InkSock)Sock, (const char*)Buf, Chunk, 0, (const struct sockaddr*)&Addr, AddrLen);
    if (N < 0)
    {
        setNetErr(OutErr, netLastError());
        return -1;
    }
    return (ptrdiff_t)N;
#else
    for (;;)
    {
        const ssize_t N = sendto((InkSock)Sock, Buf, Len, 0, (const struct sockaddr*)&Addr, AddrLen);
        if (N < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            setNetErr(OutErr, errno);
            return -1;
        }
        return (ptrdiff_t)N;
    }
#endif
}

ptrdiff_t __ink_net_udp_recv_from(int64_t Sock, uint8_t* Buf, size_t Len, uint8_t* OutIp, uint8_t* OutIsV6, uint16_t* OutPort, int32_t* OutErr)
{
    setNetErr(OutErr, 0);
    if (!ensureNetInit(OutErr) || Sock < 0 || Buf == NULL)
    {
        return -1;
    }
    struct sockaddr_storage Peer;
    InkSockLen PeerLen = (InkSockLen)sizeof(Peer);
#if defined(_WIN32)
    const int Chunk = Len > 0x7FFFFFFFU ? 0x7FFFFFFF : (int)Len;
    const int N = Ws.RecvFrom((InkSock)Sock, (char*)Buf, Chunk, 0, (struct sockaddr*)&Peer, &PeerLen);
    if (N < 0)
    {
        setNetErr(OutErr, netLastError());
        return -1;
    }
    extractSockAddr(&Peer, OutIp, OutIsV6, OutPort);
    return (ptrdiff_t)N;
#else
    for (;;)
    {
        const ssize_t N = recvfrom((InkSock)Sock, Buf, Len, 0, (struct sockaddr*)&Peer, &PeerLen);
        if (N < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            setNetErr(OutErr, errno);
            return -1;
        }
        extractSockAddr(&Peer, OutIp, OutIsV6, OutPort);
        return (ptrdiff_t)N;
    }
#endif
}

int32_t __ink_net_resolve_host(const uint8_t* HostPtr, size_t HostLen, uint16_t Port, uint8_t* OutIps, uint8_t* OutIsV6s, uint16_t* OutPorts, size_t MaxAddrs, size_t* OutCount, int32_t* OutErr)
{
    setNetErr(OutErr, 0);
    if (OutCount != NULL)
    {
        *OutCount = 0U;
    }
    if (!ensureNetInit(OutErr) || HostPtr == NULL || HostLen == 0U)
    {
        return -1;
    }
    char* Host = (char*)malloc(HostLen + 1U);
    if (Host == NULL)
    {
        return -1;
    }
    memcpy(Host, HostPtr, HostLen);
    Host[HostLen] = '\0';
    char PortStr[16];
    snprintf(PortStr, sizeof(PortStr), "%u", (unsigned)Port);

#if defined(_WIN32)
    ADDRINFOA Hints;
    memset(&Hints, 0, sizeof(Hints));
    Hints.ai_family = AF_UNSPEC;
    Hints.ai_socktype = SOCK_STREAM;
    PADDRINFOA Res = NULL;
    const int Rc = Ws.Getaddrinfo(Host, PortStr, &Hints, &Res);
    free(Host);
    if (Rc != 0)
    {
        setNetErr(OutErr, Rc);
        return -1;
    }
    size_t Count = 0U;
    for (PADDRINFOA Cur = Res; Cur != NULL && Count < MaxAddrs; Cur = Cur->ai_next)
    {
        if (Cur->ai_family == AF_INET || Cur->ai_family == AF_INET6)
        {
            struct sockaddr_storage Tmp;
            memset(&Tmp, 0, sizeof(Tmp));
            memcpy(&Tmp, Cur->ai_addr, Cur->ai_addrlen);
            if (extractSockAddr(&Tmp, OutIps + Count * 16U, OutIsV6s + Count, OutPorts + Count))
            {
                ++Count;
            }
        }
    }
    Ws.Freeaddrinfo(Res);
    if (OutCount != NULL)
    {
        *OutCount = Count;
    }
    return 0;
#else
    struct addrinfo Hints;
    memset(&Hints, 0, sizeof(Hints));
    Hints.ai_family = AF_UNSPEC;
    Hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* Res = NULL;
    const int Rc = getaddrinfo(Host, PortStr, &Hints, &Res);
    free(Host);
    if (Rc != 0)
    {
        setNetErr(OutErr, Rc);
        return -1;
    }
    size_t Count = 0U;
    for (struct addrinfo* Cur = Res; Cur != NULL && Count < MaxAddrs; Cur = Cur->ai_next)
    {
        if (Cur->ai_family == AF_INET || Cur->ai_family == AF_INET6)
        {
            struct sockaddr_storage Tmp;
            memset(&Tmp, 0, sizeof(Tmp));
            memcpy(&Tmp, Cur->ai_addr, Cur->ai_addrlen);
            if (extractSockAddr(&Tmp, OutIps + Count * 16U, OutIsV6s + Count, OutPorts + Count))
            {
                ++Count;
            }
        }
    }
    freeaddrinfo(Res);
    if (OutCount != NULL)
    {
        *OutCount = Count;
    }
    return 0;
#endif
}

int32_t __ink_net_poll_once(int64_t Sock, uint32_t Events, int32_t TimeoutMs, uint32_t* OutRevents, int32_t* OutErr)
{
    setNetErr(OutErr, 0);
    if (OutRevents != NULL)
    {
        *OutRevents = 0U;
    }
    if (!ensureNetInit(OutErr) || Sock < 0)
    {
        return -1;
    }
#if defined(_WIN32)
    WSAPOLLFD Pfd;
    Pfd.fd = (InkSock)Sock;
    Pfd.events = 0;
    if ((Events & 1U) != 0U)
    {
        Pfd.events |= POLLRDNORM;
    }
    if ((Events & 2U) != 0U)
    {
        Pfd.events |= POLLWRNORM;
    }
    Pfd.revents = 0;
    const int Rc = Ws.WsaPoll(&Pfd, 1U, TimeoutMs);
    if (Rc < 0)
    {
        setNetErr(OutErr, netLastError());
        return -1;
    }
    uint32_t Out = 0U;
    if ((Pfd.revents & (POLLRDNORM | POLLHUP)) != 0)
    {
        Out |= 1U;
    }
    if ((Pfd.revents & POLLWRNORM) != 0)
    {
        Out |= 2U;
    }
    if ((Pfd.revents & (POLLERR | POLLNVAL)) != 0)
    {
        Out |= 4U;
    }
    if (OutRevents != NULL)
    {
        *OutRevents = Out;
    }
    return Rc;
#else
    struct pollfd Pfd;
    Pfd.fd = (InkSock)Sock;
    Pfd.events = 0;
    if ((Events & 1U) != 0U)
    {
        Pfd.events |= POLLIN;
    }
    if ((Events & 2U) != 0U)
    {
        Pfd.events |= POLLOUT;
    }
    Pfd.revents = 0;
    int Rc = 0;
    do
    {
        Rc = poll(&Pfd, 1U, TimeoutMs);
    } while (Rc < 0 && errno == EINTR);
    if (Rc < 0)
    {
        setNetErr(OutErr, errno);
        return -1;
    }
    uint32_t Out = 0U;
    if ((Pfd.revents & (POLLIN | POLLHUP)) != 0)
    {
        Out |= 1U;
    }
    if ((Pfd.revents & POLLOUT) != 0)
    {
        Out |= 2U;
    }
    if ((Pfd.revents & (POLLERR | POLLNVAL)) != 0)
    {
        Out |= 4U;
    }
    if (OutRevents != NULL)
    {
        *OutRevents = Out;
    }
    return Rc;
#endif
}
