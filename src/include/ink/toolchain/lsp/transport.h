#ifndef INK_TOOLCHAIN_LSP_TRANSPORT_H
#define INK_TOOLCHAIN_LSP_TRANSPORT_H

#include <deque>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ink::toolchain::lsp
{
    class JsonRpcTransport
    {
        public:
            virtual ~JsonRpcTransport() = default;
            virtual std::expected<std::optional<std::string>, std::string> readFrame() = 0;
            virtual std::expected<void, std::string> writeFrame(std::string_view JsonUtf8) = 0;
    };

    std::unique_ptr<JsonRpcTransport> createStdioJsonRpcTransport();
    std::expected<std::unique_ptr<JsonRpcTransport>, std::string> createSocketJsonRpcTransport(std::string_view HostPort);
    std::expected<std::unique_ptr<JsonRpcTransport>, std::string> createPipeJsonRpcTransport(std::string_view PipeName);

    // Deterministic in-memory transport for unit testing LSP sessions without subprocesses.
    class MemoryJsonRpcTransport final : public JsonRpcTransport
    {
        public:
            void pushIncoming(std::string JsonUtf8);
            std::vector<std::string> takeOutgoing();

            std::expected<std::optional<std::string>, std::string> readFrame() override;
            std::expected<void, std::string> writeFrame(std::string_view JsonUtf8) override;

        private:
            std::mutex Mutex;
            std::deque<std::string> Incoming;
            std::vector<std::string> Outgoing;
    };
} // namespace ink::toolchain::lsp

#endif
