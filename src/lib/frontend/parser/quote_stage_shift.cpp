#include "parser_internal.h"
#include "ink/frontend/ast/ast_visitor.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

namespace ink::frontend::parser::detail
{
    namespace
    {
        constexpr std::uint32_t incrementStage(std::uint32_t Stage) noexcept
        {
            return Stage < std::numeric_limits<std::uint32_t>::max() ? Stage + 1U : Stage;
        }

        // Non-mutating copy-on-write AST rewriter that advances SubstitutionStage by +1 on all
        // free quote-substitution SpliceExpr nodes outside nested QuoteExpr::Tokens.
        class QuoteStageShifter final : public ast::DeclVisitor<QuoteStageShifter, ast::Decl*>, public ast::StmtVisitor<QuoteStageShifter, ast::Stmt*>, public ast::ExprVisitor<QuoteStageShifter, ast::Expr*>, public ast::TypeVisitor<QuoteStageShifter, ast::TypeNode*>, public ast::PatternVisitor<QuoteStageShifter, ast::Pattern*>
        {
            public:
                using DeclVisitor::visit;
                using ExprVisitor::visit;
                using PatternVisitor::visit;
                using StmtVisitor::visit;
                using TypeVisitor::visit;

                explicit QuoteStageShifter(ast::ASTContext& Ast) noexcept
                    : Ast(Ast)
                {
                }

                ast::Expr* shiftExpr(ast::Expr* Node)
                {
                    return Node == nullptr ? nullptr : visit(*Node);
                }

                ast::Stmt* shiftStmt(ast::Stmt* Node)
                {
                    return Node == nullptr ? nullptr : visit(*Node);
                }

                ast::Decl* shiftDecl(ast::Decl* Node)
                {
                    return Node == nullptr ? nullptr : visit(*Node);
                }

                ast::TypeNode* shiftType(ast::TypeNode* Node)
                {
                    return Node == nullptr ? nullptr : visit(*Node);
                }

                ast::Pattern* shiftPattern(ast::Pattern* Node)
                {
                    return Node == nullptr ? nullptr : visit(*Node);
                }

                ast::SpliceExpr* shiftSpliceExpr(ast::SpliceExpr* Node)
                {
                    return Node == nullptr ? nullptr : ast::cast<ast::SpliceExpr>(visit(*Node));
                }

                ast::NamedType* shiftNamedType(ast::NamedType* Node)
                {
                    return Node == nullptr ? nullptr : ast::cast<ast::NamedType>(visit(*Node));
                }

                ast::FuncType* shiftFuncType(ast::FuncType* Node)
                {
                    return Node == nullptr ? nullptr : ast::cast<ast::FuncType>(visit(*Node));
                }

                ast::BlockStmt* shiftBlockStmt(ast::BlockStmt* Node)
                {
                    return Node == nullptr ? nullptr : ast::cast<ast::BlockStmt>(visit(*Node));
                }

                ast::SpliceBlockStmt* shiftSpliceBlockStmt(ast::SpliceBlockStmt* Node)
                {
                    return Node == nullptr ? nullptr : ast::cast<ast::SpliceBlockStmt>(visit(*Node));
                }

                ast::IfStmt* shiftIfStmt(ast::IfStmt* Node)
                {
                    return Node == nullptr ? nullptr : ast::cast<ast::IfStmt>(visit(*Node));
                }

                ast::ComptimeIfStmt* shiftComptimeIfStmt(ast::ComptimeIfStmt* Node)
                {
                    return Node == nullptr ? nullptr : ast::cast<ast::ComptimeIfStmt>(visit(*Node));
                }

                ast::SpliceDecl* shiftSpliceDecl(ast::SpliceDecl* Node)
                {
                    return Node == nullptr ? nullptr : ast::cast<ast::SpliceDecl>(visit(*Node));
                }

                ast::ComptimeDeclIf* shiftComptimeDeclIf(ast::ComptimeDeclIf* Node)
                {
                    return Node == nullptr ? nullptr : ast::cast<ast::ComptimeDeclIf>(visit(*Node));
                }

                // --- Shared compound helpers ---
                template <typename ElementType, typename FnType>
                std::span<const ElementType> shiftSpan(std::span<const ElementType> Items, FnType&& Transform, bool& Changed)
                {
                    if (Items.empty())
                    {
                        return Items;
                    }
                    std::vector<ElementType> Updated;
                    bool LocalChanged = false;
                    for (std::size_t Index = 0; Index < Items.size(); ++Index)
                    {
                        bool ItemChanged = false;
                        ElementType Transformed = Transform(Items[Index], ItemChanged);
                        if (ItemChanged)
                        {
                            if (!LocalChanged)
                            {
                                LocalChanged = true;
                                Updated.reserve(Items.size());
                                Updated.insert(Updated.end(), Items.begin(), Items.begin() + static_cast<std::ptrdiff_t>(Index));
                            }
                            Updated.push_back(Transformed);
                        }
                        else if (LocalChanged)
                        {
                            Updated.push_back(Items[Index]);
                        }
                    }
                    if (!LocalChanged)
                    {
                        return Items;
                    }
                    Changed = true;
                    return Ast.copySpan(Updated);
                }

                ast::DeclName shiftDeclName(const ast::DeclName& Value, bool& Changed)
                {
                    if (Value.Kind != ast::DeclNameKind::Splice)
                    {
                        return Value;
                    }
                    ast::SpliceExpr* NewSplice = shiftSpliceExpr(Value.Splice);
                    if (NewSplice == Value.Splice)
                    {
                        return Value;
                    }
                    Changed = true;
                    return ast::DeclName::makeSplice(NewSplice, Value.Span);
                }

                ast::BindingName shiftBindingName(const ast::BindingName& Value, bool& Changed)
                {
                    if (Value.Kind != ast::BindingNameKind::Splice)
                    {
                        return Value;
                    }
                    ast::SpliceExpr* NewSplice = shiftSpliceExpr(Value.Splice);
                    if (NewSplice == Value.Splice)
                    {
                        return Value;
                    }
                    Changed = true;
                    return ast::BindingName{ast::BindingNameKind::Splice, core::NAME_None, NewSplice, Value.Span};
                }

                ast::Argument shiftArgument(const ast::Argument& Item, bool& Changed)
                {
                    bool LocalChanged = false;
                    ast::DeclName Label = Item.HasLabel ? shiftDeclName(Item.Label, LocalChanged) : Item.Label;
                    ast::Expr* Value = shiftExpr(Item.Value);
                    if (!LocalChanged && Value == Item.Value)
                    {
                        return Item;
                    }
                    Changed = true;
                    return ast::Argument{Item.HasLabel, Label, Value, Item.IsPackExpansion, Item.Span};
                }

                ast::GenericArg shiftGenericArg(const ast::GenericArg& Item, bool& Changed)
                {
                    bool LocalChanged = false;
                    ast::DeclName Label = Item.HasLabel ? shiftDeclName(Item.Label, LocalChanged) : Item.Label;
                    ast::Expr* Value = shiftExpr(Item.Value);
                    if (!LocalChanged && Value == Item.Value)
                    {
                        return Item;
                    }
                    Changed = true;
                    return ast::GenericArg{Item.HasLabel, Label, Value, Item.IsPackExpansion, Item.Span};
                }

                std::span<const ast::Argument> shiftArguments(std::span<const ast::Argument> Items, bool& Changed)
                {
                    return shiftSpan(Items, [this](const ast::Argument& Item, bool& ItemChanged)
                                     {
                                         return shiftArgument(Item, ItemChanged);
                                     },
                                     Changed);
                }

                std::span<const ast::GenericArg> shiftGenericArgs(std::span<const ast::GenericArg> Items, bool& Changed)
                {
                    return shiftSpan(Items, [this](const ast::GenericArg& Item, bool& ItemChanged)
                                     {
                                         return shiftGenericArg(Item, ItemChanged);
                                     },
                                     Changed);
                }

                ast::AttrItem shiftAttrItem(const ast::AttrItem& Item, bool& Changed)
                {
                    bool LocalChanged = false;
                    ast::NamedType* Path = shiftNamedType(Item.Path);
                    std::span<const ast::Argument> Args = Item.HasArgs ? shiftArguments(Item.Args, LocalChanged) : Item.Args;
                    if (!LocalChanged && Path == Item.Path)
                    {
                        return Item;
                    }
                    Changed = true;
                    return ast::AttrItem{Path, Item.HasArgs, Args, Item.Span};
                }

                ast::Attribute shiftAttribute(const ast::Attribute& Item, bool& Changed)
                {
                    bool LocalChanged = false;
                    std::span<const ast::AttrItem> Items = shiftSpan(Item.Items, [this](const ast::AttrItem& Entry, bool& EntryChanged)
                                                                     {
                                                                         return shiftAttrItem(Entry, EntryChanged);
                                                                     },
                                                                     LocalChanged);
                    if (!LocalChanged)
                    {
                        return Item;
                    }
                    Changed = true;
                    return ast::Attribute{Items, Item.Span};
                }

                std::span<const ast::Attribute> shiftAttributes(std::span<const ast::Attribute> Items, bool& Changed)
                {
                    return shiftSpan(Items, [this](const ast::Attribute& Item, bool& ItemChanged)
                                     {
                                         return shiftAttribute(Item, ItemChanged);
                                     },
                                     Changed);
                }

                ast::Decorator shiftDecorator(const ast::Decorator& Item, bool& Changed)
                {
                    bool LocalChanged = false;
                    ast::NamedType* Path = shiftNamedType(Item.Path);
                    std::span<const ast::Argument> Args = Item.HasArgs ? shiftArguments(Item.Args, LocalChanged) : Item.Args;
                    if (!LocalChanged && Path == Item.Path)
                    {
                        return Item;
                    }
                    Changed = true;
                    return ast::Decorator{Path, Item.HasArgs, Args, Item.Span};
                }

