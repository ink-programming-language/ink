#include "ink/toolchain/driver/driver_options.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/llvm_target/triple.h"

#include <llvm/ADT/SmallVector.h>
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
    namespace
    {
        std::string toLowerAscii(std::string_view Text)
        {
            std::string Out;
            Out.reserve(Text.size());
            for (const char Ch : Text)
            {
                if (Ch >= 'A' && Ch <= 'Z')
                {
                    Out.push_back(static_cast<char>(Ch - 'A' + 'a'));
                }
                else
                {
                    Out.push_back(Ch);
                }
            }
            return Out;
        }

        std::string defaultCpuForArch(target::TargetArch Arch)
        {
            switch (Arch)
            {
            case target::TargetArch::X86_64:
                return "x86-64";
            case target::TargetArch::X86:
                return "pentium4";
            case target::TargetArch::AArch64:
                return "generic";
            case target::TargetArch::RiscV64:
                return "generic-rv64";
            case target::TargetArch::RiscV32:
                return "generic-rv32";
            case target::TargetArch::Unknown:
                return {};
            }
            return {};
        }

        using FeatureSet = std::set<std::string>;
        using FeatureRequests = std::map<std::string, bool>;

        bool resolveX86(const std::string& Cpu, bool Is64Bit, const FeatureRequests& Requests, FeatureSet& Defaults, FeatureSet& Enabled)
        {
            if (llvm::X86::parseArchX86(Cpu, Is64Bit) == llvm::X86::CK_None)
            {
                return false;
            }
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
                if (!Disabled.contains(Name) || Name == "64bit")
                {
                    return false;
                }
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
            if (!Info)
            {
                return false;
            }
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
                    if (!Ext)
                    {
                        return false;
                    }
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
            if (!llvm::RISCV::parseCPU(Cpu, Is64Bit))
            {
                return false;
            }
            llvm::SmallVector<std::string> Features;
            llvm::RISCV::getFeaturesForCPU(Cpu, Features);
            Defaults.insert(Features.begin(), Features.end());
            const unsigned Width = Is64Bit ? 64U : 32U;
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
                if (!llvm::RISCVISAInfo::isSupportedExtensionFeature(Name))
                {
                    return false;
                }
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
            Metadata.Cpu = Input.Cpu.empty() ? defaultCpuForArch(Arch) : toLowerAscii(Input.Cpu);
            FeatureRequests Requests;
            for (const auto& List : Input.MachineFeatures)
            {
                llvm::SmallVector<llvm::StringRef> Parts;
                llvm::StringRef(List).split(Parts, ',');
                for (auto Part : Parts)
                {
                    Part = Part.trim();
                    if (Part.size() < 2U || (Part.front() != '+' && Part.front() != '-'))
                    {
                        return false;
                    }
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
                if (!resolveX86(Metadata.Cpu, Arch == target::TargetArch::X86_64, Requests, Defaults, Enabled))
                {
                    return false;
                }
            }
            else if (Arch == target::TargetArch::AArch64)
            {
                if (!resolveArm(Metadata.Cpu, Requests, Defaults, Enabled))
                {
                    return false;
                }
            }
            else if (!resolveRiscV(Metadata.Cpu, Arch == target::TargetArch::RiscV64, Requests, Defaults, Enabled))
            {
                return false;
            }
            for (const auto& [Name, On] : Requests)
            {
                if (Enabled.contains(Name) != On)
                {
                    return false;
                }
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

    std::expected<void, core::Diagnostic> ConfigLimitOverrides::parseAndAddOverride(std::string_view KeyEqualsValue)
    {
        const std::size_t Eq = KeyEqualsValue.find('=');
        if (Eq == std::string_view::npos || Eq == 0U || Eq + 1U >= KeyEqualsValue.size())
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::DriverInvalidConfigOverride>({}, std::string(KeyEqualsValue), "expected KEY=VALUE format").build());
        }
        const std::string_view Key = KeyEqualsValue.substr(0U, Eq);
        const std::string Val(KeyEqualsValue.substr(Eq + 1U));

#define INK_CONFIG_LIMIT(Group, Kind, EnvironmentName, Type, DefaultValue, Minimum) \
    if (Key == #Kind || Key == EnvironmentName)                                     \
    {                                                                               \
        Overrides.Kind = Val;                                                       \
        return {};                                                                  \
    }
#include "ink/core/config/config.def"
#undef INK_CONFIG_LIMIT

        return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::DriverInvalidConfigOverride>({}, std::string(Key), "unknown configuration limit key").build());
    }

    const core::RequestLimitOverrides& ConfigLimitOverrides::rawOverrides() const noexcept
    {
        return Overrides;
    }

    std::expected<core::ResolvedRequestConfig, core::Diagnostic> ConfigLimitOverrides::resolve(const core::ConfigEnvironmentSnapshot& Env, std::optional<std::string_view> ExplicitInkVersion) const
    {
        const auto Result = core::resolveRequestConfig(Env, core::RequestLimitOverrides{}, Overrides, {}, ExplicitInkVersion);
        if (!Result.has_value())
        {
            return std::unexpected(Result.error().toDiagnostic());
        }
        return *Result;
    }

    std::string TargetSpecResolver::hostDefaultTriple()
    {
        return llvm::Triple::normalize(llvm::sys::getDefaultTargetTriple());
    }

    std::expected<ResolvedTargetSpec, core::Diagnostic> TargetSpecResolver::resolve(const TargetSpecInput& Input)
    {
        const std::string RawTriple = Input.Triple.empty() ? hostDefaultTriple() : Input.Triple;
        const std::string NormalizedStr = llvm::Triple::normalize(RawTriple);
        if (!Input.IsAot)
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::DriverInvalidTargetSpec>({}, RawTriple, "non-AOT target backend is not supported").build());
        }

        llvm::Triple Triple(NormalizedStr);

        const target::TargetArch Arch = llvm_target::archFromTriple(Triple);
        if (Arch == target::TargetArch::Unknown)
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::DriverInvalidTargetSpec>({}, RawTriple, "unsupported or unknown target architecture").build());
        }

        const target::TargetOS OS = llvm_target::osFromTriple(Triple);
        const bool IsRiscV = Arch == target::TargetArch::RiscV32 || Arch == target::TargetArch::RiscV64;
        const bool DesktopOnly = OS == target::TargetOS::Windows || OS == target::TargetOS::MacOS;
        if (OS == target::TargetOS::Unknown || (DesktopOnly && (IsRiscV || !Triple.isLittleEndian())) || (OS == target::TargetOS::None && !Triple.getOSName().empty() && Triple.getOSName() != "unknown" && Triple.getOSName() != "none"))
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::DriverInvalidTargetSpec>({}, RawTriple, "unsupported or unknown target operating system").build());
        }

        const target::ByteOrder Order = Triple.isLittleEndian() ? target::ByteOrder::LittleEndian : target::ByteOrder::BigEndian;

        const llvm_target::TripleAbiEnvironment TripleEnv = llvm_target::explicitAbiEnvironmentFromTriple(Triple);
        if (TripleEnv.Unsupported)
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::DriverInvalidTargetSpec>({}, RawTriple, "unsupported ABI environment in target triple").build());
        }
        std::string AbiEnv;
        if (!Input.AbiEnvironment.empty())
        {
            const std::string RequestedEnv = toLowerAscii(Input.AbiEnvironment);
            if (!TripleEnv.Explicit.empty() && RequestedEnv != TripleEnv.Explicit)
            {
                return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::DriverInvalidTargetSpec>({}, RawTriple, "conflicting ABI environment '" + Input.AbiEnvironment + "'").build());
            }
            AbiEnv = RequestedEnv;
            if (TripleEnv.Explicit.empty())
            {
                if (AbiEnv == "msvc")
                {
                    Triple.setEnvironment(llvm::Triple::MSVC);
                }
                else if (AbiEnv == "gnu")
                {
                    Triple.setEnvironment(llvm::Triple::GNU);
                }
                else if (AbiEnv == "musl")
                {
                    Triple.setEnvironment(llvm::Triple::Musl);
                }
            }
        }
        else if (!TripleEnv.Explicit.empty())
        {
            AbiEnv = std::string(TripleEnv.Explicit);
        }
        else
        {
            AbiEnv = std::string(llvm_target::defaultAbiEnvironmentForOS(OS));
        }
        if (!llvm_target::isValidAbiEnvironmentForOS(OS, AbiEnv))
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::DriverInvalidTargetSpec>({}, RawTriple, "unsupported or conflicting ABI environment").build());
        }
        if (!Input.AbiFlags.empty())
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::DriverInvalidTargetSpec>({}, RawTriple, "unsupported ABI override '" + Input.AbiFlags.front() + "'").build());
        }
        target::TargetContextMetadata Metadata;
        Metadata.AbiEnvironment = AbiEnv;
        if (!resolveFeatures(Input, Arch, Metadata))
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::DriverInvalidTargetSpec>({}, RawTriple, "unknown CPU or invalid target feature combination for '" + Metadata.Cpu + "'").build());
        }

        const auto BuiltTarget = target::TargetContext::tryCreate(Arch, OS, Order, true, std::move(Metadata));
        if (!BuiltTarget.has_value())
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::DriverInvalidTargetSpec>({}, RawTriple, "failed to construct TargetContext from resolved triple").build());
        }

        ResolvedTargetSpec Spec;
        Spec.NormalizedTriple = Triple.str();
        Spec.Target = *BuiltTarget;
        if (OS == target::TargetOS::Windows)
        {
            Spec.ObjectFileExtension = ".obj";
            Spec.ExecutableExtension = ".exe";
            Spec.StaticLibExtension = ".lib";
            Spec.DynamicLibExtension = ".dll";
        }
        else if (OS == target::TargetOS::MacOS)
        {
            Spec.ObjectFileExtension = ".o";
            Spec.ExecutableExtension = "";
            Spec.StaticLibExtension = ".a";
            Spec.DynamicLibExtension = ".dylib";
        }
        else
        {
            Spec.ObjectFileExtension = ".o";
            Spec.ExecutableExtension = "";
            Spec.StaticLibExtension = ".a";
            Spec.DynamicLibExtension = ".so";
        }
        return Spec;
    }
} // namespace ink::toolchain::driver
