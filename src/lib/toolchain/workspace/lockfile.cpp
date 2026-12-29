#include "ink/toolchain/workspace/lockfile.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/byte_io.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/sha256.h"
#include "ink/toolchain/driver/driver_options.h"
#include "toml_codec.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <unordered_set>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace ink::toolchain::workspace
{
    namespace
    {
        namespace fs = std::filesystem;

        std::atomic<std::uint64_t> TempSeq{1U};

        std::string toForwardSlashes(std::string Text)
        {
            std::replace(Text.begin(), Text.end(), '\\', '/');
            return Text;
        }

        std::string utf8Path(const fs::path& Path)
        {
            return toForwardSlashes(driver::pathToUtf8(Path));
        }

        fs::path fromUtf8Path(std::string_view Text)
        {
            if (auto Parsed = core::pathFromUtf8(Text); Parsed.has_value())
            {
                return std::move(*Parsed);
            }
            return fs::path(std::string(Text));
        }

        core::Diagnostic lockError(std::string_view LockfilePath, std::string Reason)
        {
            return core::makeDiagnostic<core::DiagnosticKind::WorkspaceLockfileMismatch>({}, std::string(LockfilePath), std::move(Reason));
        }

        std::expected<std::string, core::Diagnostic> readWholeFile(std::string_view FilePath, std::string_view LockPathForError)
        {
            const fs::path Native = fromUtf8Path(FilePath);
            std::error_code Ec;
            const auto Size = fs::file_size(Native, Ec);
            INK_RETURN_UNEXPECTED_IF(Ec, lockError(LockPathForError, "unable to stat '" + std::string(FilePath) + "': " + Ec.message()));
            std::ifstream In(Native, std::ios::binary);
            INK_RETURN_UNEXPECTED_IF(!In.is_open(), lockError(LockPathForError, "unable to open '" + std::string(FilePath) + "'"));
            std::string Content(static_cast<std::size_t>(Size), '\0');
            if (Size > 0U)
            {
                In.read(Content.data(), static_cast<std::streamsize>(Size));
                INK_RETURN_UNEXPECTED_IF(!In.good() || static_cast<std::uintmax_t>(In.gcount()) != Size, lockError(LockPathForError, "incomplete read of '" + std::string(FilePath) + "'"));
            }
            return Content;
        }

        std::expected<void, core::Diagnostic> atomicWriteFile(const fs::path& Destination, std::string_view Bytes, std::string_view ErrorPath)
        {
            std::error_code Ec;
            if (Destination.has_parent_path())
            {
                fs::create_directories(Destination.parent_path(), Ec);
                INK_RETURN_UNEXPECTED_IF(Ec, core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, std::string(ErrorPath), "failed to create parent directory: " + Ec.message()));
            }
            const std::uint64_t Seq = TempSeq.fetch_add(1U, std::memory_order_relaxed);
#if defined(_WIN32)
            const std::uint64_t Pid = static_cast<std::uint64_t>(GetCurrentProcessId());
#else
            const std::uint64_t Pid = static_cast<std::uint64_t>(::getpid());
#endif
            const fs::path TempPath = Destination.parent_path() / (Destination.filename().string() + ".tmp." + std::to_string(Pid) + "." + std::to_string(Seq));
            {
                std::ofstream Out(TempPath, std::ios::binary | std::ios::trunc);
                INK_RETURN_UNEXPECTED_IF(!Out.is_open(), core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, std::string(ErrorPath), "failed to create temporary file for atomic replace"));
                if (!Bytes.empty())
                {
                    Out.write(Bytes.data(), static_cast<std::streamsize>(Bytes.size()));
                }
                Out.flush();
                INK_RETURN_UNEXPECTED_IF(!Out.good(), core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, std::string(ErrorPath), "failed to write temporary file for atomic replace"));
            }
#if defined(_WIN32)
            if (MoveFileExW(TempPath.c_str(), Destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == 0)
            {
                const DWORD Err = GetLastError();
                fs::remove(TempPath, Ec);
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, std::string(ErrorPath), "atomic replace failed with Win32 error " + std::to_string(Err)));
            }
#else
            fs::rename(TempPath, Destination, Ec);
            if (Ec)
            {
                std::error_code Ignored;
                fs::remove(TempPath, Ignored);
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, std::string(ErrorPath), "atomic replace failed: " + Ec.message()));
            }
