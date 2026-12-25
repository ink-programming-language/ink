#ifndef INK_TOOLCHAIN_INSPECT_HIR_PRINTER_H
#define INK_TOOLCHAIN_INSPECT_HIR_PRINTER_H

#include "ink/hir/hir_module.h"
#include "ink/hir/types.h"
#include "ink/sema/session/sema_session.h"

#include <string>

namespace ink::toolchain::inspect
{
    struct HirPrintOptions
    {
            bool IncludeSpans = false;
            bool IncludeCleanupScopes = true;
            bool IncludeLocalSlots = true;
    };

    class HirTextPrinter final
    {
        public:
            static std::string printModule(const sema::SemaSession& Session, const hir::HirModule& Module, const HirPrintOptions& Options = {});
            static std::string printFunctionBody(const sema::SemaSession& Session, const hir::HirFuncBody& Body, const HirPrintOptions& Options = {});
            static std::string formatType(const sema::SemaSession& Session, hir::TypeId Type);
            static std::string formatConstValue(const sema::SemaSession& Session, hir::ConstValId ConstId);
    };
} // namespace ink::toolchain::inspect

#endif
