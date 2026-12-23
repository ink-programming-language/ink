#include "ink/frontend/ast/ast_dumper.h"
#include "ink/core/name/name_pool.h"
#include "ink/frontend/ast/ast_visitor.h"

#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace ink::frontend::ast
{
    namespace
    {
        class Dumper final : public DeclVisitor<Dumper>, public StmtVisitor<Dumper>, public ExprVisitor<Dumper>, public TypeVisitor<Dumper>
        {
            public:
                using DeclVisitor<Dumper>::visit;
                using StmtVisitor<Dumper>::visit;
                using ExprVisitor<Dumper>::visit;
                using TypeVisitor<Dumper>::visit;

                std::string takeString()
                {
                    return std::move(Out).str();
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
                    // Left-associative and postfix chains can be arbitrarily long
                    // even with a shallow parser stack. Defer their suffixes on
                    // the heap. Nested lists drain only their own work.
                    const std::size_t Base = Pending.size();
                    Pending.emplace_back(Node);
                    while (Pending.size() > Base)
                    {
                        const ExprPart Part = Pending.back();
                        Pending.pop_back();
                        std::visit([this](auto Value)
                                   {
                                       dumpPart(Value);
                                   },
                                   Part);
                    }
                }

                void dumpPart(const Expr* Node)
                {
                    if (Node == nullptr)
                    {
                        Out << "<null>";
                        return;
                    }
                    visit(*Node);
                }

                void dumpPart(char Character)
                {
                    Out << Character;
                }

                void dumpPart(const CallExpr* Call)
                {
                    dumpArguments(Call->Args);
                }

                void dumpPart(const SubscriptOrGenericExpr* Subscript)
                {
                    dumpGenericArgs(Subscript->Args);
                }

                void dumpPart(const DeclName* Member)
                {
                    dumpDeclName(*Member);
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
                        dumpExprPtr(Value.DynamicIdent);
                    }
                }

                void dumpBindingName(const BindingName& Value)
                {
                    switch (Value.Kind)
                    {
                    case BindingNameKind::Identifier:
                        dumpName(Value.Identifier);
                        break;
                    case BindingNameKind::DynamicIdent:
                        dumpExprPtr(Value.DynamicIdent);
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

                void dumpArgument(const Argument& Arg)
                {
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

                void dumpArguments(std::span<const Argument> Args)
                {
                    for (const Argument& Arg : Args)
                    {
                        Out << ' ';
                        dumpArgument(Arg);
                    }
                }

                void dumpGenericArgs(std::span<const GenericArg> Args)
                {
                    Out << '[';
                    if (!Args.empty())
                    {
                        dumpArgument(Args.front());
                        dumpArguments(Args.subspan(1));
                    }
                    Out << ']';
                }

                void dumpMetaPath(const MetaPath& Path)
                {
                    Out << "(MetaPath";
                    for (const DeclName& Seg : Path.Segments)
                    {
                        Out << ' ';
                        dumpDeclName(Seg);
                    }
                    if (Path.HasGenericArgs)
                    {
                        Out << ' ';
                        dumpGenericArgs(Path.GenericArgs);
                    }
                    Out << ')';
                }

                void dumpAttributes(std::span<const Attribute> Attributes)
                {
                    for (const Attribute& Attr : Attributes)
                    {
                        Out << " (Attr";
                        for (const AttrItem& Item : Attr.Items)
                        {
                            Out << " (Item ";
                            dumpMetaPath(Item.Path);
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
                        dumpMetaPath(Deco.Path);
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
                    for (const WhereItem& Item : Where->Items)
                    {
                        Out << ' ';
                        if (Item.IsPackExpansion)
                        {
                            Out << "(Expand ";
                            dumpExprPtr(Item.Predicate);
                            Out << ')';
                        }
                        else
                        {
                            dumpExprPtr(Item.Predicate);
                        }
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
                        if (Param.IsSplice)
                        {
                            Out << (Param.IsSplicePackExpansion ? " (TParamSplicePack " : " (TParamSplice ");
                            dumpExprPtr(Param.Splice);
                            Out << ')';
                            continue;
                        }
                        Out << " (TParam ";
                        dumpDeclName(Param.Name);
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
                    dumpTemplateHeader(Modifiers.Template);
                    dumpDecorators(Modifiers.Decorators);
                    dumpAttributes(Modifiers.Attributes);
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
                    if (Modifiers.IsAsync)
                    {
                        Out << " async";
                    }
                    if (Modifiers.IsGenerator)
                    {
                        Out << " generator";
                    }
                }

                void dumpParamListCore(const ParamList& Params)
                {
                    Out << "(Params";
                    for (const Param& Entry : Params.Params)
                    {
                        if (Entry.IsSplice)
                        {
                            Out << (Entry.IsSplicePackExpansion ? " (ParamSplicePack " : " (ParamSplice ");
                            dumpExprPtr(Entry.Splice);
                            Out << ')';
                            continue;
                        }
                        Out << " (Param";
                        if (Entry.IsForward)
                        {
                            Out << " forward";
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

                void dumpBaseType(const BaseType& Base)
                {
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

                void dumpComptimeBaseBranch(const ComptimeBaseBranch& Branch)
                {
                    if (Branch.IsSpliceBlock)
                    {
                        Out << "(SpliceBases";
                        for (const BaseItem& Item : Branch.Items)
                        {
                            Out << ' ';
                            dumpBaseItem(Item);
                        }
                        Out << ')';
                    }
                    else
                    {
                        dumpBaseType(Branch.SingleBase);
                    }
                }

                void dumpBaseItem(const BaseItem& Item)
                {
                    if (Item.Kind == BaseItemKind::BaseType)
                    {
                        dumpBaseType(Item.Base);
                        return;
                    }
                    const ComptimeBaseIf* Cond = Item.ComptimeIf;
                    if (Cond == nullptr)
                    {
                        Out << "<null>";
                        return;
                    }
                    Out << "(ComptimeBaseIf ";
                    dumpExprPtr(Cond->Condition);
                    Out << ' ';
                    dumpComptimeBaseBranch(Cond->ThenBranch);
                    for (const ComptimeBaseElifBranch& Elif : Cond->ElifBranches)
                    {
                        Out << " elif ";
                        dumpExprPtr(Elif.Condition);
                        Out << ' ';
                        dumpComptimeBaseBranch(Elif.Branch);
                    }
                    if (Cond->HasElse)
                    {
                        Out << " else ";
                        dumpComptimeBaseBranch(Cond->ElseBranch);
                    }
                    Out << ')';
                }

                void dumpBases(std::span<const BaseItem> Bases)
                {
                    if (Bases.empty())
                    {
                        return;
                    }
                    Out << " (Bases";
                    for (const BaseItem& Base : Bases)
                    {
                        Out << ' ';
                        dumpBaseItem(Base);
                    }
                    Out << ')';
                }

                void dumpInitExprHeader(const InitExprHeader& Header)
                {
                    if (Header.InitDecl == nullptr && Header.InitStmts.empty())
                    {
                        dumpExprPtr(Header.Condition);
                        return;
                    }
                    Out << "(InitCond ";
                    if (Header.InitDecl != nullptr)
                    {
                        dumpDeclPtr(Header.InitDecl);
                    }
                    else
                    {
                        Out << "(Init";
                        for (const Stmt* Item : Header.InitStmts)
                        {
                            Out << ' ';
                            dumpStmtPtr(Item);
                        }
                        Out << ')';
                    }
                    Out << ' ';
                    dumpExprPtr(Header.Condition);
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
                        if (Header.ForIn.RefModifier != RefModifierKind::None)
                        {
                            Out << ' ' << refModifierKindName(Header.ForIn.RefModifier);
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

                void dumpString(std::string_view Text, tokenizer::StringMode Mode)
                {
                    switch (Mode)
                    {
                    case tokenizer::StringMode::RawSingleLine:
                        Out << "raw ";
                        break;
                    case tokenizer::StringMode::EscapedMultiline:
                        Out << "multiline ";
                        break;
                    case tokenizer::StringMode::RawMultiline:
                        Out << "raw multiline ";
                        break;
                    case tokenizer::StringMode::EscapedSingleLine:
                        break;
                    }
                    Out << '"';
                    constexpr std::string_view Hex = "0123456789ABCDEF";
                    for (char Character : Text)
                    {
                        const auto Byte = static_cast<unsigned char>(Character);
                        switch (Byte)
                        {
                        case '"':
                            Out << "\\\"";
                            break;
                        case '\\':
                            Out << "\\\\";
                            break;
                        case '\n':
                            Out << "\\n";
                            break;
                        case '\r':
                            Out << "\\r";
                            break;
                        case '\t':
                            Out << "\\t";
                            break;
                        default:
                            if (Byte < 0x20 || Byte == 0x7f)
                            {
                                Out << "\\x" << Hex[Byte >> 4] << Hex[Byte & 0x0f];
                            }
                            else
                            {
                                Out << Character;
                            }
                            break;
                        }
                    }
                    Out << '"';
                }

                void dumpChar(char32_t Value, bool Raw)
                {
                    if (Raw)
                    {
                        Out << "raw ";
                    }
                    Out << static_cast<std::uint32_t>(Value);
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
                        else if (Entry.Raw.Kind == tokenizer::TokenKind::StringLiteral)
                        {
                            Out << ' ';
                            dumpString(Entry.Raw.StringDecoded, Entry.Raw.StringMode);
                        }
                        else if (Entry.Raw.Kind == tokenizer::TokenKind::CharLiteral)
                        {
                            Out << ' ';
                            dumpChar(Entry.Raw.CharValue, Entry.Raw.CharRaw);
                        }
                        Out << ')';
                        break;
                    case QuoteTokenKind::Splice:
                        Out << "(QSplice ";
                        dumpExprPtr(Entry.Splice);
                        Out << ')';
                        break;
                    case QuoteTokenKind::DynamicIdent:
                        Out << "(QDynIdent ";
                        dumpExprPtr(Entry.Splice);
                        Out << ')';
                        break;
                    case QuoteTokenKind::Substitution:
                        Out << (Entry.IsDynamicIdent ? "(QSubstDyn " : "(QSubst ");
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
                        Out << (Entry.IsDynamicIdent ? "(QEscapedDyn " : "(QEscaped ") << Entry.DollarCount;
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
                    if (Node.ExplicitInterfaceQualifier != nullptr)
                    {
                        Out << " (IfaceQual ";
                        dumpTypePtr(Node.ExplicitInterfaceQualifier);
                        Out << ')';
                    }
                    Out << ' ';
                    dumpDeclName(Node.Name);
                    if (Node.HasSelfParam)
                    {
                        Out << " (Self " << refModifierKindName(Node.Receiver.Modifier) << ')';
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

                void visitExtendDecl(const ExtendDecl& Node)
                {
                    Out << "(Extend";
                    dumpModifiers(Node.Modifiers);
                    Out << ' ';
                    dumpTypePtr(Node.TargetType);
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
                    Out << "(ComptimeDeclIf " << declSlotKindName(Node.Slot);
                    dumpAttributes(Node.Attributes);
                    Out << ' ';
                    dumpExprPtr(Node.Condition);
                    Out << ' ';
                    dumpDeclSpliceBranch(Node.ThenBranch);
                    for (const ComptimeDeclElifBranch& Elif : Node.ElifBranches)
                    {
                        Out << " elif ";
                        dumpExprPtr(Elif.Condition);
                        Out << ' ';
                        dumpDeclSpliceBranch(Elif.Branch);
                    }
                    if (Node.ElseBranch.Kind == ComptimeDeclElseKind::Branch)
                    {
                        Out << " else ";
                        dumpDeclSpliceBranch(Node.ElseBranch.Branch);
                    }
                    Out << ')';
                }

                void visitComptimeDeclFor(const ComptimeDeclFor& Node)
                {
                    Out << "(ComptimeDeclFor " << declSlotKindName(Node.Slot);
                    dumpAttributes(Node.Attributes);
                    if (Node.Label.valid())
                    {
                        Out << " label ";
                        dumpDeclName(Node.Label);
                    }
                    Out << ' ';
                    dumpForHeader(Node.Header);
                    Out << ' ';
                    dumpDeclSpliceBranch(Node.Body);
                    Out << ')';
                }

                void visitComptimeBlockDecl(const ComptimeBlockDecl& Node)
                {
                    Out << "(ComptimeBlockDecl " << declSlotKindName(Node.Slot);
                    dumpAttributes(Node.Attributes);
                    Out << ' ';
                    dumpStmtPtr(Node.Body);
                    Out << ')';
                }

                void visitComptimeBreakDecl(const ComptimeBreakDecl& Node)
                {
                    Out << "(ComptimeBreakDecl " << declSlotKindName(Node.Slot);
                    if (Node.Label.valid())
                    {
                        Out << ' ';
                        dumpDeclName(Node.Label);
                    }
                    Out << ')';
                }

                void visitComptimeContinueDecl(const ComptimeContinueDecl& Node)
                {
                    Out << "(ComptimeContinueDecl " << declSlotKindName(Node.Slot);
                    if (Node.Label.valid())
                    {
                        Out << ' ';
                        dumpDeclName(Node.Label);
                    }
                    Out << ')';
                }

                void visitSpliceDecl(const SpliceDecl& Node)
                {
                    Out << (Node.IsPackExpansion ? "(SplicePackDecl" : "(SpliceDecl");
                    dumpAttributes(Node.Attributes);
                    Out << ' ';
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
                    dumpInitExprHeader(Node.Header);
                    Out << ' ';
                    dumpStmtPtr(Node.ThenBlock);
                    for (const IfStmtElifBranch& Elif : Node.ElifBranches)
                    {
                        Out << " elif ";
                        dumpInitExprHeader(Elif.Header);
                        Out << ' ';
                        dumpStmtPtr(Elif.ThenBlock);
                    }
                    if (Node.ElseBlock != nullptr)
                    {
                        Out << " else ";
                        dumpStmtPtr(Node.ElseBlock);
                    }
                    Out << ')';
                }

                void visitComptimeIfStmt(const ComptimeIfStmt& Node)
                {
                    Out << "(ComptimeIf ";
                    dumpExprPtr(Node.Condition);
                    Out << ' ';
                    dumpComptimeStmtBranch(Node.ThenBranch);
                    for (const ComptimeStmtElifBranch& Elif : Node.ElifBranches)
                    {
                        Out << " elif ";
                        dumpExprPtr(Elif.Condition);
                        Out << ' ';
                        dumpComptimeStmtBranch(Elif.Branch);
                    }
                    if (Node.ElseBranch.Kind == ComptimeStmtElseKind::Branch)
                    {
                        Out << " else ";
                        dumpComptimeStmtBranch(Node.ElseBranch.Branch);
                    }
                    Out << ')';
                }

                void visitSwitchStmt(const SwitchStmt& Node)
                {
                    Out << "(Switch ";
                    dumpInitExprHeader(Node.Header);
                    for (const SwitchArm& Arm : Node.Arms)
                    {
                        Out << ' ';
                        if (Arm.IsDefault)
                        {
                            Out << "(Default ";
                            dumpStmtPtr(Arm.Body);
                            Out << ')';
                        }
                        else
                        {
                            Out << "(Case";
                            for (const Expr* Item : Arm.CaseItems)
                            {
                                Out << ' ';
                                dumpExprPtr(Item);
                            }
                            Out << ' ';
                            dumpStmtPtr(Arm.Body);
                            Out << ')';
                        }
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
                    Out << (Node.IsAwait ? "(ForAwait " : "(For ");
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

                void visitLabeledStmt(const LabeledStmt& Node)
                {
                    Out << "(Labeled ";
                    dumpDeclName(Node.Label);
                    Out << ' ';
                    dumpStmtPtr(Node.Body);
                    Out << ')';
                }

                void visitComptimeBlockStmt(const ComptimeBlockStmt& Node)
                {
                    Out << "(ComptimeBlock";
                    dumpAttributes(Node.Attributes);
                    Out << ' ';
                    dumpStmtPtr(Node.Body);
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
                        dumpDeclName(Node.Label);
                    }
                    Out << ')';
                }

                void visitContinueStmt(const ContinueStmt& Node)
                {
                    Out << "(Continue";
                    if (Node.Label.valid())
                    {
                        Out << ' ';
                        dumpDeclName(Node.Label);
                    }
                    Out << ')';
                }

                void visitComptimeBreakStmt(const ComptimeBreakStmt& Node)
                {
                    Out << "(ComptimeBreak";
                    if (Node.Label.valid())
                    {
                        Out << ' ';
                        dumpDeclName(Node.Label);
                    }
                    Out << ')';
                }

                void visitComptimeContinueStmt(const ComptimeContinueStmt& Node)
                {
                    Out << "(ComptimeContinue";
                    if (Node.Label.valid())
                    {
                        Out << ' ';
                        dumpDeclName(Node.Label);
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

                void visitSplicePackStmt(const SplicePackStmt& Node)
                {
                    Out << "(SplicePackStmt ";
                    dumpExprPtr(Node.Splice);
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
                    Out << "(Char ";
                    dumpChar(Node.Value, Node.Raw);
                    Out << ')';
                }

                void visitStringLiteralExpr(const StringLiteralExpr& Node)
                {
                    Out << "(Str ";
                    dumpString(Node.Decoded, Node.Mode);
                    Out << ')';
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

                void visitDynamicIdentExpr(const DynamicIdentExpr& Node)
                {
                    Out << "(DynIdent";
                    if (Node.isQuoteSubstitution())
                    {
                        Out << '@' << Node.SubstitutionOwner << '#' << Node.SubstitutionIndex;
                    }
                    Out << ' ';
                    dumpExprPtr(Node.NameExpr);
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
                    for (const SpreadItem& Spread : Node.Spreads)
                    {
                        Out << ' ';
                        dumpExprPtr(Spread.Value);
                    }
                    Out << ')';
                }

                void visitUnaryExpr(const UnaryExpr& Node)
                {
                    Out << "(Unary " << unaryOpKindName(Node.Op) << ' ';
                    Pending.emplace_back(')');
                    Pending.emplace_back(Node.Operand);
                }

                void visitAwaitExpr(const AwaitExpr& Node)
                {
                    Out << "(Await ";
                    Pending.emplace_back(')');
                    Pending.emplace_back(Node.Operand);
                }

                void visitBinaryExpr(const BinaryExpr& Node)
                {
                    Out << "(Bin " << binaryOpKindName(Node.Op) << ' ';
                    Pending.emplace_back(')');
                    Pending.emplace_back(Node.Right);
                    Pending.emplace_back(' ');
                    Pending.emplace_back(Node.Left);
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
                    Pending.emplace_back(')');
                    Pending.emplace_back(&Node);
                    Pending.emplace_back(Node.Callee);
                }

                void visitSubscriptOrGenericExpr(const SubscriptOrGenericExpr& Node)
                {
                    Out << (Node.IsOptional ? "(OptIndex " : "(Index ");
                    Pending.emplace_back(')');
                    Pending.emplace_back(&Node);
                    Pending.emplace_back(' ');
                    Pending.emplace_back(Node.Target);
                }

                void visitPackIndexExpr(const PackIndexExpr& Node)
                {
                    Out << "(PackIndex ";
                    Pending.emplace_back(')');
                    Pending.emplace_back(Node.Index);
                    Pending.emplace_back(' ');
                    Pending.emplace_back(Node.Target);
                }

                void visitMemberAccessExpr(const MemberAccessExpr& Node)
                {
                    switch (Node.AccessKind)
                    {
                    case MemberAccessKind::Dot:
                        Out << "(Member ";
                        break;
                    case MemberAccessKind::Arrow:
                        Out << "(ArrowMember ";
                        break;
                    case MemberAccessKind::QuestionDot:
                        Out << "(OptMember ";
                        break;
                    }
                    Pending.emplace_back(')');
                    Pending.emplace_back(&Node.Member);
                    Pending.emplace_back(' ');
                    Pending.emplace_back(Node.Base);
                }

                void visitIfExpr(const IfExpr& Node)
                {
                    Out << (Node.IsComptime ? "(ComptimeIfExpr " : "(IfExpr ");
                    dumpExprPtr(Node.Condition);
                    Out << ' ';
                    dumpExprPtr(Node.ThenExpr);
                    for (const IfExprElifBranch& Elif : Node.ElifBranches)
                    {
                        Out << " elif ";
                        dumpExprPtr(Elif.Condition);
                        Out << ' ';
                        dumpExprPtr(Elif.ThenExpr);
                    }
                    Out << ' ';
                    dumpExprPtr(Node.ElseExpr);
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
                    if (Node.IsAsync)
                    {
                        Out << " async";
                    }
                    if (Node.HasCaptures)
                    {
                        Out << " (Captures";
                        for (const CaptureItem& Cap : Node.Captures)
                        {
                            Out << " (";
                            if (Cap.Modifier != RefModifierKind::None)
                            {
                                Out << refModifierKindName(Cap.Modifier) << ' ';
                            }
                            if (Cap.IsSelf)
                            {
                                Out << "self";
                            }
                            else
                            {
                                dumpDeclName(Cap.Name);
                                if (Cap.Init != nullptr)
                                {
                                    Out << " = ";
                                    dumpExprPtr(Cap.Init);
                                }
                                if (Cap.IsPackExpansion)
                                {
                                    Out << " ...";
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
                            Out << (Param.IsSplicePackExpansion ? " (ParamSplicePack " : " (ParamSplice ");
                            dumpExprPtr(Param.Splice);
                            Out << ')';
                            continue;
                        }
                        Out << " (";
                        if (Param.Modifier != RefModifierKind::None)
                        {
                            Out << refModifierKindName(Param.Modifier) << ' ';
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
                    if (Segment.IsSplice)
                    {
                        dumpExprPtr(Segment.Splice);
                    }
                    else
                    {
                        dumpDeclName(Segment.Name);
                    }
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
                    if (Node.Spelling == FuncTypeSpelling::FuncPtr)
                    {
                        Out << " func_ptr";
                    }
                    Out << " (Params";
                    for (const FuncTypeParam& Param : Node.Params)
                    {
                        Out << " (";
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

            private:
                using ExprPart = std::variant<const Expr*, char, const CallExpr*, const SubscriptOrGenericExpr*, const DeclName*>;
                std::vector<ExprPart> Pending;
                std::ostringstream Out;
        };
    } // namespace

    std::string dumpAst(const TranslationUnit& Unit)
    {
        Dumper Instance;
        Instance.dumpUnit(Unit);
        return Instance.takeString();
    }

    std::string dumpDecl(const Decl& Node)
    {
        Dumper Instance;
        Instance.visit(Node);
        return Instance.takeString();
    }

    std::string dumpStmt(const Stmt& Node)
    {
        Dumper Instance;
        Instance.visit(Node);
        return Instance.takeString();
    }

    std::string dumpExpr(const Expr& Node)
    {
        Dumper Instance;
        Instance.dumpExprPtr(&Node);
        return Instance.takeString();
    }

    std::string dumpType(const TypeNode& Node)
    {
        Dumper Instance;
        Instance.visit(Node);
        return Instance.takeString();
    }

    std::string dumpParamList(const ParamList& Params)
    {
        Dumper Instance;
        Instance.dumpParamListCore(Params);
        return Instance.takeString();
    }
} // namespace ink::frontend::ast
