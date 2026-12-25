#include "ink/sema/types/symbol_mangler.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/byte_io.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/sha256.h"
#include "ink/core/support/symbol_format.h"
#include "ink/hir/layout.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/types/type_key_encoder.h"

#include <initializer_list>
#include <optional>

namespace ink::sema
{
    using core::appendFramed;
    using core::appendFramedString;
    using core::appendLeb128;
    using core::symbol::DispatchMode;
    using core::symbol::EntityKind;
    using core::symbol::GlobalFieldFlag;
    using core::symbol::SynthTag;

    namespace
    {
        bool appendIdentity(std::vector<std::uint8_t>& Payload, const TypeKeyEncoder& TypeKeys, hir::DefId Def, const hir::MonomorphKey* Instance)
        {
            const auto Decl = TypeKeys.encodeStableDeclKey(Def);
            const auto Key = TypeKeys.encodeInstanceKey(Instance);
            return core::symbol::Identity{Decl, Key}.appendTo(Payload);
        }

        bool appendType(std::vector<std::uint8_t>& Payload, const TypeKeyEncoder& Encoder, hir::TypeId Type)
        {
            const auto Key = Encoder.encodeType(Type);
            if (Key.Bytes.empty())
            {
                return false;
            }
            appendFramed(Payload, Key.Bytes);
            return true;
        }

        std::string mangleTypes(const TypeKeyEncoder& TypeKeys, EntityKind Kind, std::initializer_list<hir::TypeId> Types)
        {
            std::vector<std::uint8_t> Payload;
            for (const hir::TypeId Type : Types)
            {
                if (!appendType(Payload, TypeKeys, Type))
                {
                    return {};
                }
            }
            return SymbolMangler::formatInkInternalSymbol(core::symbol::describe(Kind).Tag, Payload);
        }

        std::optional<std::uint8_t> synthTagByte(hir::SynthLifecycleTag Tag) noexcept
        {
            switch (Tag)
            {
            case hir::SynthLifecycleTag::None:
                return static_cast<std::uint8_t>(SynthTag::None);
            case hir::SynthLifecycleTag::DefaultCtor:
                return static_cast<std::uint8_t>(SynthTag::DefaultCtor);
            case hir::SynthLifecycleTag::MemberwiseCopyCtor:
                return static_cast<std::uint8_t>(SynthTag::MemberwiseCopyCtor);
            case hir::SynthLifecycleTag::MemberwiseCopyAssign:
                return static_cast<std::uint8_t>(SynthTag::MemberwiseCopyAssign);
            case hir::SynthLifecycleTag::DynamicGlobalInit:
                return static_cast<std::uint8_t>(SynthTag::DynamicGlobalInit);
            case hir::SynthLifecycleTag::MemberwiseMoveAssign:
                return static_cast<std::uint8_t>(SynthTag::MemberwiseMoveAssign);
            case hir::SynthLifecycleTag::DropInPlace:
                return std::nullopt;
            }
            return std::nullopt;
        }
    } // namespace

    SymbolMangler::SymbolMangler(const SemaSession& Session, const TypeKeyEncoder& TypeKeys)
        : Session(Session),
          TypeKeys(TypeKeys)
    {
    }

    const DeclAttrSummary* SymbolMangler::effectiveAttrs(hir::DefId Def, const hir::MonomorphKey* InstanceKey) const noexcept
    {
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(Def);
        const DeclAttrSummary* Attrs = Header != nullptr ? Header->DecodedAttrs : nullptr;
        if (const InstantiatedDeclAttrs* InstAttrs = Session.findInstantiatedAttrs(Def, InstanceKey); InstAttrs != nullptr && InstAttrs->DecodedAttrs != nullptr)
        {
            Attrs = InstAttrs->DecodedAttrs;
        }
        return Attrs;
    }

    hir::TypeId SymbolMangler::findNominalTypeForDrop(hir::DefId OwnerDef, const hir::MonomorphKey* InstanceKey) const noexcept
    {
        hir::DefId TargetDef = OwnerDef;
        if (const SemDeclHeader* Header = Session.findLoadedDeclHeader(OwnerDef); Header != nullptr && (Header->Kind == SemDeclKind::DeinitMethod || Header->Kind == SemDeclKind::Method) && Header->OwnerDef.valid())
        {
            TargetDef = Header->OwnerDef;
        }
        const auto& Types = Session.typeTable();
        const std::uint32_t Count = Types.typeCount();
        for (std::uint32_t Index = 0U; Index < Count; ++Index)
        {
            const hir::TypeId Candidate{Index};
            const hir::SemType& Entry = Types.get(Candidate);
            if (InstanceKey == nullptr)
            {
                if (Entry.Kind == hir::SemTypeKind::Nominal && Entry.NominalDef == TargetDef)
                {
                    return Candidate;
                }
            }
            else if (Entry.Kind == hir::SemTypeKind::NominalInstance && Entry.NominalDef == TargetDef && Entry.InstanceKey != nullptr && (*Entry.InstanceKey == *InstanceKey))
            {
                return Candidate;
            }
        }
        return {};
    }

