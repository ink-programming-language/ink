#include "ink/toolchain/driver/driver_options.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/llvm_target/triple.h"

#include <llvm/ADT/SmallVector.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/TargetParser/AArch64TargetParser.h>
#include <llvm/TargetParser/Host.h>
#include <llvm/TargetParser/RISCVISAInfo.h>
#include <llvm/TargetParser/RISCVTargetParser.h>
#include <llvm/TargetParser/X86TargetParser.h>

#include <algorithm>
#include <map>
#include <set>

namespace ink::toolchain::driver
{
    core::Diagnostic targetCapabilityDiagnostic(core::SourceId Source, core::SourceRange Span, std::string_view Triple, std::string_view Description)
    {
        return core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>(Span, std::string(Triple), std::string(Description)).source(Source).build();
    }

    namespace
    {
        using FeatureSet = std::set<std::string>;
        using FeatureRequests = std::map<std::string, bool>;

        bool resolveX86(const std::string& Cpu, bool Is64Bit, const FeatureRequests& Requests, FeatureSet& Defaults, FeatureSet& Enabled)
        {
            INK_RETURN_IF(llvm::X86::parseArchX86(Cpu, Is64Bit) == llvm::X86::CK_None, false);
            llvm::SmallVector<llvm::StringRef> Features;
            llvm::X86::getFeaturesForCPU(Cpu, Features);
            llvm::StringMap<bool> State;
            for (const auto Name : Features)
            {
                Defaults.insert(Name.str());
                State[Name] = true;
            }
            // Disabling a known feature always marks at least that feature and all its dependants.
            for (const auto& [Name, On] : Requests)
            {
                llvm::StringMap<bool> Disabled;
                llvm::X86::updateImpliedFeatures(Name, false, Disabled);
                INK_RETURN_IF(!Disabled.contains(Name) || Name == "64bit", false);
                if (!On)
                {
                    for (const auto& Item : Disabled)
                    {
                        State[Item.getKey()] = false;
                    }
                }
            }
            for (const auto& [Name, On] : Requests)
            {
                if (On)
                {
                    State[Name] = true;
                    llvm::X86::updateImpliedFeatures(Name, true, State);
                }
            }
            for (const auto& Item : State)
            {
                if (Item.getValue())
                {
                    Enabled.insert(Item.getKey().str());
                }
            }
            return true;
        }

        bool resolveArm(std::string& Cpu, const FeatureRequests& Requests, FeatureSet& Defaults, FeatureSet& Enabled)
        {
            const auto Info = llvm::AArch64::parseCpu(Cpu);
            INK_RETURN_IF(!Info, false);
            Cpu = Info->Name.str();
            llvm::AArch64::ExtensionSet State;
            State.addCPUDefaults(*Info);
            const auto Extract = [&](FeatureSet& Result)
            {
                std::vector<llvm::StringRef> Names;
                State.toLLVMFeatureList(Names);
                for (const auto Name : Names)
                {
                    if (Name.starts_with("+"))
                    {
                        Result.insert(Name.drop_front().str());
                    }
                }
            };
            Extract(Defaults);
            for (const bool Enable : {false, true})
            {
                for (const auto& [Name, On] : Requests)
                {
                    if (On != Enable)
                    {
                        continue;
                    }
                    const auto Ext = llvm::AArch64::targetFeatureToExtension("+" + Name);
                    INK_RETURN_IF(!Ext, false);
                    if (On)
                    {
                        State.enable(Ext->ID);
                    }
                    else
                    {
                        State.disable(Ext->ID);
                    }
                }
            }
            Extract(Enabled);
            return true;
        }

