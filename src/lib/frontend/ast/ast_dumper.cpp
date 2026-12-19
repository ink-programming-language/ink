#include "ink/frontend/ast/ast_dumper.h"
#include "ink/core/name/name_pool.h"
#include "ink/frontend/ast/ast_visitor.h"

#include <sstream>
#include <string>
#include <string_view>

namespace ink::frontend::ast
{
    namespace
    {
        class Dumper final : public DeclVisitor<Dumper>, public StmtVisitor<Dumper>, public ExprVisitor<Dumper>, public TypeVisitor<Dumper>, public PatternVisitor<Dumper>
        {
            public:
                using DeclVisitor<Dumper>::visit;
                using StmtVisitor<Dumper>::visit;
                using ExprVisitor<Dumper>::visit;
                using TypeVisitor<Dumper>::visit;
                using PatternVisitor<Dumper>::visit;

                std::string str() const
                {
                    return Out.str();
                }

                void dumpUnit(const TranslationUnit& Unit)
                {
                    Out << "(TranslationUnit";
                    for (const Decl* Item : Unit.Items)
                    {
                        Out << ' ';
                        dumpDeclPtr(Item);
                    }
                    Out << ')';
                }

                void dumpDeclPtr(const Decl* Node)
                {
                    if (Node == nullptr)
                    {
                        Out << "<null>";
                        return;
                    }
                    visit(*Node);
                }

                void dumpStmtPtr(const Stmt* Node)
                {
                    if (Node == nullptr)
                    {
                        Out << "<null>";
                        return;
                    }
                    visit(*Node);
                }

                void dumpExprPtr(const Expr* Node)
                {
                    if (Node == nullptr)
                    {
                        Out << "<null>";
                        return;
                    }
                    visit(*Node);
                }

                void dumpTypePtr(const TypeNode* Node)
                {
                    if (Node == nullptr)
                    {
                        Out << "<null>";
                        return;
                    }
                    visit(*Node);
                }

                void dumpPatternPtr(const Pattern* Node)
                {
                    if (Node == nullptr)
                    {
                        Out << "<null>";
                        return;
                    }
                    visit(*Node);
                }

                void dumpName(core::Name Value)
                {
                    Out << core::NamePool::instance().text(Value);
                }

                void dumpDeclName(const DeclName& Value)
                {
                    if (Value.Kind == DeclNameKind::Identifier)
                    {
                        dumpName(Value.Identifier);
                    }
                    else
                    {
                        dumpExprPtr(Value.Splice);
                    }
                }

                void dumpBindingName(const BindingName& Value)
                {
                    switch (Value.Kind)
                    {
                    case BindingNameKind::Identifier:
                        dumpName(Value.Identifier);
                        break;
                    case BindingNameKind::Splice:
                        dumpExprPtr(Value.Splice);
                        break;
                    case BindingNameKind::Discard:
                        Out << '_';
                        break;
                    }
                }

                void dumpBindingTarget(const BindingTarget* Target)
                {
                    if (Target == nullptr)
                    {
                        Out << "<null>";
                        return;
                    }
                    if (Target->Kind == BindingTargetKind::Name)
                    {
                        dumpBindingName(Target->Name);
                        return;
                    }
                    Out << "(TupleBinding";
                    for (const TupleBindingItem& Item : Target->Elements)
                    {
                        Out << ' ';
                        if (Item.IsRest)
                        {
                            Out << "(Rest";
                            if (Item.HasRestName)
                            {
                                Out << ' ';
                                dumpDeclName(Item.RestName);
                            }
                            Out << ')';
                        }
                        else
                        {
                            dumpBindingTarget(Item.SubTarget);
                        }
                    }
                    Out << ')';
                }

                void dumpArguments(std::span<const Argument> Args)
                {
                    for (const Argument& Arg : Args)
                    {
                        Out << ' ';
                        if (Arg.HasLabel)
                        {
                            Out << "(NamedArg ";
                            dumpDeclName(Arg.Label);
                            Out << ' ';
                            dumpExprPtr(Arg.Value);
                            Out << ')';
                        }
                        else if (Arg.IsPackExpansion)
                        {
                            Out << "(Expand ";
                            dumpExprPtr(Arg.Value);
                            Out << ')';
                        }
                        else
                        {
                            dumpExprPtr(Arg.Value);
                        }
                    }
                }

                void dumpGenericArgs(std::span<const GenericArg> Args)
                {
                    Out << '[';
                    for (std::size_t Index = 0; Index < Args.size(); ++Index)
                    {
                        if (Index > 0)
                        {
                            Out << ' ';
                        }
                        if (Args[Index].HasLabel)
                        {
                            Out << "(NamedArg ";
                            dumpDeclName(Args[Index].Label);
                            Out << ' ';
                            dumpExprPtr(Args[Index].Value);
                            Out << ')';
                        }
                        else if (Args[Index].IsPackExpansion)
                        {
                            Out << "(Expand ";
                            dumpExprPtr(Args[Index].Value);
                            Out << ')';
                        }
                        else
                        {
                            dumpExprPtr(Args[Index].Value);
                        }
                    }
                    Out << ']';
                }

                void dumpAttributes(std::span<const Attribute> Attributes)
                {
                    for (const Attribute& Attr : Attributes)
                    {
                        Out << " (Attr";
                        for (const AttrItem& Item : Attr.Items)
                        {
                            Out << " (Item ";
                            dumpTypePtr(Item.Path);
                            if (Item.HasArgs)
                            {
                                Out << " (Args";
                                dumpArguments(Item.Args);
                                Out << ')';
                            }
                            Out << ')';
                        }
                        Out << ')';
                    }
                }

                void dumpDecorators(std::span<const Decorator> Decorators)
                {
                    for (const Decorator& Deco : Decorators)
                    {
                        Out << " (Deco ";
                        dumpTypePtr(Deco.Path);
                        if (Deco.HasArgs)
                        {
                            Out << " (Args";
                            dumpArguments(Deco.Args);
                            Out << ')';
                        }
                        Out << ')';
                    }
                }

                void dumpWhereClause(const WhereClause* Where)
                {
                    if (Where == nullptr)
                    {
                        return;
                    }
                    Out << " (Where";
                    for (const Expr* Predicate : Where->Predicates)
                    {
                        Out << ' ';
                        dumpExprPtr(Predicate);
                    }
                    Out << ')';
                }

                void dumpTemplateHeader(const TemplateHeader* Header)
                {
                    if (Header == nullptr)
                    {
                        return;
                    }
                    Out << " (Template";
                    for (const TemplateParam& Param : Header->Params)
                    {
                        Out << " (TParam ";
                        dumpName(Param.Name);
                        Out << ' ';
                        dumpTypePtr(Param.Type);
                        if (Param.IsPack)
                        {
                            Out << " ...";
                        }
                        if (Param.DefaultValue != nullptr)
                        {
                            Out << " = ";
                            dumpExprPtr(Param.DefaultValue);
                        }
                        Out << ')';
                    }
                    dumpWhereClause(Header->Where);
                    Out << ')';
                }

