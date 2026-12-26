#include "ink/sema/types/type_key_encoder.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"
#include "ink/hir/layout.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"

#include "ink/core/support/byte_io.h"
#include "ink/core/support/symbol_format.h"

#include <algorithm>
#include <map>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace ink::sema
{
    using core::appendFramed;
    using core::appendFramedString;
    using core::appendLeb128;

    namespace
    {
        using core::symbol::DeclTag;
        using core::symbol::ForwardModeTag;
        using core::symbol::GenericArgTag;
        using core::symbol::TypeKeyVersion;
        using core::symbol::TypeTag;

        std::string_view declarationKindName(SemDeclKind Kind) noexcept
        {
            switch (Kind)
            {
            case SemDeclKind::Module:
                return "Module";
            case SemDeclKind::Function:
                return "Function";
            case SemDeclKind::Method:
                return "Method";
            case SemDeclKind::ExplicitInterfaceImplMethod:
                return "ExplicitInterfaceImplMethod";
            case SemDeclKind::Constructor:
                return "Constructor";
            case SemDeclKind::InitHookMethod:
                return "InitHookMethod";
            case SemDeclKind::DeinitMethod:
                return "DeinitMethod";
            case SemDeclKind::GlobalVar:
                return "GlobalVar";
            case SemDeclKind::Field:
                return "Field";
            case SemDeclKind::StaticField:
                return "StaticField";
            case SemDeclKind::LocalVar:
                return "LocalVar";
            case SemDeclKind::Param:
                return "Param";
            case SemDeclKind::TemplateParam:
                return "TemplateParam";
            case SemDeclKind::Struct:
                return "Struct";
            case SemDeclKind::Class:
                return "Class";
            case SemDeclKind::Union:
                return "Union";
            case SemDeclKind::Enum:
                return "Enum";
            case SemDeclKind::EnumVariant:
                return "EnumVariant";
            case SemDeclKind::Interface:
                return "Interface";
            case SemDeclKind::TypeAlias:
                return "TypeAlias";
            case SemDeclKind::Extend:
                return "Extend";
            case SemDeclKind::Attribute:
                return "Attribute";
            case SemDeclKind::Decorator:
                return "Decorator";
            case SemDeclKind::Closure:
                return "Closure";
            case SemDeclKind::BuiltinIntrinsic:
                return "BuiltinIntrinsic";
            }
            INK_PANIC("invalid declaration kind");
        }

        bool appendPositions(std::vector<std::uint8_t>& Bytes, const SemaSession& Session, const SemDeclHeader& Header, bool IncludeKeyword)
        {
            const DeclOrigin& Origin = Header.Origin;
            const bool HasKeyword = IncludeKeyword && Origin.KeywordTokenOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal;
            if (IncludeKeyword && !HasKeyword && !Header.IsSynthesized)
            {
                return false;
            }
            appendLeb128(Bytes, Origin.ExpansionChain.size() + (HasKeyword ? 1U : 0U));
            for (const ExpansionPoint& Point : Origin.ExpansionChain)
            {
                const ModuleInterface* Module = Session.getModule(Point.OriginModule);
                if (!Module || Point.PrePruneTokenOrdinal == frontend::tokenizer::Token::InvalidPrePruneOrdinal)
                {
                    return false;
                }
                appendFramedString(Bytes, Module->canonicalPath());
                appendLeb128(Bytes, Point.PrePruneTokenOrdinal);
                appendLeb128(Bytes, Point.OutputOrdinal);
            }
            if (HasKeyword)
            {
                const ModuleInterface* Module = Session.getModule(Origin.KeywordOriginModule);
                if (!Module)
                {
                    return false;
                }
                appendFramedString(Bytes, Module->canonicalPath());
                appendLeb128(Bytes, Origin.KeywordTokenOrdinal);
                appendLeb128(Bytes, 0U);
            }
            return true;
        }

        std::optional<DeclTag> declKindTagForTypeKey(SemDeclKind Kind) noexcept
        {
            switch (Kind)
            {
            case SemDeclKind::Struct:
                return DeclTag::Struct;
            case SemDeclKind::Class:
                return DeclTag::Class;
            case SemDeclKind::Union:
                return DeclTag::Union;
            case SemDeclKind::Enum:
                return DeclTag::Enum;
            case SemDeclKind::Interface:
                return DeclTag::Interface;
            case SemDeclKind::Attribute:
                return DeclTag::Attribute;
            case SemDeclKind::Function:
            case SemDeclKind::Method:
            case SemDeclKind::ExplicitInterfaceImplMethod:
            case SemDeclKind::Constructor:
            case SemDeclKind::InitHookMethod:
            case SemDeclKind::DeinitMethod:
                return DeclTag::Function;
            case SemDeclKind::Extend:
                return DeclTag::Extend;
            case SemDeclKind::Closure:
                return DeclTag::Closure;
            case SemDeclKind::Decorator:
                return DeclTag::Decorator;
            case SemDeclKind::TypeAlias:
                return DeclTag::TypeAlias;
            default:
                return std::nullopt;
            }
        }

        bool isTopLevelNominalOrAttrKind(SemDeclKind Kind) noexcept
        {
            return Kind == SemDeclKind::Struct || Kind == SemDeclKind::Class || Kind == SemDeclKind::Union || Kind == SemDeclKind::Enum || Kind == SemDeclKind::Interface || Kind == SemDeclKind::Attribute;
        }
    } // namespace

    struct TypeKeyEncoder::KeyWriter
    {
            struct NodeEntry
            {
                    std::uint32_t Ordinal = 0;
                    bool Finished = false;
            };

            std::vector<std::uint8_t> Bytes;
            std::unordered_map<std::uint32_t, NodeEntry> SeenNodes;
            std::uint32_t NextOrdinal = 0;
            bool Valid = true;

            template <typename TagType>
            void appendTag(TagType Tag)
            {
                Bytes.push_back(std::to_underlying(Tag));
            }

            void appendForwardModes(std::span<const hir::ForwardMode> Modes)
            {
                appendLeb128(Bytes, Modes.size());
                for (const auto Mode : Modes)
                {
                    switch (Mode)
                    {
                    case hir::ForwardMode::MutRef:
                        appendTag(ForwardModeTag::MutRef);
                        break;
                    case hir::ForwardMode::ConstRef:
                        appendTag(ForwardModeTag::ConstRef);
                        break;
                    case hir::ForwardMode::OwnedRvalue:
                        appendTag(ForwardModeTag::OwnedRvalue);
                        break;
                    default:
                        Valid = false;
                        return;
                    }
                }
            }
    };

    TypeKeyEncoder::TypeKeyEncoder(SemaSession& Session)
        : Session(Session)
    {
    }

    std::uint64_t TypeKeyEncoder::computeFnv1a64(std::span<const std::uint8_t> Bytes) noexcept
    {
        std::uint64_t Hash = 14695981039346656037ULL;
        constexpr std::uint64_t Prime = 1099511628211ULL;
        for (const std::uint8_t Byte : Bytes)
        {
            Hash ^= static_cast<std::uint64_t>(Byte);
            Hash *= Prime;
        }
        return Hash;
    }

    EncodedTypeKey TypeKeyEncoder::encodeType(hir::TypeId CanonicalType) const
    {
        if (const CachedTypeKey* Cached = Session.findCachedTypeKey(CanonicalType))
        {
            return EncodedTypeKey{Cached->Bytes, Cached->Hash64};
        }

        KeyWriter Writer;
        Writer.Bytes.push_back(TypeKeyVersion);
        appendTypeNode(CanonicalType, Writer);
        if (!Writer.Valid)
        {
            return {};
        }

        EncodedTypeKey Result;
        Result.Hash64 = computeFnv1a64(Writer.Bytes);
        Result.Bytes = std::move(Writer.Bytes);
        return Result;
    }

    EncodedTypeKey TypeKeyEncoder::encodeAndCacheType(hir::TypeId CanonicalType)
    {
        if (const CachedTypeKey* Cached = Session.findCachedTypeKey(CanonicalType))
        {
            return EncodedTypeKey{Cached->Bytes, Cached->Hash64};
        }
        EncodedTypeKey Result = encodeType(CanonicalType);
        if (!Result.Bytes.empty())
        {
            Session.storeCachedTypeKey(CanonicalType, Result.Bytes, Result.Hash64);
        }
        return Result;
    }

    std::vector<std::uint8_t> TypeKeyEncoder::encodeDeclPath(hir::DefId DeclDef, const hir::MonomorphKey* InstanceKey) const
    {
        KeyWriter Writer;
        appendDeclChain(DeclDef, InstanceKey, Writer);
        if (!Writer.Valid)
        {
            return {};
        }
        return std::move(Writer.Bytes);
    }

    bool TypeKeyEncoder::prepareStableDeclKeys(std::span<const ModuleId> PackageModules)
    {
        for (const ModuleId Module : PackageModules)
        {
            std::map<std::vector<std::uint8_t>, std::vector<const SemDeclHeader*>> Groups;
            for (const SemDeclHeader& Header : Session.declHeadersInModule(Module))
            {
                if (Header.Kind == SemDeclKind::Module || Header.Kind == SemDeclKind::LocalVar || Header.Kind == SemDeclKind::Param || Header.Kind == SemDeclKind::TemplateParam || Header.Kind == SemDeclKind::BuiltinIntrinsic)
                {
                    continue;
                }
                const bool HasKeywordOrigin = Header.Origin.KeywordTokenOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal;
                if (Header.Kind != SemDeclKind::Function && Header.Kind != SemDeclKind::GlobalVar && Header.Kind != SemDeclKind::StaticField && Header.AstDecl == nullptr && !Header.IsSynthesized && !HasKeywordOrigin)
                {
                    continue;
                }
                auto Prefix = encodeDeclPrefix(Header.Def);
                if (Prefix.empty())
                {
                    return false;
                }
                Groups[std::move(Prefix)].push_back(&Header);
            }

            for (auto& [Prefix, Group] : Groups)
            {
                std::ranges::sort(Group, {}, &SemDeclHeader::ExpandedOrder);
                for (std::size_t Index = 0; Index < Group.size(); ++Index)
                {
                    // Ambiguous source order must never fall back to DefId or insertion order.
                    if (Index != 0U && Group[Index - 1U]->ExpandedOrder == Group[Index]->ExpandedOrder)
                    {
                        return false;
                    }
                    Session.getMutableDeclHeader(Group[Index]->Def)->StableDeclOrdinal = static_cast<std::uint32_t>(Index);
                }
            }
        }
        return true;
    }

    std::vector<std::uint8_t> TypeKeyEncoder::encodeDeclPrefix(hir::DefId DeclDef) const
    {
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(DeclDef);
        if (!Header)
        {
            return {};
        }
        KeyWriter Writer;
        Writer.Bytes.push_back(TypeKeyVersion);
        appendDeclChain(DeclDef, nullptr, Writer, true);
        appendFramedString(Writer.Bytes, declarationKindName(Header->Kind));
        appendFramedString(Writer.Bytes, Header->Name != core::NAME_None ? core::NamePool::instance().text(Header->Name) : std::string_view{});
        if (!Writer.Valid || !appendPositions(Writer.Bytes, Session, *Header, true))
        {
            return {};
        }
        return std::move(Writer.Bytes);
    }

    std::vector<std::uint8_t> TypeKeyEncoder::encodeStableDeclKey(hir::DefId DeclDef) const
    {
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(DeclDef);
        if (Header == nullptr || Header->StableDeclOrdinal == SemDeclHeader::InvalidStableDeclOrdinal)
        {
            return {};
        }
        auto Bytes = encodeDeclPrefix(DeclDef);
        if (!Bytes.empty())
        {
            appendLeb128(Bytes, Header->StableDeclOrdinal);
        }
        return Bytes;
    }

    std::vector<std::uint8_t> TypeKeyEncoder::encodeInstanceKey(const hir::MonomorphKey* Key) const
    {
        KeyWriter Writer;
        Writer.Bytes.push_back(TypeKeyVersion);
        if (Key == nullptr)
        {
            Writer.Bytes.push_back(0x00U);
            return std::move(Writer.Bytes);
        }

        std::vector<const hir::MonomorphKey*> Chain;
        for (const hir::MonomorphKey* Cursor = Key; Cursor != nullptr; Cursor = Cursor->ParentInstance)
        {
            Chain.push_back(Cursor);
        }
        std::reverse(Chain.begin(), Chain.end());

        appendLeb128(Writer.Bytes, Chain.size());
        for (const hir::MonomorphKey* Frame : Chain)
        {
            const std::vector<std::uint8_t> StableDecl = encodeStableDeclKey(Frame->TemplateDef);
            if (StableDecl.empty())
            {
                return {};
            }
            appendFramed(Writer.Bytes, StableDecl);
            appendLeb128(Writer.Bytes, Frame->CanonicalArgs.size());
            for (const hir::GenericArg& Arg : Frame->CanonicalArgs)
            {
                appendGenericArg(Arg, Writer);
            }
            Writer.appendForwardModes(Frame->ForwardModes);
        }
        if (!Writer.Valid)
        {
            return {};
        }
        return std::move(Writer.Bytes);
    }

    void TypeKeyEncoder::appendTypeNode(hir::TypeId Type, KeyWriter& Writer) const
    {
        if (!Writer.Valid || !Type.valid() || Type.Index >= Session.typeTable().typeCount())
        {
            Writer.Valid = false;
            return;
        }

        if (const auto It = Writer.SeenNodes.find(Type.Index); It != Writer.SeenNodes.end())
        {
            // Only completed nodes may be referenced by ordinal.
            if (!It->second.Finished)
            {
                Writer.Valid = false;
                return;
            }
            Writer.appendTag(TypeTag::BackReference);
            appendLeb128(Writer.Bytes, It->second.Ordinal);
            return;
        }

        const std::uint32_t Ordinal = Writer.NextOrdinal++;
        Writer.SeenNodes[Type.Index] = KeyWriter::NodeEntry{Ordinal, false};

        const hir::SemType& Info = Session.typeTable().get(Type);
        switch (Info.Kind)
        {
        case hir::SemTypeKind::Int:
        case hir::SemTypeKind::UInt:
            {
                const auto* Integer = core::symbol::findFixedInteger(Info.BitWidth, Info.Kind == hir::SemTypeKind::Int);
                if (!Integer)
                {
                    Writer.Valid = false;
                    return;
                }
                Writer.appendTag(Integer->Tag);
                break;
            }
        case hir::SemTypeKind::ISize:
            Writer.appendTag(TypeTag::ISize);
            break;
        case hir::SemTypeKind::USize:
            Writer.appendTag(TypeTag::USize);
            break;
        case hir::SemTypeKind::Float32:
            Writer.appendTag(TypeTag::Float32);
            break;
        case hir::SemTypeKind::Float64:
            Writer.appendTag(TypeTag::Float64);
            break;
        case hir::SemTypeKind::Bool:
            Writer.appendTag(TypeTag::Bool);
            break;
        case hir::SemTypeKind::Char:
            Writer.appendTag(TypeTag::Char);
            break;
        case hir::SemTypeKind::Void:
            Writer.appendTag(TypeTag::Void);
            break;
        case hir::SemTypeKind::String:
            Writer.appendTag(TypeTag::String);
            break;
        case hir::SemTypeKind::MetaType:
            Writer.appendTag(TypeTag::MetaType);
            break;
        case hir::SemTypeKind::Pointer:
            Writer.appendTag(Info.IsConstQual ? TypeTag::ConstPointer : TypeTag::Pointer);
            appendTypeNode(Info.ElementType, Writer);
            break;
        case hir::SemTypeKind::Reference:
            Writer.appendTag(Info.IsConstQual ? TypeTag::ConstReference : TypeTag::Reference);
            appendTypeNode(Info.ElementType, Writer);
            break;
        case hir::SemTypeKind::Slice:
            Writer.appendTag(Info.IsConstQual ? TypeTag::Slice : TypeTag::MutSlice);
            appendTypeNode(Info.ElementType, Writer);
            break;
        case hir::SemTypeKind::Array:
            Writer.appendTag(TypeTag::Array);
            appendTypeNode(Info.ElementType, Writer);
            appendLeb128(Writer.Bytes, Info.ArrayCount);
            break;
        case hir::SemTypeKind::Tuple:
            Writer.appendTag(TypeTag::Tuple);
            appendLeb128(Writer.Bytes, Info.TupleElements.size());
            for (const hir::TypeId Elem : Info.TupleElements)
            {
                appendTypeNode(Elem, Writer);
            }
            break;
        case hir::SemTypeKind::CodeFragment:
            Writer.appendTag(TypeTag::CodeFragment);
            if (static_cast<std::size_t>(Info.CodeKind) >= frontend::ast::CodeSlotKindCount)
            {
                Writer.Valid = false;
                return;
            }
            appendFramedString(Writer.Bytes, frontend::ast::codeSlotKindName(Info.CodeKind));
            break;
        case hir::SemTypeKind::Function:
            {
                const auto* Sig = Info.FuncSig;
                if (Sig == nullptr || Sig->ReceiverType.valid() || static_cast<std::size_t>(Sig->Abi) >= std::size(hir::Abis) || (Sig->Spelling != frontend::ast::FuncTypeSpelling::Func && Sig->Spelling != frontend::ast::FuncTypeSpelling::FuncPtr))
                {
                    Writer.Valid = false;
                    return;
                }
                Writer.appendTag(Sig->Spelling == frontend::ast::FuncTypeSpelling::FuncPtr ? TypeTag::FuncPtr : TypeTag::Func);
                appendFramedString(Writer.Bytes, hir::describeAbi(Sig->Abi).Key);
                appendLeb128(Writer.Bytes, Sig->Params.size());
                for (const auto& Param : Sig->Params)
                {
                    appendTypeNode(Param.Type, Writer);
                }
                Writer.Bytes.push_back(Sig->IsCVariadic ? 1U : 0U);
                appendTypeNode(Sig->ReturnType, Writer);
                break;
            }
        case hir::SemTypeKind::Nominal:
        case hir::SemTypeKind::NominalInstance:
        case hir::SemTypeKind::Closure:
            Writer.appendTag(TypeTag::Nominal);
            appendDeclChain(Info.NominalDef, Info.InstanceKey, Writer);
            break;
        default:
            Writer.Valid = false;
            return;
        }

        Writer.SeenNodes[Type.Index].Finished = true;
    }

    void TypeKeyEncoder::appendDeclChain(hir::DefId DeclDef, const hir::MonomorphKey* InstanceKey, KeyWriter& Writer, bool HostsOnly) const
    {
        std::vector<const SemDeclHeader*> DeclChain;
        const SemDeclHeader* LeafHeader = Session.findLoadedDeclHeader(DeclDef);
        if (LeafHeader == nullptr)
        {
            Writer.Valid = false;
            return;
        }
        std::unordered_set<std::uint64_t> VisitedDeclChain;
        for (const SemDeclHeader* Cursor = LeafHeader; Cursor != nullptr;)
        {
            if (Cursor->Kind == SemDeclKind::Module)
            {
                break;
            }
            if (!VisitedDeclChain.insert(Cursor->Def.packed()).second)
            {
                Writer.Valid = false;
                return;
            }
            if (!HostsOnly || Cursor != LeafHeader)
            {
                DeclChain.push_back(Cursor);
            }
            if (!Cursor->OwnerDef.valid())
            {
                break;
            }
            Cursor = Session.findLoadedDeclHeader(Cursor->OwnerDef);
        }
        std::reverse(DeclChain.begin(), DeclChain.end());

        std::string_view ModulePath;
        const bool HasHostInstanceOutput = LeafHeader->Origin.HostDeclDef.valid();
        if (HasHostInstanceOutput)
        {
            if (const ModuleInterface* HostMod = Session.getModule(LeafHeader->Origin.HostDefModule))
            {
                ModulePath = HostMod->canonicalPath();
            }
        }
        else if (DeclDef.valid())
        {
            if (const ModuleInterface* OwnerMod = Session.getModule(ModuleId{DeclDef.ModuleIndex}))
            {
                ModulePath = OwnerMod->canonicalPath();
            }
        }
        if (ModulePath.empty())
        {
            Writer.Valid = false;
            return;
        }
        appendFramedString(Writer.Bytes, ModulePath);

        std::unordered_map<std::uint64_t, const hir::MonomorphKey*> InstanceByDef;
        for (const hir::MonomorphKey* Cursor = InstanceKey; Cursor != nullptr; Cursor = Cursor->ParentInstance)
        {
            const std::uint64_t KeyBits = Cursor->TemplateDef.packed();
            InstanceByDef[KeyBits] = Cursor;
        }

        std::vector<const SemDeclHeader*> HostPrefixChain;
        std::unordered_map<std::uint64_t, const hir::MonomorphKey*> HostInstanceByDef;
        if (HasHostInstanceOutput)
        {
            std::unordered_set<std::uint64_t> VisitedHostChain;
            for (const SemDeclHeader* Cursor = Session.findLoadedDeclHeader(LeafHeader->Origin.HostDeclDef); Cursor != nullptr;)
            {
                if (Cursor->Kind == SemDeclKind::Module)
                {
                    break;
                }
                if (!VisitedHostChain.insert(Cursor->Def.packed()).second)
                {
                    Writer.Valid = false;
                    return;
                }
                HostPrefixChain.push_back(Cursor);
                if (!Cursor->OwnerDef.valid())
                {
                    break;
                }
                Cursor = Session.findLoadedDeclHeader(Cursor->OwnerDef);
            }
            std::reverse(HostPrefixChain.begin(), HostPrefixChain.end());
            for (const hir::MonomorphKey* Cursor = LeafHeader->Origin.HostInstanceKey; Cursor != nullptr; Cursor = Cursor->ParentInstance)
            {
                const std::uint64_t KeyBits = Cursor->TemplateDef.packed();
                HostInstanceByDef[KeyBits] = Cursor;
            }
        }

        const std::size_t TotalLayers = DeclChain.size() + (HasHostInstanceOutput ? 1U + HostPrefixChain.size() : 0U);
        appendLeb128(Writer.Bytes, TotalLayers);

        auto AppendLayer = [&](const SemDeclHeader* Header, const hir::MonomorphKey* LayerInstance, bool HasLocalAncestor)
        {
            const auto Tag = declKindTagForTypeKey(Header->Kind);
            if (!Tag)
            {
                Writer.Valid = false;
                return;
            }
            Writer.appendTag(*Tag);
            const std::string_view NameText = Header->Name != core::NAME_None ? core::NamePool::instance().text(Header->Name) : std::string_view{};
            appendFramedString(Writer.Bytes, NameText);

            const bool NeedsKeywordPos = HasLocalAncestor || !isTopLevelNominalOrAttrKind(Header->Kind) || !Header->Origin.ExpansionChain.empty();
            if (!appendPositions(Writer.Bytes, Session, *Header, NeedsKeywordPos))
            {
                Writer.Valid = false;
                return;
            }

            if (LayerInstance != nullptr)
            {
                appendLeb128(Writer.Bytes, LayerInstance->CanonicalArgs.size());
                for (const hir::GenericArg& Arg : LayerInstance->CanonicalArgs)
                {
                    appendGenericArg(Arg, Writer);
                }
                Writer.appendForwardModes(LayerInstance->ForwardModes);
            }
            else
            {
                Writer.Bytes.push_back(0x00U);
                Writer.Bytes.push_back(0x00U);
            }
        };

        bool LocalAncestor = false;
        if (HasHostInstanceOutput)
        {
            Writer.appendTag(DeclTag::HostModule);
            appendFramedString(Writer.Bytes, ModulePath);
            Writer.Bytes.push_back(0x00U);
            Writer.Bytes.push_back(0x00U);
            Writer.Bytes.push_back(0x00U);
            for (const SemDeclHeader* Header : HostPrefixChain)
            {
                const std::uint64_t KeyBits = Header->Def.packed();
                const auto It = HostInstanceByDef.find(KeyBits);
                AppendLayer(Header, It != HostInstanceByDef.end() ? It->second : nullptr, LocalAncestor);
                if (!isTopLevelNominalOrAttrKind(Header->Kind))
                {
                    LocalAncestor = true;
                }
            }
        }

        for (const SemDeclHeader* Header : DeclChain)
        {
            const std::uint64_t KeyBits = Header->Def.packed();
            const auto It = InstanceByDef.find(KeyBits);
            AppendLayer(Header, It != InstanceByDef.end() ? It->second : nullptr, LocalAncestor);
            if (!isTopLevelNominalOrAttrKind(Header->Kind))
            {
                LocalAncestor = true;
            }
        }
    }

    void TypeKeyEncoder::appendGenericArg(const hir::GenericArg& Arg, KeyWriter& Writer) const
    {
        switch (Arg.kind())
        {
        case hir::GenericArgKind::Pack:
            Writer.appendTag(GenericArgTag::Pack);
            appendLeb128(Writer.Bytes, Arg.packElements().size());
            for (const hir::GenericArg& Elem : Arg.packElements())
            {
                appendGenericArg(Elem, Writer);
            }
            break;
        case hir::GenericArgKind::Value:
            Writer.appendTag(GenericArgTag::Value);
            appendTypeNode(Arg.valueType(), Writer);
            appendConstValuePayload(Arg.valueArg(), Arg.valueType(), Writer);
            break;
        case hir::GenericArgKind::Type:
            Writer.appendTag(GenericArgTag::Type);
            appendTypeNode(Arg.typeArg(), Writer);
            break;
        }
    }

    void TypeKeyEncoder::appendConstValuePayload(hir::ConstValId ValId, hir::TypeId ValType, KeyWriter& Writer) const
    {
        if (!Writer.Valid || !ValId.valid() || ValId.Index >= Session.constValPool().size() || !ValType.valid() || ValType.Index >= Session.typeTable().typeCount())
        {
            Writer.Valid = false;
            return;
        }

        const ComptimeValue& Val = Session.constValPool().get(ValId);
        const hir::SemType& TypeInfo = Session.typeTable().get(ValType);

        switch (TypeInfo.Kind)
        {
        case hir::SemTypeKind::Bool:
            if (Val.Kind != ComptimeValueKind::Bool)
            {
                Writer.Valid = false;
                return;
            }
            Writer.Bytes.push_back(Val.boolValue() ? 0x01U : 0x00U);
            break;
        case hir::SemTypeKind::Char:
            if (Val.Kind != ComptimeValueKind::Char)
            {
                Writer.Valid = false;
                return;
            }
            Writer.Valid &= core::appendLittleEndian(Writer.Bytes, static_cast<std::uint64_t>(Val.charValue()), 4U);
            break;
        case hir::SemTypeKind::Int:
        case hir::SemTypeKind::UInt:
            {
                const ComptimeValueKind ExpectedKind = TypeInfo.Kind == hir::SemTypeKind::Int ? ComptimeValueKind::SignedInt : ComptimeValueKind::UnsignedInt;
                if (Val.Kind != ExpectedKind)
                {
                    Writer.Valid = false;
                    return;
                }
                const std::size_t ByteCount = static_cast<std::size_t>(TypeInfo.BitWidth) / 8U;
                const core::IntegerBits& Bits = Val.intValue();
                if (ByteCount == 0U || ByteCount > 8U || (TypeInfo.BitWidth % 8U) != 0U || Bits.bitWidth() != TypeInfo.BitWidth || Bits.words().size() > 1U)
                {
                    Writer.Valid = false;
                    return;
                }
                const std::uint64_t LowWord = Bits.words().empty() ? 0U : Bits.words().front();
                Writer.Valid &= core::appendLittleEndian(Writer.Bytes, LowWord, ByteCount);
                break;
            }
        case hir::SemTypeKind::ISize:
        case hir::SemTypeKind::USize:
            {
                const ComptimeValueKind ExpectedKind = TypeInfo.Kind == hir::SemTypeKind::ISize ? ComptimeValueKind::SignedInt : ComptimeValueKind::UnsignedInt;
                if (Val.Kind != ExpectedKind)
                {
                    Writer.Valid = false;
                    return;
                }
                const std::size_t ByteCount = Session.target().pointerByteWidth();
                const std::uint32_t ExpectedBits = static_cast<std::uint32_t>(ByteCount * 8U);
                const core::IntegerBits& Bits = Val.intValue();
                if (ByteCount == 0U || ByteCount > 8U || Bits.bitWidth() != ExpectedBits || Bits.words().size() > 1U)
                {
                    Writer.Valid = false;
                    return;
                }
                const std::uint64_t LowWord = Bits.words().empty() ? 0U : Bits.words().front();
                Writer.Valid &= core::appendLittleEndian(Writer.Bytes, LowWord, ByteCount);
                break;
            }
        case hir::SemTypeKind::String:
            if (Val.Kind != ComptimeValueKind::String)
            {
                Writer.Valid = false;
                return;
            }
            appendFramedString(Writer.Bytes, Val.stringValue());
            break;
        case hir::SemTypeKind::MetaType:
            if (Val.Kind != ComptimeValueKind::MetaType)
            {
                Writer.Valid = false;
                return;
            }
            appendTypeNode(Val.metaTypeValue(), Writer);
            break;
        case hir::SemTypeKind::Nominal:
        case hir::SemTypeKind::NominalInstance:
            {
                const SemDeclHeader* Header = Session.findLoadedDeclHeader(TypeInfo.NominalDef);
                if (Header == nullptr || Header->Kind != SemDeclKind::Enum)
                {
                    Writer.Valid = false;
                    return;
                }
                const hir::NominalTypeInfo* Nominal = Session.layoutTable().findNominalInfo(ValType);
                if (Nominal == nullptr || !Nominal->EnumTagType.valid())
                {
                    Writer.Valid = false;
                    return;
                }
                const hir::SemType& TagInfo = Session.typeTable().get(Nominal->EnumTagType);
                if (!hir::isIntegerType(TagInfo))
                {
                    Writer.Valid = false;
                    return;
                }
                appendTypeNode(Nominal->EnumTagType, Writer);
                appendConstValuePayload(ValId, Nominal->EnumTagType, Writer);
                break;
            }
        default:
            Writer.Valid = false;
            break;
        }
    }
} // namespace ink::sema
