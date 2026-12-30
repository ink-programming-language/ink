#include "ink/core/support/json_string.h"
#include "ink/toolchain/lsp/lsp_server.h"

#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/support/uri.h"
#include "ink/core/support/version.h"
#include "ink/toolchain/formats/json_mini.h"

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <cstdint>
#include <sstream>
#include <vector>

namespace ink::toolchain::lsp
{
    namespace
    {
        using formats::findKey;
        using formats::JsonArray;
        using formats::JsonObject;
        using formats::JsonValue;
        using formats::serializeJson;

        namespace JsonRpcErrorCode
        {
            inline constexpr std::int64_t ParseError = -32700;
            inline constexpr std::int64_t InvalidRequest = -32600;
            inline constexpr std::int64_t MethodNotFound = -32601;
            inline constexpr std::int64_t InvalidParams = -32602;
            inline constexpr std::int64_t ServerNotInitialized = -32002;
            inline constexpr std::int64_t RequestCancelled = -32800;
        } // namespace JsonRpcErrorCode

        namespace LspDiagnosticSeverity
        {
            inline constexpr std::int64_t Error = 1;
            inline constexpr std::int64_t Warning = 2;
            inline constexpr std::int64_t Information = 3;
        } // namespace LspDiagnosticSeverity

        namespace LspCompletionItemKind
        {
            inline constexpr int Text = 1;
            inline constexpr int Method = 2;
            inline constexpr int Function = 3;
            inline constexpr int Field = 5;
            inline constexpr int Variable = 6;
            inline constexpr int Interface = 8;
            inline constexpr int Module = 9;
            inline constexpr int Keyword = 14;
            inline constexpr int Snippet = 15;
            inline constexpr int EnumMember = 20;
            inline constexpr int Struct = 22;
        } // namespace LspCompletionItemKind

        namespace LspInlayHintKind
        {
            inline constexpr std::int64_t Type = 1;
            inline constexpr std::int64_t Parameter = 2;
        } // namespace LspInlayHintKind

        struct ResolvedTextDocument
        {
                std::string CanonicalPath;
                std::optional<ide::DocumentSnapshot> Document;

                std::string_view text() const noexcept
                {
                    return (Document && Document->Utf8Text != nullptr) ? std::string_view(*Document->Utf8Text) : std::string_view{};
                }
        };

        std::optional<ResolvedTextDocument> resolveTextDocument(const JsonObject& Params, const ide::AnalysisSnapshot& Snap, bool RequireContent)
        {
            const auto* Td = findKey(Params, "textDocument");
            if (!Td || !Td->asObject())
            {
                return std::nullopt;
            }
            const auto* UriVal = findKey(*Td->asObject(), "uri");
            if (!UriVal || !UriVal->asString())
            {
                return std::nullopt;
            }
            const auto PathOpt = LspServer::uriToFilePath(*UriVal->asString());
            if (!PathOpt)
            {
                return std::nullopt;
            }
            auto DocOpt = Snap.document(*PathOpt);
            if (RequireContent && (!DocOpt || DocOpt->Utf8Text == nullptr))
            {
                return std::nullopt;
            }
            return ResolvedTextDocument{*PathOpt, std::move(DocOpt)};
        }

        JsonObject makeRangeJson(OffsetCoordinateMapper& Mapper, core::SourceRange Span);

        JsonObject workspaceEditToJson(const ide::WorkspaceEdit& Edit, PositionEncoding Enc)
        {
            JsonObject Changes;
            for (const auto& [FilePath, Edits] : Edit.FileEdits)
            {
                const auto OrigIt = Edit.OriginalDocuments.find(FilePath);
                const std::string_view OrigText = (OrigIt != Edit.OriginalDocuments.end() && OrigIt->second.Utf8Text != nullptr) ? std::string_view(*OrigIt->second.Utf8Text) : std::string_view{};
                OffsetCoordinateMapper Mapper(OrigText, Enc);
                JsonArray EditArr;
                for (const auto& E : Edits)
                {
                    JsonObject EObj;
                    EObj["range"] = JsonValue{makeRangeJson(Mapper, E.Span)};
                    EObj["newText"] = JsonValue{E.Replacement};
                    EditArr.push_back(JsonValue{std::move(EObj)});
                }
                Changes[LspServer::filePathToUri(FilePath)] = JsonValue{std::move(EditArr)};
            }
            JsonObject WsEdit;
            WsEdit["changes"] = JsonValue{std::move(Changes)};
            return WsEdit;
        }

        JsonObject makeRangeJson(OffsetCoordinateMapper& Mapper, core::SourceRange Span)
        {
            const std::uint32_t B = Span.isValid() ? static_cast<std::uint32_t>(Span.getBegin().getByteOffset()) : 0U;
            const std::uint32_t E = Span.isValid() ? static_cast<std::uint32_t>(Span.getEnd().getByteOffset()) : B;
            const auto StartPos = Mapper.position(B).value_or(std::pair{0U, 0U});
            const auto EndPos = Mapper.position(E).value_or(StartPos);
            JsonObject StartObj;
            StartObj["line"] = JsonValue{static_cast<std::int64_t>(StartPos.first)};
            StartObj["character"] = JsonValue{static_cast<std::int64_t>(StartPos.second)};
            JsonObject EndObj;
            EndObj["line"] = JsonValue{static_cast<std::int64_t>(EndPos.first)};
            EndObj["character"] = JsonValue{static_cast<std::int64_t>(EndPos.second)};
            JsonObject RangeObj;
            RangeObj["start"] = JsonValue{std::move(StartObj)};
            RangeObj["end"] = JsonValue{std::move(EndObj)};
            return RangeObj;
        }

        JsonObject makeRangeJson(std::string_view Text, core::SourceRange Span, PositionEncoding Enc)
        {
            OffsetCoordinateMapper Mapper(Text, Enc);
            return makeRangeJson(Mapper, Span);
        }

        // Caches OffsetCoordinateMapper instances per canonical file path across multi-location responses.
        class SnapshotMapperCache final
        {
            public:
                SnapshotMapperCache(const ide::AnalysisSnapshot& Snap, PositionEncoding Enc) noexcept
                    : Snap(Snap),
                      Encoding(Enc)
                {
                }