                void dumpModifiers(const DeclModifiers& Modifiers)
                {
                    dumpAttributes(Modifiers.Attributes);
                    dumpDecorators(Modifiers.Decorators);
                    dumpTemplateHeader(Modifiers.Template);
                    if (Modifiers.Visibility != VisibilityKind::Default)
                    {
                        Out << ' ' << visibilityKindName(Modifiers.Visibility);
                    }
                    if (Modifiers.IsStatic)
                    {
                        Out << " static";
                    }
                    if (Modifiers.IsComptime)
                    {
                        Out << " comptime";
                    }
                    if (Modifiers.IsUnsafe)
                    {
                        Out << " unsafe";
                    }
                }

                void dumpParamListCore(const ParamList& Params)
                {
                    Out << "(Params";
                    for (const Param& Entry : Params.Params)
                    {
                        if (Entry.IsSplice)
                        {
                            Out << " (ParamSplice ";
                            dumpExprPtr(Entry.Splice);
                            Out << ')';
                            continue;
                        }
                        Out << " (Param";
                        if (Entry.Modifier != ParamModifierKind::None)
                        {
                            Out << ' ' << paramModifierKindName(Entry.Modifier);
                        }
                        Out << ' ';
                        dumpBindingName(Entry.Name);
                        Out << ' ';
                        dumpTypePtr(Entry.Type);
                        if (Entry.IsPack)
                        {
                            Out << " ...";
                        }
                        if (Entry.DefaultValue != nullptr)
                        {
                            Out << " = ";
                            dumpExprPtr(Entry.DefaultValue);
                        }
                        Out << ')';
                    }
                    if (Params.HasCVariadic)
                    {
                        Out << " ...";
                    }
                    Out << ')';
                }

                void dumpParamList(const ParamList& Params)
                {
                    Out << ' ';
                    dumpParamListCore(Params);
                }

                void dumpBases(std::span<const BaseType> Bases)
                {
                    if (Bases.empty())
                    {
                        return;
                    }
                    Out << " (Bases";
                    for (const BaseType& Base : Bases)
                    {
                        Out << ' ';
                        if (Base.IsPackExpansion)
                        {
                            Out << "(Expand ";
                            dumpTypePtr(Base.Type);
                            Out << ')';
                        }
                        else
                        {
                            dumpTypePtr(Base.Type);
                        }
                    }
                    Out << ')';
                }

                void dumpMetaOptions(std::span<const MetaOption> Options)
                {
                    Out << " (Options";
                    for (const MetaOption& Option : Options)
                    {
                        Out << " (";
                        dumpName(Option.Key);
                        Out << ' ';
                        dumpExprPtr(Option.Value);
                        Out << ')';
                    }
                    Out << ')';
                }

                void dumpForHeader(const ForHeader& Header)
                {
                    if (Header.IsForIn)
                    {
                        Out << "(ForIn";
                        if (Header.ForIn.RefModifier != ParamModifierKind::None)
                        {
                            Out << ' ' << paramModifierKindName(Header.ForIn.RefModifier);
                        }
                        else if (Header.ForIn.HasMutability)
                        {
                            Out << ' ' << mutabilityKindName(Header.ForIn.Mutability);
                        }
                        Out << ' ';
                        dumpBindingTarget(Header.ForIn.Target);
                        if (Header.ForIn.Type != nullptr)
                        {
                            Out << " : ";
                            dumpTypePtr(Header.ForIn.Type);
                        }
                        Out << " in ";
                        dumpExprPtr(Header.ForIn.Iterable);
                        Out << ')';
                    }
                    else
                    {
                        Out << "(ForClassic ";
                        if (Header.Classic.InitDecl != nullptr)
                        {
                            dumpDeclPtr(Header.Classic.InitDecl);
                        }
                        else
                        {
                            Out << "(Init";
                            for (const Stmt* Item : Header.Classic.InitStmts)
                            {
                                Out << ' ';
                                dumpStmtPtr(Item);
                            }
                            Out << ')';
                        }
                        Out << ' ';
                        if (Header.Classic.Condition != nullptr)
                        {
                            dumpExprPtr(Header.Classic.Condition);
                        }
                        else
                        {
                            Out << "<none>";
                        }
                        Out << " (Step";
                        for (const Stmt* Item : Header.Classic.StepStmts)
                        {
                            Out << ' ';
                            dumpStmtPtr(Item);
                        }
                        Out << "))";
                    }
                }

                void dumpDeclSpliceBranch(const DeclSpliceBranch& Branch)
                {
                    if (Branch.IsSpliceDecl)
                    {
                        dumpDeclPtr(Branch.Splice);
                        return;
                    }
                    Out << "(SpliceDecls";
                    for (const Decl* Item : Branch.Decls)
                    {
                        Out << ' ';
                        dumpDeclPtr(Item);
                    }
                    Out << ')';
                }

                void dumpComptimeStmtBranch(const ComptimeStmtBranch& Branch)
                {
                    switch (Branch.Kind)
                    {
                    case ComptimeStmtBranchKind::Block:
                        dumpStmtPtr(Branch.Block);
                        break;
                    case ComptimeStmtBranchKind::SpliceBlock:
                        dumpStmtPtr(Branch.SpliceBlock);
                        break;
                    case ComptimeStmtBranchKind::SpliceDecl:
                        dumpDeclPtr(Branch.Splice);
                        break;
                    }
                }

                void dumpQuoteToken(const QuoteToken& Entry)
                {
                    switch (Entry.Kind)
                    {
                    case QuoteTokenKind::RawToken:
                        Out << "(QRaw " << tokenizer::tokenKindName(Entry.Raw.Kind);
                        if (Entry.Raw.Identifier.valid())
                        {
                            Out << ' ';
                            dumpName(Entry.Raw.Identifier);
                        }
                        else if (!Entry.Raw.NumericRaw.empty())
                        {
                            Out << ' ' << Entry.Raw.NumericRaw;
                        }
                        Out << ')';
                        break;
                    case QuoteTokenKind::Splice:
                        Out << "(QSplice ";
                        dumpExprPtr(Entry.Splice);
                        Out << ')';
                        break;
                    case QuoteTokenKind::Substitution:
                        Out << "(QSubst ";
                        dumpExprPtr(Entry.Splice);
                        Out << ')';
                        break;
                    case QuoteTokenKind::SpliceBraceGroup:
                        Out << "(QSpliceBrace";
                        for (const QuoteToken& Child : Entry.Children)
                        {
                            Out << ' ';
                            dumpQuoteToken(Child);
                        }
                        Out << ')';
                        break;
                    case QuoteTokenKind::EscapedSpliceGroup:
                        Out << "(QEscaped " << Entry.DollarCount;
                        for (const QuoteToken& Child : Entry.Children)
                        {
                            Out << ' ';
                            dumpQuoteToken(Child);
                        }
                        Out << ')';
                        break;
                    case QuoteTokenKind::DelimitedGroup:
                        Out << "(QGroup " << quoteDelimiterKindName(Entry.Delimiter);
                        for (const QuoteToken& Child : Entry.Children)
                        {
                            Out << ' ';
                            dumpQuoteToken(Child);
                        }
                        Out << ')';
                        break;
                    }
                }

