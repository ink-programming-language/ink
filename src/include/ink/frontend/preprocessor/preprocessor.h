#ifndef INK_FRONTEND_PREPROCESSOR_PREPROCESSOR_H
#define INK_FRONTEND_PREPROCESSOR_PREPROCESSOR_H

#include "ink/core/source/source_manager.h"
#include "ink/core/support/version.h"
#include "ink/frontend/context.h"
#include "ink/frontend/tokenizer/tokenizer.h"
#include "ink/target/target_context.h"

#include <array>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace ink::frontend::preprocessor
{
    struct PreprocessorEnumValue
    {
            std::string TypeName;
            std::string MemberName;

            bool operator==(const PreprocessorEnumValue&) const = default;
    };

    struct PreprocessorValue;

    using PreprocessorList = std::vector<PreprocessorValue>;

    struct PreprocessorValue
    {
            using StorageType = std::variant<bool, std::int64_t, std::string, core::Version, PreprocessorEnumValue, PreprocessorList>;

            StorageType Storage = false;

            PreprocessorValue() = default;

            explicit PreprocessorValue(bool Value) noexcept
                : Storage(Value)
            {
            }

            explicit PreprocessorValue(std::int64_t Value) noexcept
                : Storage(Value)
            {
            }

            explicit PreprocessorValue(std::string Value)
                : Storage(std::move(Value))
            {
            }

            explicit PreprocessorValue(core::Version Value) noexcept
                : Storage(Value)
            {
            }

            explicit PreprocessorValue(PreprocessorEnumValue Value)
                : Storage(std::move(Value))
            {
            }

            explicit PreprocessorValue(PreprocessorList Value)
                : Storage(std::move(Value))
            {
            }

            bool isBool() const noexcept
            {
                return std::holds_alternative<bool>(Storage);
            }

            bool isInt() const noexcept
            {
                return std::holds_alternative<std::int64_t>(Storage);
            }

            bool isString() const noexcept
            {
                return std::holds_alternative<std::string>(Storage);
            }

            bool isVersion() const noexcept
            {
                return std::holds_alternative<core::Version>(Storage);
            }

            bool isEnum() const noexcept
            {
                return std::holds_alternative<PreprocessorEnumValue>(Storage);
            }

            bool isList() const noexcept
            {
                return std::holds_alternative<PreprocessorList>(Storage);
            }
    };

    struct PreprocessorCallResult
    {
            std::optional<PreprocessorValue> Value;
            std::string Error;
    };

    using PreprocessorFunction = std::function<PreprocessorCallResult(std::span<const PreprocessorValue>)>;

    enum class BuildMode : std::uint8_t
    {
        Debug,
        Release,
    };

    std::string_view targetOSName(target::TargetOS OS) noexcept;
    std::string_view targetArchName(target::TargetArch Arch) noexcept;
    std::string_view targetBackendName(target::TargetBackend Backend) noexcept;
    std::string_view byteOrderName(target::ByteOrder Order) noexcept;
    std::string_view buildModeName(BuildMode Mode) noexcept;

    enum class PreprocessorKeyErrorKind : std::uint8_t
    {
        InvalidKey,
        ConflictingDuplicate,
    };

    struct PreprocessorKeyError
    {
            PreprocessorKeyErrorKind Kind = PreprocessorKeyErrorKind::InvalidKey;
            std::string Namespace;
            std::string RawKey;
            std::string CanonicalKey;
            std::string Message;
    };

    // Validates and NFC-normalizes a feature name (AllowDotted = false) or dotted config key (AllowDotted = true).
    [[nodiscard]] std::expected<std::string, PreprocessorKeyError> normalizePreprocessorKey(std::string_view Key, bool AllowDotted);

    struct PreprocessorEnvDigest
    {
            std::array<std::uint8_t, 32> Sha256{};

            bool operator==(const PreprocessorEnvDigest& Other) const noexcept = default;
    };

    struct PreprocessorConfigValue
    {
            using StorageType = std::variant<bool, std::int64_t, std::string>;

            StorageType Storage = false;

            PreprocessorConfigValue() = default;

            explicit PreprocessorConfigValue(bool Value) noexcept
                : Storage(Value)
            {
            }

            explicit PreprocessorConfigValue(std::int64_t Value) noexcept
                : Storage(Value)
            {
            }

            explicit PreprocessorConfigValue(std::string Value)
                : Storage(std::move(Value))
            {
            }

            bool operator==(const PreprocessorConfigValue&) const = default;
    };

    struct PreprocessorStandardOptions
    {
            target::TargetContext Target = target::TargetContext::native();
            BuildMode Mode = BuildMode::Debug;
            core::Version InkVersion = core::Version(0, 1, 0);
            std::vector<std::string> TargetFeatures;
            std::vector<std::pair<std::string, bool>> FeatureEntries;
            std::vector<std::pair<std::string, PreprocessorConfigValue>> ConfigEntries;
            std::unordered_map<std::string, bool> Features;
            std::unordered_map<std::string, PreprocessorConfigValue> Configs;
    };

    // Read-only Stage 0 environment injected before parsing (target/build/feature/config/ink.version).
    class PreprocessorEnvironment final
    {
        public:
            PreprocessorEnvironment();

            [[nodiscard]] static std::expected<PreprocessorEnvironment, PreprocessorKeyError> createStandard(const target::TargetContext& Target, BuildMode Mode = BuildMode::Debug, core::Version InkVersion = core::Version(0, 1, 0));
            [[nodiscard]] static std::expected<PreprocessorEnvironment, PreprocessorKeyError> createStandard(const PreprocessorStandardOptions& Options);

            void defineTarget(const target::TargetContext& Target, std::span<const std::string> TargetFeatures = {});
            void defineBuildMode(BuildMode Mode);
            void defineInkVersion(core::Version Version);
            [[nodiscard]] std::expected<void, PreprocessorKeyError> defineFeature(std::string_view Name, bool Enabled);
            [[nodiscard]] std::expected<void, PreprocessorKeyError> defineConfig(std::string_view Key, PreprocessorConfigValue Value);
            [[nodiscard]] std::expected<void, PreprocessorKeyError> defineFeatures(std::span<const std::pair<std::string, bool>> Entries);
            [[nodiscard]] std::expected<void, PreprocessorKeyError> defineConfigs(std::span<const std::pair<std::string, PreprocessorConfigValue>> Entries);

            void defineValue(std::string Path, PreprocessorValue Value);
            void defineEnum(std::string TypeName, std::string MemberName);
            void defineFunction(std::string Path, PreprocessorFunction Function);

            const PreprocessorValue* findValue(std::string_view Path) const noexcept;
            const PreprocessorFunction* findFunction(std::string_view Path) const noexcept;
            std::span<const std::string> targetFeatures() const noexcept;
            bool hasTargetFeatureQuery() const noexcept;
            bool hasOpaqueCustomFunction() const noexcept;
            std::optional<PreprocessorEnvDigest> computeDigest() const;

        private:
            void registerBuiltinFunction(std::string Path, PreprocessorFunction Function);

            std::unordered_map<std::string, PreprocessorValue> Values;
            std::unordered_map<std::string, PreprocessorFunction> Functions;
            std::vector<std::string> TargetFeatures;
            bool HasTargetFeatureQuery = false;
            bool HasOpaqueCustomFunction = false;
    };

    // Token stream emitted by Layer 1 preprocessing. Inactive branch tokens are removed while
    // original SourceRanges and PrePruneOrdinals remain untouched.
    class PreprocessedBuffer final
    {
        public:
            const std::string& source() const noexcept;
            const std::string& sourceName() const noexcept;
            core::SourceId sourceId() const noexcept;
            std::string_view raw(const tokenizer::Token& Token) const noexcept;
            bool isRegisteredWith(const core::SourceManager& Sources) const noexcept;

            const std::vector<tokenizer::Token>& tokens() const noexcept
            {
                return Tokens;
            }

            bool succeeded() const noexcept
            {
                return Succeeded;
            }

        private:
            PreprocessedBuffer() = default;

            std::shared_ptr<const core::SourceBuffer> Source;
            std::vector<tokenizer::Token> Tokens;
            bool Succeeded = false;

            friend class Preprocessor;
    };

    class Preprocessor final
    {
        public:
            explicit Preprocessor(FrontendContext& Context, const PreprocessorEnvironment& Environment);
            PreprocessedBuffer preprocess(const tokenizer::TokenizedBuffer& Input) const;

        private:
            FrontendContext& Context;
            const PreprocessorEnvironment& Environment;
    };

    PreprocessedBuffer preprocess(FrontendContext& Context, const tokenizer::TokenizedBuffer& Input, const PreprocessorEnvironment& Environment);
} // namespace ink::frontend::preprocessor

#endif