                OffsetCoordinateMapper& forPath(const std::string& CanonicalPath)
                {
                    if (const auto It = Entries.find(CanonicalPath); It != Entries.end())
                    {
                        return *It->second.Mapper;
                    }
                    auto Doc = Snap.document(CanonicalPath);
                    std::shared_ptr<const std::string> Backing = (Doc && Doc->Utf8Text != nullptr) ? Doc->Utf8Text : EmptyText;
                    auto Mapper = std::make_unique<OffsetCoordinateMapper>(*Backing, Encoding);
                    auto [It, Inserted] = Entries.emplace(CanonicalPath, CachedEntry{std::move(Backing), std::move(Mapper)});
                    (void)Inserted;
                    return *It->second.Mapper;
                }

            private:
                struct CachedEntry
                {
                        std::shared_ptr<const std::string> Backing;
                        std::unique_ptr<OffsetCoordinateMapper> Mapper;
                };

                const ide::AnalysisSnapshot& Snap;
                PositionEncoding Encoding;
                std::shared_ptr<const std::string> EmptyText = std::make_shared<const std::string>();
                std::unordered_map<std::string, CachedEntry> Entries;
        };

        const JsonObject& paramsObjectOrEmpty(const JsonValue* ParamsNode) noexcept
        {
            static const JsonObject EmptyObj;
            return ParamsNode && ParamsNode->asObject() ? *ParamsNode->asObject() : EmptyObj;
        }

        std::optional<std::uint32_t> extractOffset(const OffsetCoordinateMapper& Mapper, const JsonValue* Position)
        {
            if (!Position || !Position->asObject())
            {
                return std::nullopt;
            }
            const auto* Line = findKey(*Position->asObject(), "line");
            const auto* Character = findKey(*Position->asObject(), "character");
            if (!Line || !Line->asInt() || !std::in_range<std::uint32_t>(*Line->asInt()) || !Character || !Character->asInt() || !std::in_range<std::uint32_t>(*Character->asInt()))
            {
                return std::nullopt;
            }
            return Mapper.offset(static_cast<std::uint32_t>(*Line->asInt()), static_cast<std::uint32_t>(*Character->asInt()));
        }

        std::optional<core::SourceRange> extractRange(const OffsetCoordinateMapper& Mapper, const JsonValue* Range)
        {
            if (!Range || !Range->asObject())
            {
                return std::nullopt;
            }
            const auto Begin = extractOffset(Mapper, findKey(*Range->asObject(), "start"));
            const auto End = extractOffset(Mapper, findKey(*Range->asObject(), "end"));
            if (!Begin || !End || *Begin > *End)
            {
                return std::nullopt;
            }
            return core::SourceRange(core::SourceLocation::fromByteOffset(*Begin), core::SourceLocation::fromByteOffset(*End));
        }

        std::optional<std::pair<std::string, std::uint32_t>> extractDocPosition(const JsonObject& Params, const ide::AnalysisSnapshot& Snap, PositionEncoding Enc)
        {
            const auto* PosVal = findKey(Params, "position");
            if (PosVal == nullptr || PosVal->asObject() == nullptr)
            {
                return std::nullopt;
            }
            const auto Doc = resolveTextDocument(Params, Snap, true);
            if (!Doc)
            {
                return std::nullopt;
            }
            const auto ByteOpt = extractOffset(OffsetCoordinateMapper(Doc->text(), Enc), PosVal);
            if (!ByteOpt)
            {
                return std::nullopt;
            }
            return std::pair{Doc->CanonicalPath, *ByteOpt};
        }

        int mapCompletionItemKind(ide::CompletionCandidate::Kind Kind) noexcept
        {
            switch (Kind)
            {
            case ide::CompletionCandidate::Kind::Module:
                return LspCompletionItemKind::Module;
            case ide::CompletionCandidate::Kind::Type:
                return LspCompletionItemKind::Struct;
            case ide::CompletionCandidate::Kind::Interface:
                return LspCompletionItemKind::Interface;
            case ide::CompletionCandidate::Kind::EnumVariant:
                return LspCompletionItemKind::EnumMember;
            case ide::CompletionCandidate::Kind::Function:
                return LspCompletionItemKind::Function;
            case ide::CompletionCandidate::Kind::Method:
                return LspCompletionItemKind::Method;
            case ide::CompletionCandidate::Kind::Field:
                return LspCompletionItemKind::Field;
            case ide::CompletionCandidate::Kind::Variable:
                return LspCompletionItemKind::Variable;
            case ide::CompletionCandidate::Kind::Attribute:
            case ide::CompletionCandidate::Kind::Decorator:
                return LspCompletionItemKind::Snippet;
            case ide::CompletionCandidate::Kind::Keyword:
                return LspCompletionItemKind::Keyword;
            }
            return LspCompletionItemKind::Text;
        }
    } // namespace

    LspServer::LspServer(std::unique_ptr<JsonRpcTransport> Transport, ide::AnalysisHost& Host, ide::VirtualFileSystem& Vfs, LspServerOptions Options)
        : Transport(std::move(Transport)),
          Host(Host),
          Vfs(Vfs),
          Options(std::move(Options)),
          NegotiatedEncoding(this->Options.PreferredEncoding)
    {
    }

    LspServer::~LspServer() = default;

    std::string LspServer::filePathToUri(std::string_view CanonicalPath)
    {
        if (CanonicalPath.starts_with("ink-meta://") || CanonicalPath.starts_with("file://"))
        {
            return std::string(CanonicalPath);
        }
        return core::filePathToUri(ide::VirtualFileSystem::normalizePath(CanonicalPath));
    }

    std::optional<std::string> LspServer::uriToFilePath(std::string_view Uri)
    {
        const auto Decoded = core::uriToFilePath(Uri);
        if (!Decoded)
        {
            return std::nullopt;
        }
        return ide::VirtualFileSystem::normalizePath(*Decoded);
    }