                void dumpRangeBound(const RangeBound& Bound)
                {
                    Out << '(';
                    if (Bound.Negated)
                    {
                        Out << "- ";
                    }
                    switch (Bound.Kind)
                    {
                    case RangeBoundKind::Integer:
                    case RangeBoundKind::Float:
                        Out << Bound.RawText;
                        break;
                    case RangeBoundKind::Char:
                        Out << "char:" << static_cast<std::uint32_t>(Bound.CharValue);
                        break;
                    case RangeBoundKind::Path:
                        dumpTypePtr(Bound.Path);
                        break;
                    }
                    Out << ')';
                }

                void dumpSequencePatternItems(std::span<const SequencePatternItem> Items)
                {
                    for (const SequencePatternItem& Item : Items)
                    {
                        Out << ' ';
                        if (Item.IsRest)
                        {
                            Out << "(Rest";
                            if (Item.HasMutability)
                            {
                                Out << ' ' << mutabilityKindName(Item.Mutability);
                            }
                            if (Item.HasRestName)
                            {
                                Out << ' ';
                                dumpDeclName(Item.RestName);
                            }
                            Out << ')';
                        }
                        else
                        {
                            dumpPatternPtr(Item.SubPattern);
                        }
                    }
                }

                // --- DeclVisitor ---
                void visitDirectImportDecl(const DirectImportDecl& Node)
                {
                    Out << "(DirectImport";
                    dumpAttributes(Node.Attributes);
                    for (const DottedAsName& Target : Node.Targets)
                    {
                        Out << ' ';
                        for (std::size_t Index = 0; Index < Target.Path.Segments.size(); ++Index)
                        {
                            if (Index > 0)
                            {
                                Out << '.';
                            }
                            dumpName(Target.Path.Segments[Index]);
                        }
                        if (Target.Alias.valid())
                        {
                            Out << " as ";
                            dumpName(Target.Alias);
                        }
                    }
                    Out << ')';
                }

                void visitFromImportDecl(const FromImportDecl& Node)
                {
                    Out << "(FromImport";
                    dumpAttributes(Node.Attributes);
                    if (Node.RelativeDepth > 0)
                    {
                        Out << " rel=" << Node.RelativeDepth;
                    }
                    if (!Node.ModulePath.Segments.empty())
                    {
                        Out << ' ';
                        for (std::size_t Index = 0; Index < Node.ModulePath.Segments.size(); ++Index)
                        {
                            if (Index > 0)
                            {
                                Out << '.';
                            }
                            dumpName(Node.ModulePath.Segments[Index]);
                        }
                    }
                    if (Node.IsWildcard)
                    {
                        Out << " *";
                    }
                    else
                    {
                        for (const ImportAsName& Item : Node.Items)
                        {
                            Out << ' ';
                            dumpName(Item.Name);
                            if (Item.Alias.valid())
                            {
                                Out << " as ";
                                dumpName(Item.Alias);
                            }
                        }
                    }
                    Out << ')';
                }

                void visitVarDecl(const VarDecl& Node)
                {
                    Out << "(VarDecl";
                    dumpModifiers(Node.Modifiers);
                    Out << ' ' << mutabilityKindName(Node.Mutability);
                    for (const VarBinding& Binding : Node.Bindings)
                    {
                        Out << " (Bind ";
                        dumpBindingTarget(Binding.Target);
                        if (Binding.Type != nullptr)
                        {
                            Out << " : ";
                            dumpTypePtr(Binding.Type);
                        }
                        if (Binding.Init != nullptr)
                        {
                            Out << " = ";
                            dumpExprPtr(Binding.Init);
                        }
                        Out << ')';
                    }
                    Out << ')';
                }

                void visitFuncDecl(const FuncDecl& Node)
                {
                    Out << "(FuncDecl";
                    dumpModifiers(Node.Modifiers);
                    Out << ' ';
                    dumpDeclName(Node.Name);
                    if (Node.HasSelfParam)
                    {
                        Out << " (Self " << paramModifierKindName(Node.Receiver.Modifier) << ')';
                    }
                    dumpParamList(Node.Params);
                    Out << " -> ";
                    dumpTypePtr(Node.ReturnType);
                    if (Node.Body != nullptr)
                    {
                        Out << ' ';
                        dumpStmtPtr(Node.Body);
                    }
                    else
                    {
                        Out << " ;";
                    }
                    Out << ')';
                }

                void visitCompositeTypeDecl(const CompositeTypeDecl& Node)
                {
                    Out << '(' << compositeTypeKindName(Node.TypeKind);
                    dumpModifiers(Node.Modifiers);
                    Out << ' ';
                    dumpDeclName(Node.Name);
                    dumpBases(Node.Bases);
                    if (!Node.HasBody)
                    {
                        Out << " ;";
                    }
                    else
                    {
                        Out << " (Members";
                        for (const Decl* Member : Node.Members)
                        {
                            Out << ' ';
                            dumpDeclPtr(Member);
                        }
                        Out << ')';
                    }
                    Out << ')';
                }

                void visitEnumCaseDecl(const EnumCaseDecl& Node)
                {
                    Out << "(EnumCase";
                    dumpAttributes(Node.Attributes);
                    for (const EnumVariant& Variant : Node.Variants)
                    {
                        Out << " (Variant ";
                        dumpDeclName(Variant.Name);
                        if (Variant.HasPayload)
                        {
                            Out << " (Payload";
                            for (const EnumPayloadField& Field : Variant.Payload)
                            {
                                Out << ' ';
                                if (Field.HasName)
                                {
                                    Out << '(';
                                    dumpDeclName(Field.Name);
                                    Out << " : ";
                                    dumpTypePtr(Field.Type);
                                    Out << ')';
                                }
                                else if (Field.IsPackExpansion)
                                {
                                    Out << "(Expand ";
                                    dumpTypePtr(Field.Type);
                                    Out << ')';
                                }
                                else
                                {
                                    dumpTypePtr(Field.Type);
                                }
                            }
                            Out << ')';
                        }
                        if (Variant.Discriminant != nullptr)
                        {
                            Out << " = ";
                            dumpExprPtr(Variant.Discriminant);
                        }
                        Out << ')';
                    }
                    Out << ')';
                }

                void visitInterfaceDecl(const InterfaceDecl& Node)
                {
                    Out << "(Interface";
                    dumpModifiers(Node.Modifiers);
                    Out << ' ';
                    dumpDeclName(Node.Name);
                    dumpBases(Node.Bases);
                    Out << " (Members";
                    for (const Decl* Member : Node.Members)
                    {
                        Out << ' ';
                        dumpDeclPtr(Member);
                    }
                    Out << "))";
                }

