#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/frontend/tokenizer/unicode.h"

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

        constexpr std::array<BuildMode, 2> AllBuildModes = {
            BuildMode::Debug,
            BuildMode::Release,
        };

        std::expected<std::string, PreprocessorKeyError> normalizeIdentifierSegment(std::string_view FullKey, std::string_view Segment, std::string_view Namespace)
        {
            if (Segment.empty())
            {
                return std::unexpected(PreprocessorKeyError{PreprocessorKeyErrorKind::InvalidKey, std::string(Namespace), std::string(FullKey), {}, "empty key segment is not permitted"});
            }
            if (tokenizer::identifierPrefixLength(Segment) != Segment.size())
            {
                return std::unexpected(PreprocessorKeyError{PreprocessorKeyErrorKind::InvalidKey, std::string(Namespace), std::string(FullKey), {}, "key segment must be one complete UTF-8 identifier"});
            }
            std::string Normalized;
            if (!tokenizer::unicode::normalizeNfc(Segment, Normalized))
            {
                return std::unexpected(PreprocessorKeyError{PreprocessorKeyErrorKind::InvalidKey, std::string(Namespace), std::string(FullKey), {}, "failed to normalize key segment to Unicode NFC"});
            }
            const TokenKind Kind = tokenizer::classifyIdentifier(Normalized);
            if (Kind == TokenKind::Underscore)
            {
                return std::unexpected(PreprocessorKeyError{PreprocessorKeyErrorKind::InvalidKey, std::string(Namespace), std::string(FullKey), Normalized, "standalone '_' is not a valid preprocessor key identifier"});
            }
            if (Kind != TokenKind::Identifier)
            {
                return std::unexpected(PreprocessorKeyError{PreprocessorKeyErrorKind::InvalidKey, std::string(Namespace), std::string(FullKey), Normalized, "keyword '" + Normalized + "' is not a valid preprocessor key identifier"});
            }
            return Normalized;
        }

        void hashU8(llvm::SHA256& Hasher, std::uint8_t Value)
        {
            Hasher.update(llvm::ArrayRef<std::uint8_t>(&Value, 1U));
        }

        void hashU32LE(llvm::SHA256& Hasher, std::uint32_t Value)
        {
            const std::array<std::uint8_t, 4> Bytes = {
                static_cast<std::uint8_t>(Value & 0xFFU),
                static_cast<std::uint8_t>((Value >> 8U) & 0xFFU),
                static_cast<std::uint8_t>((Value >> 16U) & 0xFFU),
                static_cast<std::uint8_t>((Value >> 24U) & 0xFFU),
            };
            Hasher.update(llvm::ArrayRef<std::uint8_t>(Bytes.data(), Bytes.size()));
        }

        void hashU64LE(llvm::SHA256& Hasher, std::uint64_t Value)
        {
            const std::array<std::uint8_t, 8> Bytes = {
                static_cast<std::uint8_t>(Value & 0xFFU),
                static_cast<std::uint8_t>((Value >> 8U) & 0xFFU),
                static_cast<std::uint8_t>((Value >> 16U) & 0xFFU),
                static_cast<std::uint8_t>((Value >> 24U) & 0xFFU),
                static_cast<std::uint8_t>((Value >> 32U) & 0xFFU),
                static_cast<std::uint8_t>((Value >> 40U) & 0xFFU),
                static_cast<std::uint8_t>((Value >> 48U) & 0xFFU),
                static_cast<std::uint8_t>((Value >> 56U) & 0xFFU),
            };
            Hasher.update(llvm::ArrayRef<std::uint8_t>(Bytes.data(), Bytes.size()));
        }

        template <typename... Functions>
        struct Overloaded : Functions...
        {
                using Functions::operator()...;
        };

        std::expected<std::string, PreprocessorKeyError> normalizePreprocessorKeyWithNamespace(std::string_view Key, bool AllowDotted, std::string_view Namespace)
        {
            if (Key.empty())
            {
                return std::unexpected(PreprocessorKeyError{PreprocessorKeyErrorKind::InvalidKey, std::string(Namespace), std::string(Key), {}, "preprocessor key must not be empty"});
            }
            if (!AllowDotted)
            {
                return normalizeIdentifierSegment(Key, Key, Namespace);
            }
            std::string Result;
            std::size_t Start = 0;
            while (true)
            {
                const std::size_t Dot = Key.find('.', Start);
                const std::string_view Segment = Dot == std::string_view::npos ? Key.substr(Start) : Key.substr(Start, Dot - Start);
                auto Normalized = normalizeIdentifierSegment(Key, Segment, Namespace);
                if (!Normalized.has_value())
                {
                    return std::unexpected(std::move(Normalized.error()));
                }
                if (!Result.empty())
                {
                    Result.push_back('.');
                }
                Result.append(*Normalized);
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
            if (!fitsU32(Text.size()))
            {
                return false;
            }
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
                Overloaded{
                    [&](bool Flag) -> bool
                    {
                        hashU8(Hasher, 0x01U);
                        hashU8(Hasher, Flag ? 0x01U : 0x00U);
                        return true;
                    },
                    [&](std::int64_t Number) -> bool
                    {
                        hashU8(Hasher, 0x02U);
                        hashU64LE(Hasher, static_cast<std::uint64_t>(Number));
                        return true;
                    },
                    [&](const std::string& Text) -> bool
                    {
                        hashU8(Hasher, 0x03U);
                        return hashString(Hasher, Text);
                    },
                    [&](const core::Version& Ver) -> bool
                    {
                        hashU8(Hasher, 0x04U);
                        hashU32LE(Hasher, Ver.getMajor());
                        hashU32LE(Hasher, Ver.getMinor());
                        hashU32LE(Hasher, Ver.getPatch());
                        return true;
                    },
                    [&](const PreprocessorEnumValue& EnumVal) -> bool
                    {
                        hashU8(Hasher, 0x05U);
                        return hashString(Hasher, EnumVal.TypeName) && hashString(Hasher, EnumVal.MemberName);
                    },
                    [&](const PreprocessorList& Elements) -> bool
                    {
                        if (!fitsU32(Elements.size()))
                        {
                            return false;
                        }
                        hashU8(Hasher, 0x06U);
                        hashU32LE(Hasher, static_cast<std::uint32_t>(Elements.size()));
                        for (const PreprocessorValue& Element : Elements)
                        {
                            if (!hashPreprocessorValue(Hasher, Element))
                            {
                                return false;
                            }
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
            const std::string Namespace = AllowDotted ? "config" : "feature";
            std::unordered_map<std::string, PreprocessorValue> Staged;
            Staged.reserve(Entries.size());
            for (const auto& [RawKey, Input] : Entries)
            {
                auto Canonical = normalizePreprocessorKey(RawKey, AllowDotted);
                if (!Canonical)
                {
                    return std::unexpected(std::move(Canonical.error()));
                }
                auto Value = toPreprocessorValue(Input);
                const auto [It, Inserted] = Staged.try_emplace(Namespace + "." + *Canonical, std::move(Value));
                if (!Inserted && It->second != Value)
                {
                    return std::unexpected(PreprocessorKeyError{PreprocessorKeyErrorKind::ConflictingDuplicate, Namespace, RawKey, *Canonical, "conflicting values for canonical " + Namespace + " key '" + It->first + "'"});
                }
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
        return normalizePreprocessorKeyWithNamespace(Key, AllowDotted, AllowDotted ? "config" : "feature");
    }

    PreprocessorEnvironment::PreprocessorEnvironment()
    {
        registerBuiltinFunction("version", [](std::span<const PreprocessorValue> Arguments) -> PreprocessorCallResult
                                {
                                    if (Arguments.size() != 3U)
                                    {
                                        return {std::nullopt, "version() expects exactly 3 integer arguments"};
                                    }
                                    std::uint32_t Parts[3] = {};
                                    for (std::size_t Index = 0; Index < 3U; ++Index)
                                    {
                                        if (!Arguments[Index].isInt())
                                        {
                                            return {std::nullopt, "version() arguments must be integers"};
                                        }
                                        const std::int64_t Value = std::get<std::int64_t>(Arguments[Index].Storage);
                                        if (Value < 0 || Value > static_cast<std::int64_t>(std::numeric_limits<std::uint32_t>::max()))
                                        {
                                            return {std::nullopt, "version() component out of range"};
                                        }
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
        if (auto Res = Env.defineFeatures(Options.FeatureEntries); !Res)
        {
            return std::unexpected(std::move(Res.error()));
        }
        if (auto Res = Env.defineConfigs(Options.ConfigEntries); !Res)
        {
            return std::unexpected(std::move(Res.error()));
        }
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
        registerBuiltinFunction("target.hasFeature", [Enabled = TargetFeatures](std::span<const PreprocessorValue> Arguments) -> PreprocessorCallResult
                                {
                                    if (Arguments.size() != 1U || !Arguments[0].isString())
                                    {
                                        return {std::nullopt, "target.hasFeature() expects exactly 1 string argument"};
                                    }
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
        auto Canonical = normalizePreprocessorKey(Name, false);
        if (!Canonical)
        {
            return std::unexpected(std::move(Canonical.error()));
        }
        Values.insert_or_assign("feature." + *Canonical, PreprocessorValue(Enabled));
        return {};
    }

    std::expected<void, PreprocessorKeyError> PreprocessorEnvironment::defineConfig(std::string_view Key, PreprocessorConfigValue Value)
    {
        auto Canonical = normalizePreprocessorKey(Key, true);
        if (!Canonical)
        {
            return std::unexpected(std::move(Canonical.error()));
        }
        Values.insert_or_assign("config." + *Canonical, toPreprocessorValue(Value));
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
        if (!Function)
        {
            return false;
        }
        auto Canonical = normalizePreprocessorKeyWithNamespace(Path, true, "function");
        if (!Canonical)
        {
            return false;
        }
        HasOpaqueCustomFunction = true;
        if (*Canonical == "target.hasFeature")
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
        if (HasOpaqueCustomFunction)
        {
            return std::nullopt;
        }
        llvm::SHA256 Hasher;
        hashU8(Hasher, hasTargetFeatureQuery() ? 0x01U : 0x00U);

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

        if (!fitsU32(SortedValues.size()) || !fitsU32(targetFeatures().size()))
        {
            return std::nullopt;
        }

        hashU32LE(Hasher, static_cast<std::uint32_t>(SortedValues.size()));
        for (const auto* Entry : SortedValues)
        {
            if (!hashString(Hasher, Entry->first) || !hashPreprocessorValue(Hasher, Entry->second))
            {
                return std::nullopt;
            }
        }

        hashU32LE(Hasher, static_cast<std::uint32_t>(targetFeatures().size()));
        for (const std::string& Feature : targetFeatures())
        {
            if (!hashString(Hasher, Feature))
            {
                return std::nullopt;
            }
        }

        PreprocessorEnvDigest Digest;
        Digest.Sha256 = Hasher.final();
        return Digest;
    }
} // namespace ink::frontend::preprocessor
