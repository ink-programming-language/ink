#include "ink/core/support/byte_io.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/frontend/tokenizer/unicode.h"
#include "preprocessor_internal.h"

#include <llvm/ADT/ArrayRef.h>
#include <llvm/Support/SHA256.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ink::frontend::preprocessor
{
    namespace
    {
        using tokenizer::TokenKind;

        constexpr char TargetFeatureQuery[] = "target.hasFeature";
        constexpr char ConfigNamespace[] = "config";
        constexpr char FeatureNamespace[] = "feature";

        constexpr std::array AllBuildModes = {
            BuildMode::Debug,
            BuildMode::Release,
        };

        // Keep digest tags stable even when PreprocessorValue::StorageType changes order.
        enum class DigestTag : std::uint8_t
        {
            Bool = 0x01U,
            Int = 0x02U,
            String = 0x03U,
            Version = 0x04U,
            Enum = 0x05U,
            List = 0x06U,
        };

        std::expected<std::string, PreprocessorKeyError> normalizeIdentifierSegment(std::string_view FullKey, std::string_view Segment, std::string_view Namespace)
        {
            const auto InvalidKey = [&](std::string Message, std::string CanonicalKey = {})
            {
                return PreprocessorKeyError{PreprocessorKeyErrorKind::InvalidKey, std::string(Namespace), std::string(FullKey), std::move(CanonicalKey), std::move(Message)};
            };
            INK_RETURN_UNEXPECTED_IF(Segment.empty(), InvalidKey("empty key segment is not permitted"));
            INK_RETURN_UNEXPECTED_IF(tokenizer::identifierPrefixLength(Segment) != Segment.size(), InvalidKey("key segment must be one complete UTF-8 identifier"));
            std::string Normalized;
            INK_RETURN_UNEXPECTED_IF(!tokenizer::unicode::normalizeNfc(Segment, Normalized), InvalidKey("failed to normalize key segment to Unicode NFC"));
            const TokenKind Kind = tokenizer::classifyIdentifier(Normalized);
            INK_RETURN_UNEXPECTED_IF(Kind == TokenKind::Underscore, InvalidKey("standalone '_' is not a valid preprocessor key identifier", Normalized));
            INK_RETURN_UNEXPECTED_IF(Kind != TokenKind::Identifier, InvalidKey("keyword '" + Normalized + "' is not a valid preprocessor key identifier", Normalized));
            return Normalized;
        }

        void hashU8(llvm::SHA256& Hasher, std::uint8_t Value)
        {
            Hasher.update(llvm::ArrayRef<std::uint8_t>(&Value, 1U));
        }

        void hashU32LE(llvm::SHA256& Hasher, std::uint32_t Value)
        {
            const auto Bytes = core::littleEndianBytes(Value);
            Hasher.update(llvm::ArrayRef<std::uint8_t>(Bytes.data(), Bytes.size()));
        }

        void hashU64LE(llvm::SHA256& Hasher, std::uint64_t Value)
        {
            const auto Bytes = core::littleEndianBytes(Value);
            Hasher.update(llvm::ArrayRef<std::uint8_t>(Bytes.data(), Bytes.size()));
        }

        std::expected<std::string, PreprocessorKeyError> normalizePreprocessorKeyWithNamespace(std::string_view Key, bool AllowDotted, std::string_view Namespace)
        {
            INK_RETURN_UNEXPECTED_IF(Key.empty(), PreprocessorKeyError{PreprocessorKeyErrorKind::InvalidKey, std::string(Namespace), std::string(Key), {}, "preprocessor key must not be empty"});
            INK_RETURN_IF(!AllowDotted, normalizeIdentifierSegment(Key, Key, Namespace));
            std::string Result;
            std::size_t Start = 0;
            while (true)
            {
                const std::size_t Dot = Key.find('.', Start);
                const std::string_view Segment = Dot == std::string_view::npos ? Key.substr(Start) : Key.substr(Start, Dot - Start);
                INK_TRY_ASSIGN(const auto Normalized, normalizeIdentifierSegment(Key, Segment, Namespace));
                if (!Result.empty())
                {
                    Result.push_back('.');
                }
                Result.append(Normalized);
                if (Dot == std::string_view::npos)
                {
                    break;
                }
                Start = Dot + 1U;
            }
            return Result;
        }

        bool fitsU32(std::size_t Count) noexcept
        {
            return Count <= static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max());
        }

        bool hashString(llvm::SHA256& Hasher, std::string_view Text)
        {
            INK_RETURN_IF(!fitsU32(Text.size()), false);
            hashU32LE(Hasher, static_cast<std::uint32_t>(Text.size()));
            if (!Text.empty())
            {
                Hasher.update(llvm::ArrayRef<std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()));
            }
            return true;
        }

        bool hashPreprocessorValue(llvm::SHA256& Hasher, const PreprocessorValue& Value)
        {
            return std::visit(
                detail::Overloaded{
                    [&](bool Flag) -> bool
                    {
                        hashU8(Hasher, std::to_underlying(DigestTag::Bool));
                        hashU8(Hasher, static_cast<std::uint8_t>(Flag));
                        return true;
                    },
                    [&](std::int64_t Number) -> bool
                    {
                        hashU8(Hasher, std::to_underlying(DigestTag::Int));
                        hashU64LE(Hasher, static_cast<std::uint64_t>(Number));
                        return true;
                    },
                    [&](const std::string& Text) -> bool
                    {
                        hashU8(Hasher, std::to_underlying(DigestTag::String));
                        return hashString(Hasher, Text);
                    },
                    [&](const core::Version& Ver) -> bool
                    {
                        hashU8(Hasher, std::to_underlying(DigestTag::Version));
                        hashU32LE(Hasher, Ver.getMajor());
                        hashU32LE(Hasher, Ver.getMinor());
                        hashU32LE(Hasher, Ver.getPatch());
                        return true;
                    },
                    [&](const PreprocessorEnumValue& EnumVal) -> bool
                    {
                        hashU8(Hasher, std::to_underlying(DigestTag::Enum));
                        return hashString(Hasher, EnumVal.TypeName) && hashString(Hasher, EnumVal.MemberName);
                    },
                    [&](const PreprocessorList& Elements) -> bool
                    {
                        INK_RETURN_IF(!fitsU32(Elements.size()), false);
                        hashU8(Hasher, std::to_underlying(DigestTag::List));
                        hashU32LE(Hasher, static_cast<std::uint32_t>(Elements.size()));
                        for (const PreprocessorValue& Element : Elements)
                        {
                            INK_RETURN_IF(!hashPreprocessorValue(Hasher, Element), false);
                        }
                        return true;
                    },
                },
                Value.Storage);
        }

        PreprocessorValue toPreprocessorValue(bool Enabled)
        {
            return PreprocessorValue(Enabled);
        }

        PreprocessorValue toPreprocessorValue(const PreprocessorConfigValue& Value)
        {
            return std::visit(
                [](const auto& Item)
                {
                    return PreprocessorValue(Item);
                },
                Value.Storage);
        }

        // Validate the whole input layer before committing any binding. Preserve input order for failures.
        template <typename MapType, typename ValueType>
        std::expected<void, PreprocessorKeyError> defineEntries(MapType& Values, std::span<const std::pair<std::string, ValueType>> Entries, bool AllowDotted)
        {
            const std::string Namespace = AllowDotted ? ConfigNamespace : FeatureNamespace;
            std::unordered_map<std::string, PreprocessorValue> Staged;
            Staged.reserve(Entries.size());
            for (const auto& [RawKey, Input] : Entries)
            {
                INK_TRY_ASSIGN(const auto Canonical, normalizePreprocessorKey(RawKey, AllowDotted));
                auto Value = toPreprocessorValue(Input);
                const auto [It, Inserted] = Staged.try_emplace(Namespace + "." + Canonical, std::move(Value));
                INK_RETURN_UNEXPECTED_IF(!Inserted && It->second != Value, PreprocessorKeyError{PreprocessorKeyErrorKind::ConflictingDuplicate, Namespace, RawKey, Canonical, "conflicting values for canonical " + Namespace + " key '" + It->first + "'"});
            }
            for (auto& [Key, Value] : Staged)
            {
                Values.insert_or_assign(Key, std::move(Value));
            }
            return {};
        }
    } // namespace

    std::string_view buildModeName(BuildMode Mode) noexcept
    {
        switch (Mode)
        {
        case BuildMode::Debug:
            return "Debug";
        case BuildMode::Release:
            return "Release";
        }
        return "Debug";
    }

    std::expected<std::string, PreprocessorKeyError> normalizePreprocessorKey(std::string_view Key, bool AllowDotted)
    {
        return normalizePreprocessorKeyWithNamespace(Key, AllowDotted, AllowDotted ? ConfigNamespace : FeatureNamespace);
    }

    PreprocessorEnvironment::PreprocessorEnvironment()
    {
        registerBuiltinFunction("version", [](std::span<const PreprocessorValue> Arguments) -> PreprocessorCallResult
                                {
                                    INK_RETURN_IF(Arguments.size() != core::Version::ComponentCount, {std::nullopt, "version() expects exactly 3 integer arguments"});
                                    std::uint32_t Parts[core::Version::ComponentCount] = {};
                                    for (std::size_t Index = 0; Index < Arguments.size(); ++Index)
                                    {
                                        INK_RETURN_IF(!Arguments[Index].isInt(), {std::nullopt, "version() arguments must be integers"});
                                        const std::int64_t Value = std::get<std::int64_t>(Arguments[Index].Storage);
                                        INK_RETURN_IF(Value < 0 || Value > static_cast<std::int64_t>(std::numeric_limits<std::uint32_t>::max()), {std::nullopt, "version() component out of range"});
                                        Parts[Index] = static_cast<std::uint32_t>(Value);
                                    }
                                    return {PreprocessorValue(core::Version(Parts[0], Parts[1], Parts[2])), {}};
                                });
    }

    std::expected<PreprocessorEnvironment, PreprocessorKeyError> PreprocessorEnvironment::createStandard(const PreprocessorStandardOptions& Options)
    {
        PreprocessorEnvironment Env;
        Env.defineTarget(Options.Target);
        Env.defineBuildMode(Options.Mode);
        Env.defineInkVersion(Options.InkVersion);
        INK_TRY(Env.defineFeatures(Options.FeatureEntries));
        INK_TRY(Env.defineConfigs(Options.ConfigEntries));
        return Env;
    }

    template <typename EnumType, std::size_t Count, typename NameFunction>
    void PreprocessorEnvironment::defineEnumBinding(std::string_view TypeName, std::string_view Key, const std::array<EnumType, Count>& AllValues, NameFunction&& NameOf, EnumType ActiveValue)
    {
        for (const EnumType Entry : AllValues)
        {
            defineEnum(std::string(TypeName), std::string(NameOf(Entry)));
        }
        defineValue(std::string(Key), PreprocessorValue(PreprocessorEnumValue{std::string(TypeName), std::string(NameOf(ActiveValue))}));
    }

    void PreprocessorEnvironment::defineTarget(const target::TargetContext& Target)
    {
        defineEnumBinding("TargetOS", "target.os", target::allTargetOSes(), target::targetOSName, Target.os());
        defineEnumBinding("TargetArch", "target.arch", target::allTargetArches(), target::targetArchName, Target.arch());
        defineEnumBinding("TargetBackend", "target.backend", target::allTargetBackends(), target::targetBackendName, Target.backend());
        defineEnumBinding("ByteOrder", "target.byteOrder", target::allByteOrders(), target::byteOrderName, Target.byteOrder());
        defineValue("target.pointerWidth", PreprocessorValue(static_cast<std::int64_t>(Target.pointerWidth())));

        const auto Features = Target.enabledFeatures();
        TargetFeatures = std::make_shared<const std::vector<std::string>>(Features.begin(), Features.end());
        registerBuiltinFunction(TargetFeatureQuery, [Enabled = TargetFeatures](std::span<const PreprocessorValue> Arguments) -> PreprocessorCallResult
                                {
                                    INK_RETURN_IF(Arguments.size() != 1U || !Arguments[0].isString(), {std::nullopt, "target.hasFeature() expects exactly 1 string argument"});
                                    const std::string& Feature = std::get<std::string>(Arguments[0].Storage);
                                    return {PreprocessorValue(std::binary_search(Enabled->begin(), Enabled->end(), Feature)), {}};
                                });
    }

    void PreprocessorEnvironment::defineBuildMode(BuildMode Mode)
    {
        defineEnumBinding("BuildMode", "build.mode", AllBuildModes, buildModeName, Mode);
    }

    void PreprocessorEnvironment::defineInkVersion(core::Version Version)
    {
        defineValue("ink.version", PreprocessorValue(Version));
        defineValue("ink.version.major", PreprocessorValue(static_cast<std::int64_t>(Version.getMajor())));
        defineValue("ink.version.minor", PreprocessorValue(static_cast<std::int64_t>(Version.getMinor())));
        defineValue("ink.version.patch", PreprocessorValue(static_cast<std::int64_t>(Version.getPatch())));
    }

    std::expected<void, PreprocessorKeyError> PreprocessorEnvironment::defineFeature(std::string_view Name, bool Enabled)
    {
        INK_TRY_ASSIGN(const auto Canonical, normalizePreprocessorKey(Name, false));
        Values.insert_or_assign(std::string(FeatureNamespace) + "." + Canonical, PreprocessorValue(Enabled));
        return {};
    }

    std::expected<void, PreprocessorKeyError> PreprocessorEnvironment::defineConfig(std::string_view Key, PreprocessorConfigValue Value)
    {
        INK_TRY_ASSIGN(const auto Canonical, normalizePreprocessorKey(Key, true));
        Values.insert_or_assign(std::string(ConfigNamespace) + "." + Canonical, toPreprocessorValue(Value));
        return {};
    }

    std::expected<void, PreprocessorKeyError> PreprocessorEnvironment::defineFeatures(std::span<const std::pair<std::string, bool>> Entries)
    {
        return defineEntries(Values, Entries, false);
    }

    std::expected<void, PreprocessorKeyError> PreprocessorEnvironment::defineConfigs(std::span<const std::pair<std::string, PreprocessorConfigValue>> Entries)
    {
        return defineEntries(Values, Entries, true);
    }

    void PreprocessorEnvironment::defineValue(std::string Path, PreprocessorValue Value)
    {
        Values.insert_or_assign(std::move(Path), std::move(Value));
    }

    void PreprocessorEnvironment::defineEnum(std::string TypeName, std::string MemberName)
    {
        std::string FullPath = TypeName + "." + MemberName;
        Values.insert_or_assign(std::move(FullPath), PreprocessorValue(PreprocessorEnumValue{std::move(TypeName), std::move(MemberName)}));
    }

    bool PreprocessorEnvironment::defineFunction(std::string_view Path, PreprocessorFunction Function)
    {
        INK_RETURN_IF(!Function, false);
        auto Canonical = normalizePreprocessorKeyWithNamespace(Path, true, "function");
        INK_RETURN_IF(!Canonical, false);
        HasOpaqueCustomFunction = true;
        if (*Canonical == TargetFeatureQuery)
        {
            TargetFeatures.reset();
        }
        Functions.insert_or_assign(std::move(*Canonical), std::move(Function));
        return true;
    }

    void PreprocessorEnvironment::registerBuiltinFunction(std::string Path, PreprocessorFunction Function)
    {
        Functions.insert_or_assign(std::move(Path), std::move(Function));
    }

    const PreprocessorValue* PreprocessorEnvironment::findValue(std::string_view Path) const noexcept
    {
        const auto Found = Values.find(Path);
        return Found == Values.end() ? nullptr : &Found->second;
    }

    const PreprocessorFunction* PreprocessorEnvironment::findFunction(std::string_view Path) const noexcept
    {
        const auto Found = Functions.find(Path);
        return Found == Functions.end() ? nullptr : &Found->second;
    }

    std::span<const std::string> PreprocessorEnvironment::targetFeatures() const noexcept
    {
        return TargetFeatures ? std::span<const std::string>(*TargetFeatures) : std::span<const std::string>{};
    }

    bool PreprocessorEnvironment::hasTargetFeatureQuery() const noexcept
    {
        return TargetFeatures != nullptr;
    }

    bool PreprocessorEnvironment::hasOpaqueCustomFunction() const noexcept
    {
        return HasOpaqueCustomFunction;
    }

    std::optional<PreprocessorEnvDigest> PreprocessorEnvironment::computeDigest() const
    {
        INK_RETURN_IF(HasOpaqueCustomFunction, std::nullopt);
        llvm::SHA256 Hasher;
        hashU8(Hasher, static_cast<std::uint8_t>(hasTargetFeatureQuery()));

        std::vector<const std::pair<const std::string, PreprocessorValue>*> SortedValues;
        SortedValues.reserve(Values.size());
        for (const auto& Entry : Values)
        {
            SortedValues.push_back(&Entry);
        }
        std::sort(SortedValues.begin(), SortedValues.end(), [](const auto* Left, const auto* Right)
                  {
                      return Left->first < Right->first;
                  });

        INK_RETURN_IF(!fitsU32(SortedValues.size()) || !fitsU32(targetFeatures().size()), std::nullopt);

        hashU32LE(Hasher, static_cast<std::uint32_t>(SortedValues.size()));
        for (const auto* Entry : SortedValues)
        {
            INK_RETURN_IF(!hashString(Hasher, Entry->first) || !hashPreprocessorValue(Hasher, Entry->second), std::nullopt);
        }

        hashU32LE(Hasher, static_cast<std::uint32_t>(targetFeatures().size()));
        for (const std::string& Feature : targetFeatures())
        {
            INK_RETURN_IF(!hashString(Hasher, Feature), std::nullopt);
        }

        PreprocessorEnvDigest Digest;
        Digest.Sha256 = Hasher.final();
        return Digest;
    }
} // namespace ink::frontend::preprocessor
