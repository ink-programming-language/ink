#include "ink/sema/types/nominal_checker.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/operator_protocol.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"

#include <algorithm>
#include <bitset>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ink::sema
{
    namespace
    {
        using hir::SemTypeKind;
        using hir::TypeFlags;
        using hir::TypeId;

        bool checkProtocolMethod(SemaSession& Session, TypeResolver& Types, const SemDeclHeader& Owner, const SemDeclHeader& Header, hir::NominalTypeInfo& Info, std::vector<hir::ResolvedMethodRef>& Hooks, std::bitset<std::size(ProtocolMethods)>& CollectionMethods, const hir::MonomorphKey* InstanceKey, ScopeId EffectiveScope)
        {
            const auto& Names = core::NamePool::instance();
            const auto Name = Names.text(Header.Name);
            const auto Invalid = [&](std::string_view Reason)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaProtocolSignatureInvalid>(Header.Origin.Source, Header.Origin.Span, Name, Reason);
                return false;
            };
            const auto Method = findProtocolMethod(Name);
            const auto Family = protocolFamily(Method);
            const auto CollectionArity = collectionMethodArity(Family);
            if (CollectionArity)
            {
                const auto Index = static_cast<std::size_t>(Method);
                INK_RETURN_IF(Header.IsTemplate || CollectionMethods.test(Index), Invalid("collection methods must be unique and non-generic"));
                CollectionMethods.set(Index);
            }
            INK_RETURN_IF(Header.IsTemplate, true);
            if (Owner.Kind == SemDeclKind::Enum && Method == ProtocolMethod::Equal)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaEnumEqProtocolForbidden>(Header.Origin.Source, Header.Origin.Span, Names.text(Owner.Name));
                return false;
            }
            const bool Construct = Header.Kind == SemDeclKind::Constructor;
            const bool Init = Header.Kind == SemDeclKind::InitHookMethod;
            const bool Deinit = Header.Kind == SemDeclKind::DeinitMethod;
            const bool Copy = Method == ProtocolMethod::Copy;
            const bool Assign = Method == ProtocolMethod::Assign;
            const bool MoveAssign = Method == ProtocolMethod::MoveAssign;
            const bool Getter = Method == ProtocolMethod::GetItem;
            const bool Setter = Method == ProtocolMethod::SetItem;
            const bool Deref = Method == ProtocolMethod::Deref;
            const bool Cast = Method == ProtocolMethod::CastFrom;
            const bool Unary = Family == ProtocolFamily::Unary;
            const bool InPlace = Family == ProtocolFamily::InPlace;
            const bool Operator = Family == ProtocolFamily::Binary || Family == ProtocolFamily::Predicate || InPlace;
            INK_RETURN_IF(!Construct && !Init && !Deinit && !Copy && !Assign && !MoveAssign && !Getter && !Setter && !Unary && !Operator && !Deref && !Cast && !CollectionArity, true);

            const auto* Fn = frontend::ast::cast<frontend::ast::FuncDecl>(Header.AstDecl);
            const auto OwnerWK = Session.wellKnownItems().identify(Owner.Def);
            const bool AllowCt = Header.IsComptime || InstanceKey != nullptr || (OwnerWK.has_value() && WellKnownItems::isComptimeOnlyBuiltinKind(*OwnerWK)) || hir::hasTypeFlag(Session.typeTable().get(Info.Type).Flags, TypeFlags::IsComptimeOnly);
            const auto Resolve = [&](const frontend::ast::TypeNode* Node, TypePositionKind Position)
            {
                return Types.resolveTypeNode(Node, EffectiveScope, Header.Hygiene, Position, InstanceKey, AllowCt);
            };
            const auto Void = Session.typeTable().builtinVoid();
            const auto Return = Fn->ReturnType ? Resolve(Fn->ReturnType, TypePositionKind::ReturnType) : Void;
            INK_RETURN_IF(Return == Session.typeTable().builtinError(), false);
            if (CollectionArity)
            {
                const bool Factory = Family == ProtocolFamily::Factory;
                const bool Insert = Family == ProtocolFamily::ListPush || Family == ProtocolFamily::MapInsert;
                INK_RETURN_IF(Header.IsStatic != Factory || (Factory ? Fn->Receiver.has_value() : !Fn->Receiver || Fn->Receiver->Modifier != frontend::ast::RefModifierKind::Ref), Invalid("collection methods require a static factory or a mutable builder receiver"));
                INK_RETURN_IF(Header.IsAsync || Header.IsGenerator || Fn->Params.HasCVariadic || Fn->Params.Params.size() != *CollectionArity, Invalid("invalid collection protocol parameter count or calling convention"));
                const auto Kind = Session.typeTable().get(Return).Kind;
                INK_RETURN_IF(Insert ? Return != Void : (Kind != SemTypeKind::Nominal && Kind != SemTypeKind::NominalInstance), Invalid("collection insertions return void, factories and finish methods return an object"));
                const auto* Builder = Factory ? Session.findLoadedDeclHeader(Session.typeTable().get(Return).NominalDef) : &Owner;
                INK_RETURN_IF(!Builder || (Builder->Kind != SemDeclKind::Struct && Builder->Kind != SemDeclKind::Class), Invalid("a collection builder must be a struct or class"));
                for (const auto& Entry : Fn->Params.Params)
                {
                    const auto* Param = Entry.normal();
                    INK_RETURN_IF(!Param || Param->IsForward || Param->IsPack || Param->DefaultValue, Invalid("expected an ordinary required argument"));
                    const auto Input = Resolve(Param->Type, TypePositionKind::ValueParam);
                    INK_RETURN_IF(Input == Session.typeTable().builtinError(), false);
                    const auto& Arg = Session.typeTable().get(Input);
                    INK_RETURN_IF(Factory && Arg.Kind != SemTypeKind::USize, Invalid("collection capacity must be usize"));
                    INK_RETURN_IF(Arg.Kind == SemTypeKind::Reference && !Arg.IsConstQual, Invalid("collection elements cannot require mutable references"));
                }
                return true;
            }
            if (Cast)
            {
                const auto BadCast = [&](std::string_view Reason)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaCastProtocolInvalid>(Header.Origin.Source, Header.Origin.Span, Name, Reason);
                    return false;
                };
                INK_RETURN_IF(!Header.IsStatic || Fn->Receiver || !Fn->Body || Header.IsAsync || Header.IsGenerator || (Header.DecodedAttrs && Header.DecodedAttrs->HasExplicitAbi) || Return != Info.Type, BadCast("expected a static method with a body returning Self and no explicit ABI"));
                const auto Params = Fn->Params.Params;
                const auto* Param = Params.size() == 1U ? Params.front().normal() : nullptr;
                INK_RETURN_IF(!Param || Param->IsForward || Param->IsPack || Param->DefaultValue || Fn->Params.HasCVariadic, BadCast("expected one required value or const reference"));
                const auto Input = Resolve(Param->Type, TypePositionKind::ValueParam);
                INK_RETURN_IF(Input == Session.typeTable().builtinError(), false);
                const auto& Arg = Session.typeTable().get(Input);
                INK_RETURN_IF(Arg.Kind == SemTypeKind::Reference && !Arg.IsConstQual, BadCast("a conversion cannot require a mutable reference"));
                return true;
            }
            if (Operator || Unary || Deref)
            {
                const auto Required = InPlace ? frontend::ast::RefModifierKind::Ref : frontend::ast::RefModifierKind::ConstRef;
                INK_RETURN_IF(Header.IsStatic || !Fn->Receiver || (Fn->Receiver->Modifier != Required && !(Deref && Fn->Receiver->Modifier == frontend::ast::RefModifierKind::Ref)) || Fn->Params.HasCVariadic || Header.IsAsync || Header.IsGenerator, Invalid("invalid operator receiver or calling convention"));
                const auto Params = Fn->Params.Params;
                INK_RETURN_IF(Params.size() != static_cast<std::size_t>(Operator), Invalid("invalid operator parameter count"));
                INK_RETURN_IF(Deref && Session.typeTable().get(Return).Kind != SemTypeKind::Reference, Invalid("dereference must return a reference"));
                INK_RETURN_IF((Return == Void) != InPlace, Invalid("only a compound assignment operator returns void"));
                if (Operator)
                {
                    const auto* Param = Params.front().normal();
                    INK_RETURN_IF(!Param || Param->IsForward || Param->IsPack || Param->DefaultValue, Invalid("operator requires one ordinary argument without a default"));
                    const auto ParamType = Resolve(Param->Type, TypePositionKind::ValueParam);
                    INK_RETURN_IF(ParamType == Session.typeTable().builtinError(), false);
                    const auto& P = Session.typeTable().get(ParamType);
                    INK_RETURN_IF(P.Kind == SemTypeKind::Reference && !P.IsConstQual, Invalid("operator argument cannot be a mutable reference"));
                    INK_RETURN_IF(Family == ProtocolFamily::Predicate && Return != Session.typeTable().builtinBool(), Invalid("comparison and containment operators must return bool"));
                }
                return true;
            }
            if (Getter || Setter)
            {
                INK_RETURN_IF(Header.IsStatic || !Fn->Receiver || Fn->Params.HasCVariadic, Invalid("subscript methods require an instance receiver and fixed parameters"));
                const bool Mutable = Fn->Receiver->Modifier == frontend::ast::RefModifierKind::Ref;
                if (Getter)
                {
                    INK_RETURN_IF(!Mutable && Fn->Receiver->Modifier != frontend::ast::RefModifierKind::ConstRef, Invalid("subscript reads require a reference receiver"));
                    INK_RETURN_IF(Return == Void, Invalid("subscript reads must return a value or reference"));
                }
                else
                {
                    INK_RETURN_IF(!Mutable || Return != Void || Fn->Params.Params.empty(), Invalid("subscript writes require a mutable receiver, a value parameter and a void result"));
                }
                return true;
            }
            const auto RequiredReceiver = Copy ? frontend::ast::RefModifierKind::ConstRef : frontend::ast::RefModifierKind::Ref;
            INK_RETURN_IF((Owner.Kind != SemDeclKind::Struct && Owner.Kind != SemDeclKind::Class) || !Fn->Body || Header.IsStatic || !Fn->Receiver || Fn->Receiver->Modifier != RequiredReceiver || Fn->Params.HasCVariadic || Header.IsAsync || Header.IsGenerator || Return != (Copy ? Info.Type : Void), Invalid("invalid owner, receiver, body or return type"));
            const auto Params = Fn->Params.Params;
            INK_RETURN_IF(!Construct && Params.size() != static_cast<std::size_t>(Assign || MoveAssign), Invalid("invalid parameter count"));
            if ((Copy || Assign) && Owner.DecodedAttrs && Owner.DecodedAttrs->IsNonCopyable)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaNonCopyableWithCopyProtocol>(Header.Origin.Source, Header.Origin.Span, Names.text(Owner.Name));
                return false;
            }
            if (Params.size() == 1U && Params.front().normal())
            {
                const auto* Param = Params.front().normal();
                const auto ParamType = Resolve(Param->Type, TypePositionKind::ValueParam);
                INK_RETURN_IF(ParamType == Session.typeTable().builtinError(), false);
                const auto& P = Session.typeTable().get(ParamType);
                if (Construct && (ParamType == Info.Type || (P.Kind == SemTypeKind::Reference && P.ElementType == Info.Type)))
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaSameTypeConstructor>(Header.Origin.Source, Header.Origin.Span, Names.text(Owner.Name));
                    return false;
                }
                INK_RETURN_IF((Assign || MoveAssign) && (P.Kind != SemTypeKind::Reference || P.IsConstQual != Assign || P.ElementType != Info.Type || Param->DefaultValue), Invalid("invalid assignment source"));
            }
            const hir::ResolvedMethodRef Ref{Header.Def, InstanceKey};
            if (Construct)
            {
                Info.HasUserConstructor = true;
            }
            else if (Init)
            {
                Hooks.push_back(Ref);
            }
            else if (Deinit)
            {
                Info.LayerDeinit = Ref;
                Info.HasUserDeinit = true;
            }
            else if (Copy)
            {
                Info.CopyCtor = Ref;
                Info.HasUserCopyCtor = true;
            }
            else if (Assign)
            {
                Info.CopyAssign = Ref;
                Info.HasUserCopyAssign = true;
            }
            else if (MoveAssign)
            {
                Info.MoveAssign = Ref;
                Info.HasUserMoveAssign = true;
            }
            return true;
        }

        struct ResolvedBaseClause
        {
                const SemDeclHeader* Header = nullptr;
                TypeId Type;
                TypeId DirectBase;
                std::vector<TypeId> DirectInterfaces;
                bool Valid = true;
        };

        TypeFlags initialNominalFlags(SemDeclKind Kind) noexcept
        {
            if (Kind == SemDeclKind::Class)
            {
                return TypeFlags::IsClass;
            }
            if (Kind == SemDeclKind::Interface)
            {
                return TypeFlags::IsInterface;
            }
            return TypeFlags::None;
        }
    } // namespace

    NominalChecker::NominalChecker(SemaSession& Session, TypeResolver& Types)
        : Session(Session),
          Types(Types)
    {
    }

    bool NominalChecker::buildInfo(const SemDeclHeader& Header, TypeId Type, TypeId DirectBase, std::span<const TypeId> DirectInterfaces, const hir::MonomorphKey* InstanceKey)
    {
        const auto* Container = Session.findExpandedContainer(Header.Def, InstanceKey);
        INK_RETURN_IF(!Container, false);
        const ScopeId MemberScope = InstanceKey != nullptr ? Container->ContainerScope : Header.LexicalScope;
        const auto* Attrs = Types.readDeclarationAttributes(Header);
        INK_RETURN_IF(!Attrs && Header.requiresAttributeDecode(), false);

        const bool Union = Header.Kind == SemDeclKind::Union;
        const bool IsInterface = Header.Kind == SemDeclKind::Interface;
        const auto& Names = core::NamePool::instance();
        const auto OwnerName = Names.text(Header.Name);
        hir::NominalTypeInfo Info{.Type = Type, .DirectBaseType = DirectBase, .DirectParentInterfaces = DirectInterfaces, .IsUnion = Union};
        if (IsInterface)
        {
            Session.storeNominalInfo(Type, Info);
            return true;
        }

        std::vector<hir::FieldMeta> Fields;
        std::vector<hir::EnumVariantMeta> Variants;
        std::vector<hir::ResolvedMethodRef> Hooks;
        if (DirectBase.valid())
        {
            if (const auto* BaseInfo = Session.layoutTable().findNominalInfo(DirectBase))
            {
                Fields.assign(BaseInfo->Fields.begin(), BaseInfo->Fields.end());
                Info.DirectFieldStartIndex = static_cast<std::uint32_t>(Fields.size());
                Hooks.assign(BaseInfo->CompleteInitHookChain.begin(), BaseInfo->CompleteInitHookChain.end());
            }
        }
        std::unordered_set<std::uint64_t> Discriminants;
        std::bitset<std::size(ProtocolMethods)> CollectionMethods;
        bool HasDefault = false;
        bool Valid = true;
        if (Header.Kind == SemDeclKind::Enum)
        {
            Info.EnumTagType = Types.enumTagType(Header);
            INK_RETURN_IF(Info.EnumTagType == Session.typeTable().builtinError(), false);
        }
        for (const auto Def : Container->OrderedDecls)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            const auto* Member = Session.findLoadedDeclHeader(Def);
            if (!Member || (Member->IsTemplate && Member->Kind != SemDeclKind::Method))
            {
                continue;
            }
            const auto Source = Member->Origin.Source;
            const auto Span = Member->Origin.Span;
            if (Member->Kind == SemDeclKind::EnumVariant)
            {
                if (!Types.resolveEnumVariant(*Member))
                {
                    Valid = false;
                    continue;
                }
                const auto* Detail = Session.findEnumVariantDetail(Def);
                INK_RETURN_IF(!Detail, false);
                const auto Bits = *Detail->Discriminant.tryGetUInt64();
                const bool Signed = hir::isSignedIntegerType(Session.typeTable().get(Info.EnumTagType));
                if (!Discriminants.insert(Bits).second)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaEnumDiscriminantDuplicate>(Source, Span, Detail->Discriminant.toDecimalString(Signed), Names.text(Member->Name));
                    Valid = false;
                }
                Variants.push_back({Def, Member->Name, Signed, Bits});
            }
            else if (Member->Kind == SemDeclKind::Field)
            {
                const auto* Raw = Session.findVarDetail(Def);
                INK_RETURN_IF(!Raw || !Raw->TypeSyntax, false);
                auto Field = *Raw;
                const bool IsConst = Field.Mutability == frontend::ast::MutabilityKind::Const;
                if (Union && IsConst)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnionConstFieldForbidden>(Source, Span, Names.text(Member->Name));
                    Valid = false;
                }
                if (Union && Field.HasInitializer && HasDefault)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnionMultipleDefaultFields>(Source, Span, OwnerName);
                    Valid = false;
                }
                HasDefault |= Field.HasInitializer;
                const auto Position = Union ? TypePositionKind::UnionField : IsConst ? TypePositionKind::StructOrClassConstField
                                                                                     : TypePositionKind::StructOrClassVarField;
                Field.Type = Types.resolveTypeNode(Field.TypeSyntax, InstanceKey != nullptr ? MemberScope : Member->LexicalScope, Member->Hygiene, Position, InstanceKey, true);
                const auto* FieldAttrs = Types.readDeclarationAttributes(*Member);
                if (Field.Type == Session.typeTable().builtinError() || (!FieldAttrs && Member->requiresAttributeDecode()))
                {
                    Valid = false;
                    continue;
                }
                Field.ExplicitAlign = FieldAttrs ? FieldAttrs->ExplicitAlign : 0U;
                Field.IsMutableAttr = FieldAttrs && FieldAttrs->IsMutableField;
                const bool Ref = Session.typeTable().get(Field.Type).Kind == SemTypeKind::Reference;
                Fields.push_back({Def, Type, Member->Name, Field.Type, Field.ExplicitAlign, IsConst, Ref, Field.IsMutableAttr});
                Session.storeVarDetail(Def, std::move(Field), InstanceKey);
            }
            else if (Member->AstDecl && Member->AstDecl->getKind() == frontend::ast::DeclKind::Func && Member->Kind != SemDeclKind::ExplicitInterfaceImplMethod)
            {
                Valid &= checkProtocolMethod(Session, Types, Header, *Member, Info, Hooks, CollectionMethods, InstanceKey, InstanceKey != nullptr ? MemberScope : Member->LexicalScope);
            }
        }
        if (Union && Fields.empty() && Valid)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaEmptyUnionBody>(Header.Origin.Source, Header.Origin.Span, OwnerName);
            return false;
        }
        INK_RETURN_IF(!Valid, false);
        Info.Fields = Fields;
        Info.EnumVariants = Variants;
        Info.CompleteInitHookChain = Hooks;
        Session.storeNominalInfo(Type, Info);
        return true;
    }

    bool NominalChecker::checkDeclarations(std::span<const SemDeclHeader* const> Declarations)
    {
        const auto& Names = core::NamePool::instance();
        std::vector<ResolvedBaseClause> Entries;
        std::unordered_map<TypeId, std::size_t> EntryByType;
        bool Valid = true;

        // 1. Collect all concrete nominal/interface declarations and resolve their base clauses.
        for (const auto* Header : Declarations)
        {
            if ((Header->Kind != SemDeclKind::Struct && Header->Kind != SemDeclKind::Class && Header->Kind != SemDeclKind::Union && Header->Kind != SemDeclKind::Enum && Header->Kind != SemDeclKind::Interface) || Header->IsOpaqueFfi)
            {
                continue;
            }
            const auto WK = Session.wellKnownItems().identify(Header->Def);
            const auto Type = WK == WellKnownItemKind::StringType ? Session.typeTable().builtinString() : Session.typeTable().internNominal(Header->Def, initialNominalFlags(Header->Kind));
            ResolvedBaseClause Entry;
            Entry.Header = Header;
            Entry.Type = Type;

            if (const auto* Container = Session.findExpandedContainer(Header->Def, nullptr); Container != nullptr && !Container->ExpandedBases.empty())
            {
                std::unordered_set<TypeId> SeenDirectInterfaces;
                const std::string_view OwnerName = Names.text(Header->Name);
                for (const ExpandedBaseItem& BaseItem : Container->ExpandedBases)
                {
                    if (!BaseItem.BaseAst || !BaseItem.BaseAst->Type)
                    {
                        continue;
                    }
                    const core::SourceRange BaseSpan = BaseItem.BaseAst->Span;
                    const TypeId BaseType = Types.resolveTypeNode(BaseItem.BaseAst->Type, Header->LexicalScope, BaseItem.Hygiene, TypePositionKind::GeneralTypeExpr, nullptr, false);
                    if (!BaseType.valid() || BaseType == Session.typeTable().builtinError())
                    {
                        Entry.Valid = false;
                        continue;
                    }
                    const auto& BaseInfo = Session.typeTable().get(BaseType);
                    const bool BaseIsClass = hir::hasTypeFlag(BaseInfo.Flags, TypeFlags::IsClass);
                    const bool BaseIsInterface = hir::hasTypeFlag(BaseInfo.Flags, TypeFlags::IsInterface);
                    if (Header->Kind == SemDeclKind::Interface)
                    {
                        if (!BaseIsInterface)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaInterfaceNonInterfaceBase>(Header->Origin.Source, BaseSpan, OwnerName, formatTypeName(Session, BaseType));
                            Entry.Valid = false;
                            continue;
                        }
                        if (!SeenDirectInterfaces.insert(BaseType).second)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaDuplicateDirectInterface>(Header->Origin.Source, BaseSpan, formatTypeName(Session, BaseType));
                            Entry.Valid = false;
                            continue;
                        }
                        Entry.DirectInterfaces.push_back(BaseType);
                    }
                    else if (Header->Kind == SemDeclKind::Class)
                    {
                        if (BaseIsClass)
                        {
                            if (Entry.DirectBase.valid())
                            {
                                Session.diagEmitter().reportError<core::DiagnosticKind::SemaMultipleBaseClasses>(Header->Origin.Source, BaseSpan, OwnerName);
                                Entry.Valid = false;
                                continue;
                            }
                            if (const auto* BaseHdr = Session.findLoadedDeclHeader(BaseInfo.NominalDef))
                            {
                                const auto* BaseAttrs = Types.readDeclarationAttributes(*BaseHdr);
                                if (BaseAttrs != nullptr && BaseAttrs->IsFinal)
                                {
                                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaInheritFinalClass>(Header->Origin.Source, BaseSpan, OwnerName, formatTypeName(Session, BaseType));
                                    Entry.Valid = false;
                                    continue;
                                }
                            }
                            Entry.DirectBase = BaseType;
                        }
                        else if (BaseIsInterface)
                        {
                            if (!SeenDirectInterfaces.insert(BaseType).second)
                            {
                                Session.diagEmitter().reportError<core::DiagnosticKind::SemaDuplicateDirectInterface>(Header->Origin.Source, BaseSpan, formatTypeName(Session, BaseType));
                                Entry.Valid = false;
                                continue;
                            }
                            Entry.DirectInterfaces.push_back(BaseType);
                        }
                        else
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaValueTypeBaseNotInterface>(Header->Origin.Source, BaseSpan, OwnerName, formatTypeName(Session, BaseType));
                            Entry.Valid = false;
                        }
                    }
                    else
                    {
                        if (!BaseIsInterface)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaValueTypeBaseNotInterface>(Header->Origin.Source, BaseSpan, OwnerName, formatTypeName(Session, BaseType));
                            Entry.Valid = false;
                            continue;
                        }
                        if (!SeenDirectInterfaces.insert(BaseType).second)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaDuplicateDirectInterface>(Header->Origin.Source, BaseSpan, formatTypeName(Session, BaseType));
                            Entry.Valid = false;
                            continue;
                        }
                        Entry.DirectInterfaces.push_back(BaseType);
                    }
                }
            }

            EntryByType[Type] = Entries.size();
            Entries.push_back(std::move(Entry));
        }

        // 2. Detect inheritance cycles (INK-S0501 for classes, INK-S0530 for interfaces) and sort base-before-derived.
        enum class VisitState : std::uint8_t
        {
            Unvisited,
            Visiting,
            Done,
        };
        std::vector<VisitState> States(Entries.size(), VisitState::Unvisited);
        std::vector<std::size_t> ActiveStack;
        std::vector<std::size_t> Ordered;
        Ordered.reserve(Entries.size());

        const auto Visit = [&](this auto&& Self, std::size_t Idx) -> void
        {
            if (States[Idx] == VisitState::Done)
            {
                return;
            }
            if (States[Idx] == VisitState::Visiting)
            {
                return;
            }
            States[Idx] = VisitState::Visiting;
            ActiveStack.push_back(Idx);

            auto CheckEdge = [&](TypeId TargetType, bool IsInterfaceEdge)
            {
                const auto It = EntryByType.find(TargetType);
                INK_RETURN_IF(It == EntryByType.end());
                const std::size_t Next = It->second;
                if (States[Next] == VisitState::Visiting)
                {
                    std::string Cycle;
                    bool Started = false;
                    for (const std::size_t Node : ActiveStack)
                    {
                        if (Node == Next)
                        {
                            Started = true;
                        }
                        if (Started)
                        {
                            if (!Cycle.empty())
                            {
                                Cycle += " -> ";
                            }
                            Cycle += formatTypeName(Session, Entries[Node].Type);
                        }
                    }
                    Cycle += " -> " + formatTypeName(Session, Entries[Next].Type);
                    const auto* Hdr = Entries[Idx].Header;
                    if (IsInterfaceEdge)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaInterfaceInheritanceCycle>(Hdr->Origin.Source, Hdr->Origin.Span, Cycle);
                    }
                    else
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaClassInheritanceCycle>(Hdr->Origin.Source, Hdr->Origin.Span, Cycle);
                    }
                    Entries[Idx].Valid = false;
                    Valid = false;
                    return;
                }
                Self(Next);
                if (!Entries[Next].Valid)
                {
                    Entries[Idx].Valid = false;
                }
            };

            if (Entries[Idx].DirectBase.valid())
            {
                CheckEdge(Entries[Idx].DirectBase, false);
            }
            for (const TypeId Iface : Entries[Idx].DirectInterfaces)
            {
                CheckEdge(Iface, Entries[Idx].Header->Kind == SemDeclKind::Interface);
            }

            ActiveStack.pop_back();
            States[Idx] = VisitState::Done;
            Ordered.push_back(Idx);
        };

        for (std::size_t I = 0U; I < Entries.size(); ++I)
        {
            Visit(I);
        }

        // 3. Build NominalTypeInfo in base-before-derived order so derived classes inherit flattened fields and init hooks.
        std::vector<TypeId> Nominals;
        for (const std::size_t Idx : Ordered)
        {
            const auto& Entry = Entries[Idx];
            const auto* Header = Entry.Header;
            if (!Entry.Valid)
            {
                Valid = false;
                continue;
            }
            QueryGuard Guard(Session.queryEngine(), QueryKey::makeType(QueryKind::NominalInfoBuild, Entry.Type), Header->Origin.Source, Header->Origin.Span);
            bool Success = Guard.enterResult() == QueryEnterResult::CacheHitCompleted;
            if (Guard.enterResult() == QueryEnterResult::Entered)
            {
                Session.queryEngine().recordDependency(QueryKey::makeDecl(QueryKind::ExpandDeclScope, Header->Def), Header->Origin.Source, Header->Origin.Span);
                const bool Built = buildInfo(*Header, Entry.Type, Entry.DirectBase, Entry.DirectInterfaces);
                Success = Guard.finish(Built ? QueryOutcome::Success : QueryOutcome::Failure) == QueryStatus::Completed;
            }
            if (Success)
            {
                Nominals.push_back(Entry.Type);
            }
            Valid &= Success;
        }

        propagateFlags(Nominals);

        // 3b. Enforce AttrRetention flags and ReadonlyShared materialization eligibility on attribute companion record structs.
        for (const TypeId Type : Nominals)
        {
            const auto& Val = Session.typeTable().get(Type);
            if (!Val.NominalDef.valid())
            {
                continue;
            }
            const AttributeDef* CompAttr = Session.findAttributeDefByCompanion(Val.NominalDef);
            if (CompAttr == nullptr)
            {
                continue;
            }
            if (const SemDeclHeader* AttrHdr = Session.findLoadedDeclHeader(CompAttr->AttrDefId))
            {
                if (SemDeclHeader* CompHdr = Session.getMutableDeclHeader(Val.NominalDef))
                {
                    CompHdr->AppliedAttrs = AttrHdr->AppliedAttrs;
                    CompHdr->DecodedAttrs = AttrHdr->DecodedAttrs;
                }
            }
            if (CompAttr->Retention == AttrRetentionKind::Comptime)
            {
                Session.typeTable().updateNominalFlags(Type, Session.typeTable().get(Type).Flags | TypeFlags::IsComptimeOnly);
            }
            else if (CompAttr->Retention == AttrRetentionKind::Runtime)
            {
                const SemDeclHeader* CompHdr = Session.findLoadedDeclHeader(Val.NominalDef);
                const core::SourceId Src = CompHdr ? CompHdr->Origin.Source : core::SourceId{};
                const core::SourceRange Spn = CompHdr ? CompHdr->Origin.Span : core::SourceRange{};
                if (Types.services().CheckReadonlySharedTypeAdmissible && !Types.services().CheckReadonlySharedTypeAdmissible(Type, Src, Spn))
                {
                    Valid = false;
                }
            }
        }

        // 4. Reject comptime-only types implementing or inheriting any interface (INK-S0531).
        for (const TypeId Type : Nominals)
        {
            const auto& Val = Session.typeTable().get(Type);
            if (!hir::hasTypeFlag(Val.Flags, TypeFlags::IsComptimeOnly))
            {
                continue;
            }
            const auto* Header = Session.findLoadedDeclHeader(Val.NominalDef);
            const auto* Info = Session.layoutTable().findNominalInfo(Type);
            if (!Header || !Info)
            {
                continue;
            }
            TypeId FirstIface;
            for (TypeId Cur = Type; Cur.valid() && !FirstIface.valid();)
            {
                const auto* CurInfo = Session.layoutTable().findNominalInfo(Cur);
                if (!CurInfo)
                {
                    break;
                }
                if (!CurInfo->DirectParentInterfaces.empty())
                {
                    FirstIface = CurInfo->DirectParentInterfaces.front();
                    break;
                }
                Cur = CurInfo->DirectBaseType;
            }
            if (FirstIface.valid())
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeOnlyInterfaceImpl>(Header->Origin.Source, Header->Origin.Span, formatTypeName(Session, Type), formatTypeName(Session, FirstIface));
                Valid = false;
            }
        }

        return Valid;
    }

    bool NominalChecker::checkNominalInstance(hir::DefId NominalDef, const hir::MonomorphKey* InstanceKey)
    {
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(NominalDef);
        const auto TypeOpt = Session.typeTable().findNominal(NominalDef, InstanceKey);
        const ExpandedContainer* Container = Session.findExpandedContainer(NominalDef, InstanceKey);
        INK_RETURN_IF(!Header || !TypeOpt || !Container, false);
        const TypeId InstType = *TypeOpt;
        const auto& Names = core::NamePool::instance();
        const std::string_view OwnerName = Names.text(Header->Name);

        // 1. Resolve direct base class & interfaces in Container->ContainerScope.
        TypeId DirectBase;
        std::vector<TypeId> DirectInterfaces;
        std::unordered_set<TypeId> SeenDirectInterfaces;
        bool Valid = true;
        for (const ExpandedBaseItem& BaseItem : Container->ExpandedBases)
        {
            if (!BaseItem.BaseAst || !BaseItem.BaseAst->Type)
            {
                continue;
            }
            const core::SourceRange BaseSpan = BaseItem.BaseAst->Span;
            const TypeId BaseType = Types.resolveTypeNode(BaseItem.BaseAst->Type, Container->ContainerScope, BaseItem.Hygiene, TypePositionKind::GeneralTypeExpr, InstanceKey, false);
            if (!BaseType.valid() || BaseType == Session.typeTable().builtinError())
            {
                Valid = false;
                continue;
            }
            const auto& BaseInfo = Session.typeTable().get(BaseType);
            const bool BaseIsClass = hir::hasTypeFlag(BaseInfo.Flags, TypeFlags::IsClass);
            const bool BaseIsInterface = hir::hasTypeFlag(BaseInfo.Flags, TypeFlags::IsInterface);
            if (Header->Kind == SemDeclKind::Interface)
            {
                if (!BaseIsInterface)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaInterfaceNonInterfaceBase>(Header->Origin.Source, BaseSpan, OwnerName, formatTypeName(Session, BaseType));
                    Valid = false;
                    continue;
                }
                if (!SeenDirectInterfaces.insert(BaseType).second)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaDuplicateDirectInterface>(Header->Origin.Source, BaseSpan, formatTypeName(Session, BaseType));
                    Valid = false;
                    continue;
                }
                DirectInterfaces.push_back(BaseType);
            }
            else if (Header->Kind == SemDeclKind::Class && BaseIsClass)
            {
                if (DirectBase.valid())
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaMultipleBaseClasses>(Header->Origin.Source, BaseSpan, OwnerName);
                    Valid = false;
                    continue;
                }
                DirectBase = BaseType;
            }
            else if (BaseIsInterface)
            {
                if (!SeenDirectInterfaces.insert(BaseType).second)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaDuplicateDirectInterface>(Header->Origin.Source, BaseSpan, formatTypeName(Session, BaseType));
                    Valid = false;
                    continue;
                }
                DirectInterfaces.push_back(BaseType);
            }
            else
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaValueTypeBaseNotInterface>(Header->Origin.Source, BaseSpan, OwnerName, formatTypeName(Session, BaseType));
                Valid = false;
            }
        }

        // 2. Build NominalTypeInfo for InstType via NominalInfoBuild query.
        {
            QueryGuard Guard(Session.queryEngine(), QueryKey::makeType(QueryKind::NominalInfoBuild, InstType), Header->Origin.Source, Header->Origin.Span);
            if (Guard.enterResult() == QueryEnterResult::Entered)
            {
                const bool Built = Valid && buildInfo(*Header, InstType, DirectBase, DirectInterfaces, InstanceKey);
                Valid &= Guard.finish(Built ? QueryOutcome::Success : QueryOutcome::Failure) == QueryStatus::Completed;
            }
            else if (Guard.enterResult() != QueryEnterResult::CacheHitCompleted)
            {
                Valid = false;
            }
        }

        if (Valid)
        {
            propagateFlags(std::span(&InstType, 1U));
            if (const AttributeDef* CompAttr = Session.findAttributeDefByCompanion(NominalDef))
            {
                if (const SemDeclHeader* AttrHdr = Session.findLoadedDeclHeader(CompAttr->AttrDefId))
                {
                    if (SemDeclHeader* CompHdr = Session.getMutableDeclHeader(NominalDef))
                    {
                        CompHdr->AppliedAttrs = AttrHdr->AppliedAttrs;
                        CompHdr->DecodedAttrs = AttrHdr->DecodedAttrs;
                    }
                }
                if (CompAttr->Retention == AttrRetentionKind::Comptime)
                {
                    Session.typeTable().updateNominalFlags(InstType, Session.typeTable().get(InstType).Flags | TypeFlags::IsComptimeOnly);
                }
                else if (CompAttr->Retention == AttrRetentionKind::Runtime)
                {
                    if (Types.services().CheckReadonlySharedTypeAdmissible && !Types.services().CheckReadonlySharedTypeAdmissible(InstType, Header->Origin.Source, Header->Origin.Span))
                    {
                        Valid = false;
                    }
                }
            }
        }

        // 3. Resolve member type aliases, non-template method signatures, and static field types in ContainerScope.
        for (const hir::DefId MemberDef : Container->OrderedDecls)
        {
            const SemDeclHeader* Member = Session.findLoadedDeclHeader(MemberDef);
            if (Member == nullptr || Member->IsTemplate)
            {
                continue;
            }
            if (Member->Kind == SemDeclKind::TypeAlias && Member->AstDecl != nullptr && Member->AstDecl->getKind() == frontend::ast::DeclKind::TypeAlias)
            {
                const auto* AliasAst = frontend::ast::cast<frontend::ast::TypeAliasDecl>(Member->AstDecl);
                const TypeId Resolved = Types.resolveTypeExpr(AliasAst->AliasedExpr, Container->ContainerScope, Member->Hygiene, TypePositionKind::GeneralTypeExpr, InstanceKey, Member->IsComptime);
                if (Resolved == Session.typeTable().builtinError())
                {
                    Valid = false;
                }
                else
                {
                    SemTypeAliasDetail Detail;
                    Detail.TargetExprSyntax = AliasAst->AliasedExpr;
                    Detail.DefinitionScope = Container->ContainerScope;
                    Detail.ResolvedTargetType = Resolved;
                    Session.storeTypeAliasDetail(MemberDef, std::move(Detail), InstanceKey);
                }
            }
            else if (Member->AstDecl != nullptr && Member->AstDecl->getKind() == frontend::ast::DeclKind::Func)
            {
                Valid &= Types.resolveFuncSignature(MemberDef, InstanceKey, Container->ContainerScope);
            }
            else if (Member->Kind == SemDeclKind::StaticField)
            {
                Valid &= Types.resolveGlobalDeclType(MemberDef, InstanceKey, Container->ContainerScope);
            }
        }

        // 4. Build hierarchy / vtable / interface tables if applicable.
        if (Valid)
        {
            Valid &= checkSingleHierarchy(InstType);
        }

        return Valid;
    }
} // namespace ink::sema
