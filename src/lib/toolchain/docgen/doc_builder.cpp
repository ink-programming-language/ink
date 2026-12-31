#include "ink/toolchain/docgen/doc_builder.h"

#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/hex.h"
#include "ink/frontend/context.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_key_encoder.h"

#include <algorithm>
#include <cctype>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace ink::toolchain::docgen
{
    namespace
    {
        std::string_view visibilityPrefix(frontend::ast::VisibilityKind Vis) noexcept
        {
            switch (Vis)
            {
            case frontend::ast::VisibilityKind::Public:
                return "public ";
            case frontend::ast::VisibilityKind::Private:
                return "private ";
            case frontend::ast::VisibilityKind::Default:
                return "";
            }
            return "";
        }

        bool isDocumentableDeclKind(sema::SemDeclKind Kind) noexcept
        {
            switch (Kind)
            {
            case sema::SemDeclKind::Function:
            case sema::SemDeclKind::Method:
            case sema::SemDeclKind::Constructor:
            case sema::SemDeclKind::Struct:
            case sema::SemDeclKind::Class:
            case sema::SemDeclKind::Union:
            case sema::SemDeclKind::Enum:
            case sema::SemDeclKind::EnumVariant:
            case sema::SemDeclKind::Interface:
            case sema::SemDeclKind::TypeAlias:
            case sema::SemDeclKind::GlobalVar:
            case sema::SemDeclKind::StaticField:
            case sema::SemDeclKind::Field:
            case sema::SemDeclKind::Attribute:
            case sema::SemDeclKind::Decorator:
                return true;
            default:
                return false;
            }
        }

        std::string buildCanonicalDeclPath(const sema::SemaSession& Session, const sema::SemDeclHeader& Header)
        {
            std::vector<std::string> Parts;
            hir::DefId Cursor = Header.Def;
            std::unordered_set<std::uint64_t> Seen;
            while (Cursor.valid())
            {
                const std::uint64_t Key = Cursor.packed();
                if (!Seen.insert(Key).second)
                {
                    break;
                }
                const sema::SemDeclHeader* H = Session.findLoadedDeclHeader(Cursor);
                if (H == nullptr || H->Kind == sema::SemDeclKind::Module)
                {
                    break;
                }
                const std::string_view NameStr = core::NamePool::instance().text(H->Name);
                if (!NameStr.empty())
                {
                    Parts.emplace_back(NameStr);
                }
                if (!H->OwnerDef.valid() || H->OwnerDef == Cursor)
                {
                    break;
                }
                Cursor = H->OwnerDef;
            }
            std::reverse(Parts.begin(), Parts.end());
            const sema::ModuleInterface* Mod = Session.getModule(sema::ModuleId{Header.Def.ModuleIndex});
            std::string Out = Mod != nullptr ? std::string(Mod->canonicalPath()) : std::string();
            for (const auto& P : Parts)
            {
                if (!Out.empty())
                {
                    Out.push_back('.');
                }
                Out.append(P);
            }
            return Out;
        }

        std::string renderItemSignature(const sema::SemaSession& Session, const sema::SemDeclHeader& Header)
        {
            return renderDeclSignature(Session, Header, DeclSignatureStyle::Doc);
        }

        // Percent-decode UTF-8 once; '+' remains literal per arch-quality-doc-links.
        std::optional<std::string> percentDecodeOnce(std::string_view Input)
        {
            std::string Out;
            Out.reserve(Input.size());
            for (std::size_t I = 0U; I < Input.size(); ++I)
            {
                if (Input[I] == '%')
                {
                    if (I + 2U >= Input.size())
                    {
                        return std::nullopt;
                    }
                    const int Hi = core::hexDigitValue(Input[I + 1U]);
                    const int Lo = core::hexDigitValue(Input[I + 2U]);
                    if (Hi < 0 || Lo < 0)
                    {
                        return std::nullopt;
                    }
                    Out.push_back(static_cast<char>((Hi << 4) | Lo));
                    I += 2U;
                }
                else
                {
                    Out.push_back(Input[I]);
                }
            }
            return Out;
        }

        struct MarkdownLinkOccurrence
        {
                core::SourceRange Span;
                std::string Target;
        };

        // Extract markdown link destinations `[label](target)` outside fenced code blocks and inline code spans.
        std::vector<MarkdownLinkOccurrence> extractMarkdownLinks(std::string_view Markdown)
        {
            std::vector<MarkdownLinkOccurrence> Out;
            bool InFence = false;
            char FenceChar = '`';
            std::size_t FenceLen = 0U;

            std::size_t Pos = 0U;
            while (Pos < Markdown.size())
            {
                const std::size_t LineStart = Pos;
                std::size_t LineEnd = Markdown.find('\n', Pos);
                if (LineEnd == std::string_view::npos)
                {
                    LineEnd = Markdown.size();
                }
                const std::string_view Line = Markdown.substr(LineStart, LineEnd - LineStart);

                // Check for fenced code block opening/closing (up to 3 leading spaces).
                std::size_t Trim = 0U;
                while (Trim < Line.size() && Trim < 3U && Line[Trim] == ' ')
                {
                    ++Trim;
                }
                if (Trim < Line.size() && (Line[Trim] == '`' || Line[Trim] == '~'))
                {
                    const char Ch = Line[Trim];
                    std::size_t Run = 0U;
                    while (Trim + Run < Line.size() && Line[Trim + Run] == Ch)
                    {
                        ++Run;
                    }
                    if (Run >= 3U)
                    {
                        if (!InFence)
                        {
                            InFence = true;
                            FenceChar = Ch;
                            FenceLen = Run;
                            Pos = LineEnd < Markdown.size() ? LineEnd + 1U : LineEnd;
                            continue;
                        }
                        if (Ch == FenceChar && Run >= FenceLen)
                        {
                            InFence = false;
                            Pos = LineEnd < Markdown.size() ? LineEnd + 1U : LineEnd;
                            continue;
                        }
                    }
                }

                if (!InFence)
                {
                    std::size_t I = LineStart;
                    std::size_t InlineBackticks = 0U;
                    while (I < LineEnd)
                    {
                        if (Markdown[I] == '`')
                        {
                            std::size_t Run = 0U;
                            while (I + Run < LineEnd && Markdown[I + Run] == '`')
                            {
                                ++Run;
                            }
                            if (InlineBackticks == 0U)
                            {
                                InlineBackticks = Run;
                            }
                            else if (Run == InlineBackticks)
                            {
                                InlineBackticks = 0U;
                            }
                            I += Run;
                            continue;
                        }
                        if (InlineBackticks == 0U && Markdown[I] == '[')
                        {
                            // Scan for matching `](` on the same line (outside inline code).
                            std::size_t J = I + 1U;
                            std::size_t InnerBackticks = 0U;
                            bool FoundClose = false;
                            while (J < LineEnd)
                            {
                                if (Markdown[J] == '`')
                                {
                                    std::size_t Run = 0U;
                                    while (J + Run < LineEnd && Markdown[J + Run] == '`')
                                    {
                                        ++Run;
                                    }
                                    if (InnerBackticks == 0U)
                                    {
                                        InnerBackticks = Run;
                                    }
                                    else if (Run == InnerBackticks)
                                    {
                                        InnerBackticks = 0U;
                                    }
                                    J += Run;
                                    continue;
                                }
                                if (InnerBackticks == 0U && Markdown[J] == ']')
                                {
                                    FoundClose = true;
                                    break;
                                }
                                ++J;
                            }
                            if (FoundClose && J + 1U < LineEnd && Markdown[J + 1U] == '(')
                            {
                                const std::size_t TargetStart = J + 2U;
                                std::size_t K = TargetStart;
                                int ParenDepth = 1;
                                while (K < LineEnd && ParenDepth > 0)
                                {
                                    if (Markdown[K] == '(')
                                    {
                                        ++ParenDepth;
                                    }
                                    else if (Markdown[K] == ')')
                                    {
                                        --ParenDepth;
                                        if (ParenDepth == 0)
                                        {
                                            break;
                                        }
                                    }
                                    ++K;
                                }
                                if (ParenDepth == 0)
                                {
                                    std::string_view RawDest = Markdown.substr(TargetStart, K - TargetStart);
                                    while (!RawDest.empty() && (RawDest.front() == ' ' || RawDest.front() == '\t'))
                                    {
                                        RawDest.remove_prefix(1U);
                                    }
                                    while (!RawDest.empty() && (RawDest.back() == ' ' || RawDest.back() == '\t'))
                                    {
                                        RawDest.remove_suffix(1U);
                                    }
                                    if (RawDest.size() >= 2U && RawDest.front() == '<' && RawDest.back() == '>')
                                    {
                                        RawDest = RawDest.substr(1U, RawDest.size() - 2U);
                                    }
                                    Out.push_back(MarkdownLinkOccurrence{
                                        core::SourceRange(core::SourceLocation::fromByteOffset(static_cast<std::uint32_t>(TargetStart)), core::SourceLocation::fromByteOffset(static_cast<std::uint32_t>(K))),
                                        std::string(RawDest),
                                    });
                                    I = K + 1U;
                                    continue;
                                }
                            }
                        }
                        ++I;
                    }
                }

                Pos = LineEnd < Markdown.size() ? LineEnd + 1U : LineEnd;
            }
            return Out;
        }

        bool isValidDottedLinkPath(std::string_view Path) noexcept
        {
            if (Path.empty() || Path.front() == '.' || Path.back() == '.')
            {
                return false;
            }
            bool PrevDot = false;
            for (const char Ch : Path)
            {
                if (Ch == '.')
                {
                    if (PrevDot)
                    {
                        return false;
                    }
                    PrevDot = true;
                    continue;
                }
                PrevDot = false;
                if (std::isspace(static_cast<unsigned char>(Ch)) != 0 || Ch == '/' || Ch == '?' || Ch == '#' || Ch == ':')
                {
                    return false;
                }
            }
            return true;
        }

        void validateCrossLinksForModel(DocPackageModel& Model, const DocBuildOptions& Options, const std::unordered_map<std::string, std::string>& KnownExternalPackages, const std::unordered_map<std::string, std::array<std::uint8_t, 16>>& KnownExternalUuids, const sema::SemaSession* Session, const std::unordered_map<std::string, const sema::SemDeclHeader*>& HeadersByStableKey)
        {
            // Build combined lookup index across local package + TargetIndexes (verifying BuildUuid when known).
            struct IndexedItem
            {
                    std::string PackageName;
                    const DocItemEntry* Entry = nullptr;
            };
            std::unordered_map<std::string, std::vector<IndexedItem>> ByCanonicalPath;
            std::unordered_set<std::string> IndexedPackageNames;
            std::unordered_set<std::string> MismatchedExternalPkgs;
            IndexedPackageNames.insert(Model.PackageName);

            auto IndexPackage = [&](const DocPackageModel& Pkg)
            {
                if (Pkg.PackageName != Model.PackageName && Pkg.BuildUuid.has_value())
                {
                    if (const auto It = KnownExternalUuids.find(Pkg.PackageName); It != KnownExternalUuids.end() && It->second != *Pkg.BuildUuid)
                    {
                        MismatchedExternalPkgs.insert(Pkg.PackageName);
                        return;
                    }
                }
                IndexedPackageNames.insert(Pkg.PackageName);
                for (const auto& Entry : Pkg.Items)
                {
                    ByCanonicalPath[Entry.CanonicalPath].push_back(IndexedItem{Pkg.PackageName, &Entry});
                }
            };
            IndexPackage(Model);
            for (const auto& ExternalPkg : Options.TargetIndexes)
            {
                IndexPackage(ExternalPkg);
            }

            const auto isCandidateVisibleFrom = [&](const IndexedItem& Cand, const DocItemEntry& SourceItem) -> bool
            {
                if (Cand.PackageName != Model.PackageName)
                {
                    // Cross-package visibility requires explicit `public` (rejecting both `private` and package-internal `default`).
                    if (Cand.Entry->Visibility != frontend::ast::VisibilityKind::Public)
                    {
                        return false;
                    }
                    // When checking against a SemaSession or metadata dependency set, ensure target package is an allowed dependency or explicit external root.
                    if (!KnownExternalPackages.contains(Cand.PackageName) && !Options.ExternHtmlRootUrls.contains(Cand.PackageName))
                    {
                        return false;
                    }
                    return true;
                }
                // Same-package cross-module visibility: `private` items are only visible within the same module.
                if (Cand.Entry->Visibility == frontend::ast::VisibilityKind::Private && Cand.Entry->ModulePath != SourceItem.ModulePath)
                {
                    return false;
                }
                return true;
            };

            const auto resolveViaDefiningScope = [&](const DocItemEntry& SourceItem, std::string_view PathPart) -> std::vector<const DocItemEntry*>
            {
                std::vector<const DocItemEntry*> Found;
                if (Session == nullptr)
                {
                    return Found;
                }
                const auto HIt = HeadersByStableKey.find(SourceItem.StableDeclKeyBytes);
                if (HIt == HeadersByStableKey.end() || HIt->second == nullptr)
                {
                    return Found;
                }
                const sema::SemDeclHeader* SourceHeader = HIt->second;
                std::vector<core::Name> Segments;
                std::size_t SegStart = 0U;
                while (SegStart <= PathPart.size())
                {
                    const std::size_t Dot = PathPart.find('.', SegStart);
                    const std::string_view Seg = Dot == std::string_view::npos ? PathPart.substr(SegStart) : PathPart.substr(SegStart, Dot - SegStart);
                    if (!Seg.empty())
                    {
                        Segments.push_back(core::NamePool::instance().intern(Seg));
                    }
                    if (Dot == std::string_view::npos)
                    {
                        break;
                    }
                    SegStart = Dot + 1U;
                }
                if (Segments.empty())
                {
                    return Found;
                }

                std::unordered_set<std::string> SeenCanonical;
                auto CollectFromPath = [&](const std::string& CanonPath)
                {
                    if (!SeenCanonical.insert(CanonPath).second)
                    {
                        return;
                    }
                    if (const auto It = ByCanonicalPath.find(CanonPath); It != ByCanonicalPath.end())
                    {
                        for (const auto& Cand : It->second)
                        {
                            if (isCandidateVisibleFrom(Cand, SourceItem))
                            {
                                Found.push_back(Cand.Entry);
                            }
                        }
                    }
                };

                // 1) Resolve single-segment or leading-symbol paths in the defining lexical scope chain (honoring imports & aliases).
                if (SourceHeader->LexicalScope.valid())
                {
                    sema::ScopeId Cur = SourceHeader->LexicalScope;
                    std::unordered_set<std::uint32_t> VisitedScopes;
                    while (Cur.valid() && VisitedScopes.insert(Cur.Index).second)
                    {
                        const auto& ScopeNode = Session->nameResolver().scope(Cur);
                        if (const auto SymIt = ScopeNode.Symbols.find(Segments.front()); SymIt != ScopeNode.Symbols.end() && !SymIt->second.empty())
                        {
                            for (const auto& Binding : SymIt->second)
                            {
                                if (!Binding.Def.valid())
                                {
                                    continue;
                                }
                                if (const auto* TargetHdr = Session->findLoadedDeclHeader(Binding.Def); TargetHdr != nullptr)
                                {
                                    std::string BasePath = buildCanonicalDeclPath(*Session, *TargetHdr);
                                    for (std::size_t I = 1U; I < Segments.size(); ++I)
                                    {
                                        BasePath.push_back('.');
                                        BasePath.append(core::NamePool::instance().text(Segments[I]));
                                    }
                                    CollectFromPath(BasePath);
                                }
                            }
                            if (!Found.empty())
                            {
                                return Found;
                            }
                        }
                        Cur = ScopeNode.Parent;
                    }
                }

                // 2) Resolve module namespace imports / aliases from the defining module's NamespaceTreeNode.
                const sema::ModuleId OwnerMod{SourceHeader->Def.ModuleIndex};
                if (const auto* Tree = Session->nameResolver().moduleNamespaceTree(OwnerMod); Tree != nullptr)
                {
                    const sema::NamespaceTreeNode* Node = Tree;
                    std::optional<sema::ModuleId> BestMod;
                    std::size_t BestDepth = 0U;
                    for (std::size_t I = 0U; I < Segments.size(); ++I)
                    {
                        const auto CIt = Node->Children.find(Segments[I]);
                        if (CIt == Node->Children.end() || CIt->second == nullptr)
                        {
                            break;
                        }
                        Node = CIt->second.get();
                        if (Node->BoundModule.has_value())
                        {
                            BestMod = Node->BoundModule;
                            BestDepth = I + 1U;
                        }
                    }
                    if (BestMod.has_value())
                    {
                        if (const auto* ModIface = Session->getModule(*BestMod); ModIface != nullptr)
                        {
                            std::string Path(ModIface->canonicalPath());
                            for (std::size_t I = BestDepth; I < Segments.size(); ++I)
                            {
                                Path.push_back('.');
                                Path.append(core::NamePool::instance().text(Segments[I]));
                            }
                            CollectFromPath(Path);
                        }
                    }
                }
                return Found;
            };

            for (auto& Item : Model.Items)
            {
                if (Item.DocMarkdown.Status == DocBodyStatus::Unavailable)
                {
                    Model.UnverifiedItems.push_back(Item.StableDeclKeyBytes);
                    continue;
                }
                if (Item.DocMarkdown.Status != DocBodyStatus::Present || Item.DocMarkdown.Markdown.empty())
                {
                    continue;
                }

                const auto Links = extractMarkdownLinks(Item.DocMarkdown.Markdown);
                for (const auto& Link : Links)
                {
                    if (!Link.Target.starts_with("ink:"))
                    {
                        continue;
                    }
                    const std::string_view Body = std::string_view(Link.Target).substr(4U);
                    std::string_view PathPart = Body;
                    std::optional<std::string> ExpectedSig;
                    bool SyntaxError = false;

                    if (const std::size_t QPos = Body.find('?'); QPos != std::string_view::npos)
                    {
                        PathPart = Body.substr(0U, QPos);
                        const std::string_view Query = Body.substr(QPos + 1U);
                        if (!Query.starts_with("sig="))
                        {
                            SyntaxError = true;
                        }
                        else
                        {
                            ExpectedSig = percentDecodeOnce(Query.substr(4U));
                            if (!ExpectedSig.has_value())
                            {
                                SyntaxError = true;
                            }
                        }
                    }

                    if (SyntaxError || !isValidDottedLinkPath(PathPart))
                    {
                        Item.InvalidLinks.push_back(Link.Span);
                        Item.InvalidLinkDetails.push_back({Link.Span, Link.Target, "malformed ink: link target"});
                        continue;
                    }

                    const std::size_t FirstDot = PathPart.find('.');
                    const std::string RootSeg(FirstDot == std::string_view::npos ? PathPart : PathPart.substr(0U, FirstDot));
                    if (MismatchedExternalPkgs.contains(RootSeg))
                    {
                        Item.UnverifiedLinks.push_back(UnverifiedDocLink{Link.Span, "target index BuildUuid mismatch for external package '" + RootSeg + "'"});
                        continue;
                    }

                    // Candidate lookup:
                    // 1) Defining lexical scope / module imports & aliases (when Session is available).
                    // 2) Relative to defining module (`Item.ModulePath + "." + PathPart`) within the same package.
                    // 3) Exact canonical path (`PathPart`) with full package/module visibility check.
                    std::vector<const DocItemEntry*> Candidates = resolveViaDefiningScope(Item, PathPart);
                    if (Candidates.empty() && !Item.ModulePath.empty())
                    {
                        const std::string LocalQualified = Item.ModulePath + "." + std::string(PathPart);
                        if (const auto It = ByCanonicalPath.find(LocalQualified); It != ByCanonicalPath.end())
                        {
                            for (const auto& Cand : It->second)
                            {
                                if (isCandidateVisibleFrom(Cand, Item))
                                {
                                    Candidates.push_back(Cand.Entry);
                                }
                            }
                        }
                    }
                    if (Candidates.empty())
                    {
                        if (const auto It = ByCanonicalPath.find(std::string(PathPart)); It != ByCanonicalPath.end())
                        {
                            for (const auto& Cand : It->second)
                            {
                                if (isCandidateVisibleFrom(Cand, Item))
                                {
                                    Candidates.push_back(Cand.Entry);
                                }
                            }
                        }
                    }

                    const bool IsUnindexedExternal = Candidates.empty() && !IndexedPackageNames.contains(RootSeg) && (Options.ExternHtmlRootUrls.contains(RootSeg) || KnownExternalPackages.contains(RootSeg));
                    if (IsUnindexedExternal)
                    {
                        Item.UnverifiedLinks.push_back(UnverifiedDocLink{Link.Span, "missing target index for external package '" + RootSeg + "'"});
                        continue;
                    }

                    // In metadata-only mode (Session == nullptr), relative/imported paths without a known package root cannot be resolved without the defining lexical scope.
                    if (Candidates.empty() && Session == nullptr && !IndexedPackageNames.contains(RootSeg) && !KnownExternalPackages.contains(RootSeg))
                    {
                        Item.UnverifiedLinks.push_back(UnverifiedDocLink{Link.Span, "defining scope unavailable in metadata-only mode for '" + std::string(PathPart) + "'"});
                        continue;
                    }

                    // Filter by exact RenderedSignature when `?sig=` is provided.
                    if (ExpectedSig.has_value())
                    {
                        std::vector<const DocItemEntry*> Filtered;
                        for (const DocItemEntry* Cand : Candidates)
                        {
                            if (Cand->RenderedSignature == *ExpectedSig)
                            {
                                Filtered.push_back(Cand);
                            }
                        }
                        Candidates = std::move(Filtered);
                    }

                    if (Candidates.size() == 1U)
                    {
                        Item.ResolvedLinks.push_back(ResolvedDocLink{Link.Span, Candidates.front()->StableDeclKeyBytes});
                    }
                    else
                    {
                        Item.InvalidLinks.push_back(Link.Span);
                        const std::string Reason = Candidates.empty() ? "unresolved target symbol" : "ambiguous overloaded symbol; disambiguate with ?sig=<signature>";
                        Item.InvalidLinkDetails.push_back({Link.Span, Link.Target, Reason});
                    }
                }
            }
        }

        void populateDocItemSemanticFields(const sema::SemaSession& Session, sema::ModuleId ModId, const sema::SemDeclHeader& H, DocItemEntry& Entry)
        {
            Entry.IsComptimeOnly = H.IsComptime;
            if (H.DecodedAttrs != nullptr)
            {
                Entry.IsDeprecated = H.DecodedAttrs->IsDeprecated;
            }
            if (const auto* FnDetail = Session.findFunctionDetail(H.Def); FnDetail != nullptr)
            {
                Entry.IsComptimeOnly = Entry.IsComptimeOnly || FnDetail->IsComptimeOnly;
            }
            if (H.Kind == sema::SemDeclKind::Struct || H.Kind == sema::SemDeclKind::Class || H.Kind == sema::SemDeclKind::Union || H.Kind == sema::SemDeclKind::Enum || H.Kind == sema::SemDeclKind::Interface)
            {
                if (const auto NomTy = Session.typeTable().findNominal(H.Def); NomTy.has_value())
                {
                    if (const auto* Layout = Session.findComputedLayout(*NomTy); Layout != nullptr)
                    {
                        Entry.ByteSize = Layout->ByteSize;
                        Entry.ByteAlign = Layout->ByteAlign;
                    }
                    if (const auto* Hier = Session.findNominalHierarchy(*NomTy); Hier != nullptr)
                    {
                        for (const hir::TypeId Iface : Hier->AllInterfaces)
                        {
                            Entry.ImplementedInterfaces.push_back(sema::formatTypeName(Session, Iface));
                        }
                        std::sort(Entry.ImplementedInterfaces.begin(), Entry.ImplementedInterfaces.end());
                    }
                    for (const hir::DefId ExtDef : Session.extendRegistry().loadedVisibleExtensionsFor(ModId, std::nullopt))
                    {
                        const auto* ValExt = Session.findValidatedExtend(ExtDef);
                        if (ValExt == nullptr || ValExt->ConcreteTargetType != *NomTy)
                        {
                            continue;
                        }
                        if (const auto* ExtCont = Session.findExpandedContainer(ExtDef, nullptr); ExtCont != nullptr)
                        {
                            for (const hir::DefId MDef : ExtCont->OrderedDecls)
                            {
                                if (const auto* MHdr = Session.findLoadedDeclHeader(MDef); MHdr != nullptr)
                                {
                                    Entry.VisibleExtendMethods.push_back(renderItemSignature(Session, *MHdr));
                                }
                            }
                        }
                    }
                }
            }
            if (H.Kind == sema::SemDeclKind::GlobalVar || H.Kind == sema::SemDeclKind::StaticField)
            {
                if (const auto Val = Session.findComptimeConstVal(H.Def, nullptr); Val.has_value())
                {
                    Entry.ComptimeValueText = sema::formatComptimeValue(Session, *Val);
                }
            }
        }

        std::string normalizeSingleLineWhitespace(std::string_view Text)
        {
            std::string Out;
            Out.reserve(Text.size());
            bool PrevSpace = false;
            for (const unsigned char Ch : Text)
            {
                if (Ch == ' ' || Ch == '\t' || Ch == '\r' || Ch == '\n')
                {
                    if (!Out.empty() && !PrevSpace)
                    {
                        Out.push_back(' ');
                        PrevSpace = true;
                    }
                }
                else
                {
                    Out.push_back(static_cast<char>(Ch));
                    PrevSpace = false;
                }
            }
            while (!Out.empty() && Out.back() == ' ')
            {
                Out.pop_back();
            }
            return Out;
        }

        void appendTemplateParamsSignature(const sema::SemaSession& Session, const sema::TemplateSkeleton* Skel, std::ostringstream& Os)
        {
            if (Skel == nullptr || Skel->Params.empty())
            {
                return;
            }
            Os << "template[";
            for (std::size_t I = 0U; I < Skel->Params.size(); ++I)
            {
                if (I > 0U)
                {
                    Os << ", ";
                }
                const auto& P = Skel->Params[I];
                if (P.IsPack)
                {
                    Os << "...";
                }
                Os << core::NamePool::instance().text(P.Name) << ": ";
                if (P.IsTypeParam)
                {
                    Os << "type";
                }
                else if (P.ResolvedValueParamType.valid())
                {
                    Os << sema::formatTypeName(Session, P.ResolvedValueParamType);
                }
                else
                {
                    Os << "const";
                }
            }
            Os << "]";
        }

        void appendWhereClauseSignature(const sema::SemaSession& Session, const sema::SemDeclHeader& Header, const sema::TemplateSkeleton* Skel, std::ostringstream& Os)
        {
            if (Skel == nullptr || Skel->WhereAst == nullptr)
            {
                return;
            }
            if (Header.Origin.Source.valid())
            {
                if (const auto Buf = Session.context().sourceManager().findSource(Header.Origin.Source); Buf != nullptr && Buf->hasSourceText())
                {
                    const auto Text = core::sourceTextInRange(Buf->text(), Skel->WhereAst->Span);
                    const std::string Norm = normalizeSingleLineWhitespace(Text);
                    if (!Norm.empty())
                    {
                        Os << " " << Norm;
                        return;
                    }
                }
            }
            Os << " where (...)";
        }
        std::string targetSummaryString(const target::TargetContext& Target)
        {
            const std::string Triple = Target.formatTriple();
            if (!Triple.empty())
            {
                return Triple;
            }
            return std::string(target::targetArchName(Target.arch())) + "-" + std::string(target::targetOSName(Target.os()));
        }
    } // namespace

    std::string renderDeclSignature(const sema::SemaSession& Session, const sema::SemDeclHeader& Header, DeclSignatureStyle Style)
    {
        const bool IsIde = Style == DeclSignatureStyle::Ide;
        const sema::TemplateSkeleton* Skel = Header.IsTemplate ? Session.findTemplateSkeleton(Header.Def) : nullptr;
        std::ostringstream Os;
        if (!IsIde && Header.DecodedAttrs != nullptr)
        {
            if (Header.DecodedAttrs->IsReprC)
            {
                Os << "#[repr(\"C\")] ";
            }
            if (Header.DecodedAttrs->IsPacked)
            {
                Os << "#[packed] ";
            }
            if (Header.DecodedAttrs->ExplicitAlign > 0U)
            {
                Os << "#[align(" << Header.DecodedAttrs->ExplicitAlign << ")] ";
            }
        }
        Os << visibilityPrefix(Header.Visibility);
        if (Header.IsComptime)
        {
            Os << "comptime ";
        }
        if (Header.IsStatic)
        {
            Os << "static ";
        }
        if (Header.IsAsync)
        {
            Os << "async ";
        }
        if (Header.IsGenerator)
        {
            Os << "generator ";
        }

        const std::string_view NameStr = (IsIde && Header.Name == core::NAME_None) ? std::string_view("<anon>") : core::NamePool::instance().text(Header.Name);
        switch (Header.Kind)
        {
        case sema::SemDeclKind::Function:
        case sema::SemDeclKind::Method:
        case sema::SemDeclKind::Constructor:
        case sema::SemDeclKind::DeinitMethod:
            {
                if (Header.Kind == sema::SemDeclKind::Constructor)
                {
                    Os << "init ";
                }
                else if (Header.Kind == sema::SemDeclKind::DeinitMethod)
                {
                    Os << "deinit ";
                }
                else
                {
                    Os << "func ";
                }
                Os << NameStr;
                if (Skel != nullptr && !Skel->Params.empty())
                {
                    Os << " ";
                    appendTemplateParamsSignature(Session, Skel, Os);
                }
                Os << "(";
                const sema::SemFunctionDetail* Detail = Session.findFunctionDetail(Header.Def);
                if (Detail != nullptr)
                {
                    bool First = true;
                    if (Detail->Signature.HasReceiver)
                    {
                        if (Detail->Signature.ReceiverIsMutRef)
                        {
                            Os << "&self";
                        }
                        else if (Detail->Signature.ReceiverIsConstRef)
                        {
                            Os << "&const self";
                        }
                        else
                        {
                            Os << "self";
                        }
                        First = false;
                    }
                    const std::size_t ParamCount = IsIde ? Detail->Signature.Params.size() : std::max(Detail->Signature.Params.size(), Detail->Signature.CanonicalSig.Params.size());
                    for (std::size_t I = 0U; I < ParamCount; ++I)
                    {
                        if (!First)
                        {
                            Os << ", ";
                        }
                        First = false;
                        if (I < Detail->Signature.Params.size() && !Detail->Signature.Params[I].IsAnonymous && Detail->Signature.Params[I].Name != core::NAME_None)
                        {
                            Os << core::NamePool::instance().text(Detail->Signature.Params[I].Name) << ": ";
                        }
                        if (IsIde)
                        {
                            Os << sema::formatTypeName(Session, Detail->Signature.Params[I].Type);
                        }
                        else
                        {
                            const hir::TypeId ParamTy = I < Detail->Signature.CanonicalSig.Params.size() ? Detail->Signature.CanonicalSig.Params[I].Type : (I < Detail->Signature.Params.size() ? Detail->Signature.Params[I].Type : hir::TypeId{});
                            Os << (ParamTy.valid() ? sema::formatTypeName(Session, ParamTy) : "<unknown>");
                        }
                    }
                    if (Detail->Signature.CanonicalSig.IsCVariadic)
                    {
                        if (!First)
                        {
                            Os << ", ";
                        }
                        Os << "...";
                    }
                    Os << ") -> ";
                    const hir::TypeId RetTy = Detail->Signature.CanonicalSig.ReturnType;
                    if (IsIde)
                    {
                        Os << sema::formatTypeName(Session, RetTy);
                    }
                    else
                    {
                        Os << (RetTy.valid() ? sema::formatTypeName(Session, RetTy) : "void");
                    }
                }
                else
                {
                    Os << ")";
                }
                appendWhereClauseSignature(Session, Header, Skel, Os);
                break;
            }
        case sema::SemDeclKind::Struct:
            Os << "struct " << NameStr;
            if (Skel != nullptr && !Skel->Params.empty())
            {
                Os << " ";
                appendTemplateParamsSignature(Session, Skel, Os);
            }
            appendWhereClauseSignature(Session, Header, Skel, Os);
            break;
        case sema::SemDeclKind::Class:
            Os << "class " << NameStr;
            if (Skel != nullptr && !Skel->Params.empty())
            {
                Os << " ";
                appendTemplateParamsSignature(Session, Skel, Os);
            }
            appendWhereClauseSignature(Session, Header, Skel, Os);
            break;
        case sema::SemDeclKind::Union:
            Os << "union " << NameStr;
            if (Skel != nullptr && !Skel->Params.empty())
            {
                Os << " ";
                appendTemplateParamsSignature(Session, Skel, Os);
            }
            appendWhereClauseSignature(Session, Header, Skel, Os);
            break;
        case sema::SemDeclKind::Enum:
            Os << "enum " << NameStr;
            if (Skel != nullptr && !Skel->Params.empty())
            {
                Os << " ";
                appendTemplateParamsSignature(Session, Skel, Os);
            }
            appendWhereClauseSignature(Session, Header, Skel, Os);
            break;
        case sema::SemDeclKind::Interface:
            Os << "interface " << NameStr;
            if (Skel != nullptr && !Skel->Params.empty())
            {
                Os << " ";
                appendTemplateParamsSignature(Session, Skel, Os);
            }
            appendWhereClauseSignature(Session, Header, Skel, Os);
            break;
        case sema::SemDeclKind::TypeAlias:
            {
                Os << "using " << NameStr;
                if (Skel != nullptr && !Skel->Params.empty())
                {
                    Os << " ";
                    appendTemplateParamsSignature(Session, Skel, Os);
                }
                if (const auto* Alias = Session.findTypeAliasDetail(Header.Def); Alias != nullptr && Alias->ResolvedTargetType.valid())
                {
                    Os << " = " << sema::formatTypeName(Session, Alias->ResolvedTargetType);
                }
                appendWhereClauseSignature(Session, Header, Skel, Os);
                break;
            }
        case sema::SemDeclKind::GlobalVar:
        case sema::SemDeclKind::StaticField:
        case sema::SemDeclKind::Field:
        case sema::SemDeclKind::LocalVar:
        case sema::SemDeclKind::Param:
            {
                const auto* Var = Session.findVarDetail(Header.Def);
                if (IsIde)
                {
                    if (Var != nullptr)
                    {
                        Os << (Var->Mutability == frontend::ast::MutabilityKind::Var ? "var " : "const ") << NameStr << ": " << sema::formatTypeName(Session, Var->Type);
                    }
                    else
                    {
                        Os << "const " << NameStr;
                    }
                }
                else
                {
                    if (Header.Kind != sema::SemDeclKind::Field)
                    {
                        Os << (Var != nullptr && Var->Mutability == frontend::ast::MutabilityKind::Var ? "var " : "const ");
                    }
                    Os << NameStr;
                    if (Var != nullptr && Var->Type.valid())
                    {
                        Os << ": " << sema::formatTypeName(Session, Var->Type);
                    }
                }
                break;
            }
        case sema::SemDeclKind::EnumVariant:
            Os << NameStr;
            break;
        case sema::SemDeclKind::Attribute:
            Os << "attribute " << NameStr;
            break;
        case sema::SemDeclKind::Decorator:
            Os << "decorator " << NameStr;
            break;
        default:
            Os << NameStr;
            break;
        }
        return Os.str();
    }

    DocModelBuilder::DocModelBuilder(const DocCommentExtractor* Extractor)
        : Extractor(Extractor)
    {
    }

    std::expected<DocPackageModel, core::Diagnostic> DocModelBuilder::buildFromSession(const sema::SemaSession& Session, std::span<const sema::ModuleId> Modules, const DocBuildOptions& Options)
    {
        if (Extractor == nullptr)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolDocCheckIncomplete>({}, Session.options().CurrentPackageName, "DocCommentExtractor is required for buildFromSession"));
        }

        sema::TypeKeyEncoder KeyEncoder(Session);
        static_cast<void>(KeyEncoder.prepareStableDeclKeys(Modules));

        DocPackageModel Model;
        Model.PackageName = Session.options().CurrentPackageName;
        Model.SemVer = Session.options().PackageSemVer;
        Model.TargetTriple = targetSummaryString(Session.target());

        std::vector<sema::ModuleId> SortedModules(Modules.begin(), Modules.end());
        std::sort(SortedModules.begin(), SortedModules.end(), [&](sema::ModuleId A, sema::ModuleId B)
                  {
                      const auto* MA = Session.getModule(A);
                      const auto* MB = Session.getModule(B);
                      const std::string_view PA = MA != nullptr ? MA->canonicalPath() : std::string_view{};
                      const std::string_view PB = MB != nullptr ? MB->canonicalPath() : std::string_view{};
                      return PA < PB;
                  });

        std::unordered_map<std::string, const sema::SemDeclHeader*> HeadersByStableKey;
        for (const sema::ModuleId ModId : SortedModules)
        {
            const sema::ModuleInterface* Mod = Session.getModule(ModId);
            const std::string ModPath = Mod != nullptr ? std::string(Mod->canonicalPath()) : std::string();

            std::vector<const sema::SemDeclHeader*> Headers;
            for (const sema::SemDeclHeader& H : Session.declHeadersInModule(ModId))
            {
                if (H.IsSynthesized || !isDocumentableDeclKind(H.Kind))
                {
                    continue;
                }
                if (!Options.IncludePrivateItems && H.Visibility == frontend::ast::VisibilityKind::Private)
                {
                    continue;
                }
                Headers.push_back(&H);
            }
            std::sort(Headers.begin(), Headers.end(), [](const sema::SemDeclHeader* A, const sema::SemDeclHeader* B)
                      {
                          return A->ExpandedOrder != B->ExpandedOrder ? A->ExpandedOrder < B->ExpandedOrder : A->Def.LocalDefIndex < B->Def.LocalDefIndex;
                      });

            for (const sema::SemDeclHeader* H : Headers)
            {
                DocItemEntry Entry;
                const auto KeyBytes = KeyEncoder.encodeStableDeclKey(H->Def);
                Entry.StableDeclKeyBytes.assign(reinterpret_cast<const char*>(KeyBytes.data()), KeyBytes.size());
                Entry.ModulePath = ModPath;
                Entry.CanonicalPath = buildCanonicalDeclPath(Session, *H);
                Entry.DisplayName = std::string(core::NamePool::instance().text(H->Name));
                Entry.Kind = H->Kind;
                Entry.Visibility = H->Visibility;
                Entry.RenderedSignature = renderItemSignature(Session, *H);
                Entry.DocMarkdown = Extractor->extractDocBody(Session, H->Def);
                populateDocItemSemanticFields(Session, ModId, *H, Entry);
                HeadersByStableKey.emplace(Entry.StableDeclKeyBytes, H);
                Model.Items.push_back(std::move(Entry));
            }
        }

        std::unordered_map<std::string, std::string> KnownExtern;
        std::unordered_map<std::string, std::array<std::uint8_t, 16>> KnownExternUuids;
        if (Session.options().DirectDependencyPackages.has_value())
        {
            for (const std::string& DirectPkg : *Session.options().DirectDependencyPackages)
            {
                if (DirectPkg != Model.PackageName)
                {
                    KnownExtern.emplace(DirectPkg, DirectPkg);
                }
            }
        }
        for (const sema::ModuleId DepMod : Session.loadedDependencyModules())
        {
            if (const auto* M = Session.getModule(DepMod); M != nullptr)
            {
                KnownExtern.emplace(std::string(M->packageName()), std::string(M->canonicalPath()));
            }
        }
        validateCrossLinksForModel(Model, Options, KnownExtern, KnownExternUuids, &Session, HeadersByStableKey);
        return Model;
    }

    std::expected<DocPackageModel, core::Diagnostic> DocModelBuilder::buildFromMetadata(inkmeta::PackageMetadataStore& Store, const DocBuildOptions& Options, const DocPackageModel* PublishedDocs)
    {
        const auto& Manifest = Store.manifest();
        DocPackageModel Model;
        Model.BuildUuid = Manifest.BuildUuid;
        Model.PackageName = Manifest.PackageName;
        Model.SemVer = Manifest.PackageSemVer;

        // Build an isolated read-only session to hydrate metadata declarations, signatures, and layouts cleanly.
        std::vector<sema::ModuleId> SortedModules;
        auto InspRes = inkmeta::MetadataInspectionSession::openForStore(Store, &SortedModules);
        if (!InspRes)
        {
            return std::unexpected(inkmeta::metaErrorToDiagnostic(InspRes.error()));
        }
        Model.TargetTriple = targetSummaryString(InspRes->target());
        sema::SemaSession& Session = InspRes->session();

        std::unordered_map<std::string, std::string> KnownExtern;
        std::unordered_map<std::string, std::array<std::uint8_t, 16>> KnownExternUuids;
        for (const auto& Dep : Store.dependentPackages())
        {
            KnownExtern.emplace(Dep.PackageName, Dep.PackageName);
            KnownExternUuids.emplace(Dep.PackageName, Dep.BuildUuid);
        }
        for (inkmeta::PackageMetadataStore* Dep : Store.resolvedDependencies())
        {
            if (Dep != nullptr)
            {
                KnownExtern.emplace(std::string(Dep->packageName()), std::string(Dep->packageName()));
                KnownExternUuids.emplace(std::string(Dep->packageName()), Dep->manifest().BuildUuid);
            }
        }

        // Index optional PublishedDocs strictly by matching BuildUuid + StableDeclKeyBytes.
        std::unordered_map<std::string, const DocBody*> PublishedByKey;
        if (PublishedDocs != nullptr && PublishedDocs->BuildUuid.has_value() && *PublishedDocs->BuildUuid == Manifest.BuildUuid)
        {
            for (const auto& PubItem : PublishedDocs->Items)
            {
                PublishedByKey.emplace(PubItem.StableDeclKeyBytes, &PubItem.DocMarkdown);
            }
        }

        std::sort(SortedModules.begin(), SortedModules.end(), [&](sema::ModuleId A, sema::ModuleId B)
                  {
                      const auto* MA = Session.getModule(A);
                      const auto* MB = Session.getModule(B);
                      return (MA != nullptr ? MA->canonicalPath() : std::string_view{}) < (MB != nullptr ? MB->canonicalPath() : std::string_view{});
                  });

        std::unordered_map<std::string, const sema::SemDeclHeader*> EmptyHeaders;
        for (const sema::ModuleId ModId : SortedModules)
        {
            const sema::ModuleInterface* Mod = Session.getModule(ModId);
            const std::string ModPath = Mod != nullptr ? std::string(Mod->canonicalPath()) : std::string();
            std::vector<const sema::SemDeclHeader*> Headers;
            for (const sema::SemDeclHeader& H : Session.declHeadersInModule(ModId))
            {
                if (H.IsSynthesized || !isDocumentableDeclKind(H.Kind))
                {
                    continue;
                }
                if (!Options.IncludePrivateItems && H.Visibility == frontend::ast::VisibilityKind::Private)
                {
                    continue;
                }
                Headers.push_back(&H);
            }
            std::sort(Headers.begin(), Headers.end(), [](const sema::SemDeclHeader* A, const sema::SemDeclHeader* B)
                      {
                          return A->ExpandedOrder != B->ExpandedOrder ? A->ExpandedOrder < B->ExpandedOrder : A->Def.LocalDefIndex < B->Def.LocalDefIndex;
                      });

            for (const sema::SemDeclHeader* H : Headers)
            {
                // Hydrate details lazily for signature, layout, hierarchy, and comptime value parity with buildFromSession.
                if (H->IsTemplate)
                {
                    static_cast<void>(Session.getTemplateSkeleton(H->Def));
                }
                if (H->Kind == sema::SemDeclKind::Function || H->Kind == sema::SemDeclKind::Method || H->Kind == sema::SemDeclKind::Constructor)
                {
                    static_cast<void>(Session.getFunctionDetail(H->Def));
                }
                else if (H->Kind == sema::SemDeclKind::GlobalVar || H->Kind == sema::SemDeclKind::StaticField || H->Kind == sema::SemDeclKind::Field)
                {
                    static_cast<void>(Session.getVarDetail(H->Def));
                    if (H->Kind == sema::SemDeclKind::GlobalVar || H->Kind == sema::SemDeclKind::StaticField)
                    {
                        static_cast<void>(Session.getComptimeConstVal(H->Def, nullptr));
                    }
                }
                else if (H->Kind == sema::SemDeclKind::TypeAlias)
                {
                    static_cast<void>(Session.getTypeAliasDetail(H->Def));
                }
                else if (H->Kind == sema::SemDeclKind::Struct || H->Kind == sema::SemDeclKind::Class || H->Kind == sema::SemDeclKind::Union || H->Kind == sema::SemDeclKind::Enum || H->Kind == sema::SemDeclKind::Interface)
                {
                    if (const auto NomTy = Session.typeTable().findNominal(H->Def); NomTy.has_value())
                    {
                        static_cast<void>(Store.decodeOrGetLayoutForType(Session, *NomTy));
                    }
                }

                DocItemEntry Entry;
                if (const auto KeySpan = Store.findStableDeclKey(H->Def); KeySpan.has_value())
                {
                    Entry.StableDeclKeyBytes.assign(reinterpret_cast<const char*>(KeySpan->data()), KeySpan->size());
                }
                Entry.ModulePath = ModPath;
                Entry.CanonicalPath = buildCanonicalDeclPath(Session, *H);
                Entry.DisplayName = std::string(core::NamePool::instance().text(H->Name));
                Entry.Kind = H->Kind;
                Entry.Visibility = H->Visibility;
                Entry.RenderedSignature = renderItemSignature(Session, *H);
                populateDocItemSemanticFields(Session, ModId, *H, Entry);

                if (const auto It = PublishedByKey.find(Entry.StableDeclKeyBytes); It != PublishedByKey.end() && It->second != nullptr)
                {
                    Entry.DocMarkdown = *It->second;
                    Entry.DocMarkdown.OriginalSource = std::nullopt;
                    Entry.DocMarkdown.OriginalLines.clear();
                }
                else
                {
                    Entry.DocMarkdown.Status = DocBodyStatus::Unavailable;
                }

                Model.Items.push_back(std::move(Entry));
            }
        }

        validateCrossLinksForModel(Model, Options, KnownExtern, KnownExternUuids, nullptr, EmptyHeaders);
        return Model;
    }
} // namespace ink::toolchain::docgen