    bool SymbolMangler::isExplicitFfiFunction(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, std::uint32_t WrapLayerDepth, hir::SynthLifecycleTag SynthTag) const noexcept
    {
        if (WrapLayerDepth != 0U || SynthTag != hir::SynthLifecycleTag::None)
        {
            return false;
        }
        const DeclAttrSummary* Attrs = effectiveAttrs(FuncDef, InstanceKey);
        return Attrs != nullptr && (Attrs->IsLinkImport || Attrs->IsLinkExport);
    }

    bool SymbolMangler::isExplicitFfiGlobalVar(hir::DefId GlobalDef, const hir::MonomorphKey* HostInstanceKey, std::uint32_t DirectFieldOrdinal) const noexcept
    {
        if (DirectFieldOrdinal != hir::HirGlobalVar::InvalidFieldOrdinal)
        {
            return false;
        }
        const DeclAttrSummary* Attrs = effectiveAttrs(GlobalDef, HostInstanceKey);
        return Attrs != nullptr && (Attrs->IsLinkImport || Attrs->IsLinkExport);
    }

    std::string SymbolMangler::formatInkInternalSymbol(std::string_view KindTag, std::span<const std::uint8_t> CanonicalPayload)
    {
        std::string Out(core::symbol::Prefix);
        Out.append(KindTag);
        if (CanonicalPayload.size() <= core::symbol::InlineLimit)
        {
            Out.push_back('_');
            Out.append(std::to_string(CanonicalPayload.size()));
            Out.push_back('_');
            Out.append(core::toLowerHex(CanonicalPayload));
        }
        else
        {
            Out.append("_h_");
            const auto Hash = core::sha256(CanonicalPayload);
            Out.append(core::toLowerHex(Hash));
        }
        return Out;
    }

    std::vector<std::uint8_t> SymbolMangler::buildFunctionPayload(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, std::uint32_t WrapLayerDepth, hir::SynthLifecycleTag SynthTag) const
    {
        const auto Byte = synthTagByte(SynthTag);
        if (!Byte.has_value())
        {
            return {};
        }
        std::vector<std::uint8_t> Payload;
        if (!appendIdentity(Payload, TypeKeys, FuncDef, InstanceKey))
        {
            return {};
        }
        appendLeb128(Payload, WrapLayerDepth);
        Payload.push_back(*Byte);
        return Payload;
    }

    std::vector<std::uint8_t> SymbolMangler::buildGlobalVarPayload(hir::DefId GlobalDef, const hir::MonomorphKey* HostInstanceKey, std::uint32_t DirectFieldOrdinal) const
    {
        std::vector<std::uint8_t> Payload;
        if (!appendIdentity(Payload, TypeKeys, GlobalDef, HostInstanceKey))
        {
            return {};
        }
        if (DirectFieldOrdinal == hir::HirGlobalVar::InvalidFieldOrdinal)
        {
            Payload.push_back(static_cast<std::uint8_t>(GlobalFieldFlag::WholeGlobal));
        }
        else
        {
            Payload.push_back(static_cast<std::uint8_t>(GlobalFieldFlag::DirectField));
            appendLeb128(Payload, DirectFieldOrdinal);
        }
        return Payload;
    }

    std::vector<std::uint8_t> SymbolMangler::buildDropInPlacePayload(hir::DefId OwnerDef, const hir::MonomorphKey* InstanceKey) const
    {
        const hir::TypeId TargetType = findNominalTypeForDrop(OwnerDef, InstanceKey);
        if (!TargetType.valid())
        {
            return {};
        }
        std::vector<std::uint8_t> Payload;
        if (!appendType(Payload, TypeKeys, TargetType))
        {
            return {};
        }
        return Payload;
    }

