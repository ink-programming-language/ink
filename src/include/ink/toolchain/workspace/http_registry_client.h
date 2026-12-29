#ifndef INK_TOOLCHAIN_WORKSPACE_HTTP_REGISTRY_CLIENT_H
#define INK_TOOLCHAIN_WORKSPACE_HTTP_REGISTRY_CLIENT_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/toolchain/workspace/workspace_graph.h"

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ink::toolchain::workspace
{
    struct HttpResponse
    {
            int StatusCode = 0;
            std::vector<std::uint8_t> Body;
    };

    class HttpRegistryTransport final : public RegistryTransport
    {
        public:
            std::expected<std::vector<std::uint8_t>, core::Diagnostic> httpGet(std::string_view Url) const override;
            std::expected<HttpResponse, core::Diagnostic> httpPut(std::string_view Url, std::span<const std::uint8_t> Body, std::string_view ContentType) const override;
            std::expected<HttpResponse, core::Diagnostic> httpPost(std::string_view Url, std::span<const std::uint8_t> Body, std::string_view ContentType) const override;

            static const HttpRegistryTransport& defaultInstance() noexcept;
    };
} // namespace ink::toolchain::workspace

#endif