                std::span<const ast::Decorator> shiftDecorators(std::span<const ast::Decorator> Items, bool& Changed)
                {
                    return shiftSpan(Items, [this](const ast::Decorator& Item, bool& ItemChanged)
                                     {
                                         return shiftDecorator(Item, ItemChanged);
                                     },
                                     Changed);
                }

                ast::WhereClause* shiftWhereClause(ast::WhereClause* Where)
                {
                    if (Where == nullptr)
                    {
                        return nullptr;
                    }
                    bool LocalChanged = false;
                    std::span<ast::Expr* const> Predicates = shiftSpan(Where->Predicates, [this](ast::Expr* Entry, bool& EntryChanged)
                                                                       {
                                                                           ast::Expr* Shifted = shiftExpr(Entry);
                                                                           if (Shifted != Entry)
                                                                           {
                                                                               EntryChanged = true;
                                                                           }
                                                                           return Shifted;
                                                                       },
                                                                       LocalChanged);
                    if (!LocalChanged)
                    {
                        return Where;
                    }
                    return Ast.make<ast::WhereClause>(ast::WhereClause{Predicates, Where->Span});
                }

                ast::TemplateParam shiftTemplateParam(const ast::TemplateParam& Item, bool& Changed)
                {
                    ast::TypeNode* Type = shiftType(Item.Type);
                    ast::Expr* DefaultValue = shiftExpr(Item.DefaultValue);
                    if (Type == Item.Type && DefaultValue == Item.DefaultValue)
                    {
                        return Item;
                    }
                    Changed = true;
                    return ast::TemplateParam{Item.Name, Item.NameSpan, Type, Item.IsPack, DefaultValue, Item.Span};
                }

                ast::TemplateHeader* shiftTemplateHeader(ast::TemplateHeader* Header)
                {
                    if (Header == nullptr)
                    {
                        return nullptr;
                    }
                    bool LocalChanged = false;
                    std::span<const ast::TemplateParam> Params = shiftSpan(Header->Params, [this](const ast::TemplateParam& Entry, bool& EntryChanged)
                                                                           {
                                                                               return shiftTemplateParam(Entry, EntryChanged);
                                                                           },
                                                                           LocalChanged);
                    ast::WhereClause* Where = shiftWhereClause(Header->Where);
                    if (!LocalChanged && Where == Header->Where)
                    {
                        return Header;
                    }
                    return Ast.make<ast::TemplateHeader>(ast::TemplateHeader{Params, Where, Header->Span});
                }

                ast::DeclModifiers shiftDeclModifiers(const ast::DeclModifiers& Modifiers, bool& Changed)
                {
                    bool LocalChanged = false;
                    std::span<const ast::Attribute> Attributes = shiftAttributes(Modifiers.Attributes, LocalChanged);
                    std::span<const ast::Decorator> Decorators = shiftDecorators(Modifiers.Decorators, LocalChanged);
                    ast::TemplateHeader* Template = shiftTemplateHeader(Modifiers.Template);
                    if (!LocalChanged && Template == Modifiers.Template)
                    {
                        return Modifiers;
                    }
                    Changed = true;
                    ast::DeclModifiers Result = Modifiers;
                    Result.Attributes = Attributes;
                    Result.Decorators = Decorators;
                    Result.Template = Template;
                    return Result;
                }

                ast::Param shiftParam(const ast::Param& Item, bool& Changed)
                {
                    if (Item.IsSplice)
                    {
                        ast::SpliceExpr* Splice = shiftSpliceExpr(Item.Splice);
                        if (Splice == Item.Splice)
                        {
                            return Item;
                        }
                        Changed = true;
                        return ast::Param{true, Splice, Item.Modifier, Item.Name, Item.Type, Item.IsPack, Item.DefaultValue, Item.Span};
                    }
                    bool LocalChanged = false;
                    ast::BindingName Name = shiftBindingName(Item.Name, LocalChanged);
                    ast::TypeNode* Type = shiftType(Item.Type);
                    ast::Expr* DefaultValue = shiftExpr(Item.DefaultValue);
                    if (!LocalChanged && Type == Item.Type && DefaultValue == Item.DefaultValue)
                    {
                        return Item;
                    }
                    Changed = true;
                    return ast::Param{false, nullptr, Item.Modifier, Name, Type, Item.IsPack, DefaultValue, Item.Span};
                }

                ast::ParamList shiftParamList(const ast::ParamList& Params, bool& Changed)
                {
                    bool LocalChanged = false;
                    std::span<const ast::Param> Items = shiftSpan(Params.Params, [this](const ast::Param& Entry, bool& EntryChanged)
                                                                  {
                                                                      return shiftParam(Entry, EntryChanged);
                                                                  },
                                                                  LocalChanged);
                    if (!LocalChanged)
                    {
                        return Params;
                    }
                    Changed = true;
                    return ast::ParamList{Items, Params.HasCVariadic, Params.VariadicSpan, Params.Span};
                }

                std::span<const ast::BaseType> shiftBaseTypes(std::span<const ast::BaseType> Items, bool& Changed)
                {
                    return shiftSpan(Items, [this](const ast::BaseType& Entry, bool& EntryChanged)
                                     {
                                         ast::TypeNode* Type = shiftType(Entry.Type);
                                         if (Type == Entry.Type)
                                         {
                                             return Entry;
                                         }
                                         EntryChanged = true;
                                         return ast::BaseType{Type, Entry.IsPackExpansion, Entry.Span};
                                     },
                                     Changed);
                }

                std::span<const ast::MetaOption> shiftMetaOptions(std::span<const ast::MetaOption> Items, bool& Changed)
                {
                    return shiftSpan(Items, [this](const ast::MetaOption& Entry, bool& EntryChanged)
                                     {
                                         ast::Expr* Value = shiftExpr(Entry.Value);
                                         if (Value == Entry.Value)
                                         {
                                             return Entry;
                                         }
                                         EntryChanged = true;
                                         return ast::MetaOption{Entry.Key, Entry.KeySpan, Value, Entry.Span};
                                     },
                                     Changed);
                }

                ast::TupleBindingItem shiftTupleBindingItem(const ast::TupleBindingItem& Item, bool& Changed)
                {
                    if (Item.IsRest)
                    {
                        if (!Item.HasRestName)
                        {
                            return Item;
                        }
                        bool LocalChanged = false;
                        ast::DeclName RestName = shiftDeclName(Item.RestName, LocalChanged);
                        if (!LocalChanged)
                        {
                            return Item;
                        }
                        Changed = true;
                        return ast::TupleBindingItem{true, true, RestName, nullptr, Item.Span};
                    }
                    ast::BindingTarget* SubTarget = shiftBindingTarget(Item.SubTarget);
                    if (SubTarget == Item.SubTarget)
                    {
                        return Item;
                    }
                    Changed = true;
                    return ast::TupleBindingItem{false, false, {}, SubTarget, Item.Span};
                }

                ast::BindingTarget* shiftBindingTarget(ast::BindingTarget* Target)
                {
                    if (Target == nullptr)
                    {
                        return nullptr;
                    }
                    bool LocalChanged = false;
                    if (Target->Kind == ast::BindingTargetKind::Name)
                    {
                        ast::BindingName Name = shiftBindingName(Target->Name, LocalChanged);
                        if (!LocalChanged)
                        {
                            return Target;
                        }
                        return Ast.make<ast::BindingTarget>(ast::BindingTarget{ast::BindingTargetKind::Name, Name, {}, Target->Span});
                    }
                    std::span<const ast::TupleBindingItem> Elements = shiftSpan(Target->Elements, [this](const ast::TupleBindingItem& Entry, bool& EntryChanged)
                                                                                {
                                                                                    return shiftTupleBindingItem(Entry, EntryChanged);
                                                                                },
                                                                                LocalChanged);
                    if (!LocalChanged)
                    {
                        return Target;
                    }
                    return Ast.make<ast::BindingTarget>(ast::BindingTarget{ast::BindingTargetKind::Tuple, {}, Elements, Target->Span});
                }

                ast::VarBinding shiftVarBinding(const ast::VarBinding& Item, bool& Changed)
                {
                    ast::BindingTarget* Target = shiftBindingTarget(Item.Target);
                    ast::TypeNode* Type = shiftType(Item.Type);
                    ast::Expr* Init = shiftExpr(Item.Init);
                    if (Target == Item.Target && Type == Item.Type && Init == Item.Init)
                    {
                        return Item;
                    }
                    Changed = true;
                    return ast::VarBinding{Target, Type, Init, Item.Span};
                }

                ast::EnumPayloadField shiftEnumPayloadField(const ast::EnumPayloadField& Item, bool& Changed)
                {
                    bool LocalChanged = false;
                    ast::DeclName Name = Item.HasName ? shiftDeclName(Item.Name, LocalChanged) : Item.Name;
                    ast::TypeNode* Type = shiftType(Item.Type);
                    if (!LocalChanged && Type == Item.Type)
                    {
                        return Item;
                    }
                    Changed = true;
                    return ast::EnumPayloadField{Item.HasName, Name, Type, Item.IsPackExpansion, Item.Span};
                }

                ast::EnumVariant shiftEnumVariant(const ast::EnumVariant& Item, bool& Changed)
                {
                    bool LocalChanged = false;
                    ast::DeclName Name = shiftDeclName(Item.Name, LocalChanged);
                    std::span<const ast::EnumPayloadField> Payload = Item.HasPayload ? shiftSpan(Item.Payload, [this](const ast::EnumPayloadField& Entry, bool& EntryChanged)
                                                                                                 {
                                                                                                     return shiftEnumPayloadField(Entry, EntryChanged);
                                                                                                 },
                                                                                                 LocalChanged)
                                                                                     : Item.Payload;
                    ast::Expr* Discriminant = shiftExpr(Item.Discriminant);
                    if (!LocalChanged && Discriminant == Item.Discriminant)
                    {
                        return Item;
                    }
                    Changed = true;
                    return ast::EnumVariant{Name, Item.HasPayload, Payload, Discriminant, Item.Span};
                }