                void visitTypeAliasDecl(const TypeAliasDecl& Node)
                {
                    Out << "(TypeAlias";
                    dumpModifiers(Node.Modifiers);
                    Out << ' ';
                    dumpDeclName(Node.Name);
                    Out << " = ";
                    dumpExprPtr(Node.AliasedExpr);
                    Out << ')';
                }

                void visitInterfaceAssocTypeDecl(const InterfaceAssocTypeDecl& Node)
                {
                    Out << "(InterfaceAssoc";
                    dumpModifiers(Node.Modifiers);
                    Out << ' ';
                    dumpDeclName(Node.Name);
                    dumpBases(Node.Bases);
                    dumpWhereClause(Node.TrailingWhere);
                    if (Node.DefaultExpr != nullptr)
                    {
                        Out << " = ";
                        dumpExprPtr(Node.DefaultExpr);
                    }
                    Out << ')';
                }

                void visitAssocTypeBindingDecl(const AssocTypeBindingDecl& Node)
                {
                    Out << "(AssocBinding";
                    dumpModifiers(Node.Modifiers);
                    Out << ' ';
                    dumpDeclName(Node.Name);
                    Out << " = ";
                    dumpExprPtr(Node.TargetExpr);
                    Out << ')';
                }

                void visitExtendDecl(const ExtendDecl& Node)
                {
                    Out << "(Extend";
                    dumpModifiers(Node.Modifiers);
                    Out << ' ';
                    dumpTypePtr(Node.TargetType);
                    dumpBases(Node.Bases);
                    Out << " (Members";
                    for (const Decl* Member : Node.Members)
                    {
                        Out << ' ';
                        dumpDeclPtr(Member);
                    }
                    Out << "))";
                }

                void visitAttributeDecl(const AttributeDecl& Node)
                {
                    Out << "(AttributeDecl";
                    dumpModifiers(Node.Modifiers);
                    dumpMetaOptions(Node.Options);
                    Out << ' ';
                    dumpDeclName(Node.Name);
                    if (Node.HasParams)
                    {
                        dumpParamList(Node.Params);
                    }
                    Out << ')';
                }

                void visitDecoratorDecl(const DecoratorDecl& Node)
                {
                    Out << "(DecoratorDecl";
                    dumpModifiers(Node.Modifiers);
                    dumpMetaOptions(Node.Options);
                    Out << ' ';
                    dumpDeclName(Node.Name);
                    dumpParamList(Node.Params);
                    Out << " -> ";
                    dumpTypePtr(Node.ReturnType);
                    Out << ' ';
                    dumpStmtPtr(Node.Body);
                    Out << ')';
                }

                void visitComptimeDeclIf(const ComptimeDeclIf& Node)
                {
                    Out << "(ComptimeDeclIf " << declSlotKindName(Node.Slot) << ' ';
                    dumpExprPtr(Node.Condition);
                    Out << ' ';
                    dumpDeclSpliceBranch(Node.ThenBranch);
                    if (Node.ElseBranch.Kind == ComptimeDeclElseKind::ComptimeIf)
                    {
                        Out << " else ";
                        dumpDeclPtr(Node.ElseBranch.ComptimeIf);
                    }
                    else if (Node.ElseBranch.Kind == ComptimeDeclElseKind::Branch)
                    {
                        Out << " else ";
                        dumpDeclSpliceBranch(Node.ElseBranch.Branch);
                    }
                    Out << ')';
                }

                void visitComptimeDeclMatch(const ComptimeDeclMatch& Node)
                {
                    Out << "(ComptimeDeclMatch " << declSlotKindName(Node.Slot) << ' ';
                    dumpExprPtr(Node.Scrutinee);
                    for (const ComptimeDeclMatchArm& Arm : Node.Arms)
                    {
                        Out << ' ';
                        if (Arm.IsSplice)
                        {
                            dumpDeclPtr(Arm.Splice);
                        }
                        else
                        {
                            Out << "(Arm ";
                            dumpPatternPtr(Arm.Pat);
                            if (Arm.Guard != nullptr)
                            {
                                Out << " if ";
                                dumpExprPtr(Arm.Guard);
                            }
                            Out << " => ";
                            dumpDeclSpliceBranch(Arm.Body);
                            Out << ')';
                        }
                    }
                    Out << ')';
                }

                void visitComptimeDeclFor(const ComptimeDeclFor& Node)
                {
                    Out << "(ComptimeDeclFor " << declSlotKindName(Node.Slot);
                    if (Node.Label.valid())
                    {
                        Out << " label ";
                        dumpName(Node.Label);
                    }
                    Out << ' ';
                    dumpForHeader(Node.Header);
                    Out << ' ';
                    dumpDeclSpliceBranch(Node.Body);
                    Out << ')';
                }

                void visitComptimeBlockDecl(const ComptimeBlockDecl& Node)
                {
                    Out << "(ComptimeBlockDecl " << declSlotKindName(Node.Slot) << ' ';
                    dumpStmtPtr(Node.Body);
                    Out << ')';
                }

                void visitComptimeBreakDecl(const ComptimeBreakDecl& Node)
                {
                    Out << "(ComptimeBreakDecl " << declSlotKindName(Node.Slot);
                    if (Node.Label.valid())
                    {
                        Out << ' ';
                        dumpName(Node.Label);
                    }
                    Out << ')';
                }

                void visitComptimeContinueDecl(const ComptimeContinueDecl& Node)
                {
                    Out << "(ComptimeContinueDecl " << declSlotKindName(Node.Slot);
                    if (Node.Label.valid())
                    {
                        Out << ' ';
                        dumpName(Node.Label);
                    }
                    Out << ')';
                }

                void visitSpliceDecl(const SpliceDecl& Node)
                {
                    Out << "(SpliceDecl ";
                    dumpExprPtr(Node.Splice);
                    Out << ')';
                }

                void visitErrorDecl(const ErrorDecl&)
                {
                    Out << "(ErrorDecl)";
                }

                // --- StmtVisitor ---
                void visitDeclStmt(const DeclStmt& Node)
                {
                    Out << "(DeclStmt ";
                    dumpDeclPtr(Node.Declaration);
                    Out << ')';
                }

                void visitBlockStmt(const BlockStmt& Node)
                {
                    Out << "(Block";
                    for (const Stmt* Item : Node.Statements)
                    {
                        Out << ' ';
                        dumpStmtPtr(Item);
                    }
                    Out << ')';
                }

                void visitSpliceBlockStmt(const SpliceBlockStmt& Node)
                {
                    Out << "(SpliceBlock";
                    for (const Stmt* Item : Node.Statements)
                    {
                        Out << ' ';
                        dumpStmtPtr(Item);
                    }
                    Out << ')';
                }

