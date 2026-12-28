#pragma once

#include "sema_test_helpers.h"
#include "ink/sema/comptime/comptime_value.h"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace ink::sema::test
{
    inline std::string readRealStdBuiltinSource()
    {
        const std::filesystem::path BuiltinPath = std::filesystem::path(INK_REPO_SOURCE_DIR) / "src" / "std" / "builtin.ink";
        std::ifstream In(BuiltinPath, std::ios::binary);
        INK_PANIC_IF(!In.is_open(), "failed to open real src/std/builtin.ink");
        std::ostringstream Buffer;
        Buffer << In.rdbuf();
        return Buffer.str();
    }

    struct RealBuiltinSemaHarness final : SemaTestHarness
    {
            explicit RealBuiltinSemaHarness(SemaSessionOptions Opts = {})
                : SemaTestHarness(makeTestTarget(), withNoCore(std::move(Opts)))
            {
                const auto BuiltinMod = addSourceModule("std.builtin", readRealStdBuiltinSource(), "std.builtin");
                INK_CHECK(BuiltinMod.has_value());
            }

            static SemaSessionOptions withNoCore(SemaSessionOptions Opts)
            {
                Opts.Mode = BootstrapMode::BuildingBuiltin;
                return Opts;
            }
    };

    inline std::optional<std::int64_t> readComptimeI32(const SemaTestHarness& Harness, ModuleId Mod, std::string_view Name)
    {
        const auto Def = Harness.findDecl(Mod, Name);
        if (!Def)
        {
            return std::nullopt;
        }
        const auto Val = Harness.Session->findComptimeConstVal(*Def, nullptr);
        if (!Val)
        {
            return std::nullopt;
        }
        const auto& CV = Harness.Session->constValPool().get(*Val);
        if (CV.Kind != ComptimeValueKind::SignedInt)
        {
            return std::nullopt;
        }
        return CV.intValue().tryGetInt64();
    }
} // namespace ink::sema::test