                std::span<ast::Stmt* const> shiftStmtSpan(std::span<ast::Stmt* const> Items, bool& Changed)
                {
                    return shiftSpan(Items, [this](ast::Stmt* Entry, bool& EntryChanged)
                                     {
                                         ast::Stmt* Shifted = shiftStmt(Entry);
                                         if (Shifted != Entry)
                                         {
                                             EntryChanged = true;
                                         }
                                         return Shifted;
                                     },
                                     Changed);
                }

                std::span<ast::Decl* const> shiftDeclSpan(std::span<ast::Decl* const> Items, bool& Changed)
                {
                    return shiftSpan(Items, [this](ast::Decl* Entry, bool& EntryChanged)
                                     {
                                         ast::Decl* Shifted = shiftDecl(Entry);
                                         if (Shifted != Entry)
                                         {
                                             EntryChanged = true;
                                         }
                                         return Shifted;
                                     },
                                     Changed);
                }

                ast::ForHeader shiftForHeader(const ast::ForHeader& Header, bool& Changed)
                {
                    if (Header.IsForIn)
                    {
                        ast::BindingTarget* Target = shiftBindingTarget(Header.ForIn.Target);
                        ast::TypeNode* Type = shiftType(Header.ForIn.Type);
                        ast::Expr* Iterable = shiftExpr(Header.ForIn.Iterable);
                        if (Target == Header.ForIn.Target && Type == Header.ForIn.Type && Iterable == Header.ForIn.Iterable)
                        {
                            return Header;
                        }
                        Changed = true;
                        ast::ForHeader Result = Header;
                        Result.ForIn.Target = Target;
                        Result.ForIn.Type = Type;
                        Result.ForIn.Iterable = Iterable;
                        return Result;
                    }
                    bool LocalChanged = false;
                    ast::Decl* InitDecl = shiftDecl(Header.Classic.InitDecl);
                    std::span<ast::Stmt* const> InitStmts = shiftStmtSpan(Header.Classic.InitStmts, LocalChanged);
                    ast::Expr* Condition = shiftExpr(Header.Classic.Condition);
                    std::span<ast::Stmt* const> StepStmts = shiftStmtSpan(Header.Classic.StepStmts, LocalChanged);
                    if (!LocalChanged && InitDecl == Header.Classic.InitDecl && Condition == Header.Classic.Condition)
                    {
                        return Header;
                    }
                    Changed = true;
                    ast::ForHeader Result = Header;
                    Result.Classic.InitDecl = InitDecl;
                    Result.Classic.InitStmts = InitStmts;
                    Result.Classic.Condition = Condition;
                    Result.Classic.StepStmts = StepStmts;
                    return Result;
                }

                ast::CaptureItem shiftCaptureItem(const ast::CaptureItem& Item, bool& Changed)
                {
                    if (Item.IsSelf)
                    {
                        return Item;
                    }
                    ast::Expr* Init = shiftExpr(Item.Init);
                    if (Init == Item.Init)
                    {
                        return Item;
                    }
                    Changed = true;
                    return ast::CaptureItem{Item.Modifier, false, Item.Name, Init, Item.Span};
                }

                ast::LambdaParam shiftLambdaParam(const ast::LambdaParam& Item, bool& Changed)
                {
                    if (Item.IsSplice)
                    {
                        ast::SpliceExpr* Splice = shiftSpliceExpr(Item.Splice);
                        if (Splice == Item.Splice)
                        {
                            return Item;
                        }
                        Changed = true;
                        return ast::LambdaParam{true, Splice, Item.Modifier, Item.Name, Item.Type, Item.IsPack, Item.DefaultValue, Item.Span};
                    }
                    bool LocalChanged = false;
                    ast::BindingName Name = shiftBindingName(Item.Name, LocalChanged);
                    ast::TypeNode* Type = shiftType(Item.Type);
                    ast::Expr* DefaultValue = shiftExpr(Item.DefaultValue);
                    if (!LocalChanged && Type == Item.Type && DefaultValue == Item.DefaultValue)
                    {
                        return Item;
                    }
                    Changed = true;
                    return ast::LambdaParam{false, nullptr, Item.Modifier, Name, Type, Item.IsPack, DefaultValue, Item.Span};
                }

                ast::TypeSegmentSuffix shiftTypeSegmentSuffix(const ast::TypeSegmentSuffix& Suffix, bool& Changed)
                {
                    if (Suffix.Kind == ast::TypeSegmentSuffixKind::GenericArgs)
                    {
                        bool LocalChanged = false;
                        std::span<const ast::GenericArg> Args = shiftGenericArgs(Suffix.Args, LocalChanged);
                        if (!LocalChanged)
                        {
                            return Suffix;
                        }
                        Changed = true;
                        return ast::TypeSegmentSuffix{Suffix.Kind, Args, nullptr, Suffix.Span};
                    }
                    ast::Expr* Index = shiftExpr(Suffix.Index);
                    if (Index == Suffix.Index)
                    {
                        return Suffix;
                    }
                    Changed = true;
                    return ast::TypeSegmentSuffix{Suffix.Kind, {}, Index, Suffix.Span};
                }

                std::span<const ast::TypeSegmentSuffix> shiftTypeSegmentSuffixes(std::span<const ast::TypeSegmentSuffix> Items, bool& Changed)
                {
                    return shiftSpan(Items, [this](const ast::TypeSegmentSuffix& Entry, bool& EntryChanged)
                                     {
                                         return shiftTypeSegmentSuffix(Entry, EntryChanged);
                                     },
                                     Changed);
                }

                ast::TypeSegment shiftTypeSegment(const ast::TypeSegment& Segment, bool& Changed)
                {
                    bool LocalChanged = false;
                    ast::DeclName Name = shiftDeclName(Segment.Name, LocalChanged);
                    std::span<const ast::TypeSegmentSuffix> Suffixes = shiftTypeSegmentSuffixes(Segment.Suffixes, LocalChanged);
                    if (!LocalChanged)
                    {
                        return Segment;
                    }
                    Changed = true;
                    return ast::TypeSegment{Name, Suffixes, Segment.Span};
                }

                std::span<const ast::TypeSegment> shiftTypeSegments(std::span<const ast::TypeSegment> Items, bool& Changed)
                {
                    return shiftSpan(Items, [this](const ast::TypeSegment& Entry, bool& EntryChanged)
                                     {
                                         return shiftTypeSegment(Entry, EntryChanged);
                                     },
                                     Changed);
                }

                const ast::RangeBound* shiftRangeBound(const ast::RangeBound* Bound)
                {
                    if (Bound == nullptr || Bound->Kind != ast::RangeBoundKind::Path)
                    {
                        return Bound;
                    }
                    ast::NamedType* Path = shiftNamedType(Bound->Path);
                    if (Path == Bound->Path)
                    {
                        return Bound;
                    }
                    ast::RangeBound Copy = *Bound;
                    Copy.Path = Path;
                    return Ast.make<ast::RangeBound>(Copy);
                }

                ast::SequencePatternItem shiftSequencePatternItem(const ast::SequencePatternItem& Item, bool& Changed)
                {
                    if (Item.IsRest)
                    {
                        if (!Item.HasRestName)
                        {
                            return Item;
                        }
                        bool LocalChanged = false;
                        ast::DeclName RestName = shiftDeclName(Item.RestName, LocalChanged);
                        if (!LocalChanged)
                        {
                            return Item;
                        }
                        Changed = true;
                        return ast::SequencePatternItem{true, Item.HasMutability, Item.Mutability, true, RestName, nullptr, Item.Span};
                    }
                    ast::Pattern* SubPattern = shiftPattern(Item.SubPattern);
                    if (SubPattern == Item.SubPattern)
                    {
                        return Item;
                    }
                    Changed = true;
                    return ast::SequencePatternItem{false, Item.HasMutability, Item.Mutability, false, {}, SubPattern, Item.Span};
                }

                ast::DeclSpliceBranch shiftDeclSpliceBranch(const ast::DeclSpliceBranch& Branch, bool& Changed)
                {
                    if (Branch.IsSpliceDecl)
                    {
                        ast::SpliceDecl* Splice = shiftSpliceDecl(Branch.Splice);
                        if (Splice == Branch.Splice)
                        {
                            return Branch;
                        }
                        Changed = true;
                        return ast::DeclSpliceBranch{true, {}, Splice, Branch.Span};
                    }
                    bool LocalChanged = false;
                    std::span<ast::Decl* const> Decls = shiftDeclSpan(Branch.Decls, LocalChanged);
                    if (!LocalChanged)
                    {
                        return Branch;
                    }
                    Changed = true;
                    return ast::DeclSpliceBranch{false, Decls, nullptr, Branch.Span};
                }

                ast::ComptimeDeclElse shiftComptimeDeclElse(const ast::ComptimeDeclElse& ElseBranch, bool& Changed)
                {
                    switch (ElseBranch.Kind)
                    {
                    case ast::ComptimeDeclElseKind::None:
                        return ElseBranch;
                    case ast::ComptimeDeclElseKind::ComptimeIf:
                        {
                            ast::ComptimeDeclIf* Nested = shiftComptimeDeclIf(ElseBranch.ComptimeIf);
                            if (Nested == ElseBranch.ComptimeIf)
                            {
                                return ElseBranch;
                            }
                            Changed = true;
                            return ast::ComptimeDeclElse{ast::ComptimeDeclElseKind::ComptimeIf, Nested, {}};
                        }
                    case ast::ComptimeDeclElseKind::Branch:
                        {
                            bool LocalChanged = false;
                            ast::DeclSpliceBranch Branch = shiftDeclSpliceBranch(ElseBranch.Branch, LocalChanged);
                            if (!LocalChanged)
                            {
                                return ElseBranch;
                            }
                            Changed = true;
                            return ast::ComptimeDeclElse{ast::ComptimeDeclElseKind::Branch, nullptr, Branch};
                        }
                    }
                    return ElseBranch;
                }