                void visitExprStmt(const ExprStmt& Node)
                {
                    Out << "(ExprStmt ";
                    dumpExprPtr(Node.Expression);
                    Out << ')';
                }

                void visitAssignStmt(const AssignStmt& Node)
                {
                    Out << "(Assign " << assignOpKindName(Node.Op) << ' ';
                    dumpExprPtr(Node.Target);
                    Out << ' ';
                    dumpExprPtr(Node.Value);
                    Out << ')';
                }

                void visitIfStmt(const IfStmt& Node)
                {
                    Out << "(If ";
                    dumpExprPtr(Node.Condition);
                    Out << ' ';
                    dumpStmtPtr(Node.ThenBlock);
                    if (Node.ElseBranch != nullptr)
                    {
                        Out << " else ";
                        dumpStmtPtr(Node.ElseBranch);
                    }
                    Out << ')';
                }

                void visitComptimeIfStmt(const ComptimeIfStmt& Node)
                {
                    Out << "(ComptimeIf ";
                    dumpExprPtr(Node.Condition);
                    Out << ' ';
                    dumpComptimeStmtBranch(Node.ThenBranch);
                    switch (Node.ElseBranch.Kind)
                    {
                    case ComptimeStmtElseKind::None:
                        break;
                    case ComptimeStmtElseKind::ComptimeIf:
                        Out << " else ";
                        dumpStmtPtr(Node.ElseBranch.ComptimeIf);
                        break;
                    case ComptimeStmtElseKind::RuntimeIf:
                        Out << " else ";
                        dumpStmtPtr(Node.ElseBranch.RuntimeIf);
                        break;
                    case ComptimeStmtElseKind::Branch:
                        Out << " else ";
                        dumpComptimeStmtBranch(Node.ElseBranch.Branch);
                        break;
                    }
                    Out << ')';
                }

                void visitWhileStmt(const WhileStmt& Node)
                {
                    Out << "(While ";
                    dumpExprPtr(Node.Condition);
                    Out << ' ';
                    dumpStmtPtr(Node.Body);
                    Out << ')';
                }

                void visitDoWhileStmt(const DoWhileStmt& Node)
                {
                    Out << "(DoWhile ";
                    dumpStmtPtr(Node.Body);
                    Out << ' ';
                    dumpExprPtr(Node.Condition);
                    Out << ')';
                }

                void visitForStmt(const ForStmt& Node)
                {
                    Out << "(For ";
                    dumpForHeader(Node.Header);
                    Out << ' ';
                    dumpStmtPtr(Node.Body);
                    Out << ')';
                }

                void visitComptimeForStmt(const ComptimeForStmt& Node)
                {
                    Out << "(ComptimeFor ";
                    dumpForHeader(Node.Header);
                    Out << ' ';
                    dumpComptimeStmtBranch(Node.Body);
                    Out << ')';
                }

                void visitLabeledLoopStmt(const LabeledLoopStmt& Node)
                {
                    Out << "(Labeled ";
                    dumpName(Node.Label);
                    Out << ' ';
                    dumpStmtPtr(Node.Loop);
                    Out << ')';
                }

                void visitComptimeBlockStmt(const ComptimeBlockStmt& Node)
                {
                    Out << "(ComptimeBlock ";
                    dumpStmtPtr(Node.Body);
                    Out << ')';
                }

                void visitUnsafeBlockStmt(const UnsafeBlockStmt& Node)
                {
                    Out << "(UnsafeBlock ";
                    dumpStmtPtr(Node.Body);
                    Out << ')';
                }

                void visitMatchStmt(const MatchStmt& Node)
                {
                    Out << "(MatchStmt ";
                    dumpExprPtr(Node.Scrutinee);
                    for (const MatchStmtArm& Arm : Node.Arms)
                    {
                        Out << ' ';
                        if (Arm.IsSplice)
                        {
                            dumpDeclPtr(Arm.Splice);
                        }
                        else
                        {
                            Out << "(Arm ";
                            dumpPatternPtr(Arm.Pat);
                            if (Arm.Guard != nullptr)
                            {
                                Out << " if ";
                                dumpExprPtr(Arm.Guard);
                            }
                            Out << " => ";
                            dumpStmtPtr(Arm.Body);
                            Out << ')';
                        }
                    }
                    Out << ')';
                }

                void visitComptimeMatchStmt(const ComptimeMatchStmt& Node)
                {
                    Out << "(ComptimeMatchStmt ";
                    dumpExprPtr(Node.Scrutinee);
                    for (const ComptimeMatchStmtArm& Arm : Node.Arms)
                    {
                        Out << ' ';
                        if (Arm.IsSplice)
                        {
                            dumpDeclPtr(Arm.Splice);
                        }
                        else
                        {
                            Out << "(Arm ";
                            dumpPatternPtr(Arm.Pat);
                            if (Arm.Guard != nullptr)
                            {
                                Out << " if ";
                                dumpExprPtr(Arm.Guard);
                            }
                            Out << " => ";
                            switch (Arm.BodyKind)
                            {
                            case ComptimeMatchStmtBodyKind::Stmt:
                            case ComptimeMatchStmtBodyKind::SpliceBlock:
                                dumpStmtPtr(Arm.Body);
                                break;
                            case ComptimeMatchStmtBodyKind::SpliceDecl:
                                dumpDeclPtr(Arm.BodySplice);
                                break;
                            }
                            Out << ')';
                        }
                    }
                    Out << ')';
                }

                void visitReturnStmt(const ReturnStmt& Node)
                {
                    Out << "(Return";
                    if (Node.Value != nullptr)
                    {
                        Out << ' ';
                        dumpExprPtr(Node.Value);
                    }
                    Out << ')';
                }

                void visitBreakStmt(const BreakStmt& Node)
                {
                    Out << "(Break";
                    if (Node.Label.valid())
                    {
                        Out << ' ';
                        dumpName(Node.Label);
                    }
                    Out << ')';
                }

                void visitContinueStmt(const ContinueStmt& Node)
                {
                    Out << "(Continue";
                    if (Node.Label.valid())
                    {
                        Out << ' ';
                        dumpName(Node.Label);
                    }
                    Out << ')';
                }

                void visitComptimeBreakStmt(const ComptimeBreakStmt& Node)
                {
                    Out << "(ComptimeBreak";
                    if (Node.Label.valid())
                    {
                        Out << ' ';
                        dumpName(Node.Label);
                    }
                    Out << ')';
                }

                void visitComptimeContinueStmt(const ComptimeContinueStmt& Node)
                {
                    Out << "(ComptimeContinue";
                    if (Node.Label.valid())
                    {
                        Out << ' ';
                        dumpName(Node.Label);
                    }
                    Out << ')';
                }

                void visitDeferStmt(const DeferStmt& Node)
                {
                    Out << "(Defer ";
                    dumpStmtPtr(Node.Body);
                    Out << ')';
                }

