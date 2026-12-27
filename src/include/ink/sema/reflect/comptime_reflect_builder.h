#ifndef INK_SEMA_REFLECT_COMPTIME_REFLECT_BUILDER_H
#define INK_SEMA_REFLECT_COMPTIME_REFLECT_BUILDER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/types.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/reflect/runtime_reflect_plan.h"
#include "ink/sema/session/sema_ids.h"
#include "ink/sema/session/sema_records.h"

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <vector>

namespace ink::sema
{
    class SemaSession;

    struct ReflectMethodEntry
    {
            hir::ResolvedMethodRef SelectedMethod;
            hir::TypeId DeclaringOwnerType;
            hir::TypeId SourceInterface;
            bool IsAdoptedDefault = false;
            bool IsEffectiveVirtual = false;
    };

    // Map any semantic type to its std.builtin.TypeKind ordinal (reflect-type-kind).
    ReflectTypeKind classifyReflectTypeKind(const SemaSession& Session, hir::TypeId Type) noexcept;

    // Format the canonical reflected type name with DAG UTF-8 byte length precheck (reflect-type-name).
    // Returns SemaReflectTypeNameTooLong (INK-S0948) without materializing the string if the byte limit is exceeded.
    std::expected<std::string, core::Diagnostic> formatReflectTypeName(const SemaSession& Session, hir::TypeId Type, core::SourceId DiagSource, core::SourceRange DiagSpan, std::optional<std::uint64_t> ExplicitLimitOverride = std::nullopt);

    // Compute direct and all interface lists using the reflect-interfaces BFS + topological order.
    void computeReflectInterfaceLists(const SemaSession& Session, hir::TypeId QueryType, std::vector<hir::TypeId>& OutDirect, std::vector<hir::TypeId>& OutAll);

    // Shared two-step method ordering collector for both TypeInfo.methods and RuntimeTypeInfo.methods().
    std::vector<ReflectMethodEntry> collectOrderedReflectMethods(const SemaSession& Session, hir::TypeId NominalType);

    // Extract the declared short attribute name for AttrInfo.name and RuntimeTagInfo.name().
    std::string extractAttributeShortName(const SemaSession& Session, const AppliedAttribute& Attr);

    class ComptimeReflectBuilder final
    {
        public:
            explicit ComptimeReflectBuilder(SemaSession& Session) noexcept;

            // Construct complete TypeInfo (memoized via QueryEngine(ReflectTypeInfo) and SemaSession cache).
            ExpansionResult<ComptimeValue> buildTypeInfo(hir::TypeId TargetType, core::SourceId QuerySource, core::SourceRange QuerySpan);

            // Construct declaration skeleton TypeDeclInfo for declShape(T).
            ExpansionResult<ComptimeValue> buildDeclShape(hir::TypeId TargetType, core::SourceId QuerySource, core::SourceRange QuerySpan);

            // Construct a Stage 5.3 stage-view TypeDeclInfo from an immutable StageViewRecord snapshot.
            ComptimeValue buildTypeDeclInfoFromView(const StageViewRecord& View, std::optional<hir::TypeId> ResolvedType) const;

            // Construct Stage 5.3 declaration skeletons & Phase 4 semantic views for decorators.
            ComptimeValue buildFieldDeclInfo(hir::DefId FieldDef, const hir::MonomorphKey* InstKey, StageViewId ViewId = {}) const;
            ComptimeValue buildFuncDeclInfo(hir::DefId FuncDef, const hir::MonomorphKey* InstKey, StageViewId ViewId = {}) const;
            ComptimeValue buildVariantDeclInfo(hir::DefId VariantDef, const hir::MonomorphKey* InstKey, StageViewId ViewId = {}) const;
            ComptimeValue buildVarDeclInfo(hir::DefId VarDef, const hir::MonomorphKey* InstKey, StageViewId ViewId = {}) const;
            ComptimeValue buildFuncInfo(hir::DefId FuncDef, const hir::MonomorphKey* InstKey) const;
            ExpansionResult<ComptimeValue> buildDeclInfo(hir::DefId TargetDecl, const hir::MonomorphKey* InstKey, const StageViewRecord* TypeView, bool IncludePhase4Semantics, core::SourceId QuerySource, core::SourceRange QuerySpan);
            ComptimeValue buildWrapFuncInfo(hir::DefId WrapperDef, hir::DefId OriginalImplDef, const hir::MonomorphKey* InstKey, const frontend::ast::FuncDecl& WrapperAst) const;

            // Construct a spliceable Code[...] fragment from source text or a special @wrap fragment.
            CodeFragmentId makeSyntaxFragment(frontend::ast::CodeSlotKind Kind, std::string_view SourceText, HygieneId Hyg, ModuleId OriginMod, core::SourceId Src, core::SourceRange Span) const;
            CodeFragmentId makeSpecialWrapFragment(SpecialFragmentKind SpecialKind, hir::DefId BoundWrapTargetDef, std::uint32_t WrapParamIndex, core::Name WrapParamName, bool WrapParamIsForward, HygieneId Hyg, ModuleId OriginMod, core::SourceId Src, core::SourceRange Span) const;

            // Construct a single FieldInfo (shared by TypeInfo.fields and TypeInfo.staticFields).
            ComptimeValue buildFieldInfo(hir::DefId FieldDef, hir::TypeId QueryHostType, hir::TypeId DeclaringOwnerType, std::optional<std::uint64_t> FieldOffset) const;

            // Construct a single AttrInfo with normalized builtin rawArgs and hidden readonly record slot id.
            ComptimeValue buildAttrInfo(const AppliedAttribute& Attr) const;

            // Evaluate AttrInfo.asRecord[T]() returning a readonly ConstPtrVal or null.
            std::expected<ConstPtrVal, core::Diagnostic> evalAttrAsRecord(const ComptimeValue& AttrInfoVal, hir::TypeId ExpectedRecordType, core::SourceId CallSource, core::SourceRange CallSpan) const;

        private:
            std::vector<std::string> formatBuiltinAttrRawArgs(const AppliedAttribute& Attr) const;
            ComptimeValue buildMethodInfo(const ReflectMethodEntry& Entry, hir::TypeId QueryHostType) const;
            ComptimeValue buildVariantInfo(hir::DefId VariantDef, hir::TypeId EnumType) const;
            ComptimeValue buildParamInfo(const struct SemParamDetail& Param) const;
            ComptimeValue buildTemplateParamInfo(const struct TemplateParamDesc& Param) const;
            ComptimeValue buildSliceValue(hir::TypeId ElemType, std::vector<ComptimeValue> Elements) const;
            ComptimeValue buildOptionalValue(hir::TypeId InnerType, std::optional<ComptimeValue> Payload) const;
            ComptimeValue buildStringValue(std::string Text) const;
            ComptimeValue buildBoolValue(bool Value) const;
            ComptimeValue buildUSizeValue(std::uint64_t Value) const;
            ComptimeValue buildEnumOrdinalValue(hir::TypeId EnumType, std::uint64_t Ordinal) const;
            hir::TypeId resolveOptionalInstanceType(hir::TypeId InnerType) const;

            SemaSession& Session;
    };
} // namespace ink::sema

#endif
