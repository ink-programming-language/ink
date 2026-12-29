#include "ink/toolchain/lint/fixit_engine.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/sha256.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <variant>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace ink::toolchain::lint
{
    namespace
    {
        namespace fs = std::filesystem;

        fs::path toFsPath(std::string_view Path)
        {
            if (auto Parsed = core::pathFromUtf8(Path))
            {
                return std::move(*Parsed);
            }
            return fs::path(std::string(Path));
        }

        std::string toUtf8Path(const fs::path& Path)
        {
            const auto U8 = Path.u8string();
            std::string Text(reinterpret_cast<const char*>(U8.data()), U8.size());
            std::replace(Text.begin(), Text.end(), '\\', '/');
            return Text;
        }

        std::string digestBytesHex(std::string_view Bytes)
        {
            const auto Hash = core::sha256(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Bytes.data()), Bytes.size()));
            return core::toLowerHex(Hash);
        }

        std::expected<std::string, core::Diagnostic> readFileBytes(const fs::path& Path, std::string_view DisplayPath)
        {
            std::error_code Ec;
            const auto Size = fs::file_size(Path, Ec);
            if (Ec)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, std::string(DisplayPath), "unable to stat target file: " + Ec.message()));
            }
            std::ifstream In(Path, std::ios::binary);
            if (!In.is_open())
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, std::string(DisplayPath), "unable to open target file"));
            }
            std::string Content(static_cast<std::size_t>(Size), '\0');
            if (Size > 0U)
            {
                In.read(Content.data(), static_cast<std::streamsize>(Size));
                if (!In.good() || static_cast<std::uintmax_t>(In.gcount()) != Size)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, std::string(DisplayPath), "incomplete file read"));
                }
            }
            return Content;
        }

        bool writeFileBytes(const fs::path& Path, std::string_view Bytes)
        {
            std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
            if (!Out.is_open())
            {
                return false;
            }
            if (!Bytes.empty())
            {
                Out.write(Bytes.data(), static_cast<std::streamsize>(Bytes.size()));
            }
            Out.flush();
            return Out.good();
        }

        bool atomicReplace(const fs::path& Staged, const fs::path& Target)
        {
#if defined(_WIN32)
            return MoveFileExW(Staged.c_str(), Target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
            std::error_code Ec;
            fs::rename(Staged, Target, Ec);
            return !Ec;
#endif
        }

        // Check if target directory sits inside a dirty Git worktree (only when AllowDirtyWorkspace == false).
        bool isInsideDirtyGitRepo(const fs::path& TargetFile)
        {
            std::error_code Ec;
            fs::path Cur = TargetFile.has_parent_path() ? TargetFile.parent_path() : fs::current_path(Ec);
            bool FoundGit = false;
            while (!Cur.empty())
            {
                if (fs::exists(Cur / ".git", Ec) && !Ec)
                {
                    FoundGit = true;
                    break;
                }
                const fs::path Parent = Cur.parent_path();
                if (Parent == Cur)
                {
                    break;
                }
                Cur = Parent;
            }
            if (!FoundGit)
            {
                return false;
            }

            // Run `git status --porcelain -- <target>` quietly via OS process API.
#if defined(_WIN32)
            SECURITY_ATTRIBUTES Sa{};
            Sa.nLength = sizeof(Sa);
            Sa.bInheritHandle = TRUE;
            HANDLE OutRead = nullptr;
            HANDLE OutWrite = nullptr;
            if (!CreatePipe(&OutRead, &OutWrite, &Sa, 0))
            {
                return false;
            }
            SetHandleInformation(OutRead, HANDLE_FLAG_INHERIT, 0);
            STARTUPINFOW Si{};
            Si.cb = sizeof(Si);
            Si.dwFlags = STARTF_USESTDHANDLES;
            Si.hStdOutput = OutWrite;
            Si.hStdError = OutWrite;
            PROCESS_INFORMATION Pi{};
            std::wstring Cmd = L"git -C \"" + Cur.wstring() + L"\" status --porcelain -- \"" + TargetFile.wstring() + L"\"";
            const BOOL Ok = CreateProcessW(nullptr, Cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &Si, &Pi);
            CloseHandle(OutWrite);
            if (!Ok)
            {
                CloseHandle(OutRead);
                return false;
            }
            std::string Output;
            char Buf[256];
            DWORD ReadBytes = 0;
            while (ReadFile(OutRead, Buf, sizeof(Buf), &ReadBytes, nullptr) && ReadBytes > 0)
            {
                Output.append(Buf, ReadBytes);
            }
            WaitForSingleObject(Pi.hProcess, 5000);
            DWORD ExitCode = 1;
            GetExitCodeProcess(Pi.hProcess, &ExitCode);
            CloseHandle(Pi.hProcess);
            CloseHandle(Pi.hThread);
            CloseHandle(OutRead);
            return ExitCode == 0 && !Output.empty();
#else
            return false;
#endif
        }

        // Minimal JSON parser for MemberMigration v1 snapshot (`{"schema_version":1,"entries":[...]}`).
        struct JsonVal;
        using JsonObj = std::map<std::string, JsonVal, std::less<>>;
        using JsonArr = std::vector<JsonVal>;

        struct JsonVal
        {
                std::variant<std::nullptr_t, bool, std::int64_t, std::string, JsonArr, JsonObj> Data = nullptr;

                const JsonObj* asObj() const noexcept
                {
                    return std::get_if<JsonObj>(&Data);
                }

                const JsonArr* asArr() const noexcept
                {
                    return std::get_if<JsonArr>(&Data);
                }

                const std::string* asStr() const noexcept
                {
                    return std::get_if<std::string>(&Data);
                }

                const std::int64_t* asInt() const noexcept
                {
                    return std::get_if<std::int64_t>(&Data);
                }

                const bool* asBool() const noexcept
                {
                    return std::get_if<bool>(&Data);
                }
        };

        class SnapshotJsonParser final
        {
            public:
                explicit SnapshotJsonParser(std::string_view S)
                    : Input(S)
                {
                }

                std::optional<JsonVal> parse()
                {
                    skipWs();
                    auto V = parseVal();
                    if (!V)
                    {
                        return std::nullopt;
                    }
                    skipWs();
                    return Pos == Input.size() ? V : std::nullopt;
                }

            private:
                void skipWs() noexcept
                {
                    while (Pos < Input.size() && (Input[Pos] == ' ' || Input[Pos] == '\t' || Input[Pos] == '\r' || Input[Pos] == '\n'))
                    {
                        ++Pos;
                    }
                }

                std::optional<JsonVal> parseVal()
                {
                    skipWs();
                    if (Pos >= Input.size())
                    {
                        return std::nullopt;
                    }
                    const char C = Input[Pos];
                    if (C == '{')
                    {
                        ++Pos;
                        skipWs();
                        JsonObj Obj;
                        if (Pos < Input.size() && Input[Pos] == '}')
                        {
                            ++Pos;
                            return JsonVal{std::move(Obj)};
                        }
                        while (Pos < Input.size())
                        {
                            skipWs();
                            auto K = parseStr();
                            if (!K)
                            {
                                return std::nullopt;
                            }
                            skipWs();
                            if (Pos >= Input.size() || Input[Pos] != ':')
                            {
                                return std::nullopt;
                            }
                            ++Pos;
                            auto V = parseVal();
                            if (!V)
                            {
                                return std::nullopt;
                            }
                            Obj.insert_or_assign(std::move(*K), std::move(*V));
                            skipWs();
                            if (Pos < Input.size() && Input[Pos] == ',')
                            {
                                ++Pos;
                                continue;
                            }
                            if (Pos < Input.size() && Input[Pos] == '}')
                            {
                                ++Pos;
                                return JsonVal{std::move(Obj)};
                            }
                            return std::nullopt;
                        }
                        return std::nullopt;
                    }
                    if (C == '[')
                    {
                        ++Pos;
                        skipWs();
                        JsonArr Arr;
                        if (Pos < Input.size() && Input[Pos] == ']')
                        {
                            ++Pos;
                            return JsonVal{std::move(Arr)};
                        }
                        while (Pos < Input.size())
                        {
                            auto V = parseVal();
                            if (!V)
                            {
                                return std::nullopt;
                            }
                            Arr.push_back(std::move(*V));
                            skipWs();
                            if (Pos < Input.size() && Input[Pos] == ',')
                            {
                                ++Pos;
                                continue;
                            }
                            if (Pos < Input.size() && Input[Pos] == ']')
                            {
                                ++Pos;
                                return JsonVal{std::move(Arr)};
                            }
                            return std::nullopt;
                        }
                        return std::nullopt;
                    }
                    if (C == '"')
                    {
                        auto S = parseStr();
                        return S ? std::optional<JsonVal>(JsonVal{std::move(*S)}) : std::nullopt;
                    }
                    if (C == 't' && Input.substr(Pos, 4U) == "true")
                    {
                        Pos += 4U;
                        return JsonVal{true};
                    }
                    if (C == 'f' && Input.substr(Pos, 5U) == "false")
                    {
                        Pos += 5U;
                        return JsonVal{false};
                    }
                    if (C == 'n' && Input.substr(Pos, 4U) == "null")
                    {
                        Pos += 4U;
                        return JsonVal{nullptr};
                    }
                    if (C == '-' || (C >= '0' && C <= '9'))
                    {
                        const std::size_t Start = Pos;
                        if (Input[Pos] == '-')
                        {
                            ++Pos;
                        }
                        while (Pos < Input.size() && Input[Pos] >= '0' && Input[Pos] <= '9')
                        {
                            ++Pos;
                        }
                        std::int64_t Val = 0;
                        std::from_chars(Input.data() + Start, Input.data() + Pos, Val);
                        return JsonVal{Val};
                    }
                    return std::nullopt;
                }

                std::optional<std::string> parseStr()
                {
                    if (Pos >= Input.size() || Input[Pos] != '"')
                    {
                        return std::nullopt;
                    }
                    ++Pos;
                    std::string Out;
                    while (Pos < Input.size())
                    {
                        const char C = Input[Pos++];
                        if (C == '"')
                        {
                            return Out;
                        }
                        if (C == '\\' && Pos < Input.size())
                        {
                            const char E = Input[Pos++];
                            if (E == 'n')
                            {
                                Out.push_back('\n');
                            }
                            else if (E == 'r')
                            {
                                Out.push_back('\r');
                            }
                            else if (E == 't')
                            {
                                Out.push_back('\t');
                            }
                            else
                            {
                                Out.push_back(E);
                            }
                        }
                        else
                        {
                            Out.push_back(C);
                        }
                    }
                    return std::nullopt;
                }

                std::string_view Input;
                std::size_t Pos = 0U;
        };

        const JsonVal* getField(const JsonObj& Obj, std::string_view Key) noexcept
        {
            const auto It = Obj.find(Key);
            return It == Obj.end() ? nullptr : &It->second;
        }
    } // namespace

    std::expected<std::string, core::Diagnostic> FixItEngine::computeFileDigestHex(std::string_view CanonicalPath)
    {
        auto BytesRes = readFileBytes(toFsPath(CanonicalPath), CanonicalPath);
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
        std::map<std::string, std::string> OriginalDigests;
        std::map<std::string, std::string> NewContents;
        std::map<std::string, std::string> NewDigests;

        for (auto& [FilePath, Edits] : EditsByFile)
        {
            const fs::path TargetFs = toFsPath(FilePath);
            if (!AllowDirtyWorkspace && isInsideDirtyGitRepo(TargetFs))
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, FilePath, "refusing to apply fixes in dirty VCS worktree (pass --allow-dirty to override VCS check)"));
            }

            auto BytesRes = readFileBytes(TargetFs, FilePath);
            if (!BytesRes)
            {
                return std::unexpected(std::move(BytesRes.error()));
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

            OriginalDigests[FilePath] = ActualDigest;
            OriginalContents[FilePath] = std::move(*BytesRes);
            NewDigests[FilePath] = digestBytesHex(Updated);
            NewContents[FilePath] = std::move(Updated);
        }

        // 3. Validate whole-batch inputs via Batch.ValidateInputs BEFORE staging or writing!
        if (Batch.ValidateInputs)
        {
            std::unordered_map<std::string, std::string> ExpectedMap(OriginalDigests.begin(), OriginalDigests.end());
            auto ValidRes = Batch.ValidateInputs(Batch.Inputs, ExpectedMap);
            if (!ValidRes)
            {
                return std::unexpected(std::move(ValidRes.error()));
            }
            if (!*ValidRes)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, Batch.Inputs.PackageName, "batch input validation failed (stale dependency or config)"));
            }
        }

        // DryRun uses the EXACT same baseline & input validation, and creates ZERO temporary files!
        if (DryRun)
        {
            return TotalEdits;
        }

        // 4. Two-phase staged write with backups & conditional rollback!
        static std::atomic<std::uint64_t> BatchSeq{0U};
        const std::uint64_t Seq = BatchSeq.fetch_add(1U, std::memory_order_relaxed);

        struct StagedFile
        {
                std::string TargetPath;
                fs::path TargetFs;
                fs::path StagedFs;
                fs::path BackupFs;
                std::string OrigDigest;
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
                if (!Keep && fs::exists(St.BackupFs, Ec))
                {
                    fs::remove(St.BackupFs, Ec);
                }
            }
        };

        std::size_t Ordinal = 0U;
        for (const auto& [FilePath, Content] : NewContents)
        {
            StagedFile St;
            St.TargetPath = FilePath;
            St.TargetFs = toFsPath(FilePath);
            St.StagedFs = toFsPath(FilePath + ".ink-fix-stage-" + std::to_string(Seq) + "-" + std::to_string(Ordinal));
            St.BackupFs = toFsPath(FilePath + ".ink-fix-backup-" + std::to_string(Seq) + "-" + std::to_string(Ordinal));
            St.OrigDigest = OriginalDigests.at(FilePath);
            St.NewDigest = NewDigests.at(FilePath);
            ++Ordinal;

            if (!writeFileBytes(St.BackupFs, OriginalContents.at(FilePath)) || !writeFileBytes(St.StagedFs, Content))
            {
                StagedList.push_back(std::move(St));
                CleanupTempFiles(false, {});
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, FilePath, "failed to write staged fix or backup copy"));
            }
            StagedList.push_back(std::move(St));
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
                auto CurBytes = readFileBytes(It->TargetFs, It->TargetPath);
                if (!CurBytes || digestBytesHex(*CurBytes) != It->NewDigest)
                {
                    // External writer modified the file after we wrote it! Preserve both on-disk state and backup!
                    UnresolvedPaths.push_back(It->TargetPath);
                    Detail << "; preserved externally modified file '" << It->TargetPath << "' (backup kept at '" << toUtf8Path(It->BackupFs) << "')";
                    continue;
                }
                if (!atomicReplace(It->BackupFs, It->TargetFs))
                {
                    UnresolvedPaths.push_back(It->TargetPath);
                    Detail << "; failed to restore '" << It->TargetPath << "' (backup kept at '" << toUtf8Path(It->BackupFs) << "')";
                }
            }
            CleanupTempFiles(!UnresolvedPaths.empty(), UnresolvedPaths);
            return core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, Batch.Inputs.PackageName, Detail.str());
        };

        // Replace targets sequentially while verifying pre-write digest & intermediate ValidateInputs.
        std::unordered_map<std::string, std::string> CurrentExpectedDigests(OriginalDigests.begin(), OriginalDigests.end());
        for (std::size_t I = 0U; I < StagedList.size(); ++I)
        {
            auto& St = StagedList[I];
            auto PreBytes = readFileBytes(St.TargetFs, St.TargetPath);
            if (!PreBytes || digestBytesHex(*PreBytes) != St.OrigDigest)
            {
                return std::unexpected(RollbackCommitted("file changed concurrently before atomic replacement: " + St.TargetPath));
            }
            if (Batch.InjectReplaceFailure && Batch.InjectReplaceFailure(St.TargetPath, I))
            {
                return std::unexpected(RollbackCommitted("injected replacement failure at '" + St.TargetPath + "'"));
            }
            if (!atomicReplace(St.StagedFs, St.TargetFs))
            {
                return std::unexpected(RollbackCommitted("atomic replace failed for '" + St.TargetPath + "'"));
            }
            St.Committed = true;
            CurrentExpectedDigests[St.TargetPath] = St.NewDigest;
            if (Batch.ValidateInputs && I + 1U < StagedList.size())
            {
                auto ValidRes = Batch.ValidateInputs(Batch.Inputs, CurrentExpectedDigests);
                if (!ValidRes || !*ValidRes)
                {
                    return std::unexpected(RollbackCommitted("batch inputs invalidated mid-commit after '" + St.TargetPath + "'"));
                }
            }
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

        CleanupTempFiles(false, {});
        return TotalEdits;
    }

    std::expected<std::vector<LintFinding>, core::Diagnostic> MemberMigration::plan(std::string_view SnapshotJson, const MigrationInputs& Inputs, const RecheckFn& Recheck)
    {
        SnapshotJsonParser Parser(SnapshotJson);
        auto RootOpt = Parser.parse();
        if (!RootOpt || RootOpt->asObj() == nullptr)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, Inputs.PackageName, "invalid member migration snapshot JSON"));
        }
        const auto& Root = *RootOpt->asObj();
        const auto* VerVal = getField(Root, "schema_version");
        if (VerVal == nullptr || VerVal->asInt() == nullptr || *VerVal->asInt() != 1)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, Inputs.PackageName, "unsupported member migration snapshot schema_version (expected 1)"));
        }
        const auto* EntriesVal = getField(Root, "entries");
        if (EntriesVal == nullptr || EntriesVal->asArr() == nullptr)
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
                bool IsOptionalChain = false;
                bool IsGenerated = false;
        };
        std::map<std::string, std::vector<ChainEntry>> Chains;
        std::size_t AutoChainIdx = 0U;

        for (const auto& EntryVal : *EntriesVal->asArr())
        {
            const auto* Obj = EntryVal.asObj();
            if (Obj == nullptr)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, Inputs.PackageName, "malformed entry in migration snapshot"));
            }
            const auto* FileV = getField(*Obj, "file");
            const auto* OffV = getField(*Obj, "dot_offset");
            if (FileV == nullptr || FileV->asStr() == nullptr || OffV == nullptr || OffV->asInt() == nullptr)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolLintFixConflict>({}, Inputs.PackageName, "migration entry missing 'file' or 'dot_offset'"));
            }
            ChainEntry Item;
            Item.FilePath = *FileV->asStr();
            Item.DotOffset = static_cast<std::uint32_t>(*OffV->asInt());
            if (const auto* KindV = getField(*Obj, "access_kind"); KindV != nullptr && KindV->asStr() != nullptr)
            {
                Item.AccessKind = *KindV->asStr();
                Item.IsOptionalChain = (Item.AccessKind == "?.");
            }
            if (const auto* MemV = getField(*Obj, "member"); MemV != nullptr && MemV->asStr() != nullptr)
            {
                Item.MemberName = *MemV->asStr();
            }
            if (const auto* GenV = getField(*Obj, "generated"); GenV != nullptr && GenV->asBool() != nullptr)
            {
                Item.IsGenerated = *GenV->asBool();
            }
            std::string ChainKey = "chain#" + std::to_string(AutoChainIdx++);
            if (const auto* ChainV = getField(*Obj, "chain_id"); ChainV != nullptr && ChainV->asStr() != nullptr && !ChainV->asStr()->empty())
            {
                ChainKey = *ChainV->asStr();
            }
            Chains[ChainKey].push_back(std::move(Item));
        }

        class VerificationObserver final : public sema::MemberBindingObserver
        {
            public:
                void onCommittedAccess(const sema::SemaSession&, core::SourceId, const frontend::ast::MemberAccessExpr&, core::Name, const hir::MonomorphKey*, const sema::CheckedExprResult&, const sema::CheckedExprResult&, std::optional<hir::DefId>, const sema::DirectCallPlan*, std::optional<hir::HirIntrinsicKind>) override
                {
                    ++ObservedCount;
                }

                std::size_t ObservedCount = 0U;
        };

        std::vector<LintFinding> Findings;
        for (const auto& [ChainId, Items] : Chains)
        {
            FixSuggestion Trial;
            Trial.Message = "migrate pointer member access '.' to '->' (" + ChainId + ")";
            bool HasOptionalOrGenerated = false;
            for (const auto& Item : Items)
            {
                if (Item.IsOptionalChain || Item.IsGenerated)
                {
                    HasOptionalOrGenerated = true;
                }
                else
                {
                    const core::SourceRange DotSpan(core::SourceLocation::fromByteOffset(Item.DotOffset), core::SourceLocation::fromByteOffset(Item.DotOffset + 1U));
                    Trial.FileEdits[Item.FilePath].push_back(core::TextEdit{DotSpan, "->"});
                }
            }

            bool VerifiedMachineApplicable = false;
            if (!HasOptionalOrGenerated && !Trial.FileEdits.empty() && Recheck)
            {
                VerificationObserver Observer;
                auto CheckRes = Recheck(Trial, Observer);
                if (!CheckRes)
                {
                    return std::unexpected(std::move(CheckRes.error()));
                }
                VerifiedMachineApplicable = *CheckRes && Observer.ObservedCount > 0U;
            }

            Trial.MachineApplicable = VerifiedMachineApplicable;
            LintFinding Finding;
            Finding.RuleName = "lint_migration_pointer_member_arrow";
            const core::SourceRange FirstSpan = !Items.empty() ? core::SourceRange(core::SourceLocation::fromByteOffset(Items.front().DotOffset), core::SourceLocation::fromByteOffset(Items.front().DotOffset + 1U)) : core::SourceRange{};
            const std::string Desc = VerifiedMachineApplicable ? ("verified pointer member access migration '.' -> '->' for " + ChainId) : ("pointer member access requires manual review (" + ChainId + ")");
            Finding.Diag = core::makeDiagnostic<core::DiagnosticKind::ToolLintWarning>(FirstSpan, Finding.RuleName, Desc);
            Finding.Fixes.push_back(std::move(Trial));
            Findings.push_back(std::move(Finding));
        }

        return Findings;
    }
} // namespace ink::toolchain::lint