                ast::ComptimeStmtBranch shiftComptimeStmtBranch(const ast::ComptimeStmtBranch& Branch, bool& Changed)
                {
                    switch (Branch.Kind)
                    {
                    case ast::ComptimeStmtBranchKind::Block:
                        {
                            ast::BlockStmt* Block = shiftBlockStmt(Branch.Block);
                            if (Block == Branch.Block)
                            {
                                return Branch;
                            }
                            Changed = true;
                            return ast::ComptimeStmtBranch{ast::ComptimeStmtBranchKind::Block, Block, nullptr, nullptr, Branch.Span};
                        }
                    case ast::ComptimeStmtBranchKind::SpliceBlock:
                        {
                            ast::SpliceBlockStmt* SpliceBlock = shiftSpliceBlockStmt(Branch.SpliceBlock);
                            if (SpliceBlock == Branch.SpliceBlock)
                            {
                                return Branch;
                            }
                            Changed = true;
                            return ast::ComptimeStmtBranch{ast::ComptimeStmtBranchKind::SpliceBlock, nullptr, SpliceBlock, nullptr, Branch.Span};
                        }
                    case ast::ComptimeStmtBranchKind::SpliceDecl:
                        {
                            ast::SpliceDecl* Splice = shiftSpliceDecl(Branch.Splice);
                            if (Splice == Branch.Splice)
                            {
                                return Branch;
                            }
                            Changed = true;
                            return ast::ComptimeStmtBranch{ast::ComptimeStmtBranchKind::SpliceDecl, nullptr, nullptr, Splice, Branch.Span};
                        }
                    }
                    return Branch;
                }

                ast::ComptimeStmtElse shiftComptimeStmtElse(const ast::ComptimeStmtElse& ElseBranch, bool& Changed)
                {
                    switch (ElseBranch.Kind)
                    {
                    case ast::ComptimeStmtElseKind::None:
                        return ElseBranch;
                    case ast::ComptimeStmtElseKind::ComptimeIf:
                        {
                            ast::ComptimeIfStmt* Nested = shiftComptimeIfStmt(ElseBranch.ComptimeIf);
                            if (Nested == ElseBranch.ComptimeIf)
                            {
                                return ElseBranch;
                            }
                            Changed = true;
                            return ast::ComptimeStmtElse{ast::ComptimeStmtElseKind::ComptimeIf, Nested, nullptr, {}};
                        }
                    case ast::ComptimeStmtElseKind::RuntimeIf:
                        {
                            ast::IfStmt* RuntimeIf = shiftIfStmt(ElseBranch.RuntimeIf);
                            if (RuntimeIf == ElseBranch.RuntimeIf)
                            {
                                return ElseBranch;
                            }
                            Changed = true;
                            return ast::ComptimeStmtElse{ast::ComptimeStmtElseKind::RuntimeIf, nullptr, RuntimeIf, {}};
                        }
                    case ast::ComptimeStmtElseKind::Branch:
                        {
                            bool LocalChanged = false;
                            ast::ComptimeStmtBranch Branch = shiftComptimeStmtBranch(ElseBranch.Branch, LocalChanged);
                            if (!LocalChanged)
                            {
                                return ElseBranch;
                            }
                            Changed = true;
                            return ast::ComptimeStmtElse{ast::ComptimeStmtElseKind::Branch, nullptr, nullptr, Branch};
                        }
                    }
                    return ElseBranch;
                }

                // --- ExprVisitor ---
                ast::Expr* visitIntegerLiteralExpr(ast::IntegerLiteralExpr& Node)
                {
                    return &Node;
                }

                ast::Expr* visitFloatLiteralExpr(ast::FloatLiteralExpr& Node)
                {
                    return &Node;
                }

                ast::Expr* visitCharLiteralExpr(ast::CharLiteralExpr& Node)
                {
                    return &Node;
                }

                ast::Expr* visitStringLiteralExpr(ast::StringLiteralExpr& Node)
                {
                    return &Node;
                }

                ast::Expr* visitBoolLiteralExpr(ast::BoolLiteralExpr& Node)
                {
                    return &Node;
                }

                ast::Expr* visitNullLiteralExpr(ast::NullLiteralExpr& Node)
                {
                    return &Node;
                }

                ast::Expr* visitIdentifierExpr(ast::IdentifierExpr& Node)
                {
                    return &Node;
                }

                ast::Expr* visitDiscardExpr(ast::DiscardExpr& Node)
                {
                    return &Node;
                }

                ast::Expr* visitSelfExpr(ast::SelfExpr& Node)
                {
                    return &Node;
                }

                ast::Expr* visitSuperMemberExpr(ast::SuperMemberExpr& Node)
                {
                    bool Changed = false;
                    ast::DeclName Member = shiftDeclName(Node.Member, Changed);
                    return Changed ? Ast.make<ast::SuperMemberExpr>(Member, Node.getSourceRange()) : &Node;
                }

                ast::Expr* visitSuperCallExpr(ast::SuperCallExpr& Node)
                {
                    bool Changed = false;
                    std::span<const ast::Argument> Args = shiftArguments(Node.Args, Changed);
                    return Changed ? Ast.make<ast::SuperCallExpr>(Args, Node.getSourceRange()) : &Node;
                }

                ast::Expr* visitParenExpr(ast::ParenExpr& Node)
                {
                    ast::Expr* Inner = shiftExpr(Node.Inner);
                    return Inner != Node.Inner ? Ast.make<ast::ParenExpr>(Inner, Node.getSourceRange()) : &Node;
                }

                ast::Expr* visitTupleExpr(ast::TupleExpr& Node)
                {
                    bool Changed = false;
                    std::span<const ast::TupleElement> Elements = shiftSpan(Node.Elements, [this](const ast::TupleElement& Entry, bool& EntryChanged)
                                                                            {
                                                                                ast::Expr* Value = shiftExpr(Entry.Value);
                                                                                if (Value == Entry.Value)
                                                                                {
                                                                                    return Entry;
                                                                                }
                                                                                EntryChanged = true;
                                                                                return ast::TupleElement{Value, Entry.IsPackExpansion, Entry.Span};
                                                                            },
                                                                            Changed);
                    return Changed ? Ast.make<ast::TupleExpr>(Elements, Node.getSourceRange()) : &Node;
                }

                ast::Expr* visitArrayLiteralExpr(ast::ArrayLiteralExpr& Node)
                {
                    bool Changed = false;
                    std::span<const ast::ArrayElement> Elements = shiftSpan(Node.Elements, [this](const ast::ArrayElement& Entry, bool& EntryChanged)
                                                                            {
                                                                                ast::Expr* Value = shiftExpr(Entry.Value);
                                                                                if (Value == Entry.Value)
                                                                                {
                                                                                    return Entry;
                                                                                }
                                                                                EntryChanged = true;
                                                                                return ast::ArrayElement{Value, Entry.IsPackExpansion, Entry.Span};
                                                                            },
                                                                            Changed);
                    return Changed ? Ast.make<ast::ArrayLiteralExpr>(Elements, Node.getSourceRange()) : &Node;
                }

                ast::Expr* visitArrayRepeatExpr(ast::ArrayRepeatExpr& Node)
                {
                    ast::Expr* Value = shiftExpr(Node.Value);
                    ast::Expr* Count = shiftExpr(Node.Count);
                    if (Value == Node.Value && Count == Node.Count)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::ArrayRepeatExpr>(Value, Count, Node.getSourceRange());
                }

                ast::Expr* visitMapLiteralExpr(ast::MapLiteralExpr& Node)
                {
                    bool Changed = false;
                    std::span<const ast::MapEntry> Entries = shiftSpan(Node.Entries, [this](const ast::MapEntry& Entry, bool& EntryChanged)
                                                                       {
                                                                           ast::Expr* KeyOrSpread = shiftExpr(Entry.KeyOrSpread);
                                                                           ast::Expr* Value = shiftExpr(Entry.Value);
                                                                           if (KeyOrSpread == Entry.KeyOrSpread && Value == Entry.Value)
                                                                           {
                                                                               return Entry;
                                                                           }
                                                                           EntryChanged = true;
                                                                           return ast::MapEntry{Entry.IsSpread, KeyOrSpread, Value, Entry.Span};
                                                                       },
                                                                       Changed);
                    return Changed ? Ast.make<ast::MapLiteralExpr>(Entries, Node.getSourceRange()) : &Node;
                }

                ast::Expr* visitUnresolvedSpreadCollectionExpr(ast::UnresolvedSpreadCollectionExpr& Node)
                {
                    bool Changed = false;
                    std::span<ast::Expr* const> Spreads = shiftSpan(Node.Spreads, [this](ast::Expr* Entry, bool& EntryChanged)
                                                                    {
                                                                        ast::Expr* Shifted = shiftExpr(Entry);
                                                                        if (Shifted != Entry)
                                                                        {
                                                                            EntryChanged = true;
                                                                        }
                                                                        return Shifted;
                                                                    },
                                                                    Changed);
                    return Changed ? Ast.make<ast::UnresolvedSpreadCollectionExpr>(Spreads, Node.getSourceRange()) : &Node;
                }

                ast::Expr* visitUnaryExpr(ast::UnaryExpr& Node)
                {
                    ast::Expr* Operand = shiftExpr(Node.Operand);
                    return Operand != Node.Operand ? Ast.make<ast::UnaryExpr>(Node.Op, Node.OpSpan, Operand, Node.getSourceRange()) : &Node;
                }

