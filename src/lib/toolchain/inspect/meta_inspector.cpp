#include "ink/toolchain/inspect/meta_inspector.h"
#include "metadata_surface_walker.h"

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
#include "ink/toolchain/formats/json_mini.h"
#include "ink/toolchain/inspect/hir_printer.h"

#include <algorithm>
#include <iomanip>
#include <locale>
#include <map>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace ink::toolchain::inspect
{
    namespace
    {
        std::string sectionNameOrRaw(inkmeta::MetaSectionKind Kind)
        {
            if (inkmeta::isKnownSection(Kind))
            {
                return std::string(inkmeta::sectionName(Kind));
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
        for (std::size_t Raw = 1U; Raw < inkmeta::StandardSectionSlotCount; ++Raw)
        {
            const auto Kind = static_cast<inkmeta::MetaSectionKind>(Raw);
            if (inkmeta::isKnownSection(Kind) && inkmeta::sectionName(Kind) == Name)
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

        if (Format == OutputFormat::Json)
        {
            formats::JsonObject Root;
            Root.emplace("formatMajor", formats::JsonValue{static_cast<std::int64_t>(H.FormatMajor)});
            Root.emplace("formatMinor", formats::JsonValue{static_cast<std::int64_t>(H.FormatMinor)});
            Root.emplace("fileSize", formats::JsonValue{static_cast<std::int64_t>(H.FileSize)});
            Root.emplace("requiredFeatures", formats::JsonValue{static_cast<std::int64_t>(H.RequiredFeatures)});
            Root.emplace("optionalFeatures", formats::JsonValue{static_cast<std::int64_t>(H.OptionalFeatures)});
            Root.emplace("packageName", formats::JsonValue{M.PackageName});
            Root.emplace("packageSemVer", formats::JsonValue{M.PackageSemVer});
            Root.emplace("buildUuid", formats::JsonValue{core::toLowerHex(M.BuildUuid)});
            Root.emplace("toolchainVer", formats::JsonValue{M.ToolchainVer});
            Root.emplace("semanticsVer", formats::JsonValue{M.SemanticsVer});
            Root.emplace("typeKeyVer", formats::JsonValue{static_cast<std::int64_t>(M.TypeKeyVer)});
            Root.emplace("tableAbiVer", formats::JsonValue{static_cast<std::int64_t>(M.TableAbiVer)});
            Root.emplace("inkCallAbiVersion", formats::JsonValue{static_cast<std::int64_t>(M.InkCallAbiVersion)});
            Root.emplace("bootstrapMode", formats::JsonValue{bootstrapModeText(M.Mode)});

            formats::JsonObject TargetObj;
            TargetObj.emplace("arch", formats::JsonValue{std::string(target::targetArchName(M.Arch))});
            TargetObj.emplace("os", formats::JsonValue{std::string(target::targetOSName(M.OS))});
            TargetObj.emplace("abiEnv", formats::JsonValue{M.AbiEnvironment});
            TargetObj.emplace("pointerBits", formats::JsonValue{static_cast<std::int64_t>(M.PointerBits)});
            Root.emplace("target", formats::JsonValue{std::move(TargetObj)});

            formats::JsonObject FeatsObj;
            for (const auto& [K, V] : M.EffectiveFeatures)
            {
                FeatsObj.emplace(K, formats::JsonValue{V});
            }
            Root.emplace("effectiveFeatures", formats::JsonValue{std::move(FeatsObj)});

            formats::JsonArray SecArr;
            for (const auto& S : Sections)
            {
                const double Ratio = H.FileSize > 0U ? static_cast<double>(S.Size) / static_cast<double>(H.FileSize) : 0.0;
                formats::JsonObject SecObj;
                SecObj.emplace("kind", formats::JsonValue{static_cast<std::int64_t>(static_cast<std::uint16_t>(S.Kind))});
                SecObj.emplace("name", formats::JsonValue{sectionNameOrRaw(S.Kind)});
                SecObj.emplace("records", formats::JsonValue{static_cast<std::int64_t>(S.RecordCount)});
                SecObj.emplace("size", formats::JsonValue{static_cast<std::int64_t>(S.Size)});
                SecObj.emplace("ratio", formats::JsonValue{Ratio});
                SecArr.push_back(formats::JsonValue{std::move(SecObj)});
            }
            Root.emplace("sections", formats::JsonValue{std::move(SecArr)});
            Root.emplace("overheadBytes", formats::JsonValue{static_cast<std::int64_t>(OverheadBytes)});

            formats::JsonArray DepArr;
            for (const auto& D : Deps)
            {
                formats::JsonObject DepObj;
                DepObj.emplace("package", formats::JsonValue{D.PackageName});
                DepObj.emplace("version", formats::JsonValue{D.PackageSemVer});
                DepObj.emplace("buildUuid", formats::JsonValue{core::toLowerHex(D.BuildUuid)});
                DepObj.emplace("direct", formats::JsonValue{D.IsDirect});
                DepArr.push_back(formats::JsonValue{std::move(DepObj)});
            }
            Root.emplace("dependencies", formats::JsonValue{std::move(DepArr)});

            formats::JsonArray ArtArr;
            for (const auto& A : Artifacts)
            {
                formats::JsonObject ArtObj;
                ArtObj.emplace("kind", formats::JsonValue{companionKindName(A.Kind)});
                ArtObj.emplace("path", formats::JsonValue{A.RelativePath});
                ArtObj.emplace("sha256", formats::JsonValue{core::toLowerHex(A.Sha256)});
                ArtObj.emplace("relocModel", formats::JsonValue{A.RelocModel});
                ArtArr.push_back(formats::JsonValue{std::move(ArtObj)});
            }
            Root.emplace("companionArtifacts", formats::JsonValue{std::move(ArtArr)});
            return formats::serializeJson(formats::JsonValue{std::move(Root)}, true) + "\n";
        }

        std::ostringstream Out;
        Out.imbue(std::locale::classic());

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
        auto InspRes = inkmeta::MetadataInspectionSession::open(Registry, TargetStore);
        if (!InspRes)
        {
            return std::unexpected(std::move(InspRes.error()));
        }
        sema::SemaSession& Session = InspRes->session();
        if (auto Startup = TargetStore.readStartupManifest(); !Startup)
        {
            return std::unexpected(std::move(Startup.error()));
        }
        if (auto Syms = TargetStore.readAllRuntimeSymbols(); !Syms)
        {
            return std::unexpected(std::move(Syms.error()));
        }
        if (auto GenSyms = TargetStore.readAllGeneratedLinkSymbols(); !GenSyms)
        {
            return std::unexpected(std::move(GenSyms.error()));
        }

        return detail::forEachPackageExportedDecl(Session, TargetStore, std::nullopt, true, [](sema::ModuleInterface&, hir::DefId, const sema::SemDeclHeader*) -> std::expected<void, inkmeta::MetaError>
                                                  {
                                                      return {};
                                                  });
    }

    std::expected<std::string, inkmeta::MetaError> InkMetaInspector::dumpStore(inkmeta::PackageStoreRegistry& Registry, inkmeta::PackageMetadataStore& TargetStore, const MetaDumpOptions& Options)
    {
        if (auto Wired = Registry.wireAndVerifyAllDependencies(); !Wired)
        {
            return std::unexpected(std::move(Wired.error()));
        }

        auto InspRes = inkmeta::MetadataInspectionSession::open(Registry, TargetStore);
        if (!InspRes)
        {
            return std::unexpected(std::move(InspRes.error()));
        }
        sema::SemaSession& Session = InspRes->session();

        const bool WantAll = !Options.OnlySection.has_value() && !Options.IncludeLayouts && !Options.IncludeVTables && !Options.IncludeInterfaceTables && !Options.IncludeStartupManifest && !Options.IncludeHirBodies && !Options.IncludeDependencies;
        const bool WantDecls = WantAll || (!Options.OnlySection.has_value() && (Options.IncludeLayouts || Options.IncludeVTables || Options.IncludeInterfaceTables || Options.IncludeHirBodies)) || (Options.OnlySection == inkmeta::MetaSectionKind::Decls) || (Options.OnlySection == inkmeta::MetaSectionKind::Templates);
        const bool WantLayouts = WantAll || Options.IncludeLayouts || (Options.OnlySection == inkmeta::MetaSectionKind::Layouts);
        const bool WantVTables = Options.IncludeVTables || (Options.OnlySection == inkmeta::MetaSectionKind::Layouts);
        const bool WantITables = Options.IncludeInterfaceTables || (Options.OnlySection == inkmeta::MetaSectionKind::Layouts);
        const bool WantStartup = WantAll || Options.IncludeStartupManifest || (Options.OnlySection == inkmeta::MetaSectionKind::Manifest);
        const bool WantHirBodies = Options.IncludeHirBodies || (Options.OnlySection == inkmeta::MetaSectionKind::Bodies);
        const bool WantDependencies = WantAll || Options.IncludeDependencies || (Options.OnlySection == inkmeta::MetaSectionKind::Dependencies);
        const bool WantSymbols = WantAll || (Options.OnlySection == inkmeta::MetaSectionKind::Symbols);
        const bool WantModules = (Options.OnlySection == inkmeta::MetaSectionKind::Modules);
        const bool WantManifest = (Options.OnlySection == inkmeta::MetaSectionKind::Manifest);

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

        auto WalkRes = detail::forEachPackageExportedDecl(Session, TargetStore, Options.FilterModulePath, false, [&](sema::ModuleInterface& Mod, hir::DefId Def, const sema::SemDeclHeader* Hdr) -> std::expected<void, inkmeta::MetaError>
                                                          {
                                                              if (Hdr == nullptr)
                                                              {
                                                                  return {};
                                                              }
                                                              const std::string DeclName = Hdr->Name != core::NAME_None ? std::string(core::NamePool::instance().text(Hdr->Name)) : "<anon>";
                                                              if (!matchesFilter(DeclName, Options.FilterSymbolPattern))
                                                              {
                                                                  return {};
                                                              }
                                                              if (Options.OnlySection == inkmeta::MetaSectionKind::Templates && !Hdr->IsTemplate)
                                                              {
                                                                  return {};
                                                              }
                                                              std::string KindStr = "decl";
                                                              std::string DetailStr;
                                                              if (Hdr->Kind == sema::SemDeclKind::Function)
                                                              {
                                                                  KindStr = "func";
                                                                  if (auto FnRes = Mod.loadFunctionDetail(Def); FnRes && *FnRes != nullptr)
                                                                  {
                                                                      DetailStr = formatFunctionSignatureOnly(Session, (*FnRes)->Signature.CanonicalSig);
                                                                  }
                                                                  if (WantHirBodies)
                                                                  {
                                                                      const sema::BodyLookupKey Key{Def, nullptr, 0U, hir::SynthLifecycleTag::None};
                                                                      if (auto BodyRes = Mod.loadEvaluatableBody(Key); BodyRes && *BodyRes != nullptr)
                                                                      {
                                                                          HirBlocks.push_back(HirTextPrinter::printFunctionBody(Session, **BodyRes));
                                                                      }
                                                                  }
                                                              }
                                                              else if (Hdr->Kind == sema::SemDeclKind::GlobalVar)
                                                              {
                                                                  KindStr = "var";
                                                                  if (auto VarRes = Mod.loadVarDetail(Def); VarRes && *VarRes != nullptr)
                                                                  {
                                                                      DetailStr = HirTextPrinter::formatType(Session, (*VarRes)->Type);
                                                                  }
                                                              }
                                                              else if (detail::isInspectableNominalKind(Hdr->Kind))
                                                              {
                                                                  KindStr = Hdr->Kind == sema::SemDeclKind::Struct ? "struct" : (Hdr->Kind == sema::SemDeclKind::Class ? "class" : (Hdr->Kind == sema::SemDeclKind::Union ? "union" : (Hdr->Kind == sema::SemDeclKind::Enum ? "enum" : "interface")));
                                                                  if (!Hdr->IsTemplate)
                                                                  {
                                                                      const hir::TypeId NomType = detail::internNominalForInspection(Session, Def, Hdr->Kind);
                                                                      if (WantLayouts)
                                                                      {
                                                                          if (auto LayoutRes = Mod.loadTypeLayout(NomType); LayoutRes && *LayoutRes != nullptr)
                                                                          {
                                                                              const auto* Layout = *LayoutRes;
                                                                              std::ostringstream L;
                                                                              L << Mod.canonicalPath() << "." << DeclName << ": size=" << Layout->ByteSize << " align=" << Layout->ByteAlign << " fields=" << Layout->Fields.size();
                                                                              for (const auto& F : Layout->Fields)
                                                                              {
                                                                                  L << " [" << (F.Name != core::NAME_None ? core::NamePool::instance().text(F.Name) : "_") << "@" << F.ByteOffset << ":" << F.ByteSize << "]";
                                                                              }
                                                                              LayoutLines.push_back(std::move(L).str());
                                                                          }
                                                                      }
                                                                      if (WantVTables && Hdr->Kind == sema::SemDeclKind::Class)
                                                                      {
                                                                          if (auto VtRes = Mod.loadClassVTable(NomType); VtRes && *VtRes != nullptr)
                                                                          {
                                                                              VTableLines.push_back(std::string(Mod.canonicalPath()) + "." + DeclName + ": vtable slots=" + std::to_string((*VtRes)->MethodSlots.size()));
                                                                          }
                                                                      }
                                                                      if (WantITables)
                                                                      {
                                                                          if (auto InfoRes = Mod.loadNominalTypeInfo(NomType); InfoRes && *InfoRes != nullptr)
                                                                          {
                                                                              for (const hir::TypeId Iface : (*InfoRes)->DirectParentInterfaces)
                                                                              {
                                                                                  if (auto ItRes = Mod.loadInterfaceTable(NomType, Iface); ItRes && *ItRes != nullptr)
                                                                                  {
                                                                                      ITableLines.push_back(std::string(Mod.canonicalPath()) + "." + DeclName + " -> " + HirTextPrinter::formatType(Session, Iface) + ": slots=" + std::to_string((*ItRes)->MethodImplSlots.size()));
                                                                                  }
                                                                              }
                                                                          }
                                                                      }
                                                                  }
                                                              }
                                                              Decls.push_back({std::string(Mod.canonicalPath()), DeclName, KindStr, DetailStr});
                                                              return {};
                                                          });
        if (!WalkRes)
        {
            return std::unexpected(std::move(WalkRes.error()));
        }

        std::vector<std::string> ModuleNames;
        for (std::size_t I = 0U; I < Session.moduleCount(); ++I)
        {
            if (const auto* Mod = Session.getModule(sema::ModuleId{static_cast<std::uint32_t>(I)}); Mod != nullptr && Mod->packageName() == TargetStore.packageName())
            {
                if (!Options.FilterModulePath.has_value() || Mod->canonicalPath() == *Options.FilterModulePath)
                {
                    ModuleNames.emplace_back(Mod->canonicalPath());
                }
            }
        }
        std::ranges::sort(ModuleNames);

        const auto FindSectionSummary = [&](inkmeta::MetaSectionKind Kind) -> std::optional<inkmeta::SectionEntry>
        {
            for (const auto& Sec : TargetStore.container().sections())
            {
                if (Sec.Kind == Kind)
                {
                    return Sec;
                }
            }
            return std::nullopt;
        };

        auto StartupRes = TargetStore.readStartupManifest();
        auto SymsRes = TargetStore.readAllRuntimeSymbols();

        if (Options.Format == OutputFormat::Json)
        {
            formats::JsonObject Root;
            Root.emplace("package", formats::JsonValue{std::string(TargetStore.packageName())});
            if (Options.OnlySection.has_value())
            {
                Root.emplace("section", formats::JsonValue{sectionNameOrRaw(*Options.OnlySection)});
                if (const auto Sec = FindSectionSummary(*Options.OnlySection); Sec.has_value())
                {
                    Root.emplace("sectionRecords", formats::JsonValue{static_cast<std::int64_t>(Sec->RecordCount)});
                    Root.emplace("sectionBytes", formats::JsonValue{static_cast<std::int64_t>(Sec->Size)});
                }
            }

            if (WantModules)
            {
                formats::JsonArray ModArr;
                for (const auto& M : ModuleNames)
                {
                    ModArr.push_back(formats::JsonValue{M});
                }
                Root.emplace("modules", formats::JsonValue{std::move(ModArr)});
            }

            if (WantDecls)
            {
                formats::JsonArray DeclArr;
                for (const auto& D : Decls)
                {
                    formats::JsonObject Obj;
                    Obj.emplace("module", formats::JsonValue{D.ModulePath});
                    Obj.emplace("kind", formats::JsonValue{D.Kind});
                    Obj.emplace("name", formats::JsonValue{D.Name});
                    Obj.emplace("detail", formats::JsonValue{D.Detail});
                    DeclArr.push_back(formats::JsonValue{std::move(Obj)});
                }
                Root.emplace("declarations", formats::JsonValue{std::move(DeclArr)});
            }

            if (WantLayouts)
            {
                formats::JsonArray LayoutArr;
                for (const auto& L : LayoutLines)
                {
                    LayoutArr.push_back(formats::JsonValue{L});
                }
                Root.emplace("layouts", formats::JsonValue{std::move(LayoutArr)});
            }

            if (WantVTables)
            {
                formats::JsonArray VTableArr;
                for (const auto& V : VTableLines)
                {
                    VTableArr.push_back(formats::JsonValue{V});
                }
                Root.emplace("vtables", formats::JsonValue{std::move(VTableArr)});
            }

            if (WantITables)
            {
                formats::JsonArray ITableArr;
                for (const auto& It : ITableLines)
                {
                    ITableArr.push_back(formats::JsonValue{It});
                }
                Root.emplace("interfaceTables", formats::JsonValue{std::move(ITableArr)});
            }

            if (WantStartup && StartupRes)
            {
                formats::JsonObject StartupObj;
                StartupObj.emplace("initHooks", formats::JsonValue{static_cast<std::int64_t>(StartupRes->InitHooks.size())});
                StartupObj.emplace("moduleDynamicInits", formats::JsonValue{static_cast<std::int64_t>(StartupRes->ModuleDynamicInits.size())});
                StartupObj.emplace("staticExits", formats::JsonValue{static_cast<std::int64_t>(StartupRes->StaticExits.size())});
                StartupObj.emplace("instanceStartups", formats::JsonValue{static_cast<std::int64_t>(StartupRes->InstanceStartups.size())});
                Root.emplace("startupManifest", formats::JsonValue{std::move(StartupObj)});
            }

            if (WantHirBodies)
            {
                formats::JsonArray HirArr;
                for (const auto& H : HirBlocks)
                {
                    HirArr.push_back(formats::JsonValue{H});
                }
                Root.emplace("hirBodies", formats::JsonValue{std::move(HirArr)});
            }

            if (WantDependencies)
            {
                formats::JsonArray DepArr;
                for (const auto& Dep : TargetStore.dependentPackages())
                {
                    formats::JsonObject DepObj;
                    DepObj.emplace("package", formats::JsonValue{Dep.PackageName});
                    DepObj.emplace("version", formats::JsonValue{Dep.PackageSemVer});
                    DepObj.emplace("buildUuid", formats::JsonValue{core::toLowerHex(Dep.BuildUuid)});
                    DepObj.emplace("direct", formats::JsonValue{Dep.IsDirect});
                    DepArr.push_back(formats::JsonValue{std::move(DepObj)});
                }
                Root.emplace("dependencies", formats::JsonValue{std::move(DepArr)});
            }

            if (WantSymbols)
            {
                formats::JsonArray SymArr;
                if (SymsRes)
                {
                    for (const auto& S : *SymsRes)
                    {
                        const std::string Disp = formatDisplaySymbol(S.MangledSymbolName, Options.DemangleSymbols);
                        if (!matchesFilter(Disp, Options.FilterSymbolPattern) && !matchesFilter(S.MangledSymbolName, Options.FilterSymbolPattern))
                        {
                            continue;
                        }
                        formats::JsonObject Obj;
                        Obj.emplace("mangled", formats::JsonValue{S.MangledSymbolName});
                        Obj.emplace("display", formats::JsonValue{Disp});
                        Obj.emplace("kind", formats::JsonValue{std::string(inkmeta::runtimeSymbolKindName(S.SymbolKind))});
                        Obj.emplace("ffi", formats::JsonValue{std::string(inkmeta::runtimeFfiDirectionName(S.FfiDirection))});
                        SymArr.push_back(formats::JsonValue{std::move(Obj)});
                    }
                }
                Root.emplace("symbols", formats::JsonValue{std::move(SymArr)});
            }
            return formats::serializeJson(formats::JsonValue{std::move(Root)}, true) + "\n";
        }

        std::ostringstream Out;

        Out << "Package: " << TargetStore.packageName() << " (" << TargetStore.manifest().PackageSemVer << ")\n";
        if (WantManifest)
        {
            Out << "Manifest: uuid=" << core::toLowerHex(TargetStore.buildUuid()) << " toolchain=" << TargetStore.manifest().ToolchainVer << " semantics=" << TargetStore.manifest().SemanticsVer << " artifacts=" << TargetStore.companionArtifacts().size() << "\n";
        }
        if (WantModules)
        {
            Out << "Modules (" << ModuleNames.size() << "):\n";
            for (const auto& M : ModuleNames)
            {
                Out << "  " << M << "\n";
            }
        }
        if (WantDecls)
        {
            Out << (Options.OnlySection == inkmeta::MetaSectionKind::Templates ? "Templates (" : "Declarations (") << Decls.size() << "):\n";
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
        if (WantLayouts && !LayoutLines.empty())
        {
            Out << "Layouts:\n";
            for (const auto& L : LayoutLines)
            {
                Out << "  " << L << "\n";
            }
        }
        if (WantVTables && !VTableLines.empty())
        {
            Out << "VTables:\n";
            for (const auto& V : VTableLines)
            {
                Out << "  " << V << "\n";
            }
        }
        if (WantITables && !ITableLines.empty())
        {
            Out << "InterfaceTables:\n";
            for (const auto& It : ITableLines)
            {
                Out << "  " << It << "\n";
            }
        }
        if (WantStartup && StartupRes)
        {
            Out << "Startup Manifest: init_hooks=" << StartupRes->InitHooks.size() << " dynamic_inits=" << StartupRes->ModuleDynamicInits.size() << " static_exits=" << StartupRes->StaticExits.size() << " instance_startups=" << StartupRes->InstanceStartups.size() << "\n";
        }
        if (WantHirBodies)
        {
            Out << "HIR Eval Bodies (" << HirBlocks.size() << "):\n";
            for (const auto& H : HirBlocks)
            {
                Out << H << "\n";
            }
        }
        if (WantDependencies)
        {
            Out << "Dependencies (" << TargetStore.dependentPackages().size() << "):\n";
            for (const auto& Dep : TargetStore.dependentPackages())
            {
                Out << "  " << Dep.PackageName << " " << Dep.PackageSemVer << " [" << core::toLowerHex(Dep.BuildUuid) << "] " << (Dep.IsDirect ? "direct" : "transitive") << "\n";
            }
        }
        if (SymsRes && WantSymbols)
        {
            Out << "Runtime Symbols:\n";
            for (const auto& S : *SymsRes)
            {
                const std::string Disp = formatDisplaySymbol(S.MangledSymbolName, Options.DemangleSymbols);
                if (!matchesFilter(Disp, Options.FilterSymbolPattern) && !matchesFilter(S.MangledSymbolName, Options.FilterSymbolPattern))
                {
                    continue;
                }
                Out << "  " << Disp << " (" << inkmeta::runtimeSymbolKindName(S.SymbolKind) << ", ffi=" << inkmeta::runtimeFfiDirectionName(S.FfiDirection) << ")\n";
            }
        }
        if (Options.OnlySection.has_value() && !WantManifest && !WantModules && !WantDecls && !WantLayouts && !WantHirBodies && !WantDependencies && !WantSymbols)
        {
            const auto Sec = FindSectionSummary(*Options.OnlySection);
            Out << "Section " << sectionNameOrRaw(*Options.OnlySection) << ": " << (Sec.has_value() ? std::to_string(Sec->RecordCount) + " records, " + std::to_string(Sec->Size) + " bytes" : "not present") << "\n";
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
            if (auto InspRes = inkmeta::MetadataInspectionSession::open(Reg, **Root); InspRes.has_value())
            {
                sema::SemaSession& Session = InspRes->session();
                for (const auto& Sym : *RuntimeSyms)
                {
                    if (Sym.FfiDirection != inkmeta::RuntimeFfiDirection::None || !Sym.SymbolTypeRef.isValid() || !Sym.MangledSymbolName.starts_with(core::symbol::Prefix))
                    {
                        continue;
                    }
                    const auto ParsedSym = demangle::SymbolDemangler::parse(Sym.MangledSymbolName, Lookup.get());
                    if (!ParsedSym.has_value() || ParsedSym->Formatted.empty())
                    {
                        continue;
                    }
                    // Verify decoded declaration identity matches the parsed mangled symbol before enriching signature.
                    auto ResolvedDef = (*Root)->resolveWireEntityRef(Session, Sym.Entity);
                    if (!ResolvedDef || !ResolvedDef->valid())
                    {
                        continue;
                    }
                    if (const auto* Mod = Session.getModule(sema::ModuleId{ResolvedDef->ModuleIndex}); Mod != nullptr)
                    {
                        if (!ParsedSym->CanonicalModulePath.empty() && ParsedSym->CanonicalModulePath != Mod->canonicalPath())
                        {
                            continue;
                        }
                    }
                    if (const auto* Hdr = Session.findLoadedDeclHeader(*ResolvedDef); Hdr != nullptr && Hdr->Name != core::NAME_None)
                    {
                        const std::string_view DeclText = core::NamePool::instance().text(Hdr->Name);
                        if (!DeclText.empty() && !ParsedSym->QualifiedName.empty() && !ParsedSym->QualifiedName.contains(DeclText))
                        {
                            continue;
                        }
                    }
                    if (Sym.InstanceRef.has_value() && Sym.InstanceRef->isValid())
                    {
                        if (auto InstRes = (*Root)->decodeOrGetMonomorphKey(Session, *Sym.InstanceRef); !InstRes || *InstRes == nullptr)
                        {
                            continue;
                        }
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
