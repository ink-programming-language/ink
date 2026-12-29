#include "ink/toolchain/workspace/http_registry_client.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/ascii.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/version.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace ink::toolchain::workspace
{
    namespace
    {
        struct ParsedHttpUrl
        {
                bool IsHttps = false;
                std::string Host;
                std::uint16_t Port = 80U;
                std::string PathAndQuery;
        };

        std::expected<ParsedHttpUrl, core::Diagnostic> parseHttpUrl(std::string_view Url)
        {
            ParsedHttpUrl Out;
            std::string_view Rest = Url;
            if (Rest.starts_with("https://"))
            {
                Out.IsHttps = true;
                Out.Port = 443U;
                Rest.remove_prefix(8U);
            }
            else if (Rest.starts_with("http://"))
            {
                Out.IsHttps = false;
                Out.Port = 80U;
                Rest.remove_prefix(7U);
            }
            else
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "unsupported registry URL scheme (expected http:// or https://)"));
            }

            const std::size_t Slash = Rest.find('/');
            std::string_view Authority = (Slash == std::string_view::npos) ? Rest : Rest.substr(0U, Slash);
            Out.PathAndQuery = (Slash == std::string_view::npos) ? std::string("/") : std::string(Rest.substr(Slash));
            if (Authority.empty())
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "missing host in registry URL"));
            }

            if (Authority.front() == '[')
            {
                const std::size_t Close = Authority.find(']');
                if (Close == std::string_view::npos)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "unterminated IPv6 host in registry URL"));
                }
                Out.Host = std::string(Authority.substr(1U, Close - 1U));
                if (Close + 1U < Authority.size() && Authority[Close + 1U] == ':')
                {
                    const std::string_view PortStr = Authority.substr(Close + 2U);
                    unsigned int P = 0U;
                    const auto [Ptr, Ec] = std::from_chars(PortStr.data(), PortStr.data() + PortStr.size(), P);
                    if (Ec != std::errc{} || Ptr != PortStr.data() + PortStr.size() || P == 0U || P > 65535U)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "invalid port in registry URL"));
                    }
                    Out.Port = static_cast<std::uint16_t>(P);
                }
            }
            else
            {
                const std::size_t Colon = Authority.rfind(':');
                if (Colon != std::string_view::npos)
                {
                    Out.Host = std::string(Authority.substr(0U, Colon));
                    const std::string_view PortStr = Authority.substr(Colon + 1U);
                    unsigned int P = 0U;
                    const auto [Ptr, Ec] = std::from_chars(PortStr.data(), PortStr.data() + PortStr.size(), P);
                    if (Ec != std::errc{} || Ptr != PortStr.data() + PortStr.size() || P == 0U || P > 65535U)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "invalid port in registry URL"));
                    }
                    Out.Port = static_cast<std::uint16_t>(P);
                }
                else
                {
                    Out.Host = std::string(Authority);
                }
            }
            return Out;
        }