                ast::Expr* visitBinaryExpr(ast::BinaryExpr& Node)
                {
                    ast::Expr* Left = shiftExpr(Node.Left);
                    ast::Expr* Right = shiftExpr(Node.Right);
                    if (Left == Node.Left && Right == Node.Right)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::BinaryExpr>(Node.Op, Node.OpSpan, Left, Right, Node.getSourceRange());
                }

                ast::Expr* visitRangeExpr(ast::RangeExpr& Node)
                {
                    ast::Expr* Start = shiftExpr(Node.Start);
                    ast::Expr* End = shiftExpr(Node.End);
                    if (Start == Node.Start && End == Node.End)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::RangeExpr>(Start, End, Node.Inclusive, Node.OpSpan, Node.getSourceRange());
                }

                ast::Expr* visitTypeTestExpr(ast::TypeTestExpr& Node)
                {
                    ast::Expr* Value = shiftExpr(Node.Value);
                    ast::TypeNode* TargetType = shiftType(Node.TargetType);
                    if (Value == Node.Value && TargetType == Node.TargetType)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::TypeTestExpr>(Value, TargetType, Node.Negated, Node.OpSpan, Node.getSourceRange());
                }

                ast::Expr* visitCastExpr(ast::CastExpr& Node)
                {
                    ast::Expr* Value = shiftExpr(Node.Value);
                    ast::TypeNode* TargetType = shiftType(Node.TargetType);
                    if (Value == Node.Value && TargetType == Node.TargetType)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::CastExpr>(Value, TargetType, Node.AsSpan, Node.getSourceRange());
                }

                ast::Expr* visitCallExpr(ast::CallExpr& Node)
                {
                    bool Changed = false;
                    ast::Expr* Callee = shiftExpr(Node.Callee);
                    std::span<const ast::Argument> Args = shiftArguments(Node.Args, Changed);
                    if (!Changed && Callee == Node.Callee)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::CallExpr>(Callee, Args, Node.IsOptional, Node.getSourceRange());
                }

                ast::Expr* visitSubscriptOrGenericExpr(ast::SubscriptOrGenericExpr& Node)
                {
                    bool Changed = false;
                    ast::Expr* Target = shiftExpr(Node.Target);
                    std::span<const ast::GenericArg> Args = shiftGenericArgs(Node.Args, Changed);
                    if (!Changed && Target == Node.Target)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::SubscriptOrGenericExpr>(Target, Args, Node.IsOptional, Node.getSourceRange());
                }

                ast::Expr* visitPackIndexExpr(ast::PackIndexExpr& Node)
                {
                    ast::Expr* Target = shiftExpr(Node.Target);
                    ast::Expr* Index = shiftExpr(Node.Index);
                    if (Target == Node.Target && Index == Node.Index)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::PackIndexExpr>(Target, Index, Node.getSourceRange());
                }

                ast::Expr* visitMemberAccessExpr(ast::MemberAccessExpr& Node)
                {
                    bool Changed = false;
                    ast::Expr* Base = shiftExpr(Node.Base);
                    ast::DeclName Member = shiftDeclName(Node.Member, Changed);
                    if (!Changed && Base == Node.Base)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::MemberAccessExpr>(Base, Member, Node.IsOptional, Node.getSourceRange());
                }

                ast::Expr* visitTupleIndexAccessExpr(ast::TupleIndexAccessExpr& Node)
                {
                    ast::Expr* Base = shiftExpr(Node.Base);
                    if (Base == Node.Base)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::TupleIndexAccessExpr>(Base, Node.IndexText, Node.IndexSpan, Node.IsOptional, Node.getSourceRange());
                }

                ast::Expr* visitIfExpr(ast::IfExpr& Node)
                {
                    ast::Expr* Condition = shiftExpr(Node.Condition);
                    ast::Expr* ThenExpr = shiftExpr(Node.ThenExpr);
                    ast::Expr* ElseExpr = shiftExpr(Node.ElseExpr);
                    if (Condition == Node.Condition && ThenExpr == Node.ThenExpr && ElseExpr == Node.ElseExpr)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::IfExpr>(Node.IsComptime, Condition, ThenExpr, ElseExpr, Node.getSourceRange());
                }

                ast::Expr* visitMatchExpr(ast::MatchExpr& Node)
                {
                    bool Changed = false;
                    ast::Expr* Scrutinee = shiftExpr(Node.Scrutinee);
                    std::span<const ast::MatchExprArm> Arms = shiftSpan(Node.Arms, [this](const ast::MatchExprArm& Arm, bool& ArmChanged)
                                                                        {
                                                                            if (Arm.IsSplice)
                                                                            {
                                                                                ast::SpliceExpr* Splice = shiftSpliceExpr(Arm.Splice);
                                                                                if (Splice == Arm.Splice)
                                                                                {
                                                                                    return Arm;
                                                                                }
                                                                                ArmChanged = true;
                                                                                return ast::MatchExprArm{true, Splice, nullptr, nullptr, nullptr, Arm.Span};
                                                                            }
                                                                            ast::Pattern* Pat = shiftPattern(Arm.Pat);
                                                                            ast::Expr* Guard = shiftExpr(Arm.Guard);
                                                                            ast::Expr* Body = shiftExpr(Arm.Body);
                                                                            if (Pat == Arm.Pat && Guard == Arm.Guard && Body == Arm.Body)
                                                                            {
                                                                                return Arm;
                                                                            }
                                                                            ArmChanged = true;
                                                                            return ast::MatchExprArm{false, nullptr, Pat, Guard, Body, Arm.Span};
                                                                        },
                                                                        Changed);
                    if (!Changed && Scrutinee == Node.Scrutinee)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::MatchExpr>(Node.IsComptime, Scrutinee, Arms, Node.getSourceRange());
                }

                ast::Expr* visitFuncTypeExpr(ast::FuncTypeExpr& Node)
                {
                    ast::FuncType* Type = shiftFuncType(Node.Type);
                    return Type != Node.Type ? Ast.make<ast::FuncTypeExpr>(Type, Node.getSourceRange()) : &Node;
                }

                ast::Expr* visitLambdaExpr(ast::LambdaExpr& Node)
                {
                    bool Changed = false;
                    std::span<const ast::Attribute> Attributes = shiftAttributes(Node.Attributes, Changed);
                    std::span<const ast::CaptureItem> Captures = shiftSpan(Node.Captures, [this](const ast::CaptureItem& Entry, bool& EntryChanged)
                                                                           {
                                                                               return shiftCaptureItem(Entry, EntryChanged);
                                                                           },
                                                                           Changed);
                    std::span<const ast::LambdaParam> Params = shiftSpan(Node.Params, [this](const ast::LambdaParam& Entry, bool& EntryChanged)
                                                                         {
                                                                             return shiftLambdaParam(Entry, EntryChanged);
                                                                         },
                                                                         Changed);
                    ast::TypeNode* ReturnType = shiftType(Node.ReturnType);
                    ast::BlockStmt* BlockBody = shiftBlockStmt(Node.BlockBody);
                    ast::Expr* ExprBody = shiftExpr(Node.ExprBody);
                    if (!Changed && ReturnType == Node.ReturnType && BlockBody == Node.BlockBody && ExprBody == Node.ExprBody)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::LambdaExpr>(Attributes, Node.IsComptime, Node.HasCaptures, Captures, Params, ReturnType, BlockBody, ExprBody, Node.getSourceRange());
                }

                ast::Expr* visitComptimeExpr(ast::ComptimeExpr& Node)
                {
                    ast::Expr* Inner = shiftExpr(Node.Inner);
                    return Inner != Node.Inner ? Ast.make<ast::ComptimeExpr>(Inner, Node.getSourceRange()) : &Node;
                }

                ast::Expr* visitSpliceExpr(ast::SpliceExpr& Node)
                {
                    ast::Expr* Inner = shiftExpr(Node.Inner);
                    if (Node.isQuoteSubstitution())
                    {
                        const std::uint32_t NewStage = incrementStage(Node.SubstitutionStage);
                        if (NewStage == Node.SubstitutionStage && Inner == Node.Inner)
                        {
                            return &Node;
                        }
                        return Ast.make<ast::SpliceExpr>(Inner, Node.getSourceRange(), Node.SubstitutionIndex, NewStage);
                    }
                    return Inner != Node.Inner ? Ast.make<ast::SpliceExpr>(Inner, Node.getSourceRange()) : &Node;
                }

                ast::Expr* visitQuoteExpr(ast::QuoteExpr& Node)
                {
                    // KindExpr evaluates in the enclosing stage and must shift; Tokens belong to the inner quote and shift when replayed.
                    ast::Expr* KindExpr = shiftExpr(Node.KindExpr);
                    return KindExpr != Node.KindExpr ? Ast.make<ast::QuoteExpr>(KindExpr, Node.Tokens, Node.getSourceRange()) : &Node;
                }

                ast::Expr* visitErrorExpr(ast::ErrorExpr& Node)
                {
                    return &Node;
                }

                // --- TypeVisitor ---
                ast::TypeNode* visitNullableType(ast::NullableType& Node)
                {
                    ast::TypeNode* Inner = shiftType(Node.Inner);
                    return Inner != Node.Inner ? Ast.make<ast::NullableType>(Inner, Node.QuestionSpan, Node.getSourceRange()) : &Node;
                }

                ast::TypeNode* visitNamedType(ast::NamedType& Node)
                {
                    bool Changed = false;
                    std::span<const ast::TypeSegment> Segments = shiftTypeSegments(Node.Segments, Changed);
                    return Changed ? Ast.make<ast::NamedType>(Segments, Node.getSourceRange()) : &Node;
                }

