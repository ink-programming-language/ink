#ifndef INK_INKMETA_BUILD_TYPES_H
#define INK_INKMETA_BUILD_TYPES_H

#include "ink/codegen/codegen_options.h"
#include "ink/core/support/program_startup.h"
#include "ink/core/support/sha256.h"
#include "ink/target/native_provider.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ink::inkmeta
{
    struct NativeProviderBinding
    {
            std::string SymbolName;
            target::NativeProviderKind ProviderKind = target::NativeProviderKind::Static;
            std::string LibraryName;

            bool operator==(const NativeProviderBinding& Other) const noexcept = default;
    };

    struct BackendBuildKey
    {
            std::string CompilerVersion;
            std::string LlvmVersion;
            std::string TargetTriple;
            std::string Cpu;
            std::vector<std::string> MachineFeatures;
            codegen::CodeGenOptLevel OptLevel = codegen::CodeGenOptLevel::O0;
            codegen::RelocModelKind RelocModel = codegen::RelocModelKind::Default;
            codegen::CodeModelKind CodeModel = codegen::CodeModelKind::Default;
            codegen::DebugInfoLevel DebugInfo = codegen::DebugInfoLevel::None;
            bool DisableFmaContraction = true;
            std::vector<NativeProviderBinding> NativeProviders;

            bool operator==(const BackendBuildKey& Other) const;
            core::Sha256Digest canonicalDigest() const;
            std::string canonicalDigestHex() const;
    };

    enum class CompilerSupportAbi : std::uint8_t
    {
        C = 0,
        TargetRuntime = 1,
    };

    struct CompilerSupportRef
    {
            std::string HelperName;
            std::string LibraryName;
            CompilerSupportAbi RequiredAbi = CompilerSupportAbi::C;
            std::vector<std::uint8_t> PhysicalContract;

            bool operator==(const CompilerSupportRef& Other) const noexcept = default;
    };

    enum class CompanionArtifactKind : std::uint8_t
    {
        ObjectFile = 0,
        StaticArchive = 1,
        StaticLibrary = StaticArchive,
        DynamicLibrary = 2,
        DebugInfo = 3,
        LlvmIr = 4,
        HirText = 5,
    };

    constexpr std::string_view companionArtifactKindName(CompanionArtifactKind Kind) noexcept
    {
        switch (Kind)
        {
        case CompanionArtifactKind::ObjectFile:
            return "ObjectFile";
        case CompanionArtifactKind::StaticArchive:
            return "StaticArchive";
        case CompanionArtifactKind::DynamicLibrary:
            return "DynamicLibrary";
        case CompanionArtifactKind::DebugInfo:
            return "DebugInfo";
        case CompanionArtifactKind::LlvmIr:
            return "LlvmIr";
        case CompanionArtifactKind::HirText:
            return "HirText";
        }
        return "ObjectFile";
    }

    constexpr std::optional<CompanionArtifactKind> parseCompanionArtifactKind(std::string_view Name) noexcept
    {
        if (Name == "ObjectFile")
        {
            return CompanionArtifactKind::ObjectFile;
        }
        if (Name == "StaticArchive" || Name == "StaticLibrary")
        {
            return CompanionArtifactKind::StaticArchive;
        }
        if (Name == "DynamicLibrary")
        {
            return CompanionArtifactKind::DynamicLibrary;
        }
        if (Name == "DebugInfo")
        {
            return CompanionArtifactKind::DebugInfo;
        }
        if (Name == "LlvmIr")
        {
            return CompanionArtifactKind::LlvmIr;
        }
        if (Name == "HirText")
        {
            return CompanionArtifactKind::HirText;
        }
        return std::nullopt;
    }

    constexpr std::string_view nativeProviderKindWireName(target::NativeProviderKind Kind) noexcept
    {
        return Kind == target::NativeProviderKind::Dylib ? "Dylib" : "Static";
    }

    constexpr std::optional<target::NativeProviderKind> parseNativeProviderKindWire(std::string_view Name) noexcept
    {
        if (Name == "Static" || Name == "static")
        {
            return target::NativeProviderKind::Static;
        }
        if (Name == "Dylib" || Name == "dylib")
        {
            return target::NativeProviderKind::Dylib;
        }
        return std::nullopt;
    }

    constexpr bool isKnownBootstrapModeWireName(std::string_view Name) noexcept
    {
        return Name == "Normal" || Name == "NoCore" || Name == "BuildingBuiltin" || Name == "BuildingCore" || Name == "BuildingStdConcurrency";
    }

    struct EntityRef
    {
            std::string ModulePath;
            std::vector<std::uint8_t> StableDeclKey;
            std::vector<std::uint8_t> InstanceKey;

            bool operator==(const EntityRef& Other) const noexcept = default;
    };

    struct CompanionArtifactDesc
    {
            CompanionArtifactKind Kind = CompanionArtifactKind::ObjectFile;
            std::string RelativePath;
            core::Sha256Digest Sha256{};
            std::uint64_t ByteSize = 0;
            std::vector<std::string> RequiredMachineFeatures;
            std::string RelocModel;
            std::vector<CompilerSupportRef> RequiredCompilerSupport;
            std::vector<NativeProviderBinding> NativeImports;

            bool operator==(const CompanionArtifactDesc& Other) const noexcept = default;
    };

    struct PackageResourceRootMap
    {
            std::unordered_map<std::string, std::string> PackageNameToDirectory;
    };

    struct PackageStartupManifest
    {
            std::string PackageName;
            std::string TargetTriple;
            std::vector<core::ProgramInitHookDesc> InitHooks;
            std::vector<core::ProgramModuleDynamicInitDesc> ModuleDynamicInits;
            std::vector<core::ProgramModuleDepDesc> ModuleDependencies;
            std::vector<core::ProgramInstanceStartupDesc> InstanceStartups;
            std::vector<core::ProgramStaticExitDesc> StaticExits;

            bool operator==(const PackageStartupManifest& Other) const noexcept = default;
    };
} // namespace ink::inkmeta

#endif