#if defined(_WIN32)
        struct ScopedWinHttp
        {
                HINTERNET Handle = nullptr;

                ~ScopedWinHttp()
                {
                    if (Handle != nullptr)
                    {
                        WinHttpCloseHandle(Handle);
                    }
                }
        };

        std::expected<HttpResponse, core::Diagnostic> performHttpRequest(std::string_view Method, std::string_view Url, std::span<const std::uint8_t> Body, std::string_view ContentType)
        {
            auto ParsedRes = parseHttpUrl(Url);
            if (!ParsedRes)
            {
                return std::unexpected(std::move(ParsedRes.error()));
            }
            const auto& Parsed = *ParsedRes;

            auto WideMethod = core::wideFromUtf8(Method);
            auto WideHost = core::wideFromUtf8(Parsed.Host);
            auto WidePath = core::wideFromUtf8(Parsed.PathAndQuery);
            if (!WideMethod || !WideHost || !WidePath)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "invalid UTF-8 in registry URL"));
            }

            const std::string AgentUtf8 = "ink-toolchain/" + core::DefaultInkVersion.toString();
            const std::wstring WideAgent = core::wideFromUtf8(AgentUtf8).value_or(L"ink-toolchain");
            ScopedWinHttp Session{WinHttpOpen(WideAgent.c_str(), WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
            if (Session.Handle == nullptr)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "WinHttpOpen failed (error " + std::to_string(GetLastError()) + ")"));
            }
            WinHttpSetTimeouts(Session.Handle, 15000, 15000, 30000, 30000);

            ScopedWinHttp Conn{WinHttpConnect(Session.Handle, WideHost->c_str(), Parsed.Port, 0)};
            if (Conn.Handle == nullptr)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "WinHttpConnect failed (error " + std::to_string(GetLastError()) + ")"));
            }

            const DWORD Flags = Parsed.IsHttps ? WINHTTP_FLAG_SECURE : 0U;
            ScopedWinHttp Req{WinHttpOpenRequest(Conn.Handle, WideMethod->c_str(), WidePath->c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, Flags)};
            if (Req.Handle == nullptr)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "WinHttpOpenRequest failed (error " + std::to_string(GetLastError()) + ")"));
            }

            std::wstring Headers;
            if (!ContentType.empty())
            {
                if (auto WideCt = core::wideFromUtf8(ContentType); WideCt.has_value())
                {
                    Headers = L"Content-Type: " + *WideCt + L"\r\n";
                }
            }
            const DWORD BodyLen = static_cast<DWORD>(Body.size());
            LPVOID BodyPtr = Body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<std::uint8_t*>(Body.data());
            if (!WinHttpSendRequest(Req.Handle, Headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : Headers.c_str(), static_cast<DWORD>(Headers.size()), BodyPtr, BodyLen, BodyLen, 0))
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "HTTP request failed to send (WinHTTP error " + std::to_string(GetLastError()) + ")"));
            }
            if (!WinHttpReceiveResponse(Req.Handle, nullptr))
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "HTTP response receive failed (WinHTTP error " + std::to_string(GetLastError()) + ")"));
            }

            DWORD StatusCode = 0U;
            DWORD StatusSize = sizeof(StatusCode);
            if (!WinHttpQueryHeaders(Req.Handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &StatusCode, &StatusSize, WINHTTP_NO_HEADER_INDEX))
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "failed to query HTTP status code"));
            }

            constexpr std::size_t MaxHttpResponseBytes = 128U * 1024U * 1024U;
            HttpResponse Resp;
            Resp.StatusCode = static_cast<int>(StatusCode);
            while (true)
            {
                DWORD Available = 0U;
                if (!WinHttpQueryDataAvailable(Req.Handle, &Available))
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "failed reading HTTP response availability"));
                }
                if (Available == 0U)
                {
                    break;
                }
                const std::size_t OldSize = Resp.Body.size();
                if (static_cast<std::size_t>(Available) > MaxHttpResponseBytes - OldSize)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "HTTP response exceeds maximum allowed size"));
                }
                Resp.Body.resize(OldSize + static_cast<std::size_t>(Available));
                DWORD ReadCount = 0U;
                if (!WinHttpReadData(Req.Handle, Resp.Body.data() + OldSize, Available, &ReadCount))
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "failed reading HTTP response body"));
                }
                Resp.Body.resize(OldSize + static_cast<std::size_t>(ReadCount));
            }
            return Resp;
        }
