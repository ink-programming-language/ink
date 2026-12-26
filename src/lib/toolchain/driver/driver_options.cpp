#include "ink/toolchain/driver/driver_options.h"

#include "ink/core/support/native_path.h"

#include <algorithm>
#include <iterator>

namespace ink::toolchain::driver
{
    namespace
    {
        constexpr CrateDescriptor Crates[] = {
            {CrateType::Bin, "bin", false},
            {CrateType::Lib, "lib", false},
            {CrateType::StaticLib, "staticlib", false},
            {CrateType::Dylib, "dylib", false},
            {CrateType::Obj, "obj", true},
        };

        constexpr EmitDescriptor Outputs[] = {
            {EmitKind::Tokens, "tokens", EmitStage::Tokenize, EmitScope::File, 0, ".tokens"},
            {EmitKind::Preproc, "preproc", EmitStage::Preprocess, EmitScope::File, 0, ".preproc"},
            {EmitKind::Ast, "ast", EmitStage::Parse, EmitScope::File, 0, ".ast"},
            {EmitKind::Hir, "hir", EmitStage::Sema, EmitScope::Package, 0, ".hir"},
            {EmitKind::LlvmIr, "llvm-ir", EmitStage::Backend, EmitScope::Package, 0, ".ll"},
            {EmitKind::LlvmBc, "llvm-bc", EmitStage::Unsupported, EmitScope::Package, 1, {}},
            {EmitKind::Asm, "asm", EmitStage::Backend, EmitScope::Package, 2, ".s"},
            {EmitKind::Obj, "obj", EmitStage::Backend, EmitScope::Package, 3, {}},
            {EmitKind::InkMeta, "inkmeta", EmitStage::Unsupported, EmitScope::Package, 4, ".inkmeta"},
            {EmitKind::Link, "link", EmitStage::Unsupported, EmitScope::Package, 5, {}},
        };

        const CrateDescriptor* describeCrate(CrateType Kind) noexcept
        {
            const auto* Crate = std::ranges::find(Crates, Kind, &CrateDescriptor::Kind);
            return Crate == std::end(Crates) ? nullptr : Crate;
        }
    } // namespace

    std::span<const CrateDescriptor> crateDescriptors() noexcept
    {
        return Crates;
    }

    bool supportsCrateType(CrateType Kind) noexcept
    {
        const auto* Crate = describeCrate(Kind);
        return Crate && Crate->Supported;
    }

    std::optional<CrateType> parseCrateType(std::string_view Text) noexcept
    {
        const auto* Crate = std::ranges::find(Crates, Text, &CrateDescriptor::Name);
        return Crate == std::end(Crates) ? std::nullopt : std::optional{Crate->Kind};
    }

    std::string_view crateTypeName(CrateType Kind) noexcept
    {
        const auto* Crate = describeCrate(Kind);
        return Crate ? Crate->Name : "unknown";
    }

    std::span<const EmitDescriptor> emitDescriptors() noexcept
    {
        return Outputs;
    }

    const EmitDescriptor* describeEmit(EmitKind Kind) noexcept
    {
        const auto* Output = std::ranges::find(Outputs, Kind, &EmitDescriptor::Kind);
        return Output == std::end(Outputs) ? nullptr : Output;
    }

    std::optional<EmitKind> parseEmitKind(std::string_view Text) noexcept
    {
        const auto* Output = std::ranges::find(Outputs, Text, &EmitDescriptor::Name);
        return Output == std::end(Outputs) ? std::nullopt : std::optional{Output->Kind};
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