    int LspServer::run()
    {
        // Only the worker touches the host, VFS, session state and output stream. The reader can
        // cancel a queued or running request without waiting for a long analysis to finish.
        struct Frame
        {
                JsonValue Root;
                std::string Id;
                core::CancellationToken Cancel;
                bool InvalidJson = false;
        };

        std::mutex Mutex;
        std::condition_variable Ready;
        std::deque<Frame> Pending;
        std::unordered_map<std::string, core::CancellationSource> Requests;
        bool Done = false;
        auto Work = [&]()
        {
            for (;;)
            {
                std::unique_lock Lock(Mutex);
                Ready.wait(Lock, [&]()
                           {
                               return Done || !Pending.empty();
                           });
                if (Pending.empty())
                {
                    return;
                }
                auto Current = std::move(Pending.front());
                Pending.pop_front();
                Lock.unlock();

                if (Current.InvalidJson)
                {
                    sendError("null", JsonRpcErrorCode::ParseError, "parse error");
                    continue;
                }
                const auto& Object = *Current.Root.asObject();
                const auto& Method = *findKey(Object, "method")->asString();
                const auto* Params = findKey(Object, "params");
                if (Current.Id.empty())
                {
                    handleNotification(Method, Params);
                    continue;
                }
                ActiveRequest = Current.Cancel;
                if (ActiveRequest.isCancelled())
                {
                    sendError(Current.Id, JsonRpcErrorCode::RequestCancelled, "request cancelled");
                }
                else
                {
                    handleRequest(Current.Id, Method, Params);
                }
                ActiveRequest = {};
                Lock.lock();
                Requests.erase(Current.Id);
            }
        };

        std::jthread Worker(Work);
        bool ReadFailed = false;
        for (;;)
        {
            auto Input = Transport->readFrame();
            if (!Input || !*Input)
            {
                ReadFailed = !Input;
                break;
            }
            Frame Current;
            bool Exit = false;
            auto Root = formats::parseJson(**Input);
            if (!Root)
            {
                Current.InvalidJson = true;
            }
            else
            {
                const auto* Object = Root->asObject();
                const auto* Method = Object ? findKey(*Object, "method") : nullptr;
                if (!Method || !Method->asString())
                {
                    continue;
                }
                const auto* Id = findKey(*Object, "id");
                if (!Id && *Method->asString() == "$/cancelRequest")
                {
                    const auto* Params = findKey(*Object, "params");
                    const auto* Target = Params && Params->asObject() ? findKey(*Params->asObject(), "id") : nullptr;
                    if (Target)
                    {
                        const auto Key = serializeJson(*Target);
                        std::lock_guard Lock(Mutex);
                        if (auto It = Requests.find(Key); It != Requests.end())
                        {
                            It->second.cancel();
                        }
                    }
                    continue;
                }
                Exit = !Id && *Method->asString() == "exit";
                if (Id)
                {
                    Current.Id = serializeJson(*Id);
                }
                Current.Root = std::move(*Root);
            }
            {
                std::lock_guard Lock(Mutex);
                if (!Current.Id.empty())
                {
                    Current.Cancel = Requests.try_emplace(Current.Id).first->second.token();
                }
                Pending.push_back(std::move(Current));
            }
            Ready.notify_one();
            if (Exit)
            {
                break;
            }
        }
        {
            std::lock_guard Lock(Mutex);
            Done = true;
            if (ReadFailed)
            {
                for (auto& [Id, Source] : Requests)
                {
                    Source.cancel();
                }
            }
        }
        Ready.notify_one();
        Worker.join();
        return ReadFailed ? 1 : ExitCode;
    }

    void LspServer::sendResponse(std::string_view RequestIdJson, std::string_view ResultJson)
    {
        if (ActiveRequest.isCancelled())
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        std::string Msg = "{\"jsonrpc\":\"2.0\",\"id\":";
        Msg.append(RequestIdJson);
        Msg.append(",\"result\":");
        Msg.append(ResultJson);
        Msg.push_back('}');
        static_cast<void>(Transport->writeFrame(Msg));
    }

    void LspServer::sendError(std::string_view RequestIdJson, std::int64_t Code, std::string_view Message)
    {
        std::string Msg = "{\"jsonrpc\":\"2.0\",\"id\":";
        Msg.append(RequestIdJson);
        Msg.append(",\"error\":{\"code\":");
        Msg.append(std::to_string(Code));
        Msg.append(",\"message\":");
        Msg.append(core::quoteJsonString(Message));
        Msg.append("}}");
        static_cast<void>(Transport->writeFrame(Msg));
    }

    void LspServer::sendNotification(std::string_view Method, std::string_view ParamsJson)
    {
        std::string Msg = "{\"jsonrpc\":\"2.0\",\"method\":";
        Msg.append(core::quoteJsonString(Method));
        Msg.append(",\"params\":");
        Msg.append(ParamsJson);
        Msg.push_back('}');
        static_cast<void>(Transport->writeFrame(Msg));
    }

    void LspServer::publishDiagnosticsFor(std::string_view CanonicalPath, const ide::AnalysisSnapshot& Snap)
    {
        if (!Host.isCurrent(Snap))
        {
            return;
        }
        const auto DocOpt = Snap.document(CanonicalPath);
        const std::string_view Text = (DocOpt && DocOpt->Utf8Text != nullptr) ? std::string_view(*DocOpt->Utf8Text) : std::string_view{};
        OffsetCoordinateMapper Mapper(Text, NegotiatedEncoding);
        auto DiagsRes = Snap.diagnostics(CanonicalPath, core::CancellationToken{});
        if (!DiagsRes)
        {
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            return;
        }

        JsonArray DiagArr;
        SnapshotMapperCache RelatedMappers(Snap, NegotiatedEncoding);
        for (const auto& D : *DiagsRes)
        {
            const auto Formatted = core::formatDiagnosticMessage(D);
            JsonObject Item;
            Item["range"] = JsonValue{makeRangeJson(Mapper, D.Span)};
            const auto Sev = D.effectiveSeverity();
            Item["severity"] = JsonValue{Sev == core::DiagnosticSeverity::Error ? LspDiagnosticSeverity::Error : (Sev == core::DiagnosticSeverity::Warning ? LspDiagnosticSeverity::Warning : LspDiagnosticSeverity::Information)};
            Item["code"] = JsonValue{std::string(core::diagnosticCode(D.Kind))};
            Item["source"] = JsonValue{std::string("ink")};
            Item["message"] = JsonValue{Formatted.Message};

            if (!D.Related.empty())
            {
                JsonArray RelArr;
                for (std::size_t I = 0U; I < D.Related.size(); ++I)
                {
                    const auto& Rel = D.Related[I];
                    if (auto RelLoc = Snap.diagnosticLocation(CanonicalPath, Rel.Source, Rel.Span); RelLoc.has_value())
                    {
                        JsonObject LocObj;
                        LocObj["uri"] = JsonValue{filePathToUri(RelLoc->CanonicalPath)};
                        LocObj["range"] = JsonValue{makeRangeJson(RelatedMappers.forPath(RelLoc->CanonicalPath), RelLoc->Span)};
                        JsonObject RelObj;
                        RelObj["location"] = JsonValue{std::move(LocObj)};
                        std::string NoteMsg = (I < Formatted.Notes.size() && !Formatted.Notes[I].Message.empty()) ? Formatted.Notes[I].Message : std::string(core::diagnosticRelatedKindName(Rel.Kind));
                        if (NoteMsg.empty())
                        {
                            NoteMsg = "related diagnostic site";
                        }
                        RelObj["message"] = JsonValue{std::move(NoteMsg)};
                        RelArr.push_back(JsonValue{std::move(RelObj)});
                    }
                }
                if (!RelArr.empty())
                {
                    Item["relatedInformation"] = JsonValue{std::move(RelArr)};
                }
            }
            DiagArr.push_back(JsonValue{std::move(Item)});
        }

        JsonObject Params;
        Params["uri"] = JsonValue{filePathToUri(CanonicalPath)};
        if (DocOpt && DocOpt->DocumentVersion.has_value())
        {
            Params["version"] = JsonValue{*DocOpt->DocumentVersion};
        }
        Params["diagnostics"] = JsonValue{std::move(DiagArr)};
        sendNotification("textDocument/publishDiagnostics", serializeJson(JsonValue{std::move(Params)}));
    }