        bool resolveRiscV(const std::string& Cpu, bool Is64Bit, const FeatureRequests& Requests, FeatureSet& Defaults, FeatureSet& Enabled)
        {
            INK_RETURN_IF(!llvm::RISCV::parseCPU(Cpu, Is64Bit), false);
            llvm::SmallVector<std::string> Features;
            llvm::RISCV::getFeaturesForCPU(Cpu, Features);
            Defaults.insert(Features.begin(), Features.end());
            const auto Width = static_cast<unsigned>(Is64Bit ? target::PointerWidth::Bits64 : target::PointerWidth::Bits32);
            std::vector<std::string> Directives;
            for (const auto& Name : Defaults)
            {
                // Omit default extensions whose dependency closure conflicts with an explicit disable.
                if (!Requests.empty())
                {
                    auto Closure = llvm::RISCVISAInfo::parseFeatures(Width, {"+" + Name});
                    if (!Closure)
                    {
                        llvm::consumeError(Closure.takeError());
                    }
                    else if (std::ranges::any_of((*Closure)->toFeatures(), [&](const std::string& Feature)
                                                 {
                                                     const auto It = Requests.find(Feature.substr(1));
                                                     return It != Requests.end() && !It->second;
                                                 }))
                    {
                        continue;
                    }
                }
                Directives.push_back("+" + Name);
            }
            for (const auto& [Name, On] : Requests)
            {
                INK_RETURN_IF(!llvm::RISCVISAInfo::isSupportedExtensionFeature(Name), false);
                Directives.push_back((On ? "+" : "-") + Name);
            }
            auto Info = llvm::RISCVISAInfo::parseFeatures(Width, Directives);
            if (!Info)
            {
                llvm::consumeError(Info.takeError());
                return false;
            }
            for (const auto& Feature : (*Info)->toFeatures())
            {
                Enabled.insert(Feature.substr(1));
            }
            return true;
        }

        bool resolveFeatures(const TargetSpecInput& Input, target::TargetArch Arch, target::TargetContextMetadata& Metadata)
        {
            const bool X86 = Arch == target::TargetArch::X86 || Arch == target::TargetArch::X86_64;
            Metadata.Cpu = Input.Cpu.empty() ? std::string(target::defaultCpuForArch(Arch)) : llvm::StringRef(Input.Cpu).lower();
            FeatureRequests Requests;
            for (const auto& List : Input.MachineFeatures)
            {
                llvm::SmallVector<llvm::StringRef> Parts;
                llvm::StringRef(List).split(Parts, ',');
                for (auto Part : Parts)
                {
                    Part = Part.trim();
                    INK_RETURN_IF(Part.size() < 2U || (Part.front() != '+' && Part.front() != '-'), false);
                    std::string Name = Part.drop_front().lower();
                    if (X86 && (Name == "sse4" || Name == "sse4_2"))
                    {
                        Name = "sse4.2";
                    }
                    else if (X86 && Name == "sse4_1")
                    {
                        Name = "sse4.1";
                    }
                    else if (Arch == target::TargetArch::AArch64)
                    {
                        if (auto Ext = llvm::AArch64::parseArchExtension(Name); Ext && !Ext->PosTargetFeature.empty())
                        {
                            Name = Ext->PosTargetFeature.drop_front().str();
                        }
                    }
                    Requests[Name] = Part.front() == '+';
                }
            }

            FeatureSet Defaults;
            FeatureSet Enabled;
            if (X86)
            {
                INK_RETURN_IF(!resolveX86(Metadata.Cpu, Arch == target::TargetArch::X86_64, Requests, Defaults, Enabled), false);
            }
            else if (Arch == target::TargetArch::AArch64)
            {
                INK_RETURN_IF(!resolveArm(Metadata.Cpu, Requests, Defaults, Enabled), false);
            }
            else if (!resolveRiscV(Metadata.Cpu, Arch == target::TargetArch::RiscV64, Requests, Defaults, Enabled))
            {
                return false;
            }
            for (const auto& [Name, On] : Requests)
            {
                INK_RETURN_IF(Enabled.contains(Name) != On, false);
            }

            Metadata.EnabledFeatures.assign(Enabled.begin(), Enabled.end());
            FeatureSet Changed;
            std::ranges::set_symmetric_difference(Enabled, Defaults, std::inserter(Changed, Changed.end()));
            for (const auto& Name : Changed)
            {
                Metadata.MachineFeatures.push_back((Enabled.contains(Name) ? "+" : "-") + Name);
            }
            return true;
        }
    } // namespace