                void visitYieldStmt(const YieldStmt& Node)
                {
                    Out << "(Yield";
                    if (Node.Value != nullptr)
                    {
                        Out << ' ';
                        dumpExprPtr(Node.Value);
                    }
                    Out << ')';
                }

                void visitErrorStmt(const ErrorStmt&)
                {
                    Out << "(ErrorStmt)";
                }

                // --- ExprVisitor ---
                void visitIntegerLiteralExpr(const IntegerLiteralExpr& Node)
                {
                    Out << "(Int " << Node.RawText << ')';
                }

                void visitFloatLiteralExpr(const FloatLiteralExpr& Node)
                {
                    Out << "(Float " << Node.RawText << ')';
                }

                void visitCharLiteralExpr(const CharLiteralExpr& Node)
                {
                    Out << "(Char " << static_cast<std::uint32_t>(Node.Value) << ')';
                }

                void visitStringLiteralExpr(const StringLiteralExpr& Node)
                {
                    Out << "(Str \"" << Node.Decoded << "\")";
                }

                void visitBoolLiteralExpr(const BoolLiteralExpr& Node)
                {
                    Out << (Node.Value ? "true" : "false");
                }

                void visitNullptrLiteralExpr(const NullptrLiteralExpr&)
                {
                    Out << "nullptr";
                }

                void visitIdentifierExpr(const IdentifierExpr& Node)
                {
                    Out << "(Id ";
                    dumpName(Node.Name);
                    Out << ')';
                }

                void visitDiscardExpr(const DiscardExpr&)
                {
                    Out << "(Discard)";
                }

                void visitSelfExpr(const SelfExpr&)
                {
                    Out << "(Self)";
                }

                void visitSuperMemberExpr(const SuperMemberExpr& Node)
                {
                    Out << "(SuperMember ";
                    dumpDeclName(Node.Member);
                    Out << ')';
                }

                void visitSuperCallExpr(const SuperCallExpr& Node)
                {
                    Out << "(SuperCall";
                    dumpArguments(Node.Args);
                    Out << ')';
                }

                void visitNewExpr(const NewExpr& Node)
                {
                    Out << "(New ";
                    if (Node.Placement != nullptr)
                    {
                        Out << "(At ";
                        dumpExprPtr(Node.Placement);
                        Out << ") ";
                    }
                    dumpTypePtr(Node.TargetType);
                    dumpArguments(Node.Args);
                    Out << ')';
                }

                void visitParenExpr(const ParenExpr& Node)
                {
                    Out << "(Paren ";
                    dumpExprPtr(Node.Inner);
                    Out << ')';
                }

                void visitTupleExpr(const TupleExpr& Node)
                {
                    Out << "(Tuple";
                    for (const TupleElement& Element : Node.Elements)
                    {
                        Out << ' ';
                        if (Element.IsPackExpansion)
                        {
                            Out << "(Expand ";
                            dumpExprPtr(Element.Value);
                            Out << ')';
                        }
                        else
                        {
                            dumpExprPtr(Element.Value);
                        }
                    }
                    Out << ')';
                }

                void visitArrayLiteralExpr(const ArrayLiteralExpr& Node)
                {
                    Out << "(Array";
                    for (const ArrayElement& Element : Node.Elements)
                    {
                        Out << ' ';
                        if (Element.IsPackExpansion)
                        {
                            Out << "(Expand ";
                            dumpExprPtr(Element.Value);
                            Out << ')';
                        }
                        else
                        {
                            dumpExprPtr(Element.Value);
                        }
                    }
                    Out << ')';
                }

                void visitArrayRepeatExpr(const ArrayRepeatExpr& Node)
                {
                    Out << "(ArrayRepeat ";
                    dumpExprPtr(Node.Value);
                    Out << ' ';
                    dumpExprPtr(Node.Count);
                    Out << ')';
                }

                void visitMapLiteralExpr(const MapLiteralExpr& Node)
                {
                    Out << "(Map";
                    for (const MapEntry& Entry : Node.Entries)
                    {
                        Out << ' ';
                        if (Entry.IsSpread)
                        {
                            Out << "(Expand ";
                            dumpExprPtr(Entry.KeyOrSpread);
                            Out << ')';
                        }
                        else
                        {
                            Out << '(';
                            dumpExprPtr(Entry.KeyOrSpread);
                            Out << " : ";
                            dumpExprPtr(Entry.Value);
                            Out << ')';
                        }
                    }
                    Out << ')';
                }

                void visitUnresolvedSpreadCollectionExpr(const UnresolvedSpreadCollectionExpr& Node)
                {
                    Out << "(SpreadCollection";
                    for (const Expr* Spread : Node.Spreads)
                    {
                        Out << ' ';
                        dumpExprPtr(Spread);
                    }
                    Out << ')';
                }

                void visitUnaryExpr(const UnaryExpr& Node)
                {
                    Out << "(Unary " << unaryOpKindName(Node.Op) << ' ';
                    dumpExprPtr(Node.Operand);
                    Out << ')';
                }

                void visitBinaryExpr(const BinaryExpr& Node)
                {
                    Out << "(Bin " << binaryOpKindName(Node.Op) << ' ';
                    dumpExprPtr(Node.Left);
                    Out << ' ';
                    dumpExprPtr(Node.Right);
                    Out << ')';
                }

                void visitRangeExpr(const RangeExpr& Node)
                {
                    Out << "(Range " << (Node.Inclusive ? "..=" : "..") << ' ';
                    if (Node.Start != nullptr)
                    {
                        dumpExprPtr(Node.Start);
                    }
                    else
                    {
                        Out << "<none>";
                    }
                    Out << ' ';
                    if (Node.End != nullptr)
                    {
                        dumpExprPtr(Node.End);
                    }
                    else
                    {
                        Out << "<none>";
                    }
                    Out << ')';
                }

                void visitTypeTestExpr(const TypeTestExpr& Node)
                {
                    Out << "(TypeTest " << (Node.Negated ? "!is" : "is") << ' ';
                    dumpExprPtr(Node.Value);
                    Out << ' ';
                    dumpTypePtr(Node.TargetType);
                    Out << ')';
                }

                void visitCallExpr(const CallExpr& Node)
                {
                    Out << (Node.IsOptional ? "(OptCall " : "(Call ");
                    dumpExprPtr(Node.Callee);
                    dumpArguments(Node.Args);
                    Out << ')';
                }

                void visitSubscriptOrGenericExpr(const SubscriptOrGenericExpr& Node)
                {
                    Out << (Node.IsOptional ? "(OptIndex " : "(Index ");
                    dumpExprPtr(Node.Target);
                    Out << ' ';
                    dumpGenericArgs(Node.Args);
                    Out << ')';
                }

                void visitPackIndexExpr(const PackIndexExpr& Node)
                {
                    Out << "(PackIndex ";
                    dumpExprPtr(Node.Target);
                    Out << ' ';
                    dumpExprPtr(Node.Index);
                    Out << ')';
                }

