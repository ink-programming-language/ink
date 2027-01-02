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
#include "ink/frontend/ast/ast_type.h"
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
#include "ink/lexical/identifier.h"
#include "ink/sema/check/overload_resolver.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/resolve/operator_protocol.h"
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
#include <cctype>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>
#include <tuple>
#include <unordered_set>

namespace ink::toolchain::ide
{
    namespace
    {
        bool spanContains(core::SourceRange Span, std::size_t ByteOffset) noexcept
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
            return docgen::renderDeclSignature(Session, Hdr, docgen::DeclSignatureStyle::Ide);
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

        std::optional<std::uint16_t> classifyKeywordOrLiteral(frontend::tokenizer::TokenKind Kind) noexcept
        {
            using TK = frontend::tokenizer::TokenKind;
            if (Kind == TK::IntegerLiteral || Kind == TK::FloatLiteral)
            {
                return static_cast<std::uint16_t>(SemanticTokenType::Number);
            }
            if (Kind == TK::StringLiteral || Kind == TK::CharLiteral)
            {
                return static_cast<std::uint16_t>(SemanticTokenType::String);
            }
            if (frontend::tokenizer::isKeyword(Kind))
            {
                return static_cast<std::uint16_t>(SemanticTokenType::Keyword);
            }
            return std::nullopt;
        }