    std::expected<void, core::Diagnostic> ConfigLimitOverrides::set(core::ConfigKind Kind, std::string Value)
    {
        switch (Kind)
        {
#define INK_CONFIG_LIMIT(Group, KindName, EnvironmentName, SnakeKey, CliFlag, TomlKey, Type, DefaultValue, Minimum) \
    case core::ConfigKind::KindName:                                                                                \
        Overrides.KindName = std::move(Value);                                                                      \
        return {};
#include "ink/core/config/config.def"
#undef INK_CONFIG_LIMIT
        default:
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, "config-limit", "unknown configuration limit key"));
        }
    }

    std::expected<void, core::Diagnostic> ConfigLimitOverrides::parseAndAddOverride(std::string_view KeyEqualsValue)
    {
        const std::size_t Eq = KeyEqualsValue.find('=');
        INK_RETURN_UNEXPECTED_IF(Eq == std::string_view::npos || Eq == 0U || Eq + 1U >= KeyEqualsValue.size(), core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, std::string(KeyEqualsValue), "expected KEY=VALUE format"));
        const std::string_view Key = KeyEqualsValue.substr(0U, Eq);
        const std::string Val(KeyEqualsValue.substr(Eq + 1U));

#define INK_CONFIG_LIMIT(Group, Kind, EnvironmentName, SnakeKey, CliFlag, TomlKey, Type, DefaultValue, Minimum)                                                  \
    if (Key == #Kind || Key == EnvironmentName || Key == SnakeKey || Key == CliFlag || (!std::string_view(TomlKey).empty() && Key == std::string_view(TomlKey))) \
    {                                                                                                                                                            \
        Overrides.Kind = Val;                                                                                                                                    \
        return {};                                                                                                                                               \
    }
#include "ink/core/config/config.def"
#undef INK_CONFIG_LIMIT

        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, std::string(Key), "unknown configuration limit key"));
    }

    const core::RequestLimitOverrides& ConfigLimitOverrides::rawOverrides() const noexcept
    {
        return Overrides;
    }

    std::expected<core::ResolvedRequestConfig, core::Diagnostic> ConfigLimitOverrides::resolve(const core::ConfigEnvironmentSnapshot& Env, std::optional<std::string_view> ExplicitInkVersion) const
    {
        return core::resolveRequestConfig(Env, core::RequestLimitOverrides{}, Overrides, {}, ExplicitInkVersion).transform_error(&core::RequestConfigError::toDiagnostic);
    }

    std::string TargetSpecResolver::hostDefaultTriple()
    {
        llvm::Triple Triple(llvm::Triple::normalize(llvm::sys::getDefaultTargetTriple()));
        // LLVM appends the running Darwin kernel version. Installed sysroots must survive OS updates.
        if (Triple.getOS() == llvm::Triple::Darwin)
        {
            Triple.setOSName("darwin");
        }
        return Triple.str();
    }

    std::expected<ResolvedTargetSpec, core::Diagnostic> TargetSpecResolver::resolve(const TargetSpecInput& Input)
    {
        const std::string RawTriple = Input.Triple.empty() ? hostDefaultTriple() : Input.Triple;
        const auto MakeInvalid = [&](std::string Reason)
        {
            return core::makeDiagnostic<core::DiagnosticKind::DriverInvalidTargetSpec>({}, RawTriple, std::move(Reason));
        };
        INK_RETURN_UNEXPECTED_IF(!Input.IsAot, MakeInvalid("non-AOT target backend is not supported"));
        llvm::Triple Triple(llvm::Triple::normalize(RawTriple));
        const auto Arch = llvm_target::archFromTriple(Triple);
        INK_RETURN_UNEXPECTED_IF(Arch == target::TargetArch::Unknown, MakeInvalid("unsupported or unknown target architecture"));
        INK_RETURN_UNEXPECTED_IF(!llvm_target::isSupportedTargetTriple(Triple), MakeInvalid("unsupported target operating system or incompatible object format"));

        const auto OS = llvm_target::osFromTriple(Triple);
        const auto Order = Triple.isLittleEndian() ? target::ByteOrder::LittleEndian : target::ByteOrder::BigEndian;
        const auto TripleEnv = llvm_target::explicitAbiEnvironmentFromTriple(Triple);
        INK_RETURN_UNEXPECTED_IF(TripleEnv.Unsupported, MakeInvalid("unsupported ABI environment in target triple"));
        std::string AbiEnv = llvm::StringRef(Input.AbiEnvironment).lower();
        if (AbiEnv.empty())
        {
            AbiEnv = TripleEnv.Explicit.empty() ? llvm_target::defaultAbiEnvironmentForOS(OS) : TripleEnv.Explicit;
        }
        INK_RETURN_UNEXPECTED_IF(!TripleEnv.Explicit.empty() && AbiEnv != TripleEnv.Explicit, MakeInvalid("conflicting ABI environment '" + Input.AbiEnvironment + "'"));
        INK_RETURN_UNEXPECTED_IF(!llvm_target::isValidAbiEnvironmentForOS(OS, AbiEnv), MakeInvalid("unsupported or conflicting ABI environment"));
        if (TripleEnv.Explicit.empty() && !AbiEnv.empty())
        {
            if (AbiEnv == target::MsvcAbiEnvironment)
            {
                Triple.setEnvironment(llvm::Triple::MSVC);
            }
            else if (AbiEnv == target::GnuAbiEnvironment)
            {
                Triple.setEnvironment(llvm::Triple::GNU);
            }
            else if (AbiEnv == target::MuslAbiEnvironment)
            {
                Triple.setEnvironment(llvm::Triple::Musl);
            }
        }
        std::vector<std::string> ValidatedAbiFlags;
        if (!Input.AbiFlags.empty())
        {
            for (const std::string& RawFlag : Input.AbiFlags)
            {
                const std::string Flag = llvm::StringRef(RawFlag).lower();
                if (target::isSupportedRiscVAbiForArch(Arch, Flag))
                {
                    ValidatedAbiFlags.push_back(Flag);
                }
                else
                {
                    return std::unexpected(MakeInvalid("unsupported ABI override '" + RawFlag + "'"));
                }
            }
        }

        target::TargetContextMetadata Metadata;
        Metadata.AbiEnvironment = std::move(AbiEnv);
        Metadata.AbiFlags = std::move(ValidatedAbiFlags);
        INK_RETURN_UNEXPECTED_IF(!resolveFeatures(Input, Arch, Metadata), MakeInvalid("unknown CPU or invalid target feature combination for '" + Metadata.Cpu + "'"));
        if ((Arch == target::TargetArch::RiscV32 || Arch == target::TargetArch::RiscV64) && !Metadata.AbiFlags.empty())
        {
            const target::RiscVAbiValidation Check = target::validateRiscVAbiFlags(Arch, Metadata.AbiFlags);
            INK_RETURN_UNEXPECTED_IF(Check.Conflicting, MakeInvalid("conflicting RISC-V ABI overrides"));
            if (target::isRiscVHardFloatDoubleAbiName(Check.ExplicitAbi) && !std::ranges::contains(Metadata.EnabledFeatures, "d"))
            {
                return std::unexpected(MakeInvalid("RISC-V hard-float ABI '" + std::string(Check.ExplicitAbi) + "' requires double-precision floating-point extension '+d'"));
            }
        }

        const auto InvalidTargetContext = [&](target::TargetValidationError)
        {
            return MakeInvalid("failed to construct TargetContext from resolved triple");
        };
        ResolvedTargetSpec Spec;
        INK_TRY_ASSIGN(Spec.Target, target::TargetContext::tryCreate(Arch, OS, Order, true, std::move(Metadata)).transform_error(InvalidTargetContext));
        Spec.NormalizedTriple = Triple.str();
        if (OS == target::TargetOS::Windows)
        {
            Spec.ObjectFileExtension = ".obj";
            Spec.ExecutableExtension = ".exe";
            Spec.StaticLibExtension = ".lib";
            Spec.DynamicLibExtension = ".dll";
        }
        else
        {
            Spec.ObjectFileExtension = ".o";
            Spec.StaticLibExtension = ".a";
            Spec.DynamicLibExtension = OS == target::TargetOS::MacOS ? ".dylib" : ".so";
        }
        return Spec;
    }
} // namespace ink::toolchain::driver