    void LspServer::handleNotification(std::string_view Method, const formats::JsonValue* ParamsNode)
    {
        if (Method == "exit")
        {
            ExitCode = ShutdownRequested ? 0 : 1;
            return;
        }
        if (!ParamsNode || !ParamsNode->asObject())
        {
            return;
        }
        const auto& Params = *ParamsNode->asObject();

        if (Method == "textDocument/didOpen")
        {
            const auto* Td = findKey(Params, "textDocument");
            if (Td == nullptr || Td->asObject() == nullptr)
            {
                return;
            }
            const auto* UriVal = findKey(*Td->asObject(), "uri");
            const auto* VerVal = findKey(*Td->asObject(), "version");
            const auto* TextVal = findKey(*Td->asObject(), "text");
            if (!UriVal || !UriVal->asString() || !VerVal || !VerVal->asInt() || !TextVal || !TextVal->asString())
            {
                return;
            }
            const auto PathOpt = uriToFilePath(*UriVal->asString());
            if (!PathOpt)
            {
                return;
            }
            OpenDocVersions[*PathOpt] = *VerVal->asInt();
            Vfs.setOverlay(*PathOpt, *VerVal->asInt(), *TextVal->asString());
            const auto SnapBefore = Host.snapshot();
            if (SnapBefore.generation() == 0U || !SnapBefore.isWorkspaceMode())
            {
                Host.openStandaloneFile(*PathOpt, Options.EnvOptions, Options.AllowComptimeIo);
            }
            else
            {
                const std::array<std::string, 1U> Changed{*PathOpt};
                Host.applyFileChanges(Changed);
            }
            publishDiagnosticsFor(*PathOpt, Host.snapshot());
            return;
        }

        if (Method == "textDocument/didChange")
        {
            const auto* Td = findKey(Params, "textDocument");
            const auto* Changes = findKey(Params, "contentChanges");
            if (!Td || !Td->asObject() || !Changes || !Changes->asArray())
            {
                return;
            }
            const auto* UriVal = findKey(*Td->asObject(), "uri");
            const auto* VerVal = findKey(*Td->asObject(), "version");
            if (!UriVal || !UriVal->asString() || !VerVal || !VerVal->asInt())
            {
                return;
            }
            const auto PathOpt = uriToFilePath(*UriVal->asString());
            if (!PathOpt)
            {
                return;
            }
            const std::int64_t NewVer = *VerVal->asInt();
            if (const auto VIt = OpenDocVersions.find(*PathOpt); VIt != OpenDocVersions.end() && NewVer < VIt->second)
            {
                // Ignore stale out-of-order version!
                return;
            }
            std::string CurText;
            if (auto Read = Vfs.readFile(*PathOpt); Read.has_value())
            {
                CurText = std::move(*Read);
            }
            for (const auto& ChangeVal : *Changes->asArray())
            {
                const auto* ChangeObj = ChangeVal.asObject();
                if (ChangeObj == nullptr)
                {
                    continue;
                }
                const auto* TextVal = findKey(*ChangeObj, "text");
                if (TextVal == nullptr || TextVal->asString() == nullptr)
                {
                    continue;
                }
                const auto* RangeVal = findKey(*ChangeObj, "range");
                if (RangeVal == nullptr)
                {
                    CurText = *TextVal->asString();
                }
                else
                {
                    const auto Range = extractRange(OffsetCoordinateMapper(CurText, NegotiatedEncoding), RangeVal);
                    if (!Range)
                    {
                        return;
                    }
                    const auto Start = Range->getBegin().getByteOffset();
                    CurText.replace(Start, Range->getEnd().getByteOffset() - Start, *TextVal->asString());
                }
            }
            OpenDocVersions[*PathOpt] = NewVer;
            Vfs.setOverlay(*PathOpt, NewVer, std::move(CurText));
            const std::array<std::string, 1U> Changed{*PathOpt};
            Host.applyFileChanges(Changed);
            publishDiagnosticsFor(*PathOpt, Host.snapshot());
            return;
        }

        if (Method == "textDocument/didClose")
        {
            const auto* Td = findKey(Params, "textDocument");
            if (Td && Td->asObject())
            {
                if (const auto* UriVal = findKey(*Td->asObject(), "uri"); UriVal && UriVal->asString())
                {
                    if (const auto PathOpt = uriToFilePath(*UriVal->asString()))
                    {
                        OpenDocVersions.erase(*PathOpt);
                        Vfs.removeOverlay(*PathOpt);
                        const auto SnapBefore = Host.snapshot();
                        if (!SnapBefore.isWorkspaceMode())
                        {
                            Host.closeStandaloneFile(*PathOpt);
                        }
                        else
                        {
                            const std::array<std::string, 1U> Changed{*PathOpt};
                            Host.applyFileChanges(Changed);
                        }
                    }
                }
            }
            return;
        }

        if (Method == "textDocument/didSave")
        {
            const auto* Td = findKey(Params, "textDocument");
            if (Td && Td->asObject())
            {
                if (const auto* UriVal = findKey(*Td->asObject(), "uri"); UriVal && UriVal->asString())
                {
                    if (const auto PathOpt = uriToFilePath(*UriVal->asString()))
                    {
                        const std::array<std::string, 1U> Changed{*PathOpt};
                        Host.applyFileChanges(Changed);
                        publishDiagnosticsFor(*PathOpt, Host.snapshot());
                    }
                }
            }
            return;
        }
    }

