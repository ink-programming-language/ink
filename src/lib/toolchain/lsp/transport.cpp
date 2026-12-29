#include "ink/toolchain/lsp/transport.h"

#include "ink/core/support/ascii.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstring>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace ink::toolchain::lsp
{
    namespace
    {
        constexpr std::size_t MaxLspFrameBytes = 64U * 1024U * 1024U;
        constexpr std::size_t MaxHeaderLineBytes = 16U * 1024U;

        class StdioJsonRpcTransport final : public JsonRpcTransport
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

                static std::expected<std::size_t, std::string> readRawBytes(char* Buf, std::size_t MaxBytes)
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

                static std::expected<void, std::string> writeAllBytes(const char* Data, std::size_t Len)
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

                std::string ReadBuf;
                std::size_t ReadPos = 0U;
                std::mutex WriteMutex;
        };
    } // namespace

    std::unique_ptr<JsonRpcTransport> createStdioJsonRpcTransport()
    {
        return std::make_unique<StdioJsonRpcTransport>();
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
