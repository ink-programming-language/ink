#include "ink/sema/types/symbol_mangler.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"
#include "ink/hir/layout.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/types/type_key_encoder.h"

#include "ink/core/support/byte_io.h"
#include "ink/core/support/symbol_format.h"

#include <llvm/ADT/StringExtras.h>
#include <llvm/Support/SHA256.h>

#include <algorithm>
#include <initializer_list>

namespace ink::sema
{
    using core::appendFramed;
    using core::appendFramedString;
    using core::appendLeb128;
    using core::symbol::EntityKind;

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

        std::string mangleTypes(const TypeKeyEncoder& Encoder, EntityKind Kind, std::initializer_list<hir::TypeId> Types)
        {
            std::vector<std::uint8_t> Payload;
            for (const auto Type : Types)
            {
                if (!appendType(Payload, Encoder, Type))
                {
                    return {};
                }
            }
            return SymbolMangler::formatInkInternalSymbol(core::symbol::describe(Kind).Tag, Payload);
        }

        std::uint8_t synthTagByte(hir::SynthLifecycleTag Tag) noexcept
        {
            switch (Tag)
            {
            case hir::SynthLifecycleTag::None:
                return 0x00U;
            case hir::SynthLifecycleTag::DefaultCtor:
                return 0x01U;
            case hir::SynthLifecycleTag::MemberwiseCopyCtor:
                return 0x02U;
            case hir::SynthLifecycleTag::MemberwiseCopyAssign:
                return 0x03U;
            case hir::SynthLifecycleTag::DynamicGlobalInit:
                return 0x04U;
            case hir::SynthLifecycleTag::MemberwiseMoveAssign:
                return 0x05U;
            case hir::SynthLifecycleTag::DropInPlace:
                return 0x00U;
            }
            return 0x00U;
        }
    } // namespace

    SymbolMangler::SymbolMangler(const SemaSession& Session, const TypeKeyEncoder& TypeKeys)
        : Session(Session),
          TypeKeys(TypeKeys)
    {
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
            Out.append(llvm::toHex(llvm::ArrayRef<std::uint8_t>(CanonicalPayload.data(), CanonicalPayload.size()), true));
        }
        else
        {
            Out.append("_h_");
            const auto Hash = llvm::SHA256::hash(llvm::ArrayRef<std::uint8_t>(CanonicalPayload.data(), CanonicalPayload.size()));
            Out.append(llvm::toHex(Hash, true));
        }
        return Out;
    }

    std::vector<std::uint8_t> SymbolMangler::buildFunctionPayload(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, std::uint32_t WrapLayerDepth, hir::SynthLifecycleTag SynthTag) const
    {
        std::vector<std::uint8_t> Payload;
        if (!appendIdentity(Payload, TypeKeys, FuncDef, InstanceKey))
        {
            return {};
        }
        appendLeb128(Payload, WrapLayerDepth);
        Payload.push_back(synthTagByte(SynthTag));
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
            Payload.push_back(0x00U);
        }
        else
        {
            Payload.push_back(0x01U);
            appendLeb128(Payload, DirectFieldOrdinal);
        }
        return Payload;
    }

    std::string SymbolMangler::mangleFunction(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, std::uint32_t WrapLayerDepth, hir::SynthLifecycleTag SynthTag) const
    {
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(FuncDef);
        const DeclAttrSummary* Attrs = Header != nullptr ? Header->DecodedAttrs : nullptr;
        if (const InstantiatedDeclAttrs* InstAttrs = Session.findInstantiatedAttrs(FuncDef, InstanceKey); InstAttrs != nullptr && InstAttrs->DecodedAttrs != nullptr)
        {
            Attrs = InstAttrs->DecodedAttrs;
        }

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
            auto StackBytes = Detail->CheckedWin32ParamStackBytes;
            if (!StackBytes)
            {
                StackBytes = hir::computeWin32ParamStackBytes(Session.target(), Session.typeTable(), Session.layoutTable(), Sig);
                if (!StackBytes)
                {
                    return {};
                }
            }
            return Session.target().decorateExternalSymbol(BaseName, hir::toCallingConvention(Sig.Abi), true, *StackBytes);
        }

        const std::vector<std::uint8_t> Payload = buildFunctionPayload(FuncDef, InstanceKey, WrapLayerDepth, SynthTag);
        return Payload.empty() ? std::string{} : formatInkInternalSymbol(core::symbol::describe(EntityKind::Function).Tag, Payload);
    }

    std::string SymbolMangler::mangleGlobalVar(hir::DefId GlobalDef, const hir::MonomorphKey* HostInstanceKey, std::uint32_t DirectFieldOrdinal) const
    {
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(GlobalDef);
        const DeclAttrSummary* Attrs = Header != nullptr ? Header->DecodedAttrs : nullptr;
        if (const InstantiatedDeclAttrs* InstAttrs = Session.findInstantiatedAttrs(GlobalDef, HostInstanceKey); InstAttrs != nullptr && InstAttrs->DecodedAttrs != nullptr)
        {
            Attrs = InstAttrs->DecodedAttrs;
        }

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
            return Session.target().decorateExternalSymbol(BaseName, hir::toCallingConvention(Abi), false, 0U);
        }

        const std::vector<std::uint8_t> Payload = buildGlobalVarPayload(GlobalDef, HostInstanceKey, DirectFieldOrdinal);
        return Payload.empty() ? std::string{} : formatInkInternalSymbol(core::symbol::describe(EntityKind::GlobalVar).Tag, Payload);
    }

    std::string SymbolMangler::mangleModuleDynamicGlobalInit(ModuleId Module) const
    {
        std::string_view Path;
        if (const ModuleInterface* Mod = Session.getModule(Module))
        {
            Path = Mod->canonicalPath();
        }
        std::vector<std::uint8_t> Payload;
        appendFramedString(Payload, Path);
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
            Payload.push_back(0x00U);
            if (!appendIdentity(Payload, TypeKeys, TargetDef, InstanceKey))
            {
                return {};
            }
        }
        else
        {
            Payload.push_back(TargetKind == FuncDispatchTargetKind::FuncPtrAdapter ? 0x01U : 0x02U);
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

    std::string SymbolMangler::mangleFuncTakeInvokeThunk(FuncDispatchTargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType) const
    {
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

    std::vector<CompactSymbol> SymbolMangler::collectCompactSymbols(std::span<const EmittedSymbolPlan> Plans) const
    {
        std::vector<CompactSymbol> Collected;

        auto RecordIfCompact = [&](std::string_view KindTag, std::vector<std::uint8_t> Payload, ModuleId Mod, core::SourceId Source, core::SourceRange Span)
        {
            if (Payload.size() <= core::symbol::InlineLimit)
            {
                return;
            }
            CompactSymbol Entry;
            Entry.MangledName = formatInkInternalSymbol(KindTag, Payload);
            Entry.CanonicalPayload = std::move(Payload);
            Entry.Module = Mod;
            Entry.Source = Source;
            Entry.Span = Span;
            Collected.push_back(std::move(Entry));
        };

        for (const EmittedSymbolPlan& Plan : Plans)
        {
            const SemDeclHeader* Header = Session.findLoadedDeclHeader(Plan.Def);
            if (Header == nullptr)
            {
                continue;
            }
            const DeclAttrSummary* Attrs = Header->DecodedAttrs;
            if (Attrs != nullptr && (Attrs->IsLinkImport || Attrs->IsLinkExport) && Plan.WrapLayerDepth == 0U && Plan.SynthTag == hir::SynthLifecycleTag::None)
            {
                continue;
            }
            if (Header->Kind == SemDeclKind::GlobalVar || Header->Kind == SemDeclKind::StaticField)
            {
                const SemVarDetail* VarDetail = Session.findVarDetail(Plan.Def, Plan.InstanceKey);
                const std::uint32_t FieldOrd = VarDetail != nullptr ? VarDetail->DirectFieldOrdinal : hir::HirGlobalVar::InvalidFieldOrdinal;
                RecordIfCompact(core::symbol::describe(EntityKind::GlobalVar).Tag, buildGlobalVarPayload(Plan.Def, Plan.InstanceKey, FieldOrd), Plan.EmittingModule, Header->Origin.Source, Header->Origin.Span);
            }
            else
            {
                RecordIfCompact(core::symbol::describe(EntityKind::Function).Tag, buildFunctionPayload(Plan.Def, Plan.InstanceKey, Plan.WrapLayerDepth, Plan.SynthTag), Plan.EmittingModule, Header->Origin.Source, Header->Origin.Span);
            }
        }

        std::sort(Collected.begin(), Collected.end(), [&](const CompactSymbol& Left, const CompactSymbol& Right)
                  {
                      if (Left.MangledName != Right.MangledName)
                      {
                          return Left.MangledName < Right.MangledName;
                      }
                      if (Left.CanonicalPayload != Right.CanonicalPayload)
                      {
                          return Left.CanonicalPayload < Right.CanonicalPayload;
                      }
                      const ModuleInterface* LeftMod = Session.getModule(Left.Module);
                      const ModuleInterface* RightMod = Session.getModule(Right.Module);
                      const std::string_view LeftPath = LeftMod != nullptr ? LeftMod->canonicalPath() : std::string_view{};
                      const std::string_view RightPath = RightMod != nullptr ? RightMod->canonicalPath() : std::string_view{};
                      if (LeftPath != RightPath)
                      {
                          return LeftPath < RightPath;
                      }
                      const std::size_t LeftOff = Left.Span.isValid() ? Left.Span.getBegin().getByteOffset() : 0U;
                      const std::size_t RightOff = Right.Span.isValid() ? Right.Span.getBegin().getByteOffset() : 0U;
                      return LeftOff < RightOff;
                  });

        std::vector<CompactSymbol> Deduplicated;
        for (CompactSymbol& Entry : Collected)
        {
            if (!Deduplicated.empty() && Deduplicated.back().MangledName == Entry.MangledName && Deduplicated.back().CanonicalPayload == Entry.CanonicalPayload)
            {
                continue;
            }
            Deduplicated.push_back(std::move(Entry));
        }
        return Deduplicated;
    }
} // namespace ink::sema
