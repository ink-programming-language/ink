#ifndef INK_SEMA_TYPES_SYMBOL_MANGLER_H
#define INK_SEMA_TYPES_SYMBOL_MANGLER_H

#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/layout.h"
#include "ink/hir/types.h"
#include "ink/sema/session/sema_ids.h"
#include "ink/sema/session/sema_records.h"

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ink::sema
{
    class SemaSession;
    class TypeKeyEncoder;

    enum class FuncDispatchTargetKind : std::uint8_t
    {
        NamedFunc,
        FuncPtrAdapter,
        Closure,
    };

    struct MangledSymbol
    {
            std::string Name;
            bool IsExplicitFfi = false;

            [[nodiscard]] bool empty() const noexcept
            {
                return Name.empty();
            }
    };

    struct FfiFunctionDecoration
    {
            hir::DefId Def;
            const hir::MonomorphKey* InstanceKey;
            hir::AbiKind Abi;
            std::uint64_t StackBytes;
    };

    struct CompactSymbol
    {
            std::string MangledName;
            std::vector<std::uint8_t> CanonicalPayload;
            ModuleId Module;
            core::SourceId Source;
            core::SourceRange Span;
    };

    class SymbolMangler final
    {
        public:
            SymbolMangler(const SemaSession& Session, const TypeKeyEncoder& TypeKeys);
            [[nodiscard]] bool belongsTo(const SemaSession& Owner) const noexcept;

            // Single source of truth for external FFI status (resolves InstantiatedDeclAttrs -> Header->DecodedAttrs).
            [[nodiscard]] bool isExplicitFfiFunction(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, std::uint32_t WrapLayerDepth = 0, hir::SynthLifecycleTag SynthTag = hir::SynthLifecycleTag::None) const noexcept;
            [[nodiscard]] bool isExplicitFfiGlobalVar(hir::DefId GlobalDef, const hir::MonomorphKey* HostInstanceKey, std::uint32_t DirectFieldOrdinal = hir::HirGlobalVar::InvalidFieldOrdinal) const noexcept;

            [[nodiscard]] std::expected<FfiFunctionDecoration, hir::ParamStackBytesError> checkFfiFunctionDecoration(hir::DefId Def, const hir::MonomorphKey* InstanceKey) const;
            [[nodiscard]] MangledSymbol mangleFfiFunction(const FfiFunctionDecoration& Decoration) const;

            // Empty names signal invalid source identity or an unrepresentable external decoration.
            [[nodiscard]] MangledSymbol mangleFunctionSymbol(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, std::uint32_t WrapLayerDepth = 0, hir::SynthLifecycleTag SynthTag = hir::SynthLifecycleTag::None) const;
            [[nodiscard]] MangledSymbol mangleGlobalVarSymbol(hir::DefId GlobalDef, const hir::MonomorphKey* HostInstanceKey, std::uint32_t DirectFieldOrdinal = hir::HirGlobalVar::InvalidFieldOrdinal) const;

            [[nodiscard]] std::string mangleFunction(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, std::uint32_t WrapLayerDepth = 0, hir::SynthLifecycleTag SynthTag = hir::SynthLifecycleTag::None) const;
            [[nodiscard]] std::string mangleGlobalVar(hir::DefId GlobalDef, const hir::MonomorphKey* HostInstanceKey, std::uint32_t DirectFieldOrdinal = hir::HirGlobalVar::InvalidFieldOrdinal) const;
            std::string mangleModuleDynamicGlobalInit(ModuleId Module) const;

            std::string mangleClassVTable(hir::TypeId ClassType) const;
            std::string mangleInterfaceTable(hir::TypeId ImplType, hir::TypeId InterfaceType) const;
            std::string mangleInterfaceIndex(hir::TypeId TargetType) const;
            std::string mangleTypeDesc(hir::TypeId TargetType) const;
            std::string mangleRuntimeTypeMetadata(hir::TypeId TargetType) const;
            std::string mangleDropInPlace(hir::TypeId TargetType) const;
            std::string mangleDeleteThunk(hir::TypeId TargetType) const;

            std::string mangleClosureEntry(const ClosureEntryKey& Key) const;
            std::string mangleFuncDispatchTable(FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType) const;
            std::string mangleFuncInvokeThunk(FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType) const;
            std::string mangleFuncTakeInvokeThunk(FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType) const;
            std::string mangleFuncDestroyThunk(FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType) const;

            std::string mangleInterfaceDefaultAdapter(hir::TypeId ImplType, hir::TypeId InterfaceType, hir::TypeId DefaultOriginInterface, hir::DefId MethodDef) const;
            std::string mangleInterfaceSlotAdapter(hir::TypeId ImplType, hir::TypeId InterfaceType, std::uint32_t InterfaceSlotIndex) const;
            std::string mangleComdatGroupKey(std::string_view MangledSymbol) const;

            std::vector<std::uint8_t> buildFunctionPayload(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, std::uint32_t WrapLayerDepth, hir::SynthLifecycleTag SynthTag) const;
            std::vector<std::uint8_t> buildGlobalVarPayload(hir::DefId GlobalDef, const hir::MonomorphKey* HostInstanceKey, std::uint32_t DirectFieldOrdinal) const;
            std::vector<std::uint8_t> buildDropInPlacePayload(hir::DefId OwnerDef, const hir::MonomorphKey* InstanceKey) const;

            static std::string formatInkInternalSymbol(std::string_view KindTag, std::span<const std::uint8_t> CanonicalPayload);

        private:
            const DeclAttrSummary* effectiveAttrs(hir::DefId Def, const hir::MonomorphKey* InstanceKey) const noexcept;
            hir::TypeId findNominalTypeForDrop(hir::DefId OwnerDef, const hir::MonomorphKey* InstanceKey) const noexcept;

            const SemaSession& Session;
            const TypeKeyEncoder& TypeKeys;
    };
} // namespace ink::sema

#endif
