#include "ink/toolchain/ide/analysis_snapshot.h"

#include "ide_internal.h"

#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/unicode.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_stmt.h"
#include "ink/frontend/context.h"
#include "ink/frontend/parser/parser.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/frontend/tokenizer/token.h"
#include "ink/frontend/tokenizer/tokenizer.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/hir_stmt.h"
#include "ink/hir/hir_visitor.h"
#include "ink/hir/layout.h"
#include "ink/sema/check/overload_resolver.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"
#include "ink/toolchain/docgen/doc_builder.h"
#include "ink/toolchain/fmt/source_formatter.h"
#include "ink/toolchain/inspect/hir_printer.h"
#include "ink/toolchain/workspace/workspace_check.h"

#include <algorithm>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>
#include <unordered_set>

namespace ink::toolchain::ide
{
    namespace
    {
        bool spanContains(core::SourceRange Span, std::uint32_t ByteOffset) noexcept
        {
            if (!Span.isValid())
            {
                return false;
            }
            const std::size_t B = Span.getBegin().getByteOffset();
            const std::size_t E = Span.getEnd().getByteOffset();
            return ByteOffset >= B && ByteOffset <= E;
        }

        bool spansOverlap(core::SourceRange A, core::SourceRange B) noexcept
        {
            if (!A.isValid() || !B.isValid())
            {
                return true;
            }
            const std::size_t A0 = A.getBegin().getByteOffset();
            const std::size_t A1 = A.getEnd().getByteOffset();
            const std::size_t B0 = B.getBegin().getByteOffset();
            const std::size_t B1 = B.getEnd().getByteOffset();
            return A0 <= B1 && B0 <= A1;
        }

        std::string renderDeclSignature(const sema::SemaSession& Session, const sema::SemDeclHeader& Hdr)
        {
            std::ostringstream Out;
            if (Hdr.Visibility == frontend::ast::VisibilityKind::Public)
            {
                Out << "public ";
            }
            else if (Hdr.Visibility == frontend::ast::VisibilityKind::Private)
            {
                Out << "private ";
            }
            if (Hdr.IsComptime)
            {
                Out << "comptime ";
            }
            if (Hdr.IsStatic)
            {
                Out << "static ";
            }
            if (Hdr.IsAsync)
            {
                Out << "async ";
            }
            if (Hdr.IsGenerator)
            {
                Out << "generator ";
            }

            const std::string_view Name = Hdr.Name != core::NAME_None ? core::NamePool::instance().text(Hdr.Name) : std::string_view("<anon>");
            switch (Hdr.Kind)
            {
            case sema::SemDeclKind::Function:
            case sema::SemDeclKind::Method:
            case sema::SemDeclKind::Constructor:
            case sema::SemDeclKind::DeinitMethod:
                Out << (Hdr.Kind == sema::SemDeclKind::Constructor ? "init " : (Hdr.Kind == sema::SemDeclKind::DeinitMethod ? "deinit " : "func ")) << Name << "(";
                if (const auto* Fn = Session.findFunctionDetail(Hdr.Def))
                {
                    bool First = true;
                    if (Fn->Signature.HasReceiver)
                    {
                        Out << (Fn->Signature.ReceiverIsMutRef ? "&self" : (Fn->Signature.ReceiverIsConstRef ? "&const self" : "self"));
                        First = false;
                    }
                    for (std::size_t I = 0U; I < Fn->Signature.Params.size(); ++I)
                    {
                        if (!First)
                        {
                            Out << ", ";
                        }
                        First = false;
                        const auto& P = Fn->Signature.Params[I];
                        if (!P.IsAnonymous && P.Name != core::NAME_None)
                        {
                            Out << core::NamePool::instance().text(P.Name) << ": ";
                        }
                        Out << inspect::HirTextPrinter::formatType(Session, P.Type);
                    }
                    if (Fn->Signature.CanonicalSig.IsCVariadic)
                    {
                        if (!First)
                        {
                            Out << ", ";
                        }
                        Out << "...";
                    }
                    Out << ") -> " << inspect::HirTextPrinter::formatType(Session, Fn->Signature.CanonicalSig.ReturnType);
                }
                else
                {
                    Out << ")";
                }
                break;
            case sema::SemDeclKind::Struct:
                Out << "struct " << Name;
                break;
            case sema::SemDeclKind::Class:
                Out << "class " << Name;
                break;
            case sema::SemDeclKind::Union:
                Out << "union " << Name;
                break;
            case sema::SemDeclKind::Enum:
                Out << "enum " << Name;
                break;
            case sema::SemDeclKind::Interface:
                Out << "interface " << Name;
                break;
            case sema::SemDeclKind::TypeAlias:
                Out << "using " << Name;
                if (const auto* Alias = Session.findTypeAliasDetail(Hdr.Def); Alias != nullptr && Alias->ResolvedTargetType.valid())
                {
                    Out << " = " << inspect::HirTextPrinter::formatType(Session, Alias->ResolvedTargetType);
                }
                break;
            case sema::SemDeclKind::GlobalVar:
            case sema::SemDeclKind::Field:
            case sema::SemDeclKind::StaticField:
            case sema::SemDeclKind::LocalVar:
            case sema::SemDeclKind::Param:
                if (const auto* Var = Session.findVarDetail(Hdr.Def))
                {
                    Out << (Var->Mutability == frontend::ast::MutabilityKind::Var ? "var " : "const ") << Name << ": " << inspect::HirTextPrinter::formatType(Session, Var->Type);
                }
                else
                {
                    Out << "const " << Name;
                }
                break;
            case sema::SemDeclKind::EnumVariant:
                Out << Name;
                break;
            case sema::SemDeclKind::Attribute:
                Out << "attribute " << Name;
                break;
            case sema::SemDeclKind::Decorator:
                Out << "decorator " << Name;
                break;
            default:
                Out << Name;
                break;
            }
            return Out.str();
        }

        SignaturePreview synthesizeSignaturePreview(const sema::SemaSession& Session, const sema::SemDeclHeader& Hdr)
        {
            SignaturePreview Preview;
            const auto* Mod = Session.getModule(sema::ModuleId{Hdr.Def.ModuleIndex});
            const std::string ModPath = Mod != nullptr ? std::string(Mod->canonicalPath()) : std::string("unknown");
            const std::string DeclName = Hdr.Name != core::NAME_None ? std::string(core::NamePool::instance().text(Hdr.Name)) : std::string("anon");
            Preview.DocumentKey = "ink-meta://" + ModPath + "/" + DeclName + "#" + std::to_string(Hdr.ExpandedOrder);
            Preview.Utf8Text = "// Metadata signature preview (" + ModPath + ")\n" + renderDeclSignature(Session, Hdr) + ";\n";
            const std::size_t NamePos = Preview.Utf8Text.find(DeclName, Preview.Utf8Text.find('\n'));
            if (NamePos != std::string::npos)
            {
                Preview.NameSpan = core::SourceRange(core::SourceLocation::fromByteOffset(static_cast<std::uint32_t>(NamePos)), core::SourceLocation::fromByteOffset(static_cast<std::uint32_t>(NamePos + DeclName.size())));
            }
            return Preview;
        }

        std::optional<FileLocation> resolveDeclFileLocation(const sema::SemaSession& Session, const sema::SemDeclHeader& Hdr)
        {
            const auto* Mod = Session.getModule(sema::ModuleId{Hdr.Def.ModuleIndex});
            const bool HasSource = Hdr.Origin.Source.valid() && Session.context().sourceManager().findSource(Hdr.Origin.Source) != nullptr && Session.context().sourceManager().findSource(Hdr.Origin.Source)->hasSourceText();
            if (HasSource)
            {
                const auto Buf = Session.context().sourceManager().findSource(Hdr.Origin.Source);
                FileLocation Loc;
                Loc.CanonicalPath = VirtualFileSystem::normalizePath(Buf->name());
                Loc.Span = Hdr.Origin.Span;
                Loc.IsFromMetadataWithoutSource = false;
                return Loc;
            }

            // Metadata-only dependency declaration: synthesize deterministic SignaturePreview!
            FileLocation Loc;
            Loc.CanonicalPath = Mod != nullptr ? ("ink-meta://" + std::string(Mod->canonicalPath())) : std::string("ink-meta://unknown");
            Loc.IsFromMetadataWithoutSource = true;
            Loc.Preview = synthesizeSignaturePreview(Session, Hdr);
            Loc.Span = Loc.Preview->NameSpan;
            return Loc;
        }

        // Token-level identifier lookup at ByteOffset.
        struct TokenAtCursor
        {
                std::size_t Index = 0;
                std::string Text;
                core::SourceRange Span;
                frontend::tokenizer::TokenKind Kind = frontend::tokenizer::TokenKind::EndOfFile;
                std::optional<std::string> PreviousQualifier;
                bool PrecededByDot = false;
        };

        std::optional<TokenAtCursor> findTokenAt(const FilePreprocInfo& Info, std::uint32_t ByteOffset)
        {
            if (Info.Doc.Utf8Text == nullptr)
            {
                return std::nullopt;
            }
            const std::string& Text = *Info.Doc.Utf8Text;
            std::optional<std::size_t> MatchIdx;
            std::optional<std::size_t> TrailingIdentIdx;
            for (std::size_t I = 0U; I < Info.RawTokens.size(); ++I)
            {
                const auto& Tok = Info.RawTokens[I];
                if (Tok.Kind == frontend::tokenizer::TokenKind::EndOfFile)
                {
                    continue;
                }
                const std::size_t B = Tok.Span.getBegin().getByteOffset();
                const std::size_t E = Tok.Span.getEnd().getByteOffset();
                if (E > Text.size())
                {
                    continue;
                }
                if (ByteOffset >= B && ByteOffset < E)
                {
                    MatchIdx = I;
                    break;
                }
                if (ByteOffset == E && Tok.Kind == frontend::tokenizer::TokenKind::Identifier)
                {
                    TrailingIdentIdx = I;
                }
            }
            const std::optional<std::size_t> Chosen = MatchIdx.has_value() ? MatchIdx : TrailingIdentIdx;
            if (!Chosen)
            {
                return std::nullopt;
            }
            const std::size_t I = *Chosen;
            const auto& Tok = Info.RawTokens[I];
            const std::size_t B = Tok.Span.getBegin().getByteOffset();
            const std::size_t E = Tok.Span.getEnd().getByteOffset();
            TokenAtCursor Out;
            Out.Index = I;
            Out.Text = Text.substr(B, E - B);
            Out.Span = Tok.Span;
            Out.Kind = Tok.Kind;
            if (I >= 1U && Info.RawTokens[I - 1U].Kind == frontend::tokenizer::TokenKind::Dot)
            {
                Out.PrecededByDot = true;
                if (I >= 2U && Info.RawTokens[I - 2U].Kind == frontend::tokenizer::TokenKind::Identifier)
                {
                    const auto PrevSpan = Info.RawTokens[I - 2U].Span;
                    Out.PreviousQualifier = Text.substr(PrevSpan.getBegin().getByteOffset(), PrevSpan.getEnd().getByteOffset() - PrevSpan.getBegin().getByteOffset());
                }
            }
            return Out;
        }

        // Resolve canonical identity of a declaration (survives cross-session snapshots).
        struct CanonicalDeclIdentity
        {
                std::string ModulePath;
                std::string Name;
                sema::SemDeclKind Kind = sema::SemDeclKind::Function;
                std::uint32_t ExpandedOrder = 0;
                std::string DeclSourcePath;
                core::SourceRange DeclSpan;
                hir::DefId LocalDef;

                bool matches(const CanonicalDeclIdentity& Other) const noexcept
                {
                    return ModulePath == Other.ModulePath && Name == Other.Name && Kind == Other.Kind && ExpandedOrder == Other.ExpandedOrder;
                }
        };

        std::optional<CanonicalDeclIdentity> resolveDeclIdentity(const sema::SemaSession& Session, hir::DefId Def)
        {
            const auto* Hdr = Session.findLoadedDeclHeader(Def);
            if (Hdr == nullptr)
            {
                return std::nullopt;
            }
            const auto* Mod = Session.getModule(sema::ModuleId{Def.ModuleIndex});
            CanonicalDeclIdentity Id;
            Id.ModulePath = Mod != nullptr ? std::string(Mod->canonicalPath()) : "";
            Id.Name = Hdr->Name != core::NAME_None ? std::string(core::NamePool::instance().text(Hdr->Name)) : "";
            Id.Kind = Hdr->Kind;
            Id.ExpandedOrder = Hdr->ExpandedOrder;
            Id.LocalDef = Def;
            Id.DeclSpan = Hdr->Origin.Span;
            if (Hdr->Origin.Source.valid())
            {
                if (const auto Buf = Session.context().sourceManager().findSource(Hdr->Origin.Source); Buf != nullptr && Buf->hasSourceText())
                {
                    Id.DeclSourcePath = VirtualFileSystem::normalizePath(Buf->name());
                }
            }
            return Id;
        }

