#include "ink/codegen/package_compiler.h"
#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/sha256.h"
#include "ink/frontend/context.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/toolchain/driver/driver_options.h"
#include "ink/toolchain/workspace/http_registry_client.h"
#include "ink/toolchain/workspace/prebuilt_packager.h"
#include "ink/toolchain/workspace/workspace_graph.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace
{
    namespace fs = std::filesystem;
    namespace ws = ink::toolchain::workspace;

    std::atomic<std::uint64_t> TempSeq{0U};

    struct ScopedTempDir
    {
            fs::path Root;

            ScopedTempDir()
            {
                std::error_code Ec;
                const auto Stamp = std::chrono::steady_clock::now().time_since_epoch().count();
                Root = fs::temp_directory_path(Ec) / ("ink_stage8_registry_test_" + std::to_string(Stamp) + "_" + std::to_string(TempSeq.fetch_add(1U)));
                fs::create_directories(Root, Ec);
            }

            ~ScopedTempDir()
            {
                std::error_code Ec;
                fs::remove_all(Root, Ec);
            }
    };

    std::string utf8Path(const fs::path& P)
    {
        const auto U8 = P.u8string();
        std::string S(reinterpret_cast<const char*>(U8.data()), U8.size());
        std::replace(S.begin(), S.end(), '\\', '/');
        return S;
    }

    void writeText(const fs::path& P, std::string_view Content)
    {
        std::error_code Ec;
        fs::create_directories(P.parent_path(), Ec);
        std::ofstream Out(P, std::ios::binary | std::ios::trunc);
        Out.write(Content.data(), static_cast<std::streamsize>(Content.size()));
    }

    // Minimal in-process loopback HTTP/1.1 registry server implementing Stage 8.5 protocol:
    //   PUT /v1/artifacts/{sha256}
    //   GET /v1/artifacts/{sha256}
    //   PUT /v1/packages/{name}/{version}/manifest.json (idempotent on identical body, 409 Conflict on overwrite!)
    //   GET /v1/packages/{name}/{version}/manifest.json
    //   GET /v1/packages/{name}/index.json
    class LoopbackRegistryServer final
    {
        public:
            LoopbackRegistryServer() = default;

            ~LoopbackRegistryServer()
            {
                stop();
            }

            bool start()
            {
#if defined(_WIN32)
                WSADATA Wsa{};
                if (WSAStartup(MAKEWORD(2, 2), &Wsa) != 0)
                {
                    return false;
                }
                WsaInit = true;
                ListenSock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
                if (ListenSock == INVALID_SOCKET)
                {
                    return false;
                }
#else
                ListenSock = ::socket(AF_INET, SOCK_STREAM, 0);
                if (ListenSock < 0)
                {
                    return false;
                }
#endif
                sockaddr_in Addr{};
                Addr.sin_family = AF_INET;
                Addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                Addr.sin_port = 0;
                if (::bind(ListenSock, reinterpret_cast<sockaddr*>(&Addr), sizeof(Addr)) != 0)
                {
                    return false;
                }
#if defined(_WIN32)
                int AddrLen = sizeof(Addr);
#else
                socklen_t AddrLen = sizeof(Addr);
#endif
                if (::getsockname(ListenSock, reinterpret_cast<sockaddr*>(&Addr), &AddrLen) != 0)
                {
                    return false;
                }
                Port = ntohs(Addr.sin_port);
                if (::listen(ListenSock, 16) != 0)
                {
                    return false;
                }
                Running.store(true);
                Worker = std::thread([this]()
                                     {
                                         serveLoop();
                                     });
                return true;
            }

            void stop()
            {
                if (!Running.exchange(false))
                {
                    return;
                }
#if defined(_WIN32)
                if (ListenSock != INVALID_SOCKET)
                {
                    ::closesocket(ListenSock);
                    ListenSock = INVALID_SOCKET;
                }
#else
                if (ListenSock >= 0)
                {
                    ::close(ListenSock);
                    ListenSock = -1;
                }
#endif
                if (Worker.joinable())
                {
                    Worker.join();
                }
#if defined(_WIN32)
                if (WsaInit)
                {
                    WSACleanup();
                    WsaInit = false;
                }
#endif
            }

            std::string baseUrl() const
            {
                return "http://127.0.0.1:" + std::to_string(Port);
            }

        private:
#if defined(_WIN32)
            using SockType = SOCKET;
            static constexpr SockType InvalidSock = INVALID_SOCKET;
            bool WsaInit = false;
#else
            using SockType = int;
            static constexpr SockType InvalidSock = -1;
#endif
            SockType ListenSock = InvalidSock;
            std::uint16_t Port = 0U;
            std::atomic<bool> Running{false};
            std::thread Worker;

            std::mutex StoreMutex;
            std::unordered_map<std::string, std::vector<std::uint8_t>> Artifacts;
            std::map<std::string, std::map<std::string, std::string>> Manifests; // pkg -> ver -> json

            static void closeSock(SockType S)
            {
#if defined(_WIN32)
                ::closesocket(S);
#else
                ::close(S);
#endif
            }

            void serveLoop()
            {
                while (Running.load())
                {
                    SockType Client = ::accept(ListenSock, nullptr, nullptr);
                    if (Client == InvalidSock)
                    {
                        break;
                    }
                    handleClient(Client);
                    closeSock(Client);
                }
            }

            void handleClient(SockType Client)
            {
                std::string Buffer;
                char Tmp[4096];
                std::size_t HeaderEnd = std::string::npos;
                std::size_t ContentLength = 0U;
                while (true)
                {
                    const auto N = ::recv(Client, Tmp, sizeof(Tmp), 0);
                    if (N <= 0)
                    {
                        break;
                    }
                    Buffer.append(Tmp, static_cast<std::size_t>(N));
                    if (HeaderEnd == std::string::npos)
                    {
                        HeaderEnd = Buffer.find("\r\n\r\n");
                        if (HeaderEnd != std::string::npos)
                        {
                            const std::string_view Headers(Buffer.data(), HeaderEnd);
                            std::string Lower(Headers);
                            std::transform(Lower.begin(), Lower.end(), Lower.begin(), [](unsigned char C)
                                           {
                                               return static_cast<char>(std::tolower(C));
                                           });
                            if (const std::size_t Cl = Lower.find("content-length:"); Cl != std::string::npos)
                            {
                                const std::size_t ValStart = Cl + 15U;
                                const std::size_t LineEnd = Lower.find("\r\n", ValStart);
                                const std::string ValStr = Lower.substr(ValStart, LineEnd == std::string::npos ? std::string::npos : (LineEnd - ValStart));
                                std::size_t V = 0U;
                                for (const char C : ValStr)
                                {
                                    if (C >= '0' && C <= '9')
                                    {
                                        V = V * 10U + static_cast<std::size_t>(C - '0');
                                    }
                                }
                                ContentLength = V;
                            }
                        }
                    }
                    if (HeaderEnd != std::string::npos && Buffer.size() >= HeaderEnd + 4U + ContentLength)
                    {
                        break;
                    }
                }
                if (HeaderEnd == std::string::npos)
                {
                    return;
                }
                const std::size_t FirstLineEnd = Buffer.find("\r\n");
                const std::string_view ReqLine(Buffer.data(), FirstLineEnd);
                const std::size_t Sp1 = ReqLine.find(' ');
                const std::size_t Sp2 = (Sp1 == std::string_view::npos) ? std::string_view::npos : ReqLine.find(' ', Sp1 + 1U);
                if (Sp1 == std::string_view::npos || Sp2 == std::string_view::npos)
                {
                    return;
                }
                const std::string Method(ReqLine.substr(0U, Sp1));
                const std::string Path(ReqLine.substr(Sp1 + 1U, Sp2 - Sp1 - 1U));
                const std::string Body = Buffer.substr(HeaderEnd + 4U, ContentLength);

                int Status = 404;
                std::string StatusText = "Not Found";
                std::string RespType = "application/json";
                std::vector<std::uint8_t> RespBody;

                {
                    std::lock_guard<std::mutex> Lock(StoreMutex);
                    if (Path.starts_with("/v1/artifacts/"))
                    {
                        const std::string Sha = Path.substr(14U);
                        if (Method == "PUT")
                        {
                            const auto BytesSpan = std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Body.data()), Body.size());
                            const std::string ActualSha = ink::core::toLowerHex(ink::core::sha256(BytesSpan));
                            if (ActualSha != Sha)
                            {
                                Status = 409;
                                StatusText = "Conflict";
                            }
                            else if (const auto It = Artifacts.find(Sha); It != Artifacts.end())
                            {
                                const bool Same = (It->second.size() == Body.size() && std::memcmp(It->second.data(), Body.data(), Body.size()) == 0);
                                Status = Same ? 200 : 409;
                                StatusText = Same ? "OK" : "Conflict";
                            }
                            else
                            {
                                Artifacts.emplace(Sha, std::vector<std::uint8_t>(BytesSpan.begin(), BytesSpan.end()));
                                Status = 201;
                                StatusText = "Created";
                            }
                        }
                        else if (Method == "GET")
                        {
                            if (const auto It = Artifacts.find(Sha); It != Artifacts.end())
                            {
                                Status = 200;
                                StatusText = "OK";
                                RespType = "application/octet-stream";
                                RespBody = It->second;
                            }
                        }
                    }
                    else if (Path.starts_with("/v1/packages/"))
                    {
                        const std::string Rest = Path.substr(13U);
                        const std::size_t Slash1 = Rest.find('/');
                        if (Slash1 != std::string::npos)
                        {
                            const std::string PkgName = Rest.substr(0U, Slash1);
                            const std::string Tail = Rest.substr(Slash1 + 1U);
                            if (Tail == "index.json" && Method == "GET")
                            {
                                if (const auto It = Manifests.find(PkgName); It != Manifests.end())
                                {
                                    std::ostringstream Out;
                                    Out << "{\"package\": \"" << PkgName << "\", \"versions\": [";
                                    bool First = true;
                                    for (const auto& [Ver, MJson] : It->second)
                                    {
                                        static_cast<void>(MJson);
                                        if (!First)
                                        {
                                            Out << ", ";
                                        }
                                        First = false;
                                        Out << "{\"version\": \"" << Ver << "\", \"manifest\": \"" << Ver << "/manifest.json\"}";
                                    }
                                    Out << "]}";
                                    const std::string Text = Out.str();
                                    Status = 200;
                                    StatusText = "OK";
                                    RespBody.assign(Text.begin(), Text.end());
                                }
                            }
                            else if (Tail.ends_with("/manifest.json"))
                            {
                                const std::string Ver = Tail.substr(0U, Tail.size() - 14U);
                                if (Method == "POST" || Method == "PUT")
                                {
                                    auto& VerMap = Manifests[PkgName];
                                    if (const auto VIt = VerMap.find(Ver); VIt != VerMap.end())
                                    {
                                        if (VIt->second == Body)
                                        {
                                            Status = 200;
                                            StatusText = "OK";
                                        }
                                        else
                                        {
                                            Status = 409;
                                            StatusText = "Conflict";
                                        }
                                    }
                                    else
                                    {
                                        VerMap.emplace(Ver, Body);
                                        Status = 201;
                                        StatusText = "Created";
                                    }
                                }
                                else if (Method == "GET")
                                {
                                    if (const auto PIt = Manifests.find(PkgName); PIt != Manifests.end())
                                    {
                                        if (const auto VIt = PIt->second.find(Ver); VIt != PIt->second.end())
                                        {
                                            Status = 200;
                                            StatusText = "OK";
                                            RespBody.assign(VIt->second.begin(), VIt->second.end());
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                std::ostringstream RespHdr;
                RespHdr << "HTTP/1.1 " << Status << " " << StatusText << "\r\nContent-Type: " << RespType << "\r\nContent-Length: " << RespBody.size() << "\r\nConnection: close\r\n\r\n";
                const std::string HdrStr = RespHdr.str();
                ::send(Client, HdrStr.data(), static_cast<int>(HdrStr.size()), 0);
                if (!RespBody.empty())
                {
                    ::send(Client, reinterpret_cast<const char*>(RespBody.data()), static_cast<int>(RespBody.size()), 0);
                }
            }
    };

    // Verifies Stage 8.5 remote HTTP(S) registry protocol over a real loopback TCP server using HttpRegistryTransport: artifact SHA-256 staging, atomic manifest registration, idempotent re-publish, HTTP 409 reject-overwrite on conflicting content, and WorkspaceResolver remote index/manifest/artifact fetch with SHA-256 verification.
    TEST(Stage8RemoteRegistryTest, PublishIdempotencyRejectOverwriteAndRemoteResolveOverRealHttp)
    {
        LoopbackRegistryServer Server;
        ASSERT_TRUE(Server.start());
        const std::string BaseUrl = Server.baseUrl();
        const auto& Http = ws::HttpRegistryTransport::defaultInstance();

        // 1. Direct artifact upload + SHA-256 mismatch rejection (409) + idempotent re-upload (200).
        const std::string Payload = "ink-remote-registry-payload";
        const auto PayloadSpan = std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Payload.data()), Payload.size());
        const std::string GoodSha = ink::core::toLowerHex(ink::core::sha256(PayloadSpan));
        const std::string BadSha(64U, '0');

        auto PutGood1 = Http.httpPut(BaseUrl + "/v1/artifacts/" + GoodSha, PayloadSpan, "application/octet-stream");
        ASSERT_TRUE(PutGood1.has_value());
        EXPECT_EQ(PutGood1->StatusCode, 201);

        // Idempotent re-upload of identical artifact succeeds with 200!
        auto PutGood2 = Http.httpPut(BaseUrl + "/v1/artifacts/" + GoodSha, PayloadSpan, "application/octet-stream");
        ASSERT_TRUE(PutGood2.has_value());
        EXPECT_EQ(PutGood2->StatusCode, 200);

        // Mismatched content digest is rejected with HTTP 409 Conflict!
        auto PutBad = Http.httpPut(BaseUrl + "/v1/artifacts/" + BadSha, PayloadSpan, "application/octet-stream");
        ASSERT_TRUE(PutBad.has_value());
        EXPECT_EQ(PutBad->StatusCode, 409);

        // GET retrieves identical bytes over real HTTP!
        auto Got = Http.httpGet(BaseUrl + "/v1/artifacts/" + GoodSha);
        ASSERT_TRUE(Got.has_value());
        EXPECT_EQ(std::string(Got->begin(), Got->end()), Payload);

        // 2. Version manifest registration: initial 201, idempotent re-PUT 200, conflicting overwrite 409!
        const std::string ManifestV1 = "{\"package\": \"remotepkg\", \"version\": \"1.0.0\", \"variants\": []}";
        const std::string ManifestConflict = "{\"package\": \"remotepkg\", \"version\": \"1.0.0\", \"variants\": [{\"tampered\": true}]}";
        const std::string ManUrl = BaseUrl + "/v1/packages/remotepkg/1.0.0/manifest.json";

        auto PutMan1 = Http.httpPut(ManUrl, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(ManifestV1.data()), ManifestV1.size()), "application/json");
        ASSERT_TRUE(PutMan1.has_value());
        EXPECT_EQ(PutMan1->StatusCode, 201);

        auto PutManIdem = Http.httpPut(ManUrl, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(ManifestV1.data()), ManifestV1.size()), "application/json");
        ASSERT_TRUE(PutManIdem.has_value());
        EXPECT_EQ(PutManIdem->StatusCode, 200);

        auto PutManConflict = Http.httpPut(ManUrl, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(ManifestConflict.data()), ManifestConflict.size()), "application/json");
        ASSERT_TRUE(PutManConflict.has_value());
        EXPECT_EQ(PutManConflict->StatusCode, 409);

        // Index JSON lists 1.0.0 and stored manifest remains untampered!
        auto IdxRes = Http.httpGet(BaseUrl + "/v1/packages/remotepkg/index.json");
        ASSERT_TRUE(IdxRes.has_value());
        const std::string IdxText(IdxRes->begin(), IdxRes->end());
        EXPECT_NE(IdxText.find("\"1.0.0\""), std::string::npos);

        auto StoredMan = Http.httpGet(ManUrl);
        ASSERT_TRUE(StoredMan.has_value());
        EXPECT_EQ(std::string(StoredMan->begin(), StoredMan->end()), ManifestV1);

        // 3. End-to-end PrebuiltPackager::publish to loopback HTTP registry + consumer WorkspaceResolver::resolve fetching over real HTTP!
        ScopedTempDir Tmp;
        auto HostTargetRes = ink::toolchain::driver::TargetSpecResolver::resolve({});
        ASSERT_TRUE(HostTargetRes.has_value());
        const auto& HostTarget = *HostTargetRes;

        // Build a minimal isolated sysroot containing std.builtin for fast no-core publish/resolve!
        const fs::path MiniSysroot = Tmp.Root / "sysroot";
        {
            const fs::path BuiltinSrc = fs::path(INK_REPO_SOURCE_DIR) / "src" / "std" / "builtin.ink";
            const fs::path BuiltinMeta = MiniSysroot / HostTarget.NormalizedTriple / "meta" / "std.builtin.inkmeta";
            const fs::path BuiltinObj = MiniSysroot / HostTarget.NormalizedTriple / "meta" / ("std.builtin" + HostTarget.ObjectFileExtension);
            std::error_code MkEc;
            fs::create_directories(BuiltinMeta.parent_path(), MkEc);

            ink::core::SourceManager BSources;
            ink::core::CollectingDiagnosticConsumer BCollector;
            ink::core::DiagnosticEngine BDiag(BSources);
            ink::core::ScopedDiagnosticConsumer BSub(BDiag, BCollector);
            ink::frontend::FrontendContext BFront(BSources, BDiag);
            ink::codegen::PackageBuildOptions BOpts;
            BOpts.PackageName = "std.builtin";
            BOpts.PackageSemVer = "0.1.0";
            BOpts.PackageRootDir = utf8Path(BuiltinSrc.parent_path());
            BOpts.SourceFilePaths = {utf8Path(BuiltinSrc)};
            BOpts.SourceInputs = {{utf8Path(BuiltinSrc), "std.builtin", false}};
            BOpts.Target = HostTarget.Target;
            BOpts.NormalizedTriple = HostTarget.NormalizedTriple;
            BOpts.Lints = ink::sema::LintRegistry::defaultInstance();
            BOpts.PublishPackage = true;
            BOpts.OutputInkMetaPath = utf8Path(BuiltinMeta);
            BOpts.OutputCodeArtifactPath = utf8Path(BuiltinObj);
            BOpts.PreprocOptions.Target = HostTarget.Target;
            BOpts.PreprocOptions.Mode = ink::frontend::preprocessor::BuildMode::Debug;
            BOpts.PreprocOptions.InkVersion = ink::core::DefaultInkVersion;
            BOpts.SessionOptions.CurrentPackageName = "std.builtin";
            BOpts.SessionOptions.PackageSemVer = "0.1.0";
            BOpts.SessionOptions.PackageRootDir = utf8Path(BuiltinSrc.parent_path());
            BOpts.SessionOptions.Mode = ink::sema::BootstrapMode::BuildingBuiltin;
            ink::codegen::PackageCompiler BComp(BFront);
            const auto BRes = BComp.compilePackage(BOpts);
            std::string BDiagDump;
            for (const auto& D : BCollector.diagnostics())
            {
                BDiagDump += D.code();
                for (const auto& A : D.Arguments)
                {
                    if (const auto* S = std::get_if<std::string>(&A.Value))
                    {
                        BDiagDump += " ";
                        BDiagDump += *S;
                    }
                }
                BDiagDump += "\n";
            }
            ASSERT_TRUE(BRes.Succeeded) << BDiagDump;
        }

        const fs::path PubWs = Tmp.Root / "pub_ws";
        writeText(PubWs / "ink.toml",
                  "[package]\n"
                  "name = \"httplib\"\n"
                  "version = \"1.2.3\"\n"
                  "kind = \"lib\"\n"
                  "no-core = true\n");
        writeText(PubWs / "src" / "mod.ink", "public func fortyTwo() -> i32 { return 42; }\n");

        ws::BuildPlanOptions PubPlanOpts;
        PubPlanOpts.ExplicitSysroot = utf8Path(MiniSysroot);
        PubPlanOpts.WriteLockfile = false;
        auto PubGraph = ws::WorkspaceResolver::resolve(utf8Path(PubWs), PubPlanOpts);
        ASSERT_TRUE(PubGraph.has_value());

        ws::PrebuiltPublishOptions PubOpts;
        PubOpts.BuildOptions = PubPlanOpts;
        PubOpts.OutputDir = utf8Path(Tmp.Root / "pub_stage");
        PubOpts.RemoteRegistryUrl = BaseUrl;

        ink::core::SourceManager PubSources;
        ink::core::CollectingDiagnosticConsumer PubCollector;
        ink::core::DiagnosticEngine PubDiag(PubSources);
        ink::core::ScopedDiagnosticConsumer PubSub(PubDiag, PubCollector);

        // Dry-run must NOT mutate the remote registry.
        {
            ws::PrebuiltPublishOptions DryOpts = PubOpts;
            DryOpts.DryRun = true;
            auto DryRes = ws::PrebuiltPackager::publish(*PubGraph, DryOpts, PubDiag);
            ASSERT_TRUE(DryRes.has_value());
            EXPECT_TRUE(DryRes->DryRun);
            EXPECT_FALSE(Http.httpGet(BaseUrl + "/v1/packages/httplib/index.json").has_value());
        }

        auto PubRes = ws::PrebuiltPackager::publish(*PubGraph, PubOpts, PubDiag);
        ASSERT_TRUE(PubRes.has_value()) << "PrebuiltPackager remote publish failed";
        ASSERT_EQ(PubRes->Artifacts.size(), 1U);

        // Fetch the published manifest and verify exact duplicate retry is idempotent (HTTP 200).
        const std::string HttplibManUrl = BaseUrl + "/v1/packages/httplib/1.2.3/manifest.json";
        auto PublishedMan = Http.httpGet(HttplibManUrl);
        ASSERT_TRUE(PublishedMan.has_value());
        auto RetryMan = Http.httpPost(HttplibManUrl, std::span<const std::uint8_t>(PublishedMan->data(), PublishedMan->size()), "application/json");
        ASSERT_TRUE(RetryMan.has_value());
        EXPECT_EQ(RetryMan->StatusCode, 200);

        // Re-publishing a freshly compiled build (different BuildUUID) for the same version/variant MUST be rejected (HTTP 409) without overwriting!
        auto PubResConflict = ws::PrebuiltPackager::publish(*PubGraph, PubOpts, PubDiag);
        ASSERT_FALSE(PubResConflict.has_value());
        EXPECT_EQ(PubResConflict.error().Kind, ink::core::DiagnosticKind::WorkspaceDependencyResolutionFailed);
        auto StoredAfterConflict = Http.httpGet(HttplibManUrl);
        ASSERT_TRUE(StoredAfterConflict.has_value());
        EXPECT_EQ(*StoredAfterConflict, *PublishedMan);

        // Consumer workspace declares httplib via remote index URL — resolves & fetches over real HTTP (no mock transport!)!
        const fs::path ConsumerWs = Tmp.Root / "consumer_ws";
        writeText(ConsumerWs / "ink.toml",
                  "[package]\n"
                  "name = \"consumer\"\n"
                  "version = \"0.1.0\"\n"
                  "kind = \"lib\"\n"
                  "no-core = true\n"
                  "\n"
                  "[dependencies]\n"
                  "httplib = { index = \"" +
                      BaseUrl + "/v1/packages/httplib/index.json\", version = \"^1.2.0\" }\n");
        writeText(ConsumerWs / "src" / "mod.ink", "import httplib;\npublic func useIt() -> i32 { return httplib.fortyTwo(); }\n");

        ws::BuildPlanOptions ConsOpts;
        ConsOpts.ExplicitSysroot = utf8Path(MiniSysroot);
        ConsOpts.RegistryCacheDir = utf8Path(Tmp.Root / "reg_cache");
        ConsOpts.WriteLockfile = true;
        auto ConsGraph = ws::WorkspaceResolver::resolve(utf8Path(ConsumerWs), ConsOpts);
        ASSERT_TRUE(ConsGraph.has_value()) << "Remote HTTP WorkspaceResolver::resolve failed";
        const auto DepIdx = ConsGraph->findNode("httplib");
        ASSERT_TRUE(DepIdx.has_value());
        EXPECT_TRUE(ConsGraph->Nodes[*DepIdx].isPrebuilt());
        ASSERT_TRUE(ConsGraph->Nodes[*DepIdx].PrebuiltInkMetaPath.has_value());
        EXPECT_TRUE(fs::is_regular_file(fs::path(*ConsGraph->Nodes[*DepIdx].PrebuiltInkMetaPath)));

        // Offline mode resolves from the newly populated local cache + lockfile WITHOUT hitting the server!
        Server.stop();
        ws::BuildPlanOptions OfflineOpts = ConsOpts;
        OfflineOpts.Offline = true;
        OfflineOpts.Locked = true;
        auto OfflineGraph = ws::WorkspaceResolver::resolve(utf8Path(ConsumerWs), OfflineOpts);
        ASSERT_TRUE(OfflineGraph.has_value()) << "Offline locked replay from fetched registry cache failed";
    }
} // namespace
