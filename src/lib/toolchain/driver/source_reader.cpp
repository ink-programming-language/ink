#include "source_reader.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/name/module_names.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/frontend/preprocessor/preprocessor.h"

#include <fstream>
#include <system_error>
#include <type_traits>

namespace ink::toolchain::driver
{
    namespace
    {
        namespace fs = std::filesystem;

        auto invalidRoot(std::string Reason)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--package-root", std::move(Reason)));
        }

        core::Diagnostic makeReadFailure(const fs::path& Path, std::string Reason)
        {
            return core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>({}, pathToUtf8(Path), std::move(Reason));
        }

        auto readFailure(const fs::path& Path, std::string Reason)
        {
            return std::unexpected(makeReadFailure(Path, std::move(Reason)));
        }

        auto onReadFailure(const fs::path& Path, std::string_view Reason)
        {
            return [&Path, Reason](auto&&)
            {
                return makeReadFailure(Path, std::string(Reason));
            };
        }

        auto onReadFailure(const fs::path& Path)
        {
            return [&Path](auto&& Error)
            {
                using ErrorType = std::remove_cvref_t<decltype(Error)>;
                if constexpr (std::is_same_v<ErrorType, core::SourceRegistrationError>)
                {
                    return makeReadFailure(Path, std::move(Error.Message));
                }
                else
                {
                    return makeReadFailure(Path, std::string(Error));
                }
            };
        }

