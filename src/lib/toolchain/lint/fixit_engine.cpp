#include <utility>
#include "ink/toolchain/formats/json_mini.h"
#include "ink/toolchain/lint/fixit_engine.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/file_update.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/sha256.h"
#include "ink/core/support/subprocess.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <span>
#include <sstream>
#include <unordered_set>

namespace ink::toolchain::lint
{
    namespace
    {
        namespace fs = std::filesystem;

        std::string digestBytesHex(std::string_view Bytes)
        {
            const auto Hash = core::sha256(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Bytes.data()), Bytes.size()));
            return core::toLowerHex(Hash);
        }

        std::expected<std::string, core::Diagnostic> readFileBytes(const fs::path& Path, std::string_view DisplayPath)
        {
            auto Content = core::readFileText(Path);
            if (!Content)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, std::string(DisplayPath), "unable to read target file: " + Content.error().message()));
            }
            return std::move(*Content);
        }

        bool writeFileBytes(const fs::path& Path, std::string_view Bytes)
        {
            std::ofstream Out(Path, std::ios::binary | std::ios::noreplace);
            if (!Out.is_open())
            {
                return false;
            }
            if (!Bytes.empty())
            {
                Out.write(Bytes.data(), static_cast<std::streamsize>(Bytes.size()));
            }
            Out.close();
            return Out.good();
        }

        bool atomicReplace(const fs::path& Staged, const fs::path& Target)
        {
            std::error_code Ec;
            return core::atomicReplaceFile(Staged, Target, Ec);
        }
    } // namespace

    std::expected<std::string, core::Diagnostic> FixItEngine::computeFileDigestHex(std::string_view CanonicalPath)
    {
        const auto Path = core::pathFromUtf8(CanonicalPath);
        if (!Path)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, std::string(CanonicalPath), "invalid file path"));
        }
        auto BytesRes = readFileBytes(*Path, CanonicalPath);
        if (!BytesRes)
        {
            return std::unexpected(std::move(BytesRes.error()));
        }
        return digestBytesHex(*BytesRes);
    }

    std::expected<std::size_t, core::Diagnostic> FixItEngine::applyFixes(const FixBatch& Batch, bool DryRun, bool AllowDirtyWorkspace)
    {
        // 1. Collect ONLY MachineApplicable edits per file!
        std::map<std::string, std::vector<core::TextEdit>> EditsByFile;
        std::size_t TotalEdits = 0U;
        for (const FixSuggestion& Sug : Batch.Suggestions)
        {
            if (!Sug.MachineApplicable)
            {
                continue;
            }
            for (const auto& [Path, Edits] : Sug.FileEdits)
            {
                if (Edits.empty())
                {
                    continue;
                }
                auto& Dest = EditsByFile[Path];
                for (const auto& E : Edits)
                {
                    if (!E.Span.isValid())
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, Path, "fix edit has invalid source span (possible generated/macro code)"));
                    }
                    Dest.push_back(E);
                    ++TotalEdits;
                }
            }
        }
        if (EditsByFile.empty())
        {
            return std::size_t{0U};
        }

        // 2. Verify baseline digests, VCS clean status (unless --allow-dirty), non-overlapping sorted spans, and build proposed new contents!
        std::map<std::string, std::string> OriginalContents;
        std::map<std::string, fs::path> Targets;
        std::vector<fs::path> TargetPathsForVcs;
        std::map<fs::path, std::string> DisplayPathByFs;
        core::PhysicalFileSet Identities;
        std::map<std::string, std::string> NewContents;
        std::map<std::string, std::string> NewDigests;

        for (auto& [FilePath, Edits] : EditsByFile)
        {
            const auto Path = core::pathFromUtf8(FilePath);
            std::error_code Ec;
            const auto TargetFs = Path ? fs::canonical(*Path, Ec) : fs::path{};
            if (!Path || Ec || !Identities.insert(TargetFs).value_or(false))
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, FilePath, "invalid or aliased fix target"));
            }
            Targets.emplace(FilePath, TargetFs);
            TargetPathsForVcs.push_back(TargetFs);
            DisplayPathByFs.try_emplace(TargetFs, FilePath);
        }

        if (!AllowDirtyWorkspace)
        {
            if (const auto Dirty = core::findDirtyPathInGitWorktrees(TargetPathsForVcs))
            {
                const auto It = DisplayPathByFs.find(*Dirty);
                const std::string Display = It != DisplayPathByFs.end() ? It->second : core::pathToUtf8(*Dirty).value_or("<unavailable>");
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, Display, "refusing to apply fixes in dirty VCS worktree (pass --allow-dirty to override VCS check)"));
            }
        }

        for (auto& [FilePath, Edits] : EditsByFile)
        {
            const fs::path& TargetFs = Targets.at(FilePath);

            auto BytesRes = readFileBytes(TargetFs, FilePath);
            if (!BytesRes)
            {
                return std::unexpected(std::move(BytesRes.error()));
            }
            if (!Batch.FileDigests.contains(FilePath))
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, FilePath, "missing analysis snapshot digest"));
            }
            const std::string ActualDigest = digestBytesHex(*BytesRes);
            if (const auto ExpIt = Batch.FileDigests.find(FilePath); ExpIt != Batch.FileDigests.end())
            {
                if (ExpIt->second != ActualDigest)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, FilePath, "file digest changed since fix batch was generated"));
                }
            }

            std::sort(Edits.begin(), Edits.end(), [](const core::TextEdit& A, const core::TextEdit& B)
                      {
                          const std::size_t AB = A.Span.getBegin().getByteOffset();
                          const std::size_t BB = B.Span.getBegin().getByteOffset();
                          return AB != BB ? AB < BB : A.Span.getEnd().getByteOffset() < B.Span.getEnd().getByteOffset();
                      });

            for (std::size_t I = 0U; I < Edits.size(); ++I)
            {
                const std::size_t B = Edits[I].Span.getBegin().getByteOffset();
                const std::size_t E = Edits[I].Span.getEnd().getByteOffset();
                if (B > E || E > BytesRes->size())
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, FilePath, "fix span exceeds file bounds"));
                }
                if (I > 0U && B < Edits[I - 1U].Span.getEnd().getByteOffset())
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, FilePath, "overlapping MachineApplicable fix spans detected"));
                }
            }

            std::string Updated = *BytesRes;
            for (auto It = Edits.rbegin(); It != Edits.rend(); ++It)
            {
                const std::size_t B = It->Span.getBegin().getByteOffset();
                const std::size_t E = It->Span.getEnd().getByteOffset();
                Updated.replace(B, E - B, It->Replacement);
            }

            OriginalContents[FilePath] = std::move(*BytesRes);
            NewDigests[FilePath] = digestBytesHex(Updated);
            NewContents[FilePath] = std::move(Updated);
        }

        // Validate the whole snapshot, including dependencies and configuration with no proposed edits.
        auto CurrentExpectedDigests = Batch.FileDigests;
        const auto ValidateSnapshot = [&](bool SkipAlreadyVerifiedTargets) -> std::expected<void, core::Diagnostic>
        {
            for (const auto& [Path, Expected] : CurrentExpectedDigests)
            {
                if (SkipAlreadyVerifiedTargets && EditsByFile.contains(Path))
                {
                    continue;
                }
                auto Actual = computeFileDigestHex(Path);
                if (!Actual)
                {
                    return std::unexpected(std::move(Actual.error()));
                }
                if (*Actual != Expected)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, Path, "analysis input changed since fix batch was generated"));
                }
            }
            if (Batch.ValidateInputs)
            {
                auto Valid = Batch.ValidateInputs(Batch.Inputs, CurrentExpectedDigests);
                if (!Valid)
                {
                    return std::unexpected(std::move(Valid.error()));
                }
                if (!*Valid)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, Batch.Inputs.PackageName, "stale dependency or configuration"));
                }
            }
            return {};
        };
        if (auto Valid = ValidateSnapshot(true); !Valid)
        {
            return std::unexpected(std::move(Valid.error()));
        }

        // DryRun uses the EXACT same baseline & input validation, and creates ZERO temporary files!
        if (DryRun)
        {
            return TotalEdits;
        }

        // 4. Two-phase staged write with backups & conditional rollback!
        struct StagedFile
        {
                std::string TargetPath;
                fs::path TargetFs;
                fs::path StagedFs;
                fs::path BackupFs;
                std::string NewDigest;
                bool Committed = false;
        };

        std::vector<StagedFile> StagedList;
        StagedList.reserve(EditsByFile.size());

        auto CleanupTempFiles = [&](bool KeepBackupsForUnresolved, const std::vector<std::string>& UnresolvedPaths)
        {
            std::error_code Ec;
            for (const auto& St : StagedList)
            {
                if (fs::exists(St.StagedFs, Ec))
                {
                    fs::remove(St.StagedFs, Ec);
                }
                const bool Keep = KeepBackupsForUnresolved && std::ranges::contains(UnresolvedPaths, St.TargetPath);
                if (!Keep)
                {
                    fs::remove(St.BackupFs, Ec);
                    fs::remove(St.BackupFs.parent_path(), Ec);
                }
            }
        };

        for (const auto& [FilePath, Content] : NewContents)
        {
            StagedFile St;
            St.TargetPath = FilePath;
            St.TargetFs = Targets.at(FilePath);
            const auto Stage = core::createSiblingStage(St.TargetFs);
            if (!Stage)
            {
                CleanupTempFiles(false, {});
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, FilePath, "unable to reserve staging directory"));
            }
            St.StagedFs = *Stage / "replacement";
            St.BackupFs = *Stage / "original";
            St.NewDigest = NewDigests.at(FilePath);
            if (!writeFileBytes(St.BackupFs, OriginalContents.at(FilePath)) || !writeFileBytes(St.StagedFs, Content))
            {
                StagedList.push_back(std::move(St));
                CleanupTempFiles(false, {});
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, FilePath, "failed to write staged fix or backup copy"));
            }
            std::error_code Ec;
            const auto Status = fs::status(St.TargetFs, Ec);
            if (!Ec)
            {
                fs::permissions(St.StagedFs, Status.permissions(), Ec);
            }
            StagedList.push_back(std::move(St));
            if (Ec)
            {
                CleanupTempFiles(false, {});
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, FilePath, "failed to preserve source permissions"));
            }
        }

        // Conditional rollback helper: restores ONLY committed files whose current on-disk digest STILL matches our written NewDigest!
        // Preserves externally modified files AND their recovery backup copies, reporting all unresolved paths in INK-L0004.
        auto RollbackCommitted = [&](std::string_view FailureReason) -> core::Diagnostic
        {
            std::vector<std::string> UnresolvedPaths;
            std::ostringstream Detail;
            Detail << FailureReason;
            for (auto It = StagedList.rbegin(); It != StagedList.rend(); ++It)
            {
                if (!It->Committed)
                {
                    continue;
                }
                if (!core::replaceUnchangedFile(It->TargetFs, NewContents.at(It->TargetPath), OriginalContents.at(It->TargetPath)))
                {
                    UnresolvedPaths.push_back(It->TargetPath);
                    Detail << "; unable to safely restore '" << It->TargetPath << "' (backup kept at '" << core::pathToUtf8(It->BackupFs).value_or("<unavailable>") << "')";
                }
            }
            CleanupTempFiles(!UnresolvedPaths.empty(), UnresolvedPaths);
            return core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, Batch.Inputs.PackageName, Detail.str());
        };

        for (std::size_t I = 0U; I < StagedList.size(); ++I)
        {
            auto& St = StagedList[I];
            if (Batch.InjectReplaceFailure && Batch.InjectReplaceFailure(St.TargetPath, I))
            {
                return std::unexpected(RollbackCommitted("injected replacement failure at '" + St.TargetPath + "'"));
            }
            if (!ValidateSnapshot(false))
            {
                return std::unexpected(RollbackCommitted("batch inputs changed before replacing '" + St.TargetPath + "'"));
            }
            if (!atomicReplace(St.StagedFs, St.TargetFs))
            {
                return std::unexpected(RollbackCommitted("atomic replace failed for '" + St.TargetPath + "'"));
            }
            St.Committed = true;
            CurrentExpectedDigests[St.TargetPath] = St.NewDigest;
        }

        // Optional post-write Recheck!
        if (Batch.Recheck)
        {
            auto RecheckRes = Batch.Recheck();
            if (!RecheckRes)
            {
                return std::unexpected(RollbackCommitted("post-fix recheck errored"));
            }
            if (!*RecheckRes)
            {
                return std::unexpected(RollbackCommitted("post-fix semantic recheck failed; rolled back batch"));
            }
        }

        if (!ValidateSnapshot(false))
        {
            return std::unexpected(RollbackCommitted("batch inputs changed during final validation"));
        }
        CleanupTempFiles(false, {});
        return TotalEdits;
    }

    std::expected<std::vector<LintFinding>, core::Diagnostic> MemberMigration::plan(std::string_view SnapshotJson, const MigrationInputs& Inputs, const RecheckFn& Recheck)
    {
        auto RootOpt = formats::parseJson(SnapshotJson);
        if (!RootOpt || RootOpt->asObject() == nullptr)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, Inputs.PackageName, "invalid member migration snapshot JSON"));
        }
        const auto& Root = *RootOpt->asObject();
        const auto* VerVal = formats::findKey(Root, "schema_version");
        if (VerVal == nullptr || VerVal->asInt() == nullptr || *VerVal->asInt() != 1)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, Inputs.PackageName, "unsupported member migration snapshot schema_version (expected 1)"));
        }
        // Verify pinned migration inputs against snapshot metadata when provided (lint.md#arch-quality-member-migration rule 1).
        if (const auto* SrcDigV = formats::findKey(Root, "source_digest"); SrcDigV != nullptr && SrcDigV->asString() != nullptr && !SrcDigV->asString()->empty() && !Inputs.SourceDigest.empty() && *SrcDigV->asString() != Inputs.SourceDigest)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, Inputs.PackageName, "migration snapshot source_digest does not match current workspace sources"));
        }
        if (const auto* DepDigV = formats::findKey(Root, "dependency_digest"); DepDigV != nullptr && DepDigV->asString() != nullptr && !DepDigV->asString()->empty() && !Inputs.DependencyDigest.empty() && *DepDigV->asString() != Inputs.DependencyDigest)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, Inputs.PackageName, "migration snapshot dependency_digest does not match current dependencies"));
        }
        if (const auto* CfgDigV = formats::findKey(Root, "config_digest"); CfgDigV != nullptr && CfgDigV->asString() != nullptr && !CfgDigV->asString()->empty() && !Inputs.ConfigDigest.empty() && *CfgDigV->asString() != Inputs.ConfigDigest)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, Inputs.PackageName, "migration snapshot config_digest does not match current build configuration"));
        }
        const auto* EntriesVal = formats::findKey(Root, "entries");
        if (EntriesVal == nullptr || EntriesVal->asArray() == nullptr)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, Inputs.PackageName, "missing 'entries' array in member migration snapshot"));
        }

        // Group entries by access-chain ID so multi-segment chains are evaluated atomically.
        struct ChainEntry
        {
                std::string FilePath;
                std::uint32_t DotOffset = 0;
                std::string AccessKind = ".";
                std::string MemberName;
                std::string ExpectedTarget;
                std::string ExpectedIntrinsic;
                std::optional<bool> ExpectedPointerReceiver;
                bool IsOptionalChain = false;
                bool IsGenerated = false;
        };
        std::map<std::string, std::vector<ChainEntry>> Chains;
        std::size_t AutoChainIdx = 0U;

        for (const auto& EntryVal : *EntriesVal->asArray())
        {
            const auto* Obj = EntryVal.asObject();
            if (Obj == nullptr)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, Inputs.PackageName, "malformed entry in migration snapshot"));
            }
            const auto* FileV = formats::findKey(*Obj, "file");
            const auto* OffV = formats::findKey(*Obj, "dot_offset");
            if (FileV == nullptr || FileV->asString() == nullptr || OffV == nullptr || OffV->asInt() == nullptr || !std::in_range<std::uint32_t>(*OffV->asInt()))
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, Inputs.PackageName, "migration entry missing or invalid 'file' or 'dot_offset'"));
            }
            ChainEntry Item;
            Item.FilePath = *FileV->asString();
            Item.DotOffset = static_cast<std::uint32_t>(*OffV->asInt());
            if (const auto* KindV = formats::findKey(*Obj, "access_kind"); KindV != nullptr && KindV->asString() != nullptr)
            {
                Item.AccessKind = *KindV->asString();
                Item.IsOptionalChain = (Item.AccessKind == "?.");
            }
            if (const auto* MemV = formats::findKey(*Obj, "member"); MemV != nullptr && MemV->asString() != nullptr)
            {
                Item.MemberName = *MemV->asString();
            }
            if (const auto* TgtV = formats::findKey(*Obj, "expected_target"); TgtV != nullptr && TgtV->asString() != nullptr)
            {
                Item.ExpectedTarget = *TgtV->asString();
            }
            if (const auto* IntrV = formats::findKey(*Obj, "expected_intrinsic"); IntrV != nullptr && IntrV->asString() != nullptr)
            {
                Item.ExpectedIntrinsic = *IntrV->asString();
            }
            if (const auto* PtrV = formats::findKey(*Obj, "expected_pointer_method"); PtrV != nullptr && PtrV->asBool() != nullptr)
            {
                Item.ExpectedPointerReceiver = *PtrV->asBool();
            }
            if (const auto* GenV = formats::findKey(*Obj, "generated"); GenV != nullptr && GenV->asBool() != nullptr)
            {
                Item.IsGenerated = *GenV->asBool();
            }
            std::string ChainKey = "chain#" + std::to_string(AutoChainIdx++);
            if (const auto* ChainV = formats::findKey(*Obj, "chain_id"); ChainV != nullptr && ChainV->asString() != nullptr && !ChainV->asString()->empty())
            {
                ChainKey = *ChainV->asString();
            }
            Chains[ChainKey].push_back(std::move(Item));
        }

        // Verify original '.' operator tokens in on-disk editable source files when files exist or workspace SourceDigest is pinned.
        std::unordered_map<std::string, std::optional<std::string>> SourceCache;
        auto verifyOriginalDot = [&](const ChainEntry& Item) -> bool
        {
            const std::string Norm = core::normalizeForwardSlashes(Item.FilePath);
            auto It = SourceCache.find(Norm);
            if (It == SourceCache.end())
            {
                std::optional<std::string> Content;
                if (auto Native = core::pathFromUtf8(Item.FilePath); Native.has_value())
                {
                    std::error_code Ec;
                    if (fs::is_regular_file(*Native, Ec) && !Ec)
                    {
                        if (auto Read = core::readFileText(*Native); Read.has_value())
                        {
                            Content = std::move(*Read);
                        }
                    }
                }
                It = SourceCache.emplace(Norm, std::move(Content)).first;
            }
            if (!It->second.has_value())
            {
                // Allow synthetic unit-test paths when SourceDigest is empty; real workspace runs require readable source files.
                return Inputs.SourceDigest.empty();
            }
            const std::string& Text = *It->second;
            if (Item.IsOptionalChain)
            {
                return static_cast<std::size_t>(Item.DotOffset) + 1U < Text.size() && Text[Item.DotOffset] == '?' && Text[Item.DotOffset + 1U] == '.';
            }
            return static_cast<std::size_t>(Item.DotOffset) < Text.size() && Text[Item.DotOffset] == '.';
        };

        class VerificationObserver final : public sema::MemberBindingObserver
        {
            public:
                explicit VerificationObserver(std::vector<const ChainEntry*> ExpectedItems)
                    : Expected(std::move(ExpectedItems))
                {
                }

                void onCommittedAccess(const sema::SemaSession& Session, core::SourceId Source, const frontend::ast::MemberAccessExpr& Access, core::Name MemberName, const hir::MonomorphKey*, const sema::CheckedExprResult&, const sema::CheckedExprResult& Receiver, std::optional<hir::DefId> TargetDef, const sema::DirectCallPlan* Call, std::optional<hir::HirIntrinsicKind> Intrinsic) override
                {
                    const std::string_view ObservedName = MemberName != core::NAME_None ? core::NamePool::instance().text(MemberName) : std::string_view{};
                    std::optional<std::string> SourcePath;
                    if (Source.valid())
                    {
                        if (const auto Buf = Session.context().sourceManager().findSource(Source); Buf != nullptr)
                        {
                            SourcePath = core::normalizeForwardSlashes(std::string(Buf->name()));
                        }
                    }
                    std::string ResolvedTargetName;
                    const hir::DefId EffDef = (Call != nullptr && Call->Header != nullptr) ? Call->Header->Def : TargetDef.value_or(hir::DefId{});
                    if (EffDef.valid())
                    {
                        if (const auto* Mod = Session.getModule(sema::ModuleId{EffDef.ModuleIndex}); Mod != nullptr)
                        {
                            ResolvedTargetName = std::string(Mod->canonicalPath()) + ".";
                        }
                        if (const auto* Hdr = Session.findLoadedDeclHeader(EffDef); Hdr != nullptr && Hdr->Name != core::NAME_None)
                        {
                            ResolvedTargetName.append(core::NamePool::instance().text(Hdr->Name));
                        }
                    }
                    const std::string_view ObservedIntrinsic = Intrinsic.has_value() ? hir::intrinsicKindName(*Intrinsic) : std::string_view{};
                    const bool ReceiverIsPointer = Receiver.Type.valid() && Session.typeTable().contains(Receiver.Type) && Session.typeTable().get(Receiver.Type).Kind == hir::SemTypeKind::Pointer;

                    for (std::size_t I = 0U; I < Expected.size(); ++I)
                    {
                        const ChainEntry& Item = *Expected[I];
                        if (!Item.MemberName.empty() && ObservedName != Item.MemberName)
                        {
                            continue;
                        }
                        if (SourcePath.has_value() && !Item.FilePath.empty() && *SourcePath != core::normalizeForwardSlashes(Item.FilePath))
                        {
                            continue;
                        }
                        if (Access.getSourceRange().isValid())
                        {
                            const std::size_t Begin = Access.getSourceRange().getBegin().getByteOffset();
                            const std::size_t End = Access.getSourceRange().getEnd().getByteOffset();
                            if (Item.DotOffset < Begin || Item.DotOffset >= End)
                            {
                                continue;
                            }
                        }
                        if (!Item.ExpectedTarget.empty() && ResolvedTargetName != Item.ExpectedTarget)
                        {
                            MismatchedIndices.insert(I);
                            continue;
                        }
                        if (!Item.ExpectedIntrinsic.empty() && ObservedIntrinsic != Item.ExpectedIntrinsic)
                        {
                            MismatchedIndices.insert(I);
                            continue;
                        }
                        if (Item.ExpectedPointerReceiver.has_value() && ReceiverIsPointer != *Item.ExpectedPointerReceiver)
                        {
                            MismatchedIndices.insert(I);
                            continue;
                        }
                        MatchedIndices.insert(I);
                    }
                }

                bool matched(std::size_t Index) const noexcept
                {
                    return MatchedIndices.contains(Index) && !MismatchedIndices.contains(Index);
                }

                bool allMatched() const noexcept
                {
                    return !Expected.empty() && MismatchedIndices.empty() && MatchedIndices.size() == Expected.size();
                }

            private:
                std::vector<const ChainEntry*> Expected;
                std::unordered_set<std::size_t> MatchedIndices;
                std::unordered_set<std::size_t> MismatchedIndices;
        };

        std::vector<std::string> EligibleChainIds;
        std::vector<std::string> OptionalOnlyChainIds;
        std::vector<std::pair<std::string, std::string>> ManualReviewChains; // (ChainId, Reason)

        for (const auto& [ChainId, Items] : Chains)
        {
            bool HasGenerated = false;
            bool HasOptional = false;
            bool HasDotMismatch = false;
            for (const auto& Item : Items)
            {
                if (Item.IsGenerated)
                {
                    HasGenerated = true;
                }
                if (Item.IsOptionalChain)
                {
                    HasOptional = true;
                }
                if (!Item.IsGenerated && !verifyOriginalDot(Item))
                {
                    HasDotMismatch = true;
                }
            }
            if (HasGenerated)
            {
                ManualReviewChains.emplace_back(ChainId, "generated or macro-expanded member access requires manual review (" + ChainId + ")");
            }
            else if (HasDotMismatch)
            {
                ManualReviewChains.emplace_back(ChainId, "source operator at recorded offset does not match snapshot (" + ChainId + ")");
            }
            else if (HasOptional)
            {
                OptionalOnlyChainIds.push_back(ChainId);
            }
            else
            {
                EligibleChainIds.push_back(ChainId);
            }
        }

        // Recheck optional-only chains with an empty trial edit to detect binding changes (lint.md rule 2).
        if (!OptionalOnlyChainIds.empty())
        {
            std::vector<const ChainEntry*> OptItems;
            std::vector<std::pair<std::string, std::pair<std::size_t, std::size_t>>> OptRanges;
            for (const std::string& Cid : OptionalOnlyChainIds)
            {
                const std::size_t Start = OptItems.size();
                for (const auto& It : Chains.at(Cid))
                {
                    OptItems.push_back(&It);
                }
                OptRanges.emplace_back(Cid, std::pair{Start, OptItems.size()});
            }
            std::unordered_set<std::string> VerifiedOpt;
            if (Recheck)
            {
                FixSuggestion EmptyTrial;
                EmptyTrial.Message = "verify optional-chain member bindings";
                VerificationObserver OptObserver(OptItems);
                auto OptRes = Recheck(EmptyTrial, OptObserver);
                if (!OptRes)
                {
                    return std::unexpected(std::move(OptRes.error()));
                }
                if (*OptRes)
                {
                    for (const auto& [Cid, Range] : OptRanges)
                    {
                        bool AllOk = Range.first < Range.second;
                        for (std::size_t K = Range.first; K < Range.second; ++K)
                        {
                            AllOk &= OptObserver.matched(K);
                        }
                        if (AllOk)
                        {
                            VerifiedOpt.insert(Cid);
                        }
                    }
                }
            }
            for (const std::string& Cid : OptionalOnlyChainIds)
            {
                const std::string Desc = VerifiedOpt.contains(Cid) ? ("optional-chain member access verified unchanged; manual review (" + Cid + ")") : ("optional-chain member access requires manual review (" + Cid + ")");
                ManualReviewChains.emplace_back(Cid, Desc);
            }
        }

        // Merge all eligible chains into one combined group and run iterative whole-set prune-and-reverify (lint.md rules 2 & 3).
        std::vector<std::string> ActiveGroup = EligibleChainIds;
        FixSuggestion CombinedVerified;
        bool GroupVerified = false;
        while (!ActiveGroup.empty())
        {
            FixSuggestion Trial;
            std::vector<const ChainEntry*> GroupItems;
            std::vector<std::pair<std::string, std::pair<std::size_t, std::size_t>>> ChainSpans;
            for (const std::string& Cid : ActiveGroup)
            {
                const std::size_t Start = GroupItems.size();
                for (const auto& Item : Chains.at(Cid))
                {
                    GroupItems.push_back(&Item);
                    const core::SourceRange DotSpan(core::SourceLocation::fromByteOffset(Item.DotOffset), core::SourceLocation::fromByteOffset(Item.DotOffset + 1U));
                    Trial.FileEdits[Item.FilePath].push_back(core::TextEdit{DotSpan, "->"});
                }
                ChainSpans.emplace_back(Cid, std::pair{Start, GroupItems.size()});
            }
            std::string ChainList;
            for (std::size_t I = 0U; I < ActiveGroup.size(); ++I)
            {
                if (I > 0U)
                {
                    ChainList.append(", ");
                }
                ChainList.append(ActiveGroup[I]);
            }
            Trial.Message = "migrate pointer member access '.' to '->' (" + ChainList + ")";

            if (!Recheck || Trial.FileEdits.empty())
            {
                for (const std::string& Cid : ActiveGroup)
                {
                    ManualReviewChains.emplace_back(Cid, "no semantic recheck available; manual review required (" + Cid + ")");
                }
                ActiveGroup.clear();
                break;
            }

            VerificationObserver Observer(GroupItems);
            auto CheckRes = Recheck(Trial, Observer);
            if (!CheckRes)
            {
                return std::unexpected(std::move(CheckRes.error()));
            }
            if (*CheckRes && Observer.allMatched())
            {
                Trial.MachineApplicable = true;
                CombinedVerified = std::move(Trial);
                GroupVerified = true;
                break;
            }

            // Prune chains that failed observer matching; if recheck failed wholesale, probe chains individually to prune failing ones.
            std::vector<std::string> NextGroup;
            for (const auto& [Cid, Span] : ChainSpans)
            {
                bool AllMatched = *CheckRes && (Span.first < Span.second);
                for (std::size_t K = Span.first; AllMatched && K < Span.second; ++K)
                {
                    AllMatched &= Observer.matched(K);
                }
                if (!AllMatched && !*CheckRes && ActiveGroup.size() > 1U)
                {
                    // Probe chain alone to determine whether it can remain for the next whole-set verification pass.
                    FixSuggestion SingleTrial;
                    std::vector<const ChainEntry*> SingleItems;
                    for (const auto& Item : Chains.at(Cid))
                    {
                        SingleItems.push_back(&Item);
                        const core::SourceRange DotSpan(core::SourceLocation::fromByteOffset(Item.DotOffset), core::SourceLocation::fromByteOffset(Item.DotOffset + 1U));
                        SingleTrial.FileEdits[Item.FilePath].push_back(core::TextEdit{DotSpan, "->"});
                    }
                    VerificationObserver SingleObs(SingleItems);
                    auto SingleRes = Recheck(SingleTrial, SingleObs);
                    if (!SingleRes)
                    {
                        return std::unexpected(std::move(SingleRes.error()));
                    }
                    AllMatched = *SingleRes && SingleObs.allMatched();
                }
                if (AllMatched)
                {
                    NextGroup.push_back(Cid);
                }
                else
                {
                    ManualReviewChains.emplace_back(Cid, "pointer member access binding could not be verified; manual review required (" + Cid + ")");
                }
            }
            if (NextGroup.size() == ActiveGroup.size())
            {
                for (const std::string& Cid : ActiveGroup)
                {
                    ManualReviewChains.emplace_back(Cid, "pointer member access binding inconsistent across group; manual review required (" + Cid + ")");
                }
                ActiveGroup.clear();
                break;
            }
            ActiveGroup = std::move(NextGroup);
        }

        std::vector<LintFinding> Findings;
        if (GroupVerified)
        {
            LintFinding GroupFinding;
            GroupFinding.RuleName = "lint_migration_pointer_member_arrow";
            const auto& FirstItems = Chains.at(ActiveGroup.front());
            const core::SourceRange FirstSpan = !FirstItems.empty() ? core::SourceRange(core::SourceLocation::fromByteOffset(FirstItems.front().DotOffset), core::SourceLocation::fromByteOffset(FirstItems.front().DotOffset + 1U)) : core::SourceRange{};
            GroupFinding.Diag = core::makeDiagnostic<core::DiagnosticKind::ToolLintWarning>(FirstSpan, GroupFinding.RuleName, "verified " + CombinedVerified.Message);
            GroupFinding.Fixes.push_back(std::move(CombinedVerified));
            Findings.push_back(std::move(GroupFinding));
        }
        for (const auto& [Cid, Reason] : ManualReviewChains)
        {
            const auto& Items = Chains.at(Cid);
            FixSuggestion ManualFix;
            ManualFix.Message = "migrate pointer member access '.' to '->' (" + Cid + ")";
            ManualFix.MachineApplicable = false;
            LintFinding Finding;
            Finding.RuleName = "lint_migration_pointer_member_arrow";
            const core::SourceRange FirstSpan = !Items.empty() ? core::SourceRange(core::SourceLocation::fromByteOffset(Items.front().DotOffset), core::SourceLocation::fromByteOffset(Items.front().DotOffset + 1U)) : core::SourceRange{};
            Finding.Diag = core::makeDiagnostic<core::DiagnosticKind::ToolLintWarning>(FirstSpan, Finding.RuleName, Reason);
            Finding.Fixes.push_back(std::move(ManualFix));
            Findings.push_back(std::move(Finding));
        }

        return Findings;
    }
} // namespace ink::toolchain::lint