    MangledSymbol SymbolMangler::mangleFunctionSymbol(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, std::uint32_t WrapLayerDepth, hir::SynthLifecycleTag SynthTag) const
    {
        if (SynthTag == hir::SynthLifecycleTag::DropInPlace)
        {
            const hir::TypeId TargetType = findNominalTypeForDrop(FuncDef, InstanceKey);
            return {TargetType.valid() ? mangleDropInPlace(TargetType) : std::string{}, false};
        }

        const SemDeclHeader* Header = Session.findLoadedDeclHeader(FuncDef);
        const DeclAttrSummary* Attrs = effectiveAttrs(FuncDef, InstanceKey);

        if (WrapLayerDepth == 0U && SynthTag == hir::SynthLifecycleTag::None && Attrs != nullptr && (Attrs->IsLinkImport || Attrs->IsLinkExport))
        {
            std::string BaseName;
            if (Attrs->ExplicitLinkSymbol.has_value())
            {
                BaseName = *Attrs->ExplicitLinkSymbol;
            }
            else if (Header != nullptr && Header->Name != core::NAME_None)
            {
                BaseName = std::string(core::NamePool::instance().text(Header->Name));
            }

            const SemFunctionDetail* Detail = Session.findFunctionDetail(FuncDef, InstanceKey);
            if (Detail == nullptr)
            {
                return {};
            }
            const hir::SemFuncSig& Sig = Detail->Signature.CanonicalSig;
            const auto Cc = hir::toCallingConvention(Sig.Abi);
            if (!Session.target().supportsCallingConvention(Cc))
            {
                return {};
            }
            const auto StackBytes = hir::computeWin32ParamStackBytes(Session.typeTable(), Session.layoutTable(), Sig);
            if (!StackBytes)
            {
                return {};
            }
            return {Session.target().decorateExternalSymbol(BaseName, Cc, true, *StackBytes), true};
        }

        const std::vector<std::uint8_t> Payload = buildFunctionPayload(FuncDef, InstanceKey, WrapLayerDepth, SynthTag);
        return {Payload.empty() ? std::string{} : formatInkInternalSymbol(core::symbol::describe(EntityKind::Function).Tag, Payload), false};
    }

    MangledSymbol SymbolMangler::mangleGlobalVarSymbol(hir::DefId GlobalDef, const hir::MonomorphKey* HostInstanceKey, std::uint32_t DirectFieldOrdinal) const
    {
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(GlobalDef);
        const DeclAttrSummary* Attrs = effectiveAttrs(GlobalDef, HostInstanceKey);

        if (DirectFieldOrdinal == hir::HirGlobalVar::InvalidFieldOrdinal && Attrs != nullptr && (Attrs->IsLinkImport || Attrs->IsLinkExport))
        {
            std::string BaseName;
            if (Attrs->ExplicitLinkSymbol.has_value())
            {
                BaseName = *Attrs->ExplicitLinkSymbol;
            }
            else if (Header != nullptr && Header->Name != core::NAME_None)
            {
                BaseName = std::string(core::NamePool::instance().text(Header->Name));
            }
            const hir::AbiKind Abi = Attrs->HasExplicitAbi ? Attrs->ExplicitAbi : hir::AbiKind::Ink;
            const auto Cc = hir::toCallingConvention(Abi);
            if (!Session.target().supportsCallingConvention(Cc))
            {
                return {};
            }
            return {Session.target().decorateExternalSymbol(BaseName, Cc, false, 0U), true};
        }

        const std::vector<std::uint8_t> Payload = buildGlobalVarPayload(GlobalDef, HostInstanceKey, DirectFieldOrdinal);
        return {Payload.empty() ? std::string{} : formatInkInternalSymbol(core::symbol::describe(EntityKind::GlobalVar).Tag, Payload), false};
    }

    std::string SymbolMangler::mangleFunction(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, std::uint32_t WrapLayerDepth, hir::SynthLifecycleTag SynthTag) const
    {
        return mangleFunctionSymbol(FuncDef, InstanceKey, WrapLayerDepth, SynthTag).Name;
    }

    std::string SymbolMangler::mangleGlobalVar(hir::DefId GlobalDef, const hir::MonomorphKey* HostInstanceKey, std::uint32_t DirectFieldOrdinal) const
    {
        return mangleGlobalVarSymbol(GlobalDef, HostInstanceKey, DirectFieldOrdinal).Name;
    }

    std::string SymbolMangler::mangleModuleDynamicGlobalInit(ModuleId Module) const
    {
        const ModuleInterface* Mod = Session.getModule(Module);
        if (Mod == nullptr || Mod->canonicalPath().empty())
        {
            return {};
        }
        std::vector<std::uint8_t> Payload;
        appendFramedString(Payload, Mod->canonicalPath());
        return formatInkInternalSymbol(core::symbol::describe(EntityKind::ModuleInit).Tag, Payload);
    }

    std::string SymbolMangler::mangleClassVTable(hir::TypeId ClassType) const
    {
        return mangleTypes(TypeKeys, EntityKind::ClassVTable, {ClassType});
    }

    std::string SymbolMangler::mangleInterfaceTable(hir::TypeId ImplType, hir::TypeId InterfaceType) const
    {
        return mangleTypes(TypeKeys, EntityKind::InterfaceTable, {ImplType, InterfaceType});
    }

    std::string SymbolMangler::mangleInterfaceIndex(hir::TypeId TargetType) const
    {
        return mangleTypes(TypeKeys, EntityKind::InterfaceIndex, {TargetType});
    }

