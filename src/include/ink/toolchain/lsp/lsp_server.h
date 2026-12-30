#ifndef INK_TOOLCHAIN_LSP_LSP_SERVER_H
#define INK_TOOLCHAIN_LSP_LSP_SERVER_H

#include "ink/core/support/cancellation.h"
#include "ink/toolchain/ide/analysis_host.h"
#include "ink/toolchain/ide/vfs.h"
#include "ink/toolchain/lsp/coordinate_mapper.h"
#include "ink/toolchain/lsp/transport.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace ink::toolchain::formats
{
    struct JsonValue;
} // namespace ink::toolchain::formats

namespace ink::toolchain::lsp
{
    struct LspServerOptions
    {
            std::optional<std::string> LogFilePath;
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
            void handleRequest(std::string_view RequestIdJson, std::string_view Method, const formats::JsonValue* ParamsNode);
            void handleNotification(std::string_view Method, const formats::JsonValue* ParamsNode);
            void handleInitialize(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode);
            void handleSignaturePreview(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap);
            void handleInactiveRanges(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap);
            void handleHover(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap);
            void handleDefinition(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap);
            void handleReferences(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap);
            void handlePrepareRename(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap);
            void handleRename(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap);
            void handleCompletion(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap);
            void handleSignatureHelp(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap);
            void handleSemanticTokensFull(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap);
            void handleInlayHint(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap);
            void handleFormatting(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap, bool RangeOnly);
            void handleDocumentFormatting(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap);
            void handleRangeFormatting(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap);
            void handleCodeAction(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap);
            void handleExpandMeta(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap);
            void handleViewLayout(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap);
            void handleViewHir(std::string_view RequestIdJson, const formats::JsonValue* ParamsNode, const ide::AnalysisSnapshot& Snap);
            void publishDiagnosticsFor(std::string_view CanonicalPath, const ide::AnalysisSnapshot& Snap);
            void sendResponse(std::string_view RequestIdJson, std::string_view ResultJson);
            void sendError(std::string_view RequestIdJson, std::int64_t Code, std::string_view Message);
            void sendNotification(std::string_view Method, std::string_view ParamsJson);

            std::unique_ptr<JsonRpcTransport> Transport;
            ide::AnalysisHost& Host;
            ide::VirtualFileSystem& Vfs;
            LspServerOptions Options;
            std::unordered_map<std::string, std::string> SignaturePreviews;
            std::unordered_map<std::string, std::int64_t> OpenDocVersions;
            PositionEncoding NegotiatedEncoding = PositionEncoding::Utf16;
            bool Initialized = false;
            bool ShutdownRequested = false;
            core::CancellationToken ActiveRequest;
            int ExitCode = 0;
    };
} // namespace ink::toolchain::lsp

#endif
