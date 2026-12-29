#include "ink/toolchain/inspect/meta_inspector.h"

#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/symbol_format.h"
#include "ink/frontend/context.h"
#include "ink/hir/layout.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/session/sema_session.h"
#include "ink/target/target_context.h"
#include "ink/toolchain/inspect/hir_printer.h"

#include <algorithm>
#include <iomanip>
#include <map>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace ink::toolchain::inspect
{
    namespace
    {
        std::string escapeJson(std::string_view Text)
        {
            std::string Out;
            Out.reserve(Text.size() + 8U);
            for (const unsigned char Ch : Text)
            {
                switch (Ch)
                {
                case '"':
                    Out.append("\\\"");
                    break;
                case '\\':
                    Out.append("\\\\");
                    break;
                case '\b':
                    Out.append("\\b");
                    break;
                case '\f':
                    Out.append("\\f");
                    break;
                case '\n':
                    Out.append("\\n");
                    break;
                case '\r':
                    Out.append("\\r");
                    break;
                case '\t':
                    Out.append("\\t");
                    break;
                default:
                    if (Ch < 0x20U)
                    {
                        std::ostringstream Hex;
                        Hex << "\\u" << std::hex << std::setw(4) << std::setfill('0') << static_cast<unsigned>(Ch);
                        Out.append(Hex.str());
                    }
                    else
                    {
                        Out.push_back(static_cast<char>(Ch));
                    }
                    break;
                }
            }
            return Out;
        }

        std::string_view knownSectionName(inkmeta::MetaSectionKind Kind) noexcept
        {
            switch (Kind)
            {
            case inkmeta::MetaSectionKind::Manifest:
                return "Manifest";
            case inkmeta::MetaSectionKind::Modules:
                return "Modules";
            case inkmeta::MetaSectionKind::Names:
                return "Names";
            case inkmeta::MetaSectionKind::Decls:
                return "Decls";
            case inkmeta::MetaSectionKind::Types:
                return "Types";
            case inkmeta::MetaSectionKind::Layouts:
                return "Layouts";
            case inkmeta::MetaSectionKind::Symbols:
                return "Symbols";
            case inkmeta::MetaSectionKind::Templates:
                return "Templates";
            case inkmeta::MetaSectionKind::Bodies:
                return "Bodies";
            case inkmeta::MetaSectionKind::Fragments:
                return "Fragments";
            case inkmeta::MetaSectionKind::Origins:
                return "Origins";
            case inkmeta::MetaSectionKind::Attributes:
                return "Attributes";
            case inkmeta::MetaSectionKind::Values:
                return "Values";
            case inkmeta::MetaSectionKind::Dependencies:
                return "Dependencies";
            default:
                return {};
            }
        }

        std::string sectionNameOrRaw(inkmeta::MetaSectionKind Kind)
        {
            const std::string_view Known = knownSectionName(Kind);
            if (!Known.empty())
            {
                return std::string(Known);
            }
            return "Unknown(" + std::to_string(static_cast<std::uint16_t>(Kind)) + ")";
        }

        std::string companionKindName(inkmeta::CompanionArtifactKind Kind)
        {
            switch (Kind)
            {
            case inkmeta::CompanionArtifactKind::ObjectFile:
                return "ObjectFile";
            case inkmeta::CompanionArtifactKind::StaticArchive:
                return "StaticArchive";
            case inkmeta::CompanionArtifactKind::DynamicLibrary:
                return "DynamicLibrary";
            case inkmeta::CompanionArtifactKind::DebugInfo:
                return "DebugInfo";
            case inkmeta::CompanionArtifactKind::LlvmIr:
                return "LlvmIr";
            case inkmeta::CompanionArtifactKind::HirText:
                return "HirText";
            }
            return "Unknown";
        }

        std::string bootstrapModeText(sema::BootstrapMode Mode)
        {
            switch (Mode)
            {
            case sema::BootstrapMode::Normal:
                return "Normal";
            case sema::BootstrapMode::NoCore:
                return "NoCore";
            case sema::BootstrapMode::BuildingBuiltin:
                return "BuildingBuiltin";
            case sema::BootstrapMode::BuildingCore:
                return "BuildingCore";
            case sema::BootstrapMode::BuildingStdConcurrency:
                return "BuildingStdConcurrency";
            }
            return "Normal";
        }

        target::TargetContext targetFromManifest(const inkmeta::PackageManifestSummary& Manifest)
        {
            target::TargetContextMetadata Meta;
            Meta.AbiEnvironment = Manifest.AbiEnvironment;
            Meta.AbiFlags = Manifest.AbiFlags;
            auto Created = target::TargetContext::tryCreate(Manifest.Arch, Manifest.OS, Manifest.Order, Manifest.Backend == target::TargetBackend::AOT, std::move(Meta));
            return Created ? std::move(*Created) : target::TargetContext::native();
        }

        bool matchesFilter(std::string_view Candidate, const std::optional<std::string>& Pattern) noexcept
        {
            return !Pattern.has_value() || Pattern->empty() || Candidate.find(*Pattern) != std::string_view::npos;
        }

        std::string formatDisplaySymbol(std::string_view Mangled, bool Demangle)
        {
            if (!Demangle)
            {
                return std::string(Mangled);
            }
            if (const auto Parsed = demangle::SymbolDemangler::parse(Mangled); Parsed.has_value() && !Parsed->Formatted.empty())
            {
                return Parsed->Formatted;
            }
            return std::string(Mangled);
        }

        std::string formatFunctionSignatureOnly(const sema::SemaSession& Session, const hir::SemFuncSig& Sig)
        {
            std::ostringstream Out;
            Out << "(";
            bool First = true;
            if (Sig.ReceiverType.valid())
            {
                Out << HirTextPrinter::formatType(Session, Sig.ReceiverType);
                First = false;
            }
            for (const auto& P : Sig.Params)
            {
                if (!First)
                {
                    Out << ", ";
                }
                First = false;
                Out << HirTextPrinter::formatType(Session, P.Type);
            }
            if (Sig.IsCVariadic)
            {
                if (!First)
                {
                    Out << ", ";
                }
                Out << "...";
            }
            Out << ") -> " << HirTextPrinter::formatType(Session, Sig.ReturnType);
            return std::move(Out).str();
        }

        class BuiltSymbolLookup final : public InkMetaSymbolLookup
        {
            public:
                void addCompact(std::string KindTag, std::string HashHex, demangle::SymbolMetadata Meta)
                {
                    const std::string Key = KindTag + ":" + HashHex;
                    CompactByKey.try_emplace(Key, std::move(Meta));
                }

                void addSignature(const std::string& StrippedMangled, std::string Signature)
                {
                    if (AmbiguousSignatures.contains(StrippedMangled))
                    {
                        return;
                    }
                    const auto [It, Inserted] = SignaturesByMangled.try_emplace(StrippedMangled, std::move(Signature));
                    if (!Inserted && It->second != Signature)
                    {
                        SignaturesByMangled.erase(It);
                        AmbiguousSignatures.insert(StrippedMangled);
                    }
                }

                std::optional<demangle::SymbolMetadata> lookupByHash(std::string_view KindTag, std::string_view Sha256LowerHex) const override
                {
                    const std::string Key = std::string(KindTag) + ":" + std::string(Sha256LowerHex);
                    const auto It = CompactByKey.find(Key);
                    return It == CompactByKey.end() ? std::nullopt : std::optional<demangle::SymbolMetadata>(It->second);
                }

                std::optional<std::string> lookupSignature(std::string_view StrippedMangledName) const override
                {
                    const auto It = SignaturesByMangled.find(std::string(StrippedMangledName));
                    return It == SignaturesByMangled.end() ? std::nullopt : std::optional<std::string>(It->second);
                }

            private:
                std::unordered_map<std::string, demangle::SymbolMetadata> CompactByKey;
                std::unordered_map<std::string, std::string> SignaturesByMangled;
                std::unordered_set<std::string> AmbiguousSignatures;
        };
    } // namespace

    std::optional<inkmeta::MetaSectionKind> InkMetaInspector::parseSectionName(std::string_view Name) noexcept
    {
        for (std::uint16_t Raw = 1U; Raw <= 14U; ++Raw)
        {
            const auto Kind = static_cast<inkmeta::MetaSectionKind>(Raw);
            if (knownSectionName(Kind) == Name)
            {
                return Kind;
            }
        }
        return std::nullopt;
    }

    std::expected<std::string, inkmeta::MetaError> InkMetaInspector::inspectHeaderAndManifest(const inkmeta::InkMetaContainerReader& Reader, OutputFormat Format)
    {
        std::vector<inkmeta::DependentPackageSummary> Deps;
        std::vector<inkmeta::CompanionArtifactDesc> Artifacts;
        auto ManifestRes = inkmeta::inspectPackageManifestOnly(Reader, &Deps, &Artifacts);
        if (!ManifestRes)
        {
            return std::unexpected(std::move(ManifestRes.error()));
        }
        const auto& M = *ManifestRes;
        const auto& H = Reader.header();
        const auto Sections = Reader.sections();

        std::uint64_t SectionsTotal = 0U;
        for (const auto& Sec : Sections)
        {
            SectionsTotal += Sec.Size;
        }
        const std::uint64_t OverheadBytes = H.FileSize >= SectionsTotal ? (H.FileSize - SectionsTotal) : 0U;

        std::ostringstream Out;
        if (Format == OutputFormat::Json)
        {
            Out << "{\n";
            Out << "  \"formatMajor\": " << H.FormatMajor << ",\n";
            Out << "  \"formatMinor\": " << H.FormatMinor << ",\n";
            Out << "  \"fileSize\": " << H.FileSize << ",\n";
            Out << "  \"requiredFeatures\": " << H.RequiredFeatures << ",\n";
            Out << "  \"optionalFeatures\": " << H.OptionalFeatures << ",\n";
            Out << "  \"packageName\": \"" << escapeJson(M.PackageName) << "\",\n";
            Out << "  \"packageSemVer\": \"" << escapeJson(M.PackageSemVer) << "\",\n";
            Out << "  \"buildUuid\": \"" << core::toLowerHex(M.BuildUuid) << "\",\n";
            Out << "  \"toolchainVer\": \"" << escapeJson(M.ToolchainVer) << "\",\n";
            Out << "  \"semanticsVer\": \"" << escapeJson(M.SemanticsVer) << "\",\n";
            Out << "  \"typeKeyVer\": " << M.TypeKeyVer << ",\n";
            Out << "  \"tableAbiVer\": " << M.TableAbiVer << ",\n";
            Out << "  \"inkCallAbiVersion\": " << M.InkCallAbiVersion << ",\n";
            Out << "  \"bootstrapMode\": \"" << bootstrapModeText(M.Mode) << "\",\n";
            Out << "  \"target\": {\"arch\": \"" << target::targetArchName(M.Arch) << "\", \"os\": \"" << target::targetOSName(M.OS) << "\", \"abiEnv\": \"" << escapeJson(M.AbiEnvironment) << "\", \"pointerBits\": " << M.PointerBits << "},\n";
            Out << "  \"effectiveFeatures\": {";
            for (std::size_t I = 0U; I < M.EffectiveFeatures.size(); ++I)
            {
                if (I > 0U)
                {
                    Out << ", ";
                }
                Out << "\"" << escapeJson(M.EffectiveFeatures[I].first) << "\": " << (M.EffectiveFeatures[I].second ? "true" : "false");
            }
            Out << "},\n";
            Out << "  \"sections\": [\n";
            for (std::size_t I = 0U; I < Sections.size(); ++I)
            {
                const auto& S = Sections[I];
                const double Ratio = H.FileSize > 0U ? static_cast<double>(S.Size) / static_cast<double>(H.FileSize) : 0.0;
                Out << "    {\"kind\": " << static_cast<std::uint16_t>(S.Kind) << ", \"name\": \"" << escapeJson(sectionNameOrRaw(S.Kind)) << "\", \"records\": " << S.RecordCount << ", \"size\": " << S.Size << ", \"ratio\": " << std::fixed << std::setprecision(6) << Ratio << "}" << (I + 1U < Sections.size() ? "," : "") << "\n";
            }
            Out << "  ],\n";
            Out << "  \"overheadBytes\": " << OverheadBytes << ",\n";
            Out << "  \"dependencies\": [\n";
            for (std::size_t I = 0U; I < Deps.size(); ++I)
            {
                const auto& D = Deps[I];
                Out << "    {\"package\": \"" << escapeJson(D.PackageName) << "\", \"version\": \"" << escapeJson(D.PackageSemVer) << "\", \"buildUuid\": \"" << core::toLowerHex(D.BuildUuid) << "\", \"direct\": " << (D.IsDirect ? "true" : "false") << "}" << (I + 1U < Deps.size() ? "," : "") << "\n";
            }
            Out << "  ],\n";
            Out << "  \"companionArtifacts\": [\n";
            for (std::size_t I = 0U; I < Artifacts.size(); ++I)
            {
                const auto& A = Artifacts[I];
                Out << "    {\"kind\": \"" << companionKindName(A.Kind) << "\", \"path\": \"" << escapeJson(A.RelativePath) << "\", \"sha256\": \"" << core::toLowerHex(A.Sha256) << "\", \"relocModel\": \"" << escapeJson(A.RelocModel) << "\"}" << (I + 1U < Artifacts.size() ? "," : "") << "\n";
            }
            Out << "  ]\n";
            Out << "}\n";
            return std::move(Out).str();
        }

        Out << "InkMeta v" << H.FormatMajor << "." << H.FormatMinor << " (" << H.FileSize << " bytes)\n";
        Out << "Package: " << M.PackageName << " " << M.PackageSemVer << " [" << core::toLowerHex(M.BuildUuid) << "]\n";
        Out << "Toolchain: " << M.ToolchainVer << " (semantics " << M.SemanticsVer << ")\n";
        Out << "ABI: TypeKeyVer=" << M.TypeKeyVer << " TableAbiVer=" << M.TableAbiVer << " InkCallAbiVersion=" << M.InkCallAbiVersion << " Mode=" << bootstrapModeText(M.Mode) << "\n";
        Out << "Target: " << target::targetArchName(M.Arch) << "-" << target::targetOSName(M.OS) << (M.AbiEnvironment.empty() ? "" : "-" + M.AbiEnvironment) << " (" << M.PointerBits << "-bit)\n";
        Out << "Features Mask: required=0x" << std::hex << H.RequiredFeatures << " optional=0x" << H.OptionalFeatures << std::dec << "\n";
        if (!M.EffectiveFeatures.empty())
        {
            Out << "Package Features:";
            for (const auto& [K, V] : M.EffectiveFeatures)
            {
                Out << " " << K << "=" << (V ? "true" : "false");
            }
            Out << "\n";
        }
        Out << "Sections:\n";
        for (const auto& S : Sections)
        {
            const double Pct = H.FileSize > 0U ? (100.0 * static_cast<double>(S.Size) / static_cast<double>(H.FileSize)) : 0.0;
            Out << "  " << sectionNameOrRaw(S.Kind) << ": " << S.Size << " bytes (" << std::fixed << std::setprecision(2) << Pct << "%, " << S.RecordCount << " records)\n";
        }
        Out << "  Overhead/Padding: " << OverheadBytes << " bytes\n";
        Out << "Dependencies (" << Deps.size() << "):\n";
        for (const auto& D : Deps)
        {
            Out << "  " << D.PackageName << " " << D.PackageSemVer << " [" << core::toLowerHex(D.BuildUuid) << "] " << (D.IsDirect ? "direct" : "transitive") << "\n";
        }
        Out << "Companion Artifacts (" << Artifacts.size() << "):\n";
        for (const auto& A : Artifacts)
        {
            Out << "  " << companionKindName(A.Kind) << " " << A.RelativePath << " sha256=" << core::toLowerHex(A.Sha256) << " reloc=" << A.RelocModel << "\n";
        }
        return std::move(Out).str();
    }

    std::expected<void, inkmeta::MetaError> InkMetaInspector::verifyAllRecords(inkmeta::PackageStoreRegistry& Registry, inkmeta::PackageMetadataStore& TargetStore)
    {
        if (auto IdxStatus = TargetStore.container().validateAllSectionIndices(); !IdxStatus)
        {
            return std::unexpected(std::move(IdxStatus.error()));
        }
        if (auto StructStatus = TargetStore.verifyAllRecordsStructure(); !StructStatus)
        {
            return std::unexpected(std::move(StructStatus.error()));
        }
        if (auto Wired = Registry.wireAndVerifyAllDependencies(); !Wired)
        {
            return std::unexpected(std::move(Wired.error()));
        }

        // Hydrate all records in a temporary isolated session to catch broken cross-references or payload errors.
        const target::TargetContext Target = targetFromManifest(TargetStore.manifest());
        core::SourceManager TempSources;
        core::DiagnosticEngine TempDiags(TempSources);
        frontend::FrontendContext TempFrontend(TempSources, TempDiags);
        sema::SemaContext Ctx(TempFrontend, core::SemaConfigLimits{});
        sema::SemaSessionOptions Opts;
        Opts.CurrentPackageName = std::string(TargetStore.packageName());
        sema::SemaSession Session(Ctx, Target, Opts);
        Registry.clearAllSessionBindings();

        for (const auto& Store : Registry.stores())
        {
            if (auto Attached = Store->attachModulesToSession(Session); !Attached)
            {
                Registry.clearAllSessionBindings();
                return std::unexpected(std::move(Attached.error()));
            }
        }
        if (auto Startup = TargetStore.readStartupManifest(); !Startup)
        {
            Registry.clearAllSessionBindings();
            return std::unexpected(std::move(Startup.error()));
        }
        if (auto Syms = TargetStore.readAllRuntimeSymbols(); !Syms)
        {
            Registry.clearAllSessionBindings();
            return std::unexpected(std::move(Syms.error()));
        }
        if (auto GenSyms = TargetStore.readAllGeneratedLinkSymbols(); !GenSyms)
        {
            Registry.clearAllSessionBindings();
            return std::unexpected(std::move(GenSyms.error()));
        }

        for (std::size_t I = 0U; I < Session.moduleCount(); ++I)
        {
            sema::ModuleInterface* Mod = Session.getModule(sema::ModuleId{static_cast<std::uint32_t>(I)});
            if (Mod == nullptr || Mod->packageName() != TargetStore.packageName())
            {
                continue;
            }
            auto Exported = Mod->allExportedDecls();
            if (!Exported)
            {
                Registry.clearAllSessionBindings();
                return std::unexpected(inkmeta::MetaError{inkmeta::MetaErrorKind::InvalidRecordPayload, Exported.error().Message, std::string(TargetStore.artifactPath())});
            }
            for (const hir::DefId Def : *Exported)
            {
                auto Hdr = Mod->loadDeclHeader(Def);
                if (!Hdr)
                {
                    Registry.clearAllSessionBindings();
                    return std::unexpected(inkmeta::MetaError{inkmeta::MetaErrorKind::InvalidRecordPayload, Hdr.error().Message, std::string(TargetStore.artifactPath())});
                }
            }
        }

        Registry.clearAllSessionBindings();
        return {};
    }

    std::expected<std::string, inkmeta::MetaError> InkMetaInspector::dumpStore(inkmeta::PackageStoreRegistry& Registry, inkmeta::PackageMetadataStore& TargetStore, const MetaDumpOptions& Options)
    {
        if (auto Wired = Registry.wireAndVerifyAllDependencies(); !Wired)
        {
            return std::unexpected(std::move(Wired.error()));
        }

        const target::TargetContext Target = targetFromManifest(TargetStore.manifest());
        core::SourceManager TempSources;
        core::DiagnosticEngine TempDiags(TempSources);
        frontend::FrontendContext TempFrontend(TempSources, TempDiags);
        sema::SemaContext Ctx(TempFrontend, core::SemaConfigLimits{});
        sema::SemaSessionOptions Opts;
        Opts.CurrentPackageName = std::string(TargetStore.packageName());
        sema::SemaSession Session(Ctx, Target, Opts);
        Registry.clearAllSessionBindings();

        for (const auto& Store : Registry.stores())
        {
            if (auto Attached = Store->attachModulesToSession(Session); !Attached)
            {
                Registry.clearAllSessionBindings();
                return std::unexpected(std::move(Attached.error()));
            }
        }

        const bool WantAll = !Options.OnlySection.has_value() && !Options.IncludeLayouts && !Options.IncludeVTables && !Options.IncludeInterfaceTables && !Options.IncludeStartupManifest && !Options.IncludeHirBodies && !Options.IncludeDependencies;

        struct DumpedDecl
        {
                std::string ModulePath;
                std::string Name;
                std::string Kind;
                std::string Detail;
        };
        std::vector<DumpedDecl> Decls;
        std::vector<std::string> LayoutLines;
        std::vector<std::string> VTableLines;
        std::vector<std::string> ITableLines;
        std::vector<std::string> HirBlocks;

        for (std::size_t I = 0U; I < Session.moduleCount(); ++I)
        {
            sema::ModuleInterface* Mod = Session.getModule(sema::ModuleId{static_cast<std::uint32_t>(I)});
            if (Mod == nullptr || Mod->packageName() != TargetStore.packageName())
            {
                continue;
            }
            if (Options.FilterModulePath.has_value() && Mod->canonicalPath() != *Options.FilterModulePath)
            {
                continue;
            }
            auto Exported = Mod->allExportedDecls();
            if (!Exported)
            {
                Registry.clearAllSessionBindings();
                return std::unexpected(inkmeta::MetaError{inkmeta::MetaErrorKind::InvalidRecordPayload, Exported.error().Message, std::string(TargetStore.artifactPath())});
            }
            for (const hir::DefId Def : *Exported)
            {
                auto HdrRes = Mod->loadDeclHeader(Def);
                if (!HdrRes || *HdrRes == nullptr)
                {
                    continue;
                }
                const auto* Hdr = *HdrRes;
                const std::string DeclName = Hdr->Name != core::NAME_None ? std::string(core::NamePool::instance().text(Hdr->Name)) : "<anon>";
                if (!matchesFilter(DeclName, Options.FilterSymbolPattern))
                {
                    continue;
                }
                std::string KindStr = "decl";
                std::string DetailStr;
                if (Hdr->Kind == sema::SemDeclKind::Function)
                {
                    KindStr = "func";
                    if (auto FnRes = Mod->loadFunctionDetail(Def); FnRes && *FnRes != nullptr)
                    {
                        DetailStr = formatFunctionSignatureOnly(Session, (*FnRes)->Signature.CanonicalSig);
                    }
                    if (Options.IncludeHirBodies)
                    {
                        const sema::BodyLookupKey Key{Def, nullptr, 0U, hir::SynthLifecycleTag::None};
                        if (auto BodyRes = Mod->loadEvaluatableBody(Key); BodyRes && *BodyRes != nullptr)
                        {
                            HirBlocks.push_back(HirTextPrinter::printFunctionBody(Session, **BodyRes));
                        }
                    }
                }
                else if (Hdr->Kind == sema::SemDeclKind::GlobalVar)
                {
                    KindStr = "var";
                    if (auto VarRes = Mod->loadVarDetail(Def); VarRes && *VarRes != nullptr)
                    {
                        DetailStr = HirTextPrinter::formatType(Session, (*VarRes)->Type);
                    }
                }
                else if (Hdr->Kind == sema::SemDeclKind::Struct || Hdr->Kind == sema::SemDeclKind::Class || Hdr->Kind == sema::SemDeclKind::Union || Hdr->Kind == sema::SemDeclKind::Enum || Hdr->Kind == sema::SemDeclKind::Interface)
                {
                    KindStr = Hdr->Kind == sema::SemDeclKind::Struct ? "struct" : (Hdr->Kind == sema::SemDeclKind::Class ? "class" : (Hdr->Kind == sema::SemDeclKind::Union ? "union" : (Hdr->Kind == sema::SemDeclKind::Enum ? "enum" : "interface")));
                    if (!Hdr->IsTemplate)
                    {
                        hir::TypeFlags InitFlags = hir::TypeFlags::None;
                        if (Hdr->Kind == sema::SemDeclKind::Class)
                        {
                            InitFlags = hir::TypeFlags::IsClass;
                        }
                        else if (Hdr->Kind == sema::SemDeclKind::Interface)
                        {
                            InitFlags = hir::TypeFlags::IsInterface;
                        }
                        const hir::TypeId NomType = Session.typeTable().findNominal(Def).value_or(Session.typeTable().internNominal(Def, InitFlags));
                        if (Options.IncludeLayouts || WantAll)
                        {
                            if (auto LayoutRes = Mod->loadTypeLayout(NomType); LayoutRes && *LayoutRes != nullptr)
                            {
                                const auto* Layout = *LayoutRes;
                                std::ostringstream L;
                                L << Mod->canonicalPath() << "." << DeclName << ": size=" << Layout->ByteSize << " align=" << Layout->ByteAlign << " fields=" << Layout->Fields.size();
                                for (const auto& F : Layout->Fields)
                                {
                                    L << " [" << (F.Name != core::NAME_None ? core::NamePool::instance().text(F.Name) : "_") << "@" << F.ByteOffset << ":" << F.ByteSize << "]";
                                }
                                LayoutLines.push_back(std::move(L).str());
                            }
                        }
                        if (Options.IncludeVTables && Hdr->Kind == sema::SemDeclKind::Class)
                        {
                            if (auto VtRes = Mod->loadClassVTable(NomType); VtRes && *VtRes != nullptr)
                            {
                                VTableLines.push_back(std::string(Mod->canonicalPath()) + "." + DeclName + ": vtable slots=" + std::to_string((*VtRes)->MethodSlots.size()));
                            }
                        }
                        if (Options.IncludeInterfaceTables)
                        {
                            if (auto InfoRes = Mod->loadNominalTypeInfo(NomType); InfoRes && *InfoRes != nullptr)
                            {
                                for (const hir::TypeId Iface : (*InfoRes)->DirectParentInterfaces)
                                {
                                    if (auto ItRes = Mod->loadInterfaceTable(NomType, Iface); ItRes && *ItRes != nullptr)
                                    {
                                        ITableLines.push_back(std::string(Mod->canonicalPath()) + "." + DeclName + " -> " + HirTextPrinter::formatType(Session, Iface) + ": slots=" + std::to_string((*ItRes)->MethodImplSlots.size()));
                                    }
                                }
                            }
                        }
                    }
                }
                Decls.push_back({std::string(Mod->canonicalPath()), DeclName, KindStr, DetailStr});
            }
        }

        auto StartupRes = TargetStore.readStartupManifest();
        auto SymsRes = TargetStore.readAllRuntimeSymbols();
        Registry.clearAllSessionBindings();

        std::ostringstream Out;
        if (Options.Format == OutputFormat::Json)
        {
            Out << "{\n";
            Out << "  \"package\": \"" << escapeJson(TargetStore.packageName()) << "\",\n";
            Out << "  \"declarations\": [\n";
            for (std::size_t I = 0U; I < Decls.size(); ++I)
            {
                Out << "    {\"module\": \"" << escapeJson(Decls[I].ModulePath) << "\", \"kind\": \"" << escapeJson(Decls[I].Kind) << "\", \"name\": \"" << escapeJson(Decls[I].Name) << "\", \"detail\": \"" << escapeJson(Decls[I].Detail) << "\"}" << (I + 1U < Decls.size() ? "," : "") << "\n";
            }
            Out << "  ],\n";
            Out << "  \"layouts\": [";
            for (std::size_t I = 0U; I < LayoutLines.size(); ++I)
            {
                if (I > 0U)
                {
                    Out << ", ";
                }
                Out << "\"" << escapeJson(LayoutLines[I]) << "\"";
            }
            Out << "],\n";
            Out << "  \"hirBodies\": [";
            for (std::size_t I = 0U; I < HirBlocks.size(); ++I)
            {
                if (I > 0U)
                {
                    Out << ", ";
                }
                Out << "\"" << escapeJson(HirBlocks[I]) << "\"";
            }
            Out << "],\n";
            Out << "  \"symbols\": [\n";
            if (SymsRes)
            {
                bool First = true;
                for (const auto& S : *SymsRes)
                {
                    const std::string Disp = formatDisplaySymbol(S.MangledSymbolName, Options.DemangleSymbols);
                    if (!matchesFilter(Disp, Options.FilterSymbolPattern) && !matchesFilter(S.MangledSymbolName, Options.FilterSymbolPattern))
                    {
                        continue;
                    }
                    if (!First)
                    {
                        Out << ",\n";
                    }
                    First = false;
                    Out << "    {\"mangled\": \"" << escapeJson(S.MangledSymbolName) << "\", \"display\": \"" << escapeJson(Disp) << "\", \"kind\": \"" << escapeJson(S.SymbolKind) << "\", \"ffi\": \"" << escapeJson(S.FfiDirection) << "\"}";
                }
                if (!First)
                {
                    Out << "\n";
                }
            }
            Out << "  ]\n";
            Out << "}\n";
            return std::move(Out).str();
        }

        Out << "Package: " << TargetStore.packageName() << " (" << TargetStore.manifest().PackageSemVer << ")\n";
        if (WantAll || !Options.OnlySection.has_value() || *Options.OnlySection == inkmeta::MetaSectionKind::Decls)
        {
            Out << "Declarations (" << Decls.size() << "):\n";
            for (const auto& D : Decls)
            {
                Out << "  " << D.ModulePath << "." << D.Name << " [" << D.Kind << "]";
                if (!D.Detail.empty())
                {
                    Out << " " << D.Detail;
                }
                Out << "\n";
            }
        }
        if ((Options.IncludeLayouts || WantAll) && !LayoutLines.empty())
        {
            Out << "Layouts:\n";
            for (const auto& L : LayoutLines)
            {
                Out << "  " << L << "\n";
            }
        }
        if (Options.IncludeVTables && !VTableLines.empty())
        {
            Out << "VTables:\n";
            for (const auto& V : VTableLines)
            {
                Out << "  " << V << "\n";
            }
        }
        if (Options.IncludeInterfaceTables && !ITableLines.empty())
        {
            Out << "InterfaceTables:\n";
            for (const auto& It : ITableLines)
            {
                Out << "  " << It << "\n";
            }
        }
        if ((Options.IncludeStartupManifest || WantAll) && StartupRes)
        {
            Out << "Startup Manifest: init_hooks=" << StartupRes->InitHooks.size() << " dynamic_inits=" << StartupRes->ModuleDynamicInits.size() << " static_exits=" << StartupRes->StaticExits.size() << " instance_startups=" << StartupRes->InstanceStartups.size() << "\n";
        }
        if (Options.IncludeHirBodies)
        {
            Out << "HIR Eval Bodies (" << HirBlocks.size() << "):\n";
            for (const auto& H : HirBlocks)
            {
                Out << H << "\n";
            }
        }
        if (Options.IncludeDependencies || WantAll)
        {
            Out << "Dependencies (" << TargetStore.dependentPackages().size() << "):\n";
            for (const auto& Dep : TargetStore.dependentPackages())
            {
                Out << "  " << Dep.PackageName << " " << Dep.PackageSemVer << " [" << core::toLowerHex(Dep.BuildUuid) << "] " << (Dep.IsDirect ? "direct" : "transitive") << "\n";
            }
        }
        if (SymsRes && (WantAll || (Options.OnlySection.has_value() && *Options.OnlySection == inkmeta::MetaSectionKind::Symbols)))
        {
            Out << "Runtime Symbols:\n";
            for (const auto& S : *SymsRes)
            {
                const std::string Disp = formatDisplaySymbol(S.MangledSymbolName, Options.DemangleSymbols);
                if (!matchesFilter(Disp, Options.FilterSymbolPattern) && !matchesFilter(S.MangledSymbolName, Options.FilterSymbolPattern))
                {
                    continue;
                }
                Out << "  " << Disp << " (" << S.SymbolKind << ", ffi=" << S.FfiDirection << ")\n";
            }
        }
        return std::move(Out).str();
    }

    std::expected<std::unique_ptr<InkMetaSymbolLookup>, inkmeta::MetaError> buildDetailedSymbolLookup(std::span<const std::string> MetadataPaths)
    {
        auto Lookup = std::make_unique<BuiltSymbolLookup>();
        for (const std::string& Path : MetadataPaths)
        {
            inkmeta::PackageStoreRegistry Reg;
            auto Root = Reg.loadInspectionRoot(Path);
            if (!Root)
            {
                return std::unexpected(std::move(Root.error()));
            }
            if (auto StructOk = (*Root)->verifyAllRecordsStructure(); !StructOk)
            {
                return std::unexpected(std::move(StructOk.error()));
            }

            // Index CompactSymbols for hash expansion.
            auto Compacts = (*Root)->readAllCompactSymbols();
            if (!Compacts)
            {
                return std::unexpected(std::move(Compacts.error()));
            }
            for (const auto& C : *Compacts)
            {
                std::string_view Name = C.MangledSymbolName;
                if (Name.starts_with(core::symbol::Prefix))
                {
                    Name.remove_prefix(core::symbol::Prefix.size());
                    const std::size_t U = Name.find('_');
                    if (U != std::string_view::npos)
                    {
                        const std::string Tag(Name.substr(0U, U));
                        std::string_view Rest = Name.substr(U + 1U);
                        if (Rest.starts_with(core::symbol::HashPrefix))
                        {
                            Rest.remove_prefix(core::symbol::HashPrefix.size());
                            demangle::SymbolMetadata Meta;
                            Meta.CanonicalPayload = C.CanonicalPayload;
                            Lookup->addCompact(Tag, std::string(Rest), std::move(Meta));
                        }
                    }
                }
            }

            // Index non-FFI RuntimeSymbol signatures when decodable within this snapshot.
            auto RuntimeSyms = (*Root)->readAllRuntimeSymbols();
            if (!RuntimeSyms)
            {
                return std::unexpected(std::move(RuntimeSyms.error()));
            }
            const target::TargetContext Target = targetFromManifest((*Root)->manifest());
            core::SourceManager TempSources;
            core::DiagnosticEngine TempDiags(TempSources);
            frontend::FrontendContext TempFrontend(TempSources, TempDiags);
            sema::SemaContext Ctx(TempFrontend, core::SemaConfigLimits{});
            sema::SemaSessionOptions Opts;
            Opts.CurrentPackageName = std::string((*Root)->packageName());
            sema::SemaSession Session(Ctx, Target, Opts);
            if ((*Root)->attachModulesToSession(Session).has_value())
            {
                for (const auto& Sym : *RuntimeSyms)
                {
                    if (Sym.FfiDirection != "None" || !Sym.SymbolTypeRef.isValid() || !Sym.MangledSymbolName.starts_with(core::symbol::Prefix))
                    {
                        continue;
                    }
                    auto TyRes = (*Root)->decodeOrGetType(Session, Sym.SymbolTypeRef);
                    if (!TyRes)
                    {
                        continue;
                    }
                    const hir::SemType& Info = Session.typeTable().get(*TyRes);
                    if (Info.Kind == hir::SemTypeKind::Function && Info.FuncSig != nullptr)
                    {
                        Lookup->addSignature(Sym.MangledSymbolName, formatFunctionSignatureOnly(Session, *Info.FuncSig));
                    }
                }
            }
            Reg.clearAllSessionBindings();
        }
        return Lookup;
    }

    std::expected<std::unique_ptr<demangle::SymbolLookup>, inkmeta::MetaError> buildSymbolLookup(std::span<const std::string> MetadataPaths)
    {
        auto Detailed = buildDetailedSymbolLookup(MetadataPaths);
        if (!Detailed)
        {
            return std::unexpected(std::move(Detailed.error()));
        }
        return std::unique_ptr<demangle::SymbolLookup>(std::move(*Detailed));
    }
} // namespace ink::toolchain::inspect