#endif
            return {};
        }

        class LockfileWriteLock final
        {
            public:
                LockfileWriteLock() = default;
                ~LockfileWriteLock()
                {
                    release();
                }

                LockfileWriteLock(const LockfileWriteLock&) = delete;
                LockfileWriteLock& operator=(const LockfileWriteLock&) = delete;

                LockfileWriteLock(LockfileWriteLock&& Other) noexcept
                {
#if defined(_WIN32)
                    Handle = Other.Handle;
                    Other.Handle = INVALID_HANDLE_VALUE;
#else
                    Fd = Other.Fd;
                    Other.Fd = -1;
#endif
                }

                static std::expected<LockfileWriteLock, core::Diagnostic> acquire(std::string_view LockfilePath)
                {
                    const fs::path Target = fromUtf8Path(LockfilePath);
                    const fs::path Parent = Target.has_parent_path() ? Target.parent_path() : fs::path(".");
                    std::error_code Ec;
                    fs::create_directories(Parent, Ec);
                    INK_RETURN_UNEXPECTED_IF(Ec, core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, std::string(LockfilePath), "failed to create lockfile directory: " + Ec.message()));
                    const fs::path LockPath = Parent / (Target.filename().string() + ".lock");
                    LockfileWriteLock Guard;
#if defined(_WIN32)
                    HANDLE H = CreateFileW(LockPath.native().c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                    if (H == INVALID_HANDLE_VALUE)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(LockPath), "failed to open cross-process lockfile mutex"));
                    }
                    OVERLAPPED Ov{};
                    if (!LockFileEx(H, LOCKFILE_EXCLUSIVE_LOCK, 0U, MAXDWORD, MAXDWORD, &Ov))
                    {
                        CloseHandle(H);
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(LockPath), "failed to acquire cross-process lockfile mutex"));
                    }
                    Guard.Handle = H;
#else
                    const int F = ::open(LockPath.c_str(), O_RDWR | O_CREAT, 0644);
                    if (F < 0)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(LockPath), "failed to open cross-process lockfile mutex"));
                    }
                    while (::flock(F, LOCK_EX) != 0)
                    {
                        if (errno != EINTR)
                        {
                            ::close(F);
                            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, utf8Path(LockPath), "failed to acquire cross-process lockfile mutex"));
                        }
                    }
                    Guard.Fd = F;
#endif
                    return Guard;
                }

                void release() noexcept
                {
#if defined(_WIN32)
                    if (Handle != INVALID_HANDLE_VALUE)
                    {
                        OVERLAPPED Ov{};
                        UnlockFileEx(Handle, 0U, MAXDWORD, MAXDWORD, &Ov);
                        CloseHandle(Handle);
                        Handle = INVALID_HANDLE_VALUE;
                    }
#else
                    if (Fd >= 0)
                    {
                        ::flock(Fd, LOCK_UN);
                        ::close(Fd);
                        Fd = -1;
                    }
#endif
                }

            private:
#if defined(_WIN32)
                HANDLE Handle = INVALID_HANDLE_VALUE;
#else
                int Fd = -1;
