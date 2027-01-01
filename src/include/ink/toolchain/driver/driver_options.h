#ifndef INK_TOOLCHAIN_DRIVER_DRIVER_OPTIONS_H
#define INK_TOOLCHAIN_DRIVER_DRIVER_OPTIONS_H

#include "ink/codegen/codegen_options.h"
#include "ink/core/config/request_config.h"
#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/support/generation_lease.h"
#include "ink/core/support/native_path.h"
#include "ink/core/syntax/syntax_kinds.h"
#include "ink/target/target_context.h"
#include "ink/toolchain/cli/option_parser.h"
#include "ink/toolchain/cli/response_file.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace ink::toolchain::driver
{
    enum class DriverBootstrapMode : std::uint8_t
    {
        Normal = 0,
        NoCore = 1,
        BuildingBuiltin = 2,
        BuildingCore = 3,
    };

    std::optional<DriverBootstrapMode> parseBootstrapMode(std::string_view Text) noexcept;
    std::optional<DriverBootstrapMode> parseAnyBootstrapMode(std::string_view Text) noexcept;
    std::string_view bootstrapModeName(DriverBootstrapMode Mode) noexcept;

    using DriverBuildMode = core::BuildMode;

    std::optional<DriverBuildMode> parseDriverBuildMode(std::string_view Text) noexcept;
    std::string_view driverBuildModeName(DriverBuildMode Mode) noexcept;

    enum class CrateType : std::uint8_t
    {
        Bin = 0,
        Lib = 1,
        StaticLib = 2,
        Dylib = 3,
        Obj = 4,
    };

    enum class EmitKind : std::uint8_t
    {
        Tokens = 0,
        Preproc = 1,
        Ast = 2,
        ExpandedAst = 3,
        Hir = 4,
        DepInfo = 5,
        LlvmIr = 6,
        LlvmBc = 7,
        Asm = 8,
        Obj = 9,
        InkMeta = 10,
        Link = 11,
    };

    struct CrateDescriptor
    {
            CrateType Kind;
            std::string_view Name;
            bool Supported;
            std::span<const EmitKind> DefaultOutputs;
    };

    std::span<const CrateDescriptor> crateDescriptors() noexcept;
    bool supportsCrateType(CrateType Kind) noexcept;
    std::optional<CrateType> parseCrateType(std::string_view Text) noexcept;
    std::string_view crateTypeName(CrateType Kind) noexcept;
    std::optional<EmitKind> parseEmitKind(std::string_view Text) noexcept;
    std::string_view emitKindName(EmitKind Kind) noexcept;

    enum class EmitStage : std::uint8_t
    {
        Tokenize,
        Preprocess,
        Parse,
        Sema,
        Backend,
        Link,
        Unsupported,
    };

    enum class EmitScope : std::uint8_t
    {
        File,
        Package,
    };

    struct EmitDescriptor
    {
            EmitKind Kind;
            std::string_view Name;
            EmitStage Stage;
            EmitScope Scope;
            // Within one stage the highest priority takes the explicit -o path.
            std::uint8_t PrimaryPriority;
            std::string_view Extension;
    };

    std::span<const EmitDescriptor> emitDescriptors() noexcept;
    const EmitDescriptor* describeEmit(EmitKind Kind) noexcept;
    using core::pathFromUtf8;
    std::string pathToUtf8(const std::filesystem::path& Path);

    class ConfigLimitOverrides final
    {
        public:
            std::expected<void, core::Diagnostic> set(core::ConfigKind Kind, std::string Value);
            std::expected<void, core::Diagnostic> parseAndAddOverride(std::string_view KeyEqualsValue);
            const core::RequestLimitOverrides& rawOverrides() const noexcept;
            std::expected<core::ResolvedRequestConfig, core::Diagnostic> resolve(const core::ConfigEnvironmentSnapshot& Env, std::optional<std::string_view> ExplicitInkVersion = std::nullopt) const;

        private:
            core::RequestLimitOverrides Overrides;
    };

    struct TargetSpecInput
    {
            std::string Triple;
            std::string AbiEnvironment;
            std::vector<std::string> AbiFlags;
            std::string Cpu;
            std::vector<std::string> MachineFeatures;
            bool IsAot = true;
    };

    struct ConfigOverrideValue
    {
            std::string Key;
            std::variant<bool, std::int64_t, std::string> Value;
    };

    std::expected<ConfigOverrideValue, core::Diagnostic> parseConfigOverride(std::string_view Raw);

    void registerTargetSpecOptions(cli::OptionParser& Parser, TargetSpecInput& Target, bool IncludeCpuAndFeatures = true);

    struct CodegenOptionTargets
    {
            codegen::CodeGenOptLevel* OptLevel = nullptr;
            codegen::DebugInfoLevel* DebugInfo = nullptr;
            codegen::RelocModelKind* RelocModel = nullptr;
            codegen::CodeModelKind* CodeModel = nullptr;
            bool SupportShortDebugFlag = false;
    };

    struct OptionalCodegenOptionTargets
    {
            std::optional<codegen::CodeGenOptLevel>* OptLevel = nullptr;
            std::optional<codegen::DebugInfoLevel>* DebugInfo = nullptr;
            std::optional<codegen::RelocModelKind>* RelocModel = nullptr;
            std::optional<codegen::CodeModelKind>* CodeModel = nullptr;
            bool SupportShortDebugFlag = false;
    };

    void registerCodegenOptions(cli::OptionParser& Parser, CodegenOptionTargets Targets);
    void registerCodegenOptions(cli::OptionParser& Parser, OptionalCodegenOptionTargets Targets);

    struct ResolvedTargetSpec
    {
            std::string NormalizedTriple;
            target::TargetContext Target = target::TargetContext::native();
            std::string ObjectFileExtension;
            std::string ExecutableExtension;
            std::string StaticLibExtension;
            std::string DynamicLibExtension;
    };

    core::Diagnostic targetCapabilityDiagnostic(core::SourceId Source, core::SourceRange Span, std::string_view Triple, std::string_view Description);

    class TargetSpecResolver final
    {
        public:
            static std::expected<ResolvedTargetSpec, core::Diagnostic> resolve(const TargetSpecInput& Input);
            static std::string hostDefaultTriple();
    };

    std::optional<std::string> readSysrootEnvironment();

    struct SysrootLocateOptions
    {
            std::optional<std::filesystem::path> ExplicitSysroot;
            std::optional<std::string> EnvInkSysroot;
            std::optional<std::filesystem::path> ExecutablePath;
            std::string NormalizedTriple;
            bool RequireTargetLibDir = false;
            std::optional<DriverBootstrapMode> BootstrapMode;
            bool HasExplicitBuiltin = false;
            bool HasExplicitCore = false;
            bool RequireRuntimeLib = false;
    };

    struct ResolvedSysroot
    {
            std::filesystem::path RootDir;
            std::filesystem::path TargetLibDir;
            bool Exists = false;
            std::optional<std::filesystem::path> BuiltinInkMetaPath;
            std::optional<std::filesystem::path> CoreInkMetaPath;
            std::optional<std::filesystem::path> RuntimeStaticLibPath;
            std::vector<std::pair<std::string, std::filesystem::path>> StdPackages;
            std::vector<std::pair<std::string, std::filesystem::path>> CompilerSupportLibs;
            std::shared_ptr<const core::SysrootGenerationLease> Generation;

            std::optional<std::filesystem::path> findSupportLib(std::string_view Kind) const
            {
                for (const auto& [LibKind, Path] : CompilerSupportLibs)
                {
                    if (LibKind == Kind)
                    {
                        return Path;
                    }
                }
                return std::nullopt;
            }
    };

    class SysrootLocator final
    {
        public:
            static std::expected<ResolvedSysroot, core::Diagnostic> locate(const SysrootLocateOptions& Options);
    };

    using cli::ResponseFileExpander;
} // namespace ink::toolchain::driver

#endif
