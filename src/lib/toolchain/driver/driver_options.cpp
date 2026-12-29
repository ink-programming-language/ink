#include "ink/toolchain/driver/driver_options.h"

#include "ink/core/support/native_path.h"

#include <algorithm>
#include <iterator>

namespace ink::toolchain::driver
{
    namespace
    {
        struct BootstrapModeDescriptor
        {
                DriverBootstrapMode Kind;
                std::string_view Name;
        };

        constexpr BootstrapModeDescriptor BootstrapModes[] = {
            {DriverBootstrapMode::BuildingBuiltin, "builtin"},
            {DriverBootstrapMode::BuildingCore, "core"},
            {DriverBootstrapMode::BuildingStdConcurrency, "std-concurrency"},
        };

        constexpr CrateDescriptor Crates[] = {
            {CrateType::Bin, "bin", true},
            {CrateType::Lib, "lib", true},
            {CrateType::StaticLib, "staticlib", true},
            {CrateType::Dylib, "dylib", true},
            {CrateType::Obj, "obj", true},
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

        template <typename Descriptor, std::size_t Size>
        const Descriptor* findByKind(const Descriptor (&Table)[Size], decltype(Descriptor::Kind) Kind) noexcept
        {
            const auto* Entry = std::ranges::find(Table, Kind, &Descriptor::Kind);
            return Entry == std::end(Table) ? nullptr : Entry;
        }

        template <typename Descriptor, std::size_t Size>
        std::optional<decltype(Descriptor::Kind)> parseKind(const Descriptor (&Table)[Size], std::string_view Text) noexcept
        {
            const auto* Entry = std::ranges::find(Table, Text, &Descriptor::Name);
            return Entry == std::end(Table) ? std::nullopt : std::optional{Entry->Kind};
        }
    } // namespace

    std::optional<DriverBootstrapMode> parseBootstrapMode(std::string_view Text) noexcept
    {
        return parseKind(BootstrapModes, Text);
    }

    std::string_view bootstrapModeName(DriverBootstrapMode Mode) noexcept
    {
        switch (Mode)
        {
        case DriverBootstrapMode::Normal:
            return "normal";
        case DriverBootstrapMode::NoCore:
            return "no-core";
        case DriverBootstrapMode::BuildingBuiltin:
            return "builtin";
        case DriverBootstrapMode::BuildingCore:
            return "core";
        case DriverBootstrapMode::BuildingStdConcurrency:
            return "std-concurrency";
        }
        return "unknown";
    }

    std::optional<DriverBuildMode> parseDriverBuildMode(std::string_view Text) noexcept
    {
        if (Text == "debug")
        {
            return DriverBuildMode::Debug;
        }
        if (Text == "release")
        {
            return DriverBuildMode::Release;
        }
        return std::nullopt;
    }

    std::string_view driverBuildModeName(DriverBuildMode Mode) noexcept
    {
        return Mode == DriverBuildMode::Release ? "release" : "debug";
    }

    std::span<const CrateDescriptor> crateDescriptors() noexcept
    {
        return Crates;
    }

    bool supportsCrateType(CrateType Kind) noexcept
    {
        const auto* Crate = findByKind(Crates, Kind);
        return Crate && Crate->Supported;
    }

    std::optional<CrateType> parseCrateType(std::string_view Text) noexcept
    {
        return parseKind(Crates, Text);
    }

    std::string_view crateTypeName(CrateType Kind) noexcept
    {
        const auto* Crate = findByKind(Crates, Kind);
        return Crate ? Crate->Name : "unknown";
    }

    std::span<const EmitDescriptor> emitDescriptors() noexcept
    {
        return Outputs;
    }

    const EmitDescriptor* describeEmit(EmitKind Kind) noexcept
    {
        return findByKind(Outputs, Kind);
    }

    std::optional<EmitKind> parseEmitKind(std::string_view Text) noexcept
    {
        return parseKind(Outputs, Text);
    }

    std::string_view emitKindName(EmitKind Kind) noexcept
    {
        const auto* Output = describeEmit(Kind);
        return Output ? Output->Name : "unknown";
    }

    std::string pathToUtf8(const std::filesystem::path& Path)
    {
        return core::pathToUtf8(Path).value_or("<invalid path>");
    }
} // namespace ink::toolchain::driver
