#include "ink/toolchain/driver/driver_options.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/enum_codec.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"

#include <algorithm>
#include <charconv>
#include <iterator>

namespace ink::toolchain::driver
{
    namespace
    {
        constexpr core::EnumEntry<DriverBootstrapMode> BootstrapCliModes[] = {
            {DriverBootstrapMode::BuildingBuiltin, "builtin"},
            {DriverBootstrapMode::BuildingCore, "core"},
        };

        constexpr core::EnumEntry<DriverBootstrapMode> BootstrapModeNames[] = {
            {DriverBootstrapMode::Normal, "normal"},
            {DriverBootstrapMode::NoCore, "no-core"},
            {DriverBootstrapMode::BuildingBuiltin, "builtin"},
            {DriverBootstrapMode::BuildingCore, "core"},
        };

        constexpr EmitKind LinkOutputs[] = {EmitKind::Link};
        constexpr EmitKind LibraryOutputs[] = {EmitKind::Obj, EmitKind::InkMeta};
        constexpr EmitKind ObjectOutputs[] = {EmitKind::Obj};

        constexpr CrateDescriptor Crates[] = {
            {CrateType::Bin, "bin", true, LinkOutputs},
            {CrateType::Lib, "lib", true, LibraryOutputs},
            {CrateType::StaticLib, "staticlib", true, LinkOutputs},
            {CrateType::Dylib, "dylib", true, LinkOutputs},
            {CrateType::Obj, "obj", true, ObjectOutputs},
        };

        constexpr EmitDescriptor Outputs[] = {
            {EmitKind::Tokens, "tokens", EmitStage::Tokenize, EmitScope::File, 0, ".tokens"},
            {EmitKind::Preproc, "preproc", EmitStage::Preprocess, EmitScope::File, 0, ".preproc"},
            {EmitKind::Ast, "ast", EmitStage::Parse, EmitScope::File, 0, ".ast"},
            {EmitKind::ExpandedAst, "expanded-ast", EmitStage::Sema, EmitScope::Package, 0, ".expanded.ast"},
            {EmitKind::Hir, "hir", EmitStage::Sema, EmitScope::Package, 1, ".hir"},
            {EmitKind::DepInfo, "dep-info", EmitStage::Sema, EmitScope::Package, 2, ".d"},
            {EmitKind::LlvmIr, "llvm-ir", EmitStage::Backend, EmitScope::Package, 0, ".ll"},
            {EmitKind::LlvmBc, "llvm-bc", EmitStage::Backend, EmitScope::Package, 1, ".bc"},
            {EmitKind::Asm, "asm", EmitStage::Backend, EmitScope::Package, 2, ".s"},
            {EmitKind::Obj, "obj", EmitStage::Backend, EmitScope::Package, 3, {}},
            {EmitKind::InkMeta, "inkmeta", EmitStage::Backend, EmitScope::Package, 4, ".inkmeta"},
            {EmitKind::Link, "link", EmitStage::Link, EmitScope::Package, 5, {}},
        };

        static_assert(core::hasUniqueEnumNames(BootstrapCliModes));
        static_assert(core::hasUniqueEnumNames(BootstrapModeNames));
        static_assert(core::hasUniqueEnumNames(Crates, &CrateDescriptor::Name));
        static_assert(core::hasUniqueEnumNames(Outputs, &EmitDescriptor::Name));
    } // namespace

    std::optional<DriverBootstrapMode> parseBootstrapMode(std::string_view Text) noexcept
    {
        return core::parseEnumFromTable(BootstrapCliModes, Text);
    }

    std::optional<DriverBootstrapMode> parseAnyBootstrapMode(std::string_view Text) noexcept
    {
        return core::parseEnumFromTable(BootstrapModeNames, Text);
    }

    std::string_view bootstrapModeName(DriverBootstrapMode Mode) noexcept
    {
        return core::lookupEnumName(BootstrapModeNames, Mode, "unknown");
    }

    std::optional<DriverBuildMode> parseDriverBuildMode(std::string_view Text) noexcept
    {
        return core::parseBuildMode(Text);
    }

