#ifndef INK_LIB_SEMA_DRIVER_PHASE_SERVICES_H
#define INK_LIB_SEMA_DRIVER_PHASE_SERVICES_H

#include "ink/sema/check/type_checker.h"
#include "ink/sema/expand/attribute_resolver.h"
#include "ink/sema/expand/decl_expander.h"
#include "ink/sema/resolve/visibility_checker.h"
#include "ink/sema/types/symbol_mangler.h"
#include "ink/sema/types/type_key_encoder.h"
#include "ink/sema/types/type_resolver.h"

namespace ink::sema
{
    // One stable owner per driver. Only attribute arguments re-enter expression
    // checking, through a restricted evaluator bound after all services exist.
    struct PhaseServices final
    {
            explicit PhaseServices(SemaSession& Session)
                : Session(Session),
                  AttrResolver(Session, [this](const frontend::ast::Expr* Expr, hir::TypeId Expected, ScopeId Scope, core::SourceId Source)
                               {
                                   return Checker.evalConstantExpr(Expr, Expected, Scope, Source, true, ConstantExprMode::AttributeArgument);
                               },
                               [this](const frontend::ast::Expr* Expr, ScopeId Scope)
                               {
                                   return Types.resolveTypeExpr(Expr, Scope, {}, TypePositionKind::GeneralTypeExpr);
                               })
            {
            }

            PhaseServices(const PhaseServices&) = delete;
            PhaseServices& operator=(const PhaseServices&) = delete;

            SemaSession& Session;
            BuiltinAttrDecoder AttrDecoder{Session};
            LayoutCalculator Layouts{Session};
            FfiValidator Ffi{Session};
            AttributeResolver AttrResolver;
            DeclExpander Expander{Session, AttrResolver, AttrDecoder};
            const SemaServices Services{Expander, [this](const frontend::ast::Expr* Expr, std::optional<hir::TypeId> Expected, ScopeId Scope, core::SourceId Source, bool* Overflow)
                                        {
                                            return Checker.evalConstantExpr(Expr, Expected, Scope, Source, true, ConstantExprMode::General, Overflow);
                                        }};
            TypeResolver Types{Session, Services, Ffi, Layouts};
            OverloadCoexistenceChecker OverloadChecker{Session};
            VisibilityChecker Visibility{Session};
            TypeKeyEncoder TypeKeys{Session};
            SymbolMangler Mangler{Session, TypeKeys};
            TypeChecker Checker{Session, Types, Layouts, Ffi, AttrResolver};
    };
} // namespace ink::sema

#endif
