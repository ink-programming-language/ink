#include "ink/frontend/ast/ast_dumper.h"
#include "ink/core/name/name_pool.h"
#include "ink/frontend/ast/ast_visitor.h"

#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace ink::frontend::ast
{
    namespace
    {
        class SexpGuard final
        {
            public:
                SexpGuard(std::string& Out, std::string_view Tag)
                    : Out(Out)
                {
                    Out.push_back('(');
                    Out.append(Tag);
                }

                ~SexpGuard()
                {
                    Out.push_back(')');
                }

                SexpGuard(const SexpGuard&) = delete;
                SexpGuard& operator=(const SexpGuard&) = delete;

            private:
                std::string& Out;
        };

        std::string_view memberAccessDumpTag(MemberAccessKind Kind) noexcept
        {
            switch (Kind)
            {
            case MemberAccessKind::Dot:
                return "(Member ";
            case MemberAccessKind::Arrow:
                return "(ArrowMember ";
            case MemberAccessKind::QuestionDot:
                return "(OptMember ";
            }
            return "(Member ";
        }

        class Dumper final : public DeclVisitor<>, public StmtVisitor<>, public ExprVisitor<>, public TypeVisitor<>
        {
            public:
                using DeclVisitor<>::visit;
                using StmtVisitor<>::visit;
                using TypeVisitor<>::visit;

                // Delete base fallbacks so adding any AST node without a dedicated Dumper method fails at compile time.
                void visitDecl(const Decl&) = delete;
                void visitStmt(const Stmt&) = delete;
                void visitExpr(const Expr&) = delete;
                void visitTypeNode(const TypeNode&) = delete;

                Dumper()
                {
                    Out.reserve(256U);
                }

                std::string takeString()
                {
                    return std::move(Out);
                }

                void dumpUnit(const TranslationUnit& Unit)
                {
                    const SexpGuard Guard(Out, "TranslationUnit");
                    for (const Decl* Item : Unit.Items)
                    {
                        Out.push_back(' ');
                        dumpNodePtr(Item);
                    }
                }

                void dumpExprPtr(const Expr* Node)
                {
                    // Left-associative and postfix chains can be arbitrarily long even with a shallow parser stack.
                    // Defer their suffixes on the heap; nested lists drain only their own work.
                    const std::size_t Base = Pending.size();
                    Pending.emplace_back(Node);
                    while (Pending.size() > Base)
                    {
                        const ExprPart Part = Pending.back();
                        Pending.pop_back();
                        std::visit(
                            [this](auto Value)
                            {
                                dumpPart(Value);
                            },
                            Part);
                    }
                }

                void dumpParamListCore(const ParamList& Params)
                {
                    const SexpGuard Guard(Out, "Params");
                    dumpSpliceableParams(Params.Params, "ParamSplice", "ParamSplicePack", [this](const NormalParam& Normal)
                                         {
                                             Out.push_back(' ');
                                             const SexpGuard ParamGuard(Out, "Param");
                                             if (Normal.IsForward)
                                             {
                                                 Out.append(" forward");
                                             }
                                             Out.push_back(' ');
                                             dumpBindingName(Normal.Name);
                                             Out.push_back(' ');
                                             dumpNodePtr(Normal.Type);
                                             if (Normal.IsPack)
                                             {
                                                 Out.append(" ...");
                                             }
                                             if (Normal.DefaultValue != nullptr)
                                             {
                                                 Out.append(" = ");
                                                 dumpExprPtr(Normal.DefaultValue);
                                             }
                                         });
                    if (Params.HasCVariadic)
                    {
                        Out.append(" ...");
                    }
                }

                // --- DeclVisitor ---
                void visitDirectImportDecl(const DirectImportDecl& Node)
                {
                    const SexpGuard Guard(Out, "DirectImport");
                    dumpAttributes(Node.Attributes);
                    for (const DottedAsName& Target : Node.Targets)
                    {
                        Out.push_back(' ');
                        dumpDottedPath(Target.Path.Segments);
                        dumpOptionalAlias(Target.Alias);
                    }
                }

                void visitFromImportDecl(const FromImportDecl& Node)
                {
                    const SexpGuard Guard(Out, "FromImport");
                    dumpAttributes(Node.Attributes);
                    if (Node.RelativeDepth > 0)
                    {
                        Out.append(" rel=");
                        appendUInt(Node.RelativeDepth);
                    }
                    if (!Node.ModulePath.Segments.empty())
                    {
                        Out.push_back(' ');
                        const SexpGuard Module(Out, "Module");
                        Out.push_back(' ');
                        dumpDottedPath(Node.ModulePath.Segments);
                    }
                    if (Node.IsWildcard)
                    {
                        Out.append(" *");
                    }
                    else
                    {
                        for (const ImportAsName& Item : Node.Items)
                        {
                            Out.push_back(' ');
                            dumpName(Item.Name);
                            dumpOptionalAlias(Item.Alias);
                        }
                    }
                }

                void visitVarDecl(const VarDecl& Node)
                {
                    const SexpGuard Guard(Out, "VarDecl");
                    dumpModifiers(Node.modifiers());
                    Out.push_back(' ');
                    Out.append(mutabilityKindName(Node.Mutability));
                    for (const VarBinding& Binding : Node.Bindings)
                    {
                        Out.push_back(' ');
                        const SexpGuard BindGuard(Out, "Bind");
                        Out.push_back(' ');
                        dumpBindingTarget(Binding.Target);
                        if (Binding.Type != nullptr)
                        {
                            Out.append(" : ");
                            dumpNodePtr(Binding.Type);
                        }
                        if (Binding.Init != nullptr)
                        {
                            Out.append(" = ");
                            dumpExprPtr(Binding.Init);
                        }
                    }
                }

                void visitFuncDecl(const FuncDecl& Node)
                {
                    const SexpGuard Guard(Out, "FuncDecl");
                    dumpModifiers(Node.modifiers());
                    if (Node.ExplicitInterfaceQualifier != nullptr)
                    {
                        Out.push_back(' ');
                        const SexpGuard QualGuard(Out, "IfaceQual");
                        Out.push_back(' ');
                        dumpNodePtr(Node.ExplicitInterfaceQualifier);
                    }
                    Out.push_back(' ');
                    dumpDeclName(Node.Name);
                    if (Node.Receiver.has_value())
                    {
                        Out.append(" (Self ");
                        Out.append(refModifierKindName(Node.Receiver->Modifier));
                        Out.push_back(')');
                    }
                    Out.push_back(' ');
                    dumpParamListCore(Node.Params);
                    Out.append(" -> ");
                    dumpNodePtr(Node.ReturnType);
                    if (Node.Body != nullptr)
                    {
                        Out.push_back(' ');
                        dumpNodePtr(Node.Body);
                    }
                    else
                    {
                        Out.append(" ;");
                    }
                }

                void visitCompositeTypeDecl(const CompositeTypeDecl& Node)
                {
                    const SexpGuard Guard(Out, compositeTypeKindName(Node.TypeKind));
                    dumpModifiers(Node.modifiers());
                    Out.push_back(' ');
                    dumpDeclName(Node.Name);
                    dumpBases(Node.Bases);
                    if (!Node.Members.has_value())
                    {
                        Out.append(" ;");
                    }
                    else
                    {
                        dumpMembers(*Node.Members);
                    }
                }

                void visitEnumCaseDecl(const EnumCaseDecl& Node)
                {
                    const SexpGuard Guard(Out, "EnumCase");
                    dumpAttributes(Node.Attributes);
                    for (const EnumVariant& Variant : Node.Variants)
                    {
                        Out.push_back(' ');
                        const SexpGuard VariantGuard(Out, "Variant");
                        Out.push_back(' ');
                        dumpDeclName(Variant.Name);
                        if (Variant.Discriminant != nullptr)
                        {
                            Out.append(" = ");
                            dumpExprPtr(Variant.Discriminant);
                        }
                    }
                }

                void visitInterfaceDecl(const InterfaceDecl& Node)
                {
                    const SexpGuard Guard(Out, "Interface");
                    dumpModifiers(Node.modifiers());
                    Out.push_back(' ');
                    dumpDeclName(Node.Name);
                    dumpBases(Node.Bases);
                    dumpMembers(Node.Members);
                }

                void visitTypeAliasDecl(const TypeAliasDecl& Node)
                {
                    const SexpGuard Guard(Out, "TypeAlias");
                    dumpModifiers(Node.modifiers());
                    Out.push_back(' ');
                    dumpDeclName(Node.Name);
                    Out.append(" = ");
                    dumpExprPtr(Node.AliasedExpr);
                }

                void visitExtendDecl(const ExtendDecl& Node)
                {
                    const SexpGuard Guard(Out, "Extend");
                    dumpModifiers(Node.modifiers());
                    Out.push_back(' ');
                    dumpNodePtr(Node.TargetType);
                    dumpMembers(Node.Members);
                }

                void visitAttributeDecl(const AttributeDecl& Node)
                {
                    const SexpGuard Guard(Out, "AttributeDecl");
                    dumpModifiers(Node.modifiers());
                    dumpMetaOptions(Node.Options);
                    Out.push_back(' ');
                    dumpDeclName(Node.Name);
                    if (Node.Params.has_value())
                    {
                        Out.push_back(' ');
                        dumpParamListCore(*Node.Params);
                    }
                }

                void visitDecoratorDecl(const DecoratorDecl& Node)
                {
                    const SexpGuard Guard(Out, "DecoratorDecl");
                    dumpModifiers(Node.modifiers());
                    dumpMetaOptions(Node.Options);
                    Out.push_back(' ');
                    dumpDeclName(Node.Name);
                    Out.push_back(' ');
                    dumpParamListCore(Node.Params);
                    Out.append(" -> ");
                    dumpNodePtr(Node.ReturnType);
                    Out.push_back(' ');
                    dumpNodePtr(Node.Body);
                }

                void visitComptimeDeclIf(const ComptimeDeclIf& Node)
                {
                    const SexpGuard Guard(Out, "ComptimeDeclIf");
                    Out.push_back(' ');
                    Out.append(declSlotKindName(Node.Slot));
                    dumpAttributes(Node.Attributes);
                    Out.push_back(' ');
                    dumpComptimeIfChain(Node.Condition, Node.ThenBranch, Node.ElifBranches, Node.ElseBranch, [this](const DeclSpliceBranch& Branch)
                                        {
                                            dumpDeclSpliceBranch(Branch);
                                        });
                }

                void visitComptimeDeclFor(const ComptimeDeclFor& Node)
                {
                    const SexpGuard Guard(Out, "ComptimeDeclFor");
                    Out.push_back(' ');
                    Out.append(declSlotKindName(Node.Slot));
                    dumpAttributes(Node.Attributes);
                    if (Node.Label.valid())
                    {
                        Out.append(" label ");
                        dumpDeclName(Node.Label);
                    }
                    Out.push_back(' ');
                    dumpForHeader(Node.Header);
                    Out.push_back(' ');
                    dumpDeclSpliceBranch(Node.Body);
                }

                void visitComptimeBlockDecl(const ComptimeBlockDecl& Node)
                {
                    const SexpGuard Guard(Out, "ComptimeBlockDecl");
                    Out.push_back(' ');
                    Out.append(declSlotKindName(Node.Slot));
                    dumpAttributes(Node.Attributes);
                    Out.push_back(' ');
                    dumpNodePtr(Node.Body);
                }

                void visitComptimeBreakDecl(const ComptimeBreakDecl& Node)
                {
                    dumpSlotJump("ComptimeBreakDecl", Node.Slot, Node.Label);
                }

                void visitComptimeContinueDecl(const ComptimeContinueDecl& Node)
                {
                    dumpSlotJump("ComptimeContinueDecl", Node.Slot, Node.Label);
                }

                void visitSpliceDecl(const SpliceDecl& Node)
                {
                    const SexpGuard Guard(Out, Node.IsPackExpansion ? "SplicePackDecl" : "SpliceDecl");
                    dumpAttributes(Node.Attributes);
                    Out.push_back(' ');
                    dumpExprPtr(Node.Splice);
                }

                void visitErrorDecl(const ErrorDecl&)
                {
                    Out.append("(ErrorDecl)");
                }

                // --- StmtVisitor ---
                void visitDeclStmt(const DeclStmt& Node)
                {
                    dumpUnaryNode("DeclStmt", Node.Declaration);
                }

                void visitBlockStmt(const BlockStmt& Node)
                {
                    dumpStmtSequence("Block", Node.Statements);
                }

                void visitSpliceBlockStmt(const SpliceBlockStmt& Node)
                {
                    dumpStmtSequence("SpliceBlock", Node.Statements);
                }

                void visitExprStmt(const ExprStmt& Node)
                {
                    dumpUnaryNode("ExprStmt", Node.Expression);
                }

                void visitAssignStmt(const AssignStmt& Node)
                {
                    const SexpGuard Guard(Out, "Assign");
                    Out.push_back(' ');
                    Out.append(assignOpKindName(Node.Op));
                    Out.push_back(' ');
                    dumpExprPtr(Node.Target);
                    Out.push_back(' ');
                    dumpExprPtr(Node.Value);
                }

                void visitIfStmt(const IfStmt& Node)
                {
                    const SexpGuard Guard(Out, "If");
                    Out.push_back(' ');
                    dumpInitExprHeader(Node.Header);
                    Out.push_back(' ');
                    dumpNodePtr(Node.ThenBlock);
                    for (const IfStmtElifBranch& Elif : Node.ElifBranches)
                    {
                        Out.append(" elif ");
                        dumpInitExprHeader(Elif.Header);
                        Out.push_back(' ');
                        dumpNodePtr(Elif.ThenBlock);
                    }
                    if (Node.ElseBlock != nullptr)
                    {
                        Out.append(" else ");
                        dumpNodePtr(Node.ElseBlock);
                    }
                }

                void visitComptimeIfStmt(const ComptimeIfStmt& Node)
                {
                    const SexpGuard Guard(Out, "ComptimeIf");
                    Out.push_back(' ');
                    dumpComptimeIfChain(Node.Condition, Node.ThenBranch, Node.ElifBranches, Node.ElseBranch, [this](const ComptimeStmtBranch& Branch)
                                        {
                                            dumpComptimeStmtBranch(Branch);
                                        });
                }

                void visitSwitchStmt(const SwitchStmt& Node)
                {
                    const SexpGuard Guard(Out, "Switch");
                    Out.push_back(' ');
                    dumpInitExprHeader(Node.Header);
                    for (const SwitchArm& Arm : Node.Arms)
                    {
                        Out.push_back(' ');
                        if (Arm.IsDefault)
                        {
                            dumpUnaryNode("Default", Arm.Body);
                            continue;
                        }
                        const SexpGuard CaseGuard(Out, "Case");
                        for (const Expr* Item : Arm.CaseItems)
                        {
                            Out.push_back(' ');
                            dumpExprPtr(Item);
                        }
                        Out.push_back(' ');
                        dumpNodePtr(Arm.Body);
                    }
                }

                void visitWhileStmt(const WhileStmt& Node)
                {
                    const SexpGuard Guard(Out, "While");
                    Out.push_back(' ');
                    dumpExprPtr(Node.Condition);
                    Out.push_back(' ');
                    dumpNodePtr(Node.Body);
                }

                void visitDoWhileStmt(const DoWhileStmt& Node)
                {
                    const SexpGuard Guard(Out, "DoWhile");
                    Out.push_back(' ');
                    dumpNodePtr(Node.Body);
                    Out.push_back(' ');
                    dumpExprPtr(Node.Condition);
                }

                void visitForStmt(const ForStmt& Node)
                {
                    const SexpGuard Guard(Out, Node.Await.has_value() ? "ForAwait" : "For");
                    Out.push_back(' ');
                    dumpForHeader(Node.Header);
                    Out.push_back(' ');
                    dumpNodePtr(Node.Body);
                }

                void visitComptimeForStmt(const ComptimeForStmt& Node)
                {
                    const SexpGuard Guard(Out, "ComptimeFor");
                    Out.push_back(' ');
                    dumpForHeader(Node.Header);
                    Out.push_back(' ');
                    dumpComptimeStmtBranch(Node.Body);
                }

                void visitLabeledStmt(const LabeledStmt& Node)
                {
                    const SexpGuard Guard(Out, "Labeled");
                    Out.push_back(' ');
                    dumpDeclName(Node.Label);
                    Out.push_back(' ');
                    dumpNodePtr(Node.Body);
                }

                void visitComptimeBlockStmt(const ComptimeBlockStmt& Node)
                {
                    const SexpGuard Guard(Out, "ComptimeBlock");
                    dumpAttributes(Node.Attributes);
                    Out.push_back(' ');
                    dumpNodePtr(Node.Body);
                }

                void visitReturnStmt(const ReturnStmt& Node)
                {
                    dumpOptionalExprStmt("Return", Node.Value);
                }

                void visitBreakStmt(const BreakStmt& Node)
                {
                    dumpLabeledJump("Break", Node.Label);
                }

                void visitContinueStmt(const ContinueStmt& Node)
                {
                    dumpLabeledJump("Continue", Node.Label);
                }

                void visitComptimeBreakStmt(const ComptimeBreakStmt& Node)
                {
                    dumpLabeledJump("ComptimeBreak", Node.Label);
                }

                void visitComptimeContinueStmt(const ComptimeContinueStmt& Node)
                {
                    dumpLabeledJump("ComptimeContinue", Node.Label);
                }

                void visitDeferStmt(const DeferStmt& Node)
                {
                    dumpUnaryNode("Defer", Node.Body);
                }

                void visitYieldStmt(const YieldStmt& Node)
                {
                    dumpOptionalExprStmt("Yield", Node.Value);
                }

                void visitSplicePackStmt(const SplicePackStmt& Node)
                {
                    dumpUnaryNode("SplicePackStmt", Node.Splice);
                }

                void visitErrorStmt(const ErrorStmt&)
                {
                    Out.append("(ErrorStmt)");
                }

                // --- ExprVisitor ---
                void visitIntegerLiteralExpr(const IntegerLiteralExpr& Node)
                {
                    Out.append("(Int ");
                    Out.append(Node.RawText);
                    Out.push_back(')');
                }

                void visitFloatLiteralExpr(const FloatLiteralExpr& Node)
                {
                    Out.append("(Float ");
                    Out.append(Node.RawText);
                    Out.push_back(')');
                }

                void visitCharLiteralExpr(const CharLiteralExpr& Node)
                {
                    const SexpGuard Guard(Out, "Char");
                    Out.push_back(' ');
                    dumpChar(Node.Value, Node.Raw);
                }

                void visitStringLiteralExpr(const StringLiteralExpr& Node)
                {
                    const SexpGuard Guard(Out, "Str");
                    Out.push_back(' ');
                    dumpString(Node.Decoded, Node.Mode);
                }

                void visitBoolLiteralExpr(const BoolLiteralExpr& Node)
                {
                    Out.append(Node.Value ? "true" : "false");
                }

                void visitNullptrLiteralExpr(const NullptrLiteralExpr&)
                {
                    Out.append("nullptr");
                }

                void visitIdentifierExpr(const IdentifierExpr& Node)
                {
                    const SexpGuard Guard(Out, "Id");
                    Out.push_back(' ');
                    dumpName(Node.Name);
                }

                void visitDynamicIdentExpr(const DynamicIdentExpr& Node)
                {
                    dumpSubstitutionNode("DynIdent", Node, Node.NameExpr);
                }

                void visitDiscardExpr(const DiscardExpr&)
                {
                    Out.append("(Discard)");
                }

                void visitSelfExpr(const SelfExpr&)
                {
                    Out.append("(Self)");
                }

                void visitSuperMemberExpr(const SuperMemberExpr& Node)
                {
                    const SexpGuard Guard(Out, "SuperMember");
                    Out.push_back(' ');
                    dumpDeclName(Node.Member);
                }

                void visitSuperCallExpr(const SuperCallExpr& Node)
                {
                    const SexpGuard Guard(Out, "SuperCall");
                    dumpArguments(Node.Args);
                }

                void visitNewExpr(const NewExpr& Node)
                {
                    const SexpGuard Guard(Out, "New");
                    Out.push_back(' ');
                    if (Node.Placement != nullptr)
                    {
                        dumpUnaryNode("At", Node.Placement);
                        Out.push_back(' ');
                    }
                    dumpNodePtr(Node.TargetType);
                    dumpArguments(Node.Args);
                }

                void visitParenExpr(const ParenExpr& Node)
                {
                    dumpUnaryNode("Paren", Node.Inner);
                }

                void visitTupleExpr(const TupleExpr& Node)
                {
                    const SexpGuard Guard(Out, "Tuple");
                    for (const TupleElement& Element : Node.Elements)
                    {
                        Out.push_back(' ');
                        dumpExpandable(Element.Value, Element.IsPackExpansion);
                    }
                }

                void visitArrayLiteralExpr(const ArrayLiteralExpr& Node)
                {
                    const SexpGuard Guard(Out, "Array");
                    for (const ArrayElement& Element : Node.Elements)
                    {
                        Out.push_back(' ');
                        dumpExpandable(Element.Value, Element.IsPackExpansion);
                    }
                }

                void visitArrayRepeatExpr(const ArrayRepeatExpr& Node)
                {
                    const SexpGuard Guard(Out, "ArrayRepeat");
                    Out.push_back(' ');
                    dumpExprPtr(Node.Value);
                    Out.push_back(' ');
                    dumpExprPtr(Node.Count);
                }

                void visitMapLiteralExpr(const MapLiteralExpr& Node)
                {
                    const SexpGuard Guard(Out, "Map");
                    for (const MapEntry& Entry : Node.Entries)
                    {
                        Out.push_back(' ');
                        if (const auto* Spread = Entry.spread())
                        {
                            dumpExpandable(Spread->Value, true);
                            continue;
                        }
                        if (const auto* Pair = Entry.keyValue())
                        {
                            Out.push_back('(');
                            dumpExprPtr(Pair->Key);
                            Out.append(" : ");
                            dumpExprPtr(Pair->Value);
                            Out.push_back(')');
                        }
                    }
                }

                void visitUnresolvedSpreadCollectionExpr(const UnresolvedSpreadCollectionExpr& Node)
                {
                    const SexpGuard Guard(Out, "SpreadCollection");
                    for (const SpreadItem& Spread : Node.Spreads)
                    {
                        Out.push_back(' ');
                        dumpExprPtr(Spread.Value);
                    }
                }

                void visitUnaryExpr(const UnaryExpr& Node)
                {
                    Out.append("(Unary ");
                    Out.append(unaryOpKindName(Node.Op));
                    Out.push_back(' ');
                    Pending.emplace_back(')');
                    Pending.emplace_back(Node.Operand);
                }

                void visitAwaitExpr(const AwaitExpr& Node)
                {
                    Out.append("(Await ");
                    Pending.emplace_back(')');
                    Pending.emplace_back(Node.Operand);
                }

                void visitBinaryExpr(const BinaryExpr& Node)
                {
                    Out.append("(Bin ");
                    Out.append(binaryOpKindName(Node.Op));
                    Out.push_back(' ');
                    Pending.emplace_back(')');
                    Pending.emplace_back(Node.Right);
                    Pending.emplace_back(' ');
                    Pending.emplace_back(Node.Left);
                }

                void visitRangeExpr(const RangeExpr& Node)
                {
                    const SexpGuard Guard(Out, "Range");
                    Out.push_back(' ');
                    Out.append(Node.Inclusive ? "..=" : "..");
                    Out.push_back(' ');
                    dumpOptionalExpr(Node.Start);
                    Out.push_back(' ');
                    dumpOptionalExpr(Node.End);
                }

                void visitTypeTestExpr(const TypeTestExpr& Node)
                {
                    const SexpGuard Guard(Out, "TypeTest");
                    Out.push_back(' ');
                    Out.append(Node.Negated ? "!is" : "is");
                    Out.push_back(' ');
                    dumpExprPtr(Node.Value);
                    Out.push_back(' ');
                    dumpNodePtr(Node.TargetType);
                }

                void visitCallExpr(const CallExpr& Node)
                {
                    Out.append(Node.IsOptional ? "(OptCall " : "(Call ");
                    Pending.emplace_back(')');
                    Pending.emplace_back(&Node);
                    Pending.emplace_back(Node.Callee);
                }

                void visitSubscriptOrGenericExpr(const SubscriptOrGenericExpr& Node)
                {
                    Out.append(Node.IsOptional ? "(OptIndex " : "(Index ");
                    Pending.emplace_back(')');
                    Pending.emplace_back(&Node);
                    Pending.emplace_back(' ');
                    Pending.emplace_back(Node.Target);
                }

                void visitPackIndexExpr(const PackIndexExpr& Node)
                {
                    Out.append("(PackIndex ");
                    Pending.emplace_back(')');
                    Pending.emplace_back(Node.Index);
                    Pending.emplace_back(' ');
                    Pending.emplace_back(Node.Target);
                }

                void visitMemberAccessExpr(const MemberAccessExpr& Node)
                {
                    Out.append(memberAccessDumpTag(Node.AccessKind));
                    Pending.emplace_back(')');
                    Pending.emplace_back(&Node.Member);
                    Pending.emplace_back(' ');
                    Pending.emplace_back(Node.Base);
                }

                void visitIfExpr(const IfExpr& Node)
                {
                    const SexpGuard Guard(Out, Node.IsComptime ? "ComptimeIfExpr" : "IfExpr");
                    Out.push_back(' ');
                    dumpExprPtr(Node.Condition);
                    Out.push_back(' ');
                    dumpExprPtr(Node.ThenExpr);
                    for (const IfExprElifBranch& Elif : Node.ElifBranches)
                    {
                        Out.append(" elif ");
                        dumpExprPtr(Elif.Condition);
                        Out.push_back(' ');
                        dumpExprPtr(Elif.ThenExpr);
                    }
                    Out.push_back(' ');
                    dumpExprPtr(Node.ElseExpr);
                }

                void visitFuncTypeExpr(const FuncTypeExpr& Node)
                {
                    dumpUnaryNode("FuncTypeExpr", Node.Type);
                }

                void visitLambdaExpr(const LambdaExpr& Node)
                {
                    const SexpGuard Guard(Out, "Lambda");
                    dumpAttributes(Node.Attributes);
                    if (Node.IsComptime)
                    {
                        Out.append(" comptime");
                    }
                    if (Node.IsAsync)
                    {
                        Out.append(" async");
                    }
                    if (Node.Captures.has_value())
                    {
                        Out.push_back(' ');
                        const SexpGuard CapGuard(Out, "Captures");
                        for (const CaptureItem& Cap : *Node.Captures)
                        {
                            Out.append(" (");
                            if (Cap.Modifier != RefModifierKind::None)
                            {
                                Out.append(refModifierKindName(Cap.Modifier));
                                Out.push_back(' ');
                            }
                            if (Cap.IsSelf)
                            {
                                Out.append("self");
                            }
                            else
                            {
                                dumpDeclName(Cap.Name);
                                if (Cap.Init != nullptr)
                                {
                                    Out.append(" = ");
                                    dumpExprPtr(Cap.Init);
                                }
                                if (Cap.IsPackExpansion)
                                {
                                    Out.append(" ...");
                                }
                            }
                            Out.push_back(')');
                        }
                    }
                    Out.push_back(' ');
                    {
                        const SexpGuard ParamsGuard(Out, "Params");
                        dumpSpliceableParams(Node.Params, "ParamSplice", "ParamSplicePack", [this](const NormalLambdaParam& Normal)
                                             {
                                                 Out.append(" (");
                                                 if (Normal.Modifier != RefModifierKind::None)
                                                 {
                                                     Out.append(refModifierKindName(Normal.Modifier));
                                                     Out.push_back(' ');
                                                 }
                                                 dumpBindingName(Normal.Name);
                                                 if (Normal.Type != nullptr)
                                                 {
                                                     Out.append(" : ");
                                                     dumpNodePtr(Normal.Type);
                                                 }
                                                 if (Normal.IsPack)
                                                 {
                                                     Out.append(" ...");
                                                 }
                                                 if (Normal.DefaultValue != nullptr)
                                                 {
                                                     Out.append(" = ");
                                                     dumpExprPtr(Normal.DefaultValue);
                                                 }
                                                 Out.push_back(')');
                                             });
                    }
                    if (Node.ReturnType != nullptr)
                    {
                        Out.append(" -> ");
                        dumpNodePtr(Node.ReturnType);
                    }
                    Out.push_back(' ');
                    if (const BlockStmt* Block = Node.blockBody())
                    {
                        dumpNodePtr(Block);
                    }
                    else
                    {
                        dumpExprPtr(Node.exprBody());
                    }
                }

                void visitComptimeExpr(const ComptimeExpr& Node)
                {
                    dumpUnaryNode("Comptime", Node.Inner);
                }

                void visitForwardExpr(const ForwardExpr& Node)
                {
                    dumpUnaryNode("Forward", Node.Inner);
                }

                void visitSpliceExpr(const SpliceExpr& Node)
                {
                    dumpSubstitutionNode("Splice", Node, Node.Inner);
                }

                void visitQuoteExpr(const QuoteExpr& Node)
                {
                    const SexpGuard Guard(Out, "Quote");
                    if (Node.KindExpr != nullptr)
                    {
                        Out.append(" [");
                        dumpExprPtr(Node.KindExpr);
                        Out.push_back(']');
                    }
                    dumpQuoteTokens(Node.Tokens);
                }

                void visitErrorExpr(const ErrorExpr&)
                {
                    Out.append("(ErrorExpr)");
                }

                // --- TypeVisitor ---
                void visitPointerType(const PointerType& Node)
                {
                    dumpUnaryNode(Node.IsConst ? "Pointer const" : "Pointer", Node.Inner);
                }

                void visitReferenceType(const ReferenceType& Node)
                {
                    dumpUnaryNode(Node.IsConst ? "Reference const" : "Reference", Node.Inner);
                }

                void visitNamedType(const NamedType& Node)
                {
                    const SexpGuard Guard(Out, "NamedType");
                    for (const TypeSegment& Segment : Node.Segments)
                    {
                        Out.push_back(' ');
                        dumpTypeSegment(Segment);
                    }
                }

                void visitFuncType(const FuncType& Node)
                {
                    const SexpGuard Guard(Out, "FuncType");
                    dumpAttributes(Node.Attributes);
                    if (Node.Spelling == FuncTypeSpelling::FuncPtr)
                    {
                        Out.append(" func_ptr");
                    }
                    Out.push_back(' ');
                    {
                        const SexpGuard ParamsGuard(Out, "Params");
                        for (const FuncTypeParam& Param : Node.Params)
                        {
                            Out.append(" (");
                            dumpNodePtr(Param.Type);
                            if (Param.IsPackExpansion)
                            {
                                Out.append(" ...");
                            }
                            Out.push_back(')');
                        }
                        if (Node.HasCVariadic)
                        {
                            Out.append(" ...");
                        }
                    }
                    Out.append(" -> ");
                    dumpNodePtr(Node.ReturnType);
                }

                void visitParenType(const ParenType& Node)
                {
                    const SexpGuard Guard(Out, "ParenType");
                    Out.push_back(' ');
                    dumpExprPtr(Node.Inner);
                    dumpTypeSegmentSuffixes(Node.Suffixes);
                    for (const TypeSegment& Segment : Node.TailSegments)
                    {
                        Out.push_back(' ');
                        dumpTypeSegment(Segment);
                    }
                }

                void visitErrorType(const ErrorType&)
                {
                    Out.append("(ErrorType)");
                }

            private:
                // Keep direct ExprVisitor dispatch private so callers always enter through the iterative worklist.
                using ExprVisitor<>::visit;

                void appendUInt(std::uint64_t Value)
                {
                    char Buffer[32];
                    const auto [End, Error] = std::to_chars(Buffer, Buffer + sizeof(Buffer), Value);
                    if (Error == std::errc{})
                    {
                        Out.append(Buffer, End);
                    }
                }

                template <typename NodeType>
                void dumpNodePtr(const NodeType* Node)
                {
                    if constexpr (std::is_base_of_v<Expr, NodeType>)
                    {
                        dumpExprPtr(Node);
                    }
                    else
                    {
                        if (Node == nullptr)
                        {
                            Out.append("<null>");
                            return;
                        }
                        visit(*Node);
                    }
                }

                template <typename NodeType>
                void dumpUnaryNode(std::string_view Tag, const NodeType* Node)
                {
                    const SexpGuard Guard(Out, Tag);
                    Out.push_back(' ');
                    dumpNodePtr(Node);
                }

                template <typename NodeType>
                void dumpExpandable(const NodeType* Node, bool IsPack)
                {
                    if (IsPack)
                    {
                        dumpUnaryNode("Expand", Node);
                    }
                    else
                    {
                        dumpNodePtr(Node);
                    }
                }

                template <typename BranchType, typename ElifType, typename DumpBranchFn>
                void dumpComptimeIfChain(const Expr* Condition, const BranchType& ThenBranch, std::span<const ElifType> ElifBranches, const std::optional<BranchType>& ElseBranch, DumpBranchFn&& DumpBranch)
                {
                    dumpExprPtr(Condition);
                    Out.push_back(' ');
                    DumpBranch(ThenBranch);
                    for (const ElifType& Elif : ElifBranches)
                    {
                        Out.append(" elif ");
                        dumpExprPtr(Elif.Condition);
                        Out.push_back(' ');
                        DumpBranch(Elif.Branch);
                    }
                    if (ElseBranch.has_value())
                    {
                        Out.append(" else ");
                        DumpBranch(*ElseBranch);
                    }
                }

                template <typename NormalParamType, typename DumpNormalFn>
                void dumpSpliceableParams(std::span<const SpliceableParam<NormalParamType>> Params, std::string_view SingleSpliceTag, std::string_view PackSpliceTag, DumpNormalFn&& DumpNormal)
                {
                    for (const auto& Entry : Params)
                    {
                        if (const auto* Splice = Entry.splice())
                        {
                            Out.push_back(' ');
                            dumpUnaryNode(Splice->IsPackExpansion ? PackSpliceTag : SingleSpliceTag, Splice->Splice);
                            continue;
                        }
                        if (const auto* Normal = Entry.normal())
                        {
                            DumpNormal(*Normal);
                        }
                    }
                }

                void dumpPart(const Expr* Node)
                {
                    if (Node == nullptr)
                    {
                        Out.append("<null>");
                        return;
                    }
                    visit(*Node);
                }

                void dumpPart(char Character)
                {
                    Out.push_back(Character);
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

                void dumpName(core::Name Value)
                {
                    Out.append(core::NamePool::instance().text(Value));
                }

                void dumpDottedPath(std::span<const core::Name> Segments)
                {
                    for (std::size_t Index = 0; Index < Segments.size(); ++Index)
                    {
                        if (Index > 0)
                        {
                            Out.push_back('.');
                        }
                        dumpName(Segments[Index]);
                    }
                }

                void dumpOptionalAlias(core::Name Alias)
                {
                    if (Alias.valid())
                    {
                        Out.append(" as ");
                        dumpName(Alias);
                    }
                }

                void dumpOptionalExpr(const Expr* Value)
                {
                    if (Value != nullptr)
                    {
                        dumpExprPtr(Value);
                    }
                    else
                    {
                        Out.append("<none>");
                    }
                }

                void dumpOptionalExprStmt(std::string_view Tag, const Expr* Value)
                {
                    const SexpGuard Guard(Out, Tag);
                    if (Value != nullptr)
                    {
                        Out.push_back(' ');
                        dumpExprPtr(Value);
                    }
                }

                void dumpLabeledJump(std::string_view Tag, const DeclName& Label)
                {
                    const SexpGuard Guard(Out, Tag);
                    if (Label.valid())
                    {
                        Out.push_back(' ');
                        dumpDeclName(Label);
                    }
                }

                void dumpSlotJump(std::string_view Tag, DeclSlotKind Slot, const DeclName& Label)
                {
                    const SexpGuard Guard(Out, Tag);
                    Out.push_back(' ');
                    Out.append(declSlotKindName(Slot));
                    if (Label.valid())
                    {
                        Out.push_back(' ');
                        dumpDeclName(Label);
                    }
                }

                void dumpStmtSequence(std::string_view Tag, std::span<const Stmt* const> Statements)
                {
                    const SexpGuard Guard(Out, Tag);
                    for (const Stmt* Item : Statements)
                    {
                        Out.push_back(' ');
                        dumpNodePtr(Item);
                    }
                }

                void dumpMembers(std::span<const Decl* const> Members)
                {
                    Out.push_back(' ');
                    const SexpGuard Guard(Out, "Members");
                    for (const Decl* Member : Members)
                    {
                        Out.push_back(' ');
                        dumpNodePtr(Member);
                    }
                }

                template <typename NodeType>
                void dumpSubstitutionNode(std::string_view Tag, const NodeType& Node, const Expr* Inner)
                {
                    const SexpGuard Guard(Out, Tag);
                    if (Node.Substitution.isBound())
                    {
                        Out.push_back('@');
                        appendUInt(Node.Substitution.Owner);
                        Out.push_back('#');
                        appendUInt(Node.Substitution.Index);
                    }
                    Out.push_back(' ');
                    dumpExprPtr(Inner);
                }

                void dumpDeclName(const DeclName& Value)
                {
                    if (Value.isIdentifier())
                    {
                        dumpName(Value.identifier());
                    }
                    else
                    {
                        dumpExprPtr(Value.dynamicIdent());
                    }
                }

                void dumpBindingName(const BindingName& Value)
                {
                    switch (Value.kind())
                    {
                    case BindingNameKind::Identifier:
                        dumpName(Value.identifier());
                        break;
                    case BindingNameKind::DynamicIdent:
                        dumpExprPtr(Value.dynamicIdent());
                        break;
                    case BindingNameKind::Discard:
                        Out.push_back('_');
                        break;
                    }
                }

                void dumpBindingTarget(const BindingTarget* Target)
                {
                    if (Target == nullptr)
                    {
                        Out.append("<null>");
                        return;
                    }
                    if (const auto* Name = Target->name())
                    {
                        dumpBindingName(*Name);
                        return;
                    }
                    const SexpGuard Guard(Out, "TupleBinding");
                    for (const TupleBindingItem& Item : Target->elements())
                    {
                        Out.push_back(' ');
                        if (const auto* Rest = Item.rest())
                        {
                            const SexpGuard RestGuard(Out, "Rest");
                            if (Rest->Name.has_value())
                            {
                                Out.push_back(' ');
                                dumpDeclName(*Rest->Name);
                            }
                        }
                        else
                        {
                            dumpBindingTarget(Item.subTarget());
                        }
                    }
                }

                void dumpArgument(const Argument& Arg)
                {
                    if (Arg.Label.has_value())
                    {
                        const SexpGuard Guard(Out, "NamedArg");
                        Out.push_back(' ');
                        dumpDeclName(*Arg.Label);
                        Out.push_back(' ');
                        dumpExprPtr(Arg.Value);
                    }
                    else
                    {
                        dumpExpandable(Arg.Value, Arg.IsPackExpansion);
                    }
                }

                void dumpArguments(std::span<const Argument> Args)
                {
                    for (const Argument& Arg : Args)
                    {
                        Out.push_back(' ');
                        dumpArgument(Arg);
                    }
                }

                void dumpOptionalArgs(const std::optional<std::span<const Argument>>& Args)
                {
                    if (Args.has_value())
                    {
                        Out.push_back(' ');
                        const SexpGuard Guard(Out, "Args");
                        dumpArguments(*Args);
                    }
                }

                void dumpGenericArgs(std::span<const GenericArg> Args)
                {
                    Out.push_back('[');
                    if (!Args.empty())
                    {
                        dumpArgument(Args.front());
                        dumpArguments(Args.subspan(1));
                    }
                    Out.push_back(']');
                }

                void dumpMetaPath(const MetaPath& Path)
                {
                    const SexpGuard Guard(Out, "MetaPath");
                    for (const DeclName& Seg : Path.Segments)
                    {
                        Out.push_back(' ');
                        dumpDeclName(Seg);
                    }
                    if (Path.GenericArgs.has_value())
                    {
                        Out.push_back(' ');
                        dumpGenericArgs(*Path.GenericArgs);
                    }
                }

                void dumpAttributes(std::span<const Attribute> Attributes)
                {
                    for (const Attribute& Attr : Attributes)
                    {
                        Out.push_back(' ');
                        const SexpGuard AttrGuard(Out, "Attr");
                        for (const AttrItem& Item : Attr.Items)
                        {
                            Out.push_back(' ');
                            const SexpGuard ItemGuard(Out, "Item");
                            Out.push_back(' ');
                            dumpMetaPath(Item.Path);
                            dumpOptionalArgs(Item.Args);
                        }
                    }
                }

                void dumpDecorators(std::span<const Decorator> Decorators)
                {
                    for (const Decorator& Deco : Decorators)
                    {
                        Out.push_back(' ');
                        const SexpGuard DecoGuard(Out, "Deco");
                        Out.push_back(' ');
                        dumpMetaPath(Deco.Path);
                        dumpOptionalArgs(Deco.Args);
                    }
                }

                void dumpWhereClause(const WhereClause* Where)
                {
                    if (Where == nullptr)
                    {
                        return;
                    }
                    Out.push_back(' ');
                    const SexpGuard Guard(Out, "Where");
                    for (const WhereItem& Item : Where->Items)
                    {
                        Out.push_back(' ');
                        dumpExpandable(Item.Predicate, Item.PackExpansion.has_value());
                    }
                }

                void dumpTemplateHeader(const TemplateHeader* Header)
                {
                    if (Header == nullptr)
                    {
                        return;
                    }
                    Out.push_back(' ');
                    const SexpGuard Guard(Out, "Template");
                    dumpSpliceableParams(Header->Params, "TParamSplice", "TParamSplicePack", [this](const NormalTemplateParam& Normal)
                                         {
                                             Out.push_back(' ');
                                             const SexpGuard TParamGuard(Out, "TParam");
                                             Out.push_back(' ');
                                             dumpDeclName(Normal.Name);
                                             Out.push_back(' ');
                                             dumpNodePtr(Normal.Type);
                                             if (Normal.IsPack)
                                             {
                                                 Out.append(" ...");
                                             }
                                             if (Normal.DefaultValue != nullptr)
                                             {
                                                 Out.append(" = ");
                                                 dumpExprPtr(Normal.DefaultValue);
                                             }
                                         });
                    dumpWhereClause(Header->Where);
                }

                void dumpModifiers(const DeclModifiers& Modifiers)
                {
                    dumpTemplateHeader(Modifiers.Template);
                    dumpDecorators(Modifiers.Decorators);
                    dumpAttributes(Modifiers.Attributes);
                    if (Modifiers.Visibility != VisibilityKind::Default)
                    {
                        Out.push_back(' ');
                        Out.append(visibilityKindName(Modifiers.Visibility));
                    }
                    if (Modifiers.IsStatic)
                    {
                        Out.append(" static");
                    }
                    if (Modifiers.IsComptime)
                    {
                        Out.append(" comptime");
                    }
                    if (Modifiers.IsAsync)
                    {
                        Out.append(" async");
                    }
                    if (Modifiers.IsGenerator)
                    {
                        Out.append(" generator");
                    }
                }

                void dumpBaseType(const BaseType& Base)
                {
                    dumpExpandable(Base.Type, Base.IsPackExpansion);
                }

                void dumpComptimeBaseBranch(const ComptimeBaseBranch& Branch)
                {
                    if (Branch.isSpliceBlock())
                    {
                        const SexpGuard Guard(Out, "SpliceBases");
                        for (const BaseItem& Item : Branch.items())
                        {
                            Out.push_back(' ');
                            dumpBaseItem(Item);
                        }
                    }
                    else if (const auto* Single = Branch.singleBase())
                    {
                        dumpBaseType(*Single);
                    }
                }

                void dumpBaseItem(const BaseItem& Item)
                {
                    if (const auto* Base = Item.base())
                    {
                        dumpBaseType(*Base);
                        return;
                    }
                    const ComptimeBaseIf* Cond = Item.comptimeIf();
                    if (Cond == nullptr)
                    {
                        Out.append("<null>");
                        return;
                    }
                    const SexpGuard Guard(Out, "ComptimeBaseIf");
                    Out.push_back(' ');
                    dumpComptimeIfChain(Cond->Condition, Cond->ThenBranch, Cond->ElifBranches, Cond->ElseBranch, [this](const ComptimeBaseBranch& Branch)
                                        {
                                            dumpComptimeBaseBranch(Branch);
                                        });
                }

                void dumpBases(std::span<const BaseItem> Bases)
                {
                    if (Bases.empty())
                    {
                        return;
                    }
                    Out.push_back(' ');
                    const SexpGuard Guard(Out, "Bases");
                    for (const BaseItem& Base : Bases)
                    {
                        Out.push_back(' ');
                        dumpBaseItem(Base);
                    }
                }

                void dumpInitClause(const StmtInit& Init)
                {
                    if (const Decl* InitDecl = Init.decl())
                    {
                        dumpNodePtr(InitDecl);
                    }
                    else
                    {
                        dumpStmtSequence("Init", Init.stmts());
                    }
                }

                void dumpInitExprHeader(const InitExprHeader& Header)
                {
                    if (Header.Init.empty())
                    {
                        dumpExprPtr(Header.Condition);
                        return;
                    }
                    const SexpGuard Guard(Out, "InitCond");
                    Out.push_back(' ');
                    dumpInitClause(Header.Init);
                    Out.push_back(' ');
                    dumpExprPtr(Header.Condition);
                }

                void dumpMetaOptions(std::span<const MetaOption> Options)
                {
                    Out.push_back(' ');
                    const SexpGuard Guard(Out, "Options");
                    for (const MetaOption& Option : Options)
                    {
                        Out.append(" (");
                        dumpName(Option.Key);
                        Out.push_back(' ');
                        dumpExprPtr(Option.Value);
                        Out.push_back(')');
                    }
                }

                void dumpForHeader(const ForHeader& Header)
                {
                    if (const auto* ForIn = Header.forIn())
                    {
                        const SexpGuard Guard(Out, "ForIn");
                        if (ForIn->BindingMode != ForInBindingMode::Default)
                        {
                            Out.push_back(' ');
                            Out.append(forInBindingModeName(ForIn->BindingMode));
                        }
                        Out.push_back(' ');
                        dumpBindingTarget(ForIn->Target);
                        if (ForIn->Type != nullptr)
                        {
                            Out.append(" : ");
                            dumpNodePtr(ForIn->Type);
                        }
                        Out.append(" in ");
                        dumpExprPtr(ForIn->Iterable);
                    }
                    else if (const auto* Classic = Header.classic())
                    {
                        const SexpGuard Guard(Out, "ForClassic");
                        Out.push_back(' ');
                        dumpInitClause(Classic->Init);
                        Out.push_back(' ');
                        dumpOptionalExpr(Classic->Condition);
                        Out.push_back(' ');
                        dumpStmtSequence("Step", Classic->StepStmts);
                    }
                }

                void dumpDeclSpliceBranch(const DeclSpliceBranch& Branch)
                {
                    if (const auto* Splice = Branch.spliceDecl())
                    {
                        dumpNodePtr(Splice);
                        return;
                    }
                    const SexpGuard Guard(Out, "SpliceDecls");
                    for (const Decl* Item : Branch.decls())
                    {
                        Out.push_back(' ');
                        dumpNodePtr(Item);
                    }
                }

                void dumpComptimeStmtBranch(const ComptimeStmtBranch& Branch)
                {
                    if (const auto* Block = Branch.block())
                    {
                        dumpNodePtr(Block);
                    }
                    else if (const auto* SpliceBlock = Branch.spliceBlock())
                    {
                        dumpNodePtr(SpliceBlock);
                    }
                    else
                    {
                        dumpNodePtr(Branch.spliceDecl());
                    }
                }

                void dumpTypeSegmentSuffixes(std::span<const TypeSegmentSuffix> Suffixes)
                {
                    for (const TypeSegmentSuffix& Suffix : Suffixes)
                    {
                        if (const auto* Args = Suffix.genericArgs())
                        {
                            dumpGenericArgs(*Args);
                        }
                        else
                        {
                            Out.append("...[");
                            dumpExprPtr(Suffix.packIndex());
                            Out.push_back(']');
                        }
                    }
                }

                void dumpTypeSegment(const TypeSegment& Segment)
                {
                    if (const auto* Splice = Segment.splice())
                    {
                        dumpExprPtr(Splice);
                    }
                    else if (const auto* Name = Segment.name())
                    {
                        dumpDeclName(*Name);
                    }
                    dumpTypeSegmentSuffixes(Segment.Suffixes);
                }

                void dumpString(std::string_view Text, tokenizer::StringMode Mode)
                {
                    switch (Mode)
                    {
                    case tokenizer::StringMode::RawSingleLine:
                        Out.append("raw ");
                        break;
                    case tokenizer::StringMode::EscapedMultiline:
                        Out.append("multiline ");
                        break;
                    case tokenizer::StringMode::RawMultiline:
                        Out.append("raw multiline ");
                        break;
                    case tokenizer::StringMode::EscapedSingleLine:
                        break;
                    }
                    Out.push_back('"');
                    constexpr std::string_view Hex = "0123456789ABCDEF";
                    for (const char Character : Text)
                    {
                        const auto Byte = static_cast<unsigned char>(Character);
                        switch (Byte)
                        {
                        case '"':
                            Out.append("\\\"");
                            break;
                        case '\\':
                            Out.append("\\\\");
                            break;
                        case '\n':
                            Out.append("\\n");
                            break;
                        case '\r':
                            Out.append("\\r");
                            break;
                        case '\t':
                            Out.append("\\t");
                            break;
                        default:
                            if (Byte < 0x20 || Byte == 0x7f)
                            {
                                Out.append("\\x");
                                Out.push_back(Hex[Byte >> 4]);
                                Out.push_back(Hex[Byte & 0x0f]);
                            }
                            else
                            {
                                Out.push_back(Character);
                            }
                            break;
                        }
                    }
                    Out.push_back('"');
                }

                void dumpChar(char32_t Value, bool Raw)
                {
                    if (Raw)
                    {
                        Out.append("raw ");
                    }
                    appendUInt(static_cast<std::uint32_t>(Value));
                }

                void dumpQuoteTokens(std::span<const QuoteToken> Tokens)
                {
                    QuoteTraversal Tree(Tokens);
                    while (const auto Step = Tree.next())
                    {
                        if (Step->Closing)
                        {
                            Out.push_back(')');
                            continue;
                        }
                        Out.push_back(' ');
                        const QuoteToken& Entry = Step->Item;
                        switch (Entry.kind())
                        {
                        case QuoteTokenKind::RawToken:
                            if (const auto* Raw = Entry.raw())
                            {
                                const SexpGuard RawGuard(Out, "QRaw");
                                Out.push_back(' ');
                                Out.append(tokenizer::tokenKindName(Raw->Kind));
                                if (const auto* Ident = std::get_if<core::Name>(&Raw->Payload))
                                {
                                    if (Ident->valid())
                                    {
                                        Out.push_back(' ');
                                        dumpName(*Ident);
                                    }
                                }
                                else if (const auto* Num = std::get_if<QuoteNumericPayload>(&Raw->Payload))
                                {
                                    if (!Num->Raw.empty())
                                    {
                                        Out.push_back(' ');
                                        Out.append(Num->Raw);
                                    }
                                }
                                else if (const auto* Str = std::get_if<QuoteStringPayload>(&Raw->Payload))
                                {
                                    Out.push_back(' ');
                                    dumpString(Str->Decoded, Str->Mode);
                                }
                                else if (const auto* Ch = std::get_if<QuoteCharPayload>(&Raw->Payload))
                                {
                                    Out.push_back(' ');
                                    dumpChar(Ch->Value, Ch->Raw);
                                }
                            }
                            break;
                        case QuoteTokenKind::Splice:
                            dumpUnaryNode("QSplice", Entry.placeholder() ? Entry.placeholder()->Inner : nullptr);
                            break;
                        case QuoteTokenKind::DynamicIdent:
                            dumpUnaryNode("QDynIdent", Entry.placeholder() ? Entry.placeholder()->Inner : nullptr);
                            break;
                        case QuoteTokenKind::Substitution:
                            if (const auto* Info = Entry.placeholder())
                            {
                                dumpSubstitutionNode(Info->IsDynamicIdent ? "QSubstDyn" : "QSubst", *Info, Info->Inner);
                            }
                            break;
                        case QuoteTokenKind::SpliceBraceGroup:
                            Out.append("(QSpliceBrace");
                            break;
                        case QuoteTokenKind::EscapedSpliceGroup:
                            if (const auto* Group = Entry.group())
                            {
                                Out.append(Group->IsDynamicIdent ? "(QEscapedDyn " : "(QEscaped ");
                                appendUInt(Group->DollarCount);
                            }
                            break;
                        case QuoteTokenKind::DelimitedGroup:
                            if (const auto* Group = Entry.group())
                            {
                                Out.append("(QGroup ");
                                Out.append(quoteDelimiterKindName(Group->Delimiter));
                            }
                            break;
                        }
                    }
                }

                using ExprPart = std::variant<const Expr*, char, const CallExpr*, const SubscriptOrGenericExpr*, const DeclName*>;
                std::vector<ExprPart> Pending;
                std::string Out;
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