    std::string_view driverBuildModeName(DriverBuildMode Mode) noexcept
    {
        return core::buildModeCliName(Mode);
    }

    std::span<const CrateDescriptor> crateDescriptors() noexcept
    {
        return Crates;
    }

    bool supportsCrateType(CrateType Kind) noexcept
    {
        const auto* Crate = core::findEnumEntry(Crates, Kind, &CrateDescriptor::Kind);
        return Crate && Crate->Supported;
    }

    std::optional<CrateType> parseCrateType(std::string_view Text) noexcept
    {
        return core::parseEnumFromTable(Crates, Text, &CrateDescriptor::Kind, &CrateDescriptor::Name);
    }

    std::string_view crateTypeName(CrateType Kind) noexcept
    {
        return core::lookupEnumName(Crates, Kind, "unknown", &CrateDescriptor::Kind, &CrateDescriptor::Name);
    }

    std::span<const EmitDescriptor> emitDescriptors() noexcept
    {
        return Outputs;
    }

    const EmitDescriptor* describeEmit(EmitKind Kind) noexcept
    {
        return core::findEnumEntry(Outputs, Kind, &EmitDescriptor::Kind);
    }

    std::optional<EmitKind> parseEmitKind(std::string_view Text) noexcept
    {
        return core::parseEnumFromTable(Outputs, Text, &EmitDescriptor::Kind, &EmitDescriptor::Name);
    }

    std::string_view emitKindName(EmitKind Kind) noexcept
    {
        return core::lookupEnumName(Outputs, Kind, "unknown", &EmitDescriptor::Kind, &EmitDescriptor::Name);
    }

    std::string pathToUtf8(const std::filesystem::path& Path)
    {
        return core::pathToUtf8(Path).value_or("<invalid path>");
    }

