#ifndef INK_FRONTEND_PREPROCESSOR_PREPROCESSOR_H
#define INK_FRONTEND_PREPROCESSOR_PREPROCESSOR_H

#include "ink/core/support/hash.h"
#include "ink/core/support/sha256.h"
#include "ink/core/support/version.h"
#include "ink/frontend/context.h"
#include "ink/frontend/tokenizer/tokenizer.h"
#include "ink/target/target_context.h"

#include <array>
#include <concepts>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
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

    // Only accept integer types whose entire range fits the signed preprocessor domain.
    template <typename T>
    concept PreprocessorInteger = std::integral<T> && !std::same_as<T, bool> && std::numeric_limits<T>::digits <= std::numeric_limits<std::int64_t>::digits;

    struct PreprocessorValue;

    using PreprocessorList = std::vector<PreprocessorValue>;

    struct PreprocessorValue
    {
            using StorageType = std::variant<bool, std::int64_t, std::string, core::Version, PreprocessorEnumValue, PreprocessorList>;

            StorageType Storage = false;

            PreprocessorValue() = default;

            explicit PreprocessorValue(std::same_as<bool> auto Value) noexcept
                : Storage(Value)
            {
            }

            explicit PreprocessorValue(PreprocessorInteger auto Value) noexcept
                : Storage(std::int64_t{Value})
            {
            }

            template <std::size_t N>
            explicit PreprocessorValue(const char (&Text)[N])
                : PreprocessorValue(std::string(Text, N - (Text[N - 1] == '\0' ? 1U : 0U)))
            {
            }

            explicit PreprocessorValue(std::string Value)
                : Storage(std::move(Value))
            {
            }

            explicit PreprocessorValue(std::same_as<std::string_view> auto Value)
                : Storage(std::string(Value))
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

            bool operator==(const PreprocessorValue&) const = default;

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
            core::Sha256Digest Sha256{};

            bool operator==(const PreprocessorEnvDigest& Other) const noexcept = default;
    };

    struct PreprocessorConfigValue
    {
            using StorageType = std::variant<bool, std::int64_t, std::string>;

            StorageType Storage = false;

            PreprocessorConfigValue() = default;

            explicit PreprocessorConfigValue(std::same_as<bool> auto Value) noexcept
                : Storage(Value)
            {
            }

            explicit PreprocessorConfigValue(PreprocessorInteger auto Value) noexcept
                : Storage(std::int64_t{Value})
            {
            }

            template <std::size_t N>
            explicit PreprocessorConfigValue(const char (&Text)[N])
                : PreprocessorConfigValue(std::string(Text, N - (Text[N - 1] == '\0' ? 1U : 0U)))
            {
            }

            explicit PreprocessorConfigValue(std::string Value)
                : Storage(std::move(Value))
            {
            }

            explicit PreprocessorConfigValue(std::same_as<std::string_view> auto Value)
                : Storage(std::string(Value))
            {
            }

            bool operator==(const PreprocessorConfigValue&) const = default;
    };

    struct PreprocessorStandardOptions
    {
            target::TargetContext Target = target::TargetContext::native();
            BuildMode Mode = BuildMode::Debug;
            core::Version InkVersion = core::DefaultInkVersion;
            std::vector<std::pair<std::string, bool>> FeatureEntries;
            std::vector<std::pair<std::string, PreprocessorConfigValue>> ConfigEntries;
    };

    // Read-only Stage 0 environment injected before parsing (target/build/feature/config/ink.version).
    class PreprocessorEnvironment final
    {
        public:
            PreprocessorEnvironment();

            [[nodiscard]] static std::expected<PreprocessorEnvironment, PreprocessorKeyError> createStandard(const PreprocessorStandardOptions& Options);

            void defineTarget(const target::TargetContext& Target);
            void defineBuildMode(BuildMode Mode);
            void defineInkVersion(core::Version Version);
            [[nodiscard]] std::expected<void, PreprocessorKeyError> defineFeature(std::string_view Name, bool Enabled);
            [[nodiscard]] std::expected<void, PreprocessorKeyError> defineConfig(std::string_view Key, PreprocessorConfigValue Value);
            [[nodiscard]] std::expected<void, PreprocessorKeyError> defineFeatures(std::span<const std::pair<std::string, bool>> Entries);
            [[nodiscard]] std::expected<void, PreprocessorKeyError> defineConfigs(std::span<const std::pair<std::string, PreprocessorConfigValue>> Entries);

            // Empty callbacks or invalid identifier paths fail without replacing an existing binding or invalidating the digest.
            [[nodiscard]] bool defineFunction(std::string_view Path, PreprocessorFunction Function);

            const PreprocessorValue* findValue(std::string_view Path) const noexcept;
            const PreprocessorFunction* findFunction(std::string_view Path) const noexcept;
            std::span<const std::string> targetFeatures() const noexcept;
            bool hasTargetFeatureQuery() const noexcept;
            bool hasOpaqueCustomFunction() const noexcept;
            std::optional<PreprocessorEnvDigest> computeDigest() const;

        private:
            using ValueMap = std::unordered_map<std::string, PreprocessorValue, core::TransparentStringHash, std::equal_to<>>;
            using FunctionMap = std::unordered_map<std::string, PreprocessorFunction, core::TransparentStringHash, std::equal_to<>>;

            void defineValue(std::string Path, PreprocessorValue Value);
            void defineEnum(std::string TypeName, std::string MemberName);
            template <typename EnumType, std::size_t Count, typename NameFunction>
            void defineEnumBinding(std::string_view TypeName, std::string_view Key, const std::array<EnumType, Count>& AllValues, NameFunction&& NameOf, EnumType ActiveValue);
            void registerBuiltinFunction(std::string Path, PreprocessorFunction Function);

            ValueMap Values;
            FunctionMap Functions;
            // Copies of the environment and the builtin query share one immutable feature snapshot.
            std::shared_ptr<const std::vector<std::string>> TargetFeatures;
            bool HasOpaqueCustomFunction = false;
    };

    class InactiveRangeReceiver
    {
        public:
            virtual ~InactiveRangeReceiver() = default;
            virtual void onInactiveRange(core::SourceId Source, core::SourceRange Span) = 0;
    };

    class CollectingInactiveRangeReceiver final : public InactiveRangeReceiver
    {
        public:
            void onInactiveRange(core::SourceId Source, core::SourceRange Span) override
            {
                (void)Source;
                Ranges.push_back(Span);
            }

            const std::vector<core::SourceRange>& ranges() const noexcept
            {
                return Ranges;
            }

            std::vector<core::SourceRange> takeRanges() noexcept
            {
                return std::move(Ranges);
            }

            void clear() noexcept
            {
                Ranges.clear();
            }

        private:
            std::vector<core::SourceRange> Ranges;
    };

    struct PreprocessOptions
    {
            InactiveRangeReceiver* InactiveRanges = nullptr;
    };

    // Token stream emitted by Layer 1 preprocessing. Inactive branch tokens are removed while
    // original SourceRanges and PrePruneOrdinals remain untouched.
    class PreprocessedBuffer final : public tokenizer::TokenBuffer
    {
        private:
            PreprocessedBuffer() = default;
            friend PreprocessedBuffer preprocess(FrontendContext& Context, const tokenizer::TokenizedBuffer& Input, const PreprocessorEnvironment& Environment, const PreprocessOptions& Options);
    };

    // The environment is borrowed for this call only.
    PreprocessedBuffer preprocess(FrontendContext& Context, const tokenizer::TokenizedBuffer& Input, const PreprocessorEnvironment& Environment, const PreprocessOptions& Options = {});
} // namespace ink::frontend::preprocessor

#endif