    std::string SymbolMangler::mangleTypeDesc(hir::TypeId TargetType) const
    {
        return mangleTypes(TypeKeys, EntityKind::TypeDesc, {TargetType});
    }

    std::string SymbolMangler::mangleRuntimeTypeMetadata(hir::TypeId TargetType) const
    {
        return mangleTypes(TypeKeys, EntityKind::RuntimeTypeMetadata, {TargetType});
    }

    std::string SymbolMangler::mangleDropInPlace(hir::TypeId TargetType) const
    {
        return mangleTypes(TypeKeys, EntityKind::DropInPlace, {TargetType});
    }

    std::string SymbolMangler::mangleDeleteThunk(hir::TypeId TargetType) const
    {
        return mangleTypes(TypeKeys, EntityKind::DeleteThunk, {TargetType});
    }

    std::string SymbolMangler::mangleClosureEntry(const ClosureEntryKey& Key) const
    {
        return mangleTypes(TypeKeys, EntityKind::ClosureEntry, {Key.ClosureType, Key.TargetFuncType});
    }

    static std::string mangleDispatch(const TypeKeyEncoder& TypeKeys, std::string_view Tag, FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType)
    {
        std::vector<std::uint8_t> Payload;
        if (TargetKind == FuncDispatchTargetKind::NamedFunc)
        {
            Payload.push_back(static_cast<std::uint8_t>(DispatchMode::Function));
            if (!appendIdentity(Payload, TypeKeys, TargetDef, InstanceKey))
            {
                return {};
            }
        }
        else
        {
            Payload.push_back(static_cast<std::uint8_t>(TargetKind == FuncDispatchTargetKind::FuncPtrAdapter ? DispatchMode::BoundMethod : DispatchMode::Closure));
            if (!appendType(Payload, TypeKeys, ClosureOrFuncType))
            {
                return {};
            }
        }
        return SymbolMangler::formatInkInternalSymbol(Tag, Payload);
    }

    std::string SymbolMangler::mangleFuncDispatchTable(FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType) const
    {
        return mangleDispatch(TypeKeys, core::symbol::describe(EntityKind::FuncDispatchTable).Tag, TargetKind, TargetDef, InstanceKey, ClosureOrFuncType);
    }

    std::string SymbolMangler::mangleFuncInvokeThunk(FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType) const
    {
        return mangleDispatch(TypeKeys, core::symbol::describe(EntityKind::FuncInvokeThunk).Tag, TargetKind, TargetDef, InstanceKey, ClosureOrFuncType);
    }

    std::string SymbolMangler::mangleFuncTakeInvokeThunk(FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType) const
    {
        if (TargetKind != FuncDispatchTargetKind::Closure)
        {
            return {};
        }
        return mangleDispatch(TypeKeys, core::symbol::describe(EntityKind::FuncTakeInvokeThunk).Tag, FuncDispatchTargetKind::Closure, TargetDef, InstanceKey, ClosureOrFuncType);
    }

    std::string SymbolMangler::mangleFuncDestroyThunk(FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType) const
    {
        return mangleDispatch(TypeKeys, core::symbol::describe(EntityKind::FuncDestroyThunk).Tag, TargetKind, TargetDef, InstanceKey, ClosureOrFuncType);
    }

    std::string SymbolMangler::mangleInterfaceDefaultAdapter(hir::TypeId ImplType, hir::TypeId InterfaceType, hir::TypeId DefaultOriginInterface, hir::DefId MethodDef) const
    {
        std::vector<std::uint8_t> Payload;
        if (!appendType(Payload, TypeKeys, ImplType) || !appendType(Payload, TypeKeys, InterfaceType) || !appendType(Payload, TypeKeys, DefaultOriginInterface))
        {
            return {};
        }
        const auto Decl = TypeKeys.encodeStableDeclKey(MethodDef);
        if (Decl.empty())
        {
            return {};
        }
        appendFramed(Payload, Decl);
        return formatInkInternalSymbol(core::symbol::describe(EntityKind::InterfaceDefaultAdapter).Tag, Payload);
    }

    std::string SymbolMangler::mangleInterfaceSlotAdapter(hir::TypeId ImplType, hir::TypeId InterfaceType, std::uint32_t InterfaceSlotIndex) const
    {
        std::vector<std::uint8_t> Payload;
        if (!appendType(Payload, TypeKeys, ImplType) || !appendType(Payload, TypeKeys, InterfaceType))
        {
            return {};
        }
        appendLeb128(Payload, InterfaceSlotIndex);
        return formatInkInternalSymbol(core::symbol::describe(EntityKind::InterfaceSlotAdapter).Tag, Payload);
    }

    std::string SymbolMangler::mangleComdatGroupKey(std::string_view MangledSymbol) const
    {
        return std::string(MangledSymbol);
    }
} // namespace ink::sema
