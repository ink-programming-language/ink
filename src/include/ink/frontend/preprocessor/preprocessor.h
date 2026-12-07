#ifndef INK_FRONTEND_PREPROCESSOR_PREPROCESSOR_H
#define INK_FRONTEND_PREPROCESSOR_PREPROCESSOR_H

#include "ink/core/source/source_manager.h"
#include "ink/core/support/version.h"
#include "ink/frontend/context.h"
#include "ink/frontend/tokenizer/tokenizer.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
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

    // Read-only Stage 0 environment injected before parsing (target/build/feature/config/ink.version).
    class PreprocessorEnvironment final
    {
        public:
            PreprocessorEnvironment();

            void defineValue(std::string Path, PreprocessorValue Value);
            void defineEnum(std::string TypeName, std::string MemberName);
            void defineFunction(std::string Path, PreprocessorFunction Function);

            const PreprocessorValue* findValue(std::string_view Path) const noexcept;
            const PreprocessorFunction* findFunction(std::string_view Path) const noexcept;

        private:
            std::unordered_map<std::string, PreprocessorValue> Values;
            std::unordered_map<std::string, PreprocessorFunction> Functions;
    };

    // Token stream emitted by Layer 1 preprocessing. Inactive branch tokens are removed while
    // original SourceRanges remain untouched.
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
