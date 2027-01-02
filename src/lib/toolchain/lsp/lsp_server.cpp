#include "ink/core/support/json_string.h"
#include "ink/toolchain/lsp/lsp_server.h"

#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/support/uri.h"
#include "ink/core/support/version.h"
#include "ink/toolchain/formats/json_mini.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <utility>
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
            inline constexpr std::int64_t ContentModified = -32801;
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

        std::optional<JsonObject> tryMakeRangeJson(OffsetCoordinateMapper& Mapper, core::SourceRange Span)
        {
            if (!Span.isValid())
            {
                JsonObject Zero;
                Zero["line"] = JsonValue{static_cast<std::int64_t>(0)};
                Zero["character"] = JsonValue{static_cast<std::int64_t>(0)};
                JsonObject RangeObj;
                RangeObj["start"] = JsonValue{Zero};
                RangeObj["end"] = JsonValue{std::move(Zero)};
                return RangeObj;
            }
            const std::uint32_t B = static_cast<std::uint32_t>(Span.getBegin().getByteOffset());
            const std::uint32_t E = static_cast<std::uint32_t>(Span.getEnd().getByteOffset());
            const auto StartPos = Mapper.position(B);
            const auto EndPos = Mapper.position(E);
            if (!StartPos || !EndPos)
            {
                return std::nullopt;
            }
            JsonObject StartObj;
            StartObj["line"] = JsonValue{static_cast<std::int64_t>(StartPos->first)};
            StartObj["character"] = JsonValue{static_cast<std::int64_t>(StartPos->second)};
            JsonObject EndObj;
            EndObj["line"] = JsonValue{static_cast<std::int64_t>(EndPos->first)};
            EndObj["character"] = JsonValue{static_cast<std::int64_t>(EndPos->second)};
            JsonObject RangeObj;
            RangeObj["start"] = JsonValue{std::move(StartObj)};
            RangeObj["end"] = JsonValue{std::move(EndObj)};
            return RangeObj;
        }

        std::optional<JsonObject> tryMakeRangeJson(std::string_view Text, core::SourceRange Span, PositionEncoding Enc)
        {
            OffsetCoordinateMapper Mapper(Text, Enc);
            return tryMakeRangeJson(Mapper, Span);
        }

        std::optional<JsonObject> workspaceEditToJson(const ide::WorkspaceEdit& Edit, const ide::VirtualFileSystem& Vfs, PositionEncoding Enc, bool UseDocumentChanges)
        {
            JsonObject Changes;
            JsonArray DocumentChanges;
            for (const auto& [FilePath, Edits] : Edit.FileEdits)
            {
                const std::string NormPath = ide::VirtualFileSystem::normalizePath(FilePath);
                auto OrigIt = Edit.OriginalDocuments.find(FilePath);
                if (OrigIt == Edit.OriginalDocuments.end())
                {
                    OrigIt = Edit.OriginalDocuments.find(NormPath);
                }
                if (OrigIt == Edit.OriginalDocuments.end() || OrigIt->second.Utf8Text == nullptr)
                {
                    return std::nullopt;
                }
                const auto& OrigDoc = OrigIt->second;
                if (OrigDoc.FileRevision != 0U)
                {
                    const auto CurRev = Vfs.currentFileRevision(NormPath);
                    if (!CurRev.has_value() || *CurRev != OrigDoc.FileRevision)
                    {
                        return std::nullopt;
                    }
                }
                OffsetCoordinateMapper Mapper(*OrigDoc.Utf8Text, Enc);
                JsonArray EditArr;
                for (const auto& E : Edits)
                {
                    auto RangeObj = tryMakeRangeJson(Mapper, E.Span);
                    if (!RangeObj)
                    {
                        return std::nullopt;
                    }
                    JsonObject EObj;
                    EObj["range"] = JsonValue{std::move(*RangeObj)};
                    EObj["newText"] = JsonValue{E.Replacement};
                    EditArr.push_back(JsonValue{std::move(EObj)});
                }
                const std::string Uri = LspServer::filePathToUri(NormPath);
                if (UseDocumentChanges)
                {
                    JsonObject TextDocId;
                    TextDocId["uri"] = JsonValue{Uri};
                    if (OrigDoc.DocumentVersion.has_value())
                    {
                        TextDocId["version"] = JsonValue{*OrigDoc.DocumentVersion};
                    }
                    else
                    {
                        TextDocId["version"] = JsonValue{nullptr};
                    }
                    JsonObject DocEdit;
                    DocEdit["textDocument"] = JsonValue{std::move(TextDocId)};
                    DocEdit["edits"] = JsonValue{std::move(EditArr)};
                    DocumentChanges.push_back(JsonValue{std::move(DocEdit)});
                }
                else
                {
                    Changes[Uri] = JsonValue{std::move(EditArr)};
                }
            }
            JsonObject WsEdit;
            if (UseDocumentChanges)
            {
                WsEdit["documentChanges"] = JsonValue{std::move(DocumentChanges)};
            }
            else
            {
                WsEdit["changes"] = JsonValue{std::move(Changes)};
            }
            return WsEdit;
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

        std::optional<JsonObject> fileLocationToJson(const ide::FileLocation& Loc, SnapshotMapperCache& Mappers, PositionEncoding Enc, std::unordered_map<std::string, std::string>& SignaturePreviews, std::mutex& StateMutex)
        {
            JsonObject LObj;
            if (Loc.IsFromMetadataWithoutSource)
            {
                if (!Loc.Preview.has_value())
                {
                    return std::nullopt;
                }
                auto RangeObj = tryMakeRangeJson(Loc.Preview->Utf8Text, Loc.Preview->NameSpan, Enc);
                if (!RangeObj)
                {
                    return std::nullopt;
                }
                {
                    std::lock_guard<std::mutex> Lock(StateMutex);
                    SignaturePreviews[Loc.Preview->DocumentKey] = Loc.Preview->Utf8Text;
                }
                LObj["uri"] = JsonValue{Loc.Preview->DocumentKey};
                LObj["range"] = JsonValue{std::move(*RangeObj)};
                return LObj;
            }
            auto RangeObj = tryMakeRangeJson(Mappers.forPath(Loc.CanonicalPath), Loc.Span);
            if (!RangeObj)
            {
                return std::nullopt;
            }
            LObj["uri"] = JsonValue{LspServer::filePathToUri(Loc.CanonicalPath)};
            LObj["range"] = JsonValue{std::move(*RangeObj)};
            return LObj;
        }

        std::string_view foldingRangeKindString(ide::FoldingRangeItem::Kind Kind) noexcept
        {
            switch (Kind)
            {
            case ide::FoldingRangeItem::Kind::Comment:
                return "comment";
            case ide::FoldingRangeItem::Kind::Imports:
                return "imports";
            case ide::FoldingRangeItem::Kind::Region:
                return "region";
            }
            return "region";
        }

        std::optional<JsonObject> documentSymbolToJson(const ide::DocumentSymbolItem& Item, OffsetCoordinateMapper& Mapper)
        {
            auto RangeObj = tryMakeRangeJson(Mapper, Item.Range);
            if (!RangeObj)
            {
                return std::nullopt;
            }
            auto SelRangeObj = Item.SelectionRange.isValid() ? tryMakeRangeJson(Mapper, Item.SelectionRange) : std::nullopt;
            if (!SelRangeObj)
            {
                SelRangeObj = *RangeObj;
            }
            JsonObject Obj;
            Obj["name"] = JsonValue{Item.Name.empty() ? std::string("<anonymous>") : Item.Name};
            if (!Item.Detail.empty())
            {
                Obj["detail"] = JsonValue{Item.Detail};
            }
            Obj["kind"] = JsonValue{static_cast<std::int64_t>(Item.Kind)};
            if (Item.IsDeprecated)
            {
                Obj["tags"] = JsonValue{JsonArray{JsonValue{static_cast<std::int64_t>(1)}}};
            }
            Obj["range"] = JsonValue{std::move(*RangeObj)};
            Obj["selectionRange"] = JsonValue{std::move(*SelRangeObj)};
            if (!Item.Children.empty())
            {
                JsonArray ChildArr;
                for (const auto& Child : Item.Children)
                {
                    if (auto ChildObj = documentSymbolToJson(Child, Mapper); ChildObj.has_value())
                    {
                        ChildArr.push_back(JsonValue{std::move(*ChildObj)});
                    }
                }
                if (!ChildArr.empty())
                {
                    Obj["children"] = JsonValue{std::move(ChildArr)};
                }
            }
            return Obj;
        }

        void flattenDocumentSymbolsToJson(const std::vector<ide::DocumentSymbolItem>& Items, std::string_view Uri, std::string_view ContainerName, OffsetCoordinateMapper& Mapper, JsonArray& Out)
        {
            for (const auto& Item : Items)
            {
                const std::string DisplayName = Item.Name.empty() ? std::string("<anonymous>") : Item.Name;
                if (auto RangeObj = tryMakeRangeJson(Mapper, Item.Range); RangeObj.has_value())
                {
                    JsonObject LocObj;
                    LocObj["uri"] = JsonValue{std::string(Uri)};
                    LocObj["range"] = JsonValue{std::move(*RangeObj)};

                    JsonObject SymObj;
                    SymObj["name"] = JsonValue{DisplayName};
                    SymObj["kind"] = JsonValue{static_cast<std::int64_t>(Item.Kind)};
                    if (Item.IsDeprecated)
                    {
                        SymObj["tags"] = JsonValue{JsonArray{JsonValue{static_cast<std::int64_t>(1)}}};
                    }
                    SymObj["location"] = JsonValue{std::move(LocObj)};
                    if (!ContainerName.empty())
                    {
                        SymObj["containerName"] = JsonValue{std::string(ContainerName)};
                    }
                    Out.push_back(JsonValue{std::move(SymObj)});
                }
                if (!Item.Children.empty())
                {
                    flattenDocumentSymbolsToJson(Item.Children, Uri, DisplayName, Mapper, Out);
                }
            }
        }

        std::optional<JsonObject> hierarchyItemToJson(const ide::HierarchySymbolItem& Item, SnapshotMapperCache& Mappers, PositionEncoding Enc, std::unordered_map<std::string, std::string>& SignaturePreviews, std::mutex& StateMutex)
        {
            std::string Uri;
            std::optional<JsonObject> RangeObj;
            std::optional<JsonObject> SelRangeObj;
            if (Item.Location.IsFromMetadataWithoutSource)
            {
                if (!Item.Location.Preview.has_value())
                {
                    return std::nullopt;
                }
                RangeObj = tryMakeRangeJson(Item.Location.Preview->Utf8Text, Item.Location.Preview->NameSpan, Enc);
                if (!RangeObj)
                {
                    return std::nullopt;
                }
                SelRangeObj = *RangeObj;
                {
                    std::lock_guard<std::mutex> Lock(StateMutex);
                    SignaturePreviews[Item.Location.Preview->DocumentKey] = Item.Location.Preview->Utf8Text;
                }
                Uri = Item.Location.Preview->DocumentKey;
            }
            else
            {
                OffsetCoordinateMapper& Mapper = Mappers.forPath(Item.Location.CanonicalPath);
                RangeObj = tryMakeRangeJson(Mapper, Item.Location.Span);
                if (!RangeObj)
                {
                    return std::nullopt;
                }
                const bool SelInsideRange = Item.SelectionSpan.isValid() && Item.Location.Span.isValid() && Item.SelectionSpan.getBegin().getByteOffset() >= Item.Location.Span.getBegin().getByteOffset() && Item.SelectionSpan.getEnd().getByteOffset() <= Item.Location.Span.getEnd().getByteOffset();
                const core::SourceRange SafeSel = SelInsideRange ? Item.SelectionSpan : Item.Location.Span;
                SelRangeObj = tryMakeRangeJson(Mapper, SafeSel);
                if (!SelRangeObj)
                {
                    SelRangeObj = *RangeObj;
                }
                Uri = LspServer::filePathToUri(Item.Location.CanonicalPath);
            }

            JsonObject DataObj;
            DataObj["modulePath"] = JsonValue{Item.ModulePath};
            DataObj["name"] = JsonValue{Item.Name};
            DataObj["expandedOrder"] = JsonValue{static_cast<std::int64_t>(Item.ExpandedOrder)};
            DataObj["declKind"] = JsonValue{static_cast<std::int64_t>(Item.DeclKind)};

            JsonObject Obj;
            Obj["name"] = JsonValue{Item.Name};
            Obj["kind"] = JsonValue{static_cast<std::int64_t>(Item.Kind)};
            if (Item.IsDeprecated)
            {
                Obj["tags"] = JsonValue{JsonArray{JsonValue{static_cast<std::int64_t>(1)}}};
            }
            if (!Item.Detail.empty())
            {
                Obj["detail"] = JsonValue{Item.Detail};
            }
            Obj["uri"] = JsonValue{std::move(Uri)};
            Obj["range"] = JsonValue{std::move(*RangeObj)};
            Obj["selectionRange"] = JsonValue{std::move(*SelRangeObj)};
            Obj["data"] = JsonValue{std::move(DataObj)};
            return Obj;
        }

        std::optional<ide::HierarchySymbolItem> parseHierarchyItemFromJson(const JsonObject& Params)
        {
            const auto* ItemVal = findKey(Params, "item");
            if (ItemVal == nullptr || ItemVal->asObject() == nullptr)
            {
                return std::nullopt;
            }
            const auto& ItemObj = *ItemVal->asObject();
            ide::HierarchySymbolItem Out;
            if (const auto* NameVal = findKey(ItemObj, "name"); NameVal && NameVal->asString())
            {
                Out.Name = *NameVal->asString();
            }
            if (const auto* UriVal = findKey(ItemObj, "uri"); UriVal && UriVal->asString())
            {
                if (auto PathOpt = LspServer::uriToFilePath(*UriVal->asString()); PathOpt.has_value())
                {
                    Out.Location.CanonicalPath = std::move(*PathOpt);
                }
            }
            if (const auto* DataVal = findKey(ItemObj, "data"); DataVal && DataVal->asObject())
            {
                const auto& DataObj = *DataVal->asObject();
                if (const auto* ModVal = findKey(DataObj, "modulePath"); ModVal && ModVal->asString())
                {
                    Out.ModulePath = *ModVal->asString();
                }
                if (const auto* DataName = findKey(DataObj, "name"); DataName && DataName->asString() && !DataName->asString()->empty())
                {
                    Out.Name = *DataName->asString();
                }
                if (const auto* OrderVal = findKey(DataObj, "expandedOrder"); OrderVal && OrderVal->asInt() && *OrderVal->asInt() >= 0)
                {
                    Out.ExpandedOrder = static_cast<std::uint32_t>(*OrderVal->asInt());
                }
                if (const auto* KindVal = findKey(DataObj, "declKind"); KindVal && KindVal->asInt() && *KindVal->asInt() >= 0)
                {
                    Out.DeclKind = static_cast<sema::SemDeclKind>(*KindVal->asInt());
                }
            }
            if (Out.Name.empty())
            {
                return std::nullopt;
            }
            return Out;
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

    bool LspServer::isReadOnlyQueryMethod(std::string_view Method) noexcept
    {
        static constexpr std::string_view QueryMethods[] = {
            "ink/signaturePreview",
            "ink/inactiveRanges",
            "textDocument/hover",
            "textDocument/definition",
            "textDocument/typeDefinition",
            "textDocument/implementation",
            "textDocument/references",
            "textDocument/documentHighlight",
            "textDocument/documentSymbol",
            "workspace/symbol",
            "textDocument/foldingRange",
            "textDocument/selectionRange",
            "textDocument/prepareTypeHierarchy",
            "typeHierarchy/supertypes",
            "typeHierarchy/subtypes",
            "textDocument/prepareCallHierarchy",
            "callHierarchy/incomingCalls",
            "callHierarchy/outgoingCalls",
            "textDocument/prepareRename",
            "textDocument/rename",
            "textDocument/completion",
            "textDocument/signatureHelp",
            "textDocument/semanticTokens/full",
            "textDocument/inlayHint",
            "textDocument/formatting",
            "textDocument/rangeFormatting",
            "textDocument/codeAction",
            "ink/expandMeta",
            "ink/viewLayout",
            "ink/viewHir",
        };
        return std::ranges::contains(QueryMethods, Method);
    }

    bool LspServer::isDocDesynced(std::string_view CanonicalPath) const
    {
        const std::string Norm = ide::VirtualFileSystem::normalizePath(CanonicalPath);
        std::lock_guard<std::mutex> Lock(StateMutex);
        return DesyncedDocs.contains(Norm);
    }

    int LspServer::run()
    {
        struct Frame
        {
                JsonValue Root;
                std::string Id;
                core::CancellationToken Cancel;
                bool InvalidJson = false;
                bool InvalidRequest = false;
        };

        struct QueryTask
        {
                JsonValue Root;
                std::string Id;
                std::string Method;
                ide::AnalysisSnapshot Snap;
                core::CancellationToken Cancel;
        };

        std::mutex Mutex;
        std::condition_variable Ready;
        std::deque<Frame> Pending;
        std::unordered_map<std::string, core::CancellationSource> Requests;
        bool Done = false;

        // Read-only query worker thread pool (runs concurrent queries against immutable AnalysisSnapshots).
        const std::uint32_t HwThreads = std::max<std::uint32_t>(1U, std::thread::hardware_concurrency());
        const std::uint32_t PoolCount = Options.WorkerThreads > 0U ? Options.WorkerThreads : std::min<std::uint32_t>(4U, HwThreads);
        std::mutex PoolMutex;
        std::condition_variable PoolCv;
        std::condition_variable PoolIdleCv;
        std::deque<QueryTask> QueryQueue;
        std::size_t ActiveQueries = 0U;
        bool PoolStopping = false;

        auto WaitForQueriesIdle = [&]()
        {
            std::unique_lock<std::mutex> PLock(PoolMutex);
            PoolIdleCv.wait(PLock, [&]()
                            {
                                return ActiveQueries == 0U && QueryQueue.empty();
                            });
        };

        std::vector<std::thread> QueryPool;
        QueryPool.reserve(PoolCount);
        for (std::uint32_t W = 0U; W < PoolCount; ++W)
        {
            QueryPool.emplace_back([&]()
                                   {
                                       for (;;)
                                       {
                                           QueryTask Task;
                                           {
                                               std::unique_lock<std::mutex> PLock(PoolMutex);
                                               PoolCv.wait(PLock, [&]()
                                                           {
                                                               return PoolStopping || !QueryQueue.empty();
                                                           });
                                               if (QueryQueue.empty())
                                               {
                                                   return;
                                               }
                                               Task = std::move(QueryQueue.front());
                                               QueryQueue.pop_front();
                                               ++ActiveQueries;
                                           }

                                           if (Task.Cancel.isCancelled())
                                           {
                                               sendError(Task.Id, JsonRpcErrorCode::RequestCancelled, "request cancelled");
                                           }
                                           else
                                           {
                                               const auto* Params = findKey(*Task.Root.asObject(), "params");
                                               handleRequest(Task.Id, Task.Method, Params, Task.Snap, Task.Cancel);
                                           }

                                           {
                                               std::lock_guard<std::mutex> Lock(Mutex);
                                               Requests.erase(Task.Id);
                                           }
                                           {
                                               std::lock_guard<std::mutex> PLock(PoolMutex);
                                               --ActiveQueries;
                                               if (ActiveQueries == 0U && QueryQueue.empty())
                                               {
                                                   PoolIdleCv.notify_all();
                                               }
                                           }
                                       }
                                   });
        }

        // Serial edit/lifecycle coordinator thread.
        auto CoordinatorWork = [&]()
        {
            for (;;)
            {
                std::unique_lock<std::mutex> Lock(Mutex);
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
                if (Current.InvalidRequest)
                {
                    sendError(Current.Id.empty() ? "null" : Current.Id, JsonRpcErrorCode::InvalidRequest, "invalid request");
                    if (!Current.Id.empty())
                    {
                        Lock.lock();
                        Requests.erase(Current.Id);
                    }
                    continue;
                }

                const auto& Object = *Current.Root.asObject();
                const auto& Method = *findKey(Object, "method")->asString();
                const auto* Params = findKey(Object, "params");

                if (Current.Id.empty())
                {
                    // Document sync / lifecycle notifications drain in-flight queries before mutating VFS/Host.
                    WaitForQueriesIdle();
                    handleNotification(Method, Params);
                    continue;
                }

                if (Current.Cancel.isCancelled())
                {
                    sendError(Current.Id, JsonRpcErrorCode::RequestCancelled, "request cancelled");
                    Lock.lock();
                    Requests.erase(Current.Id);
                    continue;
                }

                if (Method == "shutdown")
                {
                    WaitForQueriesIdle();
                    ShutdownRequested = true;
                    sendResponse(Current.Id, "null", Current.Cancel);
                    Lock.lock();
                    Requests.erase(Current.Id);
                    continue;
                }
                if (ShutdownRequested)
                {
                    sendError(Current.Id, JsonRpcErrorCode::InvalidRequest, "server is shutting down");
                    Lock.lock();
                    Requests.erase(Current.Id);
                    continue;
                }
                if (!Initialized && Method != "initialize")
                {
                    sendError(Current.Id, JsonRpcErrorCode::ServerNotInitialized, "server not initialized");
                    Lock.lock();
                    Requests.erase(Current.Id);
                    continue;
                }
                if (Method == "initialize")
                {
                    WaitForQueriesIdle();
                    handleInitialize(Current.Id, Params, Current.Cancel);
                    Lock.lock();
                    Requests.erase(Current.Id);
                    continue;
                }

                if (isReadOnlyQueryMethod(Method))
                {
                    QueryTask Task;
                    Task.Root = std::move(Current.Root);
                    Task.Id = std::move(Current.Id);
                    Task.Method = Method;
                    Task.Snap = Host.snapshot();
                    Task.Cancel = Current.Cancel;
                    {
                        std::lock_guard<std::mutex> PLock(PoolMutex);
                        QueryQueue.push_back(std::move(Task));
                    }
                    PoolCv.notify_one();
                    continue;
                }

                sendError(Current.Id, JsonRpcErrorCode::MethodNotFound, "method not found: " + Method);
                Lock.lock();
                Requests.erase(Current.Id);
            }
        };

        std::thread Coordinator(CoordinatorWork);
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
                if (Object == nullptr)
                {
                    Current.InvalidRequest = true;
                }
                else
                {
                    const auto* Id = findKey(*Object, "id");
                    const auto* Method = findKey(*Object, "method");
                    if (!Method || !Method->asString())
                    {
                        // Ignore client JSON-RPC responses (`result` or `error` without `method`); reject malformed requests.
                        if (findKey(*Object, "result") != nullptr || findKey(*Object, "error") != nullptr)
                        {
                            continue;
                        }
                        Current.InvalidRequest = true;
                        if (Id != nullptr)
                        {
                            Current.Id = serializeJson(*Id);
                        }
                    }
                    else
                    {
                        if (!Id && *Method->asString() == "$/cancelRequest")
                        {
                            const auto* Params = findKey(*Object, "params");
                            const auto* Target = Params && Params->asObject() ? findKey(*Params->asObject(), "id") : nullptr;
                            if (Target)
                            {
                                const auto Key = serializeJson(*Target);
                                std::lock_guard<std::mutex> Lock(Mutex);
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
                }
            }
            {
                std::lock_guard<std::mutex> Lock(Mutex);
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
            std::lock_guard<std::mutex> Lock(Mutex);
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
        Coordinator.join();
        WaitForQueriesIdle();
        {
            std::lock_guard<std::mutex> PLock(PoolMutex);
            PoolStopping = true;
        }
        PoolCv.notify_all();
        for (auto& T : QueryPool)
        {
            if (T.joinable())
            {
                T.join();
            }
        }
        return ReadFailed ? 1 : ExitCode;
    }

    void LspServer::sendResponse(std::string_view RequestIdJson, std::string_view ResultJson, core::CancellationToken Cancel)
    {
        if (Cancel.isCancelled())
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        std::string Msg = "{\"jsonrpc\":\"2.0\",\"id\":";
        Msg.append(RequestIdJson);
        Msg.append(",\"result\":");
        Msg.append(ResultJson);
        Msg.push_back('}');
        std::lock_guard<std::mutex> Lock(WriteMutex);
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
        std::lock_guard<std::mutex> Lock(WriteMutex);
        static_cast<void>(Transport->writeFrame(Msg));
    }

    void LspServer::sendNotification(std::string_view Method, std::string_view ParamsJson)
    {
        std::string Msg = "{\"jsonrpc\":\"2.0\",\"method\":";
        Msg.append(core::quoteJsonString(Method));
        Msg.append(",\"params\":");
        Msg.append(ParamsJson);
        Msg.push_back('}');
        std::lock_guard<std::mutex> Lock(WriteMutex);
        static_cast<void>(Transport->writeFrame(Msg));
    }

    void LspServer::publishDiagnosticsFor(std::string_view CanonicalPath, const ide::AnalysisSnapshot& Snap)
    {
        if (isDocDesynced(CanonicalPath) || !Host.isCurrent(Snap))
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
            auto MainRange = tryMakeRangeJson(Mapper, D.Span);
            if (!MainRange)
            {
                continue;
            }
            const auto Formatted = core::formatDiagnosticMessage(D);
            JsonObject Item;
            Item["range"] = JsonValue{std::move(*MainRange)};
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
                        auto LocObj = fileLocationToJson(*RelLoc, RelatedMappers, NegotiatedEncoding, SignaturePreviews, StateMutex);
                        if (!LocObj)
                        {
                            continue;
                        }
                        JsonObject RelObj;
                        RelObj["location"] = JsonValue{std::move(*LocObj)};
                        std::string NoteMsg = (I < Formatted.Notes.size() && !Formatted.Notes[I].Message.empty()) ? Formatted.Notes[I].Message : std::string(core::diagnosticRelatedKindName(Rel.Kind));
                        if (NoteMsg.empty())
                        {
                            NoteMsg = "related diagnostic site";
                        }
                        if (RelLoc->IsFromMetadataWithoutSource && RelLoc->Preview.has_value())
                        {
                            NoteMsg.append(" (declaration preview)");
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

        if (!Host.isCurrent(Snap))
        {
            return;
        }
        {
            std::lock_guard<std::mutex> Lock(StateMutex);
            LastPublishedDiags[ide::VirtualFileSystem::normalizePath(CanonicalPath)] = *DiagsRes;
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
            {
                std::lock_guard<std::mutex> Lock(StateMutex);
                OpenDocVersions[*PathOpt] = *VerVal->asInt();
                DesyncedDocs.erase(*PathOpt);
            }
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
            bool WasDesynced = false;
            {
                std::lock_guard<std::mutex> Lock(StateMutex);
                if (const auto VIt = OpenDocVersions.find(*PathOpt); VIt != OpenDocVersions.end() && NewVer < VIt->second)
                {
                    DesyncedDocs.insert(*PathOpt);
                    return;
                }
                WasDesynced = DesyncedDocs.contains(*PathOpt);
            }

            const bool HasOverlay = Vfs.hasOverlay(*PathOpt);
            bool SawFullReplacement = false;
            std::string CurText;
            if (HasOverlay)
            {
                if (auto Read = Vfs.readFile(*PathOpt); Read.has_value())
                {
                    CurText = std::move(*Read);
                }
            }

            auto MarkDesynced = [&]()
            {
                std::lock_guard<std::mutex> Lock(StateMutex);
                DesyncedDocs.insert(*PathOpt);
            };

            for (const auto& ChangeVal : *Changes->asArray())
            {
                const auto* ChangeObj = ChangeVal.asObject();
                if (ChangeObj == nullptr)
                {
                    MarkDesynced();
                    return;
                }
                const auto* TextVal = findKey(*ChangeObj, "text");
                if (TextVal == nullptr || TextVal->asString() == nullptr)
                {
                    MarkDesynced();
                    return;
                }
                const auto* RangeVal = findKey(*ChangeObj, "range");
                if (RangeVal == nullptr)
                {
                    CurText = *TextVal->asString();
                    SawFullReplacement = true;
                }
                else
                {
                    if ((!HasOverlay || WasDesynced) && !SawFullReplacement)
                    {
                        MarkDesynced();
                        return;
                    }
                    const auto Range = extractRange(OffsetCoordinateMapper(CurText, NegotiatedEncoding), RangeVal);
                    if (!Range)
                    {
                        MarkDesynced();
                        return;
                    }
                    const auto Start = Range->getBegin().getByteOffset();
                    CurText.replace(Start, Range->getEnd().getByteOffset() - Start, *TextVal->asString());
                }
            }
            if ((!HasOverlay || WasDesynced) && !SawFullReplacement)
            {
                MarkDesynced();
                return;
            }
            {
                std::lock_guard<std::mutex> Lock(StateMutex);
                OpenDocVersions[*PathOpt] = NewVer;
                DesyncedDocs.erase(*PathOpt);
            }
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
                        {
                            std::lock_guard<std::mutex> Lock(StateMutex);
                            OpenDocVersions.erase(*PathOpt);
                            DesyncedDocs.erase(*PathOpt);
                            LastPublishedDiags.erase(*PathOpt);
                        }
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

    void LspServer::handleRequest(std::string_view RequestIdJson, std::string_view Method, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        using HandlerFn = void (LspServer::*)(std::string_view, const formats::JsonValue*, const ide::AnalysisSnapshot&, core::CancellationToken);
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
            {"textDocument/typeDefinition", &LspServer::handleTypeDefinition},
            {"textDocument/implementation", &LspServer::handleImplementation},
            {"textDocument/references", &LspServer::handleReferences},
            {"textDocument/documentHighlight", &LspServer::handleDocumentHighlight},
            {"textDocument/documentSymbol", &LspServer::handleDocumentSymbol},
            {"workspace/symbol", &LspServer::handleWorkspaceSymbol},
            {"textDocument/foldingRange", &LspServer::handleFoldingRange},
            {"textDocument/selectionRange", &LspServer::handleSelectionRange},
            {"textDocument/prepareTypeHierarchy", &LspServer::handlePrepareTypeHierarchy},
            {"typeHierarchy/supertypes", &LspServer::handleTypeHierarchySupertypes},
            {"typeHierarchy/subtypes", &LspServer::handleTypeHierarchySubtypes},
            {"textDocument/prepareCallHierarchy", &LspServer::handlePrepareCallHierarchy},
            {"callHierarchy/incomingCalls", &LspServer::handleCallHierarchyIncomingCalls},
            {"callHierarchy/outgoingCalls", &LspServer::handleCallHierarchyOutgoingCalls},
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
                (this->*Route.Handler)(RequestIdJson, ParamsNode, Snap, Cancel);
                return;
            }
        }
        sendError(RequestIdJson, JsonRpcErrorCode::MethodNotFound, "method not found: " + std::string(Method));
    }

    void LspServer::handleInitialize(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        Initialized = true;
        // Negotiate positionEncoding, workspaceEdit.documentChanges, and documentSymbol hierarchy support from client capabilities.
        NegotiatedEncoding = PositionEncoding::Utf16;
        ClientSupportsDocumentChanges = false;
        ClientSupportsHierarchicalDocumentSymbol = true;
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
            if (const auto* Ws = findKey(*Caps->asObject(), "workspace"); Ws && Ws->asObject())
            {
                if (const auto* WsEdit = findKey(*Ws->asObject(), "workspaceEdit"); WsEdit && WsEdit->asObject())
                {
                    if (const auto* DocChanges = findKey(*WsEdit->asObject(), "documentChanges"); DocChanges && DocChanges->asBool())
                    {
                        ClientSupportsDocumentChanges = *DocChanges->asBool();
                    }
                }
            }
            if (const auto* Td = findKey(*Caps->asObject(), "textDocument"); Td && Td->asObject())
            {
                if (const auto* DocSym = findKey(*Td->asObject(), "documentSymbol"); DocSym && DocSym->asObject())
                {
                    if (const auto* Hier = findKey(*DocSym->asObject(), "hierarchicalDocumentSymbolSupport"); Hier && Hier->asBool())
                    {
                        ClientSupportsHierarchicalDocumentSymbol = *Hier->asBool();
                    }
                    else
                    {
                        ClientSupportsHierarchicalDocumentSymbol = false;
                    }
                }
            }
        }

        // Configure workspace from initialize rootUri / workspaceFolders / rootPath / InitialWorkspaceDir if not already configured.
        if (!Host.snapshot().isWorkspaceMode())
        {
            std::optional<std::string> WorkspaceDir;
            if (const auto* Folders = findKey(Params, "workspaceFolders"); Folders && Folders->asArray() && !Folders->asArray()->empty())
            {
                if (const auto* First = Folders->asArray()->front().asObject())
                {
                    if (const auto* Uri = findKey(*First, "uri"); Uri && Uri->asString())
                    {
                        WorkspaceDir = uriToFilePath(*Uri->asString());
                    }
                }
            }
            if (!WorkspaceDir.has_value())
            {
                if (const auto* RootUri = findKey(Params, "rootUri"); RootUri && RootUri->asString())
                {
                    WorkspaceDir = uriToFilePath(*RootUri->asString());
                }
            }
            if (!WorkspaceDir.has_value())
            {
                if (const auto* RootPath = findKey(Params, "rootPath"); RootPath && RootPath->asString() && !RootPath->asString()->empty())
                {
                    WorkspaceDir = *RootPath->asString();
                }
            }
            if (!WorkspaceDir.has_value() && Options.InitialWorkspaceDir.has_value() && !Options.InitialWorkspaceDir->empty())
            {
                WorkspaceDir = Options.InitialWorkspaceDir;
            }
            if (WorkspaceDir.has_value())
            {
                workspace::BuildPlanOptions InitPlan = Options.EnvOptions;
                InitPlan.WriteLockfile = false;
                if (auto GraphRes = workspace::WorkspaceResolver::resolve(*WorkspaceDir, InitPlan); GraphRes.has_value())
                {
                    Host.configureWorkspace(std::move(*GraphRes), InitPlan, Options.AllowComptimeIo);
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
        ServerCaps["typeDefinitionProvider"] = JsonValue{true};
        ServerCaps["implementationProvider"] = JsonValue{true};
        ServerCaps["referencesProvider"] = JsonValue{true};
        ServerCaps["documentHighlightProvider"] = JsonValue{true};
        ServerCaps["documentSymbolProvider"] = JsonValue{true};
        ServerCaps["workspaceSymbolProvider"] = JsonValue{true};
        ServerCaps["foldingRangeProvider"] = JsonValue{true};
        ServerCaps["selectionRangeProvider"] = JsonValue{true};
        ServerCaps["typeHierarchyProvider"] = JsonValue{true};
        ServerCaps["callHierarchyProvider"] = JsonValue{true};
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
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Result)}), Cancel);
    }

    void LspServer::handleSignaturePreview(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot&, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        if (const auto* UriVal = findKey(Params, "uri"); UriVal && UriVal->asString())
        {
            std::optional<std::string> Text;
            {
                std::lock_guard<std::mutex> Lock(StateMutex);
                if (const auto It = SignaturePreviews.find(*UriVal->asString()); It != SignaturePreviews.end())
                {
                    Text = It->second;
                }
            }
            if (Text.has_value())
            {
                JsonObject Res;
                Res["uri"] = JsonValue{*UriVal->asString()};
                Res["text"] = JsonValue{std::move(*Text)};
                sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Res)}), Cancel);
                return;
            }
        }
        sendResponse(RequestIdJson, "null", Cancel);
    }

    void LspServer::handleInactiveRanges(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto Doc = resolveTextDocument(Params, Snap, false);
        if (!Doc)
        {
            sendResponse(RequestIdJson, "[]", Cancel);
            return;
        }
        if (isDocDesynced(Doc->CanonicalPath) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        OffsetCoordinateMapper Mapper(Doc->text(), NegotiatedEncoding);
        auto RangesRes = Snap.inactivePreprocessorRanges(Doc->CanonicalPath, Cancel);
        if (!RangesRes)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        JsonArray Arr;
        for (const auto& R : *RangesRes)
        {
            if (auto RangeObj = tryMakeRangeJson(Mapper, R); RangeObj.has_value())
            {
                Arr.push_back(JsonValue{std::move(*RangeObj)});
            }
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Arr)}), Cancel);
    }

    void LspServer::handleHover(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
        if (!DocPos)
        {
            sendResponse(RequestIdJson, "null", Cancel);
            return;
        }
        if (isDocDesynced(DocPos->first) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        auto Res = Snap.hover({DocPos->first, DocPos->second}, Cancel);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        if (!Res->has_value())
        {
            sendResponse(RequestIdJson, "null", Cancel);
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
        if (const auto DiffResources = Snap.differingResourcePaths(DocPos->first); !DiffResources.empty())
        {
            Md << "\n\n> Note: Unsaved resource file(s) differ from disk; comptime evaluation is using the on-disk version:";
            for (const std::string& ResPath : DiffResources)
            {
                Md << "\n> - `" << ResPath << "`";
            }
        }

        JsonObject Contents;
        Contents["kind"] = JsonValue{std::string("markdown")};
        Contents["value"] = JsonValue{Md.str()};
        JsonObject Obj;
        Obj["contents"] = JsonValue{std::move(Contents)};
        if (const auto DocOpt = Snap.document(DocPos->first); DocOpt && DocOpt->Utf8Text != nullptr)
        {
            if (auto RangeObj = tryMakeRangeJson(*DocOpt->Utf8Text, H.HighlightSpan, NegotiatedEncoding); RangeObj.has_value())
            {
                Obj["range"] = JsonValue{std::move(*RangeObj)};
            }
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Obj)}), Cancel);
    }

    void LspServer::handleDefinition(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
        if (!DocPos)
        {
            sendResponse(RequestIdJson, "[]", Cancel);
            return;
        }
        if (isDocDesynced(DocPos->first) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        auto Res = Snap.gotoDefinition({DocPos->first, DocPos->second}, Cancel);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        JsonArray Arr;
        SnapshotMapperCache Mappers(Snap, NegotiatedEncoding);
        for (const auto& Loc : *Res)
        {
            if (auto LObj = fileLocationToJson(Loc, Mappers, NegotiatedEncoding, SignaturePreviews, StateMutex); LObj.has_value())
            {
                Arr.push_back(JsonValue{std::move(*LObj)});
            }
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Arr)}), Cancel);
    }

    void LspServer::handleTypeDefinition(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
        if (!DocPos)
        {
            sendResponse(RequestIdJson, "[]", Cancel);
            return;
        }
        if (isDocDesynced(DocPos->first) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        auto Res = Snap.gotoTypeDefinition({DocPos->first, DocPos->second}, Cancel);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        JsonArray Arr;
        SnapshotMapperCache Mappers(Snap, NegotiatedEncoding);
        for (const auto& Loc : *Res)
        {
            if (auto LObj = fileLocationToJson(Loc, Mappers, NegotiatedEncoding, SignaturePreviews, StateMutex); LObj.has_value())
            {
                Arr.push_back(JsonValue{std::move(*LObj)});
            }
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Arr)}), Cancel);
    }

    void LspServer::handleImplementation(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
        if (!DocPos)
        {
            sendResponse(RequestIdJson, "[]", Cancel);
            return;
        }
        if (isDocDesynced(DocPos->first) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        auto Res = Snap.gotoImplementation({DocPos->first, DocPos->second}, Cancel);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        JsonArray Arr;
        SnapshotMapperCache Mappers(Snap, NegotiatedEncoding);
        for (const auto& Loc : *Res)
        {
            if (auto LObj = fileLocationToJson(Loc, Mappers, NegotiatedEncoding, SignaturePreviews, StateMutex); LObj.has_value())
            {
                Arr.push_back(JsonValue{std::move(*LObj)});
            }
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Arr)}), Cancel);
    }

    void LspServer::handleReferences(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
        if (!DocPos)
        {
            sendResponse(RequestIdJson, "[]", Cancel);
            return;
        }
        if (isDocDesynced(DocPos->first) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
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
        auto Res = Snap.findReferences({DocPos->first, DocPos->second}, IncludeDecl, Cancel);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        JsonArray Arr;
        SnapshotMapperCache Mappers(Snap, NegotiatedEncoding);
        for (const auto& Loc : *Res)
        {
            if (auto LObj = fileLocationToJson(Loc, Mappers, NegotiatedEncoding, SignaturePreviews, StateMutex); LObj.has_value())
            {
                Arr.push_back(JsonValue{std::move(*LObj)});
            }
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Arr)}), Cancel);
    }

    void LspServer::handleDocumentHighlight(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
        if (!DocPos)
        {
            sendResponse(RequestIdJson, "[]", Cancel);
            return;
        }
        if (isDocDesynced(DocPos->first) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        auto Res = Snap.documentHighlights({DocPos->first, DocPos->second}, Cancel);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        const auto DocOpt = Snap.document(DocPos->first);
        if (!DocOpt || DocOpt->Utf8Text == nullptr)
        {
            sendResponse(RequestIdJson, "[]", Cancel);
            return;
        }
        OffsetCoordinateMapper Mapper(*DocOpt->Utf8Text, NegotiatedEncoding);
        JsonArray Arr;
        for (const auto& H : *Res)
        {
            if (auto RangeObj = tryMakeRangeJson(Mapper, H.Span); RangeObj.has_value())
            {
                JsonObject Obj;
                Obj["range"] = JsonValue{std::move(*RangeObj)};
                Obj["kind"] = JsonValue{static_cast<std::int64_t>(H.HighlightKind)};
                Arr.push_back(JsonValue{std::move(Obj)});
            }
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Arr)}), Cancel);
    }

    void LspServer::handleDocumentSymbol(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto Doc = resolveTextDocument(Params, Snap, true);
        if (!Doc)
        {
            sendResponse(RequestIdJson, "[]", Cancel);
            return;
        }
        if (isDocDesynced(Doc->CanonicalPath) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        auto Res = Snap.documentSymbols(Doc->CanonicalPath, Cancel);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        OffsetCoordinateMapper Mapper(Doc->text(), NegotiatedEncoding);
        JsonArray Arr;
        if (ClientSupportsHierarchicalDocumentSymbol)
        {
            for (const auto& Item : *Res)
            {
                if (auto Obj = documentSymbolToJson(Item, Mapper); Obj.has_value())
                {
                    Arr.push_back(JsonValue{std::move(*Obj)});
                }
            }
        }
        else
        {
            flattenDocumentSymbolsToJson(*Res, filePathToUri(Doc->CanonicalPath), "", Mapper, Arr);
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Arr)}), Cancel);
    }

    void LspServer::handleWorkspaceSymbol(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        std::string_view Query;
        if (const auto* QueryVal = findKey(Params, "query"); QueryVal && QueryVal->asString())
        {
            Query = *QueryVal->asString();
        }
        auto Res = Snap.workspaceSymbols(Query, Cancel);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        JsonArray Arr;
        SnapshotMapperCache Mappers(Snap, NegotiatedEncoding);
        for (const auto& Item : *Res)
        {
            auto LocObj = fileLocationToJson(Item.Location, Mappers, NegotiatedEncoding, SignaturePreviews, StateMutex);
            if (!LocObj)
            {
                continue;
            }
            JsonObject SymObj;
            SymObj["name"] = JsonValue{Item.Name};
            SymObj["kind"] = JsonValue{static_cast<std::int64_t>(Item.Kind)};
            if (Item.IsDeprecated)
            {
                SymObj["tags"] = JsonValue{JsonArray{JsonValue{static_cast<std::int64_t>(1)}}};
            }
            SymObj["location"] = JsonValue{std::move(*LocObj)};
            if (!Item.ContainerName.empty())
            {
                SymObj["containerName"] = JsonValue{Item.ContainerName};
            }
            Arr.push_back(JsonValue{std::move(SymObj)});
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Arr)}), Cancel);
    }

    void LspServer::handleFoldingRange(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto Doc = resolveTextDocument(Params, Snap, true);
        if (!Doc)
        {
            sendResponse(RequestIdJson, "[]", Cancel);
            return;
        }
        if (isDocDesynced(Doc->CanonicalPath) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        auto Res = Snap.foldingRanges(Doc->CanonicalPath, Cancel);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        OffsetCoordinateMapper Mapper(Doc->text(), NegotiatedEncoding);
        std::set<std::pair<std::uint32_t, std::uint32_t>> SeenLineRanges;
        JsonArray Arr;
        for (const auto& F : *Res)
        {
            if (!F.Span.isValid())
            {
                continue;
            }
            const auto StartPos = Mapper.position(static_cast<std::uint32_t>(F.Span.getBegin().getByteOffset()));
            const auto EndPos = Mapper.position(static_cast<std::uint32_t>(F.Span.getEnd().getByteOffset()));
            if (!StartPos || !EndPos || EndPos->first <= StartPos->first)
            {
                continue;
            }
            if (!SeenLineRanges.emplace(StartPos->first, EndPos->first).second)
            {
                continue;
            }
            JsonObject FObj;
            FObj["startLine"] = JsonValue{static_cast<std::int64_t>(StartPos->first)};
            FObj["startCharacter"] = JsonValue{static_cast<std::int64_t>(StartPos->second)};
            FObj["endLine"] = JsonValue{static_cast<std::int64_t>(EndPos->first)};
            FObj["endCharacter"] = JsonValue{static_cast<std::int64_t>(EndPos->second)};
            FObj["kind"] = JsonValue{std::string(foldingRangeKindString(F.RangeKind))};
            Arr.push_back(JsonValue{std::move(FObj)});
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Arr)}), Cancel);
    }

    void LspServer::handleSelectionRange(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto Doc = resolveTextDocument(Params, Snap, true);
        if (!Doc)
        {
            sendResponse(RequestIdJson, "[]", Cancel);
            return;
        }
        if (isDocDesynced(Doc->CanonicalPath) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        const auto* PositionsVal = findKey(Params, "positions");
        if (PositionsVal == nullptr || PositionsVal->asArray() == nullptr)
        {
            sendResponse(RequestIdJson, "[]", Cancel);
            return;
        }
        OffsetCoordinateMapper Mapper(Doc->text(), NegotiatedEncoding);
        std::vector<std::uint32_t> Offsets;
        Offsets.reserve(PositionsVal->asArray()->size());
        for (const auto& PosVal : *PositionsVal->asArray())
        {
            const auto ByteOpt = extractOffset(Mapper, &PosVal);
            if (!ByteOpt)
            {
                sendError(RequestIdJson, JsonRpcErrorCode::InvalidParams, "invalid selection range position");
                return;
            }
            Offsets.push_back(*ByteOpt);
        }
        auto Res = Snap.selectionRanges(Doc->CanonicalPath, Offsets, Cancel);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        JsonArray Arr;
        for (std::size_t I = 0U; I < Offsets.size(); ++I)
        {
            std::optional<JsonObject> Current;
            if (I < Res->size())
            {
                const auto& Chain = (*Res)[I];
                for (auto It = Chain.Ranges.rbegin(); It != Chain.Ranges.rend(); ++It)
                {
                    auto RangeObj = tryMakeRangeJson(Mapper, *It);
                    if (!RangeObj)
                    {
                        continue;
                    }
                    JsonObject Node;
                    Node["range"] = JsonValue{std::move(*RangeObj)};
                    if (Current.has_value())
                    {
                        Node["parent"] = JsonValue{std::move(*Current)};
                    }
                    Current = std::move(Node);
                }
            }
            if (!Current.has_value())
            {
                const core::SourceRange Fallback(core::SourceLocation::fromByteOffset(Offsets[I]), core::SourceLocation::fromByteOffset(Offsets[I]));
                auto RangeObj = tryMakeRangeJson(Mapper, Fallback);
                if (!RangeObj)
                {
                    sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "unable to map selection range coordinates");
                    return;
                }
                JsonObject Node;
                Node["range"] = JsonValue{std::move(*RangeObj)};
                Current = std::move(Node);
            }
            Arr.push_back(JsonValue{std::move(*Current)});
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Arr)}), Cancel);
    }

    void LspServer::handlePrepareTypeHierarchy(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
        if (!DocPos)
        {
            sendResponse(RequestIdJson, "[]", Cancel);
            return;
        }
        if (isDocDesynced(DocPos->first) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        auto Res = Snap.prepareTypeHierarchy({DocPos->first, DocPos->second}, Cancel);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        JsonArray Arr;
        SnapshotMapperCache Mappers(Snap, NegotiatedEncoding);
        for (const auto& Item : *Res)
        {
            if (auto Obj = hierarchyItemToJson(Item, Mappers, NegotiatedEncoding, SignaturePreviews, StateMutex); Obj.has_value())
            {
                Arr.push_back(JsonValue{std::move(*Obj)});
            }
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Arr)}), Cancel);
    }

    void LspServer::handleTypeHierarchySupertypes(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto Item = parseHierarchyItemFromJson(Params);
        if (!Item)
        {
            sendResponse(RequestIdJson, "[]", Cancel);
            return;
        }
        if ((!Item->Location.CanonicalPath.empty() && isDocDesynced(Item->Location.CanonicalPath)) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        auto Res = Snap.typeHierarchySupertypes(*Item, Cancel);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        JsonArray Arr;
        SnapshotMapperCache Mappers(Snap, NegotiatedEncoding);
        for (const auto& SuperItem : *Res)
        {
            if (auto Obj = hierarchyItemToJson(SuperItem, Mappers, NegotiatedEncoding, SignaturePreviews, StateMutex); Obj.has_value())
            {
                Arr.push_back(JsonValue{std::move(*Obj)});
            }
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Arr)}), Cancel);
    }

    void LspServer::handleTypeHierarchySubtypes(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto Item = parseHierarchyItemFromJson(Params);
        if (!Item)
        {
            sendResponse(RequestIdJson, "[]", Cancel);
            return;
        }
        if ((!Item->Location.CanonicalPath.empty() && isDocDesynced(Item->Location.CanonicalPath)) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        auto Res = Snap.typeHierarchySubtypes(*Item, Cancel);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        JsonArray Arr;
        SnapshotMapperCache Mappers(Snap, NegotiatedEncoding);
        for (const auto& SubItem : *Res)
        {
            if (auto Obj = hierarchyItemToJson(SubItem, Mappers, NegotiatedEncoding, SignaturePreviews, StateMutex); Obj.has_value())
            {
                Arr.push_back(JsonValue{std::move(*Obj)});
            }
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Arr)}), Cancel);
    }

    void LspServer::handlePrepareCallHierarchy(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
        if (!DocPos)
        {
            sendResponse(RequestIdJson, "[]", Cancel);
            return;
        }
        if (isDocDesynced(DocPos->first) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        auto Res = Snap.prepareCallHierarchy({DocPos->first, DocPos->second}, Cancel);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        JsonArray Arr;
        SnapshotMapperCache Mappers(Snap, NegotiatedEncoding);
        for (const auto& Item : *Res)
        {
            if (auto Obj = hierarchyItemToJson(Item, Mappers, NegotiatedEncoding, SignaturePreviews, StateMutex); Obj.has_value())
            {
                Arr.push_back(JsonValue{std::move(*Obj)});
            }
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Arr)}), Cancel);
    }

    void LspServer::handleCallHierarchyIncomingCalls(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto Item = parseHierarchyItemFromJson(Params);
        if (!Item)
        {
            sendResponse(RequestIdJson, "[]", Cancel);
            return;
        }
        if ((!Item->Location.CanonicalPath.empty() && isDocDesynced(Item->Location.CanonicalPath)) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        auto Res = Snap.callHierarchyIncomingCalls(*Item, Cancel);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        JsonArray Arr;
        SnapshotMapperCache Mappers(Snap, NegotiatedEncoding);
        for (const auto& Incoming : *Res)
        {
            auto FromObj = hierarchyItemToJson(Incoming.Caller, Mappers, NegotiatedEncoding, SignaturePreviews, StateMutex);
            if (!FromObj)
            {
                continue;
            }
            OffsetCoordinateMapper& CallerMapper = Mappers.forPath(Incoming.Caller.Location.CanonicalPath);
            JsonArray RangesArr;
            for (const auto& Span : Incoming.FromRanges)
            {
                if (auto RangeObj = tryMakeRangeJson(CallerMapper, Span); RangeObj.has_value())
                {
                    RangesArr.push_back(JsonValue{std::move(*RangeObj)});
                }
            }
            JsonObject CallObj;
            CallObj["from"] = JsonValue{std::move(*FromObj)};
            CallObj["fromRanges"] = JsonValue{std::move(RangesArr)};
            Arr.push_back(JsonValue{std::move(CallObj)});
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Arr)}), Cancel);
    }

    void LspServer::handleCallHierarchyOutgoingCalls(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto Item = parseHierarchyItemFromJson(Params);
        if (!Item)
        {
            sendResponse(RequestIdJson, "[]", Cancel);
            return;
        }
        if ((!Item->Location.CanonicalPath.empty() && isDocDesynced(Item->Location.CanonicalPath)) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        auto Res = Snap.callHierarchyOutgoingCalls(*Item, Cancel);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        JsonArray Arr;
        SnapshotMapperCache Mappers(Snap, NegotiatedEncoding);
        OffsetCoordinateMapper& CallerMapper = Mappers.forPath(Item->Location.CanonicalPath);
        for (const auto& Outgoing : *Res)
        {
            auto ToObj = hierarchyItemToJson(Outgoing.Callee, Mappers, NegotiatedEncoding, SignaturePreviews, StateMutex);
            if (!ToObj)
            {
                continue;
            }
            JsonArray RangesArr;
            for (const auto& Span : Outgoing.FromRanges)
            {
                if (auto RangeObj = tryMakeRangeJson(CallerMapper, Span); RangeObj.has_value())
                {
                    RangesArr.push_back(JsonValue{std::move(*RangeObj)});
                }
            }
            JsonObject CallObj;
            CallObj["to"] = JsonValue{std::move(*ToObj)};
            CallObj["fromRanges"] = JsonValue{std::move(RangesArr)};
            Arr.push_back(JsonValue{std::move(CallObj)});
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Arr)}), Cancel);
    }

    void LspServer::handlePrepareRename(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
        if (!DocPos)
        {
            sendResponse(RequestIdJson, "null", Cancel);
            return;
        }
        if (isDocDesynced(DocPos->first) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        auto Defs = Snap.gotoDefinition({DocPos->first, DocPos->second}, Cancel);
        if (!Defs)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (Defs->size() != 1U || Defs->front().IsFromMetadataWithoutSource)
        {
            sendResponse(RequestIdJson, "null", Cancel);
            return;
        }
        const auto HoverRes = Snap.hover({DocPos->first, DocPos->second}, Cancel);
        if (!HoverRes)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        const auto DocOpt = Snap.document(DocPos->first);
        if (!HoverRes->has_value() || !DocOpt || DocOpt->Utf8Text == nullptr)
        {
            sendResponse(RequestIdJson, "null", Cancel);
            return;
        }
        auto RangeObj = tryMakeRangeJson(*DocOpt->Utf8Text, (*HoverRes)->HighlightSpan, NegotiatedEncoding);
        if (!RangeObj)
        {
            sendResponse(RequestIdJson, "null", Cancel);
            return;
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(*RangeObj)}), Cancel);
    }

    void LspServer::handleRename(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
        const auto* NewNameVal = findKey(Params, "newName");
        if (!DocPos || !NewNameVal || !NewNameVal->asString())
        {
            sendResponse(RequestIdJson, "null", Cancel);
            return;
        }
        if (isDocDesynced(DocPos->first) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        auto Res = Snap.prepareAndComputeRename({DocPos->first, DocPos->second}, *NewNameVal->asString(), Cancel);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        if (!Res->has_value())
        {
            sendResponse(RequestIdJson, "null", Cancel);
            return;
        }
        auto WsEditJson = workspaceEditToJson(**Res, Vfs, NegotiatedEncoding, ClientSupportsDocumentChanges);
        if (!WsEditJson)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "target documents modified before rename could be applied");
            return;
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(*WsEditJson)}), Cancel);
    }

    void LspServer::handleCompletion(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
        if (!DocPos)
        {
            sendResponse(RequestIdJson, "[]", Cancel);
            return;
        }
        if (isDocDesynced(DocPos->first) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        auto Res = Snap.completions({DocPos->first, DocPos->second}, Cancel);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        JsonArray Items;
        for (const auto& C : *Res)
        {
            JsonObject IObj;
            IObj["label"] = JsonValue{C.Label};
            IObj["kind"] = JsonValue{static_cast<std::int64_t>(mapCompletionItemKind(C.ItemKind))};
            std::string Detail = C.Detail;
            if (C.IsFromExtend)
            {
                Detail += Detail.empty() ? "[extend]" : " [extend]";
            }
            if (C.IsComptimeOnly)
            {
                Detail += Detail.empty() ? "[comptime]" : " [comptime]";
            }
            IObj["detail"] = JsonValue{std::move(Detail)};
            IObj["insertText"] = JsonValue{C.InsertText};
            if (C.IsDeprecated)
            {
                IObj["tags"] = JsonValue{JsonArray{JsonValue{static_cast<std::int64_t>(1)}}};
            }
            if (C.IsMemberCompletion || C.IsFromExtend || C.IsComptimeOnly)
            {
                JsonObject Data;
                if (C.IsMemberCompletion)
                {
                    Data["inkMemberCompletion"] = JsonValue{true};
                }
                Data["isFromExtend"] = JsonValue{C.IsFromExtend};
                Data["isComptimeOnly"] = JsonValue{C.IsComptimeOnly};
                IObj["data"] = JsonValue{std::move(Data)};
            }
            Items.push_back(JsonValue{std::move(IObj)});
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Items)}), Cancel);
    }

    void LspServer::handleSignatureHelp(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
        if (!DocPos)
        {
            sendResponse(RequestIdJson, "null", Cancel);
            return;
        }
        if (isDocDesynced(DocPos->first) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        auto Res = Snap.signatureHelp({DocPos->first, DocPos->second}, Cancel);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        if (!Res->has_value())
        {
            sendResponse(RequestIdJson, "null", Cancel);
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
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Out)}), Cancel);
    }

    void LspServer::handleSemanticTokensFull(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto Doc = resolveTextDocument(Params, Snap, true);
        if (!Doc)
        {
            sendResponse(RequestIdJson, "{\"data\":[]}", Cancel);
            return;
        }
        if (isDocDesynced(Doc->CanonicalPath) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        auto TokRes = Snap.semanticTokens(Doc->CanonicalPath, Cancel);
        if (!TokRes)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        JsonArray Data;
        std::uint32_t PrevLine = 0U;
        std::uint32_t PrevChar = 0U;
        OffsetCoordinateMapper Mapper(Doc->text(), NegotiatedEncoding);
        for (const auto& S : *TokRes)
        {
            if (Cancel.isCancelled())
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
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Out)}), Cancel);
    }

    void LspServer::handleInlayHint(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto Doc = resolveTextDocument(Params, Snap, true);
        if (!Doc)
        {
            sendResponse(RequestIdJson, "[]", Cancel);
            return;
        }
        if (isDocDesynced(Doc->CanonicalPath) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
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
        auto Res = Snap.inlayHints(Doc->CanonicalPath, ReqRange, Cancel);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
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
            const auto Pos = Mapper.position(H.ByteOffset);
            if (!Pos)
            {
                continue;
            }
            JsonObject PObj;
            PObj["line"] = JsonValue{static_cast<std::int64_t>(Pos->first)};
            PObj["character"] = JsonValue{static_cast<std::int64_t>(Pos->second)};
            JsonObject HObj;
            HObj["position"] = JsonValue{std::move(PObj)};
            HObj["label"] = JsonValue{H.Label};
            HObj["kind"] = JsonValue{H.HintKind == ide::InlayHintItem::Kind::ParameterName ? LspInlayHintKind::Parameter : LspInlayHintKind::Type};
            Arr.push_back(JsonValue{std::move(HObj)});
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Arr)}), Cancel);
    }

    void LspServer::handleFormatting(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, bool RangeOnly, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto Doc = resolveTextDocument(Params, Snap, true);
        if (!Doc)
        {
            sendResponse(RequestIdJson, "[]", Cancel);
            return;
        }
        if (isDocDesynced(Doc->CanonicalPath) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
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
        auto EditsRes = Snap.formatFile(Doc->CanonicalPath, Restrict, Cancel);
        if (!EditsRes)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        JsonArray Arr;
        for (const auto& E : *EditsRes)
        {
            auto RangeObj = tryMakeRangeJson(Mapper, E.Span);
            if (!RangeObj)
            {
                sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "unable to map formatting edit coordinates");
                return;
            }
            JsonObject EObj;
            EObj["range"] = JsonValue{std::move(*RangeObj)};
            EObj["newText"] = JsonValue{E.Replacement};
            Arr.push_back(JsonValue{std::move(EObj)});
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Arr)}), Cancel);
    }

    void LspServer::handleDocumentFormatting(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        handleFormatting(RequestIdJson, ParamsNode, Snap, false, Cancel);
    }

    void LspServer::handleRangeFormatting(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        handleFormatting(RequestIdJson, ParamsNode, Snap, true, Cancel);
    }

    void LspServer::handleCodeAction(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto Doc = resolveTextDocument(Params, Snap, true);
        if (!Doc)
        {
            sendResponse(RequestIdJson, "[]", Cancel);
            return;
        }
        if (isDocDesynced(Doc->CanonicalPath) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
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

        const JsonArray* ContextDiags = nullptr;
        if (const auto* Ctx = findKey(Params, "context"); Ctx && Ctx->asObject())
        {
            if (const auto* Diags = findKey(*Ctx->asObject(), "diagnostics"); Diags && Diags->asArray())
            {
                ContextDiags = Diags->asArray();
            }
        }

        auto SnapDiagsRes = Snap.diagnostics(Doc->CanonicalPath, Cancel);
        if (!SnapDiagsRes)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        auto Res = Snap.codeActions(Doc->CanonicalPath, ReqRange, Cancel);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }

        const auto MatchContextDiagnostic = [&](const core::Diagnostic& SnapDiag) -> std::optional<JsonValue>
        {
            if (ContextDiags == nullptr || ContextDiags->empty())
            {
                return std::nullopt;
            }
            const std::string ExpectedCode(core::diagnosticCode(SnapDiag.Kind));
            const auto ExpectedRange = tryMakeRangeJson(Mapper, SnapDiag.Span);
            for (const auto& CDiag : *ContextDiags)
            {
                const auto* Obj = CDiag.asObject();
                if (Obj == nullptr)
                {
                    continue;
                }
                const auto* CodeVal = findKey(*Obj, "code");
                const bool CodeMatches = (CodeVal == nullptr) || (CodeVal->asString() && *CodeVal->asString() == ExpectedCode);
                if (!CodeMatches)
                {
                    continue;
                }
                if (ExpectedRange.has_value())
                {
                    if (const auto* RVal = findKey(*Obj, "range"); RVal != nullptr)
                    {
                        if (serializeJson(*RVal) != serializeJson(JsonValue{*ExpectedRange}))
                        {
                            continue;
                        }
                    }
                }
                return CDiag;
            }
            return std::nullopt;
        };

        JsonArray Arr;
        for (const auto& Act : *Res)
        {
            auto WsEditJson = workspaceEditToJson(Act.Edit, Vfs, NegotiatedEncoding, ClientSupportsDocumentChanges);
            if (!WsEditJson)
            {
                continue;
            }
            JsonObject AObj;
            if (Act.DiagnosticIndex.has_value())
            {
                if (*Act.DiagnosticIndex >= SnapDiagsRes->size())
                {
                    continue;
                }
                const auto& BoundDiag = (*SnapDiagsRes)[*Act.DiagnosticIndex];
                if (ContextDiags != nullptr && !ContextDiags->empty())
                {
                    auto Matched = MatchContextDiagnostic(BoundDiag);
                    if (!Matched.has_value())
                    {
                        continue;
                    }
                    AObj["diagnostics"] = JsonValue{JsonArray{std::move(*Matched)}};
                }
            }
            AObj["title"] = JsonValue{Act.Title};
            AObj["kind"] = JsonValue{std::string("quickfix")};
            AObj["isPreferred"] = JsonValue{Act.MachineApplicable};
            AObj["edit"] = JsonValue{std::move(*WsEditJson)};
            Arr.push_back(JsonValue{std::move(AObj)});
        }
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Arr)}), Cancel);
    }

    void LspServer::handleExpandMeta(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
        if (!DocPos)
        {
            sendResponse(RequestIdJson, "null", Cancel);
            return;
        }
        if (isDocDesynced(DocPos->first) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        auto Res = Snap.expandMetaAt({DocPos->first, DocPos->second}, Cancel);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        if (!Res->has_value())
        {
            sendResponse(RequestIdJson, "null", Cancel);
            return;
        }
        const auto& View = **Res;
        SnapshotMapperCache Mappers(Snap, NegotiatedEncoding);
        JsonObject Out;
        Out["expandedInkSource"] = JsonValue{View.ExpandedInkSource};
        JsonArray Decs;
        for (const auto& D : View.AppliedDecorators)
        {
            Decs.push_back(JsonValue{D});
        }
        Out["appliedDecorators"] = JsonValue{std::move(Decs)};
        if (auto OriginJson = fileLocationToJson(View.Origin, Mappers, NegotiatedEncoding, SignaturePreviews, StateMutex); OriginJson.has_value())
        {
            Out["origin"] = JsonValue{std::move(*OriginJson)};
        }
        JsonArray Frames;
        for (const auto& F : View.Frames)
        {
            JsonObject FObj;
            FObj["kind"] = JsonValue{F.Kind};
            FObj["hygieneModule"] = JsonValue{F.HygieneModule};
            FObj["isCallSite"] = JsonValue{F.IsCallSite};
            if (F.Parent.has_value())
            {
                FObj["parent"] = JsonValue{static_cast<std::int64_t>(*F.Parent)};
            }
            if (F.OutputOrdinal.has_value())
            {
                FObj["outputOrdinal"] = JsonValue{static_cast<std::int64_t>(*F.OutputOrdinal)};
            }
            if (F.UseSite.has_value())
            {
                if (auto UseJson = fileLocationToJson(*F.UseSite, Mappers, NegotiatedEncoding, SignaturePreviews, StateMutex); UseJson.has_value())
                {
                    FObj["useSite"] = JsonValue{std::move(*UseJson)};
                }
            }
            if (F.DefinitionSite.has_value())
            {
                if (auto DefJson = fileLocationToJson(*F.DefinitionSite, Mappers, NegotiatedEncoding, SignaturePreviews, StateMutex); DefJson.has_value())
                {
                    FObj["definitionSite"] = JsonValue{std::move(*DefJson)};
                }
            }
            Frames.push_back(JsonValue{std::move(FObj)});
        }
        Out["frames"] = JsonValue{std::move(Frames)};

        OffsetCoordinateMapper ExpandedMapper(View.ExpandedInkSource, NegotiatedEncoding);
        JsonArray Mappings;
        for (const auto& M : View.Mappings)
        {
            if (auto RangeObj = tryMakeRangeJson(ExpandedMapper, M.GeneratedSpan); RangeObj.has_value())
            {
                JsonObject MObj;
                MObj["generatedSpan"] = JsonValue{std::move(*RangeObj)};
                MObj["frameIndex"] = JsonValue{static_cast<std::int64_t>(M.FrameIndex)};
                Mappings.push_back(JsonValue{std::move(MObj)});
            }
        }
        Out["mappings"] = JsonValue{std::move(Mappings)};
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Out)}), Cancel);
    }

    void LspServer::handleViewLayout(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
        if (!DocPos)
        {
            sendResponse(RequestIdJson, "null", Cancel);
            return;
        }
        if (isDocDesynced(DocPos->first) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        auto Res = Snap.inspectLayoutAt({DocPos->first, DocPos->second}, Cancel);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        if (!Res->has_value())
        {
            sendResponse(RequestIdJson, "null", Cancel);
            return;
        }
        const auto& L = **Res;
        JsonObject Out;
        Out["typeName"] = JsonValue{L.TypeName};
        Out["byteSize"] = JsonValue{static_cast<std::int64_t>(L.ByteSize)};
        Out["byteAlign"] = JsonValue{static_cast<std::int64_t>(L.ByteAlign)};
        Out["requiredAlign"] = JsonValue{static_cast<std::int64_t>(L.RequiredAlign)};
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
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Out)}), Cancel);
    }

    void LspServer::handleViewHir(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel)
    {
        const auto& Params = paramsObjectOrEmpty(ParamsNode);
        const auto DocPos = extractDocPosition(Params, Snap, NegotiatedEncoding);
        if (!DocPos)
        {
            sendResponse(RequestIdJson, "null", Cancel);
            return;
        }
        if (isDocDesynced(DocPos->first) || !Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        auto Res = Snap.viewHirAt({DocPos->first, DocPos->second}, Cancel);
        if (!Res)
        {
            sendError(RequestIdJson, JsonRpcErrorCode::RequestCancelled, "request cancelled");
            return;
        }
        if (!Host.isCurrent(Snap))
        {
            sendError(RequestIdJson, JsonRpcErrorCode::ContentModified, "document modified");
            return;
        }
        if (!Res->has_value())
        {
            sendResponse(RequestIdJson, "null", Cancel);
            return;
        }
        JsonObject Out;
        Out["hirText"] = JsonValue{**Res};
        sendResponse(RequestIdJson, serializeJson(JsonValue{std::move(Out)}), Cancel);
    }
} // namespace ink::toolchain::lsp
