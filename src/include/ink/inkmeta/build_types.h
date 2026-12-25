#ifndef INK_INKMETA_BUILD_TYPES_H
#define INK_INKMETA_BUILD_TYPES_H

#include "ink/codegen/codegen_options.h"
#include "ink/sema/emission/program_startup.h"
#include "ink/target/native_provider.h"

#include <array>
#include <cstdint>
#include <string>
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

            bool operator==(const BackendBuildKey& Other) const noexcept = default;
            std::array<std::uint8_t, 32> canonicalDigest() const;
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
        DynamicLibrary = 2,
        DebugInfo = 3,
        LlvmIr = 4,
        HirText = 5,
    };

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
            std::array<std::uint8_t, 32> Sha256{};
            std::uint64_t ByteSize = 0;
            std::vector<CompilerSupportRef> RequiredCompilerSupport;

            bool operator==(const CompanionArtifactDesc& Other) const noexcept = default;
    };

    struct PackageStartupManifest
    {
            std::string PackageName;
            std::string TargetTriple;
            std::vector<sema::ProgramInitHookDesc> InitHooks;
            std::vector<sema::ProgramModuleDynamicInitDesc> ModuleDynamicInits;
            std::vector<sema::ProgramModuleDepDesc> ModuleDependencies;
            std::vector<sema::ProgramInstanceStartupDesc> InstanceStartups;
            std::vector<sema::ProgramStaticExitDesc> StaticExits;

            bool operator==(const PackageStartupManifest& Other) const noexcept = default;
    };
} // namespace ink::inkmeta

#endif