    std::expected<ConfigOverrideValue, core::Diagnostic> parseConfigOverride(std::string_view Raw)
    {
        const std::size_t Eq = Raw.find('=');
        INK_RETURN_UNEXPECTED_IF(Eq == std::string_view::npos || Eq == 0U, core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, "--config", "expected PATH=[bool:|int:|str:]VALUE"));
        const std::string_view Key = Raw.substr(0U, Eq);
        const std::string_view ValText = Raw.substr(Eq + 1U);
        ConfigOverrideValue Entry;
        Entry.Key = std::string(Key);
        if (ValText.starts_with("bool:"))
        {
            const std::string_view BoolPart = ValText.substr(5U);
            INK_RETURN_UNEXPECTED_IF(BoolPart != "true" && BoolPart != "false", core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, "--config", "invalid bool value '" + std::string(BoolPart) + "'"));
            Entry.Value = (BoolPart == "true");
        }
        else if (ValText.starts_with("int:"))
        {
            const std::string_view IntPart = ValText.substr(4U);
            std::int64_t Parsed = 0;
            const auto [Ptr, Ec] = std::from_chars(IntPart.data(), IntPart.data() + IntPart.size(), Parsed);
            INK_RETURN_UNEXPECTED_IF(Ec != std::errc{} || Ptr != IntPart.data() + IntPart.size() || IntPart.empty(), core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, "--config", "invalid int value '" + std::string(IntPart) + "'"));
            Entry.Value = Parsed;
        }
        else if (ValText.starts_with("str:"))
        {
            Entry.Value = std::string(ValText.substr(4U));
        }
        else if (ValText == "true" || ValText == "false")
        {
            Entry.Value = (ValText == "true");
        }
        else
        {
            std::int64_t Parsed = 0;
            const auto [Ptr, Ec] = std::from_chars(ValText.data(), ValText.data() + ValText.size(), Parsed);
            if (Ec == std::errc{} && Ptr == ValText.data() + ValText.size() && !ValText.empty())
            {
                Entry.Value = Parsed;
            }
            else
            {
                Entry.Value = std::string(ValText);
            }
        }
        return Entry;
    }

    void registerTargetSpecOptions(cli::OptionParser& Parser, TargetSpecInput& Target, bool IncludeCpuAndFeatures)
    {
        Parser.string("--target", "<TRIPLE>", Target.Triple, "Target triple");
        Parser.string("--abi-env", "<ENV>", Target.AbiEnvironment, "Target ABI environment");
        Parser.repeatableString("--abi-flag", "<FLAG>", Target.AbiFlags, "Target ABI flag");
        if (IncludeCpuAndFeatures)
        {
            Parser.string("--target-cpu,--cpu", "<CPU>", Target.Cpu, "Target CPU name");
            Parser.commaList("--target-feature", "<FEATURE>", Target.MachineFeatures, "Target machine features", true);
        }
    }

    namespace
    {
        template <typename TargetsT>
        void registerCodegenOptionsImpl(cli::OptionParser& Parser, TargetsT Targets)
        {
            if (Targets.OptLevel != nullptr)
            {
                Parser.value("-O,--opt-level", "<LEVEL>", [Out = Targets.OptLevel](std::string_view Value) -> std::expected<void, core::Diagnostic>
                             {
                                 const std::string Spelling = Value.starts_with('O') ? std::string(Value) : ("O" + std::string(Value));
                                 const auto Parsed = codegen::parseCodeGenOptLevel(Spelling);
                                 if (!Parsed)
                                 {
                                     return std::unexpected(cli::invalidOption("-O", "invalid optimization level '" + std::string(Value) + "'"));
                                 }
                                 *Out = *Parsed;
                                 return {};
                             },
                             "Optimization level (0, 1, 2, 3, s, z)", true);
            }
            if (Targets.DebugInfo != nullptr)
            {
                if (Targets.SupportShortDebugFlag)
                {
                    Parser.flag("-g", [Out = Targets.DebugInfo]() -> std::expected<void, core::Diagnostic>
                                {
                                    *Out = codegen::DebugInfoLevel::Full;
                                    return {};
                                },
                                "Emit full debug info");
                }
                Parser.value("--debug-info", "<none|line-tables|full>", [Out = Targets.DebugInfo](std::string_view Value) -> std::expected<void, core::Diagnostic>
                             {
                                 const auto Parsed = codegen::parseDebugInfoLevel(Value);
                                 if (!Parsed)
                                 {
                                     return std::unexpected(cli::invalidOption("--debug-info", "expected none, line-tables, or full"));
                                 }
                                 *Out = *Parsed;
                                 return {};
                             },
                             "Debug info level");
            }
            if (Targets.RelocModel != nullptr)
            {
                Parser.value("--reloc-model", "<default|static|pic>", [Out = Targets.RelocModel](std::string_view Value) -> std::expected<void, core::Diagnostic>
                             {
                                 const auto Parsed = codegen::parseRelocModelKind(Value);
                                 if (!Parsed)
                                 {
                                     return std::unexpected(cli::invalidOption("--reloc-model", "invalid reloc model '" + std::string(Value) + "'"));
                                 }
                                 *Out = *Parsed;
                                 return {};
                             },
                             "Relocation model");
            }
            if (Targets.CodeModel != nullptr)
            {
                Parser.value("--code-model", "<MODEL>", [Out = Targets.CodeModel](std::string_view Value) -> std::expected<void, core::Diagnostic>
                             {
                                 const auto Parsed = codegen::parseCodeModelKind(Value);
                                 if (!Parsed)
                                 {
                                     return std::unexpected(cli::invalidOption("--code-model", "invalid code model '" + std::string(Value) + "'"));
                                 }
                                 *Out = *Parsed;
                                 return {};
                             },
                             "Code model");
            }
        }
    } // namespace

    void registerCodegenOptions(cli::OptionParser& Parser, CodegenOptionTargets Targets)
    {
        registerCodegenOptionsImpl(Parser, Targets);
    }

    void registerCodegenOptions(cli::OptionParser& Parser, OptionalCodegenOptionTargets Targets)
    {
        registerCodegenOptionsImpl(Parser, Targets);
    }
} // namespace ink::toolchain::driver