    void LspServer::handleRequest(std::string_view RequestIdJson, std::string_view Method, const formats::JsonValue* ParamsNode)
    {
        if (Method == "shutdown")
        {
            ShutdownRequested = true;
            sendResponse(RequestIdJson, "null");
            return;
        }
        if (ShutdownRequested)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::InvalidRequest, "server is shutting down");
            return;
        }
        if (!Initialized && Method != "initialize")
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ServerNotInitialized, "server not initialized");
            return;
        }
        if (Method == "initialize")
        {
            handleInitialize(RequestIdJson, ParamsNode);
            return;
        }

        using HandlerFn = void (LspServer::*)(std::string_view, const formats::JsonValue*, const ide::AnalysisSnapshot&);
        struct RequestRoute
        {
                std::string_view Method;
                HandlerFn Handler;
        };
        static constexpr RequestRoute Routes[] = {
            {"ink/signaturePreview", &LspServer::handleSignaturePreview},
            {"ink/inactiveRanges", &LspServer::handleInactiveRanges},
            {"textDocument/hover", &LspServer::handleHover},
            {"textDocument/definition", &LspServer::handleDefinition},
            {"textDocument/references", &LspServer::handleReferences},
            {"textDocument/prepareRename", &LspServer::handlePrepareRename},
            {"textDocument/rename", &LspServer::handleRename},
            {"textDocument/completion", &LspServer::handleCompletion},
            {"textDocument/signatureHelp", &LspServer::handleSignatureHelp},
            {"textDocument/semanticTokens/full", &LspServer::handleSemanticTokensFull},
            {"textDocument/inlayHint", &LspServer::handleInlayHint},
            {"textDocument/formatting", &LspServer::handleDocumentFormatting},
            {"textDocument/rangeFormatting", &LspServer::handleRangeFormatting},
            {"textDocument/codeAction", &LspServer::handleCodeAction},
            {"ink/expandMeta", &LspServer::handleExpandMeta},
            {"ink/viewLayout", &LspServer::handleViewLayout},
            {"ink/viewHir", &LspServer::handleViewHir},
        };

        for (const auto& Route : Routes)
        {
            if (Route.Method == Method)
            {
                const ide::AnalysisSnapshot Snap = Host.snapshot();
                (this->*Route.Handler)(RequestIdJson, ParamsNode, Snap);
                return;
            }
        }
        sendError(RequestIdJson, JsonRpcErrorCode::MethodNotFound, "method not found: " + std::string(Method));
    }

    void LspServer::handleInitialize(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        Initialized = true;
        // Negotiate positionEncoding from client capabilities.general.positionEncodings.
        NegotiatedEncoding = PositionEncoding::Utf16;
        if (const auto* Caps = findKey(Params, "capabilities"); Caps && Caps->asObject())
        {
            if (const auto* Gen = findKey(*Caps->asObject(), "general"); Gen && Gen->asObject())
            {
                if (const auto* Encs = findKey(*Gen->asObject(), "positionEncodings"); Encs && Encs->asArray())
                {
                    bool ClientSupportsUtf8 = false;
                    for (const auto& E : *Encs->asArray())
                    {
                        if (E.asString() && *E.asString() == "utf-8")
                        {
                            ClientSupportsUtf8 = true;
                        }
                    }
                    if (ClientSupportsUtf8 && Options.PreferredEncoding == PositionEncoding::Utf8)
                    {
                        NegotiatedEncoding = PositionEncoding::Utf8;
                    }
                }
            }
        }

        JsonObject Legend;
        JsonArray Types;
        for (const std::string_view T : ide::SemanticTokenTypeNames)
        {
            Types.push_back(JsonValue{std::string(T)});
        }
        JsonArray Mods;
        for (const std::string_view M : ide::SemanticTokenModifierNames)
        {
            Mods.push_back(JsonValue{std::string(M)});
        }
        Legend["tokenTypes"] = JsonValue{std::move(Types)};
        Legend["tokenModifiers"] = JsonValue{std::move(Mods)};

        JsonObject SemTokCap;
        SemTokCap["legend"] = JsonValue{std::move(Legend)};
        SemTokCap["full"] = JsonValue{true};

        JsonObject CompCap;
        CompCap["triggerCharacters"] = JsonValue{JsonArray{JsonValue{std::string(".")}, JsonValue{std::string(":")}}};

        JsonObject SigCap;
        SigCap["triggerCharacters"] = JsonValue{JsonArray{JsonValue{std::string("(")}, JsonValue{std::string(",")}}};

        JsonObject RenameCap;
        RenameCap["prepareProvider"] = JsonValue{true};

        JsonObject ServerCaps;
        ServerCaps["positionEncoding"] = JsonValue{std::string(NegotiatedEncoding == PositionEncoding::Utf8 ? "utf-8" : "utf-16")};
        ServerCaps["textDocumentSync"] = JsonValue{static_cast<std::int64_t>(2)};
        ServerCaps["hoverProvider"] = JsonValue{true};
        ServerCaps["definitionProvider"] = JsonValue{true};
        ServerCaps["referencesProvider"] = JsonValue{true};
        ServerCaps["renameProvider"] = JsonValue{std::move(RenameCap)};
        ServerCaps["completionProvider"] = JsonValue{std::move(CompCap)};
        ServerCaps["signatureHelpProvider"] = JsonValue{std::move(SigCap)};
        ServerCaps["semanticTokensProvider"] = JsonValue{std::move(SemTokCap)};
        ServerCaps["inlayHintProvider"] = JsonValue{true};
        ServerCaps["documentFormattingProvider"] = JsonValue{true};
        ServerCaps["documentRangeFormattingProvider"] = JsonValue{true};
        ServerCaps["codeActionProvider"] = JsonValue{true};

        JsonObject ServerInfo;
        ServerInfo["name"] = JsonValue{std::string("ink-lsp")};
        ServerInfo["version"] = JsonValue{ink::core::DefaultInkVersion.toString()};

        JsonObject Result;
        Result["capabilities"] = JsonValue{std::move(ServerCaps)};
        Result["serverInfo"] = JsonValue{std::move(ServerInfo)};
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Result)}));
    }

    void LspServer::handleSignaturePreview(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot&)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        if (const auto* UriVal = findKey(Params, "uri"); UriVal && UriVal->asString())
        {
            if (const auto It = SignaturePreviews.find(*UriVal->asString()); It != SignaturePreviews.end())
            {
                JsonObject Res;
                Res["uri"] = JsonValue{It->first};
                Res["text"] = JsonValue{It->second};
                sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Res)}));
                return;
            }
        }
        sendResponse(RequestIdJson, "null");
    }

    void LspServer::handleInactiveRanges(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto Doc = resolveTextDocument(Params, Snap, false);
        if (!Doc)
        {
            sendResponse(RequestIdJson, "[]");
            return;
        }
        OffsetCoordinateMapper Mapper(Doc->text(), NegotiatedEncoding);
        auto RangesRes = Snap.inactivePreprocessorRanges(Doc->CanonicalPath, ActiveRequest);
        if (!RangesRes)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        JsonArray Arr;
        for (const auto& R : *RangesRes)
        {
            Arr.push_back(JsonValue{makeRangeJson(Mapper, R)});
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Arr)}));
    }

    void LspServer::handleHover(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
        if (!DocPos)
        {
            sendResponse(RequestIdJson, "null");
            return;
        }
        auto Res = Snap.hover({DocPos->first, DocPos->second}, ActiveRequest);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Res->has_value())
        {
            sendResponse(RequestIdJson, "null");
            return;
        }
        const auto& H = **Res;
        std::ostringstream Md;
        Md << "```ink\n"
           << H.SignatureText << "\n```";
        if (H.DocumentationMarkdown.has_value())
        {
            Md << "\n\n"
               << *H.DocumentationMarkdown;
        }
        if (H.TypeByteSize.has_value() && H.TypeByteAlign.has_value())
        {
            Md << "\n\nLayout: size = " << *H.TypeByteSize << ", align = " << *H.TypeByteAlign;
            if (H.FieldByteOffset.has_value())
            {
                Md << ", field offset = " << *H.FieldByteOffset;
            }
            if (H.IsFfiSafe.has_value())
            {
                Md << ", ffi_safe = " << (*H.IsFfiSafe ? "true" : "false");
            }
        }
        if (H.ComptimeValuePreview.has_value())
        {
            Md << "\n\nComptime value: `" << *H.ComptimeValuePreview << "`";
        }

        JsonObject Contents;
        Contents["kind"] = JsonValue{std::string("markdown")};
        Contents["value"] = JsonValue{Md.str()};
        JsonObject Obj;
        Obj["contents"] = JsonValue{std::move(Contents)};
        if (const auto DocOpt = Snap.document(DocPos->first); DocOpt && DocOpt->Utf8Text != nullptr)
        {
            Obj["range"] = JsonValue{makeRangeJson(*DocOpt->Utf8Text, H.HighlightSpan, NegotiatedEncoding)};
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Obj)}));
    }

    void LspServer::handleDefinition(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
        if (!DocPos)
        {
            sendResponse(RequestIdJson, "[]");
            return;
        }
        auto Res = Snap.gotoDefinition({DocPos->first, DocPos->second}, ActiveRequest);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        JsonArray Arr;
        SnapshotMapperCache Mappers(Snap, NegotiatedEncoding);
        for (const auto& Loc : *Res)
        {
            JsonObject LObj;
            if (Loc.IsFromMetadataWithoutSource && Loc.Preview.has_value())
            {
                SignaturePreviews[Loc.Preview->DocumentKey] = Loc.Preview->Utf8Text;
                LObj["uri"] = JsonValue{Loc.Preview->DocumentKey};
                LObj["range"] = JsonValue{makeRangeJson(Loc.Preview->Utf8Text, Loc.Preview->NameSpan, NegotiatedEncoding)};
            }
            else
            {
                LObj["uri"] = JsonValue{filePathToUri(Loc.CanonicalPath)};
                LObj["range"] = JsonValue{makeRangeJson(Mappers.forPath(Loc.CanonicalPath), Loc.Span)};
            }
            Arr.push_back(JsonValue{std::move(LObj)});
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Arr)}));
    }

    void LspServer::handleReferences(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
        if (!DocPos)
        {
            sendResponse(RequestIdJson, "[]");
            return;
        }
        bool IncludeDecl = true;
        if (const auto* Ctx = findKey(Params, "context"); Ctx && Ctx->asObject())
        {
            if (const auto* Inc = findKey(*Ctx->asObject(), "includeDeclaration"); Inc && Inc->asBool())
            {
                IncludeDecl = *Inc->asBool();
            }
        }
        auto Res = Snap.findReferences({DocPos->first, DocPos->second}, IncludeDecl, ActiveRequest);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        JsonArray Arr;
        SnapshotMapperCache Mappers(Snap, NegotiatedEncoding);
        for (const auto& Loc : *Res)
        {
            JsonObject LObj;
            LObj["uri"] = JsonValue{filePathToUri(Loc.CanonicalPath)};
            LObj["range"] = JsonValue{makeRangeJson(Mappers.forPath(Loc.CanonicalPath), Loc.Span)};
            Arr.push_back(JsonValue{std::move(LObj)});
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Arr)}));
    }

    void LspServer::handlePrepareRename(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
        if (!DocPos)
        {
            sendResponse(RequestIdJson, "null");
            return;
        }
        auto Defs = Snap.gotoDefinition({DocPos->first, DocPos->second}, ActiveRequest);
        if (!Defs || Defs->size() != 1U || Defs->front().IsFromMetadataWithoutSource)
        {
            sendResponse(RequestIdJson, "null");
            return;
        }
        const auto HoverRes = Snap.hover({DocPos->first, DocPos->second}, ActiveRequest);
        const auto DocOpt = Snap.document(DocPos->first);
        if (!HoverRes || !HoverRes->has_value() || !DocOpt || DocOpt->Utf8Text == nullptr)
        {
            sendResponse(RequestIdJson, "null");
            return;
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{makeRangeJson(*DocOpt->Utf8Text, (*HoverRes)->HighlightSpan, NegotiatedEncoding)}));
    }

    void LspServer::handleRename(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
        const auto* NewNameVal = findKey(Params, "newName");
        if (!DocPos || !NewNameVal || !NewNameVal->asString())
        {
            sendResponse(RequestIdJson, "null");
            return;
        }
        auto Res = Snap.prepareAndComputeRename({DocPos->first, DocPos->second}, *NewNameVal->asString(), ActiveRequest);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Res->has_value())
        {
            sendResponse(RequestIdJson, "null");
            return;
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{workspaceEditToJson(**Res, NegotiatedEncoding)}));
    }

    void LspServer::handleCompletion(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
        if (!DocPos)
        {
            sendResponse(RequestIdJson, "[]");
            return;
        }
        auto Res = Snap.completions({DocPos->first, DocPos->second}, ActiveRequest);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        JsonArray Items;
        for (const auto& C : *Res)
        {
            JsonObject IObj;
            IObj["label"] = JsonValue{C.Label};
            IObj["kind"] = JsonValue{static_cast<std::int64_t>(mapCompletionItemKind(C.ItemKind))};
            IObj["detail"] = JsonValue{C.Detail};
            IObj["insertText"] = JsonValue{C.InsertText};
            if (C.IsDeprecated)
            {
                IObj["tags"] = JsonValue{JsonArray{JsonValue{static_cast<std::int64_t>(1)}}};
            }
            Items.push_back(JsonValue{std::move(IObj)});
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Items)}));
    }

    void LspServer::handleSignatureHelp(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
        if (!DocPos)
        {
            sendResponse(RequestIdJson, "null");
            return;
        }
        auto Res = Snap.signatureHelp({DocPos->first, DocPos->second}, ActiveRequest);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Res->has_value())
        {
            sendResponse(RequestIdJson, "null");
            return;
        }
        const auto& SH = **Res;
        JsonArray Sigs;
        for (const auto& S : SH.Signatures)
        {
            JsonObject SObj;
            SObj["label"] = JsonValue{S.Label};
            JsonArray PArr;
            for (const auto& PL : S.ParameterLabels)
            {
                JsonObject PObj;
                PObj["label"] = JsonValue{PL};
                PArr.push_back(JsonValue{std::move(PObj)});
            }
            SObj["parameters"] = JsonValue{std::move(PArr)};
            if (S.ActiveParameter.has_value())
            {
                SObj["activeParameter"] = JsonValue{static_cast<std::int64_t>(*S.ActiveParameter)};
            }
            Sigs.push_back(JsonValue{std::move(SObj)});
        }
        JsonObject Out;
        Out["signatures"] = JsonValue{std::move(Sigs)};
        if (SH.ActiveSignature.has_value())
        {
            Out["activeSignature"] = JsonValue{static_cast<std::int64_t>(*SH.ActiveSignature)};
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Out)}));
    }

    void LspServer::handleSemanticTokensFull(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto Doc = resolveTextDocument(Params, Snap, true);
        if (!Doc)
        {
            sendResponse(RequestIdJson, "{\"data\":[]}");
            return;
        }
        auto TokRes = Snap.semanticTokens(Doc->CanonicalPath, ActiveRequest);
        if (!TokRes)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        JsonArray Data;
        std::uint32_t PrevLine = 0U;
        std::uint32_t PrevChar = 0U;
        OffsetCoordinateMapper Mapper(Doc->text(), NegotiatedEncoding);
        for (const auto& S : *TokRes)
        {
            if (ActiveRequest.isCancelled())
            {
                sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
                return;
            }
            const auto StartPos = Mapper.position(static_cast<std::uint32_t>(S.Span.getBegin().getByteOffset()));
            const auto EndPos = Mapper.position(static_cast<std::uint32_t>(S.Span.getEnd().getByteOffset()));
            if (!StartPos || !EndPos || StartPos->first != EndPos->first || EndPos->second <= StartPos->second)
            {
                continue;
            }
            const std::uint32_t DeltaLine = StartPos->first - PrevLine;
            const std::uint32_t DeltaStart = (DeltaLine == 0U) ? (StartPos->second - PrevChar) : StartPos->second;
            const std::uint32_t Length = EndPos->second - StartPos->second;
            Data.push_back(JsonValue{static_cast<std::int64_t>(DeltaLine)});
            Data.push_back(JsonValue{static_cast<std::int64_t>(DeltaStart)});
            Data.push_back(JsonValue{static_cast<std::int64_t>(Length)});
            Data.push_back(JsonValue{static_cast<std::int64_t>(S.TokenType)});
            Data.push_back(JsonValue{static_cast<std::int64_t>(S.TokenModifiers)});
            PrevLine = StartPos->first;
            PrevChar = StartPos->second;
        }
        JsonObject Out;
        Out["data"] = JsonValue{std::move(Data)};
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Out)}));
    }

    void LspServer::handleInlayHint(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto Doc = resolveTextDocument(Params, Snap, true);
        if (!Doc)
        {
            sendResponse(RequestIdJson, "[]");
            return;
        }
        const std::string_view Text = Doc->text();
        OffsetCoordinateMapper Mapper(Text, NegotiatedEncoding);
        core::SourceRange ReqRange(core::SourceLocation::fromByteOffset(0U), core::SourceLocation::fromByteOffset(static_cast<std::uint32_t>(Text.size())));
        if (const auto* RangeVal = findKey(Params, "range"))
        {
            const auto Parsed = extractRange(Mapper, RangeVal);
            if (!Parsed)
            {
                sendError(RequestIdJson, JsonRpcErrorCode::InvalidParams, "invalid inlay hint range");
                return;
            }
            ReqRange = *Parsed;
        }
        auto Res = Snap.inlayHints(Doc->CanonicalPath, ReqRange, ActiveRequest);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        const std::size_t RangeBegin = ReqRange.getBegin().getByteOffset();
        const std::size_t RangeEnd = ReqRange.getEnd().getByteOffset();
        JsonArray Arr;
        for (const auto& H : *Res)
        {
            if (H.ByteOffset < RangeBegin || H.ByteOffset > RangeEnd)
            {
                continue;
            }
            const auto Pos = Mapper.position(H.ByteOffset).value_or(std::pair{0U, 0U});
            JsonObject PObj;
            PObj["line"] = JsonValue{static_cast<std::int64_t>(Pos.first)};
            PObj["character"] = JsonValue{static_cast<std::int64_t>(Pos.second)};
            JsonObject HObj;
            HObj["position"] = JsonValue{std::move(PObj)};
            HObj["label"] = JsonValue{H.Label};
            HObj["kind"] = JsonValue{H.HintKind == ide::InlayHintItem::Kind::ParameterName ? LspInlayHintKind::Parameter : LspInlayHintKind::Type};
            Arr.push_back(JsonValue{std::move(HObj)});
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Arr)}));
    }

    void LspServer::handleFormatting(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, bool RangeOnly)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto Doc = resolveTextDocument(Params, Snap, true);
        if (!Doc)
        {
            sendResponse(RequestIdJson, "[]");
            return;
        }
        OffsetCoordinateMapper Mapper(Doc->text(), NegotiatedEncoding);
        std::optional<core::SourceRange> Restrict;
        if (RangeOnly)
        {
            Restrict = extractRange(Mapper, findKey(Params, "range"));
            if (!Restrict)
            {
                sendError(RequestIdJson, JsonRpcErrorCode::InvalidParams, "invalid formatting range");
                return;
            }
        }
        auto EditsRes = Snap.formatFile(Doc->CanonicalPath, Restrict, ActiveRequest);
        if (!EditsRes)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        JsonArray Arr;
        for (const auto& E : *EditsRes)
        {
            JsonObject EObj;
            EObj["range"] = JsonValue{makeRangeJson(Mapper, E.Span)};
            EObj["newText"] = JsonValue{E.Replacement};
            Arr.push_back(JsonValue{std::move(EObj)});
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Arr)}));
    }

    void LspServer::handleDocumentFormatting(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap)
    {
        handleFormatting(RequestIdJson, ParamsNode, Snap, false);
    }

    void LspServer::handleRangeFormatting(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap)
    {
        handleFormatting(RequestIdJson, ParamsNode, Snap, true);
    }

    void LspServer::handleCodeAction(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto Doc = resolveTextDocument(Params, Snap, true);
        if (!Doc)
        {
            sendResponse(RequestIdJson, "[]");
            return;
        }
        const std::string_view Text = Doc->text();
        OffsetCoordinateMapper Mapper(Text, NegotiatedEncoding);
        core::SourceRange ReqRange(core::SourceLocation::fromByteOffset(0U), core::SourceLocation::fromByteOffset(static_cast<std::uint32_t>(Text.size())));
        if (const auto* Range = findKey(Params, "range"))
        {
            auto Parsed = extractRange(Mapper, Range);
            if (!Parsed)
            {
                sendError(RequestIdJson, JsonRpcErrorCode::InvalidParams, "invalid code action range");
                return;
            }
            ReqRange = *Parsed;
        }
        auto Res = Snap.codeActions(Doc->CanonicalPath, ReqRange, ActiveRequest);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        JsonArray Arr;
        for (const auto& Act : *Res)
        {
            JsonObject AObj;
            AObj["title"] = JsonValue{Act.Title};
            AObj["kind"] = JsonValue{std::string("quickfix")};
            AObj["isPreferred"] = JsonValue{Act.MachineApplicable};
            AObj["edit"] = JsonValue{workspaceEditToJson(Act.Edit, NegotiatedEncoding)};
            Arr.push_back(JsonValue{std::move(AObj)});
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Arr)}));
    }

    void LspServer::handleExpandMeta(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
        if (!DocPos)
        {
            sendResponse(RequestIdJson, "null");
            return;
        }
        auto Res = Snap.expandMetaAt({DocPos->first, DocPos->second}, ActiveRequest);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Res->has_value())
        {
            sendResponse(RequestIdJson, "null");
            return;
        }
        JsonObject Out;
        Out["expandedInkSource"] = JsonValue{(*Res)->ExpandedInkSource};
        JsonArray Decs;
        for (const auto& D : (*Res)->AppliedDecorators)
        {
            Decs.push_back(JsonValue{D});
        }
        Out["appliedDecorators"] = JsonValue{std::move(Decs)};
        JsonArray Frames;
        for (const auto& F : (*Res)->Frames)
        {
            JsonObject FObj;
            FObj["kind"] = JsonValue{F.Kind};
            FObj["hygieneModule"] = JsonValue{F.HygieneModule};
            FObj["isCallSite"] = JsonValue{F.IsCallSite};
            if (F.Parent.has_value())
            {
                FObj["parent"] = JsonValue{static_cast<std::int64_t>(*F.Parent)};
            }
            Frames.push_back(JsonValue{std::move(FObj)});
        }
        Out["frames"] = JsonValue{std::move(Frames)};
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Out)}));
    }

    void LspServer::handleViewLayout(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
        if (!DocPos)
        {
            sendResponse(RequestIdJson, "null");
            return;
        }
        auto Res = Snap.inspectLayoutAt({DocPos->first, DocPos->second}, ActiveRequest);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Res->has_value())
        {
            sendResponse(RequestIdJson, "null");
            return;
        }
        const auto& L = **Res;
        JsonObject Out;
        Out["typeName"] = JsonValue{L.TypeName};
        Out["byteSize"] = JsonValue{static_cast<std::int64_t>(L.ByteSize)};
        Out["byteAlign"] = JsonValue{static_cast<std::int64_t>(L.ByteAlign)};
        Out["isPacked"] = JsonValue{L.IsPacked};
        Out["isReprC"] = JsonValue{L.IsReprC};
        Out["isFfiSafe"] = JsonValue{L.IsFfiSafe};
        JsonArray Fields;
        for (const auto& F : L.Fields)
        {
            JsonObject FObj;
            FObj["name"] = JsonValue{F.Name};
            FObj["typeName"] = JsonValue{F.TypeName};
            FObj["byteOffset"] = JsonValue{static_cast<std::int64_t>(F.ByteOffset)};
            FObj["byteSize"] = JsonValue{static_cast<std::int64_t>(F.ByteSize)};
            FObj["effectiveAlign"] = JsonValue{static_cast<std::int64_t>(F.EffectiveAlign)};
            Fields.push_back(JsonValue{std::move(FObj)});
        }
        Out["fields"] = JsonValue{std::move(Fields)};
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Out)}));
    }

    void LspServer::handleViewHir(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
        if (!DocPos)
        {
            sendResponse(RequestIdJson, "null");
            return;
        }
        auto Res = Snap.viewHirAt({DocPos->first, DocPos->second}, ActiveRequest);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Res->has_value())
        {
            sendResponse(RequestIdJson, "null");
            return;
        }
        JsonObject Out;
        Out["hirText"] = JsonValue{**Res};
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Out)}));
    }
} // namespace ink::toolchain::lsp