        std::uint16_t classifyDeclKind(sema::SemDeclKind Kind) noexcept
        {
            switch (Kind)
            {
            case sema::SemDeclKind::Module:
                return static_cast<std::uint16_t>(SemanticTokenType::Namespace);
            case sema::SemDeclKind::TypeAlias:
                return static_cast<std::uint16_t>(SemanticTokenType::Type);
            case sema::SemDeclKind::Class:
                return static_cast<std::uint16_t>(SemanticTokenType::Class);
            case sema::SemDeclKind::Enum:
                return static_cast<std::uint16_t>(SemanticTokenType::Enum);
            case sema::SemDeclKind::Interface:
                return static_cast<std::uint16_t>(SemanticTokenType::Interface);
            case sema::SemDeclKind::Struct:
            case sema::SemDeclKind::Union:
                return static_cast<std::uint16_t>(SemanticTokenType::Struct);
            case sema::SemDeclKind::TemplateParam:
                return static_cast<std::uint16_t>(SemanticTokenType::TypeParameter);
            case sema::SemDeclKind::Param:
                return static_cast<std::uint16_t>(SemanticTokenType::Parameter);
            case sema::SemDeclKind::LocalVar:
            case sema::SemDeclKind::GlobalVar:
                return static_cast<std::uint16_t>(SemanticTokenType::Variable);
            case sema::SemDeclKind::Field:
            case sema::SemDeclKind::StaticField:
                return static_cast<std::uint16_t>(SemanticTokenType::Property);
            case sema::SemDeclKind::EnumVariant:
                return static_cast<std::uint16_t>(SemanticTokenType::EnumMember);
            case sema::SemDeclKind::Function:
                return static_cast<std::uint16_t>(SemanticTokenType::Function);
            case sema::SemDeclKind::Method:
            case sema::SemDeclKind::Constructor:
            case sema::SemDeclKind::DeinitMethod:
                return static_cast<std::uint16_t>(SemanticTokenType::Method);
            case sema::SemDeclKind::Attribute:
            case sema::SemDeclKind::Decorator:
                return static_cast<std::uint16_t>(SemanticTokenType::Macro);
            default:
                return static_cast<std::uint16_t>(SemanticTokenType::Variable);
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
            return lexical::normalizeIdentifierSegment(Name).has_value();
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

        struct ResolvedFileContext
        {
                std::string Key;
                const FilePreprocInfo* Info = nullptr;
                const AnalyzedPackageEntry* Entry = nullptr;
                const workspace::CheckedPackage* Snapshot = nullptr;
        };

        template <typename SnapshotDataT>
        ResolvedFileContext lookupFileContext(const SnapshotDataT* Data, std::string_view CanonicalPath)
        {
            ResolvedFileContext Ctx;
            if (Data == nullptr)
            {
                return Ctx;
            }
            Ctx.Key = VirtualFileSystem::normalizePath(CanonicalPath);
            if (const auto InfoIt = Data->FileInfo.find(Ctx.Key); InfoIt != Data->FileInfo.end())
            {
                Ctx.Info = &InfoIt->second;
            }
            if (const auto PIt = Data->PathToPackage.find(Ctx.Key); PIt != Data->PathToPackage.end())
            {
                if (const auto EIt = Data->PackagesByName.find(PIt->second); EIt != Data->PackagesByName.end())
                {
                    Ctx.Entry = &EIt->second;
                    Ctx.Snapshot = EIt->second.Outcome.Snapshot.get();
                }
            }
            return Ctx;
        }

        struct CompletionCollector
        {
                std::vector<CompletionCandidate> Items;
                std::unordered_set<std::string> SeenLabels;

                void add(const sema::SemaSession& Session, const sema::SemDeclHeader& Hdr, bool IsMember = false, bool FromExtend = false)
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
                    Cand.IsMemberCompletion = IsMember;
                    Items.push_back(std::move(Cand));
                }
        };

        struct MemberCompletionSite
        {
                std::size_t DotIndex;
                std::size_t AfterName;
        };

        std::optional<MemberCompletionSite> findMemberCompletionSite(const FilePreprocInfo& Info, std::uint32_t Offset)
        {
            using frontend::tokenizer::TokenKind;
            const auto& Tokens = Info.RawTokens;
            for (std::size_t I = 1; I < Tokens.size(); ++I)
            {
                const auto& Dot = Tokens[I];
                if (Dot.Kind != TokenKind::Dot || Dot.Span.getEnd().getByteOffset() > Offset)
                {
                    continue;
                }
                const auto Next = I + 1;
                const bool OnName = Next < Tokens.size() && spanContains(Tokens[Next].Span, Offset) && (Tokens[Next].Kind == TokenKind::Identifier || frontend::tokenizer::isKeyword(Tokens[Next].Kind));
                if (OnName || Dot.Span.getEnd().getByteOffset() == Offset)
                {
                    return MemberCompletionSite{I, Next + (OnName ? 1U : 0U)};
                }
            }
            return std::nullopt;
        }

        bool matchesMemberKind(const sema::SemDeclHeader& Hdr, bool IsType)
        {
            using sema::SemDeclKind;
            switch (Hdr.Kind)
            {
            case SemDeclKind::Method:
                return Hdr.IsStatic == IsType && sema::findProtocolMethod(core::NamePool::instance().text(Hdr.Name)) == sema::ProtocolMethod::Count;
            case SemDeclKind::Field:
                return !IsType;
            case SemDeclKind::StaticField:
            case SemDeclKind::EnumVariant:
            case SemDeclKind::Struct:
            case SemDeclKind::Class:
            case SemDeclKind::Union:
            case SemDeclKind::Enum:
            case SemDeclKind::Interface:
            case SemDeclKind::TypeAlias:
                return IsType;
            default:
                return false;
            }
        }

        class MemberCompletionObserver final : public sema::MemberBindingObserver
        {
            public:
                MemberCompletionObserver(const std::string& Path, std::size_t Offset, CompletionCollector& Out)
                    : Path(Path),
                      Offset(Offset),
                      Out(Out)
                {
                }

                void onMemberLookup(const sema::SemaSession& Session, const sema::MemberLookup& Lookup) override
                {
                    collect(Session, Lookup, true);
                }

                void collect(const sema::SemaSession& Session, const sema::MemberLookup& Lookup, bool CanLoad)
                {
                    if (!Lookup.Operator.isValid() || Lookup.Operator.getByteOffset() != Offset)
                    {
                        return;
                    }
                    const auto Buf = Session.context().sourceManager().findSource(Lookup.Source);
                    if (Buf == nullptr || VirtualFileSystem::normalizePath(Buf->name()) != Path)
                    {
                        return;
                    }
                    if (Lookup.Namespace.valid())
                    {
                        auto* Module = Session.getModule(Lookup.Namespace);
                        // Metadata exports are lazy. Only the private check may populate them.
                        if (Module == nullptr || (!CanLoad && Module->isLoadedFromMetadata()))
                        {
                            return;
                        }
                        if (const auto Exports = Module->allExportedDecls())
                        {
                            for (const auto Def : *Exports)
                            {
                                if (const auto Header = Module->loadDeclHeader(Def); Header && *Header != nullptr)
                                {
                                    Out.add(Session, **Header, true);
                                }
                            }
                            Matched = true;
                        }
                        return;
                    }
                    if (!Lookup.ReceiverType.valid())
                    {
                        return;
                    }
                    Matched = true;
                    const auto AddMembers = [&](hir::DefId Owner, bool FromExtend)
                    {
                        const sema::ModuleId Module{Owner.ModuleIndex};
                        for (const auto& Hdr : Session.declHeadersInModule(Module))
                        {
                            if (Hdr.OwnerDef != Owner || (Module != Lookup.FromModule && Hdr.Visibility != frontend::ast::VisibilityKind::Public))
                            {
                                continue;
                            }
                            if (matchesMemberKind(Hdr, Lookup.IsType))
                            {
                                Out.add(Session, Hdr, true, FromExtend);
                            }
                        }
                    };
                    auto Type = Lookup.ReceiverType;
                    while (Type.valid())
                    {
                        const auto Def = Session.typeTable().get(Type).NominalDef;
                        if (!Def.valid())
                        {
                            break;
                        }
                        AddMembers(Def, false);
                        const auto* Layout = Session.layoutTable().findNominalInfo(Type);
                        if (Layout == nullptr || Layout->DirectBaseType == Type)
                        {
                            break;
                        }
                        Type = Layout->DirectBaseType;
                    }
                    for (const auto ExtDef : Session.extendRegistry().loadedVisibleExtensionsFor(Lookup.FromModule, std::nullopt))
                    {
                        const auto* Ext = Session.findValidatedExtend(ExtDef);
                        if (Ext != nullptr && Ext->ConcreteTargetType == Lookup.ReceiverType)
                        {
                            AddMembers(ExtDef, true);
                        }
                    }
                }

                bool Matched = false;

            private:
                const std::string& Path;
                std::size_t Offset;
                CompletionCollector& Out;
        };

        // Check only a private copy of the active package. A missing name may prevent parsing
        // altogether, and a partial name may fail checking before a snapshot can be published.
        std::expected<void, QueryCancelStatus> completeMember(const ResolvedFileContext& Ctx, MemberCompletionSite Site, CompletionCollector& Out, CancellationToken Cancel)
        {
            using frontend::tokenizer::TokenKind;
            const auto& Info = *Ctx.Info;
            const auto& Tokens = Info.RawTokens;
            const auto& Dot = Tokens[Site.DotIndex];
            const auto Offset = Dot.Span.getBegin().getByteOffset();
            if (std::ranges::any_of(Info.InactiveRanges, [&](const auto& Range)
                                    {
                                        return spanContains(Range, Offset);
                                    }))
            {
                return {};
            }
            MemberCompletionObserver Observer(Ctx.Key, Offset, Out);
            if (Ctx.Snapshot != nullptr)
            {
                for (const auto& Lookup : Ctx.Entry->MemberLookups)
                {
                    Observer.collect(Ctx.Snapshot->session(), Lookup, false);
                }
                if (Observer.Matched)
                {
                    return {};
                }
            }
            auto Request = Ctx.Entry->CheckRequest;
            Request.Target = &Ctx.Entry->OwnedTarget;
            Request.Cancel = Cancel;
            Request.MemberObserver = &Observer;
            for (auto& Source : Request.Node.SourceFiles)
            {
                if (VirtualFileSystem::normalizePath(core::pathToUtf8(Source.PhysicalPath).value_or("")) != Ctx.Key)
                {
                    continue;
                }
                const auto& Last = Tokens[Site.AfterName - 1];
                const auto End = Last.Span.getEnd().getByteOffset();
                const auto Next = Site.AfterName < Tokens.size() ? Tokens[Site.AfterName].Kind : TokenKind::EndOfFile;
                std::string Text = *Info.Doc.Utf8Text;
                // Keep valid names in qualified paths. A partial name such as "is" in
                // "isOpen" needs a suffix so the parser treats it as an identifier.
                std::string Insert = Last.Kind == TokenKind::Identifier ? "" : "inkCompletion";
                const bool NextLine = Next != TokenKind::EndOfFile && Text.find('\n', End) < Tokens[Site.AfterName].Span.getBegin().getByteOffset();
                if (Next == TokenKind::EndOfFile || Next == TokenKind::RBrace || (NextLine && Next != TokenKind::Semicolon && Next != TokenKind::Dot && Next != TokenKind::LParen))
                {
                    Insert += ';';
                }
                if (Next == TokenKind::EndOfFile)
                {
                    const auto Braces = std::ranges::count(Tokens, TokenKind::LBrace, &frontend::tokenizer::Token::Kind) - std::ranges::count(Tokens, TokenKind::RBrace, &frontend::tokenizer::Token::Kind);
                    if (Braces > 0)
                    {
                        Insert.append(static_cast<std::size_t>(Braces), '}');
                    }
                }
                Text.insert(End, Insert);
                Source.InMemoryContent = std::move(Text);
                // A partial name may remain unresolved. Keep only the observed candidates.
                const auto Trial = workspace::WorkspaceChecker::checkPackage(Request);
                if (Trial.Cancelled || Cancel.isCancelled())
                {
                    return std::unexpected(QueryCancelStatus::Cancelled);
                }
                break;
            }
            return {};
        }

        std::optional<FileLocation> resolveOriginDeclLocation(const workspace::CheckedPackage& Pkg, hir::DefId Def)
        {
            const auto& Session = Pkg.session();
            const auto* Hdr = Session.findLoadedDeclHeader(Def);
            if (Hdr == nullptr)
            {
                return std::nullopt;
            }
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
                            return Loc;
                        }
                    }
                }
            }
            return resolveDeclFileLocation(Session, *Hdr);
        }

        std::optional<CanonicalDeclIdentity> resolveOriginDeclIdentity(const workspace::CheckedPackage& Pkg, hir::DefId Def)
        {
            const auto Origin = Pkg.frozenOrigins().originOfDecl(Def);
            if (Origin.OriginSnapshotId != 0U && Origin.OriginSnapshotId != Pkg.identity().SnapshotId)
            {
                if (const auto OrigSnap = Pkg.findSnapshotInClosure(Origin.OriginSnapshotId); OrigSnap != nullptr)
                {
                    if (auto Id = resolveDeclIdentity(OrigSnap->session(), hir::DefId{Origin.PrimaryIndex, Origin.SecondaryIndex}))
                    {
                        return Id;
                    }
                }
            }
            return resolveDeclIdentity(Pkg.session(), Def);
        }

        const hir::HirFuncBody* findEnclosingFunction(const workspace::CheckedPackage& Pkg, std::string_view NormalizedPath, std::uint32_t ByteOffset)
        {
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
                    if (Body == nullptr)
                    {
                        continue;
                    }
                    if (!NormalizedPath.empty())
                    {
                        if (!Body->Source.valid())
                        {
                            continue;
                        }
                        const auto Buf = Session.context().sourceManager().findSource(Body->Source);
                        if (Buf == nullptr || VirtualFileSystem::normalizePath(Buf->name()) != NormalizedPath)
                        {
                            continue;
                        }
                    }
                    const auto* Hdr = Session.findLoadedDeclHeader(Body->OwnerDef);
                    if (Hdr != nullptr && spanContains(Hdr->Origin.Span, ByteOffset))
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
            return BestBody;
        }
    } // namespace

    std::uint64_t AnalysisSnapshot::generation() const noexcept
    {
        return Data != nullptr ? Data->Generation : 0U;
    }

    bool AnalysisSnapshot::isWorkspaceMode() const noexcept
    {
        return Data != nullptr && Data->IsWorkspaceMode;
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
        const auto Ctx = lookupFileContext(Data.get(), ConsumerPath);
        if (Ctx.Entry == nullptr)
        {
            return Out;
        }
        std::set<std::string> Unique;
        for (const auto& Obs : Ctx.Entry->ResourceObservations)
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
        const auto AttachMetadataPreview = [&](const workspace::CheckedPackage* Pkg, FileLocation& Loc)
        {
            if (!Loc.IsFromMetadataWithoutSource || Pkg == nullptr)
            {
                return;
            }
            const auto& Session = Pkg->session();
            const sema::SemDeclHeader* Best = nullptr;
            for (std::size_t M = 0U; M < Session.moduleCount(); ++M)
            {
                const sema::ModuleId ModId{static_cast<std::uint32_t>(M)};
                for (const auto& Hdr : Session.declHeadersInModule(ModId))
                {
                    if (Hdr.Origin.Source == Source && Hdr.Origin.Span == Span)
                    {
                        Best = &Hdr;
                        break;
                    }
                    if (Best == nullptr && Hdr.Origin.Source == Source && Span.isValid() && spanContains(Hdr.Origin.Span, static_cast<std::uint32_t>(Span.getBegin().getByteOffset())))
                    {
                        Best = &Hdr;
                    }
                }
                if (Best != nullptr && Best->Origin.Span == Span)
                {
                    break;
                }
            }
            if (Best != nullptr)
            {
                Loc.Preview = synthesizeSignaturePreview(Session, *Best);
                Loc.CanonicalPath = Loc.Preview->DocumentKey;
                Loc.Span = Loc.Preview->NameSpan;
            }
        };

        const std::string Key = VirtualFileSystem::normalizePath(QueryPath);
        const auto Ctx = lookupFileContext(Data.get(), Key);
        if (const auto It = Data->DiagSourcesByPath.find(Key); It != Data->DiagSourcesByPath.end() && It->second != nullptr)
        {
            if (const auto Buf = It->second->findSource(Source); Buf != nullptr)
            {
                FileLocation Loc;
                Loc.CanonicalPath = VirtualFileSystem::normalizePath(Buf->name());
                Loc.Span = Span;
                Loc.IsFromMetadataWithoutSource = !Buf->hasSourceText();
                AttachMetadataPreview(Ctx.Snapshot, Loc);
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
                    AttachMetadataPreview(Entry.Outcome.Snapshot.get(), Loc);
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
        const auto Ctx = lookupFileContext(Data.get(), CanonicalPath);
        if (Ctx.Info == nullptr || Ctx.Info->Doc.Utf8Text == nullptr)
        {
            return Out;
        }
        const auto& Info = *Ctx.Info;
        const std::string& Text = *Info.Doc.Utf8Text;
        const workspace::CheckedPackage* Pkg = Ctx.Snapshot;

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
                        Mod |= static_cast<std::uint16_t>(SemanticTokenModifier::Static);
                    }
                    if (Hdr.DecodedAttrs != nullptr && Hdr.DecodedAttrs->IsDeprecated)
                    {
                        Mod |= static_cast<std::uint16_t>(SemanticTokenModifier::Deprecated);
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
                Out.push_back(SemanticTokenSpan{Tr.Span, static_cast<std::uint16_t>(SemanticTokenType::Comment), 0U});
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
                        Out.push_back(SemanticTokenSpan{Tok.Span, static_cast<std::uint16_t>(SemanticTokenType::Variable), 0U});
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
        const auto Ctx = lookupFileContext(Data.get(), CanonicalPath);
        if (Ctx.Snapshot == nullptr)
        {
            return Out;
        }
        const std::string& Key = Ctx.Key;
        const auto& Pkg = *Ctx.Snapshot;
        const auto& Session = Pkg.session();
        const std::string_view Text = (Ctx.Info != nullptr && Ctx.Info->Doc.Utf8Text != nullptr) ? std::string_view(*Ctx.Info->Doc.Utf8Text) : std::string_view{};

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
        const auto Ctx = lookupFileContext(Data.get(), Pos.CanonicalPath);
        if (Ctx.Info == nullptr || Ctx.Snapshot == nullptr)
        {
            return std::nullopt;
        }
        const auto& Pkg = *Ctx.Snapshot;
        const auto& Session = Pkg.session();

        core::SourceRange HighlightSpan;
        const auto Defs = resolveDefsAtPosition(Pkg, *Ctx.Info, Pos.ByteOffset, &HighlightSpan);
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
        const auto Ctx = lookupFileContext(Data.get(), Pos.CanonicalPath);
        if (Ctx.Info == nullptr || Ctx.Snapshot == nullptr)
        {
            return Out;
        }
        const auto& Pkg = *Ctx.Snapshot;

        const auto Defs = resolveDefsAtPosition(Pkg, *Ctx.Info, Pos.ByteOffset);
        for (const hir::DefId Def : Defs)
        {
            if (auto Loc = resolveOriginDeclLocation(Pkg, Def))
            {
                Out.push_back(std::move(*Loc));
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
        const auto Ctx = lookupFileContext(Data.get(), Pos.CanonicalPath);
        if (Ctx.Info == nullptr || Ctx.Snapshot == nullptr)
        {
            return Out;
        }
        const auto& OriginPkg = *Ctx.Snapshot;
        const auto Defs = resolveDefsAtPosition(OriginPkg, *Ctx.Info, Pos.ByteOffset);
        if (Defs.empty())
        {
            return Out;
        }

        // Resolve canonical identity of the target symbol across the entire workspace!
        const auto TargetId = resolveOriginDeclIdentity(OriginPkg, Defs.front());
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
                    const auto CId = resolveOriginDeclIdentity(FilePkg, CDef);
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
        CompletionCollector Out;
        const auto Ctx = lookupFileContext(Data.get(), Pos.CanonicalPath);
        if (Ctx.Info == nullptr || Ctx.Entry == nullptr || Ctx.Info->Doc.Utf8Text == nullptr)
        {
            return std::move(Out.Items);
        }
        if (const auto Site = findMemberCompletionSite(*Ctx.Info, Pos.ByteOffset))
        {
            if (const auto Result = completeMember(Ctx, *Site, Out, Cancel); !Result)
            {
                return std::unexpected(Result.error());
            }
            return std::move(Out.Items);
        }
        if (Ctx.Snapshot == nullptr)
        {
            return std::move(Out.Items);
        }
        const auto& Session = Ctx.Snapshot->session();

        // Find current source module.
        sema::ModuleId CurModId;
        for (std::size_t M = 0U; M < Session.moduleCount(); ++M)
        {
            const sema::ModuleId ModId{static_cast<std::uint32_t>(M)};
            if (const auto* SrcMod = Session.getSourceModule(ModId); SrcMod != nullptr && SrcMod->sourceId().valid())
            {
                if (const auto Buf = Session.context().sourceManager().findSource(SrcMod->sourceId()); Buf != nullptr && VirtualFileSystem::normalizePath(Buf->name()) == Ctx.Key)
                {
                    CurModId = ModId;
                    break;
                }
            }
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
                            Out.add(Session, *Hdr);
                        }
                    }
                }
            }
        }

        static constexpr std::string_view AllKeywords[] = {
#define INK_KEYWORD(Name, DisplayName, Spelling) Spelling,
#include "ink/lexical/keywords.def"
#undef INK_KEYWORD
        };
        for (const std::string_view Kw : AllKeywords)
        {
            if (Out.SeenLabels.insert(std::string(Kw)).second)
            {
                Out.Items.push_back(CompletionCandidate{CompletionCandidate::Kind::Keyword, std::string(Kw), "keyword", std::string(Kw), false, false, false});
            }
        }
        return std::move(Out.Items);
    }

    std::expected<std::optional<SignatureHelpResult>, QueryCancelStatus> AnalysisSnapshot::signatureHelp(const FilePosition& Pos, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        const auto Ctx = lookupFileContext(Data.get(), Pos.CanonicalPath);
        if (Ctx.Info == nullptr || Ctx.Snapshot == nullptr || Ctx.Info->Doc.Utf8Text == nullptr)
        {
            return std::nullopt;
        }
        const auto& Pkg = *Ctx.Snapshot;
        const auto& Session = Pkg.session();
        const auto& Info = *Ctx.Info;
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
                        Probe.Type = hir::TypeTable::builtinString();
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
        sema::OverloadResolver::observeSignatureCandidates(Session, Candidates, SyntheticArgs, SyntheticProbed, Observer);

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
            TrialReq.Cancel = Cancel;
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
                const std::string CanP = VirtualFileSystem::normalizePath(core::pathToUtf8(Src.PhysicalPath).value_or(""));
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
                    if (auto Toks = frontend::tokenizer::tokenizeInMemory(CanP, EIt->second); Toks.has_value())
                    {
                        FInfo.RawTokens.assign(Toks->tokens().begin(), Toks->tokens().end());
                    }
                    TrialFileInfo[CanP] = std::move(FInfo);
                }
            }

            auto TrialOut = workspace::WorkspaceChecker::checkPackage(TrialReq);
            if (TrialOut.Cancelled)
            {
                return std::unexpected(QueryCancelStatus::Cancelled);
            }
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
                const auto RId = resolveOriginDeclIdentity(RefPkg, RDef);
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
        const auto Ctx = lookupFileContext(Data.get(), Pos.CanonicalPath);
        if (Ctx.Info == nullptr || Ctx.Snapshot == nullptr)
        {
            return std::nullopt;
        }
        const auto& Pkg = *Ctx.Snapshot;
        const auto& Session = Pkg.session();

        const auto Defs = resolveDefsAtPosition(Pkg, *Ctx.Info, Pos.ByteOffset);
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
        // Build expansion chain frames with UseSite, DefinitionSite, OutputOrdinal, and HygieneModule!
        const auto HostDefLoc = Hdr->Origin.HostDeclDef.valid() ? resolveOriginDeclLocation(Pkg, Hdr->Origin.HostDeclDef) : std::nullopt;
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
                Frame.IsCallSite = true;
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
            Frame.UseSite = View.Origin;
            if (HostDefLoc.has_value())
            {
                Frame.DefinitionSite = *HostDefLoc;
            }
            else if (const auto* OriginSrcMod = Session.getSourceModule(Pt.OriginModule); OriginSrcMod != nullptr && OriginSrcMod->sourceId().valid())
            {
                if (const auto Buf = Session.context().sourceManager().findSource(OriginSrcMod->sourceId()); Buf != nullptr && Buf->hasSourceText())
                {
                    FileLocation DefLoc;
                    DefLoc.CanonicalPath = VirtualFileSystem::normalizePath(Buf->name());
                    DefLoc.Span = Hdr->Origin.Span;
                    Frame.DefinitionSite = std::move(DefLoc);
                }
            }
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
            RootFrame.DefinitionSite = View.Origin;
            View.Frames.push_back(std::move(RootFrame));
        }

        const std::uint32_t ActiveFrameIdx = static_cast<std::uint32_t>(View.Frames.size() - 1U);
        std::ostringstream ExpandedOut;
        const auto AppendMappedLine = [&](const std::string& Line, std::uint32_t FrameIndex)
        {
            const std::uint32_t StartOff = static_cast<std::uint32_t>(ExpandedOut.str().size());
            ExpandedOut << Line << "\n";
            const std::uint32_t EndOff = static_cast<std::uint32_t>(ExpandedOut.str().size());
            View.Mappings.push_back(ExpansionMapping{core::SourceRange(core::SourceLocation::fromByteOffset(StartOff), core::SourceLocation::fromByteOffset(EndOff)), FrameIndex});
        };

        for (const std::string& DecName : View.AppliedDecorators)
        {
            AppendMappedLine("#[" + DecName + "]", ActiveFrameIdx);
        }
        if (const auto* ExpandedCont = Session.findExpandedContainer(Hdr->Def, nullptr); ExpandedCont != nullptr && !ExpandedCont->OrderedDecls.empty())
        {
            AppendMappedLine(renderDeclSignature(Session, *Hdr) + " {", ActiveFrameIdx);
            for (const hir::DefId MemberDef : ExpandedCont->OrderedDecls)
            {
                if (const auto* MHdr = Session.findLoadedDeclHeader(MemberDef); MHdr != nullptr)
                {
                    std::uint32_t MemberFrameIdx = ActiveFrameIdx;
                    if (!MHdr->Origin.ExpansionChain.empty())
                    {
                        const auto& MPt = MHdr->Origin.ExpansionChain.back();
                        ExpansionFrame MFrame;
                        MFrame.Kind = MPt.Kind == sema::ExpansionPointKind::DecoratorGen ? "decorator_gen" : (MPt.Kind == sema::ExpansionPointKind::ComptimeForIter ? "comptime_for" : (MPt.Kind == sema::ExpansionPointKind::Splice ? "quote_splice" : "expansion"));
                        MFrame.Parent = ActiveFrameIdx;
                        MFrame.OutputOrdinal = MPt.OutputOrdinal;
                        MFrame.IsCallSite = (MPt.Kind == sema::ExpansionPointKind::DecoratorGen);
                        if (auto MLoc = resolveDeclFileLocation(Session, *MHdr))
                        {
                            MFrame.UseSite = *MLoc;
                            MFrame.DefinitionSite = *MLoc;
                        }
                        if (const auto* Mod = Session.getModule(MPt.OriginModule); Mod != nullptr)
                        {
                            MFrame.HygieneModule = std::string(Mod->canonicalPath());
                        }
                        MemberFrameIdx = static_cast<std::uint32_t>(View.Frames.size());
                        View.Frames.push_back(std::move(MFrame));
                    }
                    AppendMappedLine("    " + renderDeclSignature(Session, *MHdr) + ";", MemberFrameIdx);
                }
            }
            AppendMappedLine("}", ActiveFrameIdx);
        }
        else
        {
            AppendMappedLine(renderDeclSignature(Session, *Hdr) + ";", ActiveFrameIdx);
        }
        View.ExpandedInkSource = ExpandedOut.str();
        return View;
    }

    std::expected<std::optional<LayoutInspectionView>, QueryCancelStatus> AnalysisSnapshot::inspectLayoutAt(const FilePosition& Pos, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        const auto Ctx = lookupFileContext(Data.get(), Pos.CanonicalPath);
        if (Ctx.Info == nullptr || Ctx.Snapshot == nullptr)
        {
            return std::nullopt;
        }
        const auto& Pkg = *Ctx.Snapshot;
        const auto& Session = Pkg.session();

        const auto Defs = resolveDefsAtPosition(Pkg, *Ctx.Info, Pos.ByteOffset);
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
        const auto Ctx = lookupFileContext(Data.get(), Pos.CanonicalPath);
        if (Ctx.Snapshot == nullptr)
        {
            return std::nullopt;
        }
        const auto& Pkg = *Ctx.Snapshot;
        const auto& Session = Pkg.session();

        const hir::HirFuncBody* BestBody = findEnclosingFunction(Pkg, Ctx.Key, Pos.ByteOffset);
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

    namespace
    {
        SymbolKind toSymbolKind(const sema::SemaSession& Session, const sema::SemDeclHeader& Hdr) noexcept
        {
            switch (Hdr.Kind)
            {
            case sema::SemDeclKind::Module:
            case sema::SemDeclKind::Extend:
                return SymbolKind::Module;
            case sema::SemDeclKind::Class:
            case sema::SemDeclKind::TypeAlias:
                return SymbolKind::Class;
            case sema::SemDeclKind::Struct:
            case sema::SemDeclKind::Union:
                return SymbolKind::Struct;
            case sema::SemDeclKind::Interface:
                return SymbolKind::Interface;
            case sema::SemDeclKind::Enum:
                return SymbolKind::Enum;
            case sema::SemDeclKind::EnumVariant:
                return SymbolKind::EnumMember;
            case sema::SemDeclKind::Function:
            case sema::SemDeclKind::Decorator:
            case sema::SemDeclKind::Attribute:
                return SymbolKind::Function;
            case sema::SemDeclKind::Method:
            case sema::SemDeclKind::ExplicitInterfaceImplMethod:
            case sema::SemDeclKind::InitHookMethod:
            case sema::SemDeclKind::DeinitMethod:
                return SymbolKind::Method;
            case sema::SemDeclKind::Constructor:
                return SymbolKind::Constructor;
            case sema::SemDeclKind::Field:
            case sema::SemDeclKind::StaticField:
                return SymbolKind::Field;
            case sema::SemDeclKind::GlobalVar:
            case sema::SemDeclKind::LocalVar:
                if (const auto* Var = Session.findVarDetail(Hdr.Def); Var != nullptr && Var->Mutability == frontend::ast::MutabilityKind::Const)
                {
                    return SymbolKind::Constant;
                }
                return SymbolKind::Variable;
            case sema::SemDeclKind::TemplateParam:
                return SymbolKind::TypeParameter;
            default:
                return SymbolKind::Variable;
            }
        }

        bool isOutlineDeclKind(sema::SemDeclKind Kind) noexcept
        {
            switch (Kind)
            {
            case sema::SemDeclKind::Function:
            case sema::SemDeclKind::Method:
            case sema::SemDeclKind::ExplicitInterfaceImplMethod:
            case sema::SemDeclKind::Constructor:
            case sema::SemDeclKind::InitHookMethod:
            case sema::SemDeclKind::DeinitMethod:
            case sema::SemDeclKind::GlobalVar:
            case sema::SemDeclKind::Field:
            case sema::SemDeclKind::StaticField:
            case sema::SemDeclKind::Struct:
            case sema::SemDeclKind::Class:
            case sema::SemDeclKind::Union:
            case sema::SemDeclKind::Enum:
            case sema::SemDeclKind::EnumVariant:
            case sema::SemDeclKind::Interface:
            case sema::SemDeclKind::TypeAlias:
            case sema::SemDeclKind::Extend:
            case sema::SemDeclKind::Attribute:
            case sema::SemDeclKind::Decorator:
                return true;
            default:
                return false;
            }
        }

        bool isCallableDeclKind(sema::SemDeclKind Kind) noexcept
        {
            switch (Kind)
            {
            case sema::SemDeclKind::Function:
            case sema::SemDeclKind::Method:
            case sema::SemDeclKind::ExplicitInterfaceImplMethod:
            case sema::SemDeclKind::Constructor:
            case sema::SemDeclKind::InitHookMethod:
            case sema::SemDeclKind::DeinitMethod:
                return true;
            default:
                return false;
            }
        }

        bool isNominalDeclKind(sema::SemDeclKind Kind) noexcept
        {
            switch (Kind)
            {
            case sema::SemDeclKind::Struct:
            case sema::SemDeclKind::Class:
            case sema::SemDeclKind::Union:
            case sema::SemDeclKind::Enum:
            case sema::SemDeclKind::Interface:
                return true;
            default:
                return false;
            }
        }

        bool isRangeContainedIn(core::SourceRange Inner, core::SourceRange Outer) noexcept
        {
            if (!Inner.isValid() || !Outer.isValid())
            {
                return false;
            }
            return Outer.getBegin().getByteOffset() <= Inner.getBegin().getByteOffset() && Inner.getEnd().getByteOffset() <= Outer.getEnd().getByteOffset();
        }

        core::SourceRange extractDeclSelectionSpan(const sema::SemDeclHeader& Hdr, const FilePreprocInfo* Info)
        {
            const core::SourceRange FullRange = Hdr.Origin.Span;
            core::SourceRange Candidate;
            if (Hdr.AstDecl != nullptr)
            {
                using namespace frontend::ast;
                switch (Hdr.AstDecl->getKind())
                {
                case DeclKind::Func:
                    Candidate = cast<FuncDecl>(Hdr.AstDecl)->Name.Span;
                    break;
                case DeclKind::CompositeType:
                    Candidate = cast<CompositeTypeDecl>(Hdr.AstDecl)->Name.Span;
                    break;
                case DeclKind::Interface:
                    Candidate = cast<InterfaceDecl>(Hdr.AstDecl)->Name.Span;
                    break;
                case DeclKind::TypeAlias:
                    Candidate = cast<TypeAliasDecl>(Hdr.AstDecl)->Name.Span;
                    break;
                case DeclKind::Attribute:
                    Candidate = cast<AttributeDecl>(Hdr.AstDecl)->Name.Span;
                    break;
                case DeclKind::Decorator:
                    Candidate = cast<DecoratorDecl>(Hdr.AstDecl)->Name.Span;
                    break;
                case DeclKind::Var:
                    {
                        const auto* V = cast<VarDecl>(Hdr.AstDecl);
                        for (const auto& B : V->Bindings)
                        {
                            if (B.Target != nullptr && B.Target->name() != nullptr && B.Target->name()->identifier() == Hdr.Name)
                            {
                                Candidate = B.Target->name()->Span;
                                break;
                            }
                        }
                        break;
                    }
                case DeclKind::EnumCase:
                    {
                        const auto* EC = cast<EnumCaseDecl>(Hdr.AstDecl);
                        for (const auto& Var : EC->Variants)
                        {
                            if (Var.Name.identifier() == Hdr.Name)
                            {
                                Candidate = Var.Name.Span;
                                break;
                            }
                        }
                        break;
                    }
                case DeclKind::Extend:
                    {
                        const auto* Ext = cast<ExtendDecl>(Hdr.AstDecl);
                        if (Ext->TargetType != nullptr)
                        {
                            Candidate = Ext->TargetType->getSourceRange();
                        }
                        break;
                    }
                default:
                    break;
                }
            }
            if (isRangeContainedIn(Candidate, FullRange))
            {
                return Candidate;
            }
            if (Info != nullptr && Info->Doc.Utf8Text != nullptr && Hdr.Name != core::NAME_None && FullRange.isValid())
            {
                const std::string_view Target = core::NamePool::instance().text(Hdr.Name);
                const std::string& Text = *Info->Doc.Utf8Text;
                for (const auto& Tok : Info->RawTokens)
                {
                    if (Tok.Kind != frontend::tokenizer::TokenKind::Identifier || !isRangeContainedIn(Tok.Span, FullRange))
                    {
                        continue;
                    }
                    const std::size_t B = Tok.Span.getBegin().getByteOffset();
                    const std::size_t E = Tok.Span.getEnd().getByteOffset();
                    if (E <= Text.size() && std::string_view(Text).substr(B, E - B) == Target)
                    {
                        return Tok.Span;
                    }
                }
            }
            return FullRange;
        }

        std::string displayNameForDecl(const sema::SemaSession& Session, const sema::SemDeclHeader& Hdr)
        {
            if (Hdr.Kind == sema::SemDeclKind::Extend)
            {
                if (const auto* ValExt = Session.findValidatedExtend(Hdr.Def); ValExt != nullptr && ValExt->ConcreteTargetType.valid())
                {
                    return "extend " + inspect::HirTextPrinter::formatType(Session, ValExt->ConcreteTargetType);
                }
                return "extend";
            }
            if (Hdr.Name != core::NAME_None)
            {
                return std::string(core::NamePool::instance().text(Hdr.Name));
            }
            return "<anonymous>";
        }

        std::string makeOutlineDetail(const sema::SemaSession& Session, const sema::SemDeclHeader& Hdr)
        {
            if (Hdr.Kind == sema::SemDeclKind::Field || Hdr.Kind == sema::SemDeclKind::StaticField || Hdr.Kind == sema::SemDeclKind::GlobalVar)
            {
                if (const auto* Var = Session.findVarDetail(Hdr.Def); Var != nullptr && Var->Type.valid())
                {
                    return inspect::HirTextPrinter::formatType(Session, Var->Type);
                }
            }
            if (Hdr.Kind == sema::SemDeclKind::TypeAlias)
            {
                if (const auto* Alias = Session.findTypeAliasDetail(Hdr.Def); Alias != nullptr && Alias->ResolvedTargetType.valid())
                {
                    return "= " + inspect::HirTextPrinter::formatType(Session, Alias->ResolvedTargetType);
                }
            }
            if (isCallableDeclKind(Hdr.Kind))
            {
                return renderDeclSignature(Session, Hdr);
            }
            return {};
        }

        std::optional<int> scoreWorkspaceSymbolQuery(std::string_view Name, std::string_view Query) noexcept
        {
            if (Query.empty())
            {
                return 0;
            }
            auto ToLower = [](unsigned char C) noexcept -> char
            {
                return static_cast<char>(std::tolower(C));
            };
            // Exact prefix match gets highest priority (score 0), substring gets score 1, ordered subsequence gets score 2.
            bool Prefix = Name.size() >= Query.size();
            if (Prefix)
            {
                for (std::size_t I = 0U; I < Query.size(); ++I)
                {
                    if (ToLower(static_cast<unsigned char>(Name[I])) != ToLower(static_cast<unsigned char>(Query[I])))
                    {
                        Prefix = false;
                        break;
                    }
                }
            }
            if (Prefix)
            {
                return 0;
            }
            if (Name.size() >= Query.size())
            {
                for (std::size_t Start = 0U; Start + Query.size() <= Name.size(); ++Start)
                {
                    bool Sub = true;
                    for (std::size_t J = 0U; J < Query.size(); ++J)
                    {
                        if (ToLower(static_cast<unsigned char>(Name[Start + J])) != ToLower(static_cast<unsigned char>(Query[J])))
                        {
                            Sub = false;
                            break;
                        }
                    }
                    if (Sub)
                    {
                        return 1;
                    }
                }
            }
            std::size_t QIdx = 0U;
            for (const char C : Name)
            {
                if (QIdx < Query.size() && ToLower(static_cast<unsigned char>(C)) == ToLower(static_cast<unsigned char>(Query[QIdx])))
                {
                    ++QIdx;
                }
            }
            if (QIdx == Query.size())
            {
                return 2;
            }
            return std::nullopt;
        }

        bool isAssignmentToken(frontend::tokenizer::TokenKind Kind) noexcept
        {
            using TK = frontend::tokenizer::TokenKind;
            switch (Kind)
            {
            case TK::Assign:
            case TK::PlusAssign:
            case TK::MinusAssign:
            case TK::StarAssign:
            case TK::SlashAssign:
            case TK::PercentAssign:
            case TK::AmpAssign:
            case TK::PipeAssign:
            case TK::CaretAssign:
            case TK::ShiftLeftAssign:
            case TK::ShiftRightAssign:
                return true;
            default:
                return false;
            }
        }

        hir::TypeId unwrapToNominalType(const hir::TypeTable& Types, hir::TypeId Type) noexcept
        {
            hir::TypeId Cur = Type;
            for (int Depth = 0; Depth < 16 && Cur.valid(); ++Depth)
            {
                const auto& Info = Types.get(Cur);
                if (Info.NominalDef.valid())
                {
                    return Cur;
                }
                if (Info.ElementType.valid())
                {
                    Cur = Info.ElementType;
                    continue;
                }
                break;
            }
            return {};
        }

        const frontend::ast::TranslationUnit* findAstRootForFile(const workspace::CheckedPackage* Pkg, std::string_view NormalizedPath)
        {
            if (Pkg == nullptr)
            {
                return nullptr;
            }
            const auto& Session = Pkg->session();
            for (std::size_t M = 0U; M < Session.moduleCount(); ++M)
            {
                const auto* SrcMod = Session.getSourceModule(sema::ModuleId{static_cast<std::uint32_t>(M)});
                if (SrcMod == nullptr || !SrcMod->sourceId().valid())
                {
                    continue;
                }
                const auto Buf = Session.context().sourceManager().findSource(SrcMod->sourceId());
                if (Buf != nullptr && VirtualFileSystem::normalizePath(Buf->name()) == NormalizedPath)
                {
                    return SrcMod->astRoot();
                }
            }
            return nullptr;
        }

        void collectAstRangesContaining(const frontend::ast::TranslationUnit& Tu, std::uint32_t ByteOffset, std::vector<core::SourceRange>& Out)
        {
            using namespace frontend::ast;
            auto Record = [&](core::SourceRange R)
            {
                if (spanContains(R, ByteOffset))
                {
                    Out.push_back(R);
                }
            };

            auto VisitType = [&](this auto&& SelfType, const TypeNode* Node) -> void
            {
                if (Node == nullptr || !spanContains(Node->getSourceRange(), ByteOffset))
                {
                    return;
                }
                Out.push_back(Node->getSourceRange());
                switch (Node->getKind())
                {
                case TypeKind::Pointer:
                    SelfType(cast<PointerType>(Node)->Inner);
                    break;
                case TypeKind::Reference:
                    SelfType(cast<ReferenceType>(Node)->Inner);
                    break;
                case TypeKind::Named:
                    for (const auto& Seg : cast<NamedType>(Node)->Segments)
                    {
                        Record(Seg.Span);
                        if (const auto* Nm = Seg.name())
                        {
                            Record(Nm->Span);
                        }
                    }
                    break;
                case TypeKind::Func:
                    {
                        const auto* Ft = cast<FuncType>(Node);
                        for (const auto& P : Ft->Params)
                        {
                            Record(P.Span);
                            SelfType(P.Type);
                        }
                        SelfType(Ft->ReturnType);
                        break;
                    }
                default:
                    break;
                }
            };

            auto VisitStmt = [&](this auto&& SelfStmt, const Stmt* Node, auto&& SelfExpr, auto&& SelfDecl) -> void
            {
                if (Node == nullptr || !spanContains(Node->getSourceRange(), ByteOffset))
                {
                    return;
                }
                Out.push_back(Node->getSourceRange());
                switch (Node->getKind())
                {
                case StmtKind::Block:
                    for (const Stmt* Child : cast<BlockStmt>(Node)->Statements)
                    {
                        SelfStmt(Child, SelfExpr, SelfDecl);
                    }
                    break;
                case StmtKind::SpliceBlock:
                    for (const Stmt* Child : cast<SpliceBlockStmt>(Node)->Statements)
                    {
                        SelfStmt(Child, SelfExpr, SelfDecl);
                    }
                    break;
                case StmtKind::Decl:
                    SelfDecl(cast<DeclStmt>(Node)->Declaration);
                    break;
                case StmtKind::Expr:
                    SelfExpr(cast<ExprStmt>(Node)->Expression);
                    break;
                case StmtKind::Assign:
                    {
                        const auto* A = cast<AssignStmt>(Node);
                        SelfExpr(A->Target);
                        SelfExpr(A->Value);
                        break;
                    }
                case StmtKind::If:
                    {
                        const auto* If = cast<IfStmt>(Node);
                        Record(If->Header.Span);
                        if (const Decl* D = If->Header.Init.decl())
                        {
                            SelfDecl(D);
                        }
                        for (const Stmt* S : If->Header.Init.stmts())
                        {
                            SelfStmt(S, SelfExpr, SelfDecl);
                        }
                        SelfExpr(If->Header.Condition);
                        SelfStmt(If->ThenBlock, SelfExpr, SelfDecl);
                        for (const auto& Elif : If->ElifBranches)
                        {
                            Record(Elif.Span);
                            Record(Elif.Header.Span);
                            SelfExpr(Elif.Header.Condition);
                            SelfStmt(Elif.ThenBlock, SelfExpr, SelfDecl);
                        }
                        SelfStmt(If->ElseBlock, SelfExpr, SelfDecl);
                        break;
                    }
                case StmtKind::Switch:
                    {
                        const auto* Sw = cast<SwitchStmt>(Node);
                        Record(Sw->Header.Span);
                        SelfExpr(Sw->Header.Condition);
                        for (const auto& Arm : Sw->Arms)
                        {
                            Record(Arm.Span);
                            for (const Expr* Item : Arm.CaseItems)
                            {
                                SelfExpr(Item);
                            }
                            SelfStmt(Arm.Body, SelfExpr, SelfDecl);
                        }
                        break;
                    }
                case StmtKind::While:
                    {
                        const auto* W = cast<WhileStmt>(Node);
                        SelfExpr(W->Condition);
                        SelfStmt(W->Body, SelfExpr, SelfDecl);
                        break;
                    }
                case StmtKind::DoWhile:
                    {
                        const auto* DW = cast<DoWhileStmt>(Node);
                        SelfStmt(DW->Body, SelfExpr, SelfDecl);
                        SelfExpr(DW->Condition);
                        break;
                    }
                case StmtKind::For:
                    {
                        const auto* F = cast<ForStmt>(Node);
                        Record(F->Header.Span);
                        if (const auto* Fi = F->Header.forIn())
                        {
                            if (Fi->Target != nullptr)
                            {
                                Record(Fi->Target->Span);
                            }
                            VisitType(Fi->Type);
                            SelfExpr(Fi->Iterable);
                        }
                        else if (const auto* Fc = F->Header.classic())
                        {
                            if (const Decl* D = Fc->Init.decl())
                            {
                                SelfDecl(D);
                            }
                            for (const Stmt* S : Fc->Init.stmts())
                            {
                                SelfStmt(S, SelfExpr, SelfDecl);
                            }
                            SelfExpr(Fc->Condition);
                            for (const Stmt* S : Fc->StepStmts)
                            {
                                SelfStmt(S, SelfExpr, SelfDecl);
                            }
                        }
                        SelfStmt(F->Body, SelfExpr, SelfDecl);
                        break;
                    }
                case StmtKind::Labeled:
                    Record(cast<LabeledStmt>(Node)->Label.Span);
                    SelfStmt(cast<LabeledStmt>(Node)->Body, SelfExpr, SelfDecl);
                    break;
                case StmtKind::ComptimeBlock:
                    SelfStmt(cast<ComptimeBlockStmt>(Node)->Body, SelfExpr, SelfDecl);
                    break;
                case StmtKind::Return:
                    SelfExpr(cast<ReturnStmt>(Node)->Value);
                    break;
                case StmtKind::Defer:
                    SelfStmt(cast<DeferStmt>(Node)->Body, SelfExpr, SelfDecl);
                    break;
                case StmtKind::Yield:
                    SelfExpr(cast<YieldStmt>(Node)->Value);
                    break;
                default:
                    break;
                }
            };

            auto VisitDecl = [&](this auto&& SelfDecl, const Decl* Node, auto&& SelfExpr, auto&& SelfStmt) -> void
            {
                if (Node == nullptr || !spanContains(Node->getSourceRange(), ByteOffset))
                {
                    return;
                }
                Out.push_back(Node->getSourceRange());
                switch (Node->getKind())
                {
                case DeclKind::Func:
                    {
                        const auto* Fn = cast<FuncDecl>(Node);
                        Record(Fn->Name.Span);
                        Record(Fn->Params.Span);
                        for (const auto& P : Fn->Params.Params)
                        {
                            Record(P.Span);
                            if (const auto* NP = P.normal())
                            {
                                Record(NP->Name.Span);
                                VisitType(NP->Type);
                                SelfExpr(NP->DefaultValue);
                            }
                        }
                        VisitType(Fn->ReturnType);
                        SelfStmt(Fn->Body, SelfExpr, [&](const Decl* D)
                                 {
                                     SelfDecl(D, SelfExpr, SelfStmt);
                                 });
                        break;
                    }
                case DeclKind::CompositeType:
                    {
                        const auto* CT = cast<CompositeTypeDecl>(Node);
                        Record(CT->Name.Span);
                        if (CT->Members.has_value())
                        {
                            for (const Decl* M : *CT->Members)
                            {
                                SelfDecl(M, SelfExpr, SelfStmt);
                            }
                        }
                        break;
                    }
                case DeclKind::Interface:
                    {
                        const auto* If = cast<InterfaceDecl>(Node);
                        Record(If->Name.Span);
                        for (const Decl* M : If->Members)
                        {
                            SelfDecl(M, SelfExpr, SelfStmt);
                        }
                        break;
                    }
                case DeclKind::Extend:
                    {
                        const auto* Ext = cast<ExtendDecl>(Node);
                        VisitType(Ext->TargetType);
                        for (const Decl* M : Ext->Members)
                        {
                            SelfDecl(M, SelfExpr, SelfStmt);
                        }
                        break;
                    }
                case DeclKind::Var:
                    {
                        const auto* V = cast<VarDecl>(Node);
                        for (const auto& B : V->Bindings)
                        {
                            Record(B.Span);
                            if (B.Target != nullptr)
                            {
                                Record(B.Target->Span);
                            }
                            VisitType(B.Type);
                            SelfExpr(B.Init);
                        }
                        break;
                    }
                case DeclKind::TypeAlias:
                    {
                        const auto* TA = cast<TypeAliasDecl>(Node);
                        Record(TA->Name.Span);
                        SelfExpr(TA->AliasedExpr);
                        break;
                    }
                case DeclKind::EnumCase:
                    {
                        const auto* EC = cast<EnumCaseDecl>(Node);
                        for (const auto& Var : EC->Variants)
                        {
                            Record(Var.Span);
                            Record(Var.Name.Span);
                            SelfExpr(Var.Discriminant);
                        }
                        break;
                    }
                case DeclKind::Decorator:
                    {
                        const auto* Dec = cast<DecoratorDecl>(Node);
                        Record(Dec->Name.Span);
                        SelfStmt(Dec->Body, SelfExpr, [&](const Decl* D)
                                 {
                                     SelfDecl(D, SelfExpr, SelfStmt);
                                 });
                        break;
                    }
                case DeclKind::ComptimeBlock:
                    SelfStmt(cast<ComptimeBlockDecl>(Node)->Body, SelfExpr, [&](const Decl* D)
                             {
                                 SelfDecl(D, SelfExpr, SelfStmt);
                             });
                    break;
                default:
                    break;
                }
            };

            auto VisitExpr = [&](this auto&& SelfExpr, const Expr* Node) -> void
            {
                if (Node == nullptr || !spanContains(Node->getSourceRange(), ByteOffset))
                {
                    return;
                }
                Out.push_back(Node->getSourceRange());
                switch (Node->getKind())
                {
                case ExprKind::Paren:
                    SelfExpr(cast<ParenExpr>(Node)->Inner);
                    break;
                case ExprKind::Tuple:
                    for (const auto& E : cast<TupleExpr>(Node)->Elements)
                    {
                        Record(E.Span);
                        SelfExpr(E.Value);
                    }
                    break;
                case ExprKind::ArrayLiteral:
                    for (const auto& E : cast<ArrayLiteralExpr>(Node)->Elements)
                    {
                        Record(E.Span);
                        SelfExpr(E.Value);
                    }
                    break;
                case ExprKind::ArrayRepeat:
                    SelfExpr(cast<ArrayRepeatExpr>(Node)->Value);
                    SelfExpr(cast<ArrayRepeatExpr>(Node)->Count);
                    break;
                case ExprKind::MapLiteral:
                    for (const auto& E : cast<MapLiteralExpr>(Node)->Entries)
                    {
                        Record(E.Span);
                        if (const auto* Kv = E.keyValue())
                        {
                            SelfExpr(Kv->Key);
                            SelfExpr(Kv->Value);
                        }
                        else if (const auto* Sp = E.spread())
                        {
                            SelfExpr(Sp->Value);
                        }
                    }
                    break;
                case ExprKind::Unary:
                    SelfExpr(cast<UnaryExpr>(Node)->Operand);
                    break;
                case ExprKind::Await:
                    SelfExpr(cast<AwaitExpr>(Node)->Operand);
                    break;
                case ExprKind::Binary:
                    SelfExpr(cast<BinaryExpr>(Node)->Left);
                    SelfExpr(cast<BinaryExpr>(Node)->Right);
                    break;
                case ExprKind::Range:
                    SelfExpr(cast<RangeExpr>(Node)->Start);
                    SelfExpr(cast<RangeExpr>(Node)->End);
                    break;
                case ExprKind::TypeTest:
                    SelfExpr(cast<TypeTestExpr>(Node)->Value);
                    VisitType(cast<TypeTestExpr>(Node)->TargetType);
                    break;
                case ExprKind::Call:
                    {
                        const auto* C = cast<CallExpr>(Node);
                        SelfExpr(C->Callee);
                        for (const auto& A : C->Args)
                        {
                            Record(A.Span);
                            SelfExpr(A.Value);
                        }
                        break;
                    }
                case ExprKind::SubscriptOrGeneric:
                    {
                        const auto* SG = cast<SubscriptOrGenericExpr>(Node);
                        SelfExpr(SG->Target);
                        for (const auto& A : SG->Args)
                        {
                            Record(A.Span);
                            SelfExpr(A.Value);
                        }
                        break;
                    }
                case ExprKind::MemberAccess:
                    {
                        const auto* MA = cast<MemberAccessExpr>(Node);
                        SelfExpr(MA->Base);
                        Record(MA->Member.Span);
                        break;
                    }
                case ExprKind::If:
                    {
                        const auto* If = cast<IfExpr>(Node);
                        SelfExpr(If->Condition);
                        SelfExpr(If->ThenExpr);
                        for (const auto& El : If->ElifBranches)
                        {
                            Record(El.Span);
                            SelfExpr(El.Condition);
                            SelfExpr(El.ThenExpr);
                        }
                        SelfExpr(If->ElseExpr);
                        break;
                    }
                case ExprKind::Lambda:
                    {
                        const auto* L = cast<LambdaExpr>(Node);
                        if (const BlockStmt* B = L->blockBody())
                        {
                            VisitStmt(B, SelfExpr, [&](const Decl* D)
                                      {
                                          VisitDecl(D, SelfExpr, VisitStmt);
                                      });
                        }
                        else
                        {
                            SelfExpr(L->exprBody());
                        }
                        break;
                    }
                case ExprKind::Comptime:
                    SelfExpr(cast<ComptimeExpr>(Node)->Inner);
                    break;
                case ExprKind::Forward:
                    SelfExpr(cast<ForwardExpr>(Node)->Inner);
                    break;
                case ExprKind::New:
                    {
                        const auto* N = cast<NewExpr>(Node);
                        SelfExpr(N->Placement);
                        VisitType(N->TargetType);
                        for (const auto& A : N->Args)
                        {
                            Record(A.Span);
                            SelfExpr(A.Value);
                        }
                        break;
                    }
                default:
                    break;
                }
            };

            Record(Tu.Span);
            for (const Decl* Item : Tu.Items)
            {
                VisitDecl(Item, VisitExpr, VisitStmt);
            }
        }

        template <typename SnapshotDataT>
        std::optional<HierarchySymbolItem> makeHierarchyItem(const SnapshotDataT* Data, const workspace::CheckedPackage& Pkg, hir::DefId Def)
        {
            const auto& Session = Pkg.session();
            const auto* Hdr = Session.findLoadedDeclHeader(Def);
            if (Hdr == nullptr)
            {
                return std::nullopt;
            }
            const auto IdOpt = resolveOriginDeclIdentity(Pkg, Def);
            const auto LocOpt = resolveOriginDeclLocation(Pkg, Def);
            if (!IdOpt || !LocOpt)
            {
                return std::nullopt;
            }

            HierarchySymbolItem Item;
            Item.Name = displayNameForDecl(Session, *Hdr);
            Item.Kind = toSymbolKind(Session, *Hdr);
            Item.IsDeprecated = (Hdr->DecodedAttrs != nullptr && Hdr->DecodedAttrs->IsDeprecated);
            Item.Detail = IdOpt->ModulePath;
            if (Hdr->OwnerDef.valid())
            {
                if (const auto* OwnerHdr = Session.findLoadedDeclHeader(Hdr->OwnerDef); OwnerHdr != nullptr && OwnerHdr->Name != core::NAME_None)
                {
                    if (!Item.Detail.empty())
                    {
                        Item.Detail.append("::");
                    }
                    Item.Detail.append(core::NamePool::instance().text(OwnerHdr->Name));
                }
            }
            Item.Location = *LocOpt;
            if (LocOpt->IsFromMetadataWithoutSource)
            {
                Item.SelectionSpan = LocOpt->Span;
            }
            else
            {
                const FilePreprocInfo* InfoPtr = nullptr;
                if (Data != nullptr)
                {
                    if (const auto FIt = Data->FileInfo.find(LocOpt->CanonicalPath); FIt != Data->FileInfo.end())
                    {
                        InfoPtr = &FIt->second;
                    }
                }
                const auto Orig = Pkg.frozenOrigins().originOfDecl(Def);
                const sema::SemDeclHeader* OrigHdr = Hdr;
                if (Orig.OriginSnapshotId != 0U && Orig.OriginSnapshotId != Pkg.identity().SnapshotId)
                {
                    if (const auto OrigSnap = Pkg.findSnapshotInClosure(Orig.OriginSnapshotId); OrigSnap != nullptr)
                    {
                        if (const auto* H = OrigSnap->session().findLoadedDeclHeader(hir::DefId{Orig.PrimaryIndex, Orig.SecondaryIndex}); H != nullptr)
                        {
                            OrigHdr = H;
                        }
                    }
                }
                Item.SelectionSpan = extractDeclSelectionSpan(*OrigHdr, InfoPtr);
                if (!isRangeContainedIn(Item.SelectionSpan, Item.Location.Span))
                {
                    Item.SelectionSpan = Item.Location.Span;
                }
            }
            Item.ModulePath = IdOpt->ModulePath;
            Item.ExpandedOrder = IdOpt->ExpandedOrder;
            Item.DeclKind = IdOpt->Kind;
            return Item;
        }

        bool matchesHierarchyItem(const CanonicalDeclIdentity& Id, const HierarchySymbolItem& Item) noexcept
        {
            if (Id.Name != Item.Name)
            {
                return false;
            }
            if (!Item.ModulePath.empty() && Id.ModulePath != Item.ModulePath)
            {
                return false;
            }
            if (Item.ExpandedOrder != 0U && Id.ExpandedOrder != 0U && Id.ExpandedOrder != Item.ExpandedOrder)
            {
                return false;
            }
            return true;
        }

        hir::DefId resolveVirtualCallDef(const sema::SemaSession& Session, const hir::HirVirtualCallTarget& Target) noexcept
        {
            if (Target.InterfaceType.has_value() && Target.InterfaceType->valid())
            {
                const auto& IfaceTypeInfo = Session.typeTable().get(*Target.InterfaceType);
                if (IfaceTypeInfo.NominalDef.valid())
                {
                    std::uint32_t CurSlot = 0U;
                    for (const auto& Hdr : Session.declHeadersInModule(sema::ModuleId{IfaceTypeInfo.NominalDef.ModuleIndex}))
                    {
                        if (Hdr.OwnerDef == IfaceTypeInfo.NominalDef && !Hdr.IsStatic && !Hdr.IsSynthesized && isCallableDeclKind(Hdr.Kind))
                        {
                            if (CurSlot == Target.SlotIndex)
                            {
                                return Hdr.Def;
                            }
                            ++CurSlot;
                        }
                    }
                }
            }
            if (Target.Receiver != nullptr)
            {
                const hir::TypeId RecvNominal = unwrapToNominalType(Session.typeTable(), Target.Receiver->type());
                if (RecvNominal.valid())
                {
                    if (const auto* Hierarchy = Session.findNominalHierarchy(RecvNominal); Hierarchy != nullptr && Target.SlotIndex < Hierarchy->MethodSlots.size())
                    {
                        return Hierarchy->MethodSlots[Target.SlotIndex].MethodDef;
                    }
                }
            }
            return {};
        }
    } // namespace

    std::expected<std::vector<DocumentSymbolItem>, QueryCancelStatus> AnalysisSnapshot::documentSymbols(std::string_view CanonicalPath, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        std::vector<DocumentSymbolItem> Out;
        const auto Ctx = lookupFileContext(Data.get(), CanonicalPath);
        if (Ctx.Info == nullptr || Ctx.Info->Doc.Utf8Text == nullptr)
        {
            return Out;
        }

        if (Ctx.Snapshot != nullptr)
        {
            const auto& Session = Ctx.Snapshot->session();
            struct FlatDeclNode
            {
                    hir::DefId Def;
                    hir::DefId OwnerDef;
                    DocumentSymbolItem Item;
            };
            std::vector<FlatDeclNode> Nodes;
            std::unordered_map<std::uint64_t, std::size_t> DefToNodeIdx;

            for (std::size_t M = 0U; M < Session.moduleCount(); ++M)
            {
                if (Cancel.isCancelled())
                {
                    return std::unexpected(QueryCancelStatus::Cancelled);
                }
                const sema::ModuleId ModId{static_cast<std::uint32_t>(M)};
                for (const auto& Hdr : Session.declHeadersInModule(ModId))
                {
                    if (Hdr.IsSynthesized || !isOutlineDeclKind(Hdr.Kind) || !Hdr.Origin.Source.valid() || !Hdr.Origin.Span.isValid())
                    {
                        continue;
                    }
                    const auto Buf = Session.context().sourceManager().findSource(Hdr.Origin.Source);
                    if (Buf == nullptr || VirtualFileSystem::normalizePath(Buf->name()) != Ctx.Key)
                    {
                        continue;
                    }
                    DocumentSymbolItem Item;
                    Item.Name = displayNameForDecl(Session, Hdr);
                    Item.Detail = makeOutlineDetail(Session, Hdr);
                    Item.Kind = toSymbolKind(Session, Hdr);
                    Item.IsDeprecated = (Hdr.DecodedAttrs != nullptr && Hdr.DecodedAttrs->IsDeprecated);
                    Item.Range = Hdr.Origin.Span;
                    Item.SelectionRange = extractDeclSelectionSpan(Hdr, Ctx.Info);
                    if (!isRangeContainedIn(Item.SelectionRange, Item.Range))
                    {
                        Item.SelectionRange = Item.Range;
                    }
                    DefToNodeIdx[Hdr.Def.packed()] = Nodes.size();
                    Nodes.push_back(FlatDeclNode{Hdr.Def, Hdr.OwnerDef, std::move(Item)});
                }
            }

            // Build parent-child hierarchy via OwnerDef!
            std::vector<std::vector<std::size_t>> ChildIndices(Nodes.size());
            std::vector<std::size_t> RootIndices;
            for (std::size_t I = 0U; I < Nodes.size(); ++I)
            {
                const auto OwnerIt = Nodes[I].OwnerDef.valid() ? DefToNodeIdx.find(Nodes[I].OwnerDef.packed()) : DefToNodeIdx.end();
                if (OwnerIt != DefToNodeIdx.end() && OwnerIt->second != I)
                {
                    ChildIndices[OwnerIt->second].push_back(I);
                }
                else
                {
                    RootIndices.push_back(I);
                }
            }

            auto SortByOffset = [&](std::vector<std::size_t>& Indices)
            {
                std::sort(Indices.begin(), Indices.end(), [&](std::size_t A, std::size_t B)
                          {
                              return Nodes[A].Item.Range.getBegin().getByteOffset() < Nodes[B].Item.Range.getBegin().getByteOffset();
                          });
            };

            auto Assemble = [&](this auto&& Self, std::size_t Idx) -> DocumentSymbolItem
            {
                DocumentSymbolItem Res = std::move(Nodes[Idx].Item);
                SortByOffset(ChildIndices[Idx]);
                Res.Children.reserve(ChildIndices[Idx].size());
                for (const std::size_t CIdx : ChildIndices[Idx])
                {
                    Res.Children.push_back(Self(CIdx));
                }
                return Res;
            };

            SortByOffset(RootIndices);
            Out.reserve(RootIndices.size());
            for (const std::size_t RIdx : RootIndices)
            {
                Out.push_back(Assemble(RIdx));
            }
            if (!Out.empty())
            {
                return Out;
            }
        }

        // Syntactic AST fallback when semantic snapshot did not produce symbols (e.g. broken file).
        if (const auto* Tu = findAstRootForFile(Ctx.Snapshot, Ctx.Key); Tu != nullptr)
        {
            using namespace frontend::ast;
            auto BuildAstSymbol = [&](this auto&& Self, const Decl* D) -> std::optional<DocumentSymbolItem>
            {
                if (D == nullptr || !D->getSourceRange().isValid())
                {
                    return std::nullopt;
                }
                DocumentSymbolItem Item;
                Item.Range = D->getSourceRange();
                Item.SelectionRange = Item.Range;
                switch (D->getKind())
                {
                case DeclKind::Func:
                    {
                        const auto* Fn = cast<FuncDecl>(D);
                        Item.Name = Fn->Name.isIdentifier() ? std::string(core::NamePool::instance().text(Fn->Name.identifier())) : "func";
                        Item.Kind = Fn->Slot == DeclSlotKind::TopLevel ? SymbolKind::Function : SymbolKind::Method;
                        if (isRangeContainedIn(Fn->Name.Span, Item.Range))
                        {
                            Item.SelectionRange = Fn->Name.Span;
                        }
                        return Item;
                    }
                case DeclKind::CompositeType:
                    {
                        const auto* CT = cast<CompositeTypeDecl>(D);
                        Item.Name = CT->Name.isIdentifier() ? std::string(core::NamePool::instance().text(CT->Name.identifier())) : "type";
                        Item.Kind = CT->TypeKind == CompositeTypeKind::Class ? SymbolKind::Class : (CT->TypeKind == CompositeTypeKind::Enum ? SymbolKind::Enum : SymbolKind::Struct);
                        if (isRangeContainedIn(CT->Name.Span, Item.Range))
                        {
                            Item.SelectionRange = CT->Name.Span;
                        }
                        if (CT->Members.has_value())
                        {
                            for (const Decl* M : *CT->Members)
                            {
                                if (auto Child = Self(M))
                                {
                                    Item.Children.push_back(std::move(*Child));
                                }
                            }
                        }
                        return Item;
                    }
                case DeclKind::Interface:
                    {
                        const auto* If = cast<InterfaceDecl>(D);
                        Item.Name = If->Name.isIdentifier() ? std::string(core::NamePool::instance().text(If->Name.identifier())) : "interface";
                        Item.Kind = SymbolKind::Interface;
                        if (isRangeContainedIn(If->Name.Span, Item.Range))
                        {
                            Item.SelectionRange = If->Name.Span;
                        }
                        for (const Decl* M : If->Members)
                        {
                            if (auto Child = Self(M))
                            {
                                Item.Children.push_back(std::move(*Child));
                            }
                        }
                        return Item;
                    }
                case DeclKind::TypeAlias:
                    {
                        const auto* TA = cast<TypeAliasDecl>(D);
                        Item.Name = TA->Name.isIdentifier() ? std::string(core::NamePool::instance().text(TA->Name.identifier())) : "type";
                        Item.Kind = SymbolKind::Class;
                        if (isRangeContainedIn(TA->Name.Span, Item.Range))
                        {
                            Item.SelectionRange = TA->Name.Span;
                        }
                        return Item;
                    }
                case DeclKind::Extend:
                    {
                        const auto* Ext = cast<ExtendDecl>(D);
                        Item.Name = "extend";
                        Item.Kind = SymbolKind::Module;
                        for (const Decl* M : Ext->Members)
                        {
                            if (auto Child = Self(M))
                            {
                                Item.Children.push_back(std::move(*Child));
                            }
                        }
                        return Item;
                    }
                case DeclKind::Var:
                    {
                        const auto* V = cast<VarDecl>(D);
                        if (!V->Bindings.empty() && V->Bindings.front().Target != nullptr && V->Bindings.front().Target->name() != nullptr && V->Bindings.front().Target->name()->isIdentifier())
                        {
                            const auto* Nm = V->Bindings.front().Target->name();
                            Item.Name = std::string(core::NamePool::instance().text(Nm->identifier()));
                            Item.Kind = V->Slot == DeclSlotKind::TypeMember ? SymbolKind::Field : (V->Mutability == MutabilityKind::Const ? SymbolKind::Constant : SymbolKind::Variable);
                            if (isRangeContainedIn(Nm->Span, Item.Range))
                            {
                                Item.SelectionRange = Nm->Span;
                            }
                            return Item;
                        }
                        return std::nullopt;
                    }
                default:
                    return std::nullopt;
                }
            };
            for (const Decl* Top : Tu->Items)
            {
                if (auto Sym = BuildAstSymbol(Top))
                {
                    Out.push_back(std::move(*Sym));
                }
            }
        }
        return Out;
    }

    std::expected<std::vector<WorkspaceSymbolItem>, QueryCancelStatus> AnalysisSnapshot::workspaceSymbols(std::string_view Query, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        std::vector<WorkspaceSymbolItem> Out;
        if (Data == nullptr)
        {
            return Out;
        }

        struct ScoredSymbol
        {
                int Score = 0;
                WorkspaceSymbolItem Item;
        };
        std::vector<ScoredSymbol> Matches;
        std::set<std::tuple<std::string, std::uint32_t, std::string>> Seen;

        for (const std::string& PkgName : Data->PackageOrder)
        {
            if (Cancel.isCancelled())
            {
                return std::unexpected(QueryCancelStatus::Cancelled);
            }
            const auto EIt = Data->PackagesByName.find(PkgName);
            if (EIt == Data->PackagesByName.end() || EIt->second.Outcome.Snapshot == nullptr)
            {
                continue;
            }
            const auto& Pkg = *EIt->second.Outcome.Snapshot;
            const auto& Session = Pkg.session();
            for (std::size_t M = 0U; M < Session.moduleCount(); ++M)
            {
                const sema::ModuleId ModId{static_cast<std::uint32_t>(M)};
                const auto* SrcMod = Session.getSourceModule(ModId);
                if (SrcMod == nullptr)
                {
                    continue;
                }
                const std::string ModPath(SrcMod->canonicalPath());
                for (const auto& Hdr : Session.declHeadersInModule(ModId))
                {
                    if (Hdr.IsSynthesized || Hdr.Kind == sema::SemDeclKind::Extend || !isOutlineDeclKind(Hdr.Kind) || Hdr.Name == core::NAME_None || !Hdr.Origin.Source.valid())
                    {
                        continue;
                    }
                    const std::string_view NameView = core::NamePool::instance().text(Hdr.Name);
                    const auto Score = scoreWorkspaceSymbolQuery(NameView, Query);
                    if (!Score.has_value())
                    {
                        continue;
                    }
                    const auto LocOpt = resolveDeclFileLocation(Session, Hdr);
                    if (!LocOpt || LocOpt->IsFromMetadataWithoutSource)
                    {
                        continue;
                    }
                    const std::uint32_t BeginOff = static_cast<std::uint32_t>(LocOpt->Span.getBegin().getByteOffset());
                    if (!Seen.emplace(LocOpt->CanonicalPath, BeginOff, std::string(NameView)).second)
                    {
                        continue;
                    }
                    WorkspaceSymbolItem Item;
                    Item.Name = std::string(NameView);
                    Item.Kind = toSymbolKind(Session, Hdr);
                    Item.IsDeprecated = (Hdr.DecodedAttrs != nullptr && Hdr.DecodedAttrs->IsDeprecated);
                    Item.ContainerName = ModPath;
                    if (Hdr.OwnerDef.valid())
                    {
                        if (const auto* OwnerHdr = Session.findLoadedDeclHeader(Hdr.OwnerDef); OwnerHdr != nullptr && OwnerHdr->Name != core::NAME_None)
                        {
                            if (!Item.ContainerName.empty())
                            {
                                Item.ContainerName.append("::");
                            }
                            Item.ContainerName.append(core::NamePool::instance().text(OwnerHdr->Name));
                        }
                    }
                    Item.Location = *LocOpt;
                    const FilePreprocInfo* InfoPtr = nullptr;
                    if (const auto FIt = Data->FileInfo.find(LocOpt->CanonicalPath); FIt != Data->FileInfo.end())
                    {
                        InfoPtr = &FIt->second;
                    }
                    Item.Location.Span = extractDeclSelectionSpan(Hdr, InfoPtr);
                    Matches.push_back(ScoredSymbol{*Score, std::move(Item)});
                }
            }
        }

        std::sort(Matches.begin(), Matches.end(), [](const ScoredSymbol& A, const ScoredSymbol& B)
                  {
                      if (A.Score != B.Score)
                      {
                          return A.Score < B.Score;
                      }
                      if (A.Item.Name != B.Item.Name)
                      {
                          return A.Item.Name < B.Item.Name;
                      }
                      return A.Item.Location.CanonicalPath < B.Item.Location.CanonicalPath;
                  });

        constexpr std::size_t MaxWorkspaceSymbols = 500U;
        const std::size_t Count = std::min(Matches.size(), MaxWorkspaceSymbols);
        Out.reserve(Count);
        for (std::size_t I = 0U; I < Count; ++I)
        {
            Out.push_back(std::move(Matches[I].Item));
        }
        return Out;
    }

    std::expected<std::vector<FoldingRangeItem>, QueryCancelStatus> AnalysisSnapshot::foldingRanges(std::string_view CanonicalPath, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        std::vector<FoldingRangeItem> Out;
        const auto Ctx = lookupFileContext(Data.get(), CanonicalPath);
        if (Ctx.Info == nullptr || Ctx.Info->Doc.Utf8Text == nullptr)
        {
            return Out;
        }
        const auto& Info = *Ctx.Info;
        const std::string& Text = *Info.Doc.Utf8Text;

        // 1. Balanced delimiter pairs (`{ ... }`, `[ ... ]`, `( ... )`) and `#if ... #endif` directive blocks.
        std::vector<std::uint32_t> BraceStack;
        std::vector<std::uint32_t> BracketStack;
        std::vector<std::uint32_t> ParenStack;
        std::vector<std::uint32_t> PreprocStack;

        for (const auto& Tok : Info.RawTokens)
        {
            if (Cancel.isCancelled())
            {
                return std::unexpected(QueryCancelStatus::Cancelled);
            }
            using TK = frontend::tokenizer::TokenKind;
            const std::uint32_t B = static_cast<std::uint32_t>(Tok.Span.getBegin().getByteOffset());
            const std::uint32_t E = static_cast<std::uint32_t>(Tok.Span.getEnd().getByteOffset());
            switch (Tok.Kind)
            {
            case TK::LBrace:
                BraceStack.push_back(B);
                break;
            case TK::RBrace:
                if (!BraceStack.empty())
                {
                    Out.push_back(FoldingRangeItem{FoldingRangeItem::Kind::Region, core::SourceRange(core::SourceLocation::fromByteOffset(BraceStack.back()), core::SourceLocation::fromByteOffset(E))});
                    BraceStack.pop_back();
                }
                break;
            case TK::LBracket:
                BracketStack.push_back(B);
                break;
            case TK::RBracket:
                if (!BracketStack.empty())
                {
                    Out.push_back(FoldingRangeItem{FoldingRangeItem::Kind::Region, core::SourceRange(core::SourceLocation::fromByteOffset(BracketStack.back()), core::SourceLocation::fromByteOffset(E))});
                    BracketStack.pop_back();
                }
                break;
            case TK::LParen:
                ParenStack.push_back(B);
                break;
            case TK::RParen:
                if (!ParenStack.empty())
                {
                    Out.push_back(FoldingRangeItem{FoldingRangeItem::Kind::Region, core::SourceRange(core::SourceLocation::fromByteOffset(ParenStack.back()), core::SourceLocation::fromByteOffset(E))});
                    ParenStack.pop_back();
                }
                break;
            case TK::HashIf:
                PreprocStack.push_back(B);
                break;
            case TK::HashElif:
            case TK::HashElse:
                if (!PreprocStack.empty())
                {
                    if (B > PreprocStack.back())
                    {
                        Out.push_back(FoldingRangeItem{FoldingRangeItem::Kind::Region, core::SourceRange(core::SourceLocation::fromByteOffset(PreprocStack.back()), core::SourceLocation::fromByteOffset(B))});
                    }
                    PreprocStack.back() = B;
                }
                break;
            case TK::HashEndif:
                if (!PreprocStack.empty())
                {
                    Out.push_back(FoldingRangeItem{FoldingRangeItem::Kind::Region, core::SourceRange(core::SourceLocation::fromByteOffset(PreprocStack.back()), core::SourceLocation::fromByteOffset(E))});
                    PreprocStack.pop_back();
                }
                break;
            default:
                break;
            }
        }

        // 2. Inactive preprocessor ranges from the preprocessor pass.
        for (const auto& R : Info.InactiveRanges)
        {
            if (R.isValid())
            {
                Out.push_back(FoldingRangeItem{FoldingRangeItem::Kind::Region, R});
            }
        }

        // 3. Multi-line block comments and consecutive line comment runs (`//` / `///`).
        auto HasNewlineBetween = [&](std::size_t Start, std::size_t End) -> std::size_t
        {
            std::size_t Newlines = 0U;
            const std::size_t Limit = std::min(End, Text.size());
            for (std::size_t I = Start; I < Limit; ++I)
            {
                if (Text[I] == '\n')
                {
                    ++Newlines;
                }
                else if (Text[I] == '\r')
                {
                    ++Newlines;
                    if (I + 1U < Limit && Text[I + 1U] == '\n')
                    {
                        ++I;
                    }
                }
                else if (Text[I] != ' ' && Text[I] != '\t')
                {
                    return 999U;
                }
            }
            return Newlines;
        };

        std::optional<core::SourceRange> LineCommentRun;
        std::size_t LineCommentCount = 0U;
        auto FlushCommentRun = [&]()
        {
            if (LineCommentRun.has_value() && LineCommentCount >= 2U)
            {
                Out.push_back(FoldingRangeItem{FoldingRangeItem::Kind::Comment, *LineCommentRun});
            }
            LineCommentRun.reset();
            LineCommentCount = 0U;
        };

        for (const auto& Tr : Info.Trivia)
        {
            if (Tr.Kind == frontend::tokenizer::TriviaKind::BlockComment && Tr.Span.isValid())
            {
                FlushCommentRun();
                Out.push_back(FoldingRangeItem{FoldingRangeItem::Kind::Comment, Tr.Span});
            }
            else if (Tr.Kind == frontend::tokenizer::TriviaKind::LineComment && Tr.Span.isValid())
            {
                if (LineCommentRun.has_value() && HasNewlineBetween(LineCommentRun->getEnd().getByteOffset(), Tr.Span.getBegin().getByteOffset()) <= 1U)
                {
                    LineCommentRun = core::SourceRange(LineCommentRun->getBegin(), Tr.Span.getEnd());
                    ++LineCommentCount;
                }
                else
                {
                    FlushCommentRun();
                    LineCommentRun = Tr.Span;
                    LineCommentCount = 1U;
                }
            }
        }
        FlushCommentRun();

        // 4. Consecutive import declaration groups (`import ...;` / `from ... import ...;`).
        if (const auto* Tu = findAstRootForFile(Ctx.Snapshot, Ctx.Key); Tu != nullptr)
        {
            std::optional<core::SourceRange> ImportRun;
            std::size_t ImportCount = 0U;
            auto FlushImportRun = [&]()
            {
                if (ImportRun.has_value() && ImportCount >= 2U)
                {
                    Out.push_back(FoldingRangeItem{FoldingRangeItem::Kind::Imports, *ImportRun});
                }
                ImportRun.reset();
                ImportCount = 0U;
            };
            for (const frontend::ast::Decl* D : Tu->Items)
            {
                if (D != nullptr && (D->getKind() == frontend::ast::DeclKind::DirectImport || D->getKind() == frontend::ast::DeclKind::FromImport))
                {
                    if (!ImportRun.has_value())
                    {
                        ImportRun = D->getSourceRange();
                        ImportCount = 1U;
                    }
                    else
                    {
                        ImportRun = core::SourceRange(ImportRun->getBegin(), D->getSourceRange().getEnd());
                        ++ImportCount;
                    }
                }
                else
                {
                    FlushImportRun();
                }
            }
            FlushImportRun();
        }

        std::sort(Out.begin(), Out.end(), [](const FoldingRangeItem& A, const FoldingRangeItem& B)
                  {
                      const std::size_t AB = A.Span.getBegin().getByteOffset();
                      const std::size_t BB = B.Span.getBegin().getByteOffset();
                      if (AB != BB)
                      {
                          return AB < BB;
                      }
                      return A.Span.getEnd().getByteOffset() > B.Span.getEnd().getByteOffset();
                  });
        return Out;
    }

    std::expected<std::vector<DocumentHighlightItem>, QueryCancelStatus> AnalysisSnapshot::documentHighlights(const FilePosition& Pos, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        std::vector<DocumentHighlightItem> Out;
        const auto Ctx = lookupFileContext(Data.get(), Pos.CanonicalPath);
        if (Ctx.Info == nullptr || Ctx.Snapshot == nullptr || Ctx.Info->Doc.Utf8Text == nullptr)
        {
            return Out;
        }
        const auto& Pkg = *Ctx.Snapshot;
        const auto& Info = *Ctx.Info;
        const std::string& Text = *Info.Doc.Utf8Text;

        const auto Defs = resolveDefsAtPosition(Pkg, Info, Pos.ByteOffset);
        if (Defs.empty())
        {
            return Out;
        }
        const auto TargetId = resolveOriginDeclIdentity(Pkg, Defs.front());
        if (!TargetId || TargetId->Name.empty())
        {
            return Out;
        }

        // If cursor is on a local variable or parameter inside a function body, disambiguate shadowed slots via HIR!
        const bool IsLocal = (TargetId->Kind == sema::SemDeclKind::LocalVar || TargetId->Kind == sema::SemDeclKind::Param);
        std::optional<core::SourceRange> TargetSlotDeclSpan;
        if (IsLocal)
        {
            TargetSlotDeclSpan = findHirSlotRefDeclSpan(Pkg, Ctx.Key, Pos.ByteOffset);
            if (!TargetSlotDeclSpan.has_value())
            {
                TargetSlotDeclSpan = TargetId->DeclSpan;
            }
        }

        std::set<std::pair<std::uint32_t, std::uint32_t>> Seen;
        for (std::size_t I = 0U; I < Info.RawTokens.size(); ++I)
        {
            if (Cancel.isCancelled())
            {
                return std::unexpected(QueryCancelStatus::Cancelled);
            }
            const auto& Tok = Info.RawTokens[I];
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
            const auto CandDefs = resolveDefsAtPosition(Pkg, Info, B);
            bool Matches = false;
            for (const hir::DefId CDef : CandDefs)
            {
                const auto CId = resolveOriginDeclIdentity(Pkg, CDef);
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
            if (IsLocal && TargetSlotDeclSpan.has_value())
            {
                const auto RefSlot = findHirSlotRefDeclSpan(Pkg, Ctx.Key, B);
                const bool IsDeclToken = spanContains(*TargetSlotDeclSpan, B);
                if (!IsDeclToken && RefSlot.has_value() && *RefSlot != *TargetSlotDeclSpan)
                {
                    continue;
                }
            }
            if (!Seen.emplace(B, E).second)
            {
                continue;
            }

            // Classify Write vs Read: declaration site of a variable/field/param or LHS of assignment (`=` / `+=` / ...).
            bool IsWrite = false;
            const bool IsDeclSite = (Ctx.Key == TargetId->DeclSourcePath && spanContains(TargetId->DeclSpan, B));
            if (IsDeclSite && (TargetId->Kind == sema::SemDeclKind::LocalVar || TargetId->Kind == sema::SemDeclKind::GlobalVar || TargetId->Kind == sema::SemDeclKind::Field || TargetId->Kind == sema::SemDeclKind::StaticField || TargetId->Kind == sema::SemDeclKind::Param))
            {
                IsWrite = true;
            }
            else if (I + 1U < Info.RawTokens.size() && isAssignmentToken(Info.RawTokens[I + 1U].Kind))
            {
                IsWrite = true;
            }
            else if (I >= 1U && (Info.RawTokens[I - 1U].Kind == frontend::tokenizer::TokenKind::KwVar || Info.RawTokens[I - 1U].Kind == frontend::tokenizer::TokenKind::KwConst))
            {
                IsWrite = true;
            }

            Out.push_back(DocumentHighlightItem{Tok.Span, IsWrite ? DocumentHighlightItem::Kind::Write : DocumentHighlightItem::Kind::Read});
        }
        return Out;
    }

    std::expected<std::vector<SelectionRangeChain>, QueryCancelStatus> AnalysisSnapshot::selectionRanges(std::string_view CanonicalPath, std::span<const std::uint32_t> ByteOffsets, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        std::vector<SelectionRangeChain> Out;
        Out.reserve(ByteOffsets.size());
        const auto Ctx = lookupFileContext(Data.get(), CanonicalPath);
        if (Ctx.Info == nullptr || Ctx.Info->Doc.Utf8Text == nullptr)
        {
            return Out;
        }
        const auto& Info = *Ctx.Info;
        const std::string& Text = *Info.Doc.Utf8Text;
        const core::SourceRange FullDocSpan(core::SourceLocation::fromByteOffset(0U), core::SourceLocation::fromByteOffset(static_cast<std::uint32_t>(Text.size())));
        const frontend::ast::TranslationUnit* AstRoot = findAstRootForFile(Ctx.Snapshot, Ctx.Key);

        // Precompute balanced delimiter pair spans from RawTokens as resilient fallback / complement.
        std::vector<core::SourceRange> DelimSpans;
        std::vector<std::uint32_t> BraceStack;
        std::vector<std::uint32_t> BracketStack;
        std::vector<std::uint32_t> ParenStack;
        for (const auto& Tok : Info.RawTokens)
        {
            using TK = frontend::tokenizer::TokenKind;
            const std::uint32_t B = static_cast<std::uint32_t>(Tok.Span.getBegin().getByteOffset());
            const std::uint32_t E = static_cast<std::uint32_t>(Tok.Span.getEnd().getByteOffset());
            if (Tok.Kind == TK::LBrace)
            {
                BraceStack.push_back(B);
            }
            else if (Tok.Kind == TK::RBrace && !BraceStack.empty())
            {
                DelimSpans.push_back(core::SourceRange(core::SourceLocation::fromByteOffset(BraceStack.back()), core::SourceLocation::fromByteOffset(E)));
                BraceStack.pop_back();
            }
            else if (Tok.Kind == TK::LBracket)
            {
                BracketStack.push_back(B);
            }
            else if (Tok.Kind == TK::RBracket && !BracketStack.empty())
            {
                DelimSpans.push_back(core::SourceRange(core::SourceLocation::fromByteOffset(BracketStack.back()), core::SourceLocation::fromByteOffset(E)));
                BracketStack.pop_back();
            }
            else if (Tok.Kind == TK::LParen)
            {
                ParenStack.push_back(B);
            }
            else if (Tok.Kind == TK::RParen && !ParenStack.empty())
            {
                DelimSpans.push_back(core::SourceRange(core::SourceLocation::fromByteOffset(ParenStack.back()), core::SourceLocation::fromByteOffset(E)));
                ParenStack.pop_back();
            }
        }

        for (const std::uint32_t Offset : ByteOffsets)
        {
            if (Cancel.isCancelled())
            {
                return std::unexpected(QueryCancelStatus::Cancelled);
            }
            std::vector<core::SourceRange> Candidates;
            if (const auto Tok = findTokenAt(Info, Offset); Tok.has_value() && Tok->Span.isValid())
            {
                Candidates.push_back(Tok->Span);
            }
            if (AstRoot != nullptr)
            {
                collectAstRangesContaining(*AstRoot, Offset, Candidates);
            }
            for (const auto& DS : DelimSpans)
            {
                if (spanContains(DS, Offset))
                {
                    Candidates.push_back(DS);
                }
            }
            Candidates.push_back(FullDocSpan);

            // Sort from smallest (innermost) to largest (outermost), then filter to a strictly nested chain!
            std::sort(Candidates.begin(), Candidates.end(), [](core::SourceRange A, core::SourceRange B)
                      {
                          const std::size_t ALen = A.getEnd().getByteOffset() - A.getBegin().getByteOffset();
                          const std::size_t BLen = B.getEnd().getByteOffset() - B.getBegin().getByteOffset();
                          if (ALen != BLen)
                          {
                              return ALen < BLen;
                          }
                          return A.getBegin().getByteOffset() < B.getBegin().getByteOffset();
                      });

            SelectionRangeChain Chain;
            for (const auto& R : Candidates)
            {
                if (!R.isValid())
                {
                    continue;
                }
                if (Chain.Ranges.empty())
                {
                    Chain.Ranges.push_back(R);
                }
                else
                {
                    const auto& Prev = Chain.Ranges.back();
                    if (R == Prev)
                    {
                        continue;
                    }
                    if (isRangeContainedIn(Prev, R))
                    {
                        Chain.Ranges.push_back(R);
                    }
                }
            }
            if (Chain.Ranges.empty())
            {
                Chain.Ranges.push_back(FullDocSpan);
            }
            Out.push_back(std::move(Chain));
        }
        return Out;
    }

    std::expected<std::vector<FileLocation>, QueryCancelStatus> AnalysisSnapshot::gotoTypeDefinition(const FilePosition& Pos, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        std::vector<FileLocation> Out;
        const auto Ctx = lookupFileContext(Data.get(), Pos.CanonicalPath);
        if (Ctx.Info == nullptr || Ctx.Snapshot == nullptr)
        {
            return Out;
        }
        const auto& Pkg = *Ctx.Snapshot;
        const auto& Session = Pkg.session();

        const auto Defs = resolveDefsAtPosition(Pkg, *Ctx.Info, Pos.ByteOffset);
        if (Defs.empty())
        {
            return Out;
        }

        std::set<std::tuple<std::string, std::uint32_t, std::uint32_t>> Seen;
        for (const hir::DefId Def : Defs)
        {
            const auto* Hdr = Session.findLoadedDeclHeader(Def);
            if (Hdr == nullptr)
            {
                continue;
            }
            hir::TypeId TargetType;
            if (const auto Nom = Session.typeTable().findNominal(Def); Nom.has_value())
            {
                TargetType = *Nom;
            }
            else if (const auto* Var = Session.findVarDetail(Def); Var != nullptr)
            {
                TargetType = Var->Type;
            }
            else if (const auto* Alias = Session.findTypeAliasDetail(Def); Alias != nullptr)
            {
                TargetType = Alias->ResolvedTargetType;
            }
            else if (const auto* Fn = Session.findFunctionDetail(Def); Fn != nullptr)
            {
                TargetType = Fn->Signature.CanonicalSig.ReturnType;
            }
            else if (Hdr->Kind == sema::SemDeclKind::LocalVar || Hdr->Kind == sema::SemDeclKind::Param)
            {
                if (const hir::HirFuncBody* Body = findEnclosingFunction(Pkg, Ctx.Key, Pos.ByteOffset); Body != nullptr)
                {
                    for (const auto& Slot : Body->LocalSlots)
                    {
                        if (Slot.Name == Hdr->Name && Slot.Type.valid())
                        {
                            TargetType = Slot.Type;
                            break;
                        }
                    }
                }
            }

            const hir::TypeId NominalType = unwrapToNominalType(Session.typeTable(), TargetType);
            if (!NominalType.valid())
            {
                continue;
            }
            const hir::DefId NominalDef = Session.typeTable().get(NominalType).NominalDef;
            if (!NominalDef.valid())
            {
                continue;
            }
            if (auto Loc = resolveOriginDeclLocation(Pkg, NominalDef); Loc.has_value())
            {
                const std::uint32_t B = static_cast<std::uint32_t>(Loc->Span.getBegin().getByteOffset());
                const std::uint32_t E = static_cast<std::uint32_t>(Loc->Span.getEnd().getByteOffset());
                if (Seen.emplace(Loc->CanonicalPath, B, E).second)
                {
                    Out.push_back(std::move(*Loc));
                }
            }
        }
        return Out;
    }

    std::expected<std::vector<FileLocation>, QueryCancelStatus> AnalysisSnapshot::gotoImplementation(const FilePosition& Pos, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        std::vector<FileLocation> Out;
        const auto Ctx = lookupFileContext(Data.get(), Pos.CanonicalPath);
        if (Ctx.Info == nullptr || Ctx.Snapshot == nullptr)
        {
            return Out;
        }
        const auto& OriginPkg = *Ctx.Snapshot;
        const auto Defs = resolveDefsAtPosition(OriginPkg, *Ctx.Info, Pos.ByteOffset);
        if (Defs.empty())
        {
            return Out;
        }
        const auto TargetId = resolveOriginDeclIdentity(OriginPkg, Defs.front());
        if (!TargetId)
        {
            return Out;
        }
        const auto* OriginHdr = OriginPkg.session().findLoadedDeclHeader(Defs.front());
        if (OriginHdr == nullptr)
        {
            return Out;
        }
        std::optional<CanonicalDeclIdentity> TargetOwnerId;
        if (OriginHdr->OwnerDef.valid())
        {
            TargetOwnerId = resolveOriginDeclIdentity(OriginPkg, OriginHdr->OwnerDef);
        }

        std::set<std::tuple<std::string, std::uint32_t, std::uint32_t>> Seen;
        auto EmitDef = [&](const workspace::CheckedPackage& Pkg, hir::DefId Def)
        {
            if (auto Loc = resolveOriginDeclLocation(Pkg, Def); Loc.has_value())
            {
                const std::uint32_t B = static_cast<std::uint32_t>(Loc->Span.getBegin().getByteOffset());
                const std::uint32_t E = static_cast<std::uint32_t>(Loc->Span.getEnd().getByteOffset());
                if (Seen.emplace(Loc->CanonicalPath, B, E).second)
                {
                    Out.push_back(std::move(*Loc));
                }
            }
        };

        for (const std::string& PkgName : Data->PackageOrder)
        {
            if (Cancel.isCancelled())
            {
                return std::unexpected(QueryCancelStatus::Cancelled);
            }
            const auto EIt = Data->PackagesByName.find(PkgName);
            if (EIt == Data->PackagesByName.end() || EIt->second.Outcome.Snapshot == nullptr)
            {
                continue;
            }
            const auto& Pkg = *EIt->second.Outcome.Snapshot;
            const auto& Session = Pkg.session();

            // Locate matching DefId(s) in this package's session.
            hir::DefId TargetDefInPkg;
            hir::DefId TargetOwnerDefInPkg;
            for (std::size_t M = 0U; M < Session.moduleCount(); ++M)
            {
                for (const auto& Hdr : Session.declHeadersInModule(sema::ModuleId{static_cast<std::uint32_t>(M)}))
                {
                    if (!TargetDefInPkg.valid())
                    {
                        if (const auto CId = resolveOriginDeclIdentity(Pkg, Hdr.Def); CId && CId->matches(*TargetId))
                        {
                            TargetDefInPkg = Hdr.Def;
                        }
                    }
                    if (TargetOwnerId.has_value() && !TargetOwnerDefInPkg.valid())
                    {
                        if (const auto OId = resolveOriginDeclIdentity(Pkg, Hdr.Def); OId && OId->matches(*TargetOwnerId))
                        {
                            TargetOwnerDefInPkg = Hdr.Def;
                        }
                    }
                }
            }
            if (!TargetDefInPkg.valid())
            {
                continue;
            }

            if (TargetId->Kind == sema::SemDeclKind::Interface || TargetId->Kind == sema::SemDeclKind::Class)
            {
                const auto TargetType = Session.typeTable().findNominal(TargetDefInPkg);
                if (!TargetType.has_value())
                {
                    continue;
                }
                for (std::size_t M = 0U; M < Session.moduleCount(); ++M)
                {
                    for (const auto& Hdr : Session.declHeadersInModule(sema::ModuleId{static_cast<std::uint32_t>(M)}))
                    {
                        if (!isNominalDeclKind(Hdr.Kind) || Hdr.Def == TargetDefInPkg)
                        {
                            continue;
                        }
                        const auto CandType = Session.typeTable().findNominal(Hdr.Def);
                        if (!CandType.has_value() || *CandType == *TargetType)
                        {
                            continue;
                        }
                        if (TargetId->Kind == sema::SemDeclKind::Interface)
                        {
                            if (Session.implementsInterface(*CandType, *TargetType))
                            {
                                EmitDef(Pkg, Hdr.Def);
                            }
                        }
                        else
                        {
                            if (Session.isDerivedOrSameClass(*CandType, *TargetType))
                            {
                                EmitDef(Pkg, Hdr.Def);
                            }
                        }
                    }
                }
            }
            else if (isCallableDeclKind(TargetId->Kind) && TargetOwnerDefInPkg.valid())
            {
                const auto OwnerType = Session.typeTable().findNominal(TargetOwnerDefInPkg);
                const auto* OwnerHdr = Session.findLoadedDeclHeader(TargetOwnerDefInPkg);
                if (!OwnerType.has_value() || OwnerHdr == nullptr)
                {
                    continue;
                }
                for (std::size_t M = 0U; M < Session.moduleCount(); ++M)
                {
                    for (const auto& Hdr : Session.declHeadersInModule(sema::ModuleId{static_cast<std::uint32_t>(M)}))
                    {
                        if (!isNominalDeclKind(Hdr.Kind) || Hdr.Def == TargetOwnerDefInPkg)
                        {
                            continue;
                        }
                        const auto CandType = Session.typeTable().findNominal(Hdr.Def);
                        if (!CandType.has_value())
                        {
                            continue;
                        }
                        const auto* Hierarchy = Session.findNominalHierarchy(*CandType);
                        if (Hierarchy == nullptr)
                        {
                            continue;
                        }
                        if (OwnerHdr->Kind == sema::SemDeclKind::Interface)
                        {
                            if (const auto BIt = Hierarchy->InterfaceBindings.find(*OwnerType); BIt != Hierarchy->InterfaceBindings.end())
                            {
                                for (const auto& Binding : BIt->second)
                                {
                                    if (Binding.Requirement.MethodDef == TargetDefInPkg && Binding.BoundImpl.valid() && Binding.BoundImpl.MethodDef != TargetDefInPkg)
                                    {
                                        EmitDef(Pkg, Binding.BoundImpl.MethodDef);
                                    }
                                }
                            }
                        }
                        else if (OwnerHdr->Kind == sema::SemDeclKind::Class && Session.isDerivedOrSameClass(*CandType, *OwnerType))
                        {
                            for (const auto& MHdr : Session.declHeadersInModule(sema::ModuleId{Hdr.Def.ModuleIndex}))
                            {
                                if (MHdr.OwnerDef == Hdr.Def && MHdr.Def != TargetDefInPkg && isCallableDeclKind(MHdr.Kind) && MHdr.Name != core::NAME_None && core::NamePool::instance().text(MHdr.Name) == TargetId->Name)
                                {
                                    EmitDef(Pkg, MHdr.Def);
                                }
                            }
                        }
                    }
                }
            }
        }
        return Out;
    }

    std::expected<std::vector<HierarchySymbolItem>, QueryCancelStatus> AnalysisSnapshot::prepareTypeHierarchy(const FilePosition& Pos, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        std::vector<HierarchySymbolItem> Out;
        const auto Ctx = lookupFileContext(Data.get(), Pos.CanonicalPath);
        if (Ctx.Info == nullptr || Ctx.Snapshot == nullptr)
        {
            return Out;
        }
        const auto& Pkg = *Ctx.Snapshot;
        const auto& Session = Pkg.session();
        const auto Defs = resolveDefsAtPosition(Pkg, *Ctx.Info, Pos.ByteOffset);
        if (Defs.empty())
        {
            return Out;
        }
        hir::DefId TargetDef = Defs.front();
        const auto* Hdr = Session.findLoadedDeclHeader(TargetDef);
        if (Hdr == nullptr)
        {
            return Out;
        }
        if (Hdr->Kind == sema::SemDeclKind::TypeAlias)
        {
            if (const auto* Alias = Session.findTypeAliasDetail(TargetDef); Alias != nullptr)
            {
                const hir::TypeId NomType = unwrapToNominalType(Session.typeTable(), Alias->ResolvedTargetType);
                if (NomType.valid())
                {
                    TargetDef = Session.typeTable().get(NomType).NominalDef;
                    Hdr = Session.findLoadedDeclHeader(TargetDef);
                }
            }
        }
        if (Hdr == nullptr || !isNominalDeclKind(Hdr->Kind))
        {
            return Out;
        }
        if (auto Item = makeHierarchyItem(Data.get(), Pkg, TargetDef))
        {
            Out.push_back(std::move(*Item));
        }
        return Out;
    }

    std::expected<std::vector<HierarchySymbolItem>, QueryCancelStatus> AnalysisSnapshot::typeHierarchySupertypes(const HierarchySymbolItem& Item, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        std::vector<HierarchySymbolItem> Out;
        if (Data == nullptr || Item.Name.empty())
        {
            return Out;
        }
        std::set<std::tuple<std::string, std::string, std::uint32_t>> Seen;

        for (const std::string& PkgName : Data->PackageOrder)
        {
            if (Cancel.isCancelled())
            {
                return std::unexpected(QueryCancelStatus::Cancelled);
            }
            const auto EIt = Data->PackagesByName.find(PkgName);
            if (EIt == Data->PackagesByName.end() || EIt->second.Outcome.Snapshot == nullptr)
            {
                continue;
            }
            const auto& Pkg = *EIt->second.Outcome.Snapshot;
            const auto& Session = Pkg.session();
            for (std::size_t M = 0U; M < Session.moduleCount(); ++M)
            {
                for (const auto& Hdr : Session.declHeadersInModule(sema::ModuleId{static_cast<std::uint32_t>(M)}))
                {
                    if (!isNominalDeclKind(Hdr.Kind))
                    {
                        continue;
                    }
                    const auto CId = resolveOriginDeclIdentity(Pkg, Hdr.Def);
                    if (!CId || !matchesHierarchyItem(*CId, Item))
                    {
                        continue;
                    }
                    const auto TargetType = Session.typeTable().findNominal(Hdr.Def);
                    if (!TargetType.has_value())
                    {
                        continue;
                    }
                    const auto* Hierarchy = Session.findNominalHierarchy(*TargetType);
                    if (Hierarchy == nullptr)
                    {
                        continue;
                    }
                    auto EmitSuper = [&](hir::TypeId SuperType)
                    {
                        if (!SuperType.valid())
                        {
                            return;
                        }
                        const hir::DefId SuperDef = Session.typeTable().get(SuperType).NominalDef;
                        if (!SuperDef.valid())
                        {
                            return;
                        }
                        if (auto SuperItem = makeHierarchyItem(Data.get(), Pkg, SuperDef))
                        {
                            if (Seen.emplace(SuperItem->ModulePath, SuperItem->Name, SuperItem->ExpandedOrder).second)
                            {
                                Out.push_back(std::move(*SuperItem));
                            }
                        }
                    };
                    EmitSuper(Hierarchy->DirectBaseClass);
                    for (const hir::TypeId IfaceType : Hierarchy->DirectInterfaces)
                    {
                        EmitSuper(IfaceType);
                    }
                }
            }
        }
        return Out;
    }

    std::expected<std::vector<HierarchySymbolItem>, QueryCancelStatus> AnalysisSnapshot::typeHierarchySubtypes(const HierarchySymbolItem& Item, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        std::vector<HierarchySymbolItem> Out;
        if (Data == nullptr || Item.Name.empty())
        {
            return Out;
        }
        std::set<std::tuple<std::string, std::string, std::uint32_t>> Seen;

        for (const std::string& PkgName : Data->PackageOrder)
        {
            if (Cancel.isCancelled())
            {
                return std::unexpected(QueryCancelStatus::Cancelled);
            }
            const auto EIt = Data->PackagesByName.find(PkgName);
            if (EIt == Data->PackagesByName.end() || EIt->second.Outcome.Snapshot == nullptr)
            {
                continue;
            }
            const auto& Pkg = *EIt->second.Outcome.Snapshot;
            const auto& Session = Pkg.session();
            for (std::size_t M = 0U; M < Session.moduleCount(); ++M)
            {
                for (const auto& Hdr : Session.declHeadersInModule(sema::ModuleId{static_cast<std::uint32_t>(M)}))
                {
                    if (!isNominalDeclKind(Hdr.Kind))
                    {
                        continue;
                    }
                    const auto CandType = Session.typeTable().findNominal(Hdr.Def);
                    if (!CandType.has_value())
                    {
                        continue;
                    }
                    const auto* Hierarchy = Session.findNominalHierarchy(*CandType);
                    if (Hierarchy == nullptr)
                    {
                        continue;
                    }
                    auto TypeMatchesItem = [&](hir::TypeId BaseType) -> bool
                    {
                        if (!BaseType.valid())
                        {
                            return false;
                        }
                        const hir::DefId BaseDef = Session.typeTable().get(BaseType).NominalDef;
                        if (!BaseDef.valid())
                        {
                            return false;
                        }
                        const auto BId = resolveOriginDeclIdentity(Pkg, BaseDef);
                        return BId.has_value() && matchesHierarchyItem(*BId, Item);
                    };

                    bool IsDirectSub = TypeMatchesItem(Hierarchy->DirectBaseClass);
                    if (!IsDirectSub)
                    {
                        for (const hir::TypeId Iface : Hierarchy->DirectInterfaces)
                        {
                            if (TypeMatchesItem(Iface))
                            {
                                IsDirectSub = true;
                                break;
                            }
                        }
                    }
                    if (!IsDirectSub)
                    {
                        continue;
                    }
                    if (auto SubItem = makeHierarchyItem(Data.get(), Pkg, Hdr.Def))
                    {
                        if (Seen.emplace(SubItem->ModulePath, SubItem->Name, SubItem->ExpandedOrder).second)
                        {
                            Out.push_back(std::move(*SubItem));
                        }
                    }
                }
            }
        }
        return Out;
    }

    std::expected<std::vector<HierarchySymbolItem>, QueryCancelStatus> AnalysisSnapshot::prepareCallHierarchy(const FilePosition& Pos, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        std::vector<HierarchySymbolItem> Out;
        const auto Ctx = lookupFileContext(Data.get(), Pos.CanonicalPath);
        if (Ctx.Info == nullptr || Ctx.Snapshot == nullptr)
        {
            return Out;
        }
        const auto& Pkg = *Ctx.Snapshot;
        const auto& Session = Pkg.session();
        const auto Defs = resolveDefsAtPosition(Pkg, *Ctx.Info, Pos.ByteOffset);
        for (const hir::DefId Def : Defs)
        {
            const auto* Hdr = Session.findLoadedDeclHeader(Def);
            if (Hdr == nullptr || !isCallableDeclKind(Hdr->Kind))
            {
                continue;
            }
            if (auto Item = makeHierarchyItem(Data.get(), Pkg, Def))
            {
                Out.push_back(std::move(*Item));
                break;
            }
        }
        return Out;
    }

    std::expected<std::vector<CallHierarchyIncomingItem>, QueryCancelStatus> AnalysisSnapshot::callHierarchyIncomingCalls(const HierarchySymbolItem& Item, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        std::vector<CallHierarchyIncomingItem> Out;
        if (Data == nullptr || Item.Name.empty())
        {
            return Out;
        }

        std::map<std::tuple<std::string, std::string, std::uint32_t>, std::size_t> CallerKeyToIdx;
        std::set<std::tuple<std::size_t, std::uint32_t, std::uint32_t>> SeenCallSites;

        for (const std::string& PkgName : Data->PackageOrder)
        {
            if (Cancel.isCancelled())
            {
                return std::unexpected(QueryCancelStatus::Cancelled);
            }
            const auto EIt = Data->PackagesByName.find(PkgName);
            if (EIt == Data->PackagesByName.end() || EIt->second.Outcome.Snapshot == nullptr)
            {
                continue;
            }
            const auto& Pkg = *EIt->second.Outcome.Snapshot;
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
                    if (Body == nullptr || !Body->OwnerDef.valid())
                    {
                        continue;
                    }
                    std::vector<core::SourceRange> MatchingCallSpans;
                    auto RecordIfMatchesCallee = [&](hir::DefId CalleeDef, core::SourceRange CallSpan)
                    {
                        if (!CalleeDef.valid() || !CallSpan.isValid())
                        {
                            return;
                        }
                        if (const auto CId = resolveOriginDeclIdentity(Pkg, CalleeDef); CId && matchesHierarchyItem(*CId, Item))
                        {
                            MatchingCallSpans.push_back(CallSpan);
                        }
                    };

                    auto VisitExpr = [&](this auto&& SelfExpr, const hir::HirExpr& Expr) -> void
                    {
                        if (Expr.kind() == hir::HirExprKind::Call)
                        {
                            const auto& Call = static_cast<const hir::HirCallExpr&>(Expr);
                            if (const auto* Direct = Call.directTarget())
                            {
                                RecordIfMatchesCallee(Direct->Callee, Expr.span());
                            }
                            else if (const auto* Virtual = Call.virtualTarget())
                            {
                                RecordIfMatchesCallee(resolveVirtualCallDef(Session, *Virtual), Expr.span());
                            }
                        }
                        else if (Expr.kind() == hir::HirExprKind::Construct)
                        {
                            const auto& Ctor = static_cast<const hir::HirConstructExpr&>(Expr);
                            if (Ctor.Plan.SelectedCtorOrCopy.valid())
                            {
                                RecordIfMatchesCallee(Ctor.Plan.SelectedCtorOrCopy.MethodDef, Expr.span());
                            }
                        }
                        else if (Expr.kind() == hir::HirExprKind::HeapNew)
                        {
                            const auto& NewE = static_cast<const hir::HirHeapNewExpr&>(Expr);
                            if (NewE.Plan.SelectedCtorOrCopy.valid())
                            {
                                RecordIfMatchesCallee(NewE.Plan.SelectedCtorOrCopy.MethodDef, Expr.span());
                            }
                        }
                        hir::forEachChild(Expr, SelfExpr, [&](const hir::HirStmt& ChildStmt)
                                          {
                                              auto VisitStmt = [&](this auto&& SelfStmt, const hir::HirStmt& S) -> void
                                              {
                                                  hir::forEachChild(S, SelfExpr, SelfStmt);
                                              };
                                              VisitStmt(ChildStmt);
                                          });
                    };
                    auto VisitStmt = [&](this auto&& SelfStmt, const hir::HirStmt& S) -> void
                    {
                        hir::forEachChild(S, VisitExpr, SelfStmt);
                    };
                    hir::forEachBodyRoot(*Body, VisitStmt);

                    if (MatchingCallSpans.empty())
                    {
                        continue;
                    }
                    auto CallerItem = makeHierarchyItem(Data.get(), Pkg, Body->OwnerDef);
                    if (!CallerItem)
                    {
                        continue;
                    }
                    const auto Key = std::tuple{CallerItem->ModulePath, CallerItem->Name, CallerItem->ExpandedOrder};
                    auto [KIt, Inserted] = CallerKeyToIdx.try_emplace(Key, Out.size());
                    if (Inserted)
                    {
                        Out.push_back(CallHierarchyIncomingItem{std::move(*CallerItem), {}});
                    }
                    const std::size_t OutIdx = KIt->second;
                    for (const auto& Span : MatchingCallSpans)
                    {
                        const std::uint32_t B = static_cast<std::uint32_t>(Span.getBegin().getByteOffset());
                        const std::uint32_t E = static_cast<std::uint32_t>(Span.getEnd().getByteOffset());
                        if (SeenCallSites.emplace(OutIdx, B, E).second)
                        {
                            Out[OutIdx].FromRanges.push_back(Span);
                        }
                    }
                }
            }
        }
        return Out;
    }

    std::expected<std::vector<CallHierarchyOutgoingItem>, QueryCancelStatus> AnalysisSnapshot::callHierarchyOutgoingCalls(const HierarchySymbolItem& Item, CancellationToken Cancel) const
    {
        if (Cancel.isCancelled())
        {
            return std::unexpected(QueryCancelStatus::Cancelled);
        }
        std::vector<CallHierarchyOutgoingItem> Out;
        if (Data == nullptr || Item.Name.empty())
        {
            return Out;
        }

        std::map<std::tuple<std::string, std::string, std::uint32_t>, std::size_t> CalleeKeyToIdx;
        std::set<std::tuple<std::size_t, std::uint32_t, std::uint32_t>> SeenCallSites;

        for (const std::string& PkgName : Data->PackageOrder)
        {
            if (Cancel.isCancelled())
            {
                return std::unexpected(QueryCancelStatus::Cancelled);
            }
            const auto EIt = Data->PackagesByName.find(PkgName);
            if (EIt == Data->PackagesByName.end() || EIt->second.Outcome.Snapshot == nullptr)
            {
                continue;
            }
            const auto& Pkg = *EIt->second.Outcome.Snapshot;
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
                    if (Body == nullptr || !Body->OwnerDef.valid())
                    {
                        continue;
                    }
                    const auto OwnerId = resolveOriginDeclIdentity(Pkg, Body->OwnerDef);
                    if (!OwnerId || !matchesHierarchyItem(*OwnerId, Item))
                    {
                        continue;
                    }

                    auto RecordCallee = [&](hir::DefId CalleeDef, core::SourceRange CallSpan)
                    {
                        if (!CalleeDef.valid() || !CallSpan.isValid())
                        {
                            return;
                        }
                        const auto* CHdr = Session.findLoadedDeclHeader(CalleeDef);
                        if (CHdr == nullptr || CHdr->IsSynthesized || !isCallableDeclKind(CHdr->Kind))
                        {
                            return;
                        }
                        auto CalleeItem = makeHierarchyItem(Data.get(), Pkg, CalleeDef);
                        if (!CalleeItem)
                        {
                            return;
                        }
                        const auto Key = std::tuple{CalleeItem->ModulePath, CalleeItem->Name, CalleeItem->ExpandedOrder};
                        auto [KIt, Inserted] = CalleeKeyToIdx.try_emplace(Key, Out.size());
                        if (Inserted)
                        {
                            Out.push_back(CallHierarchyOutgoingItem{std::move(*CalleeItem), {}});
                        }
                        const std::size_t OutIdx = KIt->second;
                        const std::uint32_t B = static_cast<std::uint32_t>(CallSpan.getBegin().getByteOffset());
                        const std::uint32_t E = static_cast<std::uint32_t>(CallSpan.getEnd().getByteOffset());
                        if (SeenCallSites.emplace(OutIdx, B, E).second)
                        {
                            Out[OutIdx].FromRanges.push_back(CallSpan);
                        }
                    };

                    auto VisitExpr = [&](this auto&& SelfExpr, const hir::HirExpr& Expr) -> void
                    {
                        if (Expr.kind() == hir::HirExprKind::Call)
                        {
                            const auto& Call = static_cast<const hir::HirCallExpr&>(Expr);
                            if (const auto* Direct = Call.directTarget())
                            {
                                RecordCallee(Direct->Callee, Expr.span());
                            }
                            else if (const auto* Virtual = Call.virtualTarget())
                            {
                                RecordCallee(resolveVirtualCallDef(Session, *Virtual), Expr.span());
                            }
                        }
                        else if (Expr.kind() == hir::HirExprKind::Construct)
                        {
                            const auto& Ctor = static_cast<const hir::HirConstructExpr&>(Expr);
                            if (Ctor.Plan.SelectedCtorOrCopy.valid())
                            {
                                RecordCallee(Ctor.Plan.SelectedCtorOrCopy.MethodDef, Expr.span());
                            }
                        }
                        else if (Expr.kind() == hir::HirExprKind::HeapNew)
                        {
                            const auto& NewE = static_cast<const hir::HirHeapNewExpr&>(Expr);
                            if (NewE.Plan.SelectedCtorOrCopy.valid())
                            {
                                RecordCallee(NewE.Plan.SelectedCtorOrCopy.MethodDef, Expr.span());
                            }
                        }
                        hir::forEachChild(Expr, SelfExpr, [&](const hir::HirStmt& ChildStmt)
                                          {
                                              auto VisitStmt = [&](this auto&& SelfStmt, const hir::HirStmt& S) -> void
                                              {
                                                  hir::forEachChild(S, SelfExpr, SelfStmt);
                                              };
                                              VisitStmt(ChildStmt);
                                          });
                    };
                    auto VisitStmt = [&](this auto&& SelfStmt, const hir::HirStmt& S) -> void
                    {
                        hir::forEachChild(S, VisitExpr, SelfStmt);
                    };
                    hir::forEachBodyRoot(*Body, VisitStmt);
                }
            }
        }
        return Out;
    }
} // namespace ink::toolchain::ide