#else
        std::expected<HttpResponse, core::Diagnostic> performHttpRequest(std::string_view Method, std::string_view Url, std::span<const std::uint8_t> Body, std::string_view ContentType)
        {
            auto ParsedRes = parseHttpUrl(Url);
            if (!ParsedRes)
            {
                return std::unexpected(std::move(ParsedRes.error()));
            }
            const auto& Parsed = *ParsedRes;
            if (Parsed.IsHttps)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "HTTPS requires TLS transport on POSIX hosts"));
            }
            struct addrinfo Hints{};
            Hints.ai_family = AF_UNSPEC;
            Hints.ai_socktype = SOCK_STREAM;
            struct addrinfo* Res = nullptr;
            const std::string PortStr = std::to_string(Parsed.Port);
            if (::getaddrinfo(Parsed.Host.c_str(), PortStr.c_str(), &Hints, &Res) != 0 || Res == nullptr)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "failed to resolve registry host"));
            }
            int Sock = -1;
            for (auto* P = Res; P != nullptr; P = P->ai_next)
            {
                Sock = ::socket(P->ai_family, P->ai_socktype, P->ai_protocol);
                if (Sock >= 0 && ::connect(Sock, P->ai_addr, P->ai_addrlen) == 0)
                {
                    break;
                }
                if (Sock >= 0)
                {
                    ::close(Sock);
                    Sock = -1;
                }
            }
            ::freeaddrinfo(Res);
            if (Sock < 0)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "failed to connect to registry server"));
            }

            struct timeval Timeout{};
            Timeout.tv_sec = 30;
            Timeout.tv_usec = 0;
            ::setsockopt(Sock, SOL_SOCKET, SO_RCVTIMEO, &Timeout, sizeof(Timeout));
            ::setsockopt(Sock, SOL_SOCKET, SO_SNDTIMEO, &Timeout, sizeof(Timeout));

            const std::string Agent = "ink-toolchain/" + core::DefaultInkVersion.toString();
            std::string Req = std::string(Method) + " " + Parsed.PathAndQuery + " HTTP/1.1\r\nHost: " + Parsed.Host + ":" + PortStr + "\r\nUser-Agent: " + Agent + "\r\nConnection: close\r\nContent-Length: " + std::to_string(Body.size()) + "\r\n";
            if (!ContentType.empty())
            {
                Req += "Content-Type: " + std::string(ContentType) + "\r\n";
            }
            Req += "\r\n";
            auto SendAll = [&](const void* Data, std::size_t Len) -> bool
            {
                const auto* Ptr = static_cast<const char*>(Data);
                std::size_t Sent = 0U;
                while (Sent < Len)
                {
                    const ssize_t N = ::send(Sock, Ptr + Sent, Len - Sent, 0);
                    if (N < 0 && errno == EINTR)
                    {
                        continue;
                    }
                    if (N <= 0)
                    {
                        return false;
                    }
                    Sent += static_cast<std::size_t>(N);
                }
                return true;
            };
            if (!SendAll(Req.data(), Req.size()) || (!Body.empty() && !SendAll(Body.data(), Body.size())))
            {
                ::close(Sock);
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "failed sending HTTP request"));
            }
            constexpr std::size_t MaxHttpResponseBytes = 128U * 1024U * 1024U;
            std::vector<std::uint8_t> Raw;
            std::uint8_t Buf[4096];
            while (true)
            {
                const ssize_t N = ::recv(Sock, Buf, sizeof(Buf), 0);
                if (N < 0 && errno == EINTR)
                {
                    continue;
                }
                if (N < 0)
                {
                    ::close(Sock);
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "HTTP receive timed out or failed"));
                }
                if (N == 0)
                {
                    break;
                }
                if (static_cast<std::size_t>(N) > MaxHttpResponseBytes - Raw.size())
                {
                    ::close(Sock);
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "HTTP response exceeds maximum allowed size"));
                }
                Raw.insert(Raw.end(), Buf, Buf + N);
            }
            ::close(Sock);
            const std::string_view View(reinterpret_cast<const char*>(Raw.data()), Raw.size());
            const std::size_t HeaderEnd = View.find("\r\n\r\n");
            if (HeaderEnd == std::string_view::npos)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "malformed HTTP response"));
            }
            const std::size_t Sp1 = View.find(' ');
            int Code = 0;
            if (Sp1 != std::string_view::npos && Sp1 + 4U <= HeaderEnd)
            {
                std::from_chars(View.data() + Sp1 + 1U, View.data() + Sp1 + 4U, Code);
            }
            const std::string LowerHeaders = core::asciiToLower(View.substr(0U, HeaderEnd));
            const bool IsChunked = LowerHeaders.find("transfer-encoding:") != std::string::npos && LowerHeaders.find("chunked") != std::string::npos;
            HttpResponse Resp;
            Resp.StatusCode = Code;
            const std::string_view RawBody = View.substr(HeaderEnd + 4U);
            if (!IsChunked)
            {
                Resp.Body.assign(Raw.begin() + static_cast<std::ptrdiff_t>(HeaderEnd + 4U), Raw.end());
                return Resp;
            }
            std::size_t Cursor = 0U;
            while (Cursor < RawBody.size())
            {
                const std::size_t LineEnd = RawBody.find("\r\n", Cursor);
                if (LineEnd == std::string_view::npos)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "malformed HTTP chunked response"));
                }
                std::string_view SizeToken = RawBody.substr(Cursor, LineEnd - Cursor);
                if (const std::size_t Semi = SizeToken.find(';'); Semi != std::string_view::npos)
                {
                    SizeToken = SizeToken.substr(0U, Semi);
                }
                SizeToken = core::trimAscii(SizeToken);
                std::size_t ChunkSize = 0U;
                const auto ParsedChunk = std::from_chars(SizeToken.data(), SizeToken.data() + SizeToken.size(), ChunkSize, 16);
                if (ParsedChunk.ec != std::errc{} || ParsedChunk.ptr != SizeToken.data() + SizeToken.size())
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "invalid HTTP chunk size"));
                }
                Cursor = LineEnd + 2U;
                if (ChunkSize == 0U)
                {
                    break;
                }
                if (ChunkSize > RawBody.size() - Cursor || RawBody.size() - Cursor - ChunkSize < 2U)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "truncated HTTP chunk payload"));
                }
                const auto* DataPtr = reinterpret_cast<const std::uint8_t*>(RawBody.data() + Cursor);
                Resp.Body.insert(Resp.Body.end(), DataPtr, DataPtr + ChunkSize);
                Cursor += ChunkSize + 2U;
            }
            return Resp;
        }