        std::expected<std::string, core::Diagnostic> normalizePackageName(std::string_view Name)
        {
            const bool ReservedStdPrefix = Name == core::BuiltinPackage || Name.starts_with(std::string(core::BuiltinPackage) + ".");
            INK_RETURN_UNEXPECTED_IF(ReservedStdPrefix, core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--package-name", "package name '" + std::string(Name) + "' is reserved for the standard library"));
            auto Normalized = frontend::preprocessor::normalizePreprocessorKey(Name, false);
            INK_RETURN_UNEXPECTED_IF(!Normalized || *Normalized == core::DirectoryModuleName, core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--package-name", "expected an unreserved package identifier"));
            return std::move(*Normalized);
        }

        std::expected<std::optional<std::string>, core::Diagnostic> resolvePackageIdentity(const DriverCompileRequest& Request)
        {
            const auto CheckBootstrapMode = [&](std::string_view Expected) -> std::expected<std::optional<std::string>, core::Diagnostic>
            {
                INK_RETURN_UNEXPECTED_IF(Request.StdPackageName.has_value(), core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--bootstrap-mode", "cannot override bootstrap package identity"));
                INK_RETURN_UNEXPECTED_IF(Request.PackageName.has_value() && *Request.PackageName != Expected, core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--package-name", "bootstrap mode '" + std::string(bootstrapModeName(Request.BootstrapMode)) + "' requires package name '" + std::string(Expected) + "'"));
                return std::string(Expected);
            };
            switch (Request.BootstrapMode)
            {
            case DriverBootstrapMode::BuildingBuiltin:
                return CheckBootstrapMode(core::BuiltinModulePath);
            case DriverBootstrapMode::BuildingCore:
                return CheckBootstrapMode(core::CoreModulePath);
            case DriverBootstrapMode::BuildingStdConcurrency:
                return CheckBootstrapMode(core::ConcurrencyModulePath);
            case DriverBootstrapMode::Normal:
            case DriverBootstrapMode::NoCore:
                break;
            }
            if (Request.StdPackageName)
            {
                const std::string Prefix = std::string(core::BuiltinPackage) + ".";
                const std::string_view Full = *Request.StdPackageName;
                const bool ValidPrefix = Full.starts_with(Prefix);
                const std::string_view Sub = ValidPrefix ? Full.substr(Prefix.size()) : std::string_view{};
                const auto Normalized = ValidPrefix ? frontend::preprocessor::normalizePreprocessorKey(Sub, false) : std::expected<std::string, frontend::preprocessor::PreprocessorKeyError>{std::unexpected(frontend::preprocessor::PreprocessorKeyError{})};
                const bool DedicatedModeOnly = Full == core::BuiltinModulePath || Full == core::CoreModulePath || Full == core::ConcurrencyModulePath;
                INK_RETURN_UNEXPECTED_IF(!ValidPrefix || !Normalized || *Normalized != Sub || *Normalized == core::DirectoryModuleName || DedicatedModeOnly, core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--package-name", "invalid standard library package identity '" + std::string(Full) + "'"));
                INK_RETURN_UNEXPECTED_IF(Request.PackageName.has_value() && *Request.PackageName != Full, core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--package-name", "explicit package name does not match standard library identity '" + std::string(Full) + "'"));
                return std::string(Full);
            }
            if (Request.PackageName)
            {
                INK_TRY_ASSIGN(auto Name, normalizePackageName(*Request.PackageName));
                return std::optional<std::string>(std::move(Name));
            }
            return std::optional<std::string>{};
        }

        bool asciiCaseInsensitiveEquals(std::string_view Left, std::string_view Right) noexcept
        {
            INK_RETURN_IF(Left.size() != Right.size(), false);
            for (std::size_t I = 0; I < Left.size(); ++I)
            {
                const unsigned char A = static_cast<unsigned char>(Left[I]);
                const unsigned char B = static_cast<unsigned char>(Right[I]);
                const unsigned char LowA = (A >= 'A' && A <= 'Z') ? static_cast<unsigned char>(A - 'A' + 'a') : A;
                const unsigned char LowB = (B >= 'A' && B <= 'Z') ? static_cast<unsigned char>(B - 'A' + 'a') : B;
                INK_RETURN_IF(LowA != LowB, false);
            }
            return true;
        }

        bool isStrictModulePrefix(std::string_view Path, std::string_view Prefix) noexcept
        {
            return Path.size() > Prefix.size() && Path.starts_with(Prefix) && Path[Prefix.size()] == '.';
        }

        std::expected<std::string, core::Diagnostic> moduleName(const fs::path& Relative, std::string_view Package, bool IsDirectoryMod)
        {
            std::string Name(Package);
            auto Components = Relative.parent_path();
            if (!IsDirectoryMod)
            {
                Components /= Relative.stem();
            }
            for (const auto& Component : Components)
            {
                INK_TRY_ASSIGN(const auto Text, core::pathToUtf8(Component).transform_error(onReadFailure(Relative, "cannot encode module path")));
                const auto Segment = frontend::preprocessor::normalizePreprocessorKey(Text, false);
                INK_RETURN_IF(!Segment || *Segment == core::DirectoryModuleName, invalidRoot("invalid module path component in '" + pathToUtf8(Relative) + "'"));
                Name += '.';
                Name += *Segment;
            }
            return Name;
        }
    } // namespace

    std::expected<PackageInputs, core::Diagnostic> planSourceInputs(const DriverCompileRequest& Request)
    {
        PackageInputs Result;
        INK_RETURN_UNEXPECTED_IF(Request.InputFiles.empty(), core::makeDiagnostic<core::DiagnosticKind::DriverMissingInput>({}, CompilerName, "no input source files specified"));
        INK_TRY_ASSIGN(auto ResolvedPackage, resolvePackageIdentity(Request));
        INK_RETURN_IF(Request.InputFiles.size() > 1U && !Request.PackageRoot, invalidRoot("multiple inputs require --package-root and --package-name"));
        std::error_code Error;
        if (Request.PackageRoot)
        {
            INK_RETURN_IF(!ResolvedPackage || ResolvedPackage->empty(), invalidRoot("an explicit package root requires --package-name"));
            Result.Root = fs::canonical(*Request.PackageRoot, Error);
            INK_RETURN_IF(Error || !fs::is_directory(Result.Root, Error) || Error, invalidRoot("cannot resolve directory '" + pathToUtf8(*Request.PackageRoot) + "'"));
        }
        if (ResolvedPackage)
        {
            Result.PackageName = std::move(*ResolvedPackage);
        }
        Result.Files.reserve(Request.InputFiles.size());
        for (const auto& Path : Request.InputFiles)
        {
            SourceInput Input;
            Input.PhysicalPath = fs::canonical(Path, Error);
            INK_RETURN_IF(Error || !fs::is_regular_file(Input.PhysicalPath, Error) || Error, readFailure(Path, "file does not exist or is not a regular file"));
            if (Result.PackageName.empty())
            {
                const auto Stem = pathToUtf8(Path.stem());
                INK_TRY_ASSIGN(Result.PackageName, normalizePackageName(Stem));
            }
            INK_TRY_ASSIGN(Input.PhysicalKey, core::pathToUtf8(Input.PhysicalPath).transform_error(onReadFailure(Path, "cannot encode source file identity")));
            if (!Request.PackageRoot)
            {
                // A single standalone input is the package's virtual mod.ink.
                Result.Root = Input.PhysicalPath.parent_path();
                Input.ModuleName = Result.PackageName;
                Input.IsDirectoryMod = true;
            }
            else
            {
                const auto Relative = Input.PhysicalPath.lexically_relative(Result.Root);
                INK_RETURN_IF(Relative.empty() || *Relative.begin() == "..", invalidRoot("input '" + Input.PhysicalKey + "' is outside the package root"));
                const auto FileName = pathToUtf8(Relative.filename());
                Input.IsDirectoryMod = FileName == core::DirectoryModuleFile;
                INK_RETURN_UNEXPECTED_IF(!Input.IsDirectoryMod && asciiCaseInsensitiveEquals(FileName, core::DirectoryModuleFile), core::makeDiagnostic<core::DiagnosticKind::SemaModulePathCaseOrNfcMismatch>({}, Result.PackageName, pathToUtf8(Relative)));
                INK_TRY_ASSIGN(Input.ModuleName, moduleName(Relative, Result.PackageName, Input.IsDirectoryMod));

                // Check exact segment spelling when the caller supplied a path directly under PackageRoot.
                const auto SuppliedAbs = fs::absolute(Path, Error).lexically_normal();
                const auto RootAbs = fs::absolute(*Request.PackageRoot, Error).lexically_normal();
                if (!Error)
                {
                    const auto SuppliedRel = SuppliedAbs.lexically_relative(RootAbs);
                    if (!SuppliedRel.empty() && *SuppliedRel.begin() != "..")
                    {
                        auto SupIt = SuppliedRel.begin();
                        auto CanIt = Relative.begin();
                        while (SupIt != SuppliedRel.end() && CanIt != Relative.end())
                        {
                            const auto SupText = pathToUtf8(*SupIt);
                            const auto CanText = pathToUtf8(*CanIt);
                            INK_RETURN_UNEXPECTED_IF(SupText != CanText && asciiCaseInsensitiveEquals(SupText, CanText), core::makeDiagnostic<core::DiagnosticKind::SemaModulePathCaseOrNfcMismatch>({}, Input.ModuleName, pathToUtf8(Relative)));
                            ++SupIt;
                            ++CanIt;
                        }
                    }
                }
                Error.clear();
            }
            // LLVM's Windows UniqueID hashes the path. Filesystem equivalence also recognizes hard links.
            for (const auto& Previous : Result.Files)
            {
                INK_RETURN_UNEXPECTED_IF(Previous.PhysicalPath == Input.PhysicalPath || fs::equivalent(Previous.PhysicalPath, Input.PhysicalPath, Error), core::makeDiagnostic<core::DiagnosticKind::SemaModulePhysicalFileAlias>({}, Input.ModuleName, Input.PhysicalKey));
                INK_RETURN_IF(Error, readFailure(Path, "unable to compare source file identities"));
                INK_RETURN_UNEXPECTED_IF(Previous.ModuleName == Input.ModuleName, core::makeDiagnostic<core::DiagnosticKind::SemaModuleLeafDirConflict>({}, Input.ModuleName));
                INK_RETURN_UNEXPECTED_IF(!Previous.IsDirectoryMod && isStrictModulePrefix(Input.ModuleName, Previous.ModuleName), core::makeDiagnostic<core::DiagnosticKind::SemaSubmoduleUnderLeafModule>({}, Previous.ModuleName));
                INK_RETURN_UNEXPECTED_IF(!Input.IsDirectoryMod && isStrictModulePrefix(Previous.ModuleName, Input.ModuleName), core::makeDiagnostic<core::DiagnosticKind::SemaSubmoduleUnderLeafModule>({}, Input.ModuleName));
            }
            Result.Files.push_back(std::move(Input));
        }
        return Result;
    }

    std::expected<core::SourceId, core::Diagnostic> readSourceStream(core::SourceManager& Sources, std::istream& Input, std::uintmax_t Size, const std::filesystem::path& ReportedPath)
    {
        INK_TRY_ASSIGN(auto Content, readSourceText(Input, Size).transform_error(onReadFailure(ReportedPath)));
        return Sources.tryAddSource(pathToUtf8(ReportedPath), std::move(Content)).transform_error(onReadFailure(ReportedPath));
    }

    std::expected<core::SourceId, core::Diagnostic> readSourceFile(core::SourceManager& Sources, const std::filesystem::path& PhysicalPath, const std::filesystem::path& DisplayPath)
    {
        const fs::path& ReportedPath = DisplayPath.empty() ? PhysicalPath : DisplayPath;
        std::error_code Error;
        const auto Size = fs::file_size(PhysicalPath, Error);
        INK_RETURN_IF(Error, readFailure(ReportedPath, "unable to query file size"));
        std::ifstream File(PhysicalPath, std::ios::binary);
        return readSourceStream(Sources, File, Size, ReportedPath);
    }
} // namespace ink::toolchain::driver