                ast::TypeNode* visitFuncType(ast::FuncType& Node)
                {
                    bool Changed = false;
                    std::span<const ast::Attribute> Attributes = shiftAttributes(Node.Attributes, Changed);
                    std::span<const ast::FuncTypeParam> Params = shiftSpan(Node.Params, [this](const ast::FuncTypeParam& Entry, bool& EntryChanged)
                                                                           {
                                                                               ast::TypeNode* Type = shiftType(Entry.Type);
                                                                               if (Type == Entry.Type)
                                                                               {
                                                                                   return Entry;
                                                                               }
                                                                               EntryChanged = true;
                                                                               return ast::FuncTypeParam{Entry.Modifier, Type, Entry.IsPackExpansion, Entry.Span};
                                                                           },
                                                                           Changed);
                    ast::TypeNode* ReturnType = shiftType(Node.ReturnType);
                    if (!Changed && ReturnType == Node.ReturnType)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::FuncType>(Attributes, Params, Node.HasCVariadic, Node.VariadicSpan, ReturnType, Node.getSourceRange());
                }

                ast::TypeNode* visitParenType(ast::ParenType& Node)
                {
                    bool Changed = false;
                    ast::Expr* Inner = shiftExpr(Node.Inner);
                    std::span<const ast::TypeSegmentSuffix> Suffixes = shiftTypeSegmentSuffixes(Node.Suffixes, Changed);
                    std::span<const ast::TypeSegment> TailSegments = shiftTypeSegments(Node.TailSegments, Changed);
                    if (!Changed && Inner == Node.Inner)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::ParenType>(Inner, Suffixes, TailSegments, Node.getSourceRange());
                }

                ast::TypeNode* visitErrorType(ast::ErrorType& Node)
                {
                    return &Node;
                }

                // --- PatternVisitor ---
                ast::Pattern* visitOrPattern(ast::OrPattern& Node)
                {
                    bool Changed = false;
                    std::span<ast::Pattern* const> Alternatives = shiftSpan(Node.Alternatives, [this](ast::Pattern* Entry, bool& EntryChanged)
                                                                            {
                                                                                ast::Pattern* Shifted = shiftPattern(Entry);
                                                                                if (Shifted != Entry)
                                                                                {
                                                                                    EntryChanged = true;
                                                                                }
                                                                                return Shifted;
                                                                            },
                                                                            Changed);
                    return Changed ? Ast.make<ast::OrPattern>(Alternatives, Node.getSourceRange()) : &Node;
                }

                ast::Pattern* visitWildcardPattern(ast::WildcardPattern& Node)
                {
                    return &Node;
                }

                ast::Pattern* visitBindingPattern(ast::BindingPattern& Node)
                {
                    bool Changed = false;
                    ast::BindingName Name = shiftBindingName(Node.Name, Changed);
                    ast::TypeNode* Type = shiftType(Node.Type);
                    if (!Changed && Type == Node.Type)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::BindingPattern>(Node.HasMutability, Node.Mutability, Name, Type, Node.getSourceRange());
                }

                ast::Pattern* visitLiteralPattern(ast::LiteralPattern& Node)
                {
                    if (Node.LiteralKind != ast::LiteralPatternKind::NegatedPath)
                    {
                        return &Node;
                    }
                    ast::NamedType* NegatedPath = shiftNamedType(Node.NegatedPath);
                    if (NegatedPath == Node.NegatedPath)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::LiteralPattern>(Node.LiteralKind, Node.Negated, Node.RawText, Node.NumericBase, Node.CharValue, Node.CharRaw, Node.StringMode, Node.StringDecoded, Node.BoolValue, NegatedPath, Node.getSourceRange());
                }

                ast::Pattern* visitRangePattern(ast::RangePattern& Node)
                {
                    const ast::RangeBound* Start = shiftRangeBound(Node.Start);
                    const ast::RangeBound* End = shiftRangeBound(Node.End);
                    if (Start == Node.Start && End == Node.End)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::RangePattern>(Start, End, Node.Inclusive, Node.getSourceRange());
                }

                ast::Pattern* visitPathPattern(ast::PathPattern& Node)
                {
                    bool Changed = false;
                    ast::NamedType* Path = shiftNamedType(Node.Path);
                    ast::PatternArgList Args = Node.Args;
                    if (Node.HasArgs)
                    {
                        Args.Args = shiftSpan(Node.Args.Args, [this](const ast::PatternArg& Entry, bool& EntryChanged)
                                              {
                                                  bool LocalChanged = false;
                                                  ast::DeclName Label = Entry.HasLabel ? shiftDeclName(Entry.Label, LocalChanged) : Entry.Label;
                                                  ast::Pattern* SubPattern = shiftPattern(Entry.SubPattern);
                                                  if (!LocalChanged && SubPattern == Entry.SubPattern)
                                                  {
                                                      return Entry;
                                                  }
                                                  EntryChanged = true;
                                                  return ast::PatternArg{Entry.HasLabel, Label, SubPattern, Entry.Span};
                                              },
                                              Changed);
                    }
                    if (!Changed && Path == Node.Path)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::PathPattern>(Path, Node.HasArgs, Args, Node.getSourceRange());
                }

                ast::Pattern* visitArrayPattern(ast::ArrayPattern& Node)
                {
                    bool Changed = false;
                    std::span<const ast::SequencePatternItem> Items = shiftSpan(Node.Items, [this](const ast::SequencePatternItem& Entry, bool& EntryChanged)
                                                                                {
                                                                                    return shiftSequencePatternItem(Entry, EntryChanged);
                                                                                },
                                                                                Changed);
                    return Changed ? Ast.make<ast::ArrayPattern>(Items, Node.getSourceRange()) : &Node;
                }

                ast::Pattern* visitTuplePattern(ast::TuplePattern& Node)
                {
                    bool Changed = false;
                    std::span<const ast::SequencePatternItem> Items = shiftSpan(Node.Items, [this](const ast::SequencePatternItem& Entry, bool& EntryChanged)
                                                                                {
                                                                                    return shiftSequencePatternItem(Entry, EntryChanged);
                                                                                },
                                                                                Changed);
                    return Changed ? Ast.make<ast::TuplePattern>(Items, Node.getSourceRange()) : &Node;
                }

                ast::Pattern* visitParenPattern(ast::ParenPattern& Node)
                {
                    ast::Pattern* Inner = shiftPattern(Node.Inner);
                    return Inner != Node.Inner ? Ast.make<ast::ParenPattern>(Inner, Node.getSourceRange()) : &Node;
                }

                ast::Pattern* visitErrorPattern(ast::ErrorPattern& Node)
                {
                    return &Node;
                }

                // --- StmtVisitor ---
                ast::Stmt* visitDeclStmt(ast::DeclStmt& Node)
                {
                    ast::Decl* Declaration = shiftDecl(Node.Declaration);
                    return Declaration != Node.Declaration ? Ast.make<ast::DeclStmt>(Declaration, Node.getSourceRange()) : &Node;
                }

                ast::Stmt* visitBlockStmt(ast::BlockStmt& Node)
                {
                    bool Changed = false;
                    std::span<ast::Stmt* const> Statements = shiftStmtSpan(Node.Statements, Changed);
                    return Changed ? Ast.make<ast::BlockStmt>(Statements, Node.getSourceRange()) : &Node;
                }

                ast::Stmt* visitSpliceBlockStmt(ast::SpliceBlockStmt& Node)
                {
                    bool Changed = false;
                    std::span<ast::Stmt* const> Statements = shiftStmtSpan(Node.Statements, Changed);
                    return Changed ? Ast.make<ast::SpliceBlockStmt>(Statements, Node.getSourceRange()) : &Node;
                }

                ast::Stmt* visitExprStmt(ast::ExprStmt& Node)
                {
                    ast::Expr* Expression = shiftExpr(Node.Expression);
                    return Expression != Node.Expression ? Ast.make<ast::ExprStmt>(Expression, Node.getSourceRange()) : &Node;
                }

                ast::Stmt* visitAssignStmt(ast::AssignStmt& Node)
                {
                    ast::Expr* Target = shiftExpr(Node.Target);
                    ast::Expr* Value = shiftExpr(Node.Value);
                    if (Target == Node.Target && Value == Node.Value)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::AssignStmt>(Target, Node.Op, Node.OpSpan, Value, Node.getSourceRange());
                }

                ast::Stmt* visitIfStmt(ast::IfStmt& Node)
                {
                    ast::Expr* Condition = shiftExpr(Node.Condition);
                    ast::BlockStmt* ThenBlock = shiftBlockStmt(Node.ThenBlock);
                    ast::Stmt* ElseBranch = shiftStmt(Node.ElseBranch);
                    if (Condition == Node.Condition && ThenBlock == Node.ThenBlock && ElseBranch == Node.ElseBranch)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::IfStmt>(Condition, ThenBlock, ElseBranch, Node.getSourceRange());
                }

                ast::Stmt* visitComptimeIfStmt(ast::ComptimeIfStmt& Node)
                {
                    bool Changed = false;
                    ast::Expr* Condition = shiftExpr(Node.Condition);
                    ast::ComptimeStmtBranch ThenBranch = shiftComptimeStmtBranch(Node.ThenBranch, Changed);
                    ast::ComptimeStmtElse ElseBranch = shiftComptimeStmtElse(Node.ElseBranch, Changed);
                    if (!Changed && Condition == Node.Condition)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::ComptimeIfStmt>(Condition, ThenBranch, ElseBranch, Node.getSourceRange());
                }

                ast::Stmt* visitWhileStmt(ast::WhileStmt& Node)
                {
                    ast::Expr* Condition = shiftExpr(Node.Condition);
                    ast::BlockStmt* Body = shiftBlockStmt(Node.Body);
                    if (Condition == Node.Condition && Body == Node.Body)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::WhileStmt>(Condition, Body, Node.getSourceRange());
                }

