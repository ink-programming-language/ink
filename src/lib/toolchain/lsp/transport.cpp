#include "ink/toolchain/lsp/transport.h"

#include "ink/core/support/ascii.h"
#include "ink/core/support/native_path.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstring>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <netdb.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace ink::toolchain::lsp
{
    namespace
    {
        constexpr std::size_t MaxLspFrameBytes = 64U * 1024U * 1024U;
        constexpr std::size_t MaxHeaderLineBytes = 16U * 1024U;

        class FramedStreamTransport : public JsonRpcTransport
        {
            public:
                std::expected<std::optional<std::string>, std::string> readFrame() override
                {
                    std::optional<std::size_t> ContentLength;
                    std::string Line;
                    bool AnyHeaderRead = false;

                    for (;;)
                    {
                        auto LineRes = readBufferedLine(Line);
                        if (!LineRes)
                        {
                            return std::unexpected(std::move(LineRes.error()));
                        }
                        if (!*LineRes)
                        {
                            if (!AnyHeaderRead && Line.empty())
                            {
                                return std::optional<std::string>{std::nullopt};
                            }
                            return std::unexpected("unexpected EOF while reading LSP frame headers");
                        }
                        if (!Line.empty() && Line.back() == '\r')
                        {
                            Line.pop_back();
                        }
                        if (Line.empty())
                        {
                            break;
                        }
                        AnyHeaderRead = true;
                        const std::size_t Colon = Line.find(':');
                        if (Colon != std::string::npos)
                        {
                            const std::string Name = core::asciiToLower(core::trimAscii(std::string_view(Line).substr(0U, Colon)));
                            const std::string_view Val = core::trimAscii(std::string_view(Line).substr(Colon + 1U));
                            if (Name == "content-length")
                            {
                                std::size_t Parsed = 0U;
                                const auto Res = std::from_chars(Val.data(), Val.data() + Val.size(), Parsed);
                                if (Res.ec != std::errc{} || Res.ptr != Val.data() + Val.size())
                                {
                                    return std::unexpected("invalid Content-Length header");
                                }
                                if (Parsed > MaxLspFrameBytes)
                                {
                                    return std::unexpected("LSP Content-Length exceeds 64 MiB limit");
                                }
                                ContentLength = Parsed;
                            }
                        }
                    }

                    if (!ContentLength.has_value())
                    {
                        return std::unexpected("missing Content-Length header in LSP frame");
                    }

                    std::string Payload(*ContentLength, '\0');
                    std::size_t Offset = 0U;
                    while (Offset < *ContentLength)
                    {
                        if (ReadPos < ReadBuf.size())
                        {
                            const std::size_t Avail = ReadBuf.size() - ReadPos;
                            const std::size_t Take = std::min(Avail, *ContentLength - Offset);
                            std::memcpy(Payload.data() + Offset, ReadBuf.data() + ReadPos, Take);
                            ReadPos += Take;
                            Offset += Take;
                            if (ReadPos == ReadBuf.size())
                            {
                                ReadBuf.clear();
                                ReadPos = 0U;
                            }
                            continue;
                        }
                        auto Rd = readRawBytes(Payload.data() + Offset, *ContentLength - Offset);
                        if (!Rd)
                        {
                            return std::unexpected(std::move(Rd.error()));
                        }
                        if (*Rd == 0U)
                        {
                            return std::unexpected("unexpected EOF while reading LSP frame payload");
                        }
                        Offset += *Rd;
                    }
                    return std::optional<std::string>{std::move(Payload)};
                }

                std::expected<void, std::string> writeFrame(std::string_view JsonUtf8) override
                {
                    std::lock_guard<std::mutex> Lock(WriteMutex);
                    const std::string Header = "Content-Length: " + std::to_string(JsonUtf8.size()) + "\r\n\r\n";
                    if (auto R = writeAllBytes(Header.data(), Header.size()); !R)
                    {
                        return R;
                    }
                    return writeAllBytes(JsonUtf8.data(), JsonUtf8.size());
                }

            protected:
                virtual std::expected<std::size_t, std::string> readRawBytes(char* Buf, std::size_t MaxBytes) = 0;
                virtual std::expected<void, std::string> writeAllBytes(const char* Data, std::size_t Len) = 0;

            private:
                std::expected<bool, std::string> readBufferedLine(std::string& OutLine)
                {
                    OutLine.clear();
                    for (;;)
                    {
                        if (ReadPos < ReadBuf.size())
                        {
                            const std::size_t Nl = ReadBuf.find('\n', ReadPos);
                            if (Nl != std::string::npos)
                            {
                                const std::size_t ChunkLen = Nl - ReadPos;
                                if (OutLine.size() + ChunkLen > MaxHeaderLineBytes)
                                {
                                    return std::unexpected("LSP header line exceeds limit");
                                }
                                OutLine.append(ReadBuf.data() + ReadPos, ChunkLen);
                                ReadPos = Nl + 1U;
                                if (ReadPos == ReadBuf.size())
                                {
                                    ReadBuf.clear();
                                    ReadPos = 0U;
                                }
                                return true;
                            }
                            const std::size_t ChunkLen = ReadBuf.size() - ReadPos;
                            if (OutLine.size() + ChunkLen > MaxHeaderLineBytes)
                            {
                                return std::unexpected("LSP header line exceeds limit");
                            }
                            OutLine.append(ReadBuf.data() + ReadPos, ChunkLen);
                            ReadBuf.clear();
                            ReadPos = 0U;
                        }
                        char Chunk[4096];
                        auto Rd = readRawBytes(Chunk, sizeof(Chunk));
                        if (!Rd)
                        {
                            return std::unexpected(std::move(Rd.error()));
                        }
                        if (*Rd == 0U)
                        {
                            return false;
                        }
                        ReadBuf.assign(Chunk, *Rd);
                        ReadPos = 0U;
                    }
                }

                std::string ReadBuf;
                std::size_t ReadPos = 0U;
                std::mutex WriteMutex;
        };

        class StdioJsonRpcTransport final : public FramedStreamTransport
        {
            protected:
                std::expected<std::size_t, std::string> readRawBytes(char* Buf, std::size_t MaxBytes) override
                {
#if defined(_WIN32)
                    const HANDLE H = GetStdHandle(STD_INPUT_HANDLE);
                    if (H == INVALID_HANDLE_VALUE || H == nullptr)
                    {
                        return std::unexpected("invalid stdin handle");
                    }
                    DWORD ReadCount = 0;
                    const DWORD Chunk = static_cast<DWORD>(std::min<std::size_t>(MaxBytes, 65536U));
                    if (!ReadFile(H, Buf, Chunk, &ReadCount, nullptr))
                    {
                        const DWORD Err = GetLastError();
                        if (Err == ERROR_BROKEN_PIPE || Err == ERROR_HANDLE_EOF)
                        {
                            return std::size_t{0U};
                        }
                        return std::unexpected("ReadFile failed on stdin");
                    }
                    return static_cast<std::size_t>(ReadCount);
#else
                    for (;;)
                    {
                        const ssize_t N = ::read(STDIN_FILENO, Buf, MaxBytes);
                        if (N < 0)
                        {
                            if (errno == EINTR)
                            {
                                continue;
                            }
                            return std::unexpected("read failed on stdin");
                        }
                        return static_cast<std::size_t>(N);
                    }
#endif
                }

                std::expected<void, std::string> writeAllBytes(const char* Data, std::size_t Len) override
                {
                    std::size_t Sent = 0U;
                    while (Sent < Len)
                    {
#if defined(_WIN32)
                        const HANDLE H = GetStdHandle(STD_OUTPUT_HANDLE);
                        if (H == INVALID_HANDLE_VALUE || H == nullptr)
                        {
                            return std::unexpected("invalid stdout handle");
                        }
                        DWORD Written = 0;
                        const DWORD Chunk = static_cast<DWORD>(std::min<std::size_t>(Len - Sent, 65536U));
                        if (!WriteFile(H, Data + Sent, Chunk, &Written, nullptr))
                        {
                            return std::unexpected("WriteFile failed on stdout");
                        }
                        Sent += static_cast<std::size_t>(Written);
#else
                        const ssize_t N = ::write(STDOUT_FILENO, Data + Sent, Len - Sent);
                        if (N < 0)
                        {
                            if (errno == EINTR)
                            {
                                continue;
                            }
                            return std::unexpected("write failed on stdout");
                        }
                        if (N == 0)
                        {
                            return std::unexpected("write returned 0 bytes on stdout");
                        }
                        Sent += static_cast<std::size_t>(N);
#endif
                    }
                    return {};
                }
        };

        std::optional<std::pair<std::string, std::string>> parseHostPort(std::string_view HostPort)
        {
            if (HostPort.empty())
            {
                return std::nullopt;
            }
            if (HostPort.front() == '[')
            {
                const std::size_t Close = HostPort.find(']');
                if (Close == std::string_view::npos || Close + 2U >= HostPort.size() || HostPort[Close + 1U] != ':')
                {
                    return std::nullopt;
                }
                return std::make_pair(std::string(HostPort.substr(1U, Close - 1U)), std::string(HostPort.substr(Close + 2U)));
            }
            const std::size_t Colon = HostPort.rfind(':');
            if (Colon == std::string_view::npos || Colon == 0U || Colon + 1U >= HostPort.size())
            {
                return std::nullopt;
            }
            return std::make_pair(std::string(HostPort.substr(0U, Colon)), std::string(HostPort.substr(Colon + 1U)));
        }

#if defined(_WIN32)
        class SocketJsonRpcTransport final : public FramedStreamTransport
        {
            public:
                SocketJsonRpcTransport(SOCKET Conn, SOCKET Listen, bool WsaInit)
                    : Conn(Conn),
                      Listen(Listen),
                      WsaInit(WsaInit)
                {
                }

                ~SocketJsonRpcTransport() override
                {
                    if (Conn != INVALID_SOCKET)
                    {
                        closesocket(Conn);
                    }
                    if (Listen != INVALID_SOCKET)
                    {
                        closesocket(Listen);
                    }
                    if (WsaInit)
                    {
                        WSACleanup();
                    }
                }

            protected:
                std::expected<std::size_t, std::string> readRawBytes(char* Buf, std::size_t MaxBytes) override
                {
                    const int Chunk = static_cast<int>(std::min<std::size_t>(MaxBytes, 65536U));
                    const int N = recv(Conn, Buf, Chunk, 0);
                    if (N < 0)
                    {
                        return std::unexpected("recv failed on LSP socket");
                    }
                    return static_cast<std::size_t>(N);
                }

                std::expected<void, std::string> writeAllBytes(const char* Data, std::size_t Len) override
                {
                    std::size_t Sent = 0U;
                    while (Sent < Len)
                    {
                        const int Chunk = static_cast<int>(std::min<std::size_t>(Len - Sent, 65536U));
                        const int N = send(Conn, Data + Sent, Chunk, 0);
                        if (N <= 0)
                        {
                            return std::unexpected("send failed on LSP socket");
                        }
                        Sent += static_cast<std::size_t>(N);
                    }
                    return {};
                }

            private:
                SOCKET Conn = INVALID_SOCKET;
                SOCKET Listen = INVALID_SOCKET;
                bool WsaInit = false;
        };

        class WinPipeJsonRpcTransport final : public FramedStreamTransport
        {
            public:
                explicit WinPipeJsonRpcTransport(HANDLE Pipe)
                    : Pipe(Pipe)
                {
                }

                ~WinPipeJsonRpcTransport() override
                {
                    if (Pipe != INVALID_HANDLE_VALUE && Pipe != nullptr)
                    {
                        CloseHandle(Pipe);
                    }
                }

            protected:
                std::expected<std::size_t, std::string> readRawBytes(char* Buf, std::size_t MaxBytes) override
                {
                    DWORD ReadCount = 0U;
                    const DWORD Chunk = static_cast<DWORD>(std::min<std::size_t>(MaxBytes, 65536U));
                    if (!ReadFile(Pipe, Buf, Chunk, &ReadCount, nullptr))
                    {
                        const DWORD Err = GetLastError();
                        if (Err == ERROR_BROKEN_PIPE || Err == ERROR_HANDLE_EOF)
                        {
                            return std::size_t{0U};
                        }
                        return std::unexpected("ReadFile failed on LSP named pipe");
                    }
                    return static_cast<std::size_t>(ReadCount);
                }

                std::expected<void, std::string> writeAllBytes(const char* Data, std::size_t Len) override
                {
                    std::size_t Sent = 0U;
                    while (Sent < Len)
                    {
                        DWORD Written = 0U;
                        const DWORD Chunk = static_cast<DWORD>(std::min<std::size_t>(Len - Sent, 65536U));
                        if (!WriteFile(Pipe, Data + Sent, Chunk, &Written, nullptr))
                        {
                            return std::unexpected("WriteFile failed on LSP named pipe");
                        }
                        Sent += static_cast<std::size_t>(Written);
                    }
                    return {};
                }

            private:
                HANDLE Pipe = INVALID_HANDLE_VALUE;
        };
#else
        class PosixFdJsonRpcTransport final : public FramedStreamTransport
        {
            public:
                PosixFdJsonRpcTransport(int ConnFd, int ListenFd = -1, std::string UnlinkPath = {})
                    : ConnFd(ConnFd),
                      ListenFd(ListenFd),
                      UnlinkPath(std::move(UnlinkPath))
                {
                }

                ~PosixFdJsonRpcTransport() override
                {
                    if (ConnFd >= 0)
                    {
                        ::close(ConnFd);
                    }
                    if (ListenFd >= 0)
                    {
                        ::close(ListenFd);
                    }
                    if (!UnlinkPath.empty())
                    {
                        ::unlink(UnlinkPath.c_str());
                    }
                }

            protected:
                std::expected<std::size_t, std::string> readRawBytes(char* Buf, std::size_t MaxBytes) override
                {
                    for (;;)
                    {
                        const ssize_t N = ::read(ConnFd, Buf, MaxBytes);
                        if (N < 0)
                        {
                            if (errno == EINTR)
                            {
                                continue;
                            }
                            return std::unexpected("read failed on LSP transport");
                        }
                        return static_cast<std::size_t>(N);
                    }
                }

                std::expected<void, std::string> writeAllBytes(const char* Data, std::size_t Len) override
                {
                    std::size_t Sent = 0U;
                    while (Sent < Len)
                    {
                        const ssize_t N = ::write(ConnFd, Data + Sent, Len - Sent);
                        if (N < 0)
                        {
                            if (errno == EINTR)
                            {
                                continue;
                            }
                            return std::unexpected("write failed on LSP transport");
                        }
                        if (N == 0)
                        {
                            return std::unexpected("write returned 0 bytes on LSP transport");
                        }
                        Sent += static_cast<std::size_t>(N);
                    }
                    return {};
                }

            private:
                int ConnFd = -1;
                int ListenFd = -1;
                std::string UnlinkPath;
        };
#endif
    } // namespace

    std::unique_ptr<JsonRpcTransport> createStdioJsonRpcTransport()
    {
        return std::make_unique<StdioJsonRpcTransport>();
    }

    std::expected<std::unique_ptr<JsonRpcTransport>, std::string> createSocketJsonRpcTransport(std::string_view HostPort)
    {
        const auto Parsed = parseHostPort(HostPort);
        if (!Parsed)
        {
            return std::unexpected("invalid --socket address (expected HOST:PORT)");
        }
        const auto& [Host, Port] = *Parsed;
#if defined(_WIN32)
        WSADATA WsaData{};
        if (WSAStartup(MAKEWORD(2, 2), &WsaData) != 0)
        {
            return std::unexpected("WSAStartup failed");
        }
        addrinfo Hints{};
        Hints.ai_family = AF_UNSPEC;
        Hints.ai_socktype = SOCK_STREAM;
        addrinfo* Addrs = nullptr;
        if (getaddrinfo(Host.c_str(), Port.c_str(), &Hints, &Addrs) != 0 || Addrs == nullptr)
        {
            WSACleanup();
            return std::unexpected("failed to resolve socket address: " + std::string(HostPort));
        }
        // First try connecting as client (editor listening on port), then fall back to listening as server.
        SOCKET Conn = INVALID_SOCKET;
        for (addrinfo* Cur = Addrs; Cur != nullptr; Cur = Cur->ai_next)
        {
            SOCKET S = socket(Cur->ai_family, Cur->ai_socktype, Cur->ai_protocol);
            if (S == INVALID_SOCKET)
            {
                continue;
            }
            if (connect(S, Cur->ai_addr, static_cast<int>(Cur->ai_addrlen)) == 0)
            {
                Conn = S;
                break;
            }
            closesocket(S);
        }
        if (Conn != INVALID_SOCKET)
        {
            freeaddrinfo(Addrs);
            return std::make_unique<SocketJsonRpcTransport>(Conn, INVALID_SOCKET, true);
        }
        SOCKET Listen = INVALID_SOCKET;
        for (addrinfo* Cur = Addrs; Cur != nullptr; Cur = Cur->ai_next)
        {
            SOCKET S = socket(Cur->ai_family, Cur->ai_socktype, Cur->ai_protocol);
            if (S == INVALID_SOCKET)
            {
                continue;
            }
            const int Reuse = 1;
            setsockopt(S, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&Reuse), sizeof(Reuse));
            if (bind(S, Cur->ai_addr, static_cast<int>(Cur->ai_addrlen)) == 0 && listen(S, 1) == 0)
            {
                Listen = S;
                break;
            }
            closesocket(S);
        }
        freeaddrinfo(Addrs);
        if (Listen == INVALID_SOCKET)
        {
            WSACleanup();
            return std::unexpected("failed to connect or bind TCP socket: " + std::string(HostPort));
        }
        Conn = accept(Listen, nullptr, nullptr);
        if (Conn == INVALID_SOCKET)
        {
            closesocket(Listen);
            WSACleanup();
            return std::unexpected("failed to accept TCP connection on: " + std::string(HostPort));
        }
        return std::make_unique<SocketJsonRpcTransport>(Conn, Listen, true);
#else
        addrinfo Hints{};
        Hints.ai_family = AF_UNSPEC;
        Hints.ai_socktype = SOCK_STREAM;
        addrinfo* Addrs = nullptr;
        if (::getaddrinfo(Host.c_str(), Port.c_str(), &Hints, &Addrs) != 0 || Addrs == nullptr)
        {
            return std::unexpected("failed to resolve socket address: " + std::string(HostPort));
        }
        int Conn = -1;
        for (addrinfo* Cur = Addrs; Cur != nullptr; Cur = Cur->ai_next)
        {
            int S = ::socket(Cur->ai_family, Cur->ai_socktype, Cur->ai_protocol);
            if (S < 0)
            {
                continue;
            }
            if (::connect(S, Cur->ai_addr, Cur->ai_addrlen) == 0)
            {
                Conn = S;
                break;
            }
            ::close(S);
        }
        if (Conn >= 0)
        {
            ::freeaddrinfo(Addrs);
            return std::make_unique<PosixFdJsonRpcTransport>(Conn);
        }
        int Listen = -1;
        for (addrinfo* Cur = Addrs; Cur != nullptr; Cur = Cur->ai_next)
        {
            int S = ::socket(Cur->ai_family, Cur->ai_socktype, Cur->ai_protocol);
            if (S < 0)
            {
                continue;
            }
            const int Reuse = 1;
            ::setsockopt(S, SOL_SOCKET, SO_REUSEADDR, &Reuse, sizeof(Reuse));
            if (::bind(S, Cur->ai_addr, Cur->ai_addrlen) == 0 && ::listen(S, 1) == 0)
            {
                Listen = S;
                break;
            }
            ::close(S);
        }
        ::freeaddrinfo(Addrs);
        if (Listen < 0)
        {
            return std::unexpected("failed to connect or bind TCP socket: " + std::string(HostPort));
        }
        Conn = ::accept(Listen, nullptr, nullptr);
        if (Conn < 0)
        {
            ::close(Listen);
            return std::unexpected("failed to accept TCP connection on: " + std::string(HostPort));
        }
        return std::make_unique<PosixFdJsonRpcTransport>(Conn, Listen);
#endif
    }

    std::expected<std::unique_ptr<JsonRpcTransport>, std::string> createPipeJsonRpcTransport(std::string_view PipeName)
    {
        if (PipeName.empty())
        {
            return std::unexpected("empty --pipe name");
        }
#if defined(_WIN32)
        std::string FullName = PipeName.starts_with("\\\\.\\pipe\\") ? std::string(PipeName) : ("\\\\.\\pipe\\" + std::string(PipeName));
        const auto WideName = core::wideFromUtf8(FullName);
        if (!WideName)
        {
            return std::unexpected("invalid UTF-8 pipe name");
        }
        HANDLE H = CreateFileW(WideName->c_str(), GENERIC_READ | GENERIC_WRITE, 0U, nullptr, OPEN_EXISTING, 0U, nullptr);
        if (H != INVALID_HANDLE_VALUE)
        {
            return std::make_unique<WinPipeJsonRpcTransport>(H);
        }
        H = CreateNamedPipeW(WideName->c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1U, 65536U, 65536U, 0U, nullptr);
        if (H == INVALID_HANDLE_VALUE)
        {
            return std::unexpected("failed to open or create named pipe: " + FullName);
        }
        if (!ConnectNamedPipe(H, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED)
        {
            CloseHandle(H);
            return std::unexpected("ConnectNamedPipe failed for: " + FullName);
        }
        return std::make_unique<WinPipeJsonRpcTransport>(H);
#else
        sockaddr_un Addr{};
        Addr.sun_family = AF_UNIX;
        if (PipeName.size() >= sizeof(Addr.sun_path))
        {
            return std::unexpected("Unix socket pipe path exceeds sun_path limit");
        }
        std::memcpy(Addr.sun_path, PipeName.data(), PipeName.size());
        int Conn = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (Conn < 0)
        {
            return std::unexpected("socket(AF_UNIX) failed");
        }
        if (::connect(Conn, reinterpret_cast<const sockaddr*>(&Addr), sizeof(Addr)) == 0)
        {
            return std::make_unique<PosixFdJsonRpcTransport>(Conn);
        }
        ::close(Conn);
        int Listen = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (Listen < 0)
        {
            return std::unexpected("socket(AF_UNIX) failed");
        }
        ::unlink(Addr.sun_path);
        if (::bind(Listen, reinterpret_cast<const sockaddr*>(&Addr), sizeof(Addr)) != 0 || ::listen(Listen, 1) != 0)
        {
            ::close(Listen);
            return std::unexpected("failed to bind/listen Unix pipe: " + std::string(PipeName));
        }
        Conn = ::accept(Listen, nullptr, nullptr);
        if (Conn < 0)
        {
            ::close(Listen);
            ::unlink(Addr.sun_path);
            return std::unexpected("failed to accept Unix pipe connection");
        }
        return std::make_unique<PosixFdJsonRpcTransport>(Conn, Listen, std::string(PipeName));
#endif
    }

    void MemoryJsonRpcTransport::pushIncoming(std::string JsonUtf8)
    {
        std::lock_guard<std::mutex> Lock(Mutex);
        Incoming.push_back(std::move(JsonUtf8));
    }

    std::vector<std::string> MemoryJsonRpcTransport::takeOutgoing()
    {
        std::lock_guard<std::mutex> Lock(Mutex);
        std::vector<std::string> Out = std::move(Outgoing);
        Outgoing.clear();
        return Out;
    }

    std::expected<std::optional<std::string>, std::string> MemoryJsonRpcTransport::readFrame()
    {
        std::lock_guard<std::mutex> Lock(Mutex);
        if (Incoming.empty())
        {
            return std::optional<std::string>{std::nullopt};
        }
        std::string Next = std::move(Incoming.front());
        Incoming.pop_front();
        return std::optional<std::string>{std::move(Next)};
    }

    std::expected<void, std::string> MemoryJsonRpcTransport::writeFrame(std::string_view JsonUtf8)
    {
        std::lock_guard<std::mutex> Lock(Mutex);
        Outgoing.emplace_back(JsonUtf8);
        return {};
    }
} // namespace ink::toolchain::lsp