                void visitMemberAccessExpr(const MemberAccessExpr& Node)
                {
                    Out << (Node.IsOptional ? "(OptMember " : "(Member ");
                    dumpExprPtr(Node.Base);
                    Out << ' ';
                    dumpDeclName(Node.Member);
                    Out << ')';
                }

                void visitTupleIndexAccessExpr(const TupleIndexAccessExpr& Node)
                {
                    Out << (Node.IsOptional ? "(OptTupleIdx " : "(TupleIdx ");
                    dumpExprPtr(Node.Base);
                    Out << ' ' << Node.IndexText << ')';
                }

                void visitIfExpr(const IfExpr& Node)
                {
                    Out << (Node.IsComptime ? "(ComptimeIfExpr " : "(IfExpr ");
                    dumpExprPtr(Node.Condition);
                    Out << ' ';
                    dumpExprPtr(Node.ThenExpr);
                    Out << ' ';
                    dumpExprPtr(Node.ElseExpr);
                    Out << ')';
                }

                void visitMatchExpr(const MatchExpr& Node)
                {
                    Out << (Node.IsComptime ? "(ComptimeMatchExpr " : "(MatchExpr ");
                    dumpExprPtr(Node.Scrutinee);
                    for (const MatchExprArm& Arm : Node.Arms)
                    {
                        Out << ' ';
                        if (Arm.IsSplice)
                        {
                            dumpExprPtr(Arm.Splice);
                        }
                        else
                        {
                            Out << "(Arm ";
                            dumpPatternPtr(Arm.Pat);
                            if (Arm.Guard != nullptr)
                            {
                                Out << " if ";
                                dumpExprPtr(Arm.Guard);
                            }
                            Out << " => ";
                            dumpExprPtr(Arm.Body);
                            Out << ')';
                        }
                    }
                    Out << ')';
                }

                void visitFuncTypeExpr(const FuncTypeExpr& Node)
                {
                    Out << "(FuncTypeExpr ";
                    dumpTypePtr(Node.Type);
                    Out << ')';
                }

                void visitLambdaExpr(const LambdaExpr& Node)
                {
                    Out << "(Lambda";
                    dumpAttributes(Node.Attributes);
                    if (Node.IsComptime)
                    {
                        Out << " comptime";
                    }
                    if (Node.IsUnsafe)
                    {
                        Out << " unsafe";
                    }
                    if (Node.HasCaptures)
                    {
                        Out << " (Captures";
                        for (const CaptureItem& Cap : Node.Captures)
                        {
                            Out << " (";
                            if (Cap.Modifier != ParamModifierKind::None)
                            {
                                Out << paramModifierKindName(Cap.Modifier) << ' ';
                            }
                            if (Cap.IsSelf)
                            {
                                Out << "self";
                            }
                            else
                            {
                                dumpName(Cap.Name);
                                if (Cap.Init != nullptr)
                                {
                                    Out << " = ";
                                    dumpExprPtr(Cap.Init);
                                }
                            }
                            Out << ')';
                        }
                        Out << ')';
                    }
                    Out << " (Params";
                    for (const LambdaParam& Param : Node.Params)
                    {
                        if (Param.IsSplice)
                        {
                            Out << " (ParamSplice ";
                            dumpExprPtr(Param.Splice);
                            Out << ')';
                            continue;
                        }
                        Out << " (";
                        if (Param.Modifier != ParamModifierKind::None)
                        {
                            Out << paramModifierKindName(Param.Modifier) << ' ';
                        }
                        dumpBindingName(Param.Name);
                        if (Param.Type != nullptr)
                        {
                            Out << " : ";
                            dumpTypePtr(Param.Type);
                        }
                        if (Param.IsPack)
                        {
                            Out << " ...";
                        }
                        if (Param.DefaultValue != nullptr)
                        {
                            Out << " = ";
                            dumpExprPtr(Param.DefaultValue);
                        }
                        Out << ')';
                    }
                    Out << ')';
                    if (Node.ReturnType != nullptr)
                    {
                        Out << " -> ";
                        dumpTypePtr(Node.ReturnType);
                    }
                    Out << ' ';
                    if (Node.BlockBody != nullptr)
                    {
                        dumpStmtPtr(Node.BlockBody);
                    }
                    else
                    {
                        dumpExprPtr(Node.ExprBody);
                    }
                    Out << ')';
                }

                void visitComptimeExpr(const ComptimeExpr& Node)
                {
                    Out << "(Comptime ";
                    dumpExprPtr(Node.Inner);
                    Out << ')';
                }

                void visitForwardExpr(const ForwardExpr& Node)
                {
                    Out << "(Forward ";
                    dumpExprPtr(Node.Inner);
                    Out << ')';
                }

                void visitUnsafeExpr(const UnsafeExpr& Node)
                {
                    Out << "(Unsafe ";
                    dumpExprPtr(Node.Inner);
                    Out << ')';
                }

                void visitSpliceExpr(const SpliceExpr& Node)
                {
                    Out << "(Splice";
                    if (Node.isQuoteSubstitution())
                    {
                        Out << '@' << Node.SubstitutionOwner << '#' << Node.SubstitutionIndex;
                    }
                    Out << ' ';
                    dumpExprPtr(Node.Inner);
                    Out << ')';
                }

                void visitQuoteExpr(const QuoteExpr& Node)
                {
                    Out << "(Quote";
                    if (Node.KindExpr != nullptr)
                    {
                        Out << " [";
                        dumpExprPtr(Node.KindExpr);
                        Out << ']';
                    }
                    for (const QuoteToken& Entry : Node.Tokens)
                    {
                        Out << ' ';
                        dumpQuoteToken(Entry);
                    }
                    Out << ')';
                }

                void visitErrorExpr(const ErrorExpr&)
                {
                    Out << "(ErrorExpr)";
                }

                // --- TypeVisitor ---
                void visitPointerType(const PointerType& Node)
                {
                    Out << (Node.IsConst ? "(Pointer const " : "(Pointer ");
                    dumpTypePtr(Node.Inner);
                    Out << ')';
                }

                void visitReferenceType(const ReferenceType& Node)
                {
                    Out << (Node.IsConst ? "(Reference const " : "(Reference ");
                    dumpTypePtr(Node.Inner);
                    Out << ')';
                }

                void dumpTypeSegmentSuffixes(std::span<const TypeSegmentSuffix> Suffixes)
                {
                    for (const TypeSegmentSuffix& Suffix : Suffixes)
                    {
                        if (Suffix.Kind == TypeSegmentSuffixKind::GenericArgs)
                        {
                            dumpGenericArgs(Suffix.Args);
                        }
                        else
                        {
                            Out << "...[";
                            dumpExprPtr(Suffix.Index);
                            Out << ']';
                        }
                    }
                }

                void dumpTypeSegment(const TypeSegment& Segment)
                {
                    dumpDeclName(Segment.Name);
                    dumpTypeSegmentSuffixes(Segment.Suffixes);
                }

