#include "source_reader.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/frontend/preprocessor/preprocessor.h"

#include <fstream>
#include <system_error>

namespace ink::toolchain::driver
{
    namespace
    {
        namespace fs = std::filesystem;

        auto invalidRoot(std::string Reason)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--package-root", std::move(Reason)));
        }

        auto readFailure(const fs::path& Path, std::string Reason)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>({}, pathToUtf8(Path), std::move(Reason)));
        }

        std::expected<std::string, core::Diagnostic> moduleName(const fs::path& Relative, std::string_view Package)
        {
            std::string Name(Package);
            auto Components = Relative.parent_path();
            if (Relative.filename() != "mod.ink")
            {
                Components /= Relative.stem();
            }
            for (const auto& Component : Components)
            {
                const auto Text = core::pathToUtf8(Component);
                if (!Text)
                {
                    return readFailure(Relative, "cannot encode module path");
                }
                const auto Segment = frontend::preprocessor::normalizePreprocessorKey(*Text, false);
                if (!Segment || *Segment == "mod")
                {
                    return invalidRoot("invalid module path component in '" + pathToUtf8(Relative) + "'");
                }
                Name += '.';
                Name += *Segment;
            }
            return Name;
        }
    } // namespace

    std::expected<PackageInputs, core::Diagnostic> planSourceInputs(const DriverCompileRequest& Request)
    {
        PackageInputs Result;
        if (Request.InputFiles.empty())
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverMissingInput>({}, "inkc", "no input source files specified"));
        }
        if (Request.InputFiles.size() > 1U && !Request.PackageRoot)
        {
            return invalidRoot("multiple inputs require --package-root and --package-name");
        }
        std::error_code Error;
        if (Request.PackageRoot)
        {
            if (!Request.PackageName || Request.PackageName->empty())
            {
                return invalidRoot("an explicit package root requires --package-name");
            }
            Result.Root = fs::canonical(*Request.PackageRoot, Error);
            if (Error || !fs::is_directory(Result.Root, Error) || Error)
            {
                return invalidRoot("cannot resolve directory '" + pathToUtf8(*Request.PackageRoot) + "'");
            }
        }
        if (Request.PackageName)
        {
            auto Normalized = frontend::preprocessor::normalizePreprocessorKey(*Request.PackageName, false);
            if (!Normalized || *Normalized == "std" || *Normalized == "mod")
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--package-name", "expected an unreserved package identifier"));
            }
            Result.PackageName = std::move(*Normalized);
        }
        Result.Files.reserve(Request.InputFiles.size());
        for (const auto& Path : Request.InputFiles)
        {
            SourceInput Input;
            Input.PhysicalPath = fs::canonical(Path, Error);
            if (Error || !fs::is_regular_file(Input.PhysicalPath, Error) || Error)
            {
                return readFailure(Path, "file does not exist or is not a regular file");
            }
            if (Result.PackageName.empty())
            {
                const auto Stem = pathToUtf8(Path.stem());
                auto Normalized = frontend::preprocessor::normalizePreprocessorKey(Stem, false);
                if (!Normalized || *Normalized == "std" || *Normalized == "mod")
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--package-name", "expected an unreserved package identifier"));
                }
                Result.PackageName = std::move(*Normalized);
            }
            auto Key = core::pathToUtf8(Input.PhysicalPath);
            if (!Key)
            {
                return readFailure(Path, "cannot encode source file identity");
            }
            Input.PhysicalKey = std::move(*Key);
            // LLVM's Windows UniqueID hashes the path. Filesystem equivalence also recognizes hard links.
            for (const auto& Previous : Result.Files)
            {
                if (Previous.PhysicalPath == Input.PhysicalPath || fs::equivalent(Previous.PhysicalPath, Input.PhysicalPath, Error))
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::SemaModulePhysicalFileAlias>({}, Result.PackageName, Input.PhysicalKey));
                }
                if (Error)
                {
                    return readFailure(Path, "unable to compare source file identities");
                }
            }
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
                if (Relative.empty() || *Relative.begin() == "..")
                {
                    return invalidRoot("input '" + Input.PhysicalKey + "' is outside the package root");
                }
                auto Name = moduleName(Relative, Result.PackageName);
                if (!Name)
                {
                    return std::unexpected(std::move(Name.error()));
                }
                Input.ModuleName = std::move(*Name);
                Input.IsDirectoryMod = Relative.filename() == "mod.ink";
                for (const auto& Previous : Result.Files)
                {
                    if (Previous.ModuleName == Input.ModuleName)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::SemaModulePhysicalFileAlias>({}, Result.PackageName, Input.ModuleName));
                    }
                }
            }
            Result.Files.push_back(std::move(Input));
        }
        return Result;
    }

    std::expected<core::SourceId, core::Diagnostic> readSourceFile(core::SourceManager& Sources, const std::filesystem::path& PhysicalPath, const std::filesystem::path& DisplayPath)
    {
        const fs::path& ReportedPath = DisplayPath.empty() ? PhysicalPath : DisplayPath;
        std::error_code Error;
        const auto Size = fs::file_size(PhysicalPath, Error);
        if (Error)
        {
            return readFailure(ReportedPath, "unable to query file size");
        }
        std::ifstream File(PhysicalPath, std::ios::binary);
        auto Content = readSourceText(File, Size);
        if (!Content)
        {
            return readFailure(ReportedPath, std::string(Content.error()));
        }
        auto Source = Sources.tryAddSource(pathToUtf8(ReportedPath), std::move(*Content));
        if (!Source)
        {
            return readFailure(ReportedPath, std::move(Source.error().Message));
        }
        return *Source;
    }
} // namespace ink::toolchain::driver