        // Find the declaration targeted by an identifier at Pos within CheckedPackage.
        std::vector<hir::DefId> resolveDefsAtPosition(const workspace::CheckedPackage& Pkg, const FilePreprocInfo& FileInfo, std::uint32_t ByteOffset, core::SourceRange* OutHighlightSpan = nullptr)
        {
            const auto& Session = Pkg.session();
            const auto TokOpt = findTokenAt(FileInfo, ByteOffset);
            if (!TokOpt || TokOpt->Kind != frontend::tokenizer::TokenKind::Identifier)
            {
                return {};
            }
            if (OutHighlightSpan != nullptr)
            {
                *OutHighlightSpan = TokOpt->Span;
            }

            const std::string CanPath = FileInfo.CanonicalPath;
            const core::Name TargetName = core::NamePool::instance().intern(TokOpt->Text);

            // 1. Direct match on declaration site in this file!
            for (std::size_t M = 0U; M < Session.moduleCount(); ++M)
            {
                const sema::ModuleId ModId{static_cast<std::uint32_t>(M)};
                for (const auto& Hdr : Session.declHeadersInModule(ModId))
                {
                    if (Hdr.Name != TargetName || !Hdr.Origin.Source.valid())
                    {
                        continue;
                    }
                    const auto Buf = Session.context().sourceManager().findSource(Hdr.Origin.Source);
                    if (Buf != nullptr && VirtualFileSystem::normalizePath(Buf->name()) == CanPath && spanContains(Hdr.Origin.Span, ByteOffset))
                    {
                        return {Hdr.Def};
                    }
                }
            }

            // 2. Qualified member/module access: `Qualifier.TargetName`
            if (TokOpt->PrecededByDot && TokOpt->PreviousQualifier.has_value())
            {
                const std::string& Qual = *TokOpt->PreviousQualifier;
                std::vector<hir::DefId> Results;
                for (std::size_t M = 0U; M < Session.moduleCount(); ++M)
                {
                    const sema::ModuleId ModId{static_cast<std::uint32_t>(M)};
                    const auto* Mod = Session.getModule(ModId);
                    if (Mod == nullptr)
                    {
                        continue;
                    }
                    const std::string_view ModPath = Mod->canonicalPath();
                    const bool ModMatches = (ModPath == Qual) || (ModPath.size() > Qual.size() && ModPath.ends_with(Qual) && ModPath[ModPath.size() - Qual.size() - 1U] == '.');
                    for (const auto& Hdr : Session.declHeadersInModule(ModId))
                    {
                        if (Hdr.Name != TargetName)
                        {
                            continue;
                        }
                        if (ModMatches)
                        {
                            Results.push_back(Hdr.Def);
                        }
                        else if (Hdr.OwnerDef.valid())
                        {
                            if (const auto* OwnerHdr = Session.findLoadedDeclHeader(Hdr.OwnerDef); OwnerHdr != nullptr && OwnerHdr->Name != core::NAME_None && core::NamePool::instance().text(OwnerHdr->Name) == Qual)
                            {
                                Results.push_back(Hdr.Def);
                            }
                        }
                    }
                }
                if (!Results.empty())
                {
                    return Results;
                }
            }

            // 3. Find enclosing lexical scope / function local variable or parameter!
            const auto& NameRes = Session.nameResolver();
            // Check function bodies for local/param matches containing ByteOffset first.
            for (const std::string& ModPath : Pkg.modulePaths())
            {
                const auto* HirMod = Pkg.findHirModule(ModPath);
                if (HirMod == nullptr)
                {
                    continue;
                }
                for (const hir::HirFuncBody* Body : HirMod->functions())
                {
                    if (Body == nullptr || !Body->Source.valid())
                    {
                        continue;
                    }
                    const auto Buf = Session.context().sourceManager().findSource(Body->Source);
                    if (Buf == nullptr || VirtualFileSystem::normalizePath(Buf->name()) != CanPath)
                    {
                        continue;
                    }
                    const auto* FnHdr = Session.findLoadedDeclHeader(Body->OwnerDef);
                    if (FnHdr == nullptr || !spanContains(FnHdr->Origin.Span, ByteOffset))
                    {
                        continue;
                    }
                    // Look for matching LocalSlot in this function!
                    for (const auto& Slot : Body->LocalSlots)
                    {
                        if (Slot.Name == TargetName && Slot.Span.isValid() && Slot.Span.getBegin().getByteOffset() <= ByteOffset)
                        {
                            // Return owning scope's matching local decl if allocated, or scan scope symbols.
                            for (const auto& Sc : NameRes.scopes())
                            {
                                if (Sc.OwnerDecl == Body->OwnerDef)
                                {
                                    if (const auto It = Sc.Symbols.find(TargetName); It != Sc.Symbols.end() && !It->second.empty())
                                    {
                                        std::vector<hir::DefId> Out;
                                        for (const auto& Bind : It->second)
                                        {
                                            if (Bind.Def.valid())
                                            {
                                                Out.push_back(Bind.Def);
                                            }
                                        }
                                        if (!Out.empty())
                                        {
                                            return Out;
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }

            // 4. Lexical scope / module root lookup in the owning source module.
            sema::ModuleId FileModId;
            for (std::size_t M = 0U; M < Session.moduleCount(); ++M)
            {
                const sema::ModuleId ModId{static_cast<std::uint32_t>(M)};
                const auto* SrcMod = Session.getSourceModule(ModId);
                if (SrcMod != nullptr && SrcMod->sourceId().valid())
                {
                    if (const auto Buf = Session.context().sourceManager().findSource(SrcMod->sourceId()); Buf != nullptr && VirtualFileSystem::normalizePath(Buf->name()) == CanPath)
                    {
                        FileModId = ModId;
                        break;
                    }
                }
            }

            std::vector<hir::DefId> Matches;
            if (FileModId.valid())
            {
                // Prefer innermost scope in FileModId containing a symbol matching TargetName.
                const auto& Scopes = NameRes.scopes();
                for (auto It = Scopes.rbegin(); It != Scopes.rend(); ++It)
                {
                    if (It->OwnerModule != FileModId)
                    {
                        continue;
                    }
                    const auto* OwnerHdr = It->OwnerDecl.valid() ? Session.findLoadedDeclHeader(It->OwnerDecl) : nullptr;
                    const bool InScopeSpan = (It->Kind == sema::ScopeKind::ModuleRoot) || (OwnerHdr != nullptr && spanContains(OwnerHdr->Origin.Span, ByteOffset));
                    if (!InScopeSpan)
                    {
                        continue;
                    }
                    if (const auto SymIt = It->Symbols.find(TargetName); SymIt != It->Symbols.end() && !SymIt->second.empty())
                    {
                        for (const auto& Bind : SymIt->second)
                        {
                            if (Bind.Def.valid())
                            {
                                Matches.push_back(Bind.Def);
                            }
                        }
                        if (!Matches.empty())
                        {
                            return Matches;
                        }
                    }
                }
            }

            // 5. Fallback: search loaded modules (including dependency / stdlib modules) by name!
            for (std::size_t M = 0U; M < Session.moduleCount(); ++M)
            {
                const sema::ModuleId ModId{static_cast<std::uint32_t>(M)};
                for (const auto& Hdr : Session.declHeadersInModule(ModId))
                {
                    if (Hdr.Name == TargetName && Hdr.Kind != sema::SemDeclKind::LocalVar && Hdr.Kind != sema::SemDeclKind::Param)
                    {
                        Matches.push_back(Hdr.Def);
                    }
                }
            }
            return Matches;
        }

        // Convert an LSP/semantic token kind to a numeric index matching the LSP legend.
        // Legend order:
        // 0=namespace, 1=type, 2=class, 3=enum, 4=interface, 5=struct, 6=typeParameter,
        // 7=parameter, 8=variable, 9=property, 10=enumMember, 11=function, 12=method,
        // 13=macro, 14=keyword, 15=comment, 16=string, 17=number, 18=operator
        std::optional<std::uint16_t> classifyKeywordOrLiteral(frontend::tokenizer::TokenKind Kind) noexcept
        {
            using TK = frontend::tokenizer::TokenKind;
            if (Kind == TK::IntegerLiteral || Kind == TK::FloatLiteral)
            {
                return std::uint16_t{17U};
            }
            if (Kind == TK::StringLiteral || Kind == TK::CharLiteral)
            {
                return std::uint16_t{16U};
            }
            if (frontend::tokenizer::isKeyword(Kind))
            {
                return std::uint16_t{14U};
            }
            return std::nullopt;
        }

        std::uint16_t classifyDeclKind(sema::SemDeclKind Kind) noexcept
        {
            switch (Kind)
            {
            case sema::SemDeclKind::Module:
                return 0U;
            case sema::SemDeclKind::TypeAlias:
                return 1U;
            case sema::SemDeclKind::Class:
                return 2U;
            case sema::SemDeclKind::Enum:
                return 3U;
            case sema::SemDeclKind::Interface:
                return 4U;
            case sema::SemDeclKind::Struct:
            case sema::SemDeclKind::Union:
                return 5U;
            case sema::SemDeclKind::TemplateParam:
                return 6U;
            case sema::SemDeclKind::Param:
                return 7U;
            case sema::SemDeclKind::LocalVar:
            case sema::SemDeclKind::GlobalVar:
                return 8U;
            case sema::SemDeclKind::Field:
            case sema::SemDeclKind::StaticField:
                return 9U;
            case sema::SemDeclKind::EnumVariant:
                return 10U;
            case sema::SemDeclKind::Function:
                return 11U;
            case sema::SemDeclKind::Method:
            case sema::SemDeclKind::Constructor:
            case sema::SemDeclKind::DeinitMethod:
                return 12U;
            case sema::SemDeclKind::Attribute:
            case sema::SemDeclKind::Decorator:
                return 13U;
            default:
                return 8U;
            }
        }

        CompletionCandidate::Kind toCompletionKind(sema::SemDeclKind Kind) noexcept
        {
            switch (Kind)
            {
            case sema::SemDeclKind::Module:
                return CompletionCandidate::Kind::Module;
            case sema::SemDeclKind::Struct:
            case sema::SemDeclKind::Class:
            case sema::SemDeclKind::Union:
            case sema::SemDeclKind::Enum:
            case sema::SemDeclKind::TypeAlias:
                return CompletionCandidate::Kind::Type;
            case sema::SemDeclKind::Interface:
                return CompletionCandidate::Kind::Interface;
            case sema::SemDeclKind::EnumVariant:
                return CompletionCandidate::Kind::EnumVariant;
            case sema::SemDeclKind::Function:
                return CompletionCandidate::Kind::Function;
            case sema::SemDeclKind::Method:
            case sema::SemDeclKind::Constructor:
            case sema::SemDeclKind::DeinitMethod:
                return CompletionCandidate::Kind::Method;
            case sema::SemDeclKind::Field:
            case sema::SemDeclKind::StaticField:
                return CompletionCandidate::Kind::Field;
            case sema::SemDeclKind::Attribute:
                return CompletionCandidate::Kind::Attribute;
            case sema::SemDeclKind::Decorator:
                return CompletionCandidate::Kind::Decorator;
            default:
                return CompletionCandidate::Kind::Variable;
            }
        }

        bool isValidRenameIdentifier(std::string_view Name)
        {
            if (Name.empty())
            {
                return false;
            }
            // Reject keywords via Tokenizer!
            core::SourceManager Srcs;
            core::CollectingDiagnosticConsumer Sink;
            core::DiagnosticEngine Diag(Srcs);
            core::ScopedDiagnosticConsumer Sub(Diag, Sink);
            frontend::FrontendContext Fe(Srcs, Diag);
            auto Id = Srcs.tryAddSource("<rename-check>", std::string(Name));
            if (!Id)
            {
                return false;
            }
            auto Toks = frontend::tokenizer::tokenizeSource(Fe, *Id);
            if (!Toks.succeeded())
            {
                return false;
            }
            std::vector<frontend::tokenizer::Token> NonEof;
            for (const auto& T : Toks.tokens())
            {
                if (T.Kind != frontend::tokenizer::TokenKind::EndOfFile)
                {
                    NonEof.push_back(T);
                }
            }
            return NonEof.size() == 1U && NonEof[0].Kind == frontend::tokenizer::TokenKind::Identifier && NonEof[0].Span.getEnd().getByteOffset() == Name.size();
        }

        std::string applyTextEditsInMemory(std::string_view Original, std::vector<core::TextEdit> Edits)
        {
            std::sort(Edits.begin(), Edits.end(), [](const core::TextEdit& A, const core::TextEdit& B)
                      {
                          return A.Span.getBegin().getByteOffset() > B.Span.getBegin().getByteOffset();
                      });
            std::string Result(Original);
            for (const auto& E : Edits)
            {
                const std::size_t B = E.Span.getBegin().getByteOffset();
                const std::size_t End = E.Span.getEnd().getByteOffset();
                if (B <= End && End <= Result.size())
                {
                    Result.replace(B, End - B, E.Replacement);
                }
            }
            return Result;
        }

        // Resolve the exact HIR LocalSlot declaration span bound to a SlotRef expression at ByteOffset.
        std::optional<core::SourceRange> findHirSlotRefDeclSpan(const workspace::CheckedPackage& Pkg, std::string_view CanPath, std::uint32_t ByteOffset)
        {
            const auto& Session = Pkg.session();
            for (const std::string& ModPath : Pkg.modulePaths())
            {
                const auto* HirMod = Pkg.findHirModule(ModPath);
                if (HirMod == nullptr)
                {
                    continue;
                }
                for (const hir::HirFuncBody* Body : HirMod->functions())
                {
                    if (Body == nullptr || !Body->Source.valid())
                    {
                        continue;
                    }
                    const auto Buf = Session.context().sourceManager().findSource(Body->Source);
                    if (Buf == nullptr || VirtualFileSystem::normalizePath(Buf->name()) != CanPath)
                    {
                        continue;
                    }
                    const auto* FnHdr = Session.findLoadedDeclHeader(Body->OwnerDef);
                    if (FnHdr == nullptr || !spanContains(FnHdr->Origin.Span, ByteOffset))
                    {
                        continue;
                    }

                    std::optional<core::SourceRange> Found;
                    auto VisitExpr = [&](this auto&& SelfExpr, const hir::HirExpr& Expr) -> void
                    {
                        if (Found.has_value())
                        {
                            return;
                        }
                        if (Expr.kind() == hir::HirExprKind::SlotRef)
                        {
                            const auto& Ref = static_cast<const hir::HirSlotRefExpr&>(Expr);
                            if (spanContains(Expr.span(), ByteOffset) && Ref.Slot.Index < Body->LocalSlots.size())
                            {
                                Found = Body->LocalSlots[Ref.Slot.Index].Span;
                                return;
                            }
                        }
                        hir::forEachChild(Expr, SelfExpr, [&](const hir::HirStmt& ChildStmt)
                                          {
                                              auto VisitStmt = [&](this auto&& SelfStmt, const hir::HirStmt& S) -> void
                                              {
                                                  if (Found.has_value())
                                                  {
                                                      return;
                                                  }
                                                  hir::forEachChild(S, SelfExpr, SelfStmt);
                                              };
                                              VisitStmt(ChildStmt);
                                          });
                    };
                    auto VisitStmt = [&](this auto&& SelfStmt, const hir::HirStmt& S) -> void
                    {
                        if (Found.has_value())
                        {
                            return;
                        }
                        hir::forEachChild(S, VisitExpr, SelfStmt);
                    };
                    hir::forEachBodyRoot(*Body, VisitStmt);
                    if (Found.has_value())
                    {
                        return Found;
                    }
                }
            }
            return std::nullopt;
        }
    } // namespace

    std::uint64_t AnalysisSnapshot::generation() const noexcept
    {
        return Data != nullptr ? Data->Generation : 0U;
    }

    std::optional<DocumentSnapshot> AnalysisSnapshot::document(std::string_view CanonicalPath) const
    {
        if (Data == nullptr)
        {
            return std::nullopt;
        }
        const std::string Key = VirtualFileSystem::normalizePath(CanonicalPath);
        if (const auto It = Data->Documents.find(Key); It != Data->Documents.end())
        {
            return It->second;
        }
        return std::nullopt;
    }

    std::vector<std::string> AnalysisSnapshot::differingResourcePaths(std::string_view ConsumerPath) const
    {
        std::vector<std::string> Out;
        if (Data == nullptr)
        {
            return Out;
        }
        const std::string Key = VirtualFileSystem::normalizePath(ConsumerPath);
        const auto PkgIt = Data->PathToPackage.find(Key);
        if (PkgIt == Data->PathToPackage.end())
        {
            return Out;
        }
        const auto EntryIt = Data->PackagesByName.find(PkgIt->second);
        if (EntryIt == Data->PackagesByName.end())
        {
            return Out;
        }
        std::set<std::string> Unique;
        for (const auto& Obs : EntryIt->second.ResourceObservations)
        {
            if (Obs.OverlayDiffers && !Obs.Dependency.ResolvedCanonicalPath.empty())
            {
                Unique.insert(VirtualFileSystem::normalizePath(Obs.Dependency.ResolvedCanonicalPath));
            }
        }
        Out.assign(Unique.begin(), Unique.end());
        return Out;
    }

    std::expected<std::vector<core::Diagnostic>, QueryCancelStatus> AnalysisSnapshot::diagnostics(std::string_view CanonicalPath, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        if (Data == nullptr)
        {
            return std::vector<core::Diagnostic>{};
        }
        const std::string Key = VirtualFileSystem::normalizePath(CanonicalPath);
        if (const auto It = Data->DiagnosticsByPath.find(Key); It != Data->DiagnosticsByPath.end())
        {
            return It->second;
        }
        return std::vector<core::Diagnostic>{};
    }

    std::optional<FileLocation> AnalysisSnapshot::diagnosticLocation(std::string_view QueryPath, core::SourceId Source, core::SourceRange Span) const
    {
        if (Data == nullptr || !Source.valid())
        {
            return std::nullopt;
        }
        const std::string Key = VirtualFileSystem::normalizePath(QueryPath);
        if (const auto It = Data->DiagSourcesByPath.find(Key); It != Data->DiagSourcesByPath.end() && It->second != nullptr)
        {
            if (const auto Buf = It->second->findSource(Source); Buf != nullptr)
            {
                FileLocation Loc;
                Loc.CanonicalPath = VirtualFileSystem::normalizePath(Buf->name());
                Loc.Span = Span;
                Loc.IsFromMetadataWithoutSource = !Buf->hasSourceText();
                return Loc;
            }
        }
        for (const auto& [PkgName, Entry] : Data->PackagesByName)
        {
            if (Entry.Outcome.DiagnosticSources != nullptr)
            {
                if (const auto Buf = Entry.Outcome.DiagnosticSources->findSource(Source); Buf != nullptr)
                {
                    FileLocation Loc;
                    Loc.CanonicalPath = VirtualFileSystem::normalizePath(Buf->name());
                    Loc.Span = Span;
                    Loc.IsFromMetadataWithoutSource = !Buf->hasSourceText();
                    return Loc;
                }
            }
        }
        return std::nullopt;
    }

    std::expected<std::vector<core::SourceRange>, QueryCancelStatus> AnalysisSnapshot::inactivePreprocessorRanges(std::string_view CanonicalPath, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        if (Data == nullptr)
        {
            return std::vector<core::SourceRange>{};
        }
        const std::string Key = VirtualFileSystem::normalizePath(CanonicalPath);
        if (const auto It = Data->FileInfo.find(Key); It != Data->FileInfo.end())
        {
            return It->second.InactiveRanges;
        }
        return std::vector<core::SourceRange>{};
    }

    std::expected<std::vector<SemanticTokenSpan>, QueryCancelStatus> AnalysisSnapshot::semanticTokens(std::string_view CanonicalPath, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        std::vector<SemanticTokenSpan> Out;
        if (Data == nullptr)
        {
            return Out;
        }
        const std::string Key = VirtualFileSystem::normalizePath(CanonicalPath);
        const auto InfoIt = Data->FileInfo.find(Key);
        if (InfoIt == Data->FileInfo.end() || InfoIt->second.Doc.Utf8Text == nullptr)
        {
            return Out;
        }
        const auto& Info = InfoIt->second;
        const std::string& Text = *Info.Doc.Utf8Text;

        const workspace::CheckedPackage* Pkg = nullptr;
        if (const auto PIt = Data->PathToPackage.find(Key); PIt != Data->PathToPackage.end())
        {
            if (const auto EIt = Data->PackagesByName.find(PIt->second); EIt != Data->PackagesByName.end() && EIt->second.Outcome.Snapshot != nullptr)
            {
                Pkg = EIt->second.Outcome.Snapshot.get();
            }
        }

        // Map identifier names in this package/session to semantic token kinds.
        std::unordered_map<std::string, std::pair<std::uint16_t, std::uint16_t>> NameKinds;
        if (Pkg != nullptr)
        {
            const auto& Session = Pkg->session();
            for (std::size_t M = 0U; M < Session.moduleCount(); ++M)
            {
                const sema::ModuleId ModId{static_cast<std::uint32_t>(M)};
                for (const auto& Hdr : Session.declHeadersInModule(ModId))
                {
                    if (Hdr.Name == core::NAME_None)
                    {
                        continue;
                    }
                    std::uint16_t Mod = 0U;
                    if (Hdr.IsStatic)
                    {
                        Mod |= (1U << 2U); // static
                    }
                    if (Hdr.DecodedAttrs != nullptr && Hdr.DecodedAttrs->IsDeprecated)
                    {
                        Mod |= (1U << 3U); // deprecated
                    }
                    NameKinds.try_emplace(std::string(core::NamePool::instance().text(Hdr.Name)), classifyDeclKind(Hdr.Kind), Mod);
                }
            }
        }

        // Emit comment trivia spans from Info.Trivia!
        for (const auto& Tr : Info.Trivia)
        {
            if (Tr.Kind == frontend::tokenizer::TriviaKind::LineComment || Tr.Kind == frontend::tokenizer::TriviaKind::BlockComment)
            {
                Out.push_back(SemanticTokenSpan{Tr.Span, 15U, 0U});
            }
        }

        for (const auto& Tok : Info.RawTokens)
        {
            if (Cancel.isCancelled())
            {
                return std::unexpected(QueryCancelStatus::Cancelled);
            }
            if (Tok.Kind == frontend::tokenizer::TokenKind::EndOfFile)
            {
                continue;
            }
            if (const auto KwType = classifyKeywordOrLiteral(Tok.Kind); KwType.has_value())
            {
                Out.push_back(SemanticTokenSpan{Tok.Span, *KwType, 0U});
            }
            else if (Tok.Kind == frontend::tokenizer::TokenKind::Identifier)
            {
                const std::size_t B = Tok.Span.getBegin().getByteOffset();
                const std::size_t E = Tok.Span.getEnd().getByteOffset();
                if (E <= Text.size())
                {
                    const std::string Ident = Text.substr(B, E - B);
                    if (const auto KIt = NameKinds.find(Ident); KIt != NameKinds.end())
                    {
                        Out.push_back(SemanticTokenSpan{Tok.Span, KIt->second.first, KIt->second.second});
                    }
                    else
                    {
                        Out.push_back(SemanticTokenSpan{Tok.Span, 8U, 0U});
                    }
                }
            }
        }

        std::sort(Out.begin(), Out.end(), [](const SemanticTokenSpan& A, const SemanticTokenSpan& B)
                  {
                      return A.Span.getBegin().getByteOffset() < B.Span.getBegin().getByteOffset();
                  });
        return Out;
    }

    std::expected<std::vector<InlayHintItem>, QueryCancelStatus> AnalysisSnapshot::inlayHints(std::string_view CanonicalPath, core::SourceRange Range, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        std::vector<InlayHintItem> Out;
        if (Data == nullptr)
        {
            return Out;
        }
        const std::string Key = VirtualFileSystem::normalizePath(CanonicalPath);
        const auto PIt = Data->PathToPackage.find(Key);
        if (PIt == Data->PathToPackage.end())
        {
            return Out;
        }
        const auto EIt = Data->PackagesByName.find(PIt->second);
        if (EIt == Data->PackagesByName.end() || EIt->second.Outcome.Snapshot == nullptr)
        {
            return Out;
        }
        const auto& Pkg = *EIt->second.Outcome.Snapshot;
        const auto& Session = Pkg.session();
        const auto InfoIt = Data->FileInfo.find(Key);
        const std::string_view Text = (InfoIt != Data->FileInfo.end() && InfoIt->second.Doc.Utf8Text != nullptr) ? std::string_view(*InfoIt->second.Doc.Utf8Text) : std::string_view{};

        // 1. Inferred local variable types in function HIR bodies.
        for (const std::string& ModPath : Pkg.modulePaths())
        {
            const auto* HirMod = Pkg.findHirModule(ModPath);
            if (HirMod == nullptr)
            {
                continue;
            }
            for (const hir::HirFuncBody* Body : HirMod->functions())
            {
                if (Body == nullptr || !Body->Source.valid())
                {
                    continue;
                }
                const auto Buf = Session.context().sourceManager().findSource(Body->Source);
                if (Buf == nullptr || VirtualFileSystem::normalizePath(Buf->name()) != Key)
                {
                    continue;
                }
                for (const auto& Slot : Body->LocalSlots)
                {
                    if (Slot.Kind != hir::LocalSlotKind::LocalVar || Slot.Name == core::NAME_None || !Slot.Span.isValid() || !spansOverlap(Slot.Span, Range))
                    {
                        continue;
                    }
                    const std::string_view VarName = core::NamePool::instance().text(Slot.Name);
                    const std::size_t B = Slot.Span.getBegin().getByteOffset();
                    const std::size_t E = Slot.Span.getEnd().getByteOffset();
                    if (E <= Text.size())
                    {
                        const std::string_view DeclSlice = Text.substr(B, E - B);
                        // Emit inferred type hint only when explicit `: Type` is omitted before `=`.
                        const std::size_t EqPos = DeclSlice.find('=');
                        const std::size_t ColonPos = DeclSlice.find(':');
                        if (EqPos != std::string_view::npos && (ColonPos == std::string_view::npos || ColonPos > EqPos))
                        {
                            const std::size_t NamePos = DeclSlice.find(VarName);
                            if (NamePos != std::string_view::npos && NamePos < EqPos)
                            {
                                InlayHintItem Hint;
                                Hint.HintKind = InlayHintItem::Kind::InferredType;
                                Hint.ByteOffset = static_cast<std::uint32_t>(B + NamePos + VarName.size());
                                Hint.Label = ": " + inspect::HirTextPrinter::formatType(Session, Slot.Type);
                                Out.push_back(std::move(Hint));
                            }
                        }
                    }
                }
            }
        }

        // 2. Comptime evaluated constant value hints for comptime globals/consts in this file.
        for (std::size_t M = 0U; M < Session.moduleCount(); ++M)
        {
            const sema::ModuleId ModId{static_cast<std::uint32_t>(M)};
            for (const auto& Hdr : Session.declHeadersInModule(ModId))
            {
                if (!Hdr.IsComptime || !Hdr.Origin.Source.valid() || !spansOverlap(Hdr.Origin.Span, Range))
                {
                    continue;
                }
                const auto Buf = Session.context().sourceManager().findSource(Hdr.Origin.Source);
                if (Buf == nullptr || VirtualFileSystem::normalizePath(Buf->name()) != Key)
                {
                    continue;
                }
                if (const auto Val = Session.findComptimeConstVal(Hdr.Def, nullptr); Val.has_value())
                {
                    InlayHintItem Hint;
                    Hint.HintKind = InlayHintItem::Kind::ComptimeEvaluated;
                    Hint.ByteOffset = static_cast<std::uint32_t>(Hdr.Origin.Span.getEnd().getByteOffset());
                    Hint.Label = " = " + inspect::HirTextPrinter::formatConstValue(Session, *Val);
                    Out.push_back(std::move(Hint));
                }
            }
        }

        std::sort(Out.begin(), Out.end(), [](const InlayHintItem& A, const InlayHintItem& B)
                  {
                      return A.ByteOffset < B.ByteOffset;
                  });
        return Out;
    }

    std::expected<std::optional<HoverResult>, QueryCancelStatus> AnalysisSnapshot::hover(const FilePosition& Pos, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        if (Data == nullptr)
        {
            return std::nullopt;
        }
        const std::string Key = VirtualFileSystem::normalizePath(Pos.CanonicalPath);
        const auto InfoIt = Data->FileInfo.find(Key);
        const auto PIt = Data->PathToPackage.find(Key);
        if (InfoIt == Data->FileInfo.end() || PIt == Data->PathToPackage.end())
        {
            return std::nullopt;
        }
        const auto EIt = Data->PackagesByName.find(PIt->second);
        if (EIt == Data->PackagesByName.end() || EIt->second.Outcome.Snapshot == nullptr)
        {
            return std::nullopt;
        }
        const auto& Pkg = *EIt->second.Outcome.Snapshot;
        const auto& Session = Pkg.session();

        core::SourceRange HighlightSpan;
        const auto Defs = resolveDefsAtPosition(Pkg, InfoIt->second, Pos.ByteOffset, &HighlightSpan);
        if (Defs.empty())
        {
            return std::nullopt;
        }
        const hir::DefId Def = Defs.front();
        const auto* Hdr = Session.findLoadedDeclHeader(Def);
        if (Hdr == nullptr)
        {
            return std::nullopt;
        }

        HoverResult Hover;
        Hover.HighlightSpan = HighlightSpan;
        Hover.SignatureText = renderDeclSignature(Session, *Hdr);

        // Extract doc comment Markdown using DocCommentExtractor when the declaration lives in a source buffer!
        if (Hdr->Origin.Source.valid())
        {
            if (const auto Buf = Session.context().sourceManager().findSource(Hdr->Origin.Source); Buf != nullptr && Buf->hasSourceText())
            {
                const std::string DeclPath = VirtualFileSystem::normalizePath(Buf->name());
                if (const auto DeclInfoIt = Data->FileInfo.find(DeclPath); DeclInfoIt != Data->FileInfo.end())
                {
                    const std::array<docgen::DocSourceInput, 1U> DocInputs{docgen::DocSourceInput{Hdr->Origin.Source, DeclInfoIt->second.LineComments}};
                    docgen::DocCommentExtractor Extractor(Session.context().sourceManager(), DocInputs);
                    const auto Body = Extractor.extractDocBody(Session, Def);
                    if (Body.Status == docgen::DocBodyStatus::Present && !Body.Markdown.empty())
                    {
                        Hover.DocumentationMarkdown = Body.Markdown;
                    }
                }
            }
        }

        // Attach layout size, alignment, field offset, and FFI safety!
        hir::TypeId QueryType;
        if (Hdr->Kind == sema::SemDeclKind::Struct || Hdr->Kind == sema::SemDeclKind::Class || Hdr->Kind == sema::SemDeclKind::Union || Hdr->Kind == sema::SemDeclKind::Enum)
        {
            if (const auto Nom = Session.typeTable().findNominal(Def); Nom.has_value())
            {
                QueryType = *Nom;
            }
        }
        else if (Hdr->Kind == sema::SemDeclKind::TypeAlias)
        {
            if (const auto* Alias = Session.findTypeAliasDetail(Def); Alias != nullptr)
            {
                QueryType = Alias->ResolvedTargetType;
            }
        }
        else if (Hdr->Kind == sema::SemDeclKind::Field || Hdr->Kind == sema::SemDeclKind::GlobalVar || Hdr->Kind == sema::SemDeclKind::LocalVar || Hdr->Kind == sema::SemDeclKind::Param || Hdr->Kind == sema::SemDeclKind::StaticField)
        {
            if (const auto* Var = Session.findVarDetail(Def); Var != nullptr)
            {
                QueryType = Var->Type;
            }
            if (Hdr->Kind == sema::SemDeclKind::Field && Hdr->OwnerDef.valid())
            {
                if (const auto OwnerNom = Session.typeTable().findNominal(Hdr->OwnerDef); OwnerNom.has_value())
                {
                    if (const auto* OwnerLayout = Session.findComputedLayout(*OwnerNom); OwnerLayout != nullptr)
                    {
                        if (const auto* NomInfo = Session.layoutTable().findNominalInfo(*OwnerNom); NomInfo != nullptr)
                        {
                            for (std::size_t F = 0U; F < NomInfo->Fields.size() && F < OwnerLayout->Fields.size(); ++F)
                            {
                                if (NomInfo->Fields[F].FieldDef == Def)
                                {
                                    Hover.FieldByteOffset = OwnerLayout->Fields[F].ByteOffset;
                                    break;
                                }
                            }
                        }
                    }
                }
            }
        }

        if (QueryType.valid())
        {
            if (const auto* Layout = Session.findComputedLayout(QueryType); Layout != nullptr)
            {
                Hover.TypeByteSize = Layout->ByteSize;
                Hover.TypeByteAlign = Layout->ByteAlign;
            }
            if (const auto Safe = Session.findFfiSafety(QueryType); Safe.has_value())
            {
                Hover.IsFfiSafe = *Safe;
            }
        }

        if (const auto ConstVal = Session.findComptimeConstVal(Def, nullptr); ConstVal.has_value())
        {
            Hover.ComptimeValuePreview = inspect::HirTextPrinter::formatConstValue(Session, *ConstVal);
        }
        else if (const auto GlobVal = Session.findMaterializedGlobalInit(Def, nullptr); GlobVal.has_value())
        {
            Hover.ComptimeValuePreview = inspect::HirTextPrinter::formatConstValue(Session, *GlobVal);
        }

        return Hover;
    }

    std::expected<std::vector<FileLocation>, QueryCancelStatus> AnalysisSnapshot::gotoDefinition(const FilePosition& Pos, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        std::vector<FileLocation> Out;
        if (Data == nullptr)
        {
            return Out;
        }
        const std::string Key = VirtualFileSystem::normalizePath(Pos.CanonicalPath);
        const auto InfoIt = Data->FileInfo.find(Key);
        const auto PIt = Data->PathToPackage.find(Key);
        if (InfoIt == Data->FileInfo.end() || PIt == Data->PathToPackage.end())
        {
            return Out;
        }
        const auto EIt = Data->PackagesByName.find(PIt->second);
        if (EIt == Data->PackagesByName.end() || EIt->second.Outcome.Snapshot == nullptr)
        {
            return Out;
        }
        const auto& Pkg = *EIt->second.Outcome.Snapshot;
        const auto& Session = Pkg.session();

        const auto Defs = resolveDefsAtPosition(Pkg, InfoIt->second, Pos.ByteOffset);
        for (const hir::DefId Def : Defs)
        {
            if (const auto* Hdr = Session.findLoadedDeclHeader(Def); Hdr != nullptr)
            {
                // If this def came from an upstream in-memory CheckedPackage in the closure, prefer its real source buffer!
                const auto Origin = Pkg.frozenOrigins().originOfDecl(Def);
                if (Origin.OriginSnapshotId != 0U && Origin.OriginSnapshotId != Pkg.identity().SnapshotId)
                {
                    if (const auto OrigSnap = Pkg.findSnapshotInClosure(Origin.OriginSnapshotId); OrigSnap != nullptr)
                    {
                        const hir::DefId OrigDef{Origin.PrimaryIndex, Origin.SecondaryIndex};
                        if (const auto* OrigHdr = OrigSnap->session().findLoadedDeclHeader(OrigDef); OrigHdr != nullptr)
                        {
                            if (auto Loc = resolveDeclFileLocation(OrigSnap->session(), *OrigHdr))
                            {
                                Out.push_back(std::move(*Loc));
                                continue;
                            }
                        }
                    }
                }
                if (auto Loc = resolveDeclFileLocation(Session, *Hdr))
                {
                    Out.push_back(std::move(*Loc));
                }
            }
        }
        return Out;
    }

    std::expected<std::vector<FileLocation>, QueryCancelStatus> AnalysisSnapshot::findReferences(const FilePosition& Pos, bool IncludeDeclaration, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        std::vector<FileLocation> Out;
        if (Data == nullptr)
        {
            return Out;
        }
        const std::string Key = VirtualFileSystem::normalizePath(Pos.CanonicalPath);
        const auto InfoIt = Data->FileInfo.find(Key);
        const auto PIt = Data->PathToPackage.find(Key);
        if (InfoIt == Data->FileInfo.end() || PIt == Data->PathToPackage.end())
        {
            return Out;
        }
        const auto EIt = Data->PackagesByName.find(PIt->second);
        if (EIt == Data->PackagesByName.end() || EIt->second.Outcome.Snapshot == nullptr)
        {
            return Out;
        }
        const auto& OriginPkg = *EIt->second.Outcome.Snapshot;
        const auto Defs = resolveDefsAtPosition(OriginPkg, InfoIt->second, Pos.ByteOffset);
        if (Defs.empty())
        {
            return Out;
        }

        // Resolve canonical identity of the target symbol across the entire workspace!
        std::optional<CanonicalDeclIdentity> TargetId;
        {
            const hir::DefId Def = Defs.front();
            const auto Origin = OriginPkg.frozenOrigins().originOfDecl(Def);
            if (Origin.OriginSnapshotId != 0U && Origin.OriginSnapshotId != OriginPkg.identity().SnapshotId)
            {
                if (const auto OrigSnap = OriginPkg.findSnapshotInClosure(Origin.OriginSnapshotId); OrigSnap != nullptr)
                {
                    TargetId = resolveDeclIdentity(OrigSnap->session(), hir::DefId{Origin.PrimaryIndex, Origin.SecondaryIndex});
                }
            }
            if (!TargetId)
            {
                TargetId = resolveDeclIdentity(OriginPkg.session(), Def);
            }
        }
        if (!TargetId || TargetId->Name.empty())
        {
            return Out;
        }

        const bool IsLocalOnly = (TargetId->Kind == sema::SemDeclKind::LocalVar || TargetId->Kind == sema::SemDeclKind::Param);
        std::set<std::tuple<std::string, std::uint32_t, std::uint32_t>> Seen;

        // Scan every tracked file in every package in the workspace!
        for (const auto& [FilePath, FInfo] : Data->FileInfo)
        {
            if (Cancel.isCancelled())
            {
                return std::unexpected(QueryCancelStatus::Cancelled);
            }
            if (IsLocalOnly && FilePath != TargetId->DeclSourcePath)
            {
                continue;
            }
            if (FInfo.Doc.Utf8Text == nullptr)
            {
                continue;
            }
            const auto FPIt = Data->PathToPackage.find(FilePath);
            if (FPIt == Data->PathToPackage.end())
            {
                continue;
            }
            const auto FEIt = Data->PackagesByName.find(FPIt->second);
            if (FEIt == Data->PackagesByName.end() || FEIt->second.Outcome.Snapshot == nullptr)
            {
                continue;
            }
            const auto& FilePkg = *FEIt->second.Outcome.Snapshot;
            const std::string& Text = *FInfo.Doc.Utf8Text;

            for (const auto& Tok : FInfo.RawTokens)
            {
                if (Tok.Kind != frontend::tokenizer::TokenKind::Identifier)
                {
                    continue;
                }
                const std::uint32_t B = static_cast<std::uint32_t>(Tok.Span.getBegin().getByteOffset());
                const std::uint32_t E = static_cast<std::uint32_t>(Tok.Span.getEnd().getByteOffset());
                if (E > Text.size() || std::string_view(Text).substr(B, E - B) != TargetId->Name)
                {
                    continue;
                }
                const auto CandDefs = resolveDefsAtPosition(FilePkg, FInfo, B);
                bool Matches = false;
                for (const hir::DefId CDef : CandDefs)
                {
                    std::optional<CanonicalDeclIdentity> CId;
                    const auto COrigin = FilePkg.frozenOrigins().originOfDecl(CDef);
                    if (COrigin.OriginSnapshotId != 0U && COrigin.OriginSnapshotId != FilePkg.identity().SnapshotId)
                    {
                        if (const auto CSnap = FilePkg.findSnapshotInClosure(COrigin.OriginSnapshotId); CSnap != nullptr)
                        {
                            CId = resolveDeclIdentity(CSnap->session(), hir::DefId{COrigin.PrimaryIndex, COrigin.SecondaryIndex});
                        }
                    }
                    if (!CId)
                    {
                        CId = resolveDeclIdentity(FilePkg.session(), CDef);
                    }
                    if (CId && CId->matches(*TargetId))
                    {
                        Matches = true;
                        break;
                    }
                }
                if (!Matches)
                {
                    continue;
                }
                const bool IsDeclSite = (FilePath == TargetId->DeclSourcePath && spanContains(TargetId->DeclSpan, B));
                if (IsDeclSite && !IncludeDeclaration)
                {
                    continue;
                }
                if (Seen.emplace(FilePath, B, E).second)
                {
                    Out.push_back(FileLocation{FilePath, Tok.Span, false, std::nullopt});
                }
            }
        }
        return Out;
    }

    std::expected<std::vector<CompletionCandidate>, QueryCancelStatus> AnalysisSnapshot::completions(const FilePosition& Pos, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        std::vector<CompletionCandidate> Out;
        if (Data == nullptr)
        {
            return Out;
        }
        const std::string Key = VirtualFileSystem::normalizePath(Pos.CanonicalPath);
        const auto InfoIt = Data->FileInfo.find(Key);
        const auto PIt = Data->PathToPackage.find(Key);
        if (InfoIt == Data->FileInfo.end() || PIt == Data->PathToPackage.end())
        {
            return Out;
        }
        const auto EIt = Data->PackagesByName.find(PIt->second);
        if (EIt == Data->PackagesByName.end() || EIt->second.Outcome.Snapshot == nullptr)
        {
            return Out;
        }
        const auto& Pkg = *EIt->second.Outcome.Snapshot;
        const auto& Session = Pkg.session();
        const auto& Info = InfoIt->second;

        // Detect member/dot completion (`receiver.` or `module.`).
        std::optional<std::string> DotReceiver;
        if (Info.Doc.Utf8Text != nullptr)
        {
            const std::string& Text = *Info.Doc.Utf8Text;
            for (std::size_t I = 0U; I < Info.RawTokens.size(); ++I)
            {
                const auto& Tok = Info.RawTokens[I];
                if (Tok.Kind == frontend::tokenizer::TokenKind::Dot && Tok.Span.getEnd().getByteOffset() <= Pos.ByteOffset)
                {
                    // Check if Pos is right after this dot (or on the identifier immediately after it).
                    const bool Immediate = (Pos.ByteOffset == Tok.Span.getEnd().getByteOffset()) || (I + 1U < Info.RawTokens.size() && Info.RawTokens[I + 1U].Kind == frontend::tokenizer::TokenKind::Identifier && spanContains(Info.RawTokens[I + 1U].Span, Pos.ByteOffset));
                    if (Immediate && I >= 1U && Info.RawTokens[I - 1U].Kind == frontend::tokenizer::TokenKind::Identifier)
                    {
                        const auto RSpan = Info.RawTokens[I - 1U].Span;
                        if (RSpan.getEnd().getByteOffset() <= Text.size())
                        {
                            DotReceiver = Text.substr(RSpan.getBegin().getByteOffset(), RSpan.getEnd().getByteOffset() - RSpan.getBegin().getByteOffset());
                        }
                    }
                }
            }
        }

        std::unordered_set<std::string> SeenLabels;
        auto AddDecl = [&](const sema::SemDeclHeader& Hdr, bool FromExtend)
        {
            if (Hdr.Name == core::NAME_None || Hdr.IsSynthesized)
            {
                return;
            }
            const std::string Label(core::NamePool::instance().text(Hdr.Name));
            if (Label.empty() || !SeenLabels.insert(Label).second)
            {
                return;
            }
            CompletionCandidate Cand;
            Cand.ItemKind = toCompletionKind(Hdr.Kind);
            Cand.Label = Label;
            Cand.Detail = renderDeclSignature(Session, Hdr);
            Cand.InsertText = Label;
            Cand.IsFromExtend = FromExtend;
            Cand.IsComptimeOnly = Hdr.IsComptime;
            Cand.IsDeprecated = (Hdr.DecodedAttrs != nullptr && Hdr.DecodedAttrs->IsDeprecated);
            Out.push_back(std::move(Cand));
        };

        // Find current source module.
        sema::ModuleId CurModId;
        for (std::size_t M = 0U; M < Session.moduleCount(); ++M)
        {
            const sema::ModuleId ModId{static_cast<std::uint32_t>(M)};
            if (const auto* SrcMod = Session.getSourceModule(ModId); SrcMod != nullptr && SrcMod->sourceId().valid())
            {
                if (const auto Buf = Session.context().sourceManager().findSource(SrcMod->sourceId()); Buf != nullptr && VirtualFileSystem::normalizePath(Buf->name()) == Key)
                {
                    CurModId = ModId;
                    break;
                }
            }
        }

        if (DotReceiver.has_value())
        {
            // Member or module completion: check module path match first, then receiver type members & visible extends!
            for (std::size_t M = 0U; M < Session.moduleCount(); ++M)
            {
                const sema::ModuleId ModId{static_cast<std::uint32_t>(M)};
                const auto* Mod = Session.getModule(ModId);
                if (Mod == nullptr)
                {
                    continue;
                }
                const std::string_view ModPath = Mod->canonicalPath();
                if (ModPath == *DotReceiver || (ModPath.size() > DotReceiver->size() && ModPath.ends_with(*DotReceiver) && ModPath[ModPath.size() - DotReceiver->size() - 1U] == '.'))
                {
                    for (const auto& Hdr : Session.declHeadersInModule(ModId))
                    {
                        if (Hdr.Visibility == frontend::ast::VisibilityKind::Public || ModId == CurModId)
                        {
                            AddDecl(Hdr, false);
                        }
                    }
                }
            }

            // Receiver variable / type member & extend methods!
            hir::TypeId ReceiverType;
            const core::Name RecvName = core::NamePool::instance().intern(*DotReceiver);
            // Check local slots in enclosing function.
            for (const std::string& ModPath : Pkg.modulePaths())
            {
                if (const auto* HirMod = Pkg.findHirModule(ModPath); HirMod != nullptr)
                {
                    for (const auto* Body : HirMod->functions())
                    {
                        if (Body == nullptr)
                        {
                            continue;
                        }
                        const auto* FnHdr = Session.findLoadedDeclHeader(Body->OwnerDef);
                        if (FnHdr == nullptr || !spanContains(FnHdr->Origin.Span, Pos.ByteOffset))
                        {
                            continue;
                        }
                        for (const auto& Slot : Body->LocalSlots)
                        {
                            if (Slot.Name == RecvName)
                            {
                                ReceiverType = Slot.Type;
                                break;
                            }
                        }
                    }
                }
            }
            if (!ReceiverType.valid())
            {
                for (std::size_t M = 0U; M < Session.moduleCount(); ++M)
                {
                    for (const auto& Hdr : Session.declHeadersInModule(sema::ModuleId{static_cast<std::uint32_t>(M)}))
                    {
                        if (Hdr.Name == RecvName)
                        {
                            if (const auto Nom = Session.typeTable().findNominal(Hdr.Def); Nom.has_value())
                            {
                                ReceiverType = *Nom;
                                break;
                            }
                            if (const auto* Var = Session.findVarDetail(Hdr.Def); Var != nullptr)
                            {
                                ReceiverType = Var->Type;
                                break;
                            }
                        }
                    }
                }
            }
            if (ReceiverType.valid())
            {
                const auto& TypeInfo = Session.typeTable().get(ReceiverType);
                if (TypeInfo.NominalDef.valid())
                {
                    for (const auto& Hdr : Session.declHeadersInModule(sema::ModuleId{TypeInfo.NominalDef.ModuleIndex}))
                    {
                        if (Hdr.OwnerDef == TypeInfo.NominalDef)
                        {
                            AddDecl(Hdr, false);
                        }
                    }
                }
                // Visible `extend` blocks for ReceiverType!
                if (CurModId.valid())
                {
                    auto VisExt = const_cast<sema::ExtendRegistry&>(Session.extendRegistry()).visibleExtensionsFor(CurModId, std::nullopt);
                    if (VisExt.has_value())
                    {
                        for (const hir::DefId ExtDef : *VisExt)
                        {
                            const auto* ValExt = Session.findValidatedExtend(ExtDef);
                            if (ValExt == nullptr || ValExt->ConcreteTargetType != ReceiverType)
                            {
                                continue;
                            }
                            for (const auto& Hdr : Session.declHeadersInModule(sema::ModuleId{ExtDef.ModuleIndex}))
                            {
                                if (Hdr.OwnerDef == ExtDef)
                                {
                                    AddDecl(Hdr, true);
                                }
                            }
                        }
                    }
                }
            }
            return Out;
        }

        // Unqualified completion: lexical scopes, module declarations, imported namespaces, and keywords.
        if (CurModId.valid())
        {
            for (const auto& Sc : Session.nameResolver().scopes())
            {
                if (Sc.OwnerModule != CurModId)
                {
                    continue;
                }
                const auto* OwnerHdr = Sc.OwnerDecl.valid() ? Session.findLoadedDeclHeader(Sc.OwnerDecl) : nullptr;
                if (Sc.Kind != sema::ScopeKind::ModuleRoot && (OwnerHdr == nullptr || !spanContains(OwnerHdr->Origin.Span, Pos.ByteOffset)))
                {
                    continue;
                }
                for (const auto& [SymName, Entries] : Sc.Symbols)
                {
                    for (const auto& Entry : Entries)
                    {
                        if (const auto* Hdr = Session.findLoadedDeclHeader(Entry.Def); Hdr != nullptr)
                        {
                            AddDecl(*Hdr, false);
                        }
                    }
                }
            }
        }

        static constexpr std::string_view CommonKeywords[] = {
            "func",
            "struct",
            "class",
            "enum",
            "interface",
            "extend",
            "import",
            "public",
            "private",
            "const",
            "var",
            "return",
            "if",
            "else",
            "while",
            "for",
            "switch",
            "comptime",
            "async",
            "await",
        };
        for (const std::string_view Kw : CommonKeywords)
        {
            if (SeenLabels.insert(std::string(Kw)).second)
            {
                Out.push_back(CompletionCandidate{CompletionCandidate::Kind::Keyword, std::string(Kw), "keyword", std::string(Kw), false, false, false});
            }
        }
        return Out;
    }

    std::expected<std::optional<SignatureHelpResult>, QueryCancelStatus> AnalysisSnapshot::signatureHelp(const FilePosition& Pos, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        if (Data == nullptr)
        {
            return std::nullopt;
        }
        const std::string Key = VirtualFileSystem::normalizePath(Pos.CanonicalPath);
        const auto InfoIt = Data->FileInfo.find(Key);
        const auto PIt = Data->PathToPackage.find(Key);
        if (InfoIt == Data->FileInfo.end() || PIt == Data->PathToPackage.end() || InfoIt->second.Doc.Utf8Text == nullptr)
        {
            return std::nullopt;
        }
        const auto EIt = Data->PackagesByName.find(PIt->second);
        if (EIt == Data->PackagesByName.end() || EIt->second.Outcome.Snapshot == nullptr)
        {
            return std::nullopt;
        }
        const auto& Pkg = *EIt->second.Outcome.Snapshot;
        const auto& Session = Pkg.session();
        const auto& Info = InfoIt->second;
        const std::string& Text = *Info.Doc.Utf8Text;

        // Scan backwards in RawTokens from Pos.ByteOffset to find the innermost unclosed `callee(...)` call!
        int Depth = 0;
        std::optional<std::size_t> OpenParenIdx;
        std::uint32_t ActiveArgIdx = 0U;
        std::vector<frontend::ast::Argument> SyntheticArgs;
        std::vector<sema::CheckedExprResult> SyntheticProbed;

        std::size_t CursorTokIdx = Info.RawTokens.size();
        for (std::size_t I = 0U; I < Info.RawTokens.size(); ++I)
        {
            if (Info.RawTokens[I].Kind == frontend::tokenizer::TokenKind::EndOfFile)
            {
                CursorTokIdx = I;
                break;
            }
            if (Info.RawTokens[I].Span.getBegin().getByteOffset() >= Pos.ByteOffset)
            {
                CursorTokIdx = I;
                break;
            }
        }

        for (std::size_t I = CursorTokIdx; I > 0U; --I)
        {
            const auto& Tok = Info.RawTokens[I - 1U];
            if (Tok.Kind == frontend::tokenizer::TokenKind::RParen)
            {
                ++Depth;
            }
            else if (Tok.Kind == frontend::tokenizer::TokenKind::LParen)
            {
                if (Depth == 0)
                {
                    OpenParenIdx = I - 1U;
                    break;
                }
                --Depth;
            }
            else if (Tok.Kind == frontend::tokenizer::TokenKind::Comma && Depth == 0)
            {
                ++ActiveArgIdx;
            }
        }

        if (!OpenParenIdx || *OpenParenIdx == 0U)
        {
            return std::nullopt;
        }
        const auto& CalleeTok = Info.RawTokens[*OpenParenIdx - 1U];
        if (CalleeTok.Kind != frontend::tokenizer::TokenKind::Identifier)
        {
            return std::nullopt;
        }
        const std::uint32_t CB = static_cast<std::uint32_t>(CalleeTok.Span.getBegin().getByteOffset());
        const std::uint32_t CE = static_cast<std::uint32_t>(CalleeTok.Span.getEnd().getByteOffset());
        if (CE > Text.size())
        {
            return std::nullopt;
        }
        const std::string CalleeName = Text.substr(CB, CE - CB);

        // Extract typed prefix arguments before cursor (for named-arg labels and literal types!).
        {
            std::size_t ArgStart = *OpenParenIdx + 1U;
            int InnerDepth = 0;
            auto PushArgSlice = [&](std::size_t StartIdx, std::size_t EndIdx)
            {
                if (StartIdx >= EndIdx)
                {
                    return;
                }
                frontend::ast::Argument Arg;
                Arg.Span = core::SourceRange(Info.RawTokens[StartIdx].Span.getBegin(), Info.RawTokens[EndIdx - 1U].Span.getEnd());
                sema::CheckedExprResult Probe;
                // Detect `label = expr`
                std::size_t ValStart = StartIdx;
                if (StartIdx + 1U < EndIdx && Info.RawTokens[StartIdx].Kind == frontend::tokenizer::TokenKind::Identifier && Info.RawTokens[StartIdx + 1U].Kind == frontend::tokenizer::TokenKind::Assign)
                {
                    const auto LS = Info.RawTokens[StartIdx].Span;
                    const std::string Lbl = Text.substr(LS.getBegin().getByteOffset(), LS.getEnd().getByteOffset() - LS.getBegin().getByteOffset());
                    Arg.Label = frontend::ast::DeclName{core::NamePool::instance().intern(Lbl), LS};
                    ValStart = StartIdx + 2U;
                }
                if (ValStart < EndIdx)
                {
                    const auto K = Info.RawTokens[ValStart].Kind;
                    if (K == frontend::tokenizer::TokenKind::IntegerLiteral)
                    {
                        Probe.Type = hir::TypeTable::builtin(hir::BuiltinType::I32);
                    }
                    else if (K == frontend::tokenizer::TokenKind::FloatLiteral)
                    {
                        Probe.Type = hir::TypeTable::builtin(hir::BuiltinType::F64);
                    }
                    else if (K == frontend::tokenizer::TokenKind::StringLiteral)
                    {
                        Probe.Type = const_cast<sema::SemaSession&>(Session).typeTable().builtinString();
                    }
                    else if (K == frontend::tokenizer::TokenKind::KwTrue || K == frontend::tokenizer::TokenKind::KwFalse)
                    {
                        Probe.Type = hir::TypeTable::builtin(hir::BuiltinType::Bool);
                    }
                }
                SyntheticArgs.push_back(Arg);
                SyntheticProbed.push_back(Probe);
            };
            std::size_t CallEndLimit = Info.RawTokens.size();
            for (std::size_t I = *OpenParenIdx + 1U; I < CallEndLimit; ++I)
            {
                const auto K = Info.RawTokens[I].Kind;
                if (K == frontend::tokenizer::TokenKind::EndOfFile)
                {
                    PushArgSlice(ArgStart, I);
                    ArgStart = I;
                    break;
                }
                if (K == frontend::tokenizer::TokenKind::LParen || K == frontend::tokenizer::TokenKind::LBracket)
                {
                    ++InnerDepth;
                }
                else if (K == frontend::tokenizer::TokenKind::RParen || K == frontend::tokenizer::TokenKind::RBracket)
                {
                    if (InnerDepth == 0)
                    {
                        PushArgSlice(ArgStart, I);
                        ArgStart = I;
                        break;
                    }
                    --InnerDepth;
                }
                else if (K == frontend::tokenizer::TokenKind::Comma && InnerDepth == 0)
                {
                    PushArgSlice(ArgStart, I);
                    ArgStart = I + 1U;
                }
            }
            if (ArgStart < CursorTokIdx && ArgStart < Info.RawTokens.size() && Info.RawTokens[ArgStart].Kind != frontend::tokenizer::TokenKind::RParen && Info.RawTokens[ArgStart].Kind != frontend::tokenizer::TokenKind::EndOfFile)
            {
                PushArgSlice(ArgStart, CursorTokIdx);
            }
        }

        // Gather overload candidates matching CalleeTok via resolveDefsAtPosition.
        std::vector<hir::DefId> Candidates = resolveDefsAtPosition(Pkg, Info, CB);
        // Filter to callable declarations.
        std::erase_if(Candidates, [&](hir::DefId D)
                      {
                          const auto* H = Session.findLoadedDeclHeader(D);
                          return H == nullptr || (H->Kind != sema::SemDeclKind::Function && H->Kind != sema::SemDeclKind::Method && H->Kind != sema::SemDeclKind::Constructor);
                      });
        if (Candidates.empty())
        {
            return std::nullopt;
        }

        // Observe candidate resolution with sema::CallBindingObserver!
        class SigHelpObserver final : public sema::CallBindingObserver
        {
            public:
                SigHelpObserver(const sema::SemaSession& Session, std::uint32_t ActiveArgIndex)
                    : Session(Session),
                      ActiveArgIndex(ActiveArgIndex)
                {
                }

                void onCandidate(std::uint32_t Ordinal, hir::DefId Decl, const sema::SemSignatureDetail& Signature, std::span<const sema::CallArgumentBinding> Bindings, std::optional<std::uint32_t> NextParameter) override
                {
                    SignatureCandidate Cand;
                    if (const auto* Hdr = Session.findLoadedDeclHeader(Decl); Hdr != nullptr)
                    {
                        Cand.Label = renderDeclSignature(Session, *Hdr);
                    }
                    for (const auto& P : Signature.Params)
                    {
                        std::string PLabel;
                        if (!P.IsAnonymous && P.Name != core::NAME_None)
                        {
                            PLabel.append(core::NamePool::instance().text(P.Name));
                            PLabel.append(": ");
                        }
                        PLabel.append(inspect::HirTextPrinter::formatType(Session, P.Type));
                        Cand.ParameterLabels.push_back(std::move(PLabel));
                    }
                    Cand.Bindings.assign(Bindings.begin(), Bindings.end());
                    // Determine active parameter: exact binding for ActiveArgIndex if present, else NextParameter!
                    for (const auto& B : Bindings)
                    {
                        if (B.SourceArgument == ActiveArgIndex)
                        {
                            Cand.ActiveParameter = B.Parameter;
                            break;
                        }
                    }
                    if (!Cand.ActiveParameter.has_value())
                    {
                        Cand.ActiveParameter = NextParameter;
                    }
                    OrdinalToIndex[Ordinal] = static_cast<std::uint32_t>(Result.Signatures.size());
                    Result.Signatures.push_back(std::move(Cand));
                }

                void onSelection(std::uint32_t Ordinal) override
                {
                    if (const auto It = OrdinalToIndex.find(Ordinal); It != OrdinalToIndex.end())
                    {
                        Result.ActiveSignature = It->second;
                    }
                }

                SignatureHelpResult Result;

            private:
                const sema::SemaSession& Session;
                std::uint32_t ActiveArgIndex = 0U;
                std::unordered_map<std::uint32_t, std::uint32_t> OrdinalToIndex;
        };

        SigHelpObserver Observer(Session, ActiveArgIdx);
        auto& MutSession = const_cast<sema::SemaSession&>(Session);
        sema::FfiValidator Ffi(MutSession);
        sema::OverloadResolver Resolver(MutSession, Ffi);
        static_cast<void>(Resolver.resolveDirectCall(CalleeName, Candidates, SyntheticArgs, SyntheticProbed, true, core::SourceId{}, CalleeTok.Span, false, nullptr, {}, {}, nullptr, &Observer));

        if (Observer.Result.Signatures.empty())
        {
            return std::nullopt;
        }
        return Observer.Result;
    }

    std::expected<std::optional<WorkspaceEdit>, QueryCancelStatus> AnalysisSnapshot::prepareAndComputeRename(const FilePosition& Pos, std::string_view NewName, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        if (Data == nullptr || !isValidRenameIdentifier(NewName))
        {
            return std::nullopt;
        }

        // 1. Ensure target resolves to a writable source declaration (never sourceless .inkmeta!).
        auto DefLocs = gotoDefinition(Pos, Cancel);
        if (!DefLocs)
        {
            return std::unexpected(DefLocs.error());
        }
        if (DefLocs->size() != 1U || DefLocs->front().IsFromMetadataWithoutSource || !Data->Documents.contains(DefLocs->front().CanonicalPath))
        {
            return std::nullopt;
        }

        // 2. Gather all workspace references (including declaration).
        auto RefsRes = findReferences(Pos, true, Cancel);
        if (!RefsRes)
        {
            return std::unexpected(RefsRes.error());
        }
        if (RefsRes->empty())
        {
            return std::nullopt;
        }

        // 3. Build non-overlapping WorkspaceEdit + capture OriginalDocuments.
        WorkspaceEdit Edit;
        for (const auto& Loc : *RefsRes)
        {
            if (Loc.IsFromMetadataWithoutSource)
            {
                return std::nullopt;
            }
            const auto DocIt = Data->Documents.find(Loc.CanonicalPath);
            if (DocIt == Data->Documents.end() || DocIt->second.Utf8Text == nullptr)
            {
                return std::nullopt;
            }
            Edit.OriginalDocuments.try_emplace(Loc.CanonicalPath, DocIt->second);
            Edit.FileEdits[Loc.CanonicalPath].push_back(core::TextEdit{Loc.Span, std::string(NewName)});
        }

        // Sort & check non-overlapping spans per file.
        for (auto& [FilePath, FileEdits] : Edit.FileEdits)
        {
            std::sort(FileEdits.begin(), FileEdits.end(), [](const core::TextEdit& A, const core::TextEdit& B)
                      {
                          return A.Span.getBegin().getByteOffset() < B.Span.getBegin().getByteOffset();
                      });
            for (std::size_t I = 1U; I < FileEdits.size(); ++I)
            {
                if (FileEdits[I].Span.getBegin().getByteOffset() < FileEdits[I - 1U].Span.getEnd().getByteOffset())
                {
                    return std::nullopt;
                }
            }
        }

        // 4. Simulation & semantic verification (shadowing / ambiguity / re-binding check)!
        // Build edited texts in memory and compute byte-offset remapping per file.
        std::unordered_map<std::string, std::string> EditedTexts;
        for (const auto& [FilePath, FileEdits] : Edit.FileEdits)
        {
            EditedTexts[FilePath] = applyTextEditsInMemory(*Edit.OriginalDocuments.at(FilePath).Utf8Text, FileEdits);
        }

        auto MapOffsetAfterEdits = [&](const std::string& FilePath, std::uint32_t OldOffset) -> std::uint32_t
        {
            const auto It = Edit.FileEdits.find(FilePath);
            if (It == Edit.FileEdits.end())
            {
                return OldOffset;
            }
            std::int64_t Delta = 0;
            for (const auto& E : It->second)
            {
                const std::size_t B = E.Span.getBegin().getByteOffset();
                const std::size_t End = E.Span.getEnd().getByteOffset();
                if (End <= OldOffset)
                {
                    Delta += static_cast<std::int64_t>(E.Replacement.size()) - static_cast<std::int64_t>(End - B);
                }
                else
                {
                    break;
                }
            }
            return static_cast<std::uint32_t>(static_cast<std::int64_t>(OldOffset) + Delta);
        };

        // Re-check all workspace packages in topological order with the simulated edited sources in memory!
        std::unordered_map<std::string, std::shared_ptr<const workspace::CheckedPackage>> TrialChecked;
        std::unordered_map<std::string, FilePreprocInfo> TrialFileInfo;
        std::size_t BaselineErrors = 0U;
        std::size_t TrialErrors = 0U;

        for (const std::string& PkgName : Data->PackageOrder)
        {
            if (Cancel.isCancelled())
            {
                return std::unexpected(QueryCancelStatus::Cancelled);
            }
            const auto& OrigEntry = Data->PackagesByName.at(PkgName);
            for (const auto& D : OrigEntry.Outcome.Diagnostics)
            {
                if (D.effectiveSeverity() == core::DiagnosticSeverity::Error)
                {
                    ++BaselineErrors;
                }
            }

            workspace::PackageCheckRequest TrialReq = OrigEntry.CheckRequest;
            TrialReq.Target = &OrigEntry.OwnedTarget;
            TrialReq.PinnedDependencies.clear();
            for (const auto& OrigDep : OrigEntry.CheckRequest.PinnedDependencies)
            {
                if (OrigDep != nullptr)
                {
                    if (const auto TIt = TrialChecked.find(std::string(OrigDep->packageName())); TIt != TrialChecked.end())
                    {
                        TrialReq.PinnedDependencies.push_back(TIt->second);
                    }
                    else
                    {
                        TrialReq.PinnedDependencies.push_back(OrigDep);
                    }
                }
            }
            for (auto& Src : TrialReq.Node.SourceFiles)
            {
                const std::string CanP = VirtualFileSystem::normalizePath(Src.PhysicalPath.string());
                if (const auto EIt = EditedTexts.find(CanP); EIt != EditedTexts.end())
                {
                    Src.InMemoryContent = EIt->second;
                    DocumentSnapshot TrialDoc = Edit.OriginalDocuments.at(CanP);
                    TrialDoc.Utf8Text = std::make_shared<const std::string>(EIt->second);
                    // Tokenize edited file for binding verification!
                    FilePreprocInfo FInfo;
                    FInfo.CanonicalPath = CanP;
                    FInfo.PackageName = PkgName;
                    FInfo.Doc = TrialDoc;
                    FInfo.LocalSources = std::make_shared<core::SourceManager>();
                    core::CollectingDiagnosticConsumer LocalSink;
                    core::DiagnosticEngine LocalDiag(*FInfo.LocalSources);
                    core::ScopedDiagnosticConsumer SubLocal(LocalDiag, LocalSink);
                    frontend::FrontendContext Fe(*FInfo.LocalSources, LocalDiag);
                    if (auto SId = FInfo.LocalSources->tryAddSource(CanP, EIt->second); SId.has_value())
                    {
                        auto Toks = frontend::tokenizer::tokenizeSource(Fe, *SId);
                        FInfo.RawTokens.assign(Toks.tokens().begin(), Toks.tokens().end());
                    }
                    TrialFileInfo[CanP] = std::move(FInfo);
                }
            }

            auto TrialOut = workspace::WorkspaceChecker::checkPackage(TrialReq);
            for (const auto& D : TrialOut.Diagnostics)
            {
                if (D.effectiveSeverity() == core::DiagnosticSeverity::Error)
                {
                    ++TrialErrors;
                }
            }
            if (!TrialOut.Succeeded || TrialOut.Snapshot == nullptr)
            {
                return std::nullopt;
            }
            TrialChecked[PkgName] = TrialOut.Snapshot;
        }

        if (TrialErrors > BaselineErrors)
        {
            return std::nullopt;
        }

        // Verify shadow-safety:
        // (a) The renamed declaration identifier at its mapped edit span resolves uniquely to the renamed declaration;
        // (b) Every original reference at its mapped span still resolves to that exact renamed declaration (not shadowed by an inner/outer symbol named NewName!);
        // (c) Any OTHER pre-existing occurrence of `NewName` in any edited file still resolves to the SAME original declaration it resolved to before (not hijacked by our rename!).
        const auto& OrigDeclLoc = DefLocs->front();
        std::uint32_t DeclIdentOldOff = static_cast<std::uint32_t>(OrigDeclLoc.Span.getBegin().getByteOffset());
        if (const auto DeclEditsIt = Edit.FileEdits.find(OrigDeclLoc.CanonicalPath); DeclEditsIt != Edit.FileEdits.end())
        {
            for (const auto& E : DeclEditsIt->second)
            {
                if (spanContains(OrigDeclLoc.Span, static_cast<std::uint32_t>(E.Span.getBegin().getByteOffset())))
                {
                    DeclIdentOldOff = static_cast<std::uint32_t>(E.Span.getBegin().getByteOffset());
                    break;
                }
            }
        }
        const std::uint32_t MappedDeclOff = MapOffsetAfterEdits(OrigDeclLoc.CanonicalPath, DeclIdentOldOff);
        const auto& DeclPkg = *TrialChecked.at(Data->PathToPackage.at(OrigDeclLoc.CanonicalPath));
        const auto& DeclTrialInfo = TrialFileInfo.contains(OrigDeclLoc.CanonicalPath) ? TrialFileInfo.at(OrigDeclLoc.CanonicalPath) : Data->FileInfo.at(OrigDeclLoc.CanonicalPath);
        const auto NewDeclDefs = resolveDefsAtPosition(DeclPkg, DeclTrialInfo, MappedDeclOff);
        if (NewDeclDefs.size() != 1U)
        {
            return std::nullopt;
        }
        const auto NewDeclId = resolveDeclIdentity(DeclPkg.session(), NewDeclDefs.front());
        if (!NewDeclId || NewDeclId->Name != NewName)
        {
            return std::nullopt;
        }

        for (const auto& RefLoc : *RefsRes)
        {
            const std::uint32_t MappedOff = MapOffsetAfterEdits(RefLoc.CanonicalPath, static_cast<std::uint32_t>(RefLoc.Span.getBegin().getByteOffset()));
            const auto& RefPkg = *TrialChecked.at(Data->PathToPackage.at(RefLoc.CanonicalPath));
            const auto& RefTrialInfo = TrialFileInfo.contains(RefLoc.CanonicalPath) ? TrialFileInfo.at(RefLoc.CanonicalPath) : Data->FileInfo.at(RefLoc.CanonicalPath);
            const auto ResolvedDefs = resolveDefsAtPosition(RefPkg, RefTrialInfo, MappedOff);
            if (ResolvedDefs.empty())
            {
                return std::nullopt;
            }
            bool MatchedRenamed = false;
            for (const hir::DefId RDef : ResolvedDefs)
            {
                std::optional<CanonicalDeclIdentity> RId;
                const auto ROrig = RefPkg.frozenOrigins().originOfDecl(RDef);
                if (ROrig.OriginSnapshotId != 0U && ROrig.OriginSnapshotId != RefPkg.identity().SnapshotId)
                {
                    if (const auto RSnap = RefPkg.findSnapshotInClosure(ROrig.OriginSnapshotId); RSnap != nullptr)
                    {
                        RId = resolveDeclIdentity(RSnap->session(), hir::DefId{ROrig.PrimaryIndex, ROrig.SecondaryIndex});
                    }
                }
                if (!RId)
                {
                    RId = resolveDeclIdentity(RefPkg.session(), RDef);
                }
                if (RId && RId->matches(*NewDeclId))
                {
                    MatchedRenamed = true;
                    break;
                }
            }
            if (!MatchedRenamed)
            {
                return std::nullopt;
            }
            // For local variable/parameter references, verify HIR SlotRef still resolves to the exact SAME mapped LocalSlot (rejects inner-scope shadowing even when types match!).
            const auto& OrigRefPkg = *Data->PackagesByName.at(Data->PathToPackage.at(RefLoc.CanonicalPath)).Outcome.Snapshot;
            const auto BeforeSlotSpan = findHirSlotRefDeclSpan(OrigRefPkg, RefLoc.CanonicalPath, static_cast<std::uint32_t>(RefLoc.Span.getBegin().getByteOffset()));
            const auto AfterSlotSpan = findHirSlotRefDeclSpan(RefPkg, RefLoc.CanonicalPath, MappedOff);
            if (BeforeSlotSpan.has_value() != AfterSlotSpan.has_value())
            {
                return std::nullopt;
            }
            if (BeforeSlotSpan.has_value() && AfterSlotSpan.has_value())
            {
                const std::uint32_t ExpectedSlotBegin = MapOffsetAfterEdits(RefLoc.CanonicalPath, static_cast<std::uint32_t>(BeforeSlotSpan->getBegin().getByteOffset()));
                if (AfterSlotSpan->getBegin().getByteOffset() != ExpectedSlotBegin)
                {
                    return std::nullopt;
                }
            }
        }

        // Check pre-existing occurrences of `NewName` in edited files didn't change binding (e.g., outer `x` renamed to inner `y` must NOT hijack or be shadowed!).
        for (const auto& [FilePath, OrigDoc] : Edit.OriginalDocuments)
        {
            const auto& OrigInfo = Data->FileInfo.at(FilePath);
            const auto& OrigPkg = *Data->PackagesByName.at(Data->PathToPackage.at(FilePath)).Outcome.Snapshot;
            const auto& TrialPkg = *TrialChecked.at(Data->PathToPackage.at(FilePath));
            const auto& TrialInfo = TrialFileInfo.at(FilePath);
            const std::string& OrigText = *OrigDoc.Utf8Text;
            for (const auto& Tok : OrigInfo.RawTokens)
            {
                if (Tok.Kind != frontend::tokenizer::TokenKind::Identifier)
                {
                    continue;
                }
                const std::uint32_t B = static_cast<std::uint32_t>(Tok.Span.getBegin().getByteOffset());
                const std::uint32_t E = static_cast<std::uint32_t>(Tok.Span.getEnd().getByteOffset());
                if (E > OrigText.size() || std::string_view(OrigText).substr(B, E - B) != NewName)
                {
                    continue;
                }
                const auto BeforeDefs = resolveDefsAtPosition(OrigPkg, OrigInfo, B);
                const std::uint32_t MappedB = MapOffsetAfterEdits(FilePath, B);
                const auto AfterDefs = resolveDefsAtPosition(TrialPkg, TrialInfo, MappedB);
                if (BeforeDefs.size() != AfterDefs.size())
                {
                    return std::nullopt;
                }
                for (std::size_t I = 0U; I < BeforeDefs.size(); ++I)
                {
                    const auto BId = resolveDeclIdentity(OrigPkg.session(), BeforeDefs[I]);
                    const auto AId = resolveDeclIdentity(TrialPkg.session(), AfterDefs[I]);
                    if (!BId || !AId || !BId->matches(*AId))
                    {
                        return std::nullopt;
                    }
                }
            }
        }

        return Edit;
    }

    std::expected<std::vector<CodeAction>, QueryCancelStatus> AnalysisSnapshot::codeActions(std::string_view CanonicalPath, core::SourceRange Range, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        std::vector<CodeAction> Out;
        if (Data == nullptr)
        {
            return Out;
        }
        const std::string Key = VirtualFileSystem::normalizePath(CanonicalPath);
        const auto DocIt = Data->Documents.find(Key);
        if (DocIt == Data->Documents.end() || DocIt->second.Utf8Text == nullptr)
        {
            return Out;
        }
        const auto& Doc = DocIt->second;
        const std::string& Text = *Doc.Utf8Text;

        const auto DIt = Data->DiagnosticsByPath.find(Key);
        const std::vector<core::Diagnostic> EmptyDiags;
        const auto& FileDiags = (DIt != Data->DiagnosticsByPath.end()) ? DIt->second : EmptyDiags;

        // 1. Missing-import code actions verified against current snapshot's workspace packages!
        for (std::uint32_t Idx = 0U; Idx < static_cast<std::uint32_t>(FileDiags.size()); ++Idx)
        {
            const auto& D = FileDiags[Idx];
            if (!spansOverlap(D.Span, Range))
            {
                continue;
            }
            if (D.Kind == core::DiagnosticKind::SemaUndefinedSymbol && D.Span.isValid() && D.Span.getEnd().getByteOffset() <= Text.size())
            {
                const std::string MissingName = Text.substr(D.Span.getBegin().getByteOffset(), D.Span.getEnd().getByteOffset() - D.Span.getBegin().getByteOffset());
                // Search all workspace packages in this snapshot for a public declaration with MissingName!
                std::set<std::string> CandidateModules;
                for (const auto& [PkgName, Entry] : Data->PackagesByName)
                {
                    if (Entry.Outcome.Snapshot == nullptr)
                    {
                        continue;
                    }
                    const auto& Sess = Entry.Outcome.Snapshot->session();
                    const core::Name Target = core::NamePool::instance().intern(MissingName);
                    for (std::size_t M = 0U; M < Sess.moduleCount(); ++M)
                    {
                        const sema::ModuleId ModId{static_cast<std::uint32_t>(M)};
                        const auto* Mod = Sess.getModule(ModId);
                        if (Mod == nullptr || Sess.getSourceModule(ModId) == nullptr)
                        {
                            continue;
                        }
                        for (const auto& Hdr : Sess.declHeadersInModule(ModId))
                        {
                            if (Hdr.Name == Target && Hdr.Visibility == frontend::ast::VisibilityKind::Public)
                            {
                                CandidateModules.insert(std::string(Mod->canonicalPath()));
                            }
                        }
                    }
                }
                for (const std::string& ModPath : CandidateModules)
                {
                    const std::string ImportLine = "import " + ModPath + "." + MissingName + ";\n";
                    if (Text.find(ImportLine) != std::string::npos)
                    {
                        continue;
                    }
                    CodeAction Action;
                    Action.Title = "Import '" + MissingName + "' from '" + ModPath + "'";
                    Action.DiagnosticIndex = Idx;
                    Action.MachineApplicable = true;
                    Action.Edit.OriginalDocuments[Key] = Doc;
                    Action.Edit.FileEdits[Key].push_back(core::TextEdit{core::SourceRange(core::SourceLocation::fromByteOffset(0U), core::SourceLocation::fromByteOffset(0U)), ImportLine});
                    Out.push_back(std::move(Action));
                }
            }
        }

        // 2. Pluggable ink::lint code actions (Stage 8.1)!
        if (Data->CodeActionExt)
        {
            if (const auto PIt = Data->PathToPackage.find(Key); PIt != Data->PathToPackage.end())
            {
                if (const auto EIt = Data->PackagesByName.find(PIt->second); EIt != Data->PackagesByName.end() && EIt->second.Outcome.Snapshot != nullptr)
                {
                    auto Extra = Data->CodeActionExt(*EIt->second.Outcome.Snapshot, Key, Range, Doc, FileDiags);
                    for (auto& A : Extra)
                    {
                        Out.push_back(std::move(A));
                    }
                }
            }
        }

        return Out;
    }

    std::expected<std::optional<MetaExpansionView>, QueryCancelStatus> AnalysisSnapshot::expandMetaAt(const FilePosition& Pos, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        if (Data == nullptr)
        {
            return std::nullopt;
        }
        const std::string Key = VirtualFileSystem::normalizePath(Pos.CanonicalPath);
        const auto InfoIt = Data->FileInfo.find(Key);
        const auto PIt = Data->PathToPackage.find(Key);
        if (InfoIt == Data->FileInfo.end() || PIt == Data->PathToPackage.end())
        {
            return std::nullopt;
        }
        const auto EIt = Data->PackagesByName.find(PIt->second);
        if (EIt == Data->PackagesByName.end() || EIt->second.Outcome.Snapshot == nullptr)
        {
            return std::nullopt;
        }
        const auto& Pkg = *EIt->second.Outcome.Snapshot;
        const auto& Session = Pkg.session();

        const auto Defs = resolveDefsAtPosition(Pkg, InfoIt->second, Pos.ByteOffset);
        if (Defs.empty())
        {
            return std::nullopt;
        }
        const auto* Hdr = Session.findLoadedDeclHeader(Defs.front());
        if (Hdr == nullptr)
        {
            return std::nullopt;
        }

        MetaExpansionView View;
        View.ExpandedInkSource = renderDeclSignature(Session, *Hdr) + ";\n";
        if (auto Loc = resolveDeclFileLocation(Session, *Hdr))
        {
            View.Origin = std::move(*Loc);
        }
        for (const auto& Attr : Hdr->AppliedAttrs)
        {
            if (const auto* AttrHdr = Session.findLoadedDeclHeader(Attr.AttrDefId); AttrHdr != nullptr && AttrHdr->Name != core::NAME_None)
            {
                View.AppliedDecorators.emplace_back(core::NamePool::instance().text(AttrHdr->Name));
            }
        }
        // Build expansion chain frames!
        for (std::size_t I = 0U; I < Hdr->Origin.ExpansionChain.size(); ++I)
        {
            const auto& Pt = Hdr->Origin.ExpansionChain[I];
            ExpansionFrame Frame;
            switch (Pt.Kind)
            {
            case sema::ExpansionPointKind::ComptimeForIter:
                Frame.Kind = "comptime_for";
                break;
            case sema::ExpansionPointKind::Splice:
                Frame.Kind = "quote_splice";
                break;
            case sema::ExpansionPointKind::DecoratorGen:
                Frame.Kind = "decorator_gen";
                break;
            case sema::ExpansionPointKind::PackExpansion:
                Frame.Kind = "pack_expansion";
                break;
            default:
                Frame.Kind = "expansion";
                break;
            }
            if (I > 0U)
            {
                Frame.Parent = static_cast<std::uint32_t>(I - 1U);
            }
            Frame.OutputOrdinal = Pt.OutputOrdinal;
            if (const auto* Mod = Session.getModule(Pt.OriginModule); Mod != nullptr)
            {
                Frame.HygieneModule = std::string(Mod->canonicalPath());
            }
            View.Frames.push_back(std::move(Frame));
        }
        if (View.Frames.empty())
        {
            ExpansionFrame RootFrame;
            RootFrame.Kind = "source";
            if (const auto* Mod = Session.getModule(sema::ModuleId{Hdr->Def.ModuleIndex}); Mod != nullptr)
            {
                RootFrame.HygieneModule = std::string(Mod->canonicalPath());
            }
            RootFrame.UseSite = View.Origin;
            View.Frames.push_back(std::move(RootFrame));
        }
        View.Mappings.push_back(ExpansionMapping{core::SourceRange(core::SourceLocation::fromByteOffset(0U), core::SourceLocation::fromByteOffset(static_cast<std::uint32_t>(View.ExpandedInkSource.size()))), static_cast<std::uint32_t>(View.Frames.size() - 1U)});
        return View;
    }

    std::expected<std::optional<LayoutInspectionView>, QueryCancelStatus> AnalysisSnapshot::inspectLayoutAt(const FilePosition& Pos, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        if (Data == nullptr)
        {
            return std::nullopt;
        }
        const std::string Key = VirtualFileSystem::normalizePath(Pos.CanonicalPath);
        const auto InfoIt = Data->FileInfo.find(Key);
        const auto PIt = Data->PathToPackage.find(Key);
        if (InfoIt == Data->FileInfo.end() || PIt == Data->PathToPackage.end())
        {
            return std::nullopt;
        }
        const auto EIt = Data->PackagesByName.find(PIt->second);
        if (EIt == Data->PackagesByName.end() || EIt->second.Outcome.Snapshot == nullptr)
        {
            return std::nullopt;
        }
        const auto& Pkg = *EIt->second.Outcome.Snapshot;
        const auto& Session = Pkg.session();

        const auto Defs = resolveDefsAtPosition(Pkg, InfoIt->second, Pos.ByteOffset);
        if (Defs.empty())
        {
            return std::nullopt;
        }
        const auto* Hdr = Session.findLoadedDeclHeader(Defs.front());
        if (Hdr == nullptr)
        {
            return std::nullopt;
        }

        hir::TypeId TargetType;
        if (const auto Nom = Session.typeTable().findNominal(Hdr->Def); Nom.has_value())
        {
            TargetType = *Nom;
        }
        else if (const auto* Alias = Session.findTypeAliasDetail(Hdr->Def); Alias != nullptr)
        {
            TargetType = Alias->ResolvedTargetType;
        }
        else if (const auto* Var = Session.findVarDetail(Hdr->Def); Var != nullptr)
        {
            TargetType = Var->Type;
        }
        if (!TargetType.valid())
        {
            return std::nullopt;
        }

        const hir::TypeLayout* Layout = Session.findComputedLayout(TargetType);
        if (Layout == nullptr)
        {
            return std::nullopt;
        }

        LayoutInspectionView View;
        View.TypeName = inspect::HirTextPrinter::formatType(Session, TargetType);
        View.ByteSize = Layout->ByteSize;
        View.ByteAlign = Layout->ByteAlign;
        View.RequiredAlign = Layout->RequiredAlign;
        View.IsPacked = Layout->IsPacked;
        View.IsReprC = Layout->IsReprC;
        View.IsFfiSafe = Session.findFfiSafety(TargetType).value_or(false);

        const auto* NomInfo = Session.layoutTable().findNominalInfo(TargetType);
        for (std::size_t I = 0U; I < Layout->Fields.size(); ++I)
        {
            LayoutInspectionView::FieldView Fv;
            const auto& FL = Layout->Fields[I];
            Fv.ByteOffset = FL.ByteOffset;
            Fv.ByteSize = FL.ByteSize;
            Fv.EffectiveAlign = FL.EffectiveAlign;
            if (NomInfo != nullptr && I < NomInfo->Fields.size())
            {
                const auto& NF = NomInfo->Fields[I];
                if (const auto* FHdr = Session.findLoadedDeclHeader(NF.FieldDef); FHdr != nullptr && FHdr->Name != core::NAME_None)
                {
                    Fv.Name = std::string(core::NamePool::instance().text(FHdr->Name));
                }
                Fv.TypeName = inspect::HirTextPrinter::formatType(Session, NF.FieldType);
            }
            View.Fields.push_back(std::move(Fv));
        }
        return View;
    }

    std::expected<std::optional<std::string>, QueryCancelStatus> AnalysisSnapshot::viewHirAt(const FilePosition& Pos, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        if (Data == nullptr)
        {
            return std::nullopt;
        }
        const std::string Key = VirtualFileSystem::normalizePath(Pos.CanonicalPath);
        const auto PIt = Data->PathToPackage.find(Key);
        if (PIt == Data->PathToPackage.end())
        {
            return std::nullopt;
        }
        const auto EIt = Data->PackagesByName.find(PIt->second);
        if (EIt == Data->PackagesByName.end() || EIt->second.Outcome.Snapshot == nullptr)
        {
            return std::nullopt;
        }
        const auto& Pkg = *EIt->second.Outcome.Snapshot;
        const auto& Session = Pkg.session();

        const hir::HirFuncBody* BestBody = nullptr;
        std::uint32_t BestSpanLen = UINT32_MAX;
        for (const std::string& ModPath : Pkg.modulePaths())
        {
            const auto* HirMod = Pkg.findHirModule(ModPath);
            if (HirMod == nullptr)
            {
                continue;
            }
            for (const hir::HirFuncBody* Body : HirMod->functions())
            {
                if (Body == nullptr || !Body->Source.valid())
                {
                    continue;
                }
                const auto Buf = Session.context().sourceManager().findSource(Body->Source);
                if (Buf == nullptr || VirtualFileSystem::normalizePath(Buf->name()) != Key)
                {
                    continue;
                }
                const auto* Hdr = Session.findLoadedDeclHeader(Body->OwnerDef);
                if (Hdr != nullptr && spanContains(Hdr->Origin.Span, Pos.ByteOffset))
                {
                    const std::uint32_t Len = static_cast<std::uint32_t>(Hdr->Origin.Span.getEnd().getByteOffset() - Hdr->Origin.Span.getBegin().getByteOffset());
                    if (Len <= BestSpanLen)
                    {
                        BestSpanLen = Len;
                        BestBody = Body;
                    }
                }
            }
        }
        if (BestBody == nullptr)
        {
            return std::nullopt;
        }
        inspect::HirPrintOptions PrintOpts;
        PrintOpts.IncludeSpans = true;
        return inspect::HirTextPrinter::printFunctionBody(Session, *BestBody, PrintOpts);
    }

    std::expected<std::vector<core::TextEdit>, QueryCancelStatus> AnalysisSnapshot::formatFile(std::string_view CanonicalPath, std::optional<core::SourceRange> Range, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        if (Data == nullptr)
        {
            return std::vector<core::TextEdit>{};
        }
        const std::string Key = VirtualFileSystem::normalizePath(CanonicalPath);
        const auto DocIt = Data->Documents.find(Key);
        if (DocIt == Data->Documents.end() || DocIt->second.Utf8Text == nullptr)
        {
            return std::vector<core::TextEdit>{};
        }
        core::SourceManager FmtSources;
        core::CollectingDiagnosticConsumer FmtSink;
        core::DiagnosticEngine FmtDiag(FmtSources);
        core::ScopedDiagnosticConsumer SubFmt(FmtDiag, FmtSink);
        auto SrcId = FmtSources.tryAddSource(Key, *DocIt->second.Utf8Text);
        if (!SrcId)
        {
            return std::vector<core::TextEdit>{};
        }
        fmt::FormatConfig Cfg;
        if (const auto Disc = fmt::SourceFormatter::discoverConfigFile(Key); Disc.has_value())
        {
            if (auto Loaded = fmt::SourceFormatter::loadConfig(*Disc); Loaded.has_value())
            {
                Cfg = std::move(*Loaded);
            }
        }
        fmt::SourceFormatter Formatter(Cfg);
        const auto Res = Formatter.formatSource(FmtSources, FmtDiag, *SrcId, Range);
        if (!Res.Succeeded)
        {
            return std::vector<core::TextEdit>{};
        }
        return Res.Edits;
    }
} // namespace ink::toolchain::ide