                void visitNamedType(const NamedType& Node)
                {
                    Out << "(NamedType";
                    for (const TypeSegment& Segment : Node.Segments)
                    {
                        Out << ' ';
                        dumpTypeSegment(Segment);
                    }
                    Out << ')';
                }

                void visitFuncType(const FuncType& Node)
                {
                    Out << "(FuncType";
                    dumpAttributes(Node.Attributes);
                    if (Node.IsUnsafe)
                    {
                        Out << " unsafe";
                    }
                    if (Node.Spelling == FuncTypeSpelling::FuncPtr)
                    {
                        Out << " func_ptr";
                    }
                    Out << " (Params";
                    for (const FuncTypeParam& Param : Node.Params)
                    {
                        Out << " (";
                        if (Param.Modifier != ParamModifierKind::None)
                        {
                            Out << paramModifierKindName(Param.Modifier) << ' ';
                        }
                        dumpTypePtr(Param.Type);
                        if (Param.IsPackExpansion)
                        {
                            Out << " ...";
                        }
                        Out << ')';
                    }
                    if (Node.HasCVariadic)
                    {
                        Out << " ...";
                    }
                    Out << ") -> ";
                    dumpTypePtr(Node.ReturnType);
                    Out << ')';
                }

                void visitParenType(const ParenType& Node)
                {
                    Out << "(ParenType ";
                    dumpExprPtr(Node.Inner);
                    dumpTypeSegmentSuffixes(Node.Suffixes);
                    for (const TypeSegment& Segment : Node.TailSegments)
                    {
                        Out << ' ';
                        dumpTypeSegment(Segment);
                    }
                    Out << ')';
                }

                void visitErrorType(const ErrorType&)
                {
                    Out << "(ErrorType)";
                }

                // --- PatternVisitor ---
                void visitOrPattern(const OrPattern& Node)
                {
                    Out << "(OrPat";
                    for (const Pattern* Alt : Node.Alternatives)
                    {
                        Out << ' ';
                        dumpPatternPtr(Alt);
                    }
                    Out << ')';
                }

                void visitWildcardPattern(const WildcardPattern&)
                {
                    Out << "(Wildcard)";
                }

                void visitBindingPattern(const BindingPattern& Node)
                {
                    Out << "(BindPat";
                    if (Node.HasMutability)
                    {
                        Out << ' ' << mutabilityKindName(Node.Mutability);
                    }
                    Out << ' ';
                    dumpBindingName(Node.Name);
                    if (Node.Type != nullptr)
                    {
                        Out << " : ";
                        dumpTypePtr(Node.Type);
                    }
                    Out << ')';
                }

                void visitLiteralPattern(const LiteralPattern& Node)
                {
                    Out << "(LitPat ";
                    if (Node.Negated)
                    {
                        Out << "- ";
                    }
                    switch (Node.LiteralKind)
                    {
                    case LiteralPatternKind::Integer:
                    case LiteralPatternKind::Float:
                        Out << Node.RawText;
                        break;
                    case LiteralPatternKind::Char:
                        Out << "char:" << static_cast<std::uint32_t>(Node.CharValue);
                        break;
                    case LiteralPatternKind::String:
                        Out << '"' << Node.StringDecoded << '"';
                        break;
                    case LiteralPatternKind::Bool:
                        Out << (Node.BoolValue ? "true" : "false");
                        break;
                    case LiteralPatternKind::Nullptr:
                        Out << "nullptr";
                        break;
                    case LiteralPatternKind::NegatedPath:
                        dumpTypePtr(Node.NegatedPath);
                        break;
                    }
                    Out << ')';
                }

                void visitRangePattern(const RangePattern& Node)
                {
                    Out << "(RangePat " << (Node.Inclusive ? "..=" : "..") << ' ';
                    if (Node.Start != nullptr)
                    {
                        dumpRangeBound(*Node.Start);
                    }
                    else
                    {
                        Out << "<none>";
                    }
                    Out << ' ';
                    if (Node.End != nullptr)
                    {
                        dumpRangeBound(*Node.End);
                    }
                    else
                    {
                        Out << "<none>";
                    }
                    Out << ')';
                }

                void visitPathPattern(const PathPattern& Node)
                {
                    Out << "(PathPat ";
                    dumpTypePtr(Node.Path);
                    if (Node.HasArgs)
                    {
                        Out << " (Args";
                        for (const PatternArg& Arg : Node.Args.Args)
                        {
                            Out << ' ';
                            if (Arg.IsRest)
                            {
                                Out << "(Rest";
                                if (Arg.HasMutability)
                                {
                                    Out << ' ' << mutabilityKindName(Arg.Mutability);
                                }
                                if (Arg.HasRestName)
                                {
                                    Out << ' ';
                                    dumpDeclName(Arg.RestName);
                                }
                                Out << ')';
                            }
                            else if (Arg.HasLabel)
                            {
                                Out << '(';
                                dumpDeclName(Arg.Label);
                                Out << " = ";
                                dumpPatternPtr(Arg.SubPattern);
                                Out << ')';
                            }
                            else
                            {
                                dumpPatternPtr(Arg.SubPattern);
                            }
                        }
                        Out << ')';
                    }
                    Out << ')';
                }

                void visitArrayPattern(const ArrayPattern& Node)
                {
                    Out << "(ArrayPat";
                    dumpSequencePatternItems(Node.Items);
                    Out << ')';
                }

                void visitTuplePattern(const TuplePattern& Node)
                {
                    Out << "(TuplePat";
                    dumpSequencePatternItems(Node.Items);
                    Out << ')';
                }

                void visitParenPattern(const ParenPattern& Node)
                {
                    Out << "(ParenPat ";
                    dumpPatternPtr(Node.Inner);
                    Out << ')';
                }

                void visitErrorPattern(const ErrorPattern&)
                {
                    Out << "(ErrorPat)";
                }

            private:
                std::ostringstream Out;
        };
    } // namespace

    std::string dumpAst(const TranslationUnit& Unit)
    {
        Dumper Instance;
        Instance.dumpUnit(Unit);
        return Instance.str();
    }

    std::string dumpDecl(const Decl& Node)
    {
        Dumper Instance;
        Instance.visit(Node);
        return Instance.str();
    }

    std::string dumpStmt(const Stmt& Node)
    {
        Dumper Instance;
        Instance.visit(Node);
        return Instance.str();
    }

    std::string dumpExpr(const Expr& Node)
    {
        Dumper Instance;
        Instance.visit(Node);
        return Instance.str();
    }

    std::string dumpType(const TypeNode& Node)
    {
        Dumper Instance;
        Instance.visit(Node);
        return Instance.str();
    }

    std::string dumpPattern(const Pattern& Node)
    {
        Dumper Instance;
        Instance.visit(Node);
        return Instance.str();
    }

    std::string dumpParamList(const ParamList& Params)
    {
        Dumper Instance;
        Instance.dumpParamListCore(Params);
        return Instance.str();
    }
} // namespace ink::frontend::ast