                ast::Stmt* visitDoWhileStmt(ast::DoWhileStmt& Node)
                {
                    ast::BlockStmt* Body = shiftBlockStmt(Node.Body);
                    ast::Expr* Condition = shiftExpr(Node.Condition);
                    if (Body == Node.Body && Condition == Node.Condition)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::DoWhileStmt>(Body, Condition, Node.getSourceRange());
                }

                ast::Stmt* visitForStmt(ast::ForStmt& Node)
                {
                    bool Changed = false;
                    ast::ForHeader Header = shiftForHeader(Node.Header, Changed);
                    ast::BlockStmt* Body = shiftBlockStmt(Node.Body);
                    if (!Changed && Body == Node.Body)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::ForStmt>(Header, Body, Node.getSourceRange());
                }

                ast::Stmt* visitComptimeForStmt(ast::ComptimeForStmt& Node)
                {
                    bool Changed = false;
                    ast::ForHeader Header = shiftForHeader(Node.Header, Changed);
                    ast::ComptimeStmtBranch Body = shiftComptimeStmtBranch(Node.Body, Changed);
                    if (!Changed)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::ComptimeForStmt>(Header, Body, Node.getSourceRange());
                }

                ast::Stmt* visitLabeledLoopStmt(ast::LabeledLoopStmt& Node)
                {
                    ast::Stmt* Loop = shiftStmt(Node.Loop);
                    return Loop != Node.Loop ? Ast.make<ast::LabeledLoopStmt>(Node.Label, Node.LabelSpan, Loop, Node.getSourceRange()) : &Node;
                }

                ast::Stmt* visitComptimeBlockStmt(ast::ComptimeBlockStmt& Node)
                {
                    ast::BlockStmt* Body = shiftBlockStmt(Node.Body);
                    return Body != Node.Body ? Ast.make<ast::ComptimeBlockStmt>(Body, Node.getSourceRange()) : &Node;
                }

                ast::Stmt* visitMatchStmt(ast::MatchStmt& Node)
                {
                    bool Changed = false;
                    ast::Expr* Scrutinee = shiftExpr(Node.Scrutinee);
                    std::span<const ast::MatchStmtArm> Arms = shiftSpan(Node.Arms, [this](const ast::MatchStmtArm& Arm, bool& ArmChanged)
                                                                        {
                                                                            if (Arm.IsSplice)
                                                                            {
                                                                                ast::SpliceDecl* Splice = shiftSpliceDecl(Arm.Splice);
                                                                                if (Splice == Arm.Splice)
                                                                                {
                                                                                    return Arm;
                                                                                }
                                                                                ArmChanged = true;
                                                                                return ast::MatchStmtArm{true, Splice, nullptr, nullptr, nullptr, Arm.Span};
                                                                            }
                                                                            ast::Pattern* Pat = shiftPattern(Arm.Pat);
                                                                            ast::Expr* Guard = shiftExpr(Arm.Guard);
                                                                            ast::Stmt* Body = shiftStmt(Arm.Body);
                                                                            if (Pat == Arm.Pat && Guard == Arm.Guard && Body == Arm.Body)
                                                                            {
                                                                                return Arm;
                                                                            }
                                                                            ArmChanged = true;
                                                                            return ast::MatchStmtArm{false, nullptr, Pat, Guard, Body, Arm.Span};
                                                                        },
                                                                        Changed);
                    if (!Changed && Scrutinee == Node.Scrutinee)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::MatchStmt>(Scrutinee, Arms, Node.getSourceRange());
                }

                ast::Stmt* visitComptimeMatchStmt(ast::ComptimeMatchStmt& Node)
                {
                    bool Changed = false;
                    ast::Expr* Scrutinee = shiftExpr(Node.Scrutinee);
                    std::span<const ast::ComptimeMatchStmtArm> Arms = shiftSpan(Node.Arms, [this](const ast::ComptimeMatchStmtArm& Arm, bool& ArmChanged)
                                                                                {
                                                                                    if (Arm.IsSplice)
                                                                                    {
                                                                                        ast::SpliceDecl* Splice = shiftSpliceDecl(Arm.Splice);
                                                                                        if (Splice == Arm.Splice)
                                                                                        {
                                                                                            return Arm;
                                                                                        }
                                                                                        ArmChanged = true;
                                                                                        return ast::ComptimeMatchStmtArm{true, Splice, nullptr, nullptr, Arm.BodyKind, nullptr, nullptr, Arm.Span};
                                                                                    }
                                                                                    ast::Pattern* Pat = shiftPattern(Arm.Pat);
                                                                                    ast::Expr* Guard = shiftExpr(Arm.Guard);
                                                                                    ast::Stmt* Body = Arm.BodyKind == ast::ComptimeMatchStmtBodyKind::SpliceDecl ? Arm.Body : shiftStmt(Arm.Body);
                                                                                    ast::SpliceDecl* BodySplice = Arm.BodyKind == ast::ComptimeMatchStmtBodyKind::SpliceDecl ? shiftSpliceDecl(Arm.BodySplice) : Arm.BodySplice;
                                                                                    if (Pat == Arm.Pat && Guard == Arm.Guard && Body == Arm.Body && BodySplice == Arm.BodySplice)
                                                                                    {
                                                                                        return Arm;
                                                                                    }
                                                                                    ArmChanged = true;
                                                                                    return ast::ComptimeMatchStmtArm{false, nullptr, Pat, Guard, Arm.BodyKind, Body, BodySplice, Arm.Span};
                                                                                },
                                                                                Changed);
                    if (!Changed && Scrutinee == Node.Scrutinee)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::ComptimeMatchStmt>(Scrutinee, Arms, Node.getSourceRange());
                }

                ast::Stmt* visitReturnStmt(ast::ReturnStmt& Node)
                {
                    ast::Expr* Value = shiftExpr(Node.Value);
                    return Value != Node.Value ? Ast.make<ast::ReturnStmt>(Value, Node.getSourceRange()) : &Node;
                }

                ast::Stmt* visitBreakStmt(ast::BreakStmt& Node)
                {
                    return &Node;
                }

                ast::Stmt* visitContinueStmt(ast::ContinueStmt& Node)
                {
                    return &Node;
                }

                ast::Stmt* visitDeferStmt(ast::DeferStmt& Node)
                {
                    ast::Stmt* Body = shiftStmt(Node.Body);
                    return Body != Node.Body ? Ast.make<ast::DeferStmt>(Body, Node.getSourceRange()) : &Node;
                }

                ast::Stmt* visitYieldStmt(ast::YieldStmt& Node)
                {
                    ast::Expr* Value = shiftExpr(Node.Value);
                    return Value != Node.Value ? Ast.make<ast::YieldStmt>(Value, Node.getSourceRange()) : &Node;
                }

                ast::Stmt* visitErrorStmt(ast::ErrorStmt& Node)
                {
                    return &Node;
                }

                // --- DeclVisitor ---
                ast::Decl* visitDirectImportDecl(ast::DirectImportDecl& Node)
                {
                    bool Changed = false;
                    std::span<const ast::Attribute> Attributes = shiftAttributes(Node.Attributes, Changed);
                    return Changed ? Ast.make<ast::DirectImportDecl>(Attributes, Node.Targets, Node.getSourceRange()) : &Node;
                }

                ast::Decl* visitFromImportDecl(ast::FromImportDecl& Node)
                {
                    bool Changed = false;
                    std::span<const ast::Attribute> Attributes = shiftAttributes(Node.Attributes, Changed);
                    return Changed ? Ast.make<ast::FromImportDecl>(Attributes, Node.RelativeDepth, Node.RelativePrefixSpan, Node.ModulePath, Node.IsWildcard, Node.Items, Node.getSourceRange()) : &Node;
                }

                ast::Decl* visitVarDecl(ast::VarDecl& Node)
                {
                    bool Changed = false;
                    ast::DeclModifiers Modifiers = shiftDeclModifiers(Node.Modifiers, Changed);
                    std::span<const ast::VarBinding> Bindings = shiftSpan(Node.Bindings, [this](const ast::VarBinding& Entry, bool& EntryChanged)
                                                                          {
                                                                              return shiftVarBinding(Entry, EntryChanged);
                                                                          },
                                                                          Changed);
                    return Changed ? Ast.make<ast::VarDecl>(Node.Slot, Modifiers, Node.Mutability, Bindings, Node.getSourceRange()) : &Node;
                }

                ast::Decl* visitFuncDecl(ast::FuncDecl& Node)
                {
                    bool Changed = false;
                    ast::DeclModifiers Modifiers = shiftDeclModifiers(Node.Modifiers, Changed);
                    ast::DeclName Name = shiftDeclName(Node.Name, Changed);
                    ast::ParamList Params = shiftParamList(Node.Params, Changed);
                    ast::TypeNode* ReturnType = shiftType(Node.ReturnType);
                    ast::BlockStmt* Body = shiftBlockStmt(Node.Body);
                    if (!Changed && ReturnType == Node.ReturnType && Body == Node.Body)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::FuncDecl>(Node.Slot, Modifiers, Name, Node.HasSelfParam, Node.Receiver, Params, ReturnType, Body, Node.getSourceRange());
                }

                ast::Decl* visitCompositeTypeDecl(ast::CompositeTypeDecl& Node)
                {
                    bool Changed = false;
                    ast::DeclModifiers Modifiers = shiftDeclModifiers(Node.Modifiers, Changed);
                    ast::DeclName Name = shiftDeclName(Node.Name, Changed);
                    std::span<const ast::BaseType> Bases = shiftBaseTypes(Node.Bases, Changed);
                    std::span<ast::Decl* const> Members = Node.HasBody ? shiftDeclSpan(Node.Members, Changed) : Node.Members;
                    return Changed ? Ast.make<ast::CompositeTypeDecl>(Node.Slot, Modifiers, Node.TypeKind, Name, Bases, Node.HasBody, Members, Node.getSourceRange()) : &Node;
                }

