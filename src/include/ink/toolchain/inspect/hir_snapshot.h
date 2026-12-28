#ifndef INK_TOOLCHAIN_INSPECT_HIR_SNAPSHOT_H
#define INK_TOOLCHAIN_INSPECT_HIR_SNAPSHOT_H

#include "ink/hir/hir_module.h"
#include "ink/sema/session/sema_session.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ink::toolchain::inspect
{
    // Resolves a session SourceId to (OriginPackageName, PackageRelativePath) so snapshots are invariant to host directories.
    using SourceOriginNormalizer = std::function<std::string(core::SourceId)>;

    // Resolves a session DefId to a stable canonical identity key (independent of session ModuleId/LocalDefIndex).
    using DeclOriginKeyResolver = std::function<std::string(hir::DefId, const hir::MonomorphKey*)>;

    struct HirSnapshotOptions
    {
            bool IncludeOrigins = true;
            SourceOriginNormalizer NormalizeSource;
            DeclOriginKeyResolver ResolveDeclKey;
    };

    struct HirFunctionSnapshot
    {
            std::string CanonicalKey;
            std::uint32_t WrapLayerDepth = 0;
            hir::SynthLifecycleTag SynthTag = hir::SynthLifecycleTag::None;
            std::vector<std::string> Lines;
    };

    struct HirCanonicalSnapshot
    {
            std::string PackageName;
            std::string ModulePath;
            std::vector<HirFunctionSnapshot> Functions;
            std::vector<std::string> GlobalInitLines;
            std::vector<std::string> InitHookLines;
            std::string CaptureError;
    };

    struct HirSnapshotDiff
    {
            bool Equal = true;
            std::string FunctionKey;
            std::string NodePath;
            std::string LeftDetail;
            std::string RightDetail;
    };

    // Captures a canonical, session-ID-independent structural snapshot of a sealed HIR module per arch-inspect-hir-snapshots.
    class HirSnapshotComparer final
    {
        public:
            static HirCanonicalSnapshot captureModule(const sema::SemaSession& Session, const hir::HirModule& Module, const HirSnapshotOptions& Options = {});
            static HirCanonicalSnapshot captureFunction(const sema::SemaSession& Session, const hir::HirFuncBody& Body, const HirSnapshotOptions& Options = {});
            static HirSnapshotDiff compare(const HirCanonicalSnapshot& Left, const HirCanonicalSnapshot& Right);
    };
} // namespace ink::toolchain::inspect

#endif
