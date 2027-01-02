#include "ink/sema/types/type_key_encoder.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/layout.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"

#include "ink/core/support/byte_io.h"
#include "ink/core/support/hash.h"
#include "ink/core/support/symbol_format.h"
#include "ink/core/support/unicode.h"

#include <algorithm>
#include <iterator>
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

        struct DeclEncoding
        {
                std::string_view StableName;
                std::optional<DeclTag> PathTag;
                bool IsTopLevelNominalOrAttr;
        };

        constexpr DeclEncoding DeclEncodings[] = {
#define INK_SEMA_DECL_KIND(Kind, Name, Tag, TopLevel) {Name, Tag, TopLevel},
#include "ink/sema/session/sem_decl_kind.def"
#undef INK_SEMA_DECL_KIND
        };

        const DeclEncoding* declEncoding(SemDeclKind Kind) noexcept
        {
            const auto Index = std::to_underlying(Kind);
            return Index < std::size(DeclEncodings) ? &DeclEncodings[Index] : nullptr;
        }

        bool appendPositions(std::vector<std::uint8_t>& Bytes, const SemaSession& Session, const SemDeclHeader& Header, bool IncludeKeyword)
        {
            const DeclOrigin& Origin = Header.Origin;
            const bool HasKeyword = IncludeKeyword && Origin.KeywordTokenOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal;
            INK_RETURN_IF(IncludeKeyword && !HasKeyword && !Header.IsSynthesized, false);
            appendLeb128(Bytes, Origin.ExpansionChain.size() + (HasKeyword ? 1U : 0U));
            for (const ExpansionPoint& Point : Origin.ExpansionChain)
            {
                const ModuleInterface* Module = Session.getModule(Point.OriginModule);
                INK_RETURN_IF(!Module || Point.PrePruneTokenOrdinal == frontend::tokenizer::Token::InvalidPrePruneOrdinal, false);
                appendFramedString(Bytes, Module->canonicalPath());
                appendLeb128(Bytes, Point.PrePruneTokenOrdinal);
                appendLeb128(Bytes, Point.OutputOrdinal);
            }
            if (HasKeyword)
            {
                const ModuleInterface* Module = Session.getModule(Origin.KeywordOriginModule);
                INK_RETURN_IF(!Module, false);
                appendFramedString(Bytes, Module->canonicalPath());
                appendLeb128(Bytes, Origin.KeywordTokenOrdinal);
                appendLeb128(Bytes, 0U);
            }
            return true;
        }

        using DeclChain = std::vector<const SemDeclHeader*>;

        bool collectDeclChain(const SemaSession& Session, const SemDeclHeader* Leaf, bool SkipLeaf, DeclChain& Chain)
        {
            INK_RETURN_IF(!Leaf, false);
            std::unordered_set<std::uint64_t> Visited;
            for (const auto* Cursor = Leaf; Cursor && Cursor->Kind != SemDeclKind::Module;)
            {
                INK_RETURN_IF(!Visited.insert(Cursor->Def.packed()).second, false);
                // Fields and local bindings are lexical owners, but do not
                // introduce layers in the canonical type path.
                const auto* Encoding = declEncoding(Cursor->Kind);
                INK_RETURN_IF(!Encoding, false);
                if ((!SkipLeaf || Cursor != Leaf) && Encoding->PathTag)
                {
                    Chain.push_back(Cursor);
                }
                if (!Cursor->OwnerDef.valid())
                {
                    break;
                }
                const auto* Module = Session.getModule(ModuleId{Cursor->Def.ModuleIndex});
                if (Module && Cursor->OwnerDef == Module->moduleDef())
                {
                    break;
                }
                Cursor = Session.findLoadedDeclHeader(Cursor->OwnerDef);
                INK_RETURN_IF(!Cursor, false);
            }
            std::reverse(Chain.begin(), Chain.end());
            return true;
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
        : Session(Session),
          MutableSession(&Session)
    {
    }

    TypeKeyEncoder::TypeKeyEncoder(const SemaSession& Session)
        : Session(Session)
    {
    }

    std::uint64_t TypeKeyEncoder::computeFnv1a64(std::span<const std::uint8_t> Bytes) noexcept
    {
        return core::computeFnv1a64(Bytes);
    }

    EncodedTypeKey TypeKeyEncoder::encodeType(hir::TypeId CanonicalType) const
    {
        if (const CachedTypeKey* Cached = Session.findCachedTypeKey(CanonicalType))
        {
            return EncodedTypeKey{Cached->Bytes, Cached->Hash64};
        }
        return encodeUncachedType(CanonicalType);
    }

    EncodedTypeKey TypeKeyEncoder::encodeUncachedType(hir::TypeId CanonicalType) const
    {
        KeyWriter Writer;
        Writer.Bytes.push_back(TypeKeyVersion);
        appendTypeNode(CanonicalType, Writer);
        INK_RETURN_IF(!Writer.Valid, {});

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
        EncodedTypeKey Result = encodeUncachedType(CanonicalType);
        if (!Result.Bytes.empty() && MutableSession != nullptr)
        {
            MutableSession->storeCachedTypeKey(CanonicalType, Result.Bytes, Result.Hash64);
        }
        return Result;
    }

    std::vector<std::uint8_t> TypeKeyEncoder::encodeDeclPath(hir::DefId DeclDef, const hir::MonomorphKey* InstanceKey) const
    {
        KeyWriter Writer;
        appendDeclChain(DeclDef, InstanceKey, Writer);
        INK_RETURN_IF(!Writer.Valid, {});
        return std::move(Writer.Bytes);
    }

    bool TypeKeyEncoder::prepareStableDeclKeys(std::span<const ModuleId> PackageModules)
    {
        for (const ModuleId Module : PackageModules)
        {
            std::map<std::pair<std::vector<std::uint8_t>, const hir::MonomorphKey*>, std::vector<const SemDeclHeader*>> Groups;
            const bool Imported = Session.getSourceModule(Module) == nullptr;
            for (const SemDeclHeader& Header : Session.declHeadersInModule(Module))
            {
                // Never renumber a lazily loaded subset of a provider's declaration group.
                if (Imported && (Header.StableDeclOrdinal != SemDeclHeader::InvalidStableDeclOrdinal || !Header.Origin.HostInstanceKey))
                {
                    continue;
                }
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
                INK_RETURN_IF(Prefix.empty(), false);
                Groups[{std::move(Prefix), Header.Origin.HostInstanceKey}].push_back(&Header);
            }

            for (auto& [GroupKey, Group] : Groups)
            {
                static_cast<void>(GroupKey);
                std::ranges::sort(Group, {}, &SemDeclHeader::ExpandedOrder);
                for (std::size_t Index = 0; Index < Group.size(); ++Index)
                {
                    // Ambiguous source order must never fall back to DefId or insertion order.
                    INK_RETURN_IF(Index != 0U && Group[Index - 1U]->ExpandedOrder == Group[Index]->ExpandedOrder, false);
                    const auto Ordinal = static_cast<std::uint32_t>(Index);
                    if (MutableSession != nullptr)
                    {
                        MutableSession->getMutableDeclHeader(Group[Index]->Def)->StableDeclOrdinal = Ordinal;
                    }
                    else
                    {
                        LocalStableOrdinals[Group[Index]->Def.packed()] = Ordinal;
                    }
                }
            }
        }
        return true;
    }

    bool TypeKeyEncoder::prepareInstantiatedStableDeclKeys(ModuleId Module, const hir::MonomorphKey* HostInstanceKey)
    {
        INK_RETURN_IF(!Module.valid() || HostInstanceKey == nullptr, false);
        std::map<std::vector<std::uint8_t>, std::vector<const SemDeclHeader*>> Groups;
        for (const SemDeclHeader& Header : Session.declHeadersInModule(Module))
        {
            if (Header.Origin.HostInstanceKey != HostInstanceKey)
            {
                continue;
            }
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
            INK_RETURN_IF(Prefix.empty(), false);
            Groups[std::move(Prefix)].push_back(&Header);
        }

        for (auto& [GroupKey, Group] : Groups)
        {
            static_cast<void>(GroupKey);
            const bool NeedsOrdinal = std::ranges::any_of(Group, [&](const SemDeclHeader* Header)
                                                          {
                                                              return Header->StableDeclOrdinal == SemDeclHeader::InvalidStableDeclOrdinal && (MutableSession != nullptr || !LocalStableOrdinals.contains(Header->Def.packed()));
                                                          });
            if (!NeedsOrdinal)
            {
                continue;
            }
            std::ranges::sort(Group, {}, &SemDeclHeader::ExpandedOrder);
            for (std::size_t Index = 0; Index < Group.size(); ++Index)
            {
                INK_RETURN_IF(Index != 0U && Group[Index - 1U]->ExpandedOrder == Group[Index]->ExpandedOrder, false);
                const auto Ordinal = static_cast<std::uint32_t>(Index);
                if (MutableSession != nullptr)
                {
                    MutableSession->getMutableDeclHeader(Group[Index]->Def)->StableDeclOrdinal = Ordinal;
                }
                else
                {
                    LocalStableOrdinals[Group[Index]->Def.packed()] = Ordinal;
                }
            }
        }
        return true;
    }

    std::vector<std::uint8_t> TypeKeyEncoder::encodeDeclPrefix(hir::DefId DeclDef) const
    {
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(DeclDef);
        INK_RETURN_IF(!Header, {});
        KeyWriter Writer;
        Writer.Bytes.push_back(TypeKeyVersion);
        appendDeclChain(DeclDef, Header->Kind == SemDeclKind::Closure ? Header->Origin.HostInstanceKey : nullptr, Writer, true);
        const auto* Encoding = declEncoding(Header->Kind);
        INK_PANIC_IF(!Encoding, "invalid declaration kind");
        appendFramedString(Writer.Bytes, Encoding->StableName);
        appendFramedString(Writer.Bytes, Header->Kind != SemDeclKind::Closure && Header->Name != core::NAME_None ? core::NamePool::instance().text(Header->Name) : std::string_view{});
        INK_RETURN_IF(!Writer.Valid || !appendPositions(Writer.Bytes, Session, *Header, true), {});
        return std::move(Writer.Bytes);
    }

    std::vector<std::uint8_t> TypeKeyEncoder::encodeStableDeclKey(hir::DefId DeclDef) const
    {
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(DeclDef);
        INK_RETURN_IF(Header == nullptr, {});
        if (!Header->ImportedStableDeclKey.empty())
        {
            return std::vector<std::uint8_t>(Header->ImportedStableDeclKey.begin(), Header->ImportedStableDeclKey.end());
        }
        std::uint32_t Ordinal = Header->StableDeclOrdinal;
        if (Ordinal == SemDeclHeader::InvalidStableDeclOrdinal)
        {
            const auto Found = LocalStableOrdinals.find(DeclDef.packed());
            INK_RETURN_IF(Found == LocalStableOrdinals.end(), {});
            Ordinal = Found->second;
        }
        auto Bytes = encodeDeclPrefix(DeclDef);
        if (!Bytes.empty())
        {
            appendLeb128(Bytes, Ordinal);
        }
        return Bytes;
    }

    std::optional<std::uint32_t> TypeKeyEncoder::decodeStableDeclOrdinal(std::span<const std::uint8_t> StableDeclKeyBytes) noexcept
    {
        if (StableDeclKeyBytes.empty() || (StableDeclKeyBytes.back() & 0x80U) != 0U)
        {
            return std::nullopt;
        }
        std::size_t Start = StableDeclKeyBytes.size() - 1U;
        while (Start > 0U && (StableDeclKeyBytes[Start - 1U] & 0x80U) != 0U)
        {
            --Start;
        }
        core::ByteReader In(StableDeclKeyBytes.subspan(Start));
        const auto Decoded = In.readLeb128();
        if (!Decoded || !In.atEnd() || *Decoded > std::numeric_limits<std::uint32_t>::max())
        {
            return std::nullopt;
        }
        return static_cast<std::uint32_t>(*Decoded);
    }

    std::vector<std::uint8_t> TypeKeyEncoder::encodeInstanceKey(const hir::MonomorphKey* Key) const
    {
        KeyWriter Writer;
        Writer.Bytes.push_back(TypeKeyVersion);
        std::vector<const hir::MonomorphKey*> Chain;
        std::unordered_set<const hir::MonomorphKey*> Visited;
        for (const hir::MonomorphKey* Cursor = Key; Cursor != nullptr; Cursor = Cursor->ParentInstance)
        {
            INK_RETURN_IF(!Visited.insert(Cursor).second, {});
            Chain.push_back(Cursor);
        }
        std::reverse(Chain.begin(), Chain.end());

        appendLeb128(Writer.Bytes, Chain.size());
        for (const hir::MonomorphKey* Frame : Chain)
        {
            const std::vector<std::uint8_t> StableDecl = encodeStableDeclKey(Frame->TemplateDef);
            INK_RETURN_IF(StableDecl.empty(), {});
            appendFramed(Writer.Bytes, StableDecl);
            appendInstanceArguments(Frame, Writer);
        }
        INK_RETURN_IF(!Writer.Valid, {});
        return std::move(Writer.Bytes);
    }

    void TypeKeyEncoder::appendTypeNode(hir::TypeId Type, KeyWriter& Writer) const
    {
        if (!Writer.Valid || !Session.typeTable().contains(Type))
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
        const auto* LeafHeader = Session.findLoadedDeclHeader(DeclDef);
        DeclChain Declarations;
        if (!collectDeclChain(Session, LeafHeader, HostsOnly, Declarations) || (!HostsOnly && (Declarations.empty() || Declarations.back() != LeafHeader)))
        {
            Writer.Valid = false;
            return;
        }

        const bool HasHostInstanceOutput = LeafHeader->Origin.HostDeclDef.valid();
        const auto Owner = HasHostInstanceOutput ? LeafHeader->Origin.HostDefModule : ModuleId{DeclDef.ModuleIndex};
        const auto* Module = Session.getModule(Owner);
        const auto ModulePath = Module ? Module->canonicalPath() : std::string_view{};
        if (ModulePath.empty())
        {
            Writer.Valid = false;
            return;
        }
        appendFramedString(Writer.Bytes, ModulePath);

        DeclChain HostPrefix;
        if (HasHostInstanceOutput && (!collectDeclChain(Session, Session.findLoadedDeclHeader(LeafHeader->Origin.HostDeclDef), false, HostPrefix) || HostPrefix.empty()))
        {
            Writer.Valid = false;
            return;
        }

        const std::size_t TotalLayers = Declarations.size() + (HasHostInstanceOutput ? 1U + HostPrefix.size() : 0U);
        appendLeb128(Writer.Bytes, TotalLayers);

        // A local host also forces keyword positions on the declarations that follow it.
        bool RequireKeywordPosition = false;
        const auto AppendLayer = [&](const SemDeclHeader* Header, const hir::MonomorphKey* LayerInstance)
        {
            const auto* Encoding = declEncoding(Header->Kind);
            if (!Encoding || !Encoding->PathTag)
            {
                Writer.Valid = false;
                return;
            }
            Writer.appendTag(*Encoding->PathTag);
            const std::string_view NameText = Header->Kind != SemDeclKind::Closure && Header->Name != core::NAME_None ? core::NamePool::instance().text(Header->Name) : std::string_view{};
            appendFramedString(Writer.Bytes, NameText);

            RequireKeywordPosition |= !Encoding->IsTopLevelNominalOrAttr;
            const bool NeedsKeywordPos = RequireKeywordPosition || !Header->Origin.ExpansionChain.empty();
            if (!appendPositions(Writer.Bytes, Session, *Header, NeedsKeywordPos))
            {
                Writer.Valid = false;
                return;
            }

            appendInstanceArguments(LayerInstance, Writer);
        };

        const auto AppendChain = [&](const DeclChain& Chain, const hir::MonomorphKey* Instance)
        {
            std::unordered_map<std::uint64_t, const hir::MonomorphKey*> InstanceByDef;
            for (const auto* Cursor = Instance; Cursor; Cursor = Cursor->ParentInstance)
            {
                if (!InstanceByDef.emplace(Cursor->TemplateDef.packed(), Cursor).second)
                {
                    Writer.Valid = false;
                    return;
                }
            }
            for (const auto* Header : Chain)
            {
                const auto It = InstanceByDef.find(Header->Def.packed());
                AppendLayer(Header, It != InstanceByDef.end() ? It->second : nullptr);
            }
        };

        if (HasHostInstanceOutput)
        {
            Writer.appendTag(DeclTag::HostModule);
            appendFramedString(Writer.Bytes, ModulePath);
            appendLeb128(Writer.Bytes, 0U); // Host modules have no expansion positions.
            appendInstanceArguments(nullptr, Writer);
            AppendChain(HostPrefix, LeafHeader->Origin.HostInstanceKey);
        }
        AppendChain(Declarations, InstanceKey);
    }

    void TypeKeyEncoder::appendInstanceArguments(const hir::MonomorphKey* Instance, KeyWriter& Writer) const
    {
        const auto Args = Instance ? Instance->CanonicalArgs : std::span<const hir::GenericArg>{};
        appendLeb128(Writer.Bytes, Args.size());
        for (const auto& Arg : Args)
        {
            appendGenericArg(Arg, Writer);
        }
        Writer.appendForwardModes(Instance ? Instance->ForwardModes : std::span<const hir::ForwardMode>{});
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
                if (Elem.isPack())
                {
                    Writer.Valid = false;
                    return;
                }
                appendGenericArg(Elem, Writer);
            }
            break;
        case hir::GenericArgKind::Value:
            if (!Arg.valueArg().valid() || Arg.valueArg().Index >= Session.constValPool().size())
            {
                Writer.Valid = false;
                return;
            }
            Writer.appendTag(GenericArgTag::Value);
            appendTypeNode(Arg.valueType(), Writer);
            appendConstValuePayload(Session.constValPool().get(Arg.valueArg()), Arg.valueType(), Writer);
            break;
        case hir::GenericArgKind::Type:
            Writer.appendTag(GenericArgTag::Type);
            appendTypeNode(Arg.typeArg(), Writer);
            break;
        }
    }

    void TypeKeyEncoder::appendConstValuePayload(const ComptimeValue& Val, hir::TypeId ValType, KeyWriter& Writer) const
    {
        const auto& Types = Session.typeTable();
        if (!Writer.Valid || !Types.contains(ValType))
        {
            Writer.Valid = false;
            return;
        }

        const auto& DeclaredType = Types.get(ValType);
        if (Val.IsArrayRepeat && (DeclaredType.Kind != hir::SemTypeKind::Array || DeclaredType.ArrayCount == 0U))
        {
            Writer.Valid = false;
            return;
        }
        const auto* Storage = &DeclaredType;
        const hir::NominalTypeInfo* Record = nullptr;
        if (DeclaredType.Kind == hir::SemTypeKind::Nominal || DeclaredType.Kind == hir::SemTypeKind::NominalInstance)
        {
            const auto* Header = Session.findLoadedDeclHeader(DeclaredType.NominalDef);
            Record = Session.layoutTable().findNominalInfo(ValType);
            if (!Header || !Record || (Header->Kind != SemDeclKind::Struct && Header->Kind != SemDeclKind::Enum))
            {
                Writer.Valid = false;
                return;
            }
            if (Header->Kind == SemDeclKind::Enum)
            {
                // An enum uses its logical discriminant width even if its ABI
                // representation is narrower or no runtime layout exists.
                if (!Types.contains(Record->EnumTagType) || !hir::isIntegerType(Types.get(Record->EnumTagType)))
                {
                    Writer.Valid = false;
                    return;
                }
                Storage = &Types.get(Record->EnumTagType);
                appendTypeNode(Record->EnumTagType, Writer);
            }
        }
        if (Val.Type != ValType && (!Record || Storage == &DeclaredType || Val.Type != Record->EnumTagType))
        {
            Writer.Valid = false;
            return;
        }

        const auto& TypeInfo = *Storage;
        switch (TypeInfo.Kind)
        {
        case hir::SemTypeKind::Bool:
            if (Val.Kind != ComptimeValueKind::Bool)
            {
                Writer.Valid = false;
                return;
            }
            Writer.Bytes.push_back(static_cast<std::uint8_t>(Val.boolValue()));
            break;
        case hir::SemTypeKind::Char:
            if (Val.Kind != ComptimeValueKind::Char || !core::isUnicodeScalarValue(Val.charValue()))
            {
                Writer.Valid = false;
                return;
            }
            Writer.Valid &= core::appendLittleEndian(Writer.Bytes, static_cast<std::uint64_t>(Val.charValue()), 4U);
            break;
        case hir::SemTypeKind::Int:
        case hir::SemTypeKind::UInt:
        case hir::SemTypeKind::ISize:
        case hir::SemTypeKind::USize:
            {
                const ComptimeValueKind ExpectedKind = hir::isSignedIntegerType(TypeInfo) ? ComptimeValueKind::SignedInt : ComptimeValueKind::UnsignedInt;
                if (Val.Kind != ExpectedKind)
                {
                    Writer.Valid = false;
                    return;
                }
                const std::uint32_t ExpectedBits = hir::integerBitWidth(TypeInfo, Session.target());
                const std::size_t ByteCount = ExpectedBits / 8U;
                const core::IntegerBits& Bits = Val.intValue();
                if (ByteCount == 0U || ByteCount > 8U || (ExpectedBits % 8U) != 0U || Bits.bitWidth() != ExpectedBits || Bits.words().size() > 1U)
                {
                    Writer.Valid = false;
                    return;
                }
                const std::uint64_t LowWord = Bits.words().empty() ? 0U : Bits.words().front();
                if (Record && !std::ranges::contains(Record->EnumVariants, LowWord, &hir::EnumVariantMeta::DiscriminantBits))
                {
                    Writer.Valid = false;
                    return;
                }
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
        case hir::SemTypeKind::Array:
        case hir::SemTypeKind::Tuple:
        case hir::SemTypeKind::Nominal:
        case hir::SemTypeKind::NominalInstance:
            {
                const bool IsArray = TypeInfo.Kind == hir::SemTypeKind::Array;
                const auto Count = Record ? Record->Fields.size() : IsArray ? TypeInfo.ArrayCount
                                                                            : TypeInfo.TupleElements.size();
                const bool Repeated = Val.IsArrayRepeat;
                // CanonicalArgs are interned by ConstValPool::internValueArgument.
                // A hand-built noncanonical instance would change back-references.
                if (Val.Kind != ComptimeValueKind::Aggregate || Val.Elements.size() != (Repeated ? 1U : Count) || (IsArray && !Repeated && Val.hasUniformElements()))
                {
                    Writer.Valid = false;
                    return;
                }
                appendLeb128(Writer.Bytes, Count);
                for (std::size_t I = 0; I < Count && Writer.Valid; ++I)
                {
                    const auto ChildType = Record ? Record->Fields[I].FieldType : IsArray ? TypeInfo.ElementType
                                                                                          : TypeInfo.TupleElements[I];
                    appendConstValuePayload(*Val.projectedElement(I), ChildType, Writer);
                }
                break;
            }
        default:
            Writer.Valid = false;
            break;
        }
    }
} // namespace ink::sema