#endif
    } // namespace

    std::expected<HttpResponse, core::Diagnostic> RegistryTransport::httpPut(std::string_view Url, std::span<const std::uint8_t>, std::string_view) const
    {
        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "registry transport does not support HTTP PUT"));
    }

    std::expected<HttpResponse, core::Diagnostic> RegistryTransport::httpPost(std::string_view Url, std::span<const std::uint8_t>, std::string_view) const
    {
        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "registry transport does not support HTTP POST"));
    }

    std::expected<std::vector<std::uint8_t>, core::Diagnostic> HttpRegistryTransport::httpGet(std::string_view Url) const
    {
        auto Resp = performHttpRequest("GET", Url, {}, "");
        if (!Resp)
        {
            return std::unexpected(std::move(Resp.error()));
        }
        if (Resp->StatusCode < 200 || Resp->StatusCode >= 300)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, std::string(Url), "HTTP GET returned status " + std::to_string(Resp->StatusCode)));
        }
        return std::move(Resp->Body);
    }

    std::expected<HttpResponse, core::Diagnostic> HttpRegistryTransport::httpPut(std::string_view Url, std::span<const std::uint8_t> Body, std::string_view ContentType) const
    {
        return performHttpRequest("PUT", Url, Body, ContentType);
    }

    std::expected<HttpResponse, core::Diagnostic> HttpRegistryTransport::httpPost(std::string_view Url, std::span<const std::uint8_t> Body, std::string_view ContentType) const
    {
        return performHttpRequest("POST", Url, Body, ContentType);
    }

    const HttpRegistryTransport& HttpRegistryTransport::defaultInstance() noexcept
    {
        static const HttpRegistryTransport Instance;
        return Instance;
    }
} // namespace ink::toolchain::workspace
