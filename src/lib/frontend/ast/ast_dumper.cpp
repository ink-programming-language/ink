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
                using TypeVisitor<Dumper>::visit;

                std::string takeString()
                {
                    return std::move(Out).str();
                }

                void dumpUnit(const TranslationUnit& Unit)
                {
                    sexp("TranslationUnit", [&]()
                         {
                             dumpList(Unit.Items, [&](const Decl* Item)
                                      {
                                          dumpNodePtr(Item);
                                      });
                         });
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
                    sexp("Params", [&]()
                         {
                             for (const Param& Entry : Params.Params)
                             {
                                 if (const auto* Splice = Entry.splice())
                                 {
                                     dumpSpliceParam(Splice->IsPackExpansion, Splice->Splice, "ParamSplice", "ParamSplicePack");
                                     continue;
                                 }
                                 const auto* Normal = Entry.normal();
                                 if (Normal == nullptr)
                                 {
                                     continue;
                                 }
                                 Out << ' ';
                                 sexp("Param", [&]()
                                      {
                                          if (Normal->IsForward)
                                          {
                                              Out << " forward";
                                          }
                                          Out << ' ';
                                          dumpBindingName(Normal->Name);
                                          Out << ' ';
                                          dumpNodePtr(Normal->Type);
                                          if (Normal->IsPack)
                                          {
                                              Out << " ...";
                                          }
                                          if (Normal->DefaultValue != nullptr)
                                          {
                                              Out << " = ";
                                              dumpExprPtr(Normal->DefaultValue);
                                          }
                                      });
                             }
                             if (Params.HasCVariadic)
                             {
                                 Out << " ...";
                             }
                         });
                }

                // --- DeclVisitor ---
                void visitDirectImportDecl(const DirectImportDecl& Node)
                {
                    sexp("DirectImport", [&]()
                         {
                             dumpAttributes(Node.Attributes);
                             dumpList(Node.Targets, [&](const DottedAsName& Target)
                                      {
                                          dumpDottedPath(Target.Path.Segments);
                                          dumpOptionalAlias(Target.Alias);
                                      });
                         });
                }

                void visitFromImportDecl(const FromImportDecl& Node)
                {
                    sexp("FromImport", [&]()
                         {
                             dumpAttributes(Node.Attributes);
                             if (Node.RelativeDepth > 0)
                             {
                                 Out << " rel=" << Node.RelativeDepth;
                             }
                             if (!Node.ModulePath.Segments.empty())
                             {
                                 Out << ' ';
                                 dumpDottedPath(Node.ModulePath.Segments);
                             }
                             if (Node.IsWildcard)
                             {
                                 Out << " *";
                             }
                             else
                             {
                                 dumpList(Node.Items, [&](const ImportAsName& Item)
                                          {
                                              dumpName(Item.Name);
                                              dumpOptionalAlias(Item.Alias);
                                          });
                             }
                         });
                }

                void visitVarDecl(const VarDecl& Node)
                {
                    sexp("VarDecl", [&]()
                         {
                             dumpModifiers(Node.modifiers());
                             Out << ' ' << mutabilityKindName(Node.Mutability);
                             dumpList(Node.Bindings, [&](const VarBinding& Binding)
                                      {
                                          sexp("Bind", [&]()
                                               {
                                                   Out << ' ';
                                                   dumpBindingTarget(Binding.Target);
                                                   if (Binding.Type != nullptr)
                                                   {
                                                       Out << " : ";
                                                       dumpNodePtr(Binding.Type);
                                                   }
                                                   if (Binding.Init != nullptr)
                                                   {
                                                       Out << " = ";
                                                       dumpExprPtr(Binding.Init);
                                                   }
                                               });
                                      });
                         });
                }

                void visitFuncDecl(const FuncDecl& Node)
                {
                    sexp("FuncDecl", [&]()
                         {
                             dumpModifiers(Node.modifiers());
                             if (Node.ExplicitInterfaceQualifier != nullptr)
                             {
                                 Out << ' ';
                                 sexp("IfaceQual", [&]()
                                      {
                                          Out << ' ';
                                          dumpNodePtr(Node.ExplicitInterfaceQualifier);
                                      });
                             }
                             Out << ' ';
                             dumpDeclName(Node.Name);
                             if (Node.Receiver.has_value())
                             {
                                 Out << " (Self " << refModifierKindName(Node.Receiver->Modifier) << ')';
                             }
                             Out << ' ';
                             dumpParamListCore(Node.Params);
                             Out << " -> ";
                             dumpNodePtr(Node.ReturnType);
                             if (Node.Body != nullptr)
                             {
                                 Out << ' ';
                                 dumpNodePtr(Node.Body);
                             }
                             else
                             {
                                 Out << " ;";
                             }
                         });
                }

                void visitCompositeTypeDecl(const CompositeTypeDecl& Node)
                {
                    sexp(compositeTypeKindName(Node.TypeKind), [&]()
                         {
                             dumpModifiers(Node.modifiers());
                             Out << ' ';
                             dumpDeclName(Node.Name);
                             dumpBases(Node.Bases);
                             if (!Node.Members.has_value())
                             {
                                 Out << " ;";
                             }
                             else
                             {
                                 dumpMembers(*Node.Members);
                             }
                         });
                }

                void visitEnumCaseDecl(const EnumCaseDecl& Node)
                {
                    sexp("EnumCase", [&]()
                         {
                             dumpAttributes(Node.Attributes);
                             dumpList(Node.Variants, [&](const EnumVariant& Variant)
                                      {
                                          sexp("Variant", [&]()
                                               {
                                                   Out << ' ';
                                                   dumpDeclName(Variant.Name);
                                                   if (Variant.Discriminant != nullptr)
                                                   {
                                                       Out << " = ";
                                                       dumpExprPtr(Variant.Discriminant);
                                                   }
                                               });
                                      });
                         });
                }

                void visitInterfaceDecl(const InterfaceDecl& Node)
                {
                    sexp("Interface", [&]()
                         {
                             dumpModifiers(Node.modifiers());
                             Out << ' ';
                             dumpDeclName(Node.Name);
                             dumpBases(Node.Bases);
                             dumpMembers(Node.Members);
                         });
                }

                void visitTypeAliasDecl(const TypeAliasDecl& Node)
                {
                    sexp("TypeAlias", [&]()
                         {
                             dumpModifiers(Node.modifiers());
                             Out << ' ';
                             dumpDeclName(Node.Name);
                             Out << " = ";
                             dumpExprPtr(Node.AliasedExpr);
                         });
                }

                void visitExtendDecl(const ExtendDecl& Node)
                {
                    sexp("Extend", [&]()
                         {
                             dumpModifiers(Node.modifiers());
                             Out << ' ';
                             dumpNodePtr(Node.TargetType);
                             dumpMembers(Node.Members);
                         });
                }

                void visitAttributeDecl(const AttributeDecl& Node)
                {
                    sexp("AttributeDecl", [&]()
                         {
                             dumpModifiers(Node.modifiers());
                             dumpMetaOptions(Node.Options);
                             Out << ' ';
                             dumpDeclName(Node.Name);
                             if (Node.Params.has_value())
                             {
                                 Out << ' ';
                                 dumpParamListCore(*Node.Params);
                             }
                         });
                }

                void visitDecoratorDecl(const DecoratorDecl& Node)
                {
                    sexp("DecoratorDecl", [&]()
                         {
                             dumpModifiers(Node.modifiers());
                             dumpMetaOptions(Node.Options);
                             Out << ' ';
                             dumpDeclName(Node.Name);
                             Out << ' ';
                             dumpParamListCore(Node.Params);
                             Out << " -> ";
                             dumpNodePtr(Node.ReturnType);
                             Out << ' ';
                             dumpNodePtr(Node.Body);
                         });
                }

                void visitComptimeDeclIf(const ComptimeDeclIf& Node)
                {
                    sexp("ComptimeDeclIf", [&]()
                         {
                             Out << ' ' << declSlotKindName(Node.Slot);
                             dumpAttributes(Node.Attributes);
                             Out << ' ';
                             dumpIfChainBody([&]()
                                             {
                                                 dumpExprPtr(Node.Condition);
                                             },
                                             [&]()
                                             {
                                                 dumpDeclSpliceBranch(Node.ThenBranch);
                                             },
                                             Node.ElifBranches, [&](const ComptimeDeclElifBranch& Elif)
                                             {
                                                 dumpExprPtr(Elif.Condition);
                                             },
                                             [&](const ComptimeDeclElifBranch& Elif)
                                             {
                                                 dumpDeclSpliceBranch(Elif.Branch);
                                             },
                                             Node.ElseBranch.has_value(), [&]()
                                             {
                                                 dumpDeclSpliceBranch(*Node.ElseBranch);
                                             });
                         });
                }

                void visitComptimeDeclFor(const ComptimeDeclFor& Node)
                {
                    sexp("ComptimeDeclFor", [&]()
                         {
                             Out << ' ' << declSlotKindName(Node.Slot);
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
                         });
                }

                void visitComptimeBlockDecl(const ComptimeBlockDecl& Node)
                {
                    sexp("ComptimeBlockDecl", [&]()
                         {
                             Out << ' ' << declSlotKindName(Node.Slot);
                             dumpAttributes(Node.Attributes);
                             Out << ' ';
                             dumpNodePtr(Node.Body);
                         });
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
                    sexp(Node.IsPackExpansion ? "SplicePackDecl" : "SpliceDecl", [&]()
                         {
                             dumpAttributes(Node.Attributes);
                             Out << ' ';
                             dumpExprPtr(Node.Splice);
                         });
                }

                void visitErrorDecl(const ErrorDecl&)
                {
                    Out << "(ErrorDecl)";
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
                    sexp("Assign", [&]()
                         {
                             Out << ' ' << assignOpKindName(Node.Op) << ' ';
                             dumpExprPtr(Node.Target);
                             Out << ' ';
                             dumpExprPtr(Node.Value);
                         });
                }

                void visitIfStmt(const IfStmt& Node)
                {
                    sexp("If", [&]()
                         {
                             Out << ' ';
                             dumpIfChainBody([&]()
                                             {
                                                 dumpInitExprHeader(Node.Header);
                                             },
                                             [&]()
                                             {
                                                 dumpNodePtr(Node.ThenBlock);
                                             },
                                             Node.ElifBranches, [&](const IfStmtElifBranch& Elif)
                                             {
                                                 dumpInitExprHeader(Elif.Header);
                                             },
                                             [&](const IfStmtElifBranch& Elif)
                                             {
                                                 dumpNodePtr(Elif.ThenBlock);
                                             },
                                             Node.ElseBlock != nullptr, [&]()
                                             {
                                                 dumpNodePtr(Node.ElseBlock);
                                             });
                         });
                }

                void visitComptimeIfStmt(const ComptimeIfStmt& Node)
                {
                    sexp("ComptimeIf", [&]()
                         {
                             Out << ' ';
                             dumpIfChainBody([&]()
                                             {
                                                 dumpExprPtr(Node.Condition);
                                             },
                                             [&]()
                                             {
                                                 dumpComptimeStmtBranch(Node.ThenBranch);
                                             },
                                             Node.ElifBranches, [&](const ComptimeStmtElifBranch& Elif)
                                             {
                                                 dumpExprPtr(Elif.Condition);
                                             },
                                             [&](const ComptimeStmtElifBranch& Elif)
                                             {
                                                 dumpComptimeStmtBranch(Elif.Branch);
                                             },
                                             Node.ElseBranch.has_value(), [&]()
                                             {
                                                 dumpComptimeStmtBranch(*Node.ElseBranch);
                                             });
                         });
                }

                void visitSwitchStmt(const SwitchStmt& Node)
                {
                    sexp("Switch", [&]()
                         {
                             Out << ' ';
                             dumpInitExprHeader(Node.Header);
                             dumpList(Node.Arms, [&](const SwitchArm& Arm)
                                      {
                                          if (Arm.IsDefault)
                                          {
                                              dumpUnaryNode("Default", Arm.Body);
                                              return;
                                          }
                                          sexp("Case", [&]()
                                               {
                                                   dumpList(Arm.CaseItems, [&](const Expr* Item)
                                                            {
                                                                dumpExprPtr(Item);
                                                            });
                                                   Out << ' ';
                                                   dumpNodePtr(Arm.Body);
                                               });
                                      });
                         });
                }

                void visitWhileStmt(const WhileStmt& Node)
                {
                    sexp("While", [&]()
                         {
                             Out << ' ';
                             dumpExprPtr(Node.Condition);
                             Out << ' ';
                             dumpNodePtr(Node.Body);
                         });
                }

                void visitDoWhileStmt(const DoWhileStmt& Node)
                {
                    sexp("DoWhile", [&]()
                         {
                             Out << ' ';
                             dumpNodePtr(Node.Body);
                             Out << ' ';
                             dumpExprPtr(Node.Condition);
                         });
                }

                void visitForStmt(const ForStmt& Node)
                {
                    sexp(Node.Await.has_value() ? "ForAwait" : "For", [&]()
                         {
                             Out << ' ';
                             dumpForHeader(Node.Header);
                             Out << ' ';
                             dumpNodePtr(Node.Body);
                         });
                }

                void visitComptimeForStmt(const ComptimeForStmt& Node)
                {
                    sexp("ComptimeFor", [&]()
                         {
                             Out << ' ';
                             dumpForHeader(Node.Header);
                             Out << ' ';
                             dumpComptimeStmtBranch(Node.Body);
                         });
                }

                void visitLabeledStmt(const LabeledStmt& Node)
                {
                    sexp("Labeled", [&]()
                         {
                             Out << ' ';
                             dumpDeclName(Node.Label);
                             Out << ' ';
                             dumpNodePtr(Node.Body);
                         });
                }

                void visitComptimeBlockStmt(const ComptimeBlockStmt& Node)
                {
                    sexp("ComptimeBlock", [&]()
                         {
                             dumpAttributes(Node.Attributes);
                             Out << ' ';
                             dumpNodePtr(Node.Body);
                         });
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
                    sexp("Char", [&]()
                         {
                             Out << ' ';
                             dumpChar(Node.Value, Node.Raw);
                         });
                }

                void visitStringLiteralExpr(const StringLiteralExpr& Node)
                {
                    sexp("Str", [&]()
                         {
                             Out << ' ';
                             dumpString(Node.Decoded, Node.Mode);
                         });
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
                    sexp("Id", [&]()
                         {
                             Out << ' ';
                             dumpName(Node.Name);
                         });
                }

                void visitDynamicIdentExpr(const DynamicIdentExpr& Node)
                {
                    dumpSubstitutionNode("DynIdent", Node, Node.NameExpr);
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
                    sexp("SuperMember", [&]()
                         {
                             Out << ' ';
                             dumpDeclName(Node.Member);
                         });
                }

                void visitSuperCallExpr(const SuperCallExpr& Node)
                {
                    sexp("SuperCall", [&]()
                         {
                             dumpArguments(Node.Args);
                         });
                }

                void visitNewExpr(const NewExpr& Node)
                {
                    sexp("New", [&]()
                         {
                             Out << ' ';
                             if (Node.Placement != nullptr)
                             {
                                 dumpUnaryNode("At", Node.Placement);
                                 Out << ' ';
                             }
                             dumpNodePtr(Node.TargetType);
                             dumpArguments(Node.Args);
                         });
                }

                void visitParenExpr(const ParenExpr& Node)
                {
                    dumpUnaryNode("Paren", Node.Inner);
                }

                void visitTupleExpr(const TupleExpr& Node)
                {
                    sexp("Tuple", [&]()
                         {
                             dumpList(Node.Elements, [&](const TupleElement& Element)
                                      {
                                          dumpExpandable(Element.Value, Element.IsPackExpansion);
                                      });
                         });
                }

                void visitArrayLiteralExpr(const ArrayLiteralExpr& Node)
                {
                    sexp("Array", [&]()
                         {
                             dumpList(Node.Elements, [&](const ArrayElement& Element)
                                      {
                                          dumpExpandable(Element.Value, Element.IsPackExpansion);
                                      });
                         });
                }

                void visitArrayRepeatExpr(const ArrayRepeatExpr& Node)
                {
                    sexp("ArrayRepeat", [&]()
                         {
                             Out << ' ';
                             dumpExprPtr(Node.Value);
                             Out << ' ';
                             dumpExprPtr(Node.Count);
                         });
                }

                void visitMapLiteralExpr(const MapLiteralExpr& Node)
                {
                    sexp("Map", [&]()
                         {
                             dumpList(Node.Entries, [&](const MapEntry& Entry)
                                      {
                                          if (Entry.IsSpread)
                                          {
                                              dumpExpandable(Entry.KeyOrSpread, true);
                                              return;
                                          }
                                          Out << '(';
                                          dumpExprPtr(Entry.KeyOrSpread);
                                          Out << " : ";
                                          dumpExprPtr(Entry.Value);
                                          Out << ')';
                                      });
                         });
                }

                void visitUnresolvedSpreadCollectionExpr(const UnresolvedSpreadCollectionExpr& Node)
                {
                    sexp("SpreadCollection", [&]()
                         {
                             dumpList(Node.Spreads, [&](const SpreadItem& Spread)
                                      {
                                          dumpExprPtr(Spread.Value);
                                      });
                         });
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
                    sexp("Range", [&]()
                         {
                             Out << ' ' << (Node.Inclusive ? "..=" : "..") << ' ';
                             dumpOptionalExpr(Node.Start);
                             Out << ' ';
                             dumpOptionalExpr(Node.End);
                         });
                }

                void visitTypeTestExpr(const TypeTestExpr& Node)
                {
                    sexp("TypeTest", [&]()
                         {
                             Out << ' ' << (Node.Negated ? "!is" : "is") << ' ';
                             dumpExprPtr(Node.Value);
                             Out << ' ';
                             dumpNodePtr(Node.TargetType);
                         });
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
                    sexp(Node.IsComptime ? "ComptimeIfExpr" : "IfExpr", [&]()
                         {
                             Out << ' ';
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
                         });
                }

                void visitFuncTypeExpr(const FuncTypeExpr& Node)
                {
                    dumpUnaryNode("FuncTypeExpr", Node.Type);
                }

                void visitLambdaExpr(const LambdaExpr& Node)
                {
                    sexp("Lambda", [&]()
                         {
                             dumpAttributes(Node.Attributes);
                             if (Node.IsComptime)
                             {
                                 Out << " comptime";
                             }
                             if (Node.IsAsync)
                             {
                                 Out << " async";
                             }
                             if (Node.Captures.has_value())
                             {
                                 Out << ' ';
                                 sexp("Captures", [&]()
                                      {
                                          dumpList(*Node.Captures, [&](const CaptureItem& Cap)
                                                   {
                                                       Out << '(';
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
                                                   });
                                      });
                             }
                             Out << ' ';
                             sexp("Params", [&]()
                                  {
                                      for (const LambdaParam& Param : Node.Params)
                                      {
                                          if (const auto* Splice = Param.splice())
                                          {
                                              dumpSpliceParam(Splice->IsPackExpansion, Splice->Splice, "ParamSplice", "ParamSplicePack");
                                              continue;
                                          }
                                          const auto* Normal = Param.normal();
                                          if (Normal == nullptr)
                                          {
                                              continue;
                                          }
                                          Out << " (";
                                          if (Normal->Modifier != RefModifierKind::None)
                                          {
                                              Out << refModifierKindName(Normal->Modifier) << ' ';
                                          }
                                          dumpBindingName(Normal->Name);
                                          if (Normal->Type != nullptr)
                                          {
                                              Out << " : ";
                                              dumpNodePtr(Normal->Type);
                                          }
                                          if (Normal->IsPack)
                                          {
                                              Out << " ...";
                                          }
                                          if (Normal->DefaultValue != nullptr)
                                          {
                                              Out << " = ";
                                              dumpExprPtr(Normal->DefaultValue);
                                          }
                                          Out << ')';
                                      }
                                  });
                             if (Node.ReturnType != nullptr)
                             {
                                 Out << " -> ";
                                 dumpNodePtr(Node.ReturnType);
                             }
                             Out << ' ';
                             if (const BlockStmt* Block = Node.blockBody())
                             {
                                 dumpNodePtr(Block);
                             }
                             else
                             {
                                 dumpExprPtr(Node.exprBody());
                             }
                         });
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
                    sexp("Quote", [&]()
                         {
                             if (Node.KindExpr != nullptr)
                             {
                                 Out << " [";
                                 dumpExprPtr(Node.KindExpr);
                                 Out << ']';
                             }
                             dumpQuoteTokens(Node.Tokens);
                         });
                }

                void visitErrorExpr(const ErrorExpr&)
                {
                    Out << "(ErrorExpr)";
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
                    sexp("NamedType", [&]()
                         {
                             dumpList(Node.Segments, [&](const TypeSegment& Segment)
                                      {
                                          dumpTypeSegment(Segment);
                                      });
                         });
                }

                void visitFuncType(const FuncType& Node)
                {
                    sexp("FuncType", [&]()
                         {
                             dumpAttributes(Node.Attributes);
                             if (Node.Spelling == FuncTypeSpelling::FuncPtr)
                             {
                                 Out << " func_ptr";
                             }
                             Out << ' ';
                             sexp("Params", [&]()
                                  {
                                      dumpList(Node.Params, [&](const FuncTypeParam& Param)
                                               {
                                                   Out << '(';
                                                   dumpNodePtr(Param.Type);
                                                   if (Param.IsPackExpansion)
                                                   {
                                                       Out << " ...";
                                                   }
                                                   Out << ')';
                                               });
                                      if (Node.HasCVariadic)
                                      {
                                          Out << " ...";
                                      }
                                  });
                             Out << " -> ";
                             dumpNodePtr(Node.ReturnType);
                         });
                }

                void visitParenType(const ParenType& Node)
                {
                    sexp("ParenType", [&]()
                         {
                             Out << ' ';
                             dumpExprPtr(Node.Inner);
                             dumpTypeSegmentSuffixes(Node.Suffixes);
                             dumpList(Node.TailSegments, [&](const TypeSegment& Segment)
                                      {
                                          dumpTypeSegment(Segment);
                                      });
                         });
                }

                void visitErrorType(const ErrorType&)
                {
                    Out << "(ErrorType)";
                }

            private:
                // Keep direct ExprVisitor dispatch private so callers always enter through the iterative worklist.
                using ExprVisitor<Dumper>::visit;

                template <typename BodyFn>
                void sexp(std::string_view Tag, BodyFn&& Body)
                {
                    Out << '(' << Tag;
                    Body();
                    Out << ')';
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
                            Out << "<null>";
                            return;
                        }
                        visit(*Node);
                    }
                }

                template <typename NodeType>
                void dumpUnaryNode(std::string_view Tag, const NodeType* Node)
                {
                    sexp(Tag, [&]()
                         {
                             Out << ' ';
                             dumpNodePtr(Node);
                         });
                }

                template <typename RangeType, typename ItemFn>
                void dumpList(const RangeType& Items, ItemFn&& DumpItem)
                {
                    for (const auto& Item : Items)
                    {
                        Out << ' ';
                        DumpItem(Item);
                    }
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

                template <typename CondFn, typename ThenFn, typename ElifRange, typename ElifCondFn, typename ElifBodyFn, typename ElseFn>
                void dumpIfChainBody(CondFn&& DumpCond, ThenFn&& DumpThen, const ElifRange& Elifs, ElifCondFn&& DumpElifCond, ElifBodyFn&& DumpElifBody, bool HasElse, ElseFn&& DumpElse)
                {
                    DumpCond();
                    Out << ' ';
                    DumpThen();
                    for (const auto& Elif : Elifs)
                    {
                        Out << " elif ";
                        DumpElifCond(Elif);
                        Out << ' ';
                        DumpElifBody(Elif);
                    }
                    if (HasElse)
                    {
                        Out << " else ";
                        DumpElse();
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

                void dumpName(core::Name Value)
                {
                    Out << core::NamePool::instance().text(Value);
                }

                void dumpDottedPath(std::span<const core::Name> Segments)
                {
                    for (std::size_t Index = 0; Index < Segments.size(); ++Index)
                    {
                        if (Index > 0)
                        {
                            Out << '.';
                        }
                        dumpName(Segments[Index]);
                    }
                }

                void dumpOptionalAlias(core::Name Alias)
                {
                    if (Alias.valid())
                    {
                        Out << " as ";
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
                        Out << "<none>";
                    }
                }

                void dumpOptionalExprStmt(std::string_view Tag, const Expr* Value)
                {
                    sexp(Tag, [&]()
                         {
                             if (Value != nullptr)
                             {
                                 Out << ' ';
                                 dumpExprPtr(Value);
                             }
                         });
                }

                void dumpLabeledJump(std::string_view Tag, const DeclName& Label)
                {
                    sexp(Tag, [&]()
                         {
                             if (Label.valid())
                             {
                                 Out << ' ';
                                 dumpDeclName(Label);
                             }
                         });
                }

                void dumpSlotJump(std::string_view Tag, DeclSlotKind Slot, const DeclName& Label)
                {
                    sexp(Tag, [&]()
                         {
                             Out << ' ' << declSlotKindName(Slot);
                             if (Label.valid())
                             {
                                 Out << ' ';
                                 dumpDeclName(Label);
                             }
                         });
                }

                void dumpStmtSequence(std::string_view Tag, std::span<Stmt* const> Statements)
                {
                    sexp(Tag, [&]()
                         {
                             dumpList(Statements, [&](const Stmt* Item)
                                      {
                                          dumpNodePtr(Item);
                                      });
                         });
                }

                void dumpMembers(std::span<Decl* const> Members)
                {
                    Out << ' ';
                    sexp("Members", [&]()
                         {
                             dumpList(Members, [&](const Decl* Member)
                                      {
                                          dumpNodePtr(Member);
                                      });
                         });
                }

                template <typename NodeType>
                void dumpSubstitutionNode(std::string_view Tag, const NodeType& Node, const Expr* Inner)
                {
                    Out << '(' << Tag;
                    if (Node.Substitution.isBound())
                    {
                        Out << '@' << Node.Substitution.Owner << '#' << Node.Substitution.Index;
                    }
                    Out << ' ';
                    dumpExprPtr(Inner);
                    Out << ')';
                }

                void dumpSpliceParam(bool IsPack, const SpliceExpr* Splice, std::string_view SingleTag, std::string_view PackTag)
                {
                    Out << ' ';
                    dumpUnaryNode(IsPack ? PackTag : SingleTag, Splice);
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
                    if (const auto* Name = Target->name())
                    {
                        dumpBindingName(*Name);
                        return;
                    }
                    sexp("TupleBinding", [&]()
                         {
                             dumpList(Target->elements(), [&](const TupleBindingItem& Item)
                                      {
                                          if (const auto* Rest = Item.rest())
                                          {
                                              sexp("Rest", [&]()
                                                   {
                                                       if (Rest->Name.has_value())
                                                       {
                                                           Out << ' ';
                                                           dumpDeclName(*Rest->Name);
                                                       }
                                                   });
                                          }
                                          else
                                          {
                                              dumpBindingTarget(Item.subTarget());
                                          }
                                      });
                         });
                }

                void dumpArgument(const Argument& Arg)
                {
                    if (Arg.Label.has_value())
                    {
                        sexp("NamedArg", [&]()
                             {
                                 Out << ' ';
                                 dumpDeclName(*Arg.Label);
                                 Out << ' ';
                                 dumpExprPtr(Arg.Value);
                             });
                    }
                    else
                    {
                        dumpExpandable(Arg.Value, Arg.IsPackExpansion);
                    }
                }

                void dumpArguments(std::span<const Argument> Args)
                {
                    dumpList(Args, [&](const Argument& Arg)
                             {
                                 dumpArgument(Arg);
                             });
                }

                void dumpOptionalArgs(const std::optional<std::span<const Argument>>& Args)
                {
                    if (Args.has_value())
                    {
                        Out << ' ';
                        sexp("Args", [&]()
                             {
                                 dumpArguments(*Args);
                             });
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
                    sexp("MetaPath", [&]()
                         {
                             dumpList(Path.Segments, [&](const DeclName& Seg)
                                      {
                                          dumpDeclName(Seg);
                                      });
                             if (Path.GenericArgs.has_value())
                             {
                                 Out << ' ';
                                 dumpGenericArgs(*Path.GenericArgs);
                             }
                         });
                }

                void dumpAttributes(std::span<const Attribute> Attributes)
                {
                    dumpList(Attributes, [&](const Attribute& Attr)
                             {
                                 sexp("Attr", [&]()
                                      {
                                          dumpList(Attr.Items, [&](const AttrItem& Item)
                                                   {
                                                       sexp("Item", [&]()
                                                            {
                                                                Out << ' ';
                                                                dumpMetaPath(Item.Path);
                                                                dumpOptionalArgs(Item.Args);
                                                            });
                                                   });
                                      });
                             });
                }

                void dumpDecorators(std::span<const Decorator> Decorators)
                {
                    dumpList(Decorators, [&](const Decorator& Deco)
                             {
                                 sexp("Deco", [&]()
                                      {
                                          Out << ' ';
                                          dumpMetaPath(Deco.Path);
                                          dumpOptionalArgs(Deco.Args);
                                      });
                             });
                }

                void dumpWhereClause(const WhereClause* Where)
                {
                    if (Where == nullptr)
                    {
                        return;
                    }
                    Out << ' ';
                    sexp("Where", [&]()
                         {
                             dumpList(Where->Items, [&](const WhereItem& Item)
                                      {
                                          dumpExpandable(Item.Predicate, Item.PackExpansion.has_value());
                                      });
                         });
                }

                void dumpTemplateHeader(const TemplateHeader* Header)
                {
                    if (Header == nullptr)
                    {
                        return;
                    }
                    Out << ' ';
                    sexp("Template", [&]()
                         {
                             for (const TemplateParam& Param : Header->Params)
                             {
                                 if (const auto* Splice = Param.splice())
                                 {
                                     dumpSpliceParam(Splice->IsPackExpansion, Splice->Splice, "TParamSplice", "TParamSplicePack");
                                     continue;
                                 }
                                 const auto* Normal = Param.normal();
                                 if (Normal == nullptr)
                                 {
                                     continue;
                                 }
                                 Out << ' ';
                                 sexp("TParam", [&]()
                                      {
                                          Out << ' ';
                                          dumpDeclName(Normal->Name);
                                          Out << ' ';
                                          dumpNodePtr(Normal->Type);
                                          if (Normal->IsPack)
                                          {
                                              Out << " ...";
                                          }
                                          if (Normal->DefaultValue != nullptr)
                                          {
                                              Out << " = ";
                                              dumpExprPtr(Normal->DefaultValue);
                                          }
                                      });
                             }
                             dumpWhereClause(Header->Where);
                         });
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

                void dumpBaseType(const BaseType& Base)
                {
                    dumpExpandable(Base.Type, Base.IsPackExpansion);
                }

                void dumpComptimeBaseBranch(const ComptimeBaseBranch& Branch)
                {
                    if (Branch.isSpliceBlock())
                    {
                        sexp("SpliceBases", [&]()
                             {
                                 dumpList(Branch.items(), [&](const BaseItem& Item)
                                          {
                                              dumpBaseItem(Item);
                                          });
                             });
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
                        Out << "<null>";
                        return;
                    }
                    sexp("ComptimeBaseIf", [&]()
                         {
                             Out << ' ';
                             dumpIfChainBody([&]()
                                             {
                                                 dumpExprPtr(Cond->Condition);
                                             },
                                             [&]()
                                             {
                                                 dumpComptimeBaseBranch(Cond->ThenBranch);
                                             },
                                             Cond->ElifBranches, [&](const ComptimeBaseElifBranch& Elif)
                                             {
                                                 dumpExprPtr(Elif.Condition);
                                             },
                                             [&](const ComptimeBaseElifBranch& Elif)
                                             {
                                                 dumpComptimeBaseBranch(Elif.Branch);
                                             },
                                             Cond->ElseBranch.has_value(), [&]()
                                             {
                                                 dumpComptimeBaseBranch(*Cond->ElseBranch);
                                             });
                         });
                }

                void dumpBases(std::span<const BaseItem> Bases)
                {
                    if (Bases.empty())
                    {
                        return;
                    }
                    Out << ' ';
                    sexp("Bases", [&]()
                         {
                             dumpList(Bases, [&](const BaseItem& Base)
                                      {
                                          dumpBaseItem(Base);
                                      });
                         });
                }

                void dumpInitClause(const StmtInit& Init)
                {
                    if (Init.InitDecl != nullptr)
                    {
                        dumpNodePtr(Init.InitDecl);
                    }
                    else
                    {
                        dumpStmtSequence("Init", Init.InitStmts);
                    }
                }

                void dumpInitExprHeader(const InitExprHeader& Header)
                {
                    if (Header.Init.empty())
                    {
                        dumpExprPtr(Header.Condition);
                        return;
                    }
                    sexp("InitCond", [&]()
                         {
                             Out << ' ';
                             dumpInitClause(Header.Init);
                             Out << ' ';
                             dumpExprPtr(Header.Condition);
                         });
                }

                void dumpMetaOptions(std::span<const MetaOption> Options)
                {
                    Out << ' ';
                    sexp("Options", [&]()
                         {
                             dumpList(Options, [&](const MetaOption& Option)
                                      {
                                          Out << '(';
                                          dumpName(Option.Key);
                                          Out << ' ';
                                          dumpExprPtr(Option.Value);
                                          Out << ')';
                                      });
                         });
                }

                void dumpForHeader(const ForHeader& Header)
                {
                    if (const auto* ForIn = Header.forIn())
                    {
                        sexp("ForIn", [&]()
                             {
                                 if (ForIn->RefModifier != RefModifierKind::None)
                                 {
                                     Out << ' ' << refModifierKindName(ForIn->RefModifier);
                                 }
                                 else if (ForIn->Mutability.has_value())
                                 {
                                     Out << ' ' << mutabilityKindName(*ForIn->Mutability);
                                 }
                                 Out << ' ';
                                 dumpBindingTarget(ForIn->Target);
                                 if (ForIn->Type != nullptr)
                                 {
                                     Out << " : ";
                                     dumpNodePtr(ForIn->Type);
                                 }
                                 Out << " in ";
                                 dumpExprPtr(ForIn->Iterable);
                             });
                    }
                    else if (const auto* Classic = Header.classic())
                    {
                        sexp("ForClassic", [&]()
                             {
                                 Out << ' ';
                                 dumpInitClause(Classic->Init);
                                 Out << ' ';
                                 dumpOptionalExpr(Classic->Condition);
                                 Out << ' ';
                                 dumpStmtSequence("Step", Classic->StepStmts);
                             });
                    }
                }

                void dumpDeclSpliceBranch(const DeclSpliceBranch& Branch)
                {
                    if (const auto* Splice = Branch.spliceDecl())
                    {
                        dumpNodePtr(Splice);
                        return;
                    }
                    sexp("SpliceDecls", [&]()
                         {
                             dumpList(Branch.decls(), [&](const Decl* Item)
                                      {
                                          dumpNodePtr(Item);
                                      });
                         });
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
                            Out << "...[";
                            dumpExprPtr(Suffix.packIndex());
                            Out << ']';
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

                void dumpQuoteTokens(std::span<const QuoteToken> Tokens)
                {
                    QuoteTraversal Tree(Tokens);
                    while (const auto Step = Tree.next())
                    {
                        if (Step->Closing)
                        {
                            Out << ')';
                            continue;
                        }
                        Out << ' ';
                        const QuoteToken& Entry = Step->Item;
                        switch (Entry.Kind)
                        {
                        case QuoteTokenKind::RawToken:
                            if (const auto* Raw = Entry.raw())
                            {
                                sexp("QRaw", [&]()
                                     {
                                         Out << ' ' << tokenizer::tokenKindName(Raw->Kind);
                                         if (const auto* Ident = std::get_if<core::Name>(&Raw->Payload))
                                         {
                                             if (Ident->valid())
                                             {
                                                 Out << ' ';
                                                 dumpName(*Ident);
                                             }
                                         }
                                         else if (const auto* Num = std::get_if<QuoteNumericPayload>(&Raw->Payload))
                                         {
                                             if (!Num->Raw.empty())
                                             {
                                                 Out << ' ' << Num->Raw;
                                             }
                                         }
                                         else if (const auto* Str = std::get_if<QuoteStringPayload>(&Raw->Payload))
                                         {
                                             Out << ' ';
                                             dumpString(Str->Decoded, Str->Mode);
                                         }
                                         else if (const auto* Ch = std::get_if<QuoteCharPayload>(&Raw->Payload))
                                         {
                                             Out << ' ';
                                             dumpChar(Ch->Value, Ch->Raw);
                                         }
                                     });
                            }
                            break;
                        case QuoteTokenKind::Splice:
                            dumpUnaryNode("QSplice", Entry.placeholder() ? Entry.placeholder()->Splice : nullptr);
                            break;
                        case QuoteTokenKind::DynamicIdent:
                            dumpUnaryNode("QDynIdent", Entry.placeholder() ? Entry.placeholder()->Splice : nullptr);
                            break;
                        case QuoteTokenKind::Substitution:
                            if (const auto* Info = Entry.placeholder())
                            {
                                dumpUnaryNode(Info->IsDynamicIdent ? "QSubstDyn" : "QSubst", Info->Splice);
                            }
                            break;
                        case QuoteTokenKind::SpliceBraceGroup:
                            Out << "(QSpliceBrace";
                            break;
                        case QuoteTokenKind::EscapedSpliceGroup:
                            if (const auto* Group = Entry.group())
                            {
                                Out << (Group->IsDynamicIdent ? "(QEscapedDyn " : "(QEscaped ") << Group->DollarCount;
                            }
                            break;
                        case QuoteTokenKind::DelimitedGroup:
                            if (const auto* Group = Entry.group())
                            {
                                Out << "(QGroup " << quoteDelimiterKindName(Group->Delimiter);
                            }
                            break;
                        }
                    }
                }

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