                ast::Decl* visitEnumCaseDecl(ast::EnumCaseDecl& Node)
                {
                    bool Changed = false;
                    std::span<const ast::Attribute> Attributes = shiftAttributes(Node.Attributes, Changed);
                    std::span<const ast::EnumVariant> Variants = shiftSpan(Node.Variants, [this](const ast::EnumVariant& Entry, bool& EntryChanged)
                                                                           {
                                                                               return shiftEnumVariant(Entry, EntryChanged);
                                                                           },
                                                                           Changed);
                    return Changed ? Ast.make<ast::EnumCaseDecl>(Attributes, Variants, Node.getSourceRange()) : &Node;
                }

                ast::Decl* visitInterfaceDecl(ast::InterfaceDecl& Node)
                {
                    bool Changed = false;
                    ast::DeclModifiers Modifiers = shiftDeclModifiers(Node.Modifiers, Changed);
                    ast::DeclName Name = shiftDeclName(Node.Name, Changed);
                    std::span<const ast::BaseType> Bases = shiftBaseTypes(Node.Bases, Changed);
                    std::span<ast::Decl* const> Members = shiftDeclSpan(Node.Members, Changed);
                    return Changed ? Ast.make<ast::InterfaceDecl>(Node.Slot, Modifiers, Name, Bases, Members, Node.getSourceRange()) : &Node;
                }

                ast::Decl* visitTypeAliasDecl(ast::TypeAliasDecl& Node)
                {
                    bool Changed = false;
                    ast::DeclModifiers Modifiers = shiftDeclModifiers(Node.Modifiers, Changed);
                    ast::DeclName Name = shiftDeclName(Node.Name, Changed);
                    ast::Expr* AliasedExpr = shiftExpr(Node.AliasedExpr);
                    if (!Changed && AliasedExpr == Node.AliasedExpr)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::TypeAliasDecl>(Node.Slot, Modifiers, Name, AliasedExpr, Node.getSourceRange());
                }

                ast::Decl* visitInterfaceAssocTypeDecl(ast::InterfaceAssocTypeDecl& Node)
                {
                    bool Changed = false;
                    ast::DeclModifiers Modifiers = shiftDeclModifiers(Node.Modifiers, Changed);
                    ast::DeclName Name = shiftDeclName(Node.Name, Changed);
                    std::span<const ast::BaseType> Bases = shiftBaseTypes(Node.Bases, Changed);
                    ast::WhereClause* TrailingWhere = shiftWhereClause(Node.TrailingWhere);
                    ast::Expr* DefaultExpr = shiftExpr(Node.DefaultExpr);
                    if (!Changed && TrailingWhere == Node.TrailingWhere && DefaultExpr == Node.DefaultExpr)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::InterfaceAssocTypeDecl>(Modifiers, Name, Bases, TrailingWhere, DefaultExpr, Node.getSourceRange());
                }

                ast::Decl* visitAssocTypeBindingDecl(ast::AssocTypeBindingDecl& Node)
                {
                    bool Changed = false;
                    ast::DeclModifiers Modifiers = shiftDeclModifiers(Node.Modifiers, Changed);
                    ast::DeclName Name = shiftDeclName(Node.Name, Changed);
                    ast::Expr* TargetExpr = shiftExpr(Node.TargetExpr);
                    if (!Changed && TargetExpr == Node.TargetExpr)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::AssocTypeBindingDecl>(Modifiers, Name, TargetExpr, Node.getSourceRange());
                }

                ast::Decl* visitExtendDecl(ast::ExtendDecl& Node)
                {
                    bool Changed = false;
                    ast::DeclModifiers Modifiers = shiftDeclModifiers(Node.Modifiers, Changed);
                    ast::TypeNode* TargetType = shiftType(Node.TargetType);
                    std::span<const ast::BaseType> Bases = shiftBaseTypes(Node.Bases, Changed);
                    std::span<ast::Decl* const> Members = shiftDeclSpan(Node.Members, Changed);
                    if (!Changed && TargetType == Node.TargetType)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::ExtendDecl>(Modifiers, TargetType, Bases, Members, Node.getSourceRange());
                }

                ast::Decl* visitAttributeDecl(ast::AttributeDecl& Node)
                {
                    bool Changed = false;
                    ast::DeclModifiers Modifiers = shiftDeclModifiers(Node.Modifiers, Changed);
                    std::span<const ast::MetaOption> Options = shiftMetaOptions(Node.Options, Changed);
                    ast::DeclName Name = shiftDeclName(Node.Name, Changed);
                    ast::ParamList Params = Node.HasParams ? shiftParamList(Node.Params, Changed) : Node.Params;
                    return Changed ? Ast.make<ast::AttributeDecl>(Modifiers, Options, Name, Node.HasParams, Params, Node.getSourceRange()) : &Node;
                }

                ast::Decl* visitDecoratorDecl(ast::DecoratorDecl& Node)
                {
                    bool Changed = false;
                    ast::DeclModifiers Modifiers = shiftDeclModifiers(Node.Modifiers, Changed);
                    std::span<const ast::MetaOption> Options = shiftMetaOptions(Node.Options, Changed);
                    ast::DeclName Name = shiftDeclName(Node.Name, Changed);
                    ast::ParamList Params = shiftParamList(Node.Params, Changed);
                    ast::TypeNode* ReturnType = shiftType(Node.ReturnType);
                    ast::BlockStmt* Body = shiftBlockStmt(Node.Body);
                    if (!Changed && ReturnType == Node.ReturnType && Body == Node.Body)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::DecoratorDecl>(Modifiers, Options, Name, Params, ReturnType, Body, Node.getSourceRange());
                }

                ast::Decl* visitComptimeDeclIf(ast::ComptimeDeclIf& Node)
                {
                    bool Changed = false;
                    ast::Expr* Condition = shiftExpr(Node.Condition);
                    ast::DeclSpliceBranch ThenBranch = shiftDeclSpliceBranch(Node.ThenBranch, Changed);
                    ast::ComptimeDeclElse ElseBranch = shiftComptimeDeclElse(Node.ElseBranch, Changed);
                    if (!Changed && Condition == Node.Condition)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::ComptimeDeclIf>(Node.Slot, Condition, ThenBranch, ElseBranch, Node.getSourceRange());
                }

                ast::Decl* visitComptimeDeclMatch(ast::ComptimeDeclMatch& Node)
                {
                    bool Changed = false;
                    ast::Expr* Scrutinee = shiftExpr(Node.Scrutinee);
                    std::span<const ast::ComptimeDeclMatchArm> Arms = shiftSpan(Node.Arms, [this](const ast::ComptimeDeclMatchArm& Arm, bool& ArmChanged)
                                                                                {
                                                                                    if (Arm.IsSplice)
                                                                                    {
                                                                                        ast::SpliceDecl* Splice = shiftSpliceDecl(Arm.Splice);
                                                                                        if (Splice == Arm.Splice)
                                                                                        {
                                                                                            return Arm;
                                                                                        }
                                                                                        ArmChanged = true;
                                                                                        return ast::ComptimeDeclMatchArm{true, Splice, nullptr, nullptr, {}, Arm.Span};
                                                                                    }
                                                                                    bool LocalChanged = false;
                                                                                    ast::Pattern* Pat = shiftPattern(Arm.Pat);
                                                                                    ast::Expr* Guard = shiftExpr(Arm.Guard);
                                                                                    ast::DeclSpliceBranch Body = shiftDeclSpliceBranch(Arm.Body, LocalChanged);
                                                                                    if (!LocalChanged && Pat == Arm.Pat && Guard == Arm.Guard)
                                                                                    {
                                                                                        return Arm;
                                                                                    }
                                                                                    ArmChanged = true;
                                                                                    return ast::ComptimeDeclMatchArm{false, nullptr, Pat, Guard, Body, Arm.Span};
                                                                                },
                                                                                Changed);
                    if (!Changed && Scrutinee == Node.Scrutinee)
                    {
                        return &Node;
                    }
                    return Ast.make<ast::ComptimeDeclMatch>(Node.Slot, Scrutinee, Arms, Node.getSourceRange());
                }

                ast::Decl* visitComptimeDeclFor(ast::ComptimeDeclFor& Node)
                {
                    bool Changed = false;
                    ast::ForHeader Header = shiftForHeader(Node.Header, Changed);
                    ast::DeclSpliceBranch Body = shiftDeclSpliceBranch(Node.Body, Changed);
                    return Changed ? Ast.make<ast::ComptimeDeclFor>(Node.Slot, Header, Body, Node.getSourceRange()) : &Node;
                }

                ast::Decl* visitComptimeBlockDecl(ast::ComptimeBlockDecl& Node)
                {
                    ast::BlockStmt* Body = shiftBlockStmt(Node.Body);
                    return Body != Node.Body ? Ast.make<ast::ComptimeBlockDecl>(Node.Slot, Body, Node.getSourceRange()) : &Node;
                }

                ast::Decl* visitSpliceDecl(ast::SpliceDecl& Node)
                {
                    ast::SpliceExpr* Splice = shiftSpliceExpr(Node.Splice);
                    return Splice != Node.Splice ? Ast.make<ast::SpliceDecl>(Node.Slot, Splice, Node.getSourceRange()) : &Node;
                }

                ast::Decl* visitErrorDecl(ast::ErrorDecl& Node)
                {
                    return &Node;
                }

            private:
                ast::ASTContext& Ast;
        };
    } // namespace

    ast::Expr* shiftQuoteSubstitutionStages(ast::ASTContext& Ast, ast::Expr* Expression)
    {
        if (Expression == nullptr)
        {
            return nullptr;
        }
        QuoteStageShifter Shifter(Ast);
        return Shifter.shiftExpr(Expression);
    }
} // namespace ink::frontend::parser::detail
