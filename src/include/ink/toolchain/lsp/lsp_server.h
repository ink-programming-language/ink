#ifndef INK_TOOLCHAIN_LSP_LSP_SERVER_H
#define INK_TOOLCHAIN_LSP_LSP_SERVER_H

#include "ink/core/support/cancellation.h"
#include "ink/toolchain/ide/analysis_host.h"
#include "ink/toolchain/ide/vfs.h"
#include "ink/toolchain/lsp/coordinate_mapper.h"
#include "ink/toolchain/lsp/transport.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ink::toolchain::formats
{
    struct JsonValue;
} // namespace ink::toolchain::formats

namespace ink::toolchain::lsp
{
    struct LspServerOptions
    {
            std::optional<std::string> InitialWorkspaceDir;
            std::optional<std::string> LogFilePath;
            std::uint32_t WorkerThreads = 0;
            std::uint64_t MemoryLimitBytes = 0;
            bool AllowComptimeIo = false;
            PositionEncoding PreferredEncoding = PositionEncoding::Utf16;
            workspace::BuildPlanOptions EnvOptions;
    };

    class LspServer final
    {
        public:
            LspServer(std::unique_ptr<JsonRpcTransport> Transport, ide::AnalysisHost& Host, ide::VirtualFileSystem& Vfs, LspServerOptions Options = {});
            ~LspServer();

            LspServer(const LspServer&) = delete;
            LspServer& operator=(const LspServer&) = delete;

            int run();

            static std::string filePathToUri(std::string_view CanonicalPath);
            static std::optional<std::string> uriToFilePath(std::string_view Uri);

        private:
            static bool isReadOnlyQueryMethod(std::string_view Method) noexcept;
            void handleRequest(std::string_view RequestIdJson, std::string_view Method, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleNotification(std::string_view Method, const formats::JsonValue* ParamsNode);
            void handleInitialize(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, core::CancellationToken Cancel);
            void handleSignaturePreview(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleInactiveRanges(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleHover(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleDefinition(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleTypeDefinition(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleImplementation(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleReferences(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleDocumentHighlight(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleDocumentSymbol(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleWorkspaceSymbol(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleFoldingRange(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleSelectionRange(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handlePrepareTypeHierarchy(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleTypeHierarchySupertypes(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleTypeHierarchySubtypes(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handlePrepareCallHierarchy(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleCallHierarchyIncomingCalls(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleCallHierarchyOutgoingCalls(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handlePrepareRename(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleRename(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleCompletion(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleSignatureHelp(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleSemanticTokensFull(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleInlayHint(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleFormatting(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, bool RangeOnly, core::CancellationToken Cancel);
            void handleDocumentFormatting(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleRangeFormatting(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleCodeAction(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleExpandMeta(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleViewLayout(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            void handleViewHir(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, core::CancellationToken Cancel);
            bool isDocDesynced(std::string_view CanonicalPath) const;
            void publishDiagnosticsFor(std::string_view CanonicalPath, const ide::AnalysisSnapshot& Snap);
            void sendResponse(std::string_view RequestIdJson, std::string_view ResultJson, core::CancellationToken Cancel);
            void sendError(std::string_view RequestIdJson, std::int64_t Code, std::string_view Message);
            void sendNotification(std::string_view Method, std::string_view ParamsJson);

            std::unique_ptr<JsonRpcTransport> Transport;
            ide::AnalysisHost& Host;
            ide::VirtualFileSystem& Vfs;
            LspServerOptions Options;
            mutable std::mutex WriteMutex;
            mutable std::mutex StateMutex;
            std::unordered_map<std::string, std::string> SignaturePreviews;
            std::unordered_map<std::string, std::int64_t> OpenDocVersions;
            std::unordered_set<std::string> DesyncedDocs;
            std::unordered_map<std::string, std::vector<core::Diagnostic>> LastPublishedDiags;
            PositionEncoding NegotiatedEncoding = PositionEncoding::Utf16;
            bool ClientSupportsDocumentChanges = false;
            bool ClientSupportsHierarchicalDocumentSymbol = true;
            bool Initialized = false;
            bool ShutdownRequested = false;
            int ExitCode = 0;
    };
} // namespace ink::toolchain::lsp

#endif