#endif
        };

        template <std::size_t N>
        std::expected<std::array<std::uint8_t, N>, core::Diagnostic> parseFixedLowerHex(std::string_view Hex, std::string_view LockfilePath, std::string_view FieldName)
        {
            if (Hex.size() != N * 2U)
            {
                return std::unexpected(lockError(LockfilePath, "field '" + std::string(FieldName) + "' must be " + std::to_string(N * 2U) + " lowercase hex digits"));
            }
            const auto Bytes = core::fromLowerHex(Hex);
            if (!Bytes || Bytes->size() != N)
            {
                return std::unexpected(lockError(LockfilePath, "field '" + std::string(FieldName) + "' contains invalid lowercase hex"));
            }
            std::array<std::uint8_t, N> Out{};
            std::memcpy(Out.data(), Bytes->data(), N);
            return Out;
        }

        bool scopeLess(const std::optional<TestScope>& Left, const std::optional<TestScope>& Right) noexcept
        {
            if (!Left.has_value() && !Right.has_value())
            {
                return false;
            }
            if (!Left.has_value())
            {
                return true;
            }
            if (!Right.has_value())
            {
                return false;
            }
            if (Left->OwnerPackageName != Right->OwnerPackageName)
            {
                return Left->OwnerPackageName < Right->OwnerPackageName;
            }
            return static_cast<std::uint8_t>(Left->Kind) < static_cast<std::uint8_t>(Right->Kind);
        }

        bool packageEntryLess(const LockedPackageEntry& A, const LockedPackageEntry& B) noexcept
        {
            if (A.Scope != B.Scope)
            {
                return scopeLess(A.Scope, B.Scope);
            }
            if (A.Name != B.Name)
            {
                return A.Name < B.Name;
            }
            return A.Version < B.Version;
        }

        bool variantLess(const LockedVariant& A, const LockedVariant& B) noexcept
        {
            if (A.TargetKey != B.TargetKey)
            {
                return A.TargetKey < B.TargetKey;
            }
            return A.EffectiveFeatures < B.EffectiveFeatures;
        }

        std::expected<void, core::Diagnostic> checkAllowedLockKeys(const detail::TomlTable& Tab, std::initializer_list<std::string_view> Allowed, std::string_view LockfilePath, std::string_view Context)
        {
            for (const auto& [K, V] : Tab)
            {
                (void)V;
                const bool Ok = std::ranges::any_of(Allowed, [&](std::string_view A)
                                                    {
                                                        return A == K;
                                                    });
                INK_RETURN_UNEXPECTED_IF(!Ok, lockError(LockfilePath, "unrecognized field '" + K + "' in " + std::string(Context)));
            }
            return {};
        }

        std::string formatStringList(std::span<const std::string> Items)
        {
            std::string Out = "[";
            for (std::size_t I = 0U; I < Items.size(); ++I)
            {
                if (I > 0U)
                {
                    Out.append(", ");
                }
                Out.append(detail::formatCanonicalTomlString(Items[I]));
            }
            Out.push_back(']');
            return Out;
        }
    } // namespace

    std::expected<LockfileDocument, core::Diagnostic> LockfileManager::readFile(std::string_view LockfilePath)
    {
        INK_TRY_ASSIGN(const std::string Bytes, readWholeFile(LockfilePath, LockfilePath));
        return parseText(Bytes, LockfilePath);
    }

    std::expected<LockfileDocument, core::Diagnostic> LockfileManager::parseText(std::string_view Text, std::string_view LockfilePath)
    {
        auto Parsed = detail::parseToml(Text);
        if (!Parsed)
        {
            return std::unexpected(lockError(LockfilePath, "TOML parse error at line " + std::to_string(Parsed.error().Line) + ": " + Parsed.error().Message));
        }
        const detail::TomlTable& Root = *Parsed;
        INK_TRY(checkAllowedLockKeys(Root, {"FormatVersion", "Packages"}, LockfilePath, "lockfile root"));

        const auto VerIt = Root.find("FormatVersion");
        INK_RETURN_UNEXPECTED_IF(VerIt == Root.end() || !VerIt->second.isInteger(), lockError(LockfilePath, "missing required integer 'FormatVersion'"));
        const std::int64_t FormatVer = *VerIt->second.asInteger();
        INK_RETURN_UNEXPECTED_IF(FormatVer != static_cast<std::int64_t>(LockfileDocument::CurrentFormatVersion), lockError(LockfilePath, "unsupported lockfile FormatVersion " + std::to_string(FormatVer)));

        LockfileDocument Doc;
        Doc.FormatVersion = static_cast<std::uint32_t>(FormatVer);

        const auto PkgsIt = Root.find("Packages");
        if (PkgsIt == Root.end())
        {
            return std::unexpected(lockError(LockfilePath, "missing required 'Packages' array"));
        }
        const auto* PkgsArr = PkgsIt->second.asArray();
        INK_RETURN_UNEXPECTED_IF(PkgsArr == nullptr, lockError(LockfilePath, "'Packages' must be an array of tables"));

        std::set<std::pair<std::optional<TestScope>, std::string>> SeenPackageKeys;
        for (const auto& Elem : *PkgsArr)
        {
            const auto* Tab = Elem.asTable();
            INK_RETURN_UNEXPECTED_IF(Tab == nullptr, lockError(LockfilePath, "each [[Packages]] entry must be a table"));
            INK_TRY(checkAllowedLockKeys(*Tab, {"Scope", "Name", "Version", "Origin", "SourceLocator", "SourceSha256", "Variants", "DirectDependencyNames", "DevDependencyNames"}, LockfilePath, "[[Packages]]"));

            LockedPackageEntry Entry;
            if (const auto It = Tab->find("Scope"); It != Tab->end())
            {
                const auto* ScopeTab = It->second.asTable();
                INK_RETURN_UNEXPECTED_IF(ScopeTab == nullptr, lockError(LockfilePath, "Scope must be an inline table"));
                INK_TRY(checkAllowedLockKeys(*ScopeTab, {"OwnerPackageName", "Kind"}, LockfilePath, "Scope"));
                const auto OwnerIt = ScopeTab->find("OwnerPackageName");
                const auto KindIt = ScopeTab->find("Kind");
                const auto* OwnerStr = OwnerIt != ScopeTab->end() ? OwnerIt->second.asString() : nullptr;
                const auto* KindStr = KindIt != ScopeTab->end() ? KindIt->second.asString() : nullptr;
                const auto Kind = KindStr != nullptr ? parseTestGraphKind(*KindStr) : std::nullopt;
                INK_RETURN_UNEXPECTED_IF(OwnerStr == nullptr || OwnerStr->empty() || !Kind.has_value(), lockError(LockfilePath, "Scope requires valid OwnerPackageName and Kind"));
                Entry.Scope = TestScope{*OwnerStr, *Kind};
            }

            {
                const auto It = Tab->find("Name");
                const auto* S = It != Tab->end() ? It->second.asString() : nullptr;
                INK_RETURN_UNEXPECTED_IF(S == nullptr || S->empty(), lockError(LockfilePath, "missing required string 'Name' in [[Packages]]"));
                Entry.Name = *S;
            }
            {
                const auto It = Tab->find("Version");
                const auto* S = It != Tab->end() ? It->second.asString() : nullptr;
                const auto V = S != nullptr ? core::Version::parse(*S) : std::nullopt;
                INK_RETURN_UNEXPECTED_IF(!V.has_value(), lockError(LockfilePath, "missing or invalid 'Version' in [[Packages]]"));
                Entry.Version = *V;
            }
            {
                const auto It = Tab->find("Origin");
                const auto* S = It != Tab->end() ? It->second.asString() : nullptr;
                const auto O = S != nullptr ? parsePackageOriginKind(*S) : std::nullopt;
                INK_RETURN_UNEXPECTED_IF(!O.has_value(), lockError(LockfilePath, "missing or invalid 'Origin' in [[Packages]]"));
                Entry.Origin = *O;
            }
            {
                const auto It = Tab->find("SourceLocator");
                const auto* S = It != Tab->end() ? It->second.asString() : nullptr;
                INK_RETURN_UNEXPECTED_IF(S == nullptr, lockError(LockfilePath, "missing required string 'SourceLocator' in [[Packages]]"));
                Entry.SourceLocator = *S;
            }
            if (const auto It = Tab->find("SourceSha256"); It != Tab->end())
            {
                const auto* S = It->second.asString();
                INK_RETURN_UNEXPECTED_IF(S == nullptr, lockError(LockfilePath, "'SourceSha256' must be a hex string"));
                INK_TRY_ASSIGN(Entry.SourceSha256, parseFixedLowerHex<32>(*S, LockfilePath, "SourceSha256"));
            }

            const auto ReadNames = [&](std::string_view Key, std::vector<std::string>& Dest) -> std::expected<void, core::Diagnostic>
            {
                const auto It = Tab->find(Key);
                INK_RETURN_UNEXPECTED_IF(It == Tab->end() || !It->second.isArray(), lockError(LockfilePath, "missing required array '" + std::string(Key) + "' in [[Packages]]"));
                std::unordered_set<std::string> Seen;
                for (const auto& Item : *It->second.asArray())
                {
                    const auto* S = Item.asString();
                    INK_RETURN_UNEXPECTED_IF(S == nullptr || S->empty(), lockError(LockfilePath, "invalid entry in '" + std::string(Key) + "'"));
                    INK_RETURN_UNEXPECTED_IF(!Seen.insert(*S).second, lockError(LockfilePath, "duplicate entry '" + *S + "' in '" + std::string(Key) + "'"));
                    Dest.push_back(*S);
                }
                return {};
            };
            INK_TRY(ReadNames("DirectDependencyNames", Entry.DirectDependencyNames));
            INK_TRY(ReadNames("DevDependencyNames", Entry.DevDependencyNames));

            // Variants (required array, possibly empty)
            {
                const auto It = Tab->find("Variants");
                INK_RETURN_UNEXPECTED_IF(It == Tab->end() || !It->second.isArray(), lockError(LockfilePath, "missing required 'Variants' in [[Packages]]"));
                std::set<std::pair<std::string, std::vector<std::pair<std::string, bool>>>> SeenVariants;
                for (const auto& VElem : *It->second.asArray())
                {
                    const auto* VTab = VElem.asTable();
                    INK_RETURN_UNEXPECTED_IF(VTab == nullptr, lockError(LockfilePath, "each [[Packages.Variants]] entry must be a table"));
                    INK_TRY(checkAllowedLockKeys(*VTab, {"TargetKey", "EffectiveFeatures", "ArtifactLocator", "ContentSha256", "BuildUuid", "RequiredDependencyBuilds", "SelectedWithoutRequest"}, LockfilePath, "[[Packages.Variants]]"));

                    LockedVariant Var;
                    {
                        const auto F = VTab->find("TargetKey");
                        const auto* S = F != VTab->end() ? F->second.asString() : nullptr;
                        INK_RETURN_UNEXPECTED_IF(S == nullptr || S->empty(), lockError(LockfilePath, "missing required 'TargetKey' in variant"));
                        Var.TargetKey = *S;
                    }
                    {
                        const auto F = VTab->find("EffectiveFeatures");
                        const auto* Arr = F != VTab->end() ? F->second.asArray() : nullptr;
                        INK_RETURN_UNEXPECTED_IF(Arr == nullptr, lockError(LockfilePath, "missing required 'EffectiveFeatures' array in variant"));
                        std::unordered_set<std::string> SeenFeats;
                        for (const auto& PairVal : *Arr)
                        {
                            const auto* PairArr = PairVal.asArray();
                            INK_RETURN_UNEXPECTED_IF(PairArr == nullptr || PairArr->size() != 2U || !(*PairArr)[0].isString() || !(*PairArr)[1].isBool(), lockError(LockfilePath, "EffectiveFeatures entries must be [string, bool] pairs"));
                            const std::string& FName = *(*PairArr)[0].asString();
                            INK_RETURN_UNEXPECTED_IF(!SeenFeats.insert(FName).second, lockError(LockfilePath, "duplicate feature key '" + FName + "' in EffectiveFeatures"));
                            Var.EffectiveFeatures.emplace_back(FName, *(*PairArr)[1].asBool());
                        }
                        std::ranges::sort(Var.EffectiveFeatures, {}, &std::pair<std::string, bool>::first);
                    }
                    {
                        const auto F = VTab->find("ArtifactLocator");
                        const auto* S = F != VTab->end() ? F->second.asString() : nullptr;
                        INK_RETURN_UNEXPECTED_IF(S == nullptr || S->empty(), lockError(LockfilePath, "missing required 'ArtifactLocator' in variant"));
                        Var.ArtifactLocator = *S;
                    }
                    {
                        const auto F = VTab->find("ContentSha256");
                        const auto* S = F != VTab->end() ? F->second.asString() : nullptr;
                        INK_RETURN_UNEXPECTED_IF(S == nullptr, lockError(LockfilePath, "missing required 'ContentSha256' in variant"));
                        INK_TRY_ASSIGN(Var.ContentSha256, parseFixedLowerHex<32>(*S, LockfilePath, "ContentSha256"));
                    }
                    {
                        const auto F = VTab->find("BuildUuid");
                        const auto* S = F != VTab->end() ? F->second.asString() : nullptr;
                        INK_RETURN_UNEXPECTED_IF(S == nullptr, lockError(LockfilePath, "missing required 'BuildUuid' in variant"));
                        INK_TRY_ASSIGN(Var.BuildUuid, parseFixedLowerHex<16>(*S, LockfilePath, "BuildUuid"));
                    }
                    {
                        const auto F = VTab->find("RequiredDependencyBuilds");
                        const auto* Arr = F != VTab->end() ? F->second.asArray() : nullptr;
                        INK_RETURN_UNEXPECTED_IF(Arr == nullptr, lockError(LockfilePath, "missing required 'RequiredDependencyBuilds' array in variant"));
                        std::unordered_set<std::string> SeenDeps;
                        for (const auto& PairVal : *Arr)
                        {
                            const auto* PairArr = PairVal.asArray();
                            INK_RETURN_UNEXPECTED_IF(PairArr == nullptr || PairArr->size() != 2U || !(*PairArr)[0].isString() || !(*PairArr)[1].isString(), lockError(LockfilePath, "RequiredDependencyBuilds entries must be [string, uuid-hex] pairs"));
                            const std::string& DName = *(*PairArr)[0].asString();
                            INK_RETURN_UNEXPECTED_IF(!SeenDeps.insert(DName).second, lockError(LockfilePath, "duplicate dependency key '" + DName + "' in RequiredDependencyBuilds"));
                            INK_TRY_ASSIGN(const auto Uuid, parseFixedLowerHex<16>(*(*PairArr)[1].asString(), LockfilePath, "RequiredDependencyBuilds"));
                            Var.RequiredDependencyBuilds.emplace_back(DName, Uuid);
                        }
                        std::ranges::sort(Var.RequiredDependencyBuilds, {}, &std::pair<std::string, std::array<std::uint8_t, 16>>::first);
                    }
                    {
                        const auto F = VTab->find("SelectedWithoutRequest");
                        const auto* B = F != VTab->end() ? F->second.asBool() : nullptr;
                        INK_RETURN_UNEXPECTED_IF(B == nullptr, lockError(LockfilePath, "missing required bool 'SelectedWithoutRequest' in variant"));
                        Var.SelectedWithoutRequest = *B;
                    }
                    INK_RETURN_UNEXPECTED_IF(!SeenVariants.emplace(Var.TargetKey, Var.EffectiveFeatures).second, lockError(LockfilePath, "duplicate variant key for package '" + Entry.Name + "'"));
                    Entry.Variants.push_back(std::move(Var));
                }
            }

            INK_RETURN_UNEXPECTED_IF(!SeenPackageKeys.emplace(Entry.Scope, Entry.Name).second, lockError(LockfilePath, "duplicate locked package record for '" + Entry.Name + "'"));
            Doc.Packages.push_back(std::move(Entry));
        }

        canonicalize(Doc);
        return Doc;
    }

    void LockfileManager::canonicalize(LockfileDocument& Document)
    {
        for (auto& Pkg : Document.Packages)
        {
            std::ranges::sort(Pkg.DirectDependencyNames);
            Pkg.DirectDependencyNames.erase(std::unique(Pkg.DirectDependencyNames.begin(), Pkg.DirectDependencyNames.end()), Pkg.DirectDependencyNames.end());
            std::ranges::sort(Pkg.DevDependencyNames);
            Pkg.DevDependencyNames.erase(std::unique(Pkg.DevDependencyNames.begin(), Pkg.DevDependencyNames.end()), Pkg.DevDependencyNames.end());
            for (auto& Var : Pkg.Variants)
            {
                std::ranges::sort(Var.EffectiveFeatures, {}, &std::pair<std::string, bool>::first);
                std::ranges::sort(Var.RequiredDependencyBuilds, {}, &std::pair<std::string, std::array<std::uint8_t, 16>>::first);
            }
            std::ranges::sort(Pkg.Variants, variantLess);
        }
        std::ranges::sort(Document.Packages, packageEntryLess);
    }

    std::string LockfileManager::serialize(const LockfileDocument& InputDoc)
    {
        LockfileDocument Doc = InputDoc;
        canonicalize(Doc);

        std::string Out;
        Out.append("FormatVersion = ").append(std::to_string(Doc.FormatVersion)).push_back('\n');
        if (Doc.Packages.empty())
        {
            Out.append("Packages = []\n");
            return Out;
        }

        for (const auto& Pkg : Doc.Packages)
        {
            Out.append("[[Packages]]\n");
            if (Pkg.Scope.has_value())
            {
                Out.append("Scope = { OwnerPackageName = ").append(detail::formatCanonicalTomlString(Pkg.Scope->OwnerPackageName)).append(", Kind = ").append(detail::formatCanonicalTomlString(testGraphKindName(Pkg.Scope->Kind))).append(" }\n");
            }
            Out.append("Name = ").append(detail::formatCanonicalTomlString(Pkg.Name)).push_back('\n');
            Out.append("Version = ").append(detail::formatCanonicalTomlString(Pkg.Version.toString())).push_back('\n');
            Out.append("Origin = ").append(detail::formatCanonicalTomlString(packageOriginKindName(Pkg.Origin))).push_back('\n');
            Out.append("SourceLocator = ").append(detail::formatCanonicalTomlString(Pkg.SourceLocator)).push_back('\n');
            if (Pkg.SourceSha256.has_value())
            {
                Out.append("SourceSha256 = ").append(detail::formatCanonicalTomlString(core::toLowerHex(*Pkg.SourceSha256))).push_back('\n');
            }
            if (Pkg.Variants.empty())
            {
                Out.append("Variants = []\n");
            }
            Out.append("DirectDependencyNames = ").append(formatStringList(Pkg.DirectDependencyNames)).push_back('\n');
            Out.append("DevDependencyNames = ").append(formatStringList(Pkg.DevDependencyNames)).push_back('\n');
            for (const auto& Var : Pkg.Variants)
            {
                Out.append("[[Packages.Variants]]\n");
                Out.append("TargetKey = ").append(detail::formatCanonicalTomlString(Var.TargetKey)).push_back('\n');
                Out.append("EffectiveFeatures = [");
                for (std::size_t I = 0U; I < Var.EffectiveFeatures.size(); ++I)
                {
                    if (I > 0U)
                    {
                        Out.append(", ");
                    }
                    Out.push_back('[');
                    Out.append(detail::formatCanonicalTomlString(Var.EffectiveFeatures[I].first));
                    Out.append(", ");
                    Out.append(Var.EffectiveFeatures[I].second ? "true" : "false");
                    Out.push_back(']');
                }
                Out.append("]\n");
                Out.append("ArtifactLocator = ").append(detail::formatCanonicalTomlString(Var.ArtifactLocator)).push_back('\n');
                Out.append("ContentSha256 = ").append(detail::formatCanonicalTomlString(core::toLowerHex(Var.ContentSha256))).push_back('\n');
                Out.append("BuildUuid = ").append(detail::formatCanonicalTomlString(core::toLowerHex(Var.BuildUuid))).push_back('\n');
                Out.append("RequiredDependencyBuilds = [");
                for (std::size_t I = 0U; I < Var.RequiredDependencyBuilds.size(); ++I)
                {
                    if (I > 0U)
                    {
                        Out.append(", ");
                    }
                    Out.push_back('[');
                    Out.append(detail::formatCanonicalTomlString(Var.RequiredDependencyBuilds[I].first));
                    Out.append(", ");
                    Out.append(detail::formatCanonicalTomlString(core::toLowerHex(Var.RequiredDependencyBuilds[I].second)));
                    Out.push_back(']');
                }
                Out.append("]\n");
                Out.append("SelectedWithoutRequest = ").append(Var.SelectedWithoutRequest ? "true" : "false").push_back('\n');
            }
        }
        return Out;
    }

    std::string LockfileManager::formatTargetKey(const target::TargetContext& Target)
    {
        std::vector<std::string> Flags(Target.abiFlags().begin(), Target.abiFlags().end());
        return formatTargetKey(Target.arch(), Target.os(), Target.abiEnvironment(), Flags, static_cast<std::uint32_t>(Target.pointerWidth()), Target.cIntBitWidth(), Target.supportsCVariadic(), Target.maxAlignment(), Target.byteOrder());
    }

    std::string LockfileManager::formatTargetKey(target::TargetArch Arch, target::TargetOS OS, std::string_view AbiEnvironment, std::span<const std::string> AbiFlags, std::uint32_t PointerBits, std::uint32_t CIntBitWidth, bool SupportsCVariadic, std::uint64_t MaxAlignment, target::ByteOrder Order)
    {
        std::vector<std::string> SortedFlags(AbiFlags.begin(), AbiFlags.end());
        std::ranges::sort(SortedFlags);
        SortedFlags.erase(std::unique(SortedFlags.begin(), SortedFlags.end()), SortedFlags.end());

        std::string Out = "[";
        Out.append(detail::formatCanonicalTomlString(target::targetArchName(Arch))).append(", ");
        Out.append(detail::formatCanonicalTomlString(target::targetOSName(OS))).append(", ");
        Out.append(detail::formatCanonicalTomlString(AbiEnvironment)).append(", ");
        Out.append(formatStringList(SortedFlags)).append(", ");
        Out.append(std::to_string(PointerBits)).append(", ");
        Out.append(std::to_string(CIntBitWidth)).append(", ");
        Out.append(SupportsCVariadic ? "true" : "false").append(", ");
        Out.append(std::to_string(MaxAlignment)).append(", ");
        Out.append(detail::formatCanonicalTomlString(target::byteOrderName(Order)));
        Out.push_back(']');
        return Out;
    }

    std::string LockfileManager::formatRelativeLocator(std::string_view TargetPath, std::string_view BaseDir)
    {
        if (TargetPath.starts_with("http://") || TargetPath.starts_with("https://"))
        {
            return std::string(TargetPath);
        }
        std::error_code Ec;
        const fs::path TargetCanon = fs::weakly_canonical(fromUtf8Path(TargetPath), Ec);
        const fs::path EffectiveTarget = Ec ? fromUtf8Path(TargetPath).lexically_normal() : TargetCanon;
        Ec.clear();
        const fs::path BaseCanon = fs::weakly_canonical(fromUtf8Path(BaseDir), Ec);
        const fs::path EffectiveBase = Ec ? fromUtf8Path(BaseDir).lexically_normal() : BaseCanon;
        const fs::path Rel = EffectiveTarget.lexically_relative(EffectiveBase);
        if (Rel.empty())
        {
            return utf8Path(EffectiveTarget);
        }
        const std::string RelStr = utf8Path(Rel);
        if (RelStr.empty())
        {
            return ".";
        }
        return RelStr;
    }

    std::string LockfileManager::formatGitLocator(std::string_view GitUrl, std::string_view GitRev)
    {
        return "[" + detail::formatCanonicalTomlString(GitUrl) + ", " + detail::formatCanonicalTomlString(GitRev) + "]";
    }

    std::expected<std::array<std::uint8_t, 32>, core::Diagnostic> LockfileManager::computePathSourceSha256(std::string_view PackageRootDir, std::span<const std::string> RelativeInputFiles)
    {
        std::set<std::string> UniqueRelPaths;
        for (const std::string& Raw : RelativeInputFiles)
        {
            std::string Clean = toForwardSlashes(Raw);
            if (Clean.starts_with("./"))
            {
                Clean.erase(0U, 2U);
            }
            if (!Clean.empty())
            {
                UniqueRelPaths.insert(std::move(Clean));
            }
        }

        const fs::path Root = fromUtf8Path(PackageRootDir);
        core::Sha256Hasher Hasher;
        const auto CountBytes = core::littleEndianBytes(static_cast<std::uint64_t>(UniqueRelPaths.size()));
        Hasher.update(CountBytes);

        for (const std::string& Rel : UniqueRelPaths)
        {
            const fs::path FullPath = Root / fromUtf8Path(Rel);
            INK_TRY_ASSIGN(const std::string Content, readWholeFile(utf8Path(FullPath), utf8Path(FullPath)));
            const auto PathLenBytes = core::littleEndianBytes(static_cast<std::uint64_t>(Rel.size()));
            Hasher.update(PathLenBytes);
            Hasher.update(Rel);
            const auto ContentLenBytes = core::littleEndianBytes(static_cast<std::uint64_t>(Content.size()));
            Hasher.update(ContentLenBytes);
            Hasher.update(Content);
        }
        return Hasher.finalize();
    }

    std::expected<std::array<std::uint8_t, 32>, core::Diagnostic> LockfileManager::computeFileSha256(std::string_view FilePath)
    {
        INK_TRY_ASSIGN(const std::string Content, readWholeFile(FilePath, FilePath));
        core::Sha256Hasher Hasher;
        Hasher.update(Content);
        return Hasher.finalize();
    }

    std::expected<LockfileCommit, core::Diagnostic> LockfileManager::commit(std::string_view LockfilePath, const LockfileBaseline& Base, const LockfileDocument& Proposed, std::span<const std::optional<TestScope>> ReadScopes, const std::unordered_map<std::string, std::string>& ManifestUpdates)
    {
        INK_TRY_ASSIGN(auto Guard, LockfileWriteLock::acquire(LockfilePath));
        (void)Guard;

        // 1. Verify none of the participating manifests changed since Base was captured.
        for (const auto& [ManifestPath, ExpectedHash] : Base.ManifestRevisions)
        {
            auto CurrentHash = computeFileSha256(ManifestPath);
            if (!CurrentHash || *CurrentHash != ExpectedHash)
            {
                return LockfileCommit::ResolveAgain;
            }
        }

        // 2. Re-read current lockfile on disk (if any) and compare against Base for ReadScopes.
        const fs::path LockFs = fromUtf8Path(LockfilePath);
        std::error_code Ec;
        const bool DiskExists = fs::exists(LockFs, Ec) && !Ec;
        std::optional<LockfileDocument> DiskDoc;
        if (DiskExists)
        {
            INK_TRY_ASSIGN(auto Loaded, readFile(LockfilePath));
            DiskDoc = std::move(Loaded);
        }

        const auto ExtractScopes = [](const std::optional<LockfileDocument>& Doc, std::span<const std::optional<TestScope>> Scopes)
        {
            std::vector<LockedPackageEntry> Filtered;
            if (!Doc.has_value())
            {
                return Filtered;
            }
            for (const auto& Pkg : Doc->Packages)
            {
                if (std::ranges::contains(Scopes, Pkg.Scope))
                {
                    Filtered.push_back(Pkg);
                }
            }
            std::ranges::sort(Filtered, packageEntryLess);
            return Filtered;
        };

        if (ExtractScopes(Base.Lockfile, ReadScopes) != ExtractScopes(DiskDoc, ReadScopes))
        {
            return LockfileCommit::ResolveAgain;
        }

        // 3. Merge untouched scopes from DiskDoc with Proposed entries for ReadScopes.
        LockfileDocument Merged;
        Merged.FormatVersion = Proposed.FormatVersion;
        if (DiskDoc.has_value())
        {
            for (const auto& Pkg : DiskDoc->Packages)
            {
                if (!std::ranges::contains(ReadScopes, Pkg.Scope))
                {
                    Merged.Packages.push_back(Pkg);
                }
            }
        }
        for (const auto& Pkg : Proposed.Packages)
        {
            if (std::ranges::contains(ReadScopes, Pkg.Scope))
            {
                Merged.Packages.push_back(Pkg);
            }
        }
        // Also merge any untouched variants on same-key entries if Base already had entries in a read scope.
        // Note: Proposed already carries the complete merged variant set for ReadScopes from the solver.
        canonicalize(Merged);

        // 4. Write ManifestUpdates (if any, e.g. from pkg add/remove) under the same lock before updating ink.lock.
        for (const auto& [Path, NewContent] : ManifestUpdates)
        {
            INK_TRY(atomicWriteFile(fromUtf8Path(Path), NewContent, Path));
        }

        // 5. Serialize and atomically replace ink.lock.
        const std::string Serialized = serialize(Merged);
        INK_TRY(atomicWriteFile(LockFs, Serialized, LockfilePath));
        return LockfileCommit::Committed;
    }
} // namespace ink::toolchain::workspace
