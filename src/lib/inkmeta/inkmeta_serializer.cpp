#include "ink/inkmeta/inkmeta_serializer.h"

#include "ink/core/config/config_manager.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/sha256.h"
#include "ink/core/support/version.h"
#include "ink/hir/layout.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/comptime/sandbox_file_reader.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/module_graph.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/types/type_key_encoder.h"
#include "wire_codec.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace ink::inkmeta
{
    namespace
    {
        MetaError makeSerError(MetaErrorKind Kind, std::string_view Path, std::string Message)
        {
            MetaError Err;
            Err.Kind = Kind;
            Err.ArtifactPath = std::string(Path);
            Err.Message = std::move(Message);
            return Err;
        }

        std::optional<std::filesystem::path> toFsPath(std::string_view Text)
        {
            auto Parsed = core::pathFromUtf8(Text);
            return Parsed ? std::optional<std::filesystem::path>(std::move(*Parsed)) : std::nullopt;
        }

        std::string pathToUtf8(const std::filesystem::path& Path)
        {
            return core::pathToUtf8(Path).value_or("<invalid path>");
        }

        std::string relativeArtifactPath(std::string_view ManifestPath, std::string_view CodeArtifactPath)
        {
            if (CodeArtifactPath.empty())
            {
                return {};
            }
            const auto ManifestFs = toFsPath(ManifestPath);
            const auto CodeFs = toFsPath(CodeArtifactPath);
            if (!ManifestFs || !CodeFs)
            {
                return std::string(CodeArtifactPath);
            }
            const std::filesystem::path BaseDir = ManifestFs->has_parent_path() ? ManifestFs->parent_path() : std::filesystem::path(".");
            std::error_code Ec;
            const std::filesystem::path Rel = std::filesystem::relative(*CodeFs, BaseDir, Ec);
            if (!Ec && !Rel.empty())
            {
                std::string Out = pathToUtf8(Rel);
                std::replace(Out.begin(), Out.end(), '\\', '/');
                return Out;
            }
            std::string Out = pathToUtf8(CodeFs->filename());
            std::replace(Out.begin(), Out.end(), '\\', '/');
            return Out;
        }

        std::string_view nominalDeclKindName(sema::SemDeclKind Kind) noexcept
        {
            switch (Kind)
            {
            case sema::SemDeclKind::Struct:
                return "Struct";
            case sema::SemDeclKind::Class:
                return "Class";
            case sema::SemDeclKind::Union:
                return "Union";
            case sema::SemDeclKind::Enum:
                return "Enum";
            case sema::SemDeclKind::Interface:
                return "Interface";
            default:
                return "Struct";
            }
        }

        bool isSerializableDeclKind(sema::SemDeclKind Kind) noexcept
        {
            switch (Kind)
            {
            case sema::SemDeclKind::Module:
            case sema::SemDeclKind::LocalVar:
            case sema::SemDeclKind::Param:
            case sema::SemDeclKind::TemplateParam:
                return false;
            default:
                return true;
            }
        }

        void writeDiagnosticArg(RecordPayloadWriter& Out, const core::DiagnosticArgument& Arg)
        {
            Out.writeFramedString(core::diagnosticArgumentName(Arg.Name));
            if (const auto* B = std::get_if<bool>(&Arg.Value))
            {
                Out.writeU8(0U);
                Out.writeBool(*B);
            }
            else if (const auto* I = std::get_if<std::int64_t>(&Arg.Value))
            {
                Out.writeU8(1U);
                Out.writeSLEB128(*I);
            }
            else if (const auto* U = std::get_if<std::uint64_t>(&Arg.Value))
            {
                Out.writeU8(2U);
                Out.writeULEB128(*U);
            }
            else if (const auto* C = std::get_if<char32_t>(&Arg.Value))
            {
                Out.writeU8(3U);
                Out.writeULEB32(static_cast<std::uint32_t>(*C));
            }
            else if (const auto* S = std::get_if<std::string>(&Arg.Value))
            {
                Out.writeU8(4U);
                Out.writeFramedString(*S);
            }
            else
            {
                Out.writeU8(4U);
                Out.writeFramedString({});
            }
        }
    } // namespace

    struct InkMetaSerializer::Impl
    {
            sema::SemaSession& Session;
            const sema::SemaCompileOutput& CompileOutput;
            const sema::SymbolMangler& Mangler;
            sema::TypeKeyEncoder TypeKeys;
            InkMetaContainerWriter Writer;
            std::string PackageName;
            std::string ArtifactPath;
            std::array<std::uint8_t, 16> BuildUuid{};
            PackageStoreRegistry& Registry;
            std::optional<MetaError> FirstError;

            std::unordered_set<std::uint32_t> PackageModuleIndices;
            std::unordered_map<std::string, std::uint16_t> DepPackageOrdinals;
            std::vector<PackageMetadataStore*> DepPackageList;

            // Origin maps populated from Registry.visitSessionOrigins.
            std::unordered_map<std::uint32_t, std::pair<std::array<std::uint8_t, 16>, std::uint32_t>> ScopeMarkOrigin;
            std::unordered_map<std::uint32_t, std::pair<std::array<std::uint8_t, 16>, std::uint32_t>> ExpMarkOrigin;
            std::unordered_map<std::uint32_t, std::pair<std::array<std::uint8_t, 16>, LocalRef>> ImportedSlotOrigins;
            std::unordered_map<std::uint32_t, std::pair<std::array<std::uint8_t, 16>, LocalRef>> ImportedFragOrigins;
            std::unordered_map<std::uint32_t, std::pair<std::array<std::uint8_t, 16>, LocalRef>> ImportedAttrSlotOrigins;

            // Interning tables.
            std::unordered_map<std::string, LocalRef> Strings;
            std::unordered_map<std::string, LocalRef> Blobs;
            std::unordered_map<std::uint64_t, LocalRef> SourceFileRefs;
            std::unordered_map<std::uint32_t, LocalRef> HygieneRefs;
            std::unordered_map<std::uint32_t, LocalRef> ModuleHeaderRefs;
            std::unordered_map<std::uint64_t, LocalRef> LocalDeclRefs;
            std::unordered_map<std::uint32_t, LocalRef> TypeRefs;
            std::unordered_map<const hir::MonomorphKey*, LocalRef> InstanceRefs;
            std::unordered_map<std::uint32_t, LocalRef> ConstValRefs;
            std::unordered_map<std::uint32_t, LocalRef> ReadonlySlotRefs;
            std::unordered_map<std::uint32_t, LocalRef> AttrRecordSlotRefs;
            std::unordered_map<std::uint32_t, LocalRef> QuoteTemplateRefs;
            std::unordered_map<std::uint32_t, LocalRef> CodeFragmentRefs;
            std::unordered_map<std::uint32_t, std::vector<LocalRef>> FragmentSubRefs;
            std::unordered_map<std::uint32_t, LocalRef> StageViewRefs;
            std::unordered_map<std::uint32_t, LocalRef> LayoutRefs;
            std::unordered_map<std::uint32_t, LocalRef> NominalDetailRefs;
            std::unordered_map<std::uint32_t, LocalRef> ClassVTableRefs;
            std::unordered_map<std::uint64_t, LocalRef> InterfaceTableRefs;
            std::unordered_map<std::uint64_t, LocalRef> DeclRuntimeSymbolRefs;
            std::unordered_map<std::uint64_t, std::uint64_t> DeclContentVersions;

            std::unordered_map<std::uint32_t, std::vector<LocalRef>> StartupHooksByModule;
            std::unordered_map<std::uint32_t, LocalRef> DynamicInitByModule;
            std::vector<std::pair<hir::DefId, LocalRef>> ExtraReservedDecls;

            Impl(sema::SemaSession& Session, const sema::SemaCompileOutput& CompileOutput, const sema::SymbolMangler& Mangler, std::string_view PkgName, std::string_view ArtPath, std::span<const std::uint8_t, 16> Uuid, PackageStoreRegistry& Reg)
                : Session(Session),
                  CompileOutput(CompileOutput),
                  Mangler(Mangler),
                  TypeKeys(Session),
                  PackageName(PkgName),
                  ArtifactPath(ArtPath),
                  Registry(Reg)
            {
                std::memcpy(BuildUuid.data(), Uuid.data(), 16U);
                Registry.visitSessionOrigins(
                    [this](std::span<const std::uint8_t, 16> OrigUuid, MetaRecordKind Kind, LocalRef OrigRef, std::uint32_t SessionId)
                    {
                        std::array<std::uint8_t, 16> Arr{};
                        std::memcpy(Arr.data(), OrigUuid.data(), 16U);
                        if (Kind == MetaRecordKind::ComptimeReadonlySlot)
                        {
                            ImportedSlotOrigins.emplace(SessionId, std::make_pair(Arr, OrigRef));
                        }
                        else if (Kind == MetaRecordKind::ConstructedCodeFragment)
                        {
                            ImportedFragOrigins.emplace(SessionId, std::make_pair(Arr, OrigRef));
                        }
                        else if (Kind == MetaRecordKind::AttrRecordSlot)
                        {
                            ImportedAttrSlotOrigins.emplace(SessionId, std::make_pair(Arr, OrigRef));
                        }
                    },
                    [this](std::span<const std::uint8_t, 16> OrigUuid, bool IsExp, std::uint32_t OrigMark, std::uint32_t SessionMark)
                    {
                        std::array<std::uint8_t, 16> Arr{};
                        std::memcpy(Arr.data(), OrigUuid.data(), 16U);
                        if (IsExp)
                        {
                            ExpMarkOrigin.emplace(SessionMark, std::make_pair(Arr, OrigMark));
                        }
                        else
                        {
                            ScopeMarkOrigin.emplace(SessionMark, std::make_pair(Arr, OrigMark));
                        }
                    });
            }

            void noteError(MetaError Err)
            {
                if (!FirstError)
                {
                    if (Err.ArtifactPath.empty())
                    {
                        Err.ArtifactPath = ArtifactPath;
                    }
                    FirstError = std::move(Err);
                }
            }

            LocalRef addRecord(MetaRecordKind Kind, std::span<const std::uint8_t> Payload)
            {
                auto Res = Writer.appendRecord(sectionForRecordKind(Kind), Kind, Payload);
                if (!Res)
                {
                    noteError(std::move(Res.error()));
                    return LocalRef::null();
                }
                return *Res;
            }

            LocalRef addRecord(MetaSectionKind Section, MetaRecordKind Kind, std::span<const std::uint8_t> Payload)
            {
                if (Section != sectionForRecordKind(Kind))
                {
                    noteError(makeSerError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "record kind does not match target section"));
                    return LocalRef::null();
                }
                return addRecord(Kind, Payload);
            }

            LocalRef reserveRecord(MetaSectionKind Section, MetaRecordKind Kind)
            {
                if (Section != sectionForRecordKind(Kind))
                {
                    noteError(makeSerError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "reserved record kind does not match target section"));
                    return LocalRef::null();
                }
                auto Res = Writer.reserveRecordSlot(Section, Kind);
                if (!Res)
                {
                    noteError(std::move(Res.error()));
                    return LocalRef::null();
                }
                return *Res;
            }

            void fillRecord(LocalRef Slot, MetaRecordKind Kind, std::span<const std::uint8_t> Payload)
            {
                if (!Slot.isValid())
                {
                    return;
                }
                if (auto Res = Writer.fillReservedRecord(Slot, Kind, Payload); !Res)
                {
                    noteError(std::move(Res.error()));
                }
            }

            LocalRef internString(std::string_view Text)
            {
                const std::string Key(Text);
                if (const auto It = Strings.find(Key); It != Strings.end())
                {
                    return It->second;
                }
                RecordPayloadWriter P;
                P.writeFramedString(Text);
                const LocalRef Ref = addRecord(MetaRecordKind::Utf8String, P.bytes());
                Strings.emplace(Key, Ref);
                return Ref;
            }

            LocalRef internBlob(std::span<const std::uint8_t> Bytes)
            {
                const std::string Key(reinterpret_cast<const char*>(Bytes.data()), Bytes.size());
                if (const auto It = Blobs.find(Key); It != Blobs.end())
                {
                    return It->second;
                }
                auto Plan = planBlobStorage(Bytes.size(), ArtifactPath);
                if (!Plan)
                {
                    noteError(std::move(Plan.error()));
                    return LocalRef::null();
                }
                if (!Plan->IsChunked)
                {
                    RecordPayloadWriter P;
                    P.writeFramedBytes(Bytes);
                    const LocalRef Ref = addRecord(MetaRecordKind::RawByteBlob, P.bytes());
                    Blobs.emplace(Key, Ref);
                    return Ref;
                }
                std::vector<LocalRef> Chunks;
                Chunks.reserve(static_cast<std::size_t>(Plan->ChunkCount));
                std::size_t Offset = 0U;
                while (Offset < Bytes.size())
                {
                    const std::size_t Take = std::min<std::size_t>(static_cast<std::size_t>(MaxRawByteBlobSize), Bytes.size() - Offset);
                    RecordPayloadWriter ChunkP;
                    ChunkP.writeFramedBytes(Bytes.subspan(Offset, Take));
                    Chunks.push_back(addRecord(MetaRecordKind::RawByteBlob, ChunkP.bytes()));
                    Offset += Take;
                }
                RecordPayloadWriter RootP;
                RootP.writeULEB128(Bytes.size());
                RootP.writeULEB32(static_cast<std::uint32_t>(Chunks.size()));
                for (const LocalRef C : Chunks)
                {
                    RootP.writeLocalRef(C);
                }
                const LocalRef Ref = addRecord(MetaRecordKind::ChunkedByteBlob, RootP.bytes());
                Blobs.emplace(Key, Ref);
                return Ref;
            }

            LocalRef internSourceFile(core::SourceId Source)
            {
                if (!Source.valid())
                {
                    return LocalRef::null();
                }
                if (const auto It = SourceFileRefs.find(Source.value()); It != SourceFileRefs.end())
                {
                    return It->second;
                }
                const auto Buf = Session.context().sourceManager().findSource(Source);
                if (!Buf)
                {
                    return LocalRef::null();
                }
                std::string OrigPkg = PackageName;
                std::string RelName = Buf->name();
                std::replace(RelName.begin(), RelName.end(), '\\', '/');
                if (const std::size_t SlashPos = RelName.find('/'); SlashPos != std::string::npos)
                {
                    const std::string Prefix = RelName.substr(0U, SlashPos);
                    if (DepPackageOrdinals.contains(Prefix))
                    {
                        OrigPkg = Prefix;
                        RelName = RelName.substr(SlashPos + 1U);
                    }
                }
                RecordPayloadWriter P;
                P.writeLocalRef(internString(OrigPkg));
                P.writeLocalRef(internString(RelName));
                P.writeULEB128(Buf->byteLength());
                core::Sha256Digest Sha{};
                if (Buf->hasSourceText())
                {
                    const std::string& Text = Buf->text();
                    Sha = core::sha256(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()));
                }
                P.writeSha256(Sha);
                const auto& Starts = Buf->lineStarts();
                if (Starts.empty())
                {
                    P.writeULEB32(1U);
                    P.writeULEB128(0ULL);
                }
                else
                {
                    P.writeULEB32(static_cast<std::uint32_t>(Starts.size()));
                    for (const std::size_t Off : Starts)
                    {
                        P.writeULEB128(Off);
                    }
                }
                const LocalRef Ref = addRecord(MetaSectionKind::Origins, MetaRecordKind::SourceFileLineTable, P.bytes());
                SourceFileRefs.emplace(Source.value(), Ref);
                return Ref;
            }

            LocalRef internTokenOrigin(core::SourceId Source, core::SourceRange Span, std::uint32_t PrePruneOrdinal, sema::ModuleId OriginMod = {}, sema::ModuleId KwMod = {}, std::optional<sema::ExpansionPointKind> ExpKind = std::nullopt, std::uint32_t OutputOrd = 0U, sema::HygieneId Hyg = {}, LocalRef ParentOrigRef = LocalRef::null())
            {
                if (!Source.valid() && !Span.isValid() && PrePruneOrdinal == frontend::tokenizer::Token::InvalidPrePruneOrdinal && !ExpKind.has_value() && !Hyg.valid() && ParentOrigRef.isNull())
                {
                    return LocalRef::null();
                }
                std::uint16_t PkgOrd = 0U;
                const auto* ModIface = OriginMod.valid() ? Session.getModule(OriginMod) : nullptr;
                if (ModIface != nullptr)
                {
                    if (const auto OrdIt = DepPackageOrdinals.find(std::string(ModIface->packageName())); OrdIt != DepPackageOrdinals.end())
                    {
                        PkgOrd = OrdIt->second;
                    }
                }
                RecordPayloadWriter P;
                P.writeU16LE(PkgOrd);
                const auto* KwIface = KwMod.valid() ? Session.getModule(KwMod) : ModIface;
                P.writeLocalRef(ModIface ? internString(ModIface->canonicalPath()) : LocalRef::null());
                P.writeLocalRef(KwIface ? internString(KwIface->canonicalPath()) : LocalRef::null());
                P.writeLocalRef(internSourceFile(Source));
                P.writeULEB128(Span.isValid() ? static_cast<std::uint64_t>(Span.getBegin().getByteOffset()) : 0ULL);
                P.writeULEB128(Span.isValid() ? static_cast<std::uint64_t>(Span.getEnd().getByteOffset()) : 0ULL);
                const bool HasOrd = PrePruneOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal;
                P.writeBool(HasOrd);
                if (HasOrd)
                {
                    P.writeULEB32(PrePruneOrdinal);
                }
                P.writeBool(ExpKind.has_value());
                if (ExpKind.has_value())
                {
                    P.writeFramedString(wire::expansionPointKindName(*ExpKind));
                }
                P.writeULEB32(OutputOrd);
                P.writeLocalRef(internHygiene(Hyg));
                P.writeLocalRef(ParentOrigRef);
                return addRecord(MetaSectionKind::Origins, MetaRecordKind::TokenOrigin, P.bytes());
            }

            std::pair<std::array<std::uint8_t, 16>, std::uint32_t> originOfMark(bool IsExp, std::uint32_t SessionMark) const
            {
                if (IsExp)
                {
                    if (const auto It = ExpMarkOrigin.find(SessionMark); It != ExpMarkOrigin.end())
                    {
                        return It->second;
                    }
                }
                else
                {
                    if (const auto It = ScopeMarkOrigin.find(SessionMark); It != ScopeMarkOrigin.end())
                    {
                        return It->second;
                    }
                }
                return {BuildUuid, SessionMark};
            }

            LocalRef internHygiene(sema::HygieneId Id)
            {
                if (!Id.valid())
                {
                    return LocalRef::null();
                }
                if (const auto It = HygieneRefs.find(Id.Index); It != HygieneRefs.end())
                {
                    return It->second;
                }
                const auto Ident = Session.hygieneIdentity(Id);
                const auto* Mod = Session.getModule(Ident.OriginModule);
                RecordPayloadWriter P;
                P.writeLocalRef(internString(Mod ? Mod->canonicalPath() : std::string_view{}));
                P.writeBool(Ident.IsCallSite);
                P.writeBool(Ident.LastExpansionMark != 0U);
                if (Ident.LastExpansionMark != 0U)
                {
                    const auto [OrigUuid, OrigMark] = originOfMark(true, Ident.LastExpansionMark);
                    P.writeUuid(OrigUuid);
                    P.writeULEB32(OrigMark);
                }
                P.writeULEB32(static_cast<std::uint32_t>(Ident.Marks.size()));
                for (const auto& M : Ident.Marks)
                {
                    const auto [OrigUuid, OrigMark] = originOfMark(M.IsExpansionMark, M.MarkValue);
                    P.writeUuid(OrigUuid);
                    P.writeBool(M.IsExpansionMark);
                    P.writeULEB32(OrigMark);
                }
                const LocalRef Ref = addRecord(MetaSectionKind::Origins, MetaRecordKind::HygieneContext, P.bytes());
                HygieneRefs.emplace(Id.Index, Ref);
                return Ref;
            }

            WireEntityRef encodeEntityRef(hir::DefId Def)
            {
                WireEntityRef Out;
                if (!Def.valid())
                {
                    return Out;
                }
                if (const auto It = LocalDeclRefs.find(Def.packed()); It != LocalDeclRefs.end())
                {
                    Out.DepPackageOrdinal = 0U;
                    Out.LocalDeclRef = It->second;
                    return Out;
                }
                const auto* Mod = Session.getModule(sema::ModuleId{Def.ModuleIndex});
                if (Mod != nullptr)
                {
                    const std::string Pkg(Mod->packageName());
                    if (const auto OrdIt = DepPackageOrdinals.find(Pkg); OrdIt != DepPackageOrdinals.end())
                    {
                        const std::size_t DepIdx = static_cast<std::size_t>(OrdIt->second - 1U);
                        if (DepIdx < DepPackageList.size() && DepPackageList[DepIdx] != nullptr)
                        {
                            if (const auto Verbatim = DepPackageList[DepIdx]->findStableDeclKey(Def))
                            {
                                Out.DepPackageOrdinal = OrdIt->second;
                                Out.ModulePath = std::string(Mod->canonicalPath());
                                Out.StableDeclKey.assign(Verbatim->begin(), Verbatim->end());
                                return Out;
                            }
                        }
                        else
                        {
                            Out.DepPackageOrdinal = OrdIt->second;
                            Out.ModulePath = std::string(Mod->canonicalPath());
                            Out.StableDeclKey = TypeKeys.encodeStableDeclKey(Def);
                            return Out;
                        }
                    }
                }
                const LocalRef Slot = reserveRecord(MetaSectionKind::Decls, MetaRecordKind::DeclHeader);
                LocalDeclRefs.emplace(Def.packed(), Slot);
                ExtraReservedDecls.emplace_back(Def, Slot);
                Out.DepPackageOrdinal = 0U;
                Out.LocalDeclRef = Slot;
                return Out;
            }

            void writeEntityRef(RecordPayloadWriter& Out, const WireEntityRef& Entity)
            {
                wire::writeWireEntityRef(Out, Entity, [this](std::string_view S)
                                         {
                                             return internString(S);
                                         },
                                         [this](std::span<const std::uint8_t> B)
                                         {
                                             return internBlob(B);
                                         });
            }

            void writeEntityRef(RecordPayloadWriter& Out, hir::DefId Def)
            {
                writeEntityRef(Out, encodeEntityRef(Def));
            }

            wire::AstEncodeCallbacks makeAstEncodeCallbacks(sema::ModuleId ModId)
            {
                wire::AstEncodeCallbacks AstCb;
                AstCb.InternString = [this](std::string_view S)
                {
                    return internString(S);
                };
                AstCb.InternBlob = [this](std::span<const std::uint8_t> B)
                {
                    return internBlob(B);
                };
                AstCb.InternTokenOrigin = [this, ModId](core::SourceId Src, core::SourceRange Span, std::uint32_t Ord)
                {
                    return internTokenOrigin(Src, Span, Ord, ModId, ModId);
                };
                AstCb.ResolveSubstitution = [this](const frontend::ast::QuoteSubstitution& Sub) -> std::optional<wire::WireOriginQualifiedRef>
                {
                    return resolveQuoteSubstitutionRef(Sub);
                };
                return AstCb;
            }

            std::optional<wire::WireOriginQualifiedRef> resolveQuoteSubstitutionRef(const frontend::ast::QuoteSubstitution& Sub)
            {
                if (Sub.Owner == frontend::ast::QuoteSubstitution::InvalidOwner)
                {
                    return std::nullopt;
                }
                const auto FragId = Session.findFragmentByOwner(Sub.Owner);
                if (!FragId.valid())
                {
                    return std::nullopt;
                }
                const auto [OrigUuid, FragRef] = encodeCodeFragmentRef(FragId.Index);
                if (const auto SubIt = FragmentSubRefs.find(FragId.Index); SubIt != FragmentSubRefs.end() && Sub.Index < SubIt->second.size())
                {
                    return wire::WireOriginQualifiedRef{OrigUuid, SubIt->second[Sub.Index]};
                }
                // For imported fragments forwarded from a dependency package, inspect the origin store's ConstructedCodeFragment.Substitutions[Sub.Index].
                if (PackageMetadataStore* OrigStore = Registry.findPackageByBuildUuid(OrigUuid))
                {
                    if (auto FRec = OrigStore->container().readRecord(FragRef, MetaRecordKind::ConstructedCodeFragment))
                    {
                        std::string S1;
                        std::string S2;
                        LocalRef R1;
                        bool B1 = false;
                        LocalRef R2;
                        bool HasWrap = false;
                        if (FRec->readFramedString(S1) && FRec->readFramedString(S2) && FRec->readLocalRef(R1) && FRec->readBool(B1) && FRec->readLocalRef(R2) && FRec->readBool(HasWrap))
                        {
                            if (HasWrap)
                            {
                                (void)wire::readWireEntityRef(*FRec, OrigStore->container(), OrigStore->artifactPath(), FragRef.SectionKind, FragRef.RecordIndex);
                            }
                            bool HasIdx = false;
                            std::uint32_t WIdx = 0U;
                            LocalRef WName;
                            bool WFwd = false;
                            std::uint32_t SubCount = 0U;
                            if (FRec->readBool(HasIdx) && (!HasIdx || FRec->readULEB32(WIdx)) && FRec->readLocalRef(WName) && FRec->readBool(WFwd) && FRec->readULEB32(SubCount) && Sub.Index < SubCount)
                            {
                                LocalRef TargetSubRef;
                                for (std::uint32_t I = 0U; I <= Sub.Index; ++I)
                                {
                                    if (!FRec->readLocalRef(TargetSubRef))
                                    {
                                        return std::nullopt;
                                    }
                                }
                                return wire::WireOriginQualifiedRef{OrigUuid, TargetSubRef};
                            }
                        }
                    }
                }
                return std::nullopt;
            }

            wire::WireGenericArg encodeGenericArg(const hir::GenericArg& Arg)
            {
                wire::WireGenericArg Out;
                switch (Arg.kind())
                {
                case hir::GenericArgKind::Type:
                    Out.Tag = wire::WireGenericArg::Kind::SingleType;
                    Out.TypeRef = encodeType(Arg.typeArg());
                    break;
                case hir::GenericArgKind::Value:
                    Out.Tag = wire::WireGenericArg::Kind::SingleValue;
                    Out.TypeRef = encodeType(Arg.valueType());
                    Out.ValueRef = encodeConstVal(Arg.valueArg());
                    break;
                case hir::GenericArgKind::Pack:
                    Out.Tag = wire::WireGenericArg::Kind::ArgPack;
                    Out.PackItems.reserve(Arg.packElements().size());
                    for (const auto& Sub : Arg.packElements())
                    {
                        Out.PackItems.push_back(encodeGenericArg(Sub));
                    }
                    break;
                }
                return Out;
            }

            LocalRef encodeInstance(const hir::MonomorphKey* Inst)
            {
                if (Inst == nullptr)
                {
                    return LocalRef::null();
                }
                if (const auto It = InstanceRefs.find(Inst); It != InstanceRefs.end())
                {
                    return It->second;
                }
                const LocalRef Slot = reserveRecord(MetaSectionKind::Types, MetaRecordKind::InstanceTypeRef);
                InstanceRefs.emplace(Inst, Slot);

                RecordPayloadWriter P;
                P.writeLocalRef(encodeInstance(Inst->ParentInstance));
                writeEntityRef(P, Inst->TemplateDef);
                P.writeULEB32(static_cast<std::uint32_t>(Inst->CanonicalArgs.size()));
                for (const auto& Arg : Inst->CanonicalArgs)
                {
                    wire::writeGenericArgRecord(P, encodeGenericArg(Arg));
                }
                P.writeULEB32(static_cast<std::uint32_t>(Inst->ForwardModes.size()));
                for (const auto Mode : Inst->ForwardModes)
                {
                    P.writeU8(static_cast<std::uint8_t>(Mode));
                }
                // Cached instantiation artifacts (schema.md#arch-inkmeta-template).
                const auto* ExpandedCont = Session.findExpandedContainer(Inst->TemplateDef, Inst);
                P.writeBool(ExpandedCont != nullptr);
                if (ExpandedCont != nullptr)
                {
                    P.writeULEB32(static_cast<std::uint32_t>(ExpandedCont->OrderedDecls.size()));
                    for (const hir::DefId OutDef : ExpandedCont->OrderedDecls)
                    {
                        writeEntityRef(P, OutDef);
                    }
                }
                const auto NomInstType = Session.typeTable().findNominal(Inst->TemplateDef, Inst);
                const LocalRef CachedNomDet = LocalRef::null();
                const LocalRef CachedLay = NomInstType ? encodeLayout(*NomInstType) : LocalRef::null();
                const LocalRef CachedVT = NomInstType ? encodeClassVTable(*NomInstType) : LocalRef::null();
                P.writeLocalRef(CachedNomDet);
                P.writeLocalRef(CachedLay);
                P.writeLocalRef(CachedVT);
                std::vector<LocalRef> CachedITables;
                if (NomInstType)
                {
                    if (const auto* Hier = Session.findNominalHierarchy(*NomInstType))
                    {
                        for (const hir::TypeId Iface : Hier->AllInterfaces)
                        {
                            const LocalRef IR = encodeInterfaceTable(*NomInstType, Iface);
                            if (!IR.isNull())
                            {
                                CachedITables.push_back(IR);
                            }
                        }
                    }
                }
                P.writeULEB32(static_cast<std::uint32_t>(CachedITables.size()));
                for (const LocalRef IR : CachedITables)
                {
                    P.writeLocalRef(IR);
                }
                P.writeLocalRef(LocalRef::null());
                P.writeULEB32(0U);
                P.writeULEB32(0U);
                P.writeULEB32(0U);
                P.writeULEB32(0U);
                P.writeULEB32(0U);
                // CachedInstantiatedAttrRefs for this instance.
                std::vector<std::pair<hir::DefId, std::vector<LocalRef>>> InstAttrEntries;
                for (const auto& [DeclKey, AttrData] : Session.allInstantiatedAttrs())
                {
                    if (DeclKey.Instance == Inst && !AttrData.AppliedAttrs.empty())
                    {
                        std::vector<LocalRef> ARefs;
                        ARefs.reserve(AttrData.AppliedAttrs.size());
                        for (const auto& App : AttrData.AppliedAttrs)
                        {
                            ARefs.push_back(encodeAppliedAttr(App));
                        }
                        InstAttrEntries.emplace_back(DeclKey.Def, std::move(ARefs));
                    }
                }
                P.writeULEB32(static_cast<std::uint32_t>(InstAttrEntries.size()));
                for (const auto& [TargetDef, ARefs] : InstAttrEntries)
                {
                    writeEntityRef(P, TargetDef);
                    P.writeULEB32(static_cast<std::uint32_t>(ARefs.size()));
                    for (const LocalRef ARef : ARefs)
                    {
                        P.writeLocalRef(ARef);
                    }
                }
                P.writeLocalRef(LocalRef::null());
                fillRecord(Slot, MetaRecordKind::InstanceTypeRef, P.bytes());
                return Slot;
            }

            LocalRef encodeFuncSig(const hir::SemFuncSig& Sig)
            {
                RecordPayloadWriter P;
                P.writeFramedString(wire::abiKindWireName(Sig.Abi));
                P.writeFramedString(wire::funcTypeSpellingName(Sig.Spelling));
                P.writeBool(Sig.IsCVariadic);
                P.writeLocalRef(Sig.ReceiverType.valid() ? encodeType(Sig.ReceiverType) : LocalRef::null());
                P.writeULEB32(static_cast<std::uint32_t>(Sig.Params.size()));
                for (const auto& Param : Sig.Params)
                {
                    P.writeLocalRef(encodeType(Param.Type));
                }
                P.writeLocalRef(encodeType(Sig.ReturnType.valid() ? Sig.ReturnType : Session.typeTable().builtinVoid()));
                return addRecord(MetaSectionKind::Types, MetaRecordKind::CanonicalFuncSig, P.bytes());
            }

            LocalRef encodeLayout(hir::TypeId Type)
            {
                if (!Type.valid())
                {
                    return LocalRef::null();
                }
                if (const auto It = LayoutRefs.find(Type.Index); It != LayoutRefs.end())
                {
                    return It->second;
                }
                const auto* Layout = Session.findComputedLayout(Type);
                if (Layout == nullptr)
                {
                    return LocalRef::null();
                }
                if (Session.typeTable().get(Type).Kind == hir::SemTypeKind::Slice && Layout->Fields.size() != 2U)
                {
                    return LocalRef::null();
                }
                const LocalRef Slot = reserveRecord(MetaSectionKind::Layouts, MetaRecordKind::ConcreteTypeLayout);
                LayoutRefs.emplace(Type.Index, Slot);

                RecordPayloadWriter P;
                P.writeFramedString("Computed");
                P.writeULEB128(Layout->ByteSize);
                P.writeULEB128(Layout->ByteAlign);
                P.writeULEB128(Layout->RequiredAlign);
                P.writeBool(Layout->IsPacked);
                P.writeBool(Layout->IsReprC);
                P.writeLocalRef(Layout->EnumStorageType.valid() ? encodeType(Layout->EnumStorageType) : LocalRef::null());
                P.writeULEB32(static_cast<std::uint32_t>(Layout->Fields.size()));
                for (std::size_t I = 0U; I < Layout->Fields.size(); ++I)
                {
                    const auto& FL = Layout->Fields[I];
                    P.writeBool(FL.FieldDef.valid());
                    if (FL.FieldDef.valid())
                    {
                        writeEntityRef(P, FL.FieldDef);
                    }
                    P.writeLocalRef(FL.OwnerType.valid() ? encodeType(FL.OwnerType) : LocalRef::null());
                    P.writeLocalRef(FL.Name != core::NAME_None ? internString(core::NamePool::instance().text(FL.Name)) : LocalRef::null());
                    P.writeULEB32(static_cast<std::uint32_t>(I));
                    P.writeLocalRef(encodeType(FL.FieldType));
                    P.writeULEB128(FL.ByteOffset);
                    P.writeULEB128(FL.ByteSize);
                    P.writeULEB128(FL.EffectiveAlign);
                    P.writeBool(FL.IsConst);
                    P.writeBool(FL.IsRef);
                    P.writeBool(FL.IsMutableAttr);
                }
                fillRecord(Slot, MetaRecordKind::ConcreteTypeLayout, P.bytes());
                return Slot;
            }

            LocalRef encodeType(hir::TypeId Type)
            {
                if (!Type.valid())
                {
                    Type = Session.typeTable().builtinVoid();
                }
                if (const auto It = TypeRefs.find(Type.Index); It != TypeRefs.end())
                {
                    return It->second;
                }
                const LocalRef Slot = reserveRecord(MetaSectionKind::Types, MetaRecordKind::CanonicalType);
                TypeRefs.emplace(Type.Index, Slot);

                const auto& Entry = Session.typeTable().get(Type);
                RecordPayloadWriter P;
                P.writeFramedString(wire::semTypeKindName(Entry.Kind));
                const auto FlagNames = wire::typeFlagsNames(Entry.Flags);
                P.writeULEB32(static_cast<std::uint32_t>(FlagNames.size()));
                for (const auto FName : FlagNames)
                {
                    P.writeFramedString(FName);
                }
                P.writeULEB32(Entry.BitWidth);
                P.writeBool(Entry.IsConstQual);
                P.writeBool(Entry.IsComptimeLambda);
                P.writeFramedString(wire::codeSlotKindWireName(Entry.CodeKind));
                const bool HasElem = (Entry.Kind == hir::SemTypeKind::Pointer || Entry.Kind == hir::SemTypeKind::Reference || Entry.Kind == hir::SemTypeKind::Slice || Entry.Kind == hir::SemTypeKind::Array);
                P.writeLocalRef(HasElem ? encodeType(Entry.ElementType) : LocalRef::null());
                P.writeULEB128(Entry.ArrayCount);
                P.writeULEB32(static_cast<std::uint32_t>(Entry.TupleElements.size()));
                for (const hir::TypeId Elem : Entry.TupleElements)
                {
                    P.writeLocalRef(encodeType(Elem));
                }
                LocalRef SigRef = LocalRef::null();
                if ((Entry.Kind == hir::SemTypeKind::Function || Entry.Kind == hir::SemTypeKind::Closure) && Entry.FuncSig != nullptr)
                {
                    SigRef = encodeFuncSig(*Entry.FuncSig);
                }
                P.writeLocalRef(SigRef);
                const bool HasNom = (Entry.Kind == hir::SemTypeKind::Nominal || Entry.Kind == hir::SemTypeKind::NominalInstance || Entry.Kind == hir::SemTypeKind::Closure);
                P.writeBool(HasNom);
                if (HasNom)
                {
                    writeEntityRef(P, Entry.NominalDef);
                }
                P.writeLocalRef(encodeInstance(Entry.InstanceKey));

                LocalRef CapRef = LocalRef::null();
                if (Entry.Kind == hir::SemTypeKind::Closure && !Entry.ClosureCaptures.empty())
                {
                    RecordPayloadWriter CapP;
                    CapP.writeULEB32(static_cast<std::uint32_t>(Entry.ClosureCaptures.size()));
                    for (const auto& CF : Entry.ClosureCaptures)
                    {
                        CapP.writeLocalRef(internString(core::NamePool::instance().text(CF.Name)));
                        CapP.writeLocalRef(encodeType(CF.FieldType));
                        CapP.writeBool(CF.IsConst);
                        CapP.writeBool(CF.IsRef);
                        CapP.writeBool(CF.IsMutableAttr);
                    }
                    CapRef = addRecord(MetaSectionKind::Types, MetaRecordKind::ClosureCaptureDetail, CapP.bytes());
                }
                P.writeLocalRef(CapRef);
                P.writeLocalRef(encodeLayout(Type));
                fillRecord(Slot, MetaRecordKind::CanonicalType, P.bytes());
                return Slot;
            }

            std::pair<std::array<std::uint8_t, 16>, LocalRef> encodeReadonlySlotRef(std::uint32_t SessionSlotId)
            {
                if (const auto OrigIt = ImportedSlotOrigins.find(SessionSlotId); OrigIt != ImportedSlotOrigins.end())
                {
                    return OrigIt->second;
                }
                if (const auto It = ReadonlySlotRefs.find(SessionSlotId); It != ReadonlySlotRefs.end())
                {
                    return {BuildUuid, It->second};
                }
                const LocalRef Slot = reserveRecord(MetaSectionKind::Values, MetaRecordKind::ComptimeReadonlySlot);
                ReadonlySlotRefs.emplace(SessionSlotId, Slot);
                const auto& Data = Session.constValPool().getReadonlySlot(SessionSlotId);
                RecordPayloadWriter P;
                P.writeLocalRef(encodeType(Data.ElementType));
                P.writeULEB32(static_cast<std::uint32_t>(Data.Elements.size()));
                for (const auto& Elem : Data.Elements)
                {
                    const hir::ConstValId Id = Session.constValPool().intern(Elem);
                    P.writeLocalRef(encodeConstVal(Id));
                }
                fillRecord(Slot, MetaRecordKind::ComptimeReadonlySlot, P.bytes());
                return {BuildUuid, Slot};
            }

            std::pair<std::array<std::uint8_t, 16>, LocalRef> encodeAttrRecordSlotRef(std::uint32_t SessionSlotId)
            {
                if (const auto OrigIt = ImportedAttrSlotOrigins.find(SessionSlotId); OrigIt != ImportedAttrSlotOrigins.end())
                {
                    return OrigIt->second;
                }
                if (const auto It = AttrRecordSlotRefs.find(SessionSlotId); It != AttrRecordSlotRefs.end())
                {
                    return {BuildUuid, It->second};
                }
                const LocalRef Slot = reserveRecord(MetaSectionKind::Values, MetaRecordKind::AttrRecordSlot);
                AttrRecordSlotRefs.emplace(SessionSlotId, Slot);
                const auto& Val = Session.constValPool().getAttrRecordSlot(SessionSlotId);
                const hir::ConstValId ValId = Session.constValPool().intern(Val);
                RecordPayloadWriter P;
                P.writeLocalRef(encodeConstVal(ValId));
                fillRecord(Slot, MetaRecordKind::AttrRecordSlot, P.bytes());
                return {BuildUuid, Slot};
            }

            LocalRef encodeQuoteTemplate(std::uint32_t SessionTemplateId)
            {
                if (const auto It = QuoteTemplateRefs.find(SessionTemplateId); It != QuoteTemplateRefs.end())
                {
                    return It->second;
                }
                const auto* QRec = Session.findQuoteTemplate(SessionTemplateId);
                if (QRec == nullptr)
                {
                    return LocalRef::null();
                }
                const LocalRef Slot = reserveRecord(MetaSectionKind::Fragments, MetaRecordKind::QuoteTemplate);
                QuoteTemplateRefs.emplace(SessionTemplateId, Slot);

                const auto* Mod = Session.getModule(QRec->OriginModule);
                std::vector<LocalRef> InterpRefs;
                RecordPayloadWriter TokBuf;
                wire::QuoteTokenEncodeCallbacks QCb;
                QCb.InternString = [this](std::string_view S)
                {
                    return internString(S);
                };
                QCb.InternBlob = [this](std::span<const std::uint8_t> B)
                {
                    return internBlob(B);
                };
                QCb.InternTokenOrigin = [this, ModId = QRec->OriginModule](core::SourceId Src, core::SourceRange Span, std::uint32_t Ord)
                {
                    return internTokenOrigin(Src, Span, Ord, ModId, ModId);
                };
                QCb.ResolveSubstitution = [this](const frontend::ast::QuoteSubstitution& Sub)
                {
                    return resolveQuoteSubstitutionRef(Sub);
                };
                QCb.RegisterInterpolationExpr = [this, &InterpRefs, Src = QRec->Source, ModId = QRec->OriginModule](const frontend::ast::Expr* ExprNode) -> std::uint32_t
                {
                    const std::uint32_t Idx = static_cast<std::uint32_t>(InterpRefs.size());
                    InterpRefs.push_back(encodeStandaloneExpr(ExprNode, Src, ModId, 0ULL));
                    return Idx;
                };
                wire::writeQuoteTokenTree(TokBuf, QRec->Tokens, QRec->Source, QCb);

                RecordPayloadWriter P;
                P.writeLocalRef(internString(Mod ? Mod->canonicalPath() : std::string_view{}));
                P.writeBool(true);
                P.writeFramedString(wire::codeSlotKindWireName(QRec->SlotKind));
                P.writeLocalRef(LocalRef::null());
                P.writeLocalRef(internHygiene(QRec->DefinitionHygiene));
                P.writeULEB32(static_cast<std::uint32_t>(InterpRefs.size()));
                for (const LocalRef IRef : InterpRefs)
                {
                    P.writeLocalRef(IRef);
                }
                P.writeBytes(TokBuf.bytes());
                P.writeLocalRef(internTokenOrigin(QRec->Source, QRec->Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, QRec->OriginModule, QRec->OriginModule));
                fillRecord(Slot, MetaRecordKind::QuoteTemplate, P.bytes());
                return Slot;
            }

            std::pair<std::array<std::uint8_t, 16>, LocalRef> encodeCodeFragmentRef(std::uint32_t FragIndex)
            {
                if (const auto OrigIt = ImportedFragOrigins.find(FragIndex); OrigIt != ImportedFragOrigins.end())
                {
                    return OrigIt->second;
                }
                if (const auto It = CodeFragmentRefs.find(FragIndex); It != CodeFragmentRefs.end())
                {
                    return {BuildUuid, It->second};
                }
                const auto* Frag = Session.findCodeFragment(sema::CodeFragmentId{FragIndex});
                if (Frag == nullptr)
                {
                    return {BuildUuid, LocalRef::null()};
                }
                const LocalRef FragSlot = reserveRecord(MetaSectionKind::Fragments, MetaRecordKind::ConstructedCodeFragment);
                CodeFragmentRefs.emplace(FragIndex, FragSlot);

                // Pre-reserve FragmentSubstitution slots before encoding nested tokens or captures so self/outer Substitution refs point directly to @FragmentSubstitution.
                std::vector<LocalRef> SubSlots;
                SubSlots.reserve(Frag->Substitutions.size());
                for (std::size_t I = 0U; I < Frag->Substitutions.size(); ++I)
                {
                    SubSlots.push_back(reserveRecord(MetaSectionKind::Fragments, MetaRecordKind::FragmentSubstitution));
                }
                FragmentSubRefs[FragIndex] = SubSlots;

                for (std::size_t I = 0U; I < Frag->Substitutions.size(); ++I)
                {
                    const auto& Sub = Frag->Substitutions[I];
                    RecordPayloadWriter SP;
                    SP.writeLocalRef(FragSlot);
                    SP.writeULEB32(Sub.SlotIndex);
                    SP.writeBool(Sub.IsDynamicIdent);
                    SP.writeBool(Sub.IsPackSequence);
                    SP.writeLocalRef(Sub.PayloadType.valid() ? encodeType(Sub.PayloadType) : LocalRef::null());
                    // Encode Capture iteratively.
                    const sema::ComptimeValue* RootCap = Sub.CapturedPayload.valid() ? &Session.constValPool().get(Sub.CapturedPayload) : nullptr;
                    if (RootCap == nullptr)
                    {
                        SP.writeFramedString("Sequence");
                        SP.writeULEB32(0U);
                    }
                    else if (Sub.IsPackSequence && RootCap->Kind == sema::ComptimeValueKind::Aggregate)
                    {
                        struct CapWriteFrame
                        {
                                const sema::ComptimeValue* Val = nullptr;
                                std::size_t NextChild = 0U;
                                bool HeaderWritten = false;
                        };
                        std::vector<CapWriteFrame> CapStack;
                        CapStack.push_back({RootCap, 0U, false});
                        while (!CapStack.empty())
                        {
                            auto& Top = CapStack.back();
                            if (!Top.HeaderWritten)
                            {
                                Top.HeaderWritten = true;
                                if (Top.Val->Kind == sema::ComptimeValueKind::CodeFragment)
                                {
                                    const auto [CUuid, CRef] = encodeCodeFragmentRef(Top.Val->codeFragmentIndex());
                                    SP.writeFramedString("Code");
                                    SP.writeUuid(CUuid);
                                    SP.writeLocalRef(CRef);
                                    CapStack.pop_back();
                                    continue;
                                }
                                if (Top.Val == RootCap && Top.Val->Kind == sema::ComptimeValueKind::Aggregate)
                                {
                                    SP.writeFramedString("Sequence");
                                    SP.writeULEB32(static_cast<std::uint32_t>(Top.Val->Elements.size()));
                                }
                                else
                                {
                                    SP.writeFramedString("Value");
                                    SP.writeLocalRef(encodeConstVal(Session.constValPool().intern(*Top.Val)));
                                    CapStack.pop_back();
                                    continue;
                                }
                            }
                            if (Top.NextChild < Top.Val->Elements.size())
                            {
                                const sema::ComptimeValue* Child = &Top.Val->Elements[Top.NextChild++];
                                CapStack.push_back({Child, 0U, false});
                            }
                            else
                            {
                                CapStack.pop_back();
                            }
                        }
                    }
                    else if (RootCap->Kind == sema::ComptimeValueKind::CodeFragment)
                    {
                        const auto [CUuid, CRef] = encodeCodeFragmentRef(RootCap->codeFragmentIndex());
                        SP.writeFramedString("Code");
                        SP.writeUuid(CUuid);
                        SP.writeLocalRef(CRef);
                    }
                    else
                    {
                        SP.writeFramedString("Value");
                        SP.writeLocalRef(encodeConstVal(Sub.CapturedPayload));
                    }
                    fillRecord(SubSlots[I], MetaRecordKind::FragmentSubstitution, SP.bytes());
                }

                RecordPayloadWriter P;
                P.writeFramedString(wire::codeSlotKindWireName(Frag->SlotKind));
                P.writeFramedString(wire::specialFragmentKindName(Frag->SpecialKind));
                P.writeLocalRef(internHygiene(Frag->DefinitionHygiene));
                P.writeBool(Frag->IsWherePackExpansion);
                P.writeLocalRef(internTokenOrigin(Frag->WherePackSource, Frag->WherePackSpan, Frag->WherePackTokenOrdinal, Frag->OriginModule));
                P.writeBool(Frag->BoundWrapTargetDef.valid());
                if (Frag->BoundWrapTargetDef.valid())
                {
                    writeEntityRef(P, Frag->BoundWrapTargetDef);
                }
                const bool HasWrapParam = Frag->SpecialKind == sema::SpecialFragmentKind::WrapArgExpr || Frag->WrapParamName != core::NAME_None;
                P.writeBool(HasWrapParam);
                if (HasWrapParam)
                {
                    P.writeULEB32(Frag->WrapParamIndex);
                }
                P.writeLocalRef(Frag->WrapParamName != core::NAME_None ? internString(core::NamePool::instance().text(Frag->WrapParamName)) : LocalRef::null());
                P.writeBool(Frag->WrapParamIsForward);
                P.writeULEB32(static_cast<std::uint32_t>(SubSlots.size()));
                for (const LocalRef SRef : SubSlots)
                {
                    P.writeLocalRef(SRef);
                }
                wire::QuoteTokenEncodeCallbacks QCb;
                QCb.InternString = [this](std::string_view S)
                {
                    return internString(S);
                };
                QCb.InternBlob = [this](std::span<const std::uint8_t> B)
                {
                    return internBlob(B);
                };
                QCb.InternTokenOrigin = [this, ModId = Frag->OriginModule](core::SourceId Src, core::SourceRange Span, std::uint32_t Ord)
                {
                    return internTokenOrigin(Src, Span, Ord, ModId, ModId);
                };
                QCb.ResolveSubstitution = [this](const frontend::ast::QuoteSubstitution& Sub)
                {
                    return resolveQuoteSubstitutionRef(Sub);
                };
                wire::writeQuoteTokenTree(P, Frag->Tokens, Frag->Source, QCb);
                P.writeLocalRef(internTokenOrigin(Frag->Source, Frag->Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Frag->OriginModule, Frag->OriginModule));
                fillRecord(FragSlot, MetaRecordKind::ConstructedCodeFragment, P.bytes());
                return {BuildUuid, FragSlot};
            }

            LocalRef encodeStageView(std::uint32_t StageViewIdx)
            {
                if (const auto It = StageViewRefs.find(StageViewIdx); It != StageViewRefs.end())
                {
                    return It->second;
                }
                const auto* View = Session.findStageView(sema::StageViewId{StageViewIdx});
                if (View == nullptr)
                {
                    return LocalRef::null();
                }
                const LocalRef Slot = reserveRecord(MetaSectionKind::Values, MetaRecordKind::StageViewRecord);
                StageViewRefs.emplace(StageViewIdx, Slot);

                RecordPayloadWriter P;
                writeEntityRef(P, View->TargetDecl);
                P.writeLocalRef(encodeInstance(View->InstanceKey));
                P.writeBool(View->IsFrozen);
                auto WriteDefs = [&](std::span<const hir::DefId> Defs)
                {
                    P.writeULEB32(static_cast<std::uint32_t>(Defs.size()));
                    for (const hir::DefId D : Defs)
                    {
                        writeEntityRef(P, D);
                    }
                };
                WriteDefs(View->SnapshotFields);
                WriteDefs(View->SnapshotMethods);
                WriteDefs(View->SnapshotVariants);
                P.writeULEB32(static_cast<std::uint32_t>(View->SnapshotBases.size()));
                for (const auto& Base : View->SnapshotBases)
                {
                    P.writeLocalRef(LocalRef::null());
                    P.writeLocalRef(internHygiene(Base.Hygiene));
                }
                P.writeULEB32(static_cast<std::uint32_t>(View->SnapshotAttrs.size()));
                for (const auto& App : View->SnapshotAttrs)
                {
                    P.writeLocalRef(encodeAppliedAttr(App));
                }
                fillRecord(Slot, MetaRecordKind::StageViewRecord, P.bytes());
                return Slot;
            }

            LocalRef encodeConstVal(hir::ConstValId Id)
            {
                if (!Id.valid())
                {
                    return LocalRef::null();
                }
                if (const auto It = ConstValRefs.find(Id.Index); It != ConstValRefs.end())
                {
                    return It->second;
                }
                const auto& Val = Session.constValPool().get(Id);
                const LocalRef TypeRef = encodeType(Val.Type);

                auto WriteScalarBits = [&](std::uint32_t Bits, std::span<const std::uint8_t> Raw) -> LocalRef
                {
                    RecordPayloadWriter P;
                    P.writeLocalRef(TypeRef);
                    P.writeFramedString("Bits");
                    P.writeULEB32(Bits);
                    P.writeFramedBytes(Raw);
                    const LocalRef Ref = addRecord(MetaSectionKind::Values, MetaRecordKind::ConstScalarOrString, P.bytes());
                    ConstValRefs.emplace(Id.Index, Ref);
                    return Ref;
                };

                switch (Val.Kind)
                {
                case sema::ComptimeValueKind::Uninitialized:
                    {
                        RecordPayloadWriter P;
                        P.writeLocalRef(TypeRef);
                        P.writeFramedString("Uninitialized");
                        const LocalRef Ref = addRecord(MetaSectionKind::Values, MetaRecordKind::ConstScalarOrString, P.bytes());
                        ConstValRefs.emplace(Id.Index, Ref);
                        return Ref;
                    }
                case sema::ComptimeValueKind::Void:
                    {
                        const std::uint8_t Zero = 0U;
                        return WriteScalarBits(8U, {&Zero, 1U});
                    }
                case sema::ComptimeValueKind::Bool:
                    {
                        const std::uint8_t B = Val.boolValue() ? 1U : 0U;
                        return WriteScalarBits(1U, {&B, 1U});
                    }
                case sema::ComptimeValueKind::Char:
                    {
                        const std::uint32_t Cp = static_cast<std::uint32_t>(Val.charValue());
                        std::array<std::uint8_t, 4> Raw{};
                        std::memcpy(Raw.data(), &Cp, 4U);
                        return WriteScalarBits(32U, Raw);
                    }
                case sema::ComptimeValueKind::Float32:
                    {
                        const std::uint32_t Bits = Val.float32Bits();
                        std::array<std::uint8_t, 4> Raw{};
                        std::memcpy(Raw.data(), &Bits, 4U);
                        return WriteScalarBits(32U, Raw);
                    }
                case sema::ComptimeValueKind::Float64:
                    {
                        const std::uint64_t Bits = Val.float64Bits();
                        std::array<std::uint8_t, 8> Raw{};
                        std::memcpy(Raw.data(), &Bits, 8U);
                        return WriteScalarBits(64U, Raw);
                    }
                case sema::ComptimeValueKind::SignedInt:
                case sema::ComptimeValueKind::UnsignedInt:
                    {
                        const auto& IntVal = Val.intValue();
                        const auto& SemT = Session.typeTable().get(Val.Type);
                        const std::uint32_t TargetIntBits = hir::integerBitWidth(SemT, Session.target());
                        const std::uint32_t Bits = (SemT.Kind == hir::SemTypeKind::ComptimeInt || TargetIntBits == 0U) ? IntVal.bitWidth() : TargetIntBits;
                        const std::uint32_t ByteLen = (Bits + 7U) / 8U;
                        std::array<std::uint8_t, 32> Full{};
                        const auto Words = IntVal.words();
                        std::memcpy(Full.data(), Words.data(), 32U);
                        if ((Bits % 8U) != 0U && ByteLen > 0U)
                        {
                            const std::uint8_t Mask = static_cast<std::uint8_t>((1U << (Bits % 8U)) - 1U);
                            Full[ByteLen - 1U] &= Mask;
                        }
                        return WriteScalarBits(Bits, {Full.data(), ByteLen});
                    }
                case sema::ComptimeValueKind::String:
                case sema::ComptimeValueKind::UntypedFloatLiteral:
                    {
                        RecordPayloadWriter P;
                        P.writeLocalRef(TypeRef);
                        P.writeFramedString("String");
                        P.writeLocalRef(internString(Val.stringValue()));
                        const LocalRef Ref = addRecord(MetaSectionKind::Values, MetaRecordKind::ConstScalarOrString, P.bytes());
                        ConstValRefs.emplace(Id.Index, Ref);
                        return Ref;
                    }
                case sema::ComptimeValueKind::Aggregate:
                case sema::ComptimeValueKind::Union:
                    {
                        if (Val.PackedElements != nullptr && Val.Elements.empty() && Val.Kind == sema::ComptimeValueKind::Aggregate)
                        {
                            RecordPayloadWriter P;
                            P.writeLocalRef(TypeRef);
                            P.writeFramedString("Bytes");
                            P.writeLocalRef(internBlob(*Val.PackedElements));
                            const LocalRef Ref = addRecord(MetaSectionKind::Values, MetaRecordKind::ConstScalarOrString, P.bytes());
                            ConstValRefs.emplace(Id.Index, Ref);
                            return Ref;
                        }
                        const LocalRef Slot = reserveRecord(MetaSectionKind::Values, MetaRecordKind::ConstAggregateOrUnion);
                        ConstValRefs.emplace(Id.Index, Slot);
                        RecordPayloadWriter P;
                        P.writeLocalRef(TypeRef);
                        P.writeULEB32(static_cast<std::uint32_t>(Val.Elements.size()));
                        for (const auto& Elem : Val.Elements)
                        {
                            const hir::ConstValId EId = Session.constValPool().intern(Elem);
                            P.writeLocalRef(encodeConstVal(EId));
                        }
                        P.writeULEB32(Val.Kind == sema::ComptimeValueKind::Union ? Val.ActiveUnionFieldIndex : sema::ComptimeValue::InvalidIndex);
                        P.writeLocalRef(Val.DynamicClassType.valid() ? encodeType(Val.DynamicClassType) : LocalRef::null());
                        P.writeBool(Val.HiddenBoundMemberDef.valid());
                        if (Val.HiddenBoundMemberDef.valid())
                        {
                            writeEntityRef(P, Val.HiddenBoundMemberDef);
                            P.writeLocalRef(encodeInstance(Val.HiddenBoundMemberInstance));
                        }
                        P.writeLocalRef(Val.HiddenBoundOwnerType.valid() ? encodeType(Val.HiddenBoundOwnerType) : LocalRef::null());
                        const bool HasAttrSlot = Val.HiddenAttrRecordSlotId != sema::ComptimeValue::InvalidIndex;
                        P.writeBool(HasAttrSlot);
                        if (HasAttrSlot)
                        {
                            const auto [OrigUuid, SlotRef] = encodeAttrRecordSlotRef(Val.HiddenAttrRecordSlotId);
                            P.writeUuid(OrigUuid);
                            P.writeLocalRef(SlotRef);
                        }
                        P.writeLocalRef(Val.HiddenStageViewIndex.has_value() ? encodeStageView(*Val.HiddenStageViewIndex) : LocalRef::null());
                        fillRecord(Slot, MetaRecordKind::ConstAggregateOrUnion, P.bytes());
                        return Slot;
                    }
                case sema::ComptimeValueKind::MetaType:
                case sema::ComptimeValueKind::RuntimeTypeInfoVal:
                    {
                        RecordPayloadWriter P;
                        P.writeLocalRef(TypeRef);
                        P.writeFramedString(Val.Kind == sema::ComptimeValueKind::MetaType ? "Type" : "RuntimeTypeInfoVal");
                        P.writeLocalRef(encodeType(Val.metaTypeValue()));
                        const LocalRef Ref = addRecord(MetaSectionKind::Values, MetaRecordKind::ConstMetaHandle, P.bytes());
                        ConstValRefs.emplace(Id.Index, Ref);
                        return Ref;
                    }
                case sema::ComptimeValueKind::CodeFragment:
                    {
                        const auto [OrigUuid, FragRef] = encodeCodeFragmentRef(Val.codeFragmentIndex());
                        RecordPayloadWriter P;
                        P.writeLocalRef(TypeRef);
                        P.writeFramedString("Code");
                        P.writeUuid(OrigUuid);
                        P.writeLocalRef(FragRef);
                        const LocalRef Ref = addRecord(MetaSectionKind::Values, MetaRecordKind::ConstMetaHandle, P.bytes());
                        ConstValRefs.emplace(Id.Index, Ref);
                        return Ref;
                    }
                case sema::ComptimeValueKind::AttrInfoHandle:
                    {
                        const auto [OrigUuid, SlotRef] = encodeAttrRecordSlotRef(Val.HiddenAttrRecordSlotId);
                        RecordPayloadWriter P;
                        P.writeLocalRef(TypeRef);
                        P.writeFramedString("AttrInfoHandle");
                        P.writeUuid(OrigUuid);
                        P.writeLocalRef(SlotRef);
                        const LocalRef Ref = addRecord(MetaSectionKind::Values, MetaRecordKind::ConstMetaHandle, P.bytes());
                        ConstValRefs.emplace(Id.Index, Ref);
                        return Ref;
                    }
                case sema::ComptimeValueKind::FuncValue:
                    {
                        RecordPayloadWriter P;
                        P.writeLocalRef(TypeRef);
                        P.writeFramedString("FuncValue");
                        writeEntityRef(P, Val.PtrPayload.TargetSymbolDef);
                        P.writeLocalRef(encodeInstance(Val.PtrPayload.TargetInstance));
                        if (Val.InlineClosureEnv)
                        {
                            P.writeLocalRef(encodeType(Val.InlineClosureEnv->Type));
                            P.writeULEB32(static_cast<std::uint32_t>(Val.InlineClosureEnv->Elements.size()));
                            for (const auto& Cap : Val.InlineClosureEnv->Elements)
                            {
                                P.writeLocalRef(encodeConstVal(Session.constValPool().intern(Cap)));
                            }
                        }
                        else
                        {
                            P.writeLocalRef(LocalRef::null());
                            P.writeULEB32(0U);
                        }
                        const LocalRef Ref = addRecord(MetaSectionKind::Values, MetaRecordKind::ConstMetaHandle, P.bytes());
                        ConstValRefs.emplace(Id.Index, Ref);
                        return Ref;
                    }
                case sema::ComptimeValueKind::NullPtr:
                case sema::ComptimeValueKind::FuncSym:
                case sema::ComptimeValueKind::ClosureEntry:
                case sema::ComptimeValueKind::StaticGlobalAddr:
                case sema::ComptimeValueKind::StaticGlobalSlice:
                case sema::ComptimeValueKind::Pointer:
                case sema::ComptimeValueKind::SliceView:
                    {
                        sema::ConstPtrVal Ptr;
                        bool HasSliceLen = false;
                        std::uint64_t SliceLen = 0ULL;
                        if (Val.Kind == sema::ComptimeValueKind::NullPtr)
                        {
                            Ptr = sema::ConstPtrVal::makeNull();
                        }
                        else if (Val.Kind == sema::ComptimeValueKind::FuncSym)
                        {
                            Ptr.Origin = sema::PtrOriginKind::FunctionSym;
                            Ptr.TargetSymbolDef = Val.funcSymValue().FuncDef;
                            Ptr.TargetInstance = Val.funcSymValue().InstanceKey;
                        }
                        else if (Val.Kind == sema::ComptimeValueKind::ClosureEntry)
                        {
                            Ptr.Origin = sema::PtrOriginKind::FunctionSym;
                            Ptr.ClosureEntry = Val.closureEntryValue();
                        }
                        else if (Val.Kind == sema::ComptimeValueKind::StaticGlobalAddr)
                        {
                            Ptr.Origin = sema::PtrOriginKind::StaticGlobal;
                            Ptr.TargetSymbolDef = Val.globalAddrValue().GlobalDef;
                            Ptr.TargetInstance = Val.globalAddrValue().HostInstance;
                            Ptr.Position.ByteOffset = Val.globalAddrValue().ByteOffset;
                        }
                        else if (Val.Kind == sema::ComptimeValueKind::StaticGlobalSlice)
                        {
                            Ptr.Origin = sema::PtrOriginKind::StaticGlobal;
                            Ptr.TargetSymbolDef = Val.globalSliceValue().GlobalDef;
                            Ptr.TargetInstance = Val.globalSliceValue().HostInstance;
                            Ptr.Position.UsesLogicalSlot = true;
                            Ptr.Position.SlotIndex = Val.globalSliceValue().Offset;
                            HasSliceLen = true;
                            SliceLen = Val.globalSliceValue().Length;
                        }
                        else
                        {
                            Ptr = Val.PtrPayload;
                            HasSliceLen = (Val.Kind == sema::ComptimeValueKind::SliceView);
                            SliceLen = Val.SliceLen;
                        }

                        RecordPayloadWriter P;
                        P.writeLocalRef(TypeRef);
                        switch (Ptr.Origin)
                        {
                        case sema::PtrOriginKind::Null:
                        case sema::PtrOriginKind::ComptimeLocal:
                        case sema::PtrOriginKind::ComptimeHeap:
                            P.writeFramedString("Null");
                            break;
                        case sema::PtrOriginKind::StaticGlobal:
                            P.writeFramedString("StaticGlobal");
                            writeEntityRef(P, Ptr.TargetSymbolDef);
                            P.writeLocalRef(encodeInstance(Ptr.TargetInstance));
                            break;
                        case sema::PtrOriginKind::FunctionSym:
                            P.writeFramedString("FunctionSym");
                            if (Ptr.ClosureEntry)
                            {
                                P.writeFramedString("ClosureEntry");
                                P.writeLocalRef(encodeType(Ptr.ClosureEntry->ClosureType));
                                P.writeLocalRef(encodeType(Ptr.ClosureEntry->TargetFuncType));
                            }
                            else
                            {
                                P.writeFramedString("Declared");
                                writeEntityRef(P, Ptr.TargetSymbolDef);
                                P.writeLocalRef(encodeInstance(Ptr.TargetInstance));
                            }
                            break;
                        case sema::PtrOriginKind::ReadonlySequence:
                        case sema::PtrOriginKind::ComptimeReadonlyCopy:
                        case sema::PtrOriginKind::RetainedStringBytes:
                            {
                                const std::string_view Tag = (Ptr.Origin == sema::PtrOriginKind::ReadonlySequence) ? "ReadonlySequence" : (Ptr.Origin == sema::PtrOriginKind::RetainedStringBytes ? "RetainedStringBytes" : "ComptimeReadonlyCopy");
                                P.writeFramedString(Tag);
                                const auto [OrigUuid, SlotRef] = encodeReadonlySlotRef(Ptr.AllocOrBlobId);
                                P.writeUuid(OrigUuid);
                                P.writeLocalRef(SlotRef);
                                break;
                            }
                        case sema::PtrOriginKind::StaticReadonlyBytes:
                            P.writeFramedString("StaticReadonlyBytes");
                            P.writeLocalRef(internBlob(Session.constValPool().getReadonlyBytes(Ptr.AllocOrBlobId)));
                            break;
                        case sema::PtrOriginKind::AttrRecordSlot:
                            {
                                P.writeFramedString("AttrRecordSlot");
                                const auto [OrigUuid, SlotRef] = encodeAttrRecordSlotRef(Ptr.AllocOrBlobId);
                                P.writeUuid(OrigUuid);
                                P.writeLocalRef(SlotRef);
                                break;
                            }
                        }

                        P.writeLocalRef(Ptr.TargetInterfaceType.valid() ? encodeType(Ptr.TargetInterfaceType) : LocalRef::null());
                        P.writeLocalRef(Ptr.InterfaceImplType.valid() ? encodeType(Ptr.InterfaceImplType) : LocalRef::null());
                        P.writeBool(Ptr.IsReadonly);
                        P.writeBool(HasSliceLen);
                        if (HasSliceLen)
                        {
                            P.writeULEB128(SliceLen);
                        }
                        P.writeBool(Ptr.Position.UsesLogicalSlot);
                        P.writeULEB128(Ptr.Position.ByteOffset);
                        P.writeULEB128(Ptr.Position.SlotIndex);
                        P.writeULEB32(static_cast<std::uint32_t>(Ptr.Position.SubobjectPath.size()));
                        for (const std::uint64_t Step : Ptr.Position.SubobjectPath)
                        {
                            P.writeULEB128(Step);
                        }
                        P.writeULEB128(Ptr.Position.InnerByteOffset);
                        const LocalRef Ref = addRecord(MetaSectionKind::Values, MetaRecordKind::ConstSymbolicPtrOrSlice, P.bytes());
                        ConstValRefs.emplace(Id.Index, Ref);
                        return Ref;
                    }
                }
                return LocalRef::null();
            }

            wire::HirEncodeCallbacks makeHirEncodeCallbacks()
            {
                wire::HirEncodeCallbacks Cb;
                Cb.InternString = [this](std::string_view S)
                {
                    return internString(S);
                };
                Cb.InternBlob = [this](std::span<const std::uint8_t> B)
                {
                    return internBlob(B);
                };
                Cb.InternHirOrigin = [this](core::SourceId Source, core::SourceRange Span, hir::HirOriginId HOrig)
                {
                    std::uint32_t PrePrune = frontend::tokenizer::Token::InvalidPrePruneOrdinal;
                    sema::ModuleId OrigMod;
                    sema::ModuleId KwMod;
                    if (const auto* Found = Session.findHirOrigin(HOrig))
                    {
                        if (!Source.valid())
                        {
                            Source = Found->Source;
                        }
                        if (!Span.isValid())
                        {
                            Span = Found->Span;
                        }
                        PrePrune = Found->PrePruneTokenOrdinal;
                        OrigMod = Found->OriginModule;
                        KwMod = Found->KeywordOriginModule;
                    }
                    return internTokenOrigin(Source, Span, PrePrune, OrigMod, KwMod);
                };
                Cb.EncodeEntity = [this](hir::DefId Def)
                {
                    return encodeEntityRef(Def);
                };
                Cb.EncodeType = [this](hir::TypeId T)
                {
                    return encodeType(T);
                };
                Cb.EncodeInstance = [this](const hir::MonomorphKey* Inst)
                {
                    return encodeInstance(Inst);
                };
                Cb.EncodeConstVal = [this](hir::ConstValId Val)
                {
                    return encodeConstVal(Val);
                };
                Cb.EncodeQuoteTemplate = [this](std::uint32_t Id)
                {
                    return encodeQuoteTemplate(Id);
                };
                Cb.ModulePathOf = [this](std::uint32_t ModIdx) -> std::string
                {
                    const auto* Mod = Session.getModule(sema::ModuleId{ModIdx});
                    return Mod ? std::string(Mod->canonicalPath()) : std::string{};
                };
                return Cb;
            }

            std::expected<LocalRef, MetaError> encodeHirEvalBodyRecord(const hir::HirFuncBody& Body)
            {
                if (Body.CoroutinePlan != nullptr)
                {
                    return LocalRef::null();
                }
                RecordPayloadWriter P;
                auto Cb = makeHirEncodeCallbacks();
                if (auto Status = wire::encodeHirEvalBody(Body, P, Cb, false); !Status)
                {
                    return std::unexpected(std::move(Status.error()));
                }
                return addRecord(MetaSectionKind::Bodies, MetaRecordKind::CheckedHirEvalBody, P.bytes());
            }

            std::expected<LocalRef, MetaError> encodeTemplateSkeleton(const sema::TemplateSkeleton& Skel, const sema::SemDeclHeader& Header)
            {
                LocalRef AstBodyRef = LocalRef::null();
                wire::EncodedAstTable AstTable;
                if (Skel.AstDecl != nullptr)
                {
                    wire::AstEncodeCallbacks AstCb = makeAstEncodeCallbacks(Skel.OriginModule);

                    auto RootOrd = wire::encodeAstDecl(Skel.AstDecl, Header.Origin.Source, AstTable, AstCb);
                    if (!RootOrd)
                    {
                        return std::unexpected(std::move(RootOrd.error()));
                    }
                    const auto* Mod = Session.getModule(Skel.OriginModule);
                    RecordPayloadWriter BodyP;
                    BodyP.writeLocalRef(internString(Mod ? Mod->canonicalPath() : std::string_view{}));
                    BodyP.writeU64LE(Header.InheritedAllowLintMask);
                    BodyP.writeULEB32(1U);
                    BodyP.writeULEB32(*RootOrd);
                    BodyP.writeULEB32(static_cast<std::uint32_t>(AstTable.Nodes.size()));
                    for (const auto& N : AstTable.Nodes)
                    {
                        wire::writeWireNode(BodyP, N, AstCb.InternString, AstCb.InternBlob);
                    }
                    BodyP.writeLocalRef(internTokenOrigin(Header.Origin.Source, Header.Origin.Span, Header.Origin.KeywordTokenOrdinal, Skel.OriginModule, Header.Origin.KeywordOriginModule));
                    AstBodyRef = addRecord(MetaSectionKind::Bodies, MetaRecordKind::TemplateAstBody, BodyP.bytes());
                }

                // Emit standalone syntax roots for default arguments and value parameter types.
                std::vector<LocalRef> DefaultArgRefs;
                DefaultArgRefs.reserve(Skel.Params.size());
                std::vector<LocalRef> ValTypeSynRefs;
                ValTypeSynRefs.reserve(Skel.Params.size());
                for (const auto& Param : Skel.Params)
                {
                    ValTypeSynRefs.push_back(Param.ValueParamTypeAst != nullptr ? encodeStandaloneTypeNode(Param.ValueParamTypeAst, Header.Origin.Source, Skel.OriginModule, Header.InheritedAllowLintMask) : LocalRef::null());
                    DefaultArgRefs.push_back((Param.HasDefault && Param.DefaultArgAst != nullptr) ? encodeStandaloneExpr(Param.DefaultArgAst, Header.Origin.Source, Skel.OriginModule, Header.InheritedAllowLintMask) : LocalRef::null());
                }

                // Emit Phase1BindingTable when syntax roots or bindings exist.
                LocalRef BindTableRef = LocalRef::null();
                if (!Skel.Phase1Bindings.Entries.empty() || !Skel.Phase1Bindings.Roots.empty())
                {
                    std::unordered_map<std::uint32_t, LocalRef> RootIdToBodyRef;
                    std::vector<LocalRef> OrderedRootBodies;
                    std::unordered_set<LocalRef, LocalRefHash> SeenBodyRefs;
                    auto AddRootBody = [&](std::uint32_t RootIdx, LocalRef BodyRef)
                    {
                        if (!BodyRef.isValid())
                        {
                            return;
                        }
                        RootIdToBodyRef[RootIdx] = BodyRef;
                        if (SeenBodyRefs.insert(BodyRef).second)
                        {
                            OrderedRootBodies.push_back(BodyRef);
                        }
                    };
                    for (std::size_t RIdx = 0U; RIdx < Skel.Phase1Bindings.Roots.size(); ++RIdx)
                    {
                        const std::uint32_t RId = Skel.Phase1Bindings.Roots[RIdx].Id.Index;
                        LocalRef MappedBody = AstBodyRef;
                        for (std::size_t PIdx = 0U; PIdx < Skel.Params.size(); ++PIdx)
                        {
                            if (Skel.Params[PIdx].DefaultArgSyntaxRoot.valid() && Skel.Params[PIdx].DefaultArgSyntaxRoot.Index == RId && !DefaultArgRefs[PIdx].isNull())
                            {
                                MappedBody = DefaultArgRefs[PIdx];
                                break;
                            }
                        }
                        AddRootBody(RId, MappedBody);
                    }
                    if (!OrderedRootBodies.empty())
                    {
                        RecordPayloadWriter BP;
                        writeEntityRef(BP, Skel.TemplateDef);
                        BP.writeULEB32(static_cast<std::uint32_t>(OrderedRootBodies.size()));
                        for (const LocalRef R : OrderedRootBodies)
                        {
                            BP.writeLocalRef(R);
                        }
                        std::vector<const sema::Phase1Binding*> ValidEntries;
                        std::set<std::pair<LocalRef, std::uint32_t>> DedupKeys;
                        for (const auto& Entry : Skel.Phase1Bindings.Entries)
                        {
                            const auto RIt = RootIdToBodyRef.find(Entry.SyntaxRoot.Index);
                            if (RIt == RootIdToBodyRef.end() || !RIt->second.isValid())
                            {
                                continue;
                            }
                            if (Entry.Kind == sema::Phase1BindingKind::ResolvedEntity && !Entry.ResolvedDef.valid())
                            {
                                continue;
                            }
                            if (Entry.Kind == sema::Phase1BindingKind::DeferredLookup && Entry.DeferredName == core::NAME_None)
                            {
                                continue;
                            }
                            const std::pair<std::uint64_t, std::uint32_t> PackedKey{(static_cast<std::uint64_t>(static_cast<std::uint16_t>(RIt->second.SectionKind)) << 32U) | RIt->second.RecordIndex, Entry.AstNodeOrdinal};
                            (void)PackedKey;
                            bool Dup = false;
                            for (const auto* Prev : ValidEntries)
                            {
                                const auto PRIt = RootIdToBodyRef.find(Prev->SyntaxRoot.Index);
                                if (PRIt != RootIdToBodyRef.end() && PRIt->second == RIt->second && Prev->AstNodeOrdinal == Entry.AstNodeOrdinal)
                                {
                                    Dup = true;
                                    break;
                                }
                            }
                            if (!Dup)
                            {
                                ValidEntries.push_back(&Entry);
                            }
                        }
                        BP.writeULEB32(static_cast<std::uint32_t>(ValidEntries.size()));
                        for (const auto* Entry : ValidEntries)
                        {
                            const LocalRef BodyRef = RootIdToBodyRef.at(Entry->SyntaxRoot.Index);
                            BP.writeLocalRef(BodyRef);
                            BP.writeULEB32(Entry->AstNodeOrdinal);
                            switch (Entry->Kind)
                            {
                            case sema::Phase1BindingKind::ResolvedEntity:
                                BP.writeFramedString("ResolvedEntity");
                                writeEntityRef(BP, Entry->ResolvedDef);
                                break;
                            case sema::Phase1BindingKind::CandidateSet:
                                BP.writeFramedString("CandidateSet");
                                BP.writeULEB32(static_cast<std::uint32_t>(Entry->Candidates.size()));
                                for (const hir::DefId CandDef : Entry->Candidates)
                                {
                                    writeEntityRef(BP, CandDef);
                                }
                                break;
                            case sema::Phase1BindingKind::DeferredLookup:
                                BP.writeFramedString("DeferredLookup");
                                BP.writeLocalRef(internString(core::NamePool::instance().text(Entry->DeferredName)));
                                BP.writeLocalRef(internHygiene(Entry->RefHygiene));
                                BP.writeLocalRef(LocalRef::null());
                                BP.writeULEB32(Entry->UseOrder);
                                BP.writeLocalRef(LocalRef::null());
                                break;
                            }
                        }
                        BindTableRef = addRecord(MetaSectionKind::Templates, MetaRecordKind::Phase1BindingTable, BP.bytes());
                    }
                }

                // Emit TemplateShape and PendingExpansion records for template containers.
                LocalRef ShapeRef = LocalRef::null();
                if (const auto* Cont = Session.findExpandedContainer(Skel.TemplateDef, nullptr))
                {
                    std::vector<LocalRef> PendingRefs;
                    if (!AstBodyRef.isNull())
                    {
                        for (const auto& Pending : Cont->DeferredPendingDecls)
                        {
                            if (Pending.Syntax == nullptr)
                            {
                                continue;
                            }
                            const auto OrdIt = AstTable.PointerToOrdinal.find(Pending.Syntax);
                            if (OrdIt == AstTable.PointerToOrdinal.end())
                            {
                                continue;
                            }
                            RecordPayloadWriter PP;
                            PP.writeLocalRef(AstBodyRef);
                            PP.writeULEB32(OrdIt->second);
                            PP.writeULEB32(static_cast<std::uint32_t>(Pending.BeforeStaticIndex));
                            PP.writeLocalRef(LocalRef::null());
                            PendingRefs.push_back(addRecord(MetaSectionKind::Templates, MetaRecordKind::PendingExpansion, PP.bytes()));
                        }
                    }
                    RecordPayloadWriter SP;
                    SP.writeULEB32(static_cast<std::uint32_t>(Cont->OrderedDecls.size()));
                    for (const hir::DefId MDef : Cont->OrderedDecls)
                    {
                        writeEntityRef(SP, MDef);
                    }
                    SP.writeULEB32(0U);
                    SP.writeULEB32(0U);
                    SP.writeULEB32(static_cast<std::uint32_t>(PendingRefs.size()));
                    for (const LocalRef PRef : PendingRefs)
                    {
                        SP.writeLocalRef(PRef);
                    }
                    ShapeRef = addRecord(MetaSectionKind::Templates, MetaRecordKind::TemplateShape, SP.bytes());
                }

                RecordPayloadWriter P;
                writeEntityRef(P, Skel.TemplateDef);
                P.writeLocalRef(LocalRef::null());
                P.writeULEB32(static_cast<std::uint32_t>(Skel.Params.size()));
                for (std::size_t I = 0U; I < Skel.Params.size(); ++I)
                {
                    const auto& Param = Skel.Params[I];
                    P.writeLocalRef(internString(core::NamePool::instance().text(Param.Name)));
                    P.writeBool(Param.IsTypeParam);
                    P.writeBool(Param.IsPack);
                    P.writeLocalRef(Param.ResolvedValueParamType.valid() ? encodeType(Param.ResolvedValueParamType) : LocalRef::null());
                    P.writeLocalRef(ValTypeSynRefs[I]);
                    P.writeLocalRef(internTokenOrigin(Header.Origin.Source, Param.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Skel.OriginModule));
                }
                P.writeULEB32(static_cast<std::uint32_t>(DefaultArgRefs.size()));
                for (const LocalRef DRef : DefaultArgRefs)
                {
                    P.writeLocalRef(DRef);
                }
                if (Skel.WhereAst != nullptr && !Skel.WhereAst->Items.empty())
                {
                    P.writeULEB32(static_cast<std::uint32_t>(Skel.WhereAst->Items.size()));
                    for (const auto& WItem : Skel.WhereAst->Items)
                    {
                        P.writeLocalRef(encodeStandaloneExpr(WItem.Predicate, Header.Origin.Source, Skel.OriginModule, Header.InheritedAllowLintMask));
                        P.writeBool(WItem.PackExpansion.has_value());
                        LocalRef PackOrigRef = LocalRef::null();
                        if (WItem.PackExpansion.has_value())
                        {
                            const core::SourceId PSrc = WItem.PackExpansion->Source.valid() ? WItem.PackExpansion->Source : Header.Origin.Source;
                            const core::SourceRange PSp = WItem.PackExpansion->Span.isValid() ? WItem.PackExpansion->Span : WItem.Span;
                            PackOrigRef = internTokenOrigin(PSrc, PSp, WItem.PackExpansion->PrePruneOrdinal, Skel.OriginModule, Skel.OriginModule);
                        }
                        P.writeLocalRef(PackOrigRef);
                    }
                }
                else
                {
                    P.writeULEB32(0U);
                }
                P.writeLocalRef(LocalRef::null());
                P.writeLocalRef(BindTableRef);
                P.writeULEB32(static_cast<std::uint32_t>(Skel.VisibleExtensionsAtDef.size()));
                for (const hir::DefId ExtDef : Skel.VisibleExtensionsAtDef)
                {
                    writeEntityRef(P, ExtDef);
                }
                P.writeULEB32(static_cast<std::uint32_t>(Skel.KnownDeductibleMembers.size()));
                for (const hir::DefId MDef : Skel.KnownDeductibleMembers)
                {
                    writeEntityRef(P, MDef);
                }
                P.writeULEB32(0U);
                P.writeULEB32(0U);
                P.writeLocalRef(ShapeRef);
                P.writeLocalRef(AstBodyRef);
                return addRecord(MetaSectionKind::Templates, MetaRecordKind::TemplateHeaderRecord, P.bytes());
            }

            LocalRef encodeStandaloneTypeNode(const frontend::ast::TypeNode* TypeNodePtr, core::SourceId Source, sema::ModuleId ModId, std::uint64_t InheritedLintMask)
            {
                if (TypeNodePtr == nullptr)
                {
                    return LocalRef::null();
                }
                wire::EncodedAstTable Table;
                wire::AstEncodeCallbacks AstCb = makeAstEncodeCallbacks(ModId);
                auto RootOrd = wire::encodeAstType(TypeNodePtr, Source, Table, AstCb);
                if (!RootOrd)
                {
                    noteError(std::move(RootOrd.error()));
                    return LocalRef::null();
                }
                const auto* Mod = Session.getModule(ModId);
                RecordPayloadWriter P;
                P.writeLocalRef(internString(Mod ? Mod->canonicalPath() : std::string_view{}));
                P.writeU64LE(InheritedLintMask);
                P.writeFramedString("TypeNode");
                P.writeULEB32(*RootOrd);
                P.writeULEB32(static_cast<std::uint32_t>(Table.Nodes.size()));
                for (const auto& N : Table.Nodes)
                {
                    wire::writeWireNode(P, N, AstCb.InternString, AstCb.InternBlob);
                }
                P.writeLocalRef(internTokenOrigin(Source, TypeNodePtr->getSourceRange(), frontend::tokenizer::Token::InvalidPrePruneOrdinal, ModId, ModId));
                return addRecord(MetaSectionKind::Bodies, MetaRecordKind::StandaloneSyntaxExpr, P.bytes());
            }

            LocalRef encodeStandaloneAttrItem(const frontend::ast::AttrItem* Item, core::SourceId Source, sema::ModuleId ModId, std::uint64_t InheritedLintMask)
            {
                if (Item == nullptr)
                {
                    return LocalRef::null();
                }
                wire::EncodedAstTable Table;
                wire::AstEncodeCallbacks AstCb = makeAstEncodeCallbacks(ModId);
                auto RootOrd = wire::encodeAstAttrItem(*Item, Source, Table, AstCb);
                if (!RootOrd)
                {
                    noteError(std::move(RootOrd.error()));
                    return LocalRef::null();
                }
                const auto* Mod = Session.getModule(ModId);
                RecordPayloadWriter P;
                P.writeLocalRef(internString(Mod ? Mod->canonicalPath() : std::string_view{}));
                P.writeU64LE(InheritedLintMask);
                P.writeFramedString("AttrItem");
                P.writeULEB32(*RootOrd);
                P.writeULEB32(static_cast<std::uint32_t>(Table.Nodes.size()));
                for (const auto& N : Table.Nodes)
                {
                    wire::writeWireNode(P, N, AstCb.InternString, AstCb.InternBlob);
                }
                P.writeLocalRef(internTokenOrigin(Source, Item->Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, ModId, ModId));
                return addRecord(MetaSectionKind::Bodies, MetaRecordKind::StandaloneSyntaxExpr, P.bytes());
            }

            LocalRef encodeStandaloneExpr(const frontend::ast::Expr* ExprNode, core::SourceId Source, sema::ModuleId ModId, std::uint64_t InheritedLintMask)
            {
                if (ExprNode == nullptr)
                {
                    return LocalRef::null();
                }
                wire::EncodedAstTable Table;
                wire::AstEncodeCallbacks AstCb = makeAstEncodeCallbacks(ModId);
                auto RootOrd = wire::encodeAstExpr(ExprNode, Source, Table, AstCb);
                if (!RootOrd)
                {
                    noteError(std::move(RootOrd.error()));
                    return LocalRef::null();
                }
                const auto* Mod = Session.getModule(ModId);
                RecordPayloadWriter P;
                P.writeLocalRef(internString(Mod ? Mod->canonicalPath() : std::string_view{}));
                P.writeU64LE(InheritedLintMask);
                P.writeFramedString("Expr");
                P.writeULEB32(*RootOrd);
                P.writeULEB32(static_cast<std::uint32_t>(Table.Nodes.size()));
                for (const auto& N : Table.Nodes)
                {
                    wire::writeWireNode(P, N, AstCb.InternString, AstCb.InternBlob);
                }
                P.writeLocalRef(internTokenOrigin(Source, ExprNode->getSourceRange(), frontend::tokenizer::Token::InvalidPrePruneOrdinal, ModId, ModId));
                return addRecord(MetaSectionKind::Bodies, MetaRecordKind::StandaloneSyntaxExpr, P.bytes());
            }

            LocalRef encodeClassVTable(hir::TypeId ClassType)
            {
                if (!ClassType.valid())
                {
                    return LocalRef::null();
                }
                if (const auto It = ClassVTableRefs.find(ClassType.Index); It != ClassVTableRefs.end())
                {
                    return It->second;
                }
                const auto* VT = Session.layoutTable().findClassVTable(ClassType);
                if (VT == nullptr)
                {
                    return LocalRef::null();
                }
                const LocalRef Slot = reserveRecord(MetaSectionKind::Layouts, MetaRecordKind::ClassVTable);
                ClassVTableRefs.emplace(ClassType.Index, Slot);

                RecordPayloadWriter P;
                P.writeLocalRef(encodeType(ClassType));
                auto WriteMethods = [&](std::span<const hir::ResolvedMethodRef> Methods)
                {
                    P.writeULEB32(static_cast<std::uint32_t>(Methods.size()));
                    for (const auto& M : Methods)
                    {
                        writeEntityRef(P, M.MethodDef);
                        P.writeLocalRef(encodeInstance(M.InstanceKey));
                    }
                };
                WriteMethods(VT->VirtualIntroDecls);
                WriteMethods(VT->MethodSlots);
                P.writeULEB32(static_cast<std::uint32_t>(VT->ImplementedInterfaces.size()));
                for (const hir::TypeId Iface : VT->ImplementedInterfaces)
                {
                    P.writeLocalRef(encodeType(Iface));
                }
                fillRecord(Slot, MetaRecordKind::ClassVTable, P.bytes());
                return Slot;
            }

            LocalRef encodeInterfaceTable(hir::TypeId ImplType, hir::TypeId InterfaceType)
            {
                if (!ImplType.valid() || !InterfaceType.valid())
                {
                    return LocalRef::null();
                }
                const std::uint64_t Key = (static_cast<std::uint64_t>(ImplType.Index) << 32U) | static_cast<std::uint64_t>(InterfaceType.Index);
                if (const auto It = InterfaceTableRefs.find(Key); It != InterfaceTableRefs.end())
                {
                    return It->second;
                }
                const auto* IT = Session.layoutTable().findInterfaceTable(ImplType, InterfaceType);
                if (IT == nullptr)
                {
                    return LocalRef::null();
                }
                const LocalRef Slot = reserveRecord(MetaSectionKind::Layouts, MetaRecordKind::StaticInterfaceTable);
                InterfaceTableRefs.emplace(Key, Slot);

                RecordPayloadWriter P;
                P.writeLocalRef(encodeType(ImplType));
                P.writeLocalRef(encodeType(InterfaceType));
                P.writeULEB32(static_cast<std::uint32_t>(IT->DirectParentInterfaces.size()));
                for (const hir::TypeId Parent : IT->DirectParentInterfaces)
                {
                    P.writeLocalRef(encodeType(Parent));
                }
                P.writeULEB32(static_cast<std::uint32_t>(IT->MethodImplSlots.size()));
                for (const auto& Entry : IT->MethodImplSlots)
                {
                    writeEntityRef(P, Entry.ImplMethod.MethodDef);
                    P.writeLocalRef(encodeInstance(Entry.ImplMethod.InstanceKey));
                    P.writeBool(Entry.IsAdoptedDefault);
                    P.writeLocalRef(Entry.DefaultOriginInterface.valid() ? encodeType(Entry.DefaultOriginInterface) : LocalRef::null());
                }
                fillRecord(Slot, MetaRecordKind::StaticInterfaceTable, P.bytes());
                return Slot;
            }

            LocalRef encodeSignatureDetail(const sema::SemDeclHeader& Header, const sema::SemFunctionDetail& Detail)
            {
                std::vector<LocalRef> ParamRefs;
                ParamRefs.reserve(Detail.Signature.Params.size());
                for (const auto& Param : Detail.Signature.Params)
                {
                    RecordPayloadWriter PP;
                    PP.writeLocalRef(Param.Name != core::NAME_None ? internString(core::NamePool::instance().text(Param.Name)) : LocalRef::null());
                    PP.writeBool(Param.IsAnonymous);
                    PP.writeBool(Param.IsForward);
                    PP.writeBool(Param.IsPack);
                    PP.writeLocalRef(Param.Type.valid() ? encodeType(Param.Type) : LocalRef::null());
                    PP.writeLocalRef(Param.TypeSyntax != nullptr ? encodeStandaloneTypeNode(Param.TypeSyntax, Header.Origin.Source, sema::ModuleId{Header.Def.ModuleIndex}, Header.InheritedAllowLintMask) : LocalRef::null());
                    PP.writeLocalRef(Param.DefaultAst != nullptr ? encodeStandaloneExpr(Param.DefaultAst, Header.Origin.Source, sema::ModuleId{Header.Def.ModuleIndex}, Header.InheritedAllowLintMask) : LocalRef::null());
                    PP.writeLocalRef(LocalRef::null());
                    PP.writeLocalRef(LocalRef::null());
                    PP.writeLocalRef(internTokenOrigin(Header.Origin.Source, Param.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, sema::ModuleId{Header.Def.ModuleIndex}));
                    ParamRefs.push_back(addRecord(MetaSectionKind::Decls, MetaRecordKind::ParamDetail, PP.bytes()));
                }

                RecordPayloadWriter SigP;
                std::string_view RecvMode = "None";
                if (Detail.Signature.HasReceiver)
                {
                    RecvMode = Detail.Signature.ReceiverIsByValue ? "ByValue" : (Detail.Signature.ReceiverIsMutRef ? "MutRef" : "ConstRef");
                }
                SigP.writeFramedString(RecvMode);
                SigP.writeLocalRef(Detail.Signature.CanonicalSig.ReceiverType.valid() ? encodeType(Detail.Signature.CanonicalSig.ReceiverType) : LocalRef::null());
                SigP.writeULEB32(static_cast<std::uint32_t>(ParamRefs.size()));
                for (const LocalRef PRef : ParamRefs)
                {
                    SigP.writeLocalRef(PRef);
                }
                SigP.writeBool(false);
                SigP.writeLocalRef(Detail.Signature.CanonicalSig.ReturnType.valid() ? encodeType(Detail.Signature.CanonicalSig.ReturnType) : LocalRef::null());
                SigP.writeLocalRef(LocalRef::null());
                SigP.writeFramedString(wire::abiKindWireName(Detail.Signature.CanonicalSig.Abi));
                SigP.writeFramedString(wire::funcTypeSpellingName(Detail.Signature.CanonicalSig.Spelling));
                SigP.writeBool(Detail.Signature.CanonicalSig.IsCVariadic);
                SigP.writeLocalRef(encodeFuncSig(Detail.Signature.CanonicalSig));
                return addRecord(MetaSectionKind::Decls, MetaRecordKind::SignatureDetail, SigP.bytes());
            }

            std::expected<LocalRef, MetaError> encodeFunctionDetail(const sema::SemDeclHeader& Header, const sema::SemFunctionDetail& Detail, LocalRef EvalBodyRef)
            {
                const LocalRef SigRef = encodeSignatureDetail(Header, Detail);

                RecordPayloadWriter FP;
                FP.writeLocalRef(SigRef);
                FP.writeLocalRef(Detail.ExplicitInterfaceType.valid() ? encodeType(Detail.ExplicitInterfaceType) : LocalRef::null());
                FP.writeLocalRef(LocalRef::null());
                FP.writeBool(Detail.HasBody);
                FP.writeBool(Detail.IsVirtual);
                FP.writeBool(Detail.IsOverride);
                FP.writeBool(Detail.IsFinal);
                FP.writeBool(Detail.IsAbstract);
                FP.writeBool(Detail.IsComptimeOnly);
                FP.writeBool(Detail.IsNoReturn);
                FP.writeBool(Detail.Signature.CanonicalSig.Abi != hir::AbiKind::Ink);
                FP.writeULEB32(Detail.WrapLayerDepth);
                FP.writeFramedString(wire::synthLifecycleTagWireName(Detail.SynthTag));
                FP.writeLocalRef(EvalBodyRef);
                FP.writeBool(Detail.WrapOriginalImplDef.valid());
                if (Detail.WrapOriginalImplDef.valid())
                {
                    writeEntityRef(FP, Detail.WrapOriginalImplDef);
                }
                FP.writeULEB32(0U);
                return addRecord(MetaSectionKind::Decls, MetaRecordKind::FunctionDetail, FP.bytes());
            }

            LocalRef encodeVarDetail(const sema::SemDeclHeader& Header, const sema::SemVarDetail& Detail, const hir::HirGlobalVar* GlobalInfo)
            {
                RecordPayloadWriter P;
                P.writeLocalRef(Detail.Type.valid() ? encodeType(Detail.Type) : LocalRef::null());
                P.writeLocalRef(LocalRef::null());
                const bool HasOrd = Detail.DirectFieldOrdinal != hir::HirGlobalVar::InvalidFieldOrdinal;
                P.writeBool(HasOrd);
                if (HasOrd)
                {
                    P.writeULEB32(Detail.DirectFieldOrdinal);
                }
                P.writeULEB128(Detail.ExplicitAlign);
                P.writeBool(Detail.Mutability == frontend::ast::MutabilityKind::Const);
                P.writeBool(Detail.Mutability == frontend::ast::MutabilityKind::Var);
                P.writeBool(Detail.IsMutableAttr);
                P.writeBool(Header.IsStatic);
                P.writeBool(Header.IsComptime);
                P.writeBool(GlobalInfo != nullptr && GlobalInfo->HasInteriorMutability);
                const bool IsGlobalOrStatic = (Header.Kind != sema::SemDeclKind::Field && GlobalInfo != nullptr);
                P.writeBool(IsGlobalOrStatic);
                if (IsGlobalOrStatic)
                {
                    P.writeFramedString(wire::globalInitKindName(GlobalInfo->InitKind));
                }
                P.writeBool(IsGlobalOrStatic);
                if (IsGlobalOrStatic)
                {
                    P.writeBool(GlobalInfo->NeedsExitDestructor);
                }
                P.writeLocalRef(Detail.DefaultExprAst != nullptr ? encodeStandaloneExpr(Detail.DefaultExprAst, Header.Origin.Source, sema::ModuleId{Header.Def.ModuleIndex}, Header.InheritedAllowLintMask) : LocalRef::null());
                P.writeLocalRef(LocalRef::null());
                P.writeLocalRef(LocalRef::null());
                const auto MatInit = Session.findMaterializedGlobalInit(Header.Def, nullptr);
                const auto CtVal = Session.findComptimeConstVal(Header.Def, nullptr);
                P.writeLocalRef(MatInit && MatInit->valid() ? encodeConstVal(*MatInit) : LocalRef::null());
                P.writeLocalRef(CtVal && CtVal->valid() ? encodeConstVal(*CtVal) : LocalRef::null());
                LocalRef DynBodyRef = LocalRef::null();
                if (GlobalInfo != nullptr && GlobalInfo->DynamicInitBody != nullptr && GlobalInfo->DynamicInitBody->CoroutinePlan == nullptr)
                {
                    if (auto EncDyn = encodeHirEvalBodyRecord(*GlobalInfo->DynamicInitBody))
                    {
                        DynBodyRef = *EncDyn;
                    }
                    else
                    {
                        noteError(std::move(EncDyn.error()));
                    }
                }
                P.writeLocalRef(DynBodyRef);
                return addRecord(MetaSectionKind::Decls, MetaRecordKind::VarDetail, P.bytes());
            }

            LocalRef encodeNominalDetail(const sema::SemDeclHeader& Header)
            {
                hir::TypeId NomType;
                if (const auto StrDef = Session.wellKnownItems().tryGet(sema::WellKnownItemKind::StringType); StrDef && *StrDef == Header.Def)
                {
                    NomType = Session.typeTable().builtinString();
                }
                else
                {
                    NomType = Session.typeTable().findNominal(Header.Def).value_or(hir::TypeId{});
                }
                if (!NomType.valid())
                {
                    return LocalRef::null();
                }
                if (const auto It = NominalDetailRefs.find(NomType.Index); It != NominalDetailRefs.end())
                {
                    return It->second;
                }
                const auto* Info = Session.layoutTable().findNominalInfo(NomType);
                if (Info == nullptr)
                {
                    return LocalRef::null();
                }
                const LocalRef Slot = reserveRecord(MetaSectionKind::Types, MetaRecordKind::NominalTypeDetail);
                NominalDetailRefs.emplace(NomType.Index, Slot);
                // Ensure CanonicalType (with TypeFlags and ConcreteTypeLayout) is always emitted for nominal types.
                (void)encodeType(NomType);

                RecordPayloadWriter P;
                P.writeFramedString(nominalDeclKindName(Header.Kind));
                P.writeLocalRef(LocalRef::null());
                P.writeLocalRef(Info->DirectBaseType.valid() ? encodeType(Info->DirectBaseType) : LocalRef::null());
                P.writeULEB32(static_cast<std::uint32_t>(Info->DirectParentInterfaces.size()));
                for (const hir::TypeId Iface : Info->DirectParentInterfaces)
                {
                    P.writeLocalRef(encodeType(Iface));
                }
                const auto* Hier = Session.findNominalHierarchy(NomType);
                P.writeULEB32(Hier ? static_cast<std::uint32_t>(Hier->AllInterfaces.size()) : 0U);
                if (Hier)
                {
                    for (const hir::TypeId Iface : Hier->AllInterfaces)
                    {
                        P.writeLocalRef(encodeType(Iface));
                    }
                }
                P.writeLocalRef(Info->EnumTagType.valid() ? encodeType(Info->EnumTagType) : LocalRef::null());
                P.writeULEB32(Info->DirectFieldStartIndex);
                P.writeULEB32(static_cast<std::uint32_t>(Info->Fields.size()));
                for (const auto& FM : Info->Fields)
                {
                    writeEntityRef(P, FM.FieldDef);
                    P.writeLocalRef(encodeType(FM.OwnerType));
                    P.writeLocalRef(internString(core::NamePool::instance().text(FM.Name)));
                    P.writeLocalRef(encodeType(FM.FieldType));
                    P.writeULEB128(FM.ExplicitAlign);
                    P.writeBool(FM.IsConst);
                    P.writeBool(FM.IsRef);
                    P.writeBool(FM.IsMutableAttr);
                }
                P.writeULEB32(static_cast<std::uint32_t>(Info->EnumVariants.size()));
                for (const auto& Var : Info->EnumVariants)
                {
                    writeEntityRef(P, Var.VariantDef);
                    P.writeLocalRef(Var.Name != core::NAME_None ? internString(core::NamePool::instance().text(Var.Name)) : LocalRef::null());
                    P.writeBool(Var.IsSigned);
                    P.writeULEB128(Var.DiscriminantBits);
                }
                auto WriteOptMethod = [&](const hir::ResolvedMethodRef& M)
                {
                    P.writeBool(M.valid());
                    if (M.valid())
                    {
                        writeEntityRef(P, M.MethodDef);
                        P.writeLocalRef(encodeInstance(M.InstanceKey));
                    }
                };
                P.writeULEB32(static_cast<std::uint32_t>(Info->CompleteInitHookChain.size()));
                for (const auto& Hook : Info->CompleteInitHookChain)
                {
                    writeEntityRef(P, Hook.MethodDef);
                    P.writeLocalRef(encodeInstance(Hook.InstanceKey));
                }
                WriteOptMethod(Info->CopyCtor);
                WriteOptMethod(Info->CopyAssign);
                WriteOptMethod(Info->MoveAssign);
                WriteOptMethod(Info->LayerDeinit);
                WriteOptMethod(Info->DropInPlace);
                std::uint8_t LifecycleMask = 0U;
                if (Info->HasUserConstructor)
                {
                    LifecycleMask |= (1U << 0U);
                }
                if (Info->HasUserCopyCtor)
                {
                    LifecycleMask |= (1U << 1U);
                }
                if (Info->HasUserCopyAssign)
                {
                    LifecycleMask |= (1U << 2U);
                }
                if (Info->HasUserMoveAssign)
                {
                    LifecycleMask |= (1U << 3U);
                }
                if (Info->HasUserDeinit)
                {
                    LifecycleMask |= (1U << 4U);
                }
                if (Info->HasSynthesizedCopyCtor)
                {
                    LifecycleMask |= (1U << 5U);
                }
                if (Info->HasSynthesizedCopyAssign)
                {
                    LifecycleMask |= (1U << 6U);
                }
                if (Info->HasSynthesizedMoveAssign)
                {
                    LifecycleMask |= (1U << 7U);
                }
                P.writeU8(LifecycleMask);
                P.writeLocalRef(encodeClassVTable(NomType));
                std::vector<LocalRef> ITables;
                if (Hier != nullptr)
                {
                    for (const hir::TypeId Iface : Hier->AllInterfaces)
                    {
                        const LocalRef IRef = encodeInterfaceTable(NomType, Iface);
                        if (!IRef.isNull())
                        {
                            ITables.push_back(IRef);
                        }
                    }
                }
                P.writeULEB32(static_cast<std::uint32_t>(ITables.size()));
                for (const LocalRef IRef : ITables)
                {
                    P.writeLocalRef(IRef);
                }
                fillRecord(Slot, MetaRecordKind::NominalTypeDetail, P.bytes());
                return Slot;
            }

            LocalRef encodeAttributeDef(const sema::AttributeDef& Def)
            {
                RecordPayloadWriter P;
                writeEntityRef(P, Def.AttrDefId);
                P.writeFramedString(wire::builtinAttrKindName(Def.BuiltinKind));
                for (std::size_t I = 0U; I < 3U; ++I)
                {
                    P.writeU64LE(Def.TargetMaskByScope[I]);
                }
                P.writeBool(Def.IsRepeatable);
                P.writeBool(Def.RawIdentifierArgs);
                P.writeFramedString(wire::attrRetentionKindName(Def.Retention));
                P.writeLocalRef(LocalRef::null());
                P.writeBool(Def.CompanionRecordStructDef.valid());
                if (Def.CompanionRecordStructDef.valid())
                {
                    writeEntityRef(P, Def.CompanionRecordStructDef);
                }
                P.writeLocalRef(Def.MetaRecordType.valid() ? encodeType(Def.MetaRecordType) : LocalRef::null());
                return addRecord(MetaSectionKind::Attributes, MetaRecordKind::AttributeDefRecord, P.bytes());
            }

            LocalRef encodeDecoratorDef(const sema::DecoratorDef& Def, LocalRef TemplateRef, LocalRef SigRef, LocalRef EvalBodyRef)
            {
                RecordPayloadWriter P;
                writeEntityRef(P, Def.DecoratorDefId);
                P.writeFramedString(wire::decoratorRoleKindName(Def.Role));
                P.writeBool(Def.IsTemplate);
                for (std::size_t I = 0U; I < 3U; ++I)
                {
                    P.writeU64LE(Def.TargetMaskByScope[I]);
                }
                P.writeLocalRef(TemplateRef);
                P.writeLocalRef(Def.FirstParamType.valid() ? encodeType(Def.FirstParamType) : LocalRef::null());
                P.writeLocalRef(Def.ReturnType.valid() ? encodeType(Def.ReturnType) : LocalRef::null());
                P.writeLocalRef(SigRef);
                P.writeLocalRef(EvalBodyRef);
                P.writeULEB32(0U);
                return addRecord(MetaSectionKind::Attributes, MetaRecordKind::DecoratorDefRecord, P.bytes());
            }

            LocalRef encodeAppliedAttr(const sema::AppliedAttribute& Attr, sema::ModuleId OwnerMod = {}, std::uint64_t InheritedLintMask = 0ULL)
            {
                RecordPayloadWriter P;
                writeEntityRef(P, Attr.AttrDefId);
                P.writeLocalRef(encodeInstance(Attr.AttrInstanceKey));
                P.writeULEB32(Attr.MountOrdinal);
                P.writeFramedString(wire::builtinAttrKindName(Attr.BuiltinKind));
                P.writeFramedString(wire::attrRetentionKindName(Attr.Retention));
                P.writeBool(Attr.IsEvaluated);
                P.writeULEB32(static_cast<std::uint32_t>(Attr.EvaluatedArgs.size()));
                for (const hir::ConstValId V : Attr.EvaluatedArgs)
                {
                    P.writeLocalRef(encodeConstVal(V));
                }
                const bool HasSlot = Attr.ReadonlyRecordSlotId != std::numeric_limits<std::uint32_t>::max();
                P.writeBool(HasSlot);
                if (HasSlot)
                {
                    const auto [OrigUuid, SlotRef] = encodeAttrRecordSlotRef(Attr.ReadonlyRecordSlotId);
                    P.writeUuid(OrigUuid);
                    P.writeLocalRef(SlotRef);
                }
                P.writeLocalRef(Attr.MaterializedRuntimeTagVal.valid() ? encodeConstVal(Attr.MaterializedRuntimeTagVal) : LocalRef::null());
                P.writeLocalRef(Attr.RawAstItem != nullptr ? encodeStandaloneAttrItem(Attr.RawAstItem, Attr.Source, OwnerMod, InheritedLintMask) : LocalRef::null());
                P.writeULEB32(static_cast<std::uint32_t>(Attr.RawLintIdentifiers.size()));
                for (const auto& LintId : Attr.RawLintIdentifiers)
                {
                    P.writeLocalRef(internString(core::NamePool::instance().text(LintId.Name)));
                }
                P.writeLocalRef(internTokenOrigin(Attr.Source, Attr.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, OwnerMod, OwnerMod));
                return addRecord(MetaSectionKind::Attributes, MetaRecordKind::AppliedAttrRecord, P.bytes());
            }

            void writeBuildInputsRecord(const BackendBuildKey& Backend, const BuildInputSummary* Inputs, std::span<const core::Diagnostic> CommittedWarnings)
            {
                RecordPayloadWriter P;
                std::vector<std::pair<std::string, core::Sha256Digest>> Sources;
                if (Inputs != nullptr)
                {
                    Sources = Inputs->SourceFiles;
                    std::sort(Sources.begin(), Sources.end(), [](const auto& A, const auto& B)
                              {
                                  return A.first < B.first;
                              });
                }
                P.writeULEB32(static_cast<std::uint32_t>(Sources.size()));
                for (const auto& [Path, Sha] : Sources)
                {
                    P.writeLocalRef(internString(Path));
                    P.writeSha256(Sha);
                }

                std::vector<std::pair<std::string, std::string>> Roots;
                if (Inputs != nullptr)
                {
                    Roots = Inputs->PackageRoots;
                    std::sort(Roots.begin(), Roots.end());
                }
                P.writeULEB32(static_cast<std::uint32_t>(Roots.size()));
                for (const auto& [Pkg, Dir] : Roots)
                {
                    P.writeLocalRef(internString(Pkg));
                    P.writeLocalRef(internString(Dir));
                }

                std::vector<std::pair<std::string, std::string>> Opts;
                if (Inputs != nullptr)
                {
                    Opts = Inputs->SessionOptions;
                    std::sort(Opts.begin(), Opts.end());
                }
                P.writeULEB32(static_cast<std::uint32_t>(Opts.size()));
                for (const auto& [K, V] : Opts)
                {
                    P.writeFramedString(K);
                    P.writeFramedString(V);
                }

                std::vector<std::pair<std::string, sema::PackageFilePermission>> Access;
                if (Inputs != nullptr)
                {
                    Access = Inputs->PackageFileAccess;
                    std::sort(Access.begin(), Access.end(), [](const auto& A, const auto& B)
                              {
                                  return A.first < B.first;
                              });
                }
                P.writeULEB32(static_cast<std::uint32_t>(Access.size()));
                for (const auto& [Pkg, Perm] : Access)
                {
                    P.writeFramedString(Pkg);
                    P.writeBool(Perm.AllowComptimeAbsIo);
                    P.writeBool(Perm.AllowComptimeOutsideIo);
                }

                std::vector<core::LintOverrideEntry> Lints;
                if (Inputs != nullptr)
                {
                    Lints = Inputs->LintOverrides;
                }
                P.writeULEB32(static_cast<std::uint32_t>(Lints.size()));
                for (const auto& Entry : Lints)
                {
                    P.writeFramedString(Entry.LintName);
                    P.writeFramedString(wire::lintOverrideLevelName(Entry.Level));
                }

                std::vector<std::pair<std::string, std::uint64_t>> Limits;
                if (Inputs != nullptr)
                {
                    Limits = Inputs->Limits;
                    std::sort(Limits.begin(), Limits.end());
                }
                P.writeULEB32(static_cast<std::uint32_t>(Limits.size()));
                for (const auto& [K, V] : Limits)
                {
                    P.writeFramedString(K);
                    P.writeULEB128(V);
                }

                // BackendBuildKey
                P.writeFramedString(wire::optLevelName(Backend.OptLevel));
                P.writeFramedString(wire::debugInfoLevelName(Backend.DebugInfo));
                P.writeFramedString(wire::codeModelName(Backend.CodeModel));
                P.writeFramedString(wire::relocModelName(Backend.RelocModel, Session.target()));
                P.writeBool(Backend.DisableFmaContraction);
                P.writeFramedString(Backend.Cpu);
                P.writeULEB32(static_cast<std::uint32_t>(Backend.MachineFeatures.size()));
                for (const auto& Feat : Backend.MachineFeatures)
                {
                    P.writeFramedString(Feat);
                }
                P.writeSha256(Backend.canonicalDigest());

                // CommittedWarnings
                P.writeULEB32(static_cast<std::uint32_t>(CommittedWarnings.size()));
                for (const auto& Diag : CommittedWarnings)
                {
                    P.writeFramedString(core::diagnosticKindName(Diag.Kind));
                    P.writeLocalRef(internSourceFile(Diag.Source));
                    P.writeULEB128(Diag.Span.isValid() ? static_cast<std::uint64_t>(Diag.Span.getBegin().getByteOffset()) : 0ULL);
                    P.writeULEB128(Diag.Span.isValid() ? static_cast<std::uint64_t>(Diag.Span.getEnd().getByteOffset()) : 0ULL);
                    P.writeULEB32(static_cast<std::uint32_t>(Diag.Arguments.size()));
                    for (const auto& Arg : Diag.Arguments)
                    {
                        writeDiagnosticArg(P, Arg);
                    }
                    P.writeULEB32(static_cast<std::uint32_t>(Diag.Related.size()));
                    for (const auto& Rel : Diag.Related)
                    {
                        P.writeFramedString(wire::diagnosticRelatedKindName(Rel.Kind));
                        P.writeLocalRef(internSourceFile(Rel.Source));
                        P.writeULEB128(Rel.Span.isValid() ? static_cast<std::uint64_t>(Rel.Span.getBegin().getByteOffset()) : 0ULL);
                        P.writeULEB128(Rel.Span.isValid() ? static_cast<std::uint64_t>(Rel.Span.getEnd().getByteOffset()) : 0ULL);
                        P.writeULEB32(static_cast<std::uint32_t>(Rel.Arguments.size()));
                        for (const auto& RArg : Rel.Arguments)
                        {
                            writeDiagnosticArg(P, RArg);
                        }
                    }
                }
                (void)addRecord(MetaSectionKind::Dependencies, MetaRecordKind::BuildInputs, P.bytes());
            }
    };

    InkMetaSerializer::InkMetaSerializer(sema::SemaSession& Session, const sema::SemaCompileOutput& CompileOutput, const sema::SymbolMangler& Mangler)
        : Session(Session),
          CompileOutput(CompileOutput),
          Mangler(Mangler)
    {
    }

    std::expected<PackageMetadataStore*, MetaError> InkMetaSerializer::emitPackageMetadata(std::string_view PackageName, std::span<const sema::ModuleId> PackageModules, PackagePublication& Publication, CompanionArtifactKind ArtifactKind, const BackendBuildKey& Backend, const std::unordered_map<std::string, bool>& EffectiveFeatures, std::span<const core::Diagnostic> CommittedWarnings, std::span<const GeneratedLinkSymbol> GeneratedSymbols, std::span<const CompilerSupportRef> RequiredCompilerSupport, std::span<const NativeProviderBinding> NativeImports, PackageStoreRegistry& Registry, const BuildInputSummary* Inputs)
    {
        if (!CompileOutput.belongsTo(Session) || !Mangler.belongsTo(Session))
        {
            return std::unexpected(makeSerError(MetaErrorKind::InvalidRecordPayload, Publication.manifestPath(), "SemaCompileOutput or SymbolMangler does not belong to SemaSession"));
        }

        Impl State(Session, CompileOutput, Mangler, PackageName, Publication.manifestPath(), Publication.buildUuid(), Registry);
        if (!State.TypeKeys.prepareStableDeclKeys(PackageModules))
        {
            return std::unexpected(makeSerError(MetaErrorKind::InvalidRecordPayload, Publication.manifestPath(), "failed to prepare stable declaration keys for package '" + std::string(PackageName) + "'"));
        }

        // Reserve Manifest[0] for PackageManifest FIRST.
        const LocalRef ManifestSlot = State.reserveRecord(MetaSectionKind::Manifest, MetaRecordKind::PackageManifest);

        // Register all package modules and reserve ModuleHeader slots in deterministic path order.
        std::vector<sema::ModuleId> SortedModules(PackageModules.begin(), PackageModules.end());
        std::sort(SortedModules.begin(), SortedModules.end(), [&](sema::ModuleId A, sema::ModuleId B)
                  {
                      const auto* MA = Session.getModule(A);
                      const auto* MB = Session.getModule(B);
                      const std::string_view PA = MA ? MA->canonicalPath() : std::string_view{};
                      const std::string_view PB = MB ? MB->canonicalPath() : std::string_view{};
                      return PA < PB;
                  });
        for (const sema::ModuleId ModId : SortedModules)
        {
            State.PackageModuleIndices.insert(ModId.Index);
            State.ModuleHeaderRefs.emplace(ModId.Index, State.reserveRecord(MetaSectionKind::Modules, MetaRecordKind::ModuleHeader));
        }

        // Emit DependentPackage records in deterministic package name order.
        std::vector<PackageMetadataStore*> Deps;
        for (const auto& Store : Registry.stores())
        {
            if (Store->packageName() != PackageName)
            {
                Deps.push_back(Store.get());
            }
        }
        std::sort(Deps.begin(), Deps.end(), [](const PackageMetadataStore* A, const PackageMetadataStore* B)
                  {
                      return A->packageName() < B->packageName();
                  });

        std::vector<LocalRef> DepPackageRefs;
        DepPackageRefs.reserve(Deps.size());
        for (std::size_t I = 0U; I < Deps.size(); ++I)
        {
            PackageMetadataStore* Dep = Deps[I];
            State.DepPackageOrdinals.emplace(std::string(Dep->packageName()), static_cast<std::uint16_t>(I + 1U));
            State.DepPackageList.push_back(Dep);

            RecordPayloadWriter DepP;
            DepP.writeLocalRef(State.internString(Dep->packageName()));
            DepP.writeFramedString(Dep->manifest().PackageSemVer);
            DepP.writeUuid(Dep->buildUuid());
            DepP.writeBool(Registry.isDirectDependency(Dep->packageName()));
            DepP.writeLocalRef(LocalRef::null());
            DepPackageRefs.push_back(State.addRecord(MetaSectionKind::Manifest, MetaRecordKind::DependentPackage, DepP.bytes()));
        }

        // Pre-reserve DeclHeader slots for every serializable declaration in PackageModules.
        std::vector<std::pair<sema::ModuleId, hir::DefId>> AllPackageDecls;
        for (const sema::ModuleId ModId : SortedModules)
        {
            for (const auto& Header : Session.declHeadersInModule(ModId))
            {
                if (!isSerializableDeclKind(Header.Kind))
                {
                    continue;
                }
                const LocalRef DeclSlot = State.reserveRecord(MetaSectionKind::Decls, MetaRecordKind::DeclHeader);
                State.LocalDeclRefs.emplace(Header.Def.packed(), DeclSlot);
                AllPackageDecls.emplace_back(ModId, Header.Def);
            }
        }

        // Map lowered HIR bodies and globals by DefId for fast lookup.
        std::unordered_map<std::uint64_t, const hir::HirFuncBody*> EvalBodiesByDef;
        std::unordered_map<std::uint64_t, const hir::HirGlobalVar*> GlobalsByDef;
        if (CompileOutput.Reachability)
        {
            for (const auto& Plan : CompileOutput.Reachability->symbolPlans())
            {
                if (Plan.InstanceKey == nullptr && Plan.WrapLayerDepth == 0U && Plan.SynthTag == hir::SynthLifecycleTag::None)
                {
                    if (Plan.ExportInInkMetaEvalBody)
                    {
                        if (const auto* Body = CompileOutput.Reachability->findBody({Plan.Def, nullptr, 0U, hir::SynthLifecycleTag::None}))
                        {
                            EvalBodiesByDef.emplace(Plan.Def.packed(), Body);
                        }
                    }
                    if (const auto* Glob = CompileOutput.Reachability->findGlobal({Plan.Def, nullptr}))
                    {
                        GlobalsByDef.emplace(Plan.Def.packed(), Glob);
                    }
                }
            }
        }
        for (const auto& HirMod : CompileOutput.HirModules)
        {
            for (const auto* Func : HirMod->functions())
            {
                if (Func != nullptr && Func->InstanceKey == nullptr && Func->WrapLayerDepth == 0U && Func->SynthTag == hir::SynthLifecycleTag::None && Func->CoroutinePlan == nullptr)
                {
                    const auto* H = Session.findLoadedDeclHeader(Func->OwnerDef);
                    if (H != nullptr && (H->IsComptime || Func->IsComptimeOnly))
                    {
                        EvalBodiesByDef.emplace(Func->OwnerDef.packed(), Func);
                    }
                }
            }
            for (const auto& Glob : HirMod->globals())
            {
                if (Glob.HostInstanceKey == nullptr)
                {
                    GlobalsByDef.emplace(Glob.GlobalDef.packed(), &Glob);
                }
            }
        }

        // Emit DeclHeader and detail records for all package declarations.
        for (const auto& [ModId, Def] : AllPackageDecls)
        {
            const auto* Header = Session.findLoadedDeclHeader(Def);
            if (Header == nullptr)
            {
                continue;
            }
            const LocalRef DeclSlot = State.LocalDeclRefs.at(Def.packed());

            LocalRef DetailRef = LocalRef::null();
            LocalRef TemplateRef = LocalRef::null();

            if (const auto* Skel = Session.findTemplateSkeleton(Def))
            {
                auto TplRes = State.encodeTemplateSkeleton(*Skel, *Header);
                if (!TplRes)
                {
                    return std::unexpected(std::move(TplRes.error()));
                }
                TemplateRef = *TplRes;
            }

            if (Header->Kind == sema::SemDeclKind::Function || Header->Kind == sema::SemDeclKind::Method || Header->Kind == sema::SemDeclKind::ExplicitInterfaceImplMethod || Header->Kind == sema::SemDeclKind::Closure || Header->Kind == sema::SemDeclKind::Constructor || Header->Kind == sema::SemDeclKind::InitHookMethod || Header->Kind == sema::SemDeclKind::DeinitMethod)
            {
                if (const auto* FuncDetail = Session.findFunctionDetail(Def, nullptr))
                {
                    LocalRef EvalBodyRef = LocalRef::null();
                    if (const auto BodyIt = EvalBodiesByDef.find(Def.packed()); BodyIt != EvalBodiesByDef.end() && BodyIt->second != nullptr)
                    {
                        auto BRes = State.encodeHirEvalBodyRecord(*BodyIt->second);
                        if (!BRes)
                        {
                            return std::unexpected(std::move(BRes.error()));
                        }
                        EvalBodyRef = *BRes;
                    }
                    auto FRes = State.encodeFunctionDetail(*Header, *FuncDetail, EvalBodyRef);
                    if (!FRes)
                    {
                        return std::unexpected(std::move(FRes.error()));
                    }
                    DetailRef = *FRes;
                }
            }
            else if (Header->Kind == sema::SemDeclKind::GlobalVar || Header->Kind == sema::SemDeclKind::Field || Header->Kind == sema::SemDeclKind::StaticField)
            {
                if (const auto* VarDetail = Session.findVarDetail(Def, nullptr))
                {
                    const auto GIt = GlobalsByDef.find(Def.packed());
                    DetailRef = State.encodeVarDetail(*Header, *VarDetail, GIt != GlobalsByDef.end() ? GIt->second : nullptr);
                }
            }
            else if (Header->Kind == sema::SemDeclKind::TypeAlias)
            {
                if (const auto* AliasDetail = Session.findTypeAliasDetail(Def, nullptr))
                {
                    RecordPayloadWriter AP;
                    AP.writeLocalRef(LocalRef::null());
                    AP.writeLocalRef(LocalRef::null());
                    AP.writeLocalRef(LocalRef::null());
                    AP.writeLocalRef(AliasDetail->ResolvedTargetType.valid() ? State.encodeType(AliasDetail->ResolvedTargetType) : LocalRef::null());
                    DetailRef = State.addRecord(MetaSectionKind::Decls, MetaRecordKind::TypeAliasDetail, AP.bytes());
                }
            }
            else if (Header->Kind == sema::SemDeclKind::EnumVariant)
            {
                if (const auto* VarDetail = Session.findEnumVariantDetail(Def, nullptr))
                {
                    RecordPayloadWriter EP;
                    const hir::TypeId OwnerType = Header->OwnerDef.valid() ? Session.typeTable().findNominal(Header->OwnerDef).value_or(hir::TypeId{}) : hir::TypeId{};
                    bool IsSignedEnum = false;
                    if (OwnerType.valid())
                    {
                        if (const auto* NomInfo = Session.layoutTable().findNominalInfo(OwnerType); NomInfo != nullptr && NomInfo->EnumTagType.valid())
                        {
                            const auto& TagEntry = Session.typeTable().get(NomInfo->EnumTagType);
                            IsSignedEnum = (TagEntry.Kind == hir::SemTypeKind::Int || TagEntry.Kind == hir::SemTypeKind::ISize);
                        }
                    }
                    EP.writeLocalRef(OwnerType.valid() ? State.encodeType(OwnerType) : LocalRef::null());
                    EP.writeBool(VarDetail->HasExplicitValue);
                    EP.writeLocalRef(VarDetail->DiscriminantExprAst != nullptr ? State.encodeStandaloneExpr(VarDetail->DiscriminantExprAst, Header->Origin.Source, ModId, Header->InheritedAllowLintMask) : LocalRef::null());
                    EP.writeBool(IsSignedEnum);
                    const auto Words = VarDetail->Discriminant.words();
                    const std::uint32_t ByteCount = std::max<std::uint32_t>(1U, (VarDetail->Discriminant.bitWidth() + 7U) / 8U);
                    std::array<std::uint8_t, 32> Raw{};
                    std::memcpy(Raw.data(), Words.data(), 32U);
                    EP.writeFramedBytes({Raw.data(), std::min<std::uint32_t>(ByteCount, 32U)});
                    DetailRef = State.addRecord(MetaSectionKind::Decls, MetaRecordKind::EnumVariantDetail, EP.bytes());
                }
            }
            else if (Header->Kind == sema::SemDeclKind::Struct || Header->Kind == sema::SemDeclKind::Class || Header->Kind == sema::SemDeclKind::Union || Header->Kind == sema::SemDeclKind::Enum || Header->Kind == sema::SemDeclKind::Interface)
            {
                DetailRef = State.encodeNominalDetail(*Header);
            }
            else if (Header->Kind == sema::SemDeclKind::Extend)
            {
                if (const auto* ExtDetail = Session.findValidatedExtend(Def))
                {
                    const auto* ExtMod = Session.getModule(ModId);
                    RecordPayloadWriter XP;
                    XP.writeLocalRef(State.internString(ExtMod ? ExtMod->canonicalPath() : std::string_view{}));
                    XP.writeULEB32(0U);
                    XP.writeLocalRef(ExtDetail->TargetPattern != nullptr ? State.encodeStandaloneTypeNode(ExtDetail->TargetPattern, Header->Origin.Source, ModId, Header->InheritedAllowLintMask) : LocalRef::null());
                    XP.writeLocalRef(ExtDetail->ConcreteTargetType.valid() ? State.encodeType(ExtDetail->ConcreteTargetType) : LocalRef::null());
                    XP.writeFramedBytes(ExtDetail->StructuralTargetKey);
                    XP.writeLocalRef(TemplateRef);
                    if (const auto* ExtCont = Session.findExpandedContainer(Def, nullptr))
                    {
                        XP.writeULEB32(static_cast<std::uint32_t>(ExtCont->OrderedDecls.size()));
                        for (const hir::DefId MDef : ExtCont->OrderedDecls)
                        {
                            State.writeEntityRef(XP, MDef);
                        }
                    }
                    else
                    {
                        XP.writeULEB32(0U);
                    }
                    DetailRef = State.addRecord(MetaSectionKind::Decls, MetaRecordKind::ExtendDetail, XP.bytes());
                }
            }
            else if (Header->Kind == sema::SemDeclKind::Attribute)
            {
                if (const auto* ADef = Session.findAttributeDef(Def))
                {
                    DetailRef = State.encodeAttributeDef(*ADef);
                }
            }
            else if (Header->Kind == sema::SemDeclKind::Decorator)
            {
                if (const auto* DDef = Session.findDecoratorDef(Def))
                {
                    LocalRef SigRef = LocalRef::null();
                    if (const auto* FuncDetail = Session.findFunctionDetail(Def, nullptr))
                    {
                        SigRef = State.encodeSignatureDetail(*Header, *FuncDetail);
                    }
                    LocalRef DecoEvalRef = LocalRef::null();
                    if (const auto BodyIt = EvalBodiesByDef.find(Def.packed()); BodyIt != EvalBodiesByDef.end() && BodyIt->second != nullptr)
                    {
                        auto BRes = State.encodeHirEvalBodyRecord(*BodyIt->second);
                        if (!BRes)
                        {
                            return std::unexpected(std::move(BRes.error()));
                        }
                        DecoEvalRef = *BRes;
                    }
                    DetailRef = State.encodeDecoratorDef(*DDef, TemplateRef, SigRef, DecoEvalRef);
                }
            }

            std::vector<LocalRef> AppliedRefs;
            AppliedRefs.reserve(Header->AppliedAttrs.size());
            for (const auto& App : Header->AppliedAttrs)
            {
                AppliedRefs.push_back(State.encodeAppliedAttr(App, ModId, Header->InheritedAllowLintMask));
            }

            const hir::DefId HostDecl = Header->Origin.HostDeclDef.valid() ? Header->Origin.HostDeclDef : (Header->Origin.HostInstanceKey != nullptr ? Header->OwnerDef : hir::DefId{});
            const bool HasHost = HostDecl.valid() && Header->Origin.HostInstanceKey != nullptr;

            std::vector<std::uint8_t> StableKey = State.TypeKeys.encodeStableDeclKey(Def);
            if (StableKey.empty())
            {
                if (HasHost)
                {
                    State.noteError(makeSerError(MetaErrorKind::InvalidRecordPayload, Publication.manifestPath(), "failed to encode canonical StableDeclKey for instantiated declaration '" + std::string(Header->Name != core::NAME_None ? core::NamePool::instance().text(Header->Name) : std::string_view{"<unnamed>"}) + "'"));
                    continue;
                }
                RecordPayloadWriter FallbackKey;
                FallbackKey.writeU8(static_cast<std::uint8_t>(CurrentTypeKeyVer));
                const auto* OwnerMod = Session.getModule(ModId);
                FallbackKey.writeFramedString(OwnerMod ? OwnerMod->canonicalPath() : std::string_view{});
                FallbackKey.writeFramedString(wire::semDeclKindName(Header->Kind));
                FallbackKey.writeFramedString(Header->Name != core::NAME_None ? core::NamePool::instance().text(Header->Name) : std::string_view{});
                FallbackKey.writeULEB32(Def.LocalDefIndex);
                StableKey = FallbackKey.takeBytes();
            }

            RecordPayloadWriter DP;
            DP.writeFramedBytes(StableKey);
            const auto* ModIface = Session.getModule(ModId);
            const bool HasOwner = Header->OwnerDef.valid() && (!ModIface || Header->OwnerDef != ModIface->moduleDef());
            DP.writeBool(HasOwner);
            if (HasOwner)
            {
                State.writeEntityRef(DP, Header->OwnerDef);
            }
            DP.writeLocalRef(LocalRef::null());
            DP.writeFramedString(wire::semDeclKindName(Header->Kind));
            DP.writeLocalRef(Header->Name != core::NAME_None ? State.internString(core::NamePool::instance().text(Header->Name)) : LocalRef::null());
            DP.writeFramedString(wire::visibilityWireName(Header->Visibility));
            DP.writeBool(Header->IsStatic);
            DP.writeBool(Header->IsComptime);
            DP.writeBool(Header->IsAsync);
            DP.writeBool(Header->IsGenerator);
            DP.writeBool(Header->IsTemplate);
            DP.writeBool(Header->IsOpaqueFfi);
            DP.writeBool(Header->IsSynthesized);
            DP.writeULEB32(Header->ExpandedOrder);
            DP.writeU64LE(Header->InheritedAllowLintMask);
            DP.writeLocalRef(State.internHygiene(Header->Hygiene));
            DP.writeLocalRef(State.internHygiene(Header->BodyHygiene));
            DP.writeLocalRef(State.internTokenOrigin(Header->Origin.Source, Header->Origin.Span, Header->Origin.KeywordTokenOrdinal, ModId, Header->Origin.KeywordOriginModule));
            DP.writeBool(HasHost);
            if (HasHost)
            {
                const sema::ModuleId HostModId = Header->Origin.HostDefModule.valid() ? Header->Origin.HostDefModule : sema::ModuleId{HostDecl.ModuleIndex};
                const auto* HostMod = Session.getModule(HostModId);
                DP.writeLocalRef(State.internString(HostMod ? HostMod->canonicalPath() : std::string_view{}));
                State.writeEntityRef(DP, HostDecl);
                DP.writeLocalRef(State.encodeInstance(Header->Origin.HostInstanceKey));
            }
            DP.writeULEB32(static_cast<std::uint32_t>(AppliedRefs.size()));
            for (const LocalRef ARef : AppliedRefs)
            {
                DP.writeLocalRef(ARef);
            }
            DP.writeLocalRef(DetailRef);
            DP.writeLocalRef(TemplateRef);
            DP.writeLocalRef(LocalRef::null());
            // Deterministic non-zero ContentVersion hash over declaration header + detail/template identity.
            const core::Sha256Digest DeclSha = core::sha256(DP.bytes());
            std::uint64_t ContentVer = 0ULL;
            for (std::size_t B = 0U; B < 8U; ++B)
            {
                ContentVer |= static_cast<std::uint64_t>(DeclSha[B]) << (B * 8U);
            }
            if (ContentVer == 0ULL)
            {
                ContentVer = 1ULL;
            }
            State.DeclContentVersions.emplace(Def.packed(), ContentVer);
            DP.writeU64LE(ContentVer);
            State.fillRecord(DeclSlot, MetaRecordKind::DeclHeader, DP.bytes());
        }

        // Emit Symbols section.
        std::map<std::pair<std::string, std::vector<std::uint8_t>>, std::vector<std::uint8_t>> OdrSummaries;
        std::map<std::vector<std::uint8_t>, std::uint32_t> StartupHostCoverage;
        std::unordered_set<std::string> EmittedRuntimeSyms;

        for (const auto& Sym : CompileOutput.ExplicitSymbols)
        {
            EmittedRuntimeSyms.insert(Sym.Name);
            const auto* Header = Session.findLoadedDeclHeader(Sym.Def);
            RecordPayloadWriter RP;
            State.writeEntityRef(RP, Sym.Def);
            RP.writeLocalRef(LocalRef::null());
            const bool IsFunc = Header != nullptr && (Header->Kind == sema::SemDeclKind::Function || Header->Kind == sema::SemDeclKind::Method);
            RP.writeFramedString(runtimeSymbolKindName(IsFunc ? RuntimeSymbolKind::Function : RuntimeSymbolKind::GlobalVar));
            RP.writeFramedString(wire::machineLinkageKindName(Sym.IsExport ? sema::MachineLinkageKind::ExternalStrong : sema::MachineLinkageKind::ExternalDecl));
            RP.writeFramedString(runtimeFfiDirectionName(Sym.IsExport ? RuntimeFfiDirection::Export : RuntimeFfiDirection::Import));
            const std::optional<std::string> RawName = (Header && Header->DecodedAttrs && Header->DecodedAttrs->ExplicitLinkSymbol) ? Header->DecodedAttrs->ExplicitLinkSymbol : std::optional<std::string>{Sym.Name};
            RP.writeLocalRef(RawName ? State.internString(*RawName) : LocalRef::null());
            RP.writeLocalRef(State.internString(Sym.Name));
            RP.writeLocalRef(State.encodeType(Sym.Type));
            RP.writeLocalRef(LocalRef::null());
            RP.writeBool(Sym.IsReadonly.has_value());
            if (Sym.IsReadonly.has_value())
            {
                RP.writeBool(*Sym.IsReadonly);
            }
            RP.writeBool(Sym.IsReadonly.value_or(false));
            RP.writeBool(Header != nullptr && Header->DecodedAttrs != nullptr && Header->DecodedAttrs->IsGlobalAllocator);
            (void)State.addRecord(MetaSectionKind::Symbols, MetaRecordKind::RuntimeSymbol, RP.bytes());
        }

        if (CompileOutput.Reachability)
        {
            // 1. Function, StaticField, and InstanceGlobal ODR digests + RuntimeSymbol emission.
            for (const auto& Plan : CompileOutput.Reachability->symbolPlans())
            {
                const auto* Header = Session.findLoadedDeclHeader(Plan.Def);
                if (Header == nullptr)
                {
                    continue;
                }
                const bool IsFunc = (Header->Kind == sema::SemDeclKind::Function || Header->Kind == sema::SemDeclKind::Method || Header->Kind == sema::SemDeclKind::ExplicitInterfaceImplMethod || Header->Kind == sema::SemDeclKind::Closure || Header->Kind == sema::SemDeclKind::Constructor || Header->Kind == sema::SemDeclKind::InitHookMethod || Header->Kind == sema::SemDeclKind::DeinitMethod);
                if (IsFunc && Plan.EmitRuntimeMachineCode && Plan.Linkage == sema::MachineLinkageKind::LinkOnceOdr)
                {
                    if (const auto* Body = CompileOutput.Reachability->findBody({Plan.Def, Plan.InstanceKey, Plan.WrapLayerDepth, Plan.SynthTag}))
                    {
                        const std::vector<std::uint8_t> TargetKey = Mangler.buildFunctionPayload(Plan.Def, Plan.InstanceKey, Plan.WrapLayerDepth, Plan.SynthTag);
                        const std::vector<std::uint8_t> Summary = wire::projectHirBodyForOdr(*Body, Session, State.TypeKeys);
                        OdrSummaries.emplace(std::make_pair(std::string("Function"), TargetKey), Summary);
                    }
                }
                if (!IsFunc && Plan.Linkage == sema::MachineLinkageKind::LinkOnceOdr)
                {
                    if (const auto* Global = CompileOutput.Reachability->findGlobal({Plan.Def, Plan.InstanceKey}))
                    {
                        const std::string EntityKind = (Header->Kind == sema::SemDeclKind::StaticField) ? "StaticField" : "InstanceGlobal";
                        const std::vector<std::uint8_t> TargetKey = Mangler.buildGlobalVarPayload(Plan.Def, Plan.InstanceKey, Global->DirectFieldOrdinal);
                        RecordPayloadWriter SumW;
                        SumW.writeFramedBytes(State.TypeKeys.encodeType(Global->Type).Bytes);
                        SumW.writeULEB128(Global->ExplicitAlign);
                        SumW.writeFramedString(wire::globalInitKindName(Global->InitKind));
                        SumW.writeBool(Global->IsConst);
                        SumW.writeBool(Global->HasInteriorMutability);
                        SumW.writeBool(Global->NeedsExitDestructor);
                        if (Global->DynamicInitBody != nullptr)
                        {
                            SumW.writeBool(true);
                            SumW.writeFramedBytes(wire::projectHirBodyForOdr(*Global->DynamicInitBody, Session, State.TypeKeys));
                        }
                        else
                        {
                            SumW.writeBool(false);
                        }
                        OdrSummaries.emplace(std::make_pair(EntityKind, TargetKey), SumW.takeBytes());
                    }
                }
                if (Plan.Linkage != sema::MachineLinkageKind::LocalInternal)
                {
                    if (IsFunc)
                    {
                        const auto* Body = CompileOutput.Reachability->findBody({Plan.Def, Plan.InstanceKey, Plan.WrapLayerDepth, Plan.SynthTag});
                        const auto* Detail = Body != nullptr ? nullptr : Session.findFunctionDetail(Plan.Def, Plan.InstanceKey);
                        if (Body != nullptr || Detail != nullptr)
                        {
                            const sema::MangledSymbol Mangled = Mangler.mangleFunctionSymbol(Plan.Def, Plan.InstanceKey, Plan.WrapLayerDepth, Plan.SynthTag);
                            if (!Mangled.empty() && EmittedRuntimeSyms.insert(Mangled.Name).second)
                            {
                                const hir::SemFuncSig& Sig = Body != nullptr ? Body->Signature : Detail->Signature.CanonicalSig;
                                const hir::TypeId FnType = Session.typeTable().internFunc(Sig);
                                RecordPayloadWriter RP;
                                State.writeEntityRef(RP, Plan.Def);
                                RP.writeLocalRef(State.encodeInstance(Plan.InstanceKey));
                                RP.writeFramedString(runtimeSymbolKindName(RuntimeSymbolKind::Function));
                                RP.writeFramedString(wire::machineLinkageKindName(Plan.Linkage));
                                RP.writeFramedString(runtimeFfiDirectionName(RuntimeFfiDirection::None));
                                RP.writeLocalRef(LocalRef::null());
                                RP.writeLocalRef(State.internString(Mangled.Name));
                                RP.writeLocalRef(State.encodeType(FnType));
                                RP.writeLocalRef(LocalRef::null());
                                RP.writeBool(false);
                                RP.writeBool(false);
                                RP.writeBool(Header->DecodedAttrs != nullptr && Header->DecodedAttrs->IsGlobalAllocator);
                                (void)State.addRecord(MetaSectionKind::Symbols, MetaRecordKind::RuntimeSymbol, RP.bytes());
                            }
                        }
                    }
                    else if (Plan.WrapLayerDepth == 0U && Plan.SynthTag == hir::SynthLifecycleTag::None)
                    {
                        if (const auto* Global = CompileOutput.Reachability->findGlobal({Plan.Def, Plan.InstanceKey}))
                        {
                            const sema::MangledSymbol Mangled = Mangler.mangleGlobalVarSymbol(Plan.Def, Plan.InstanceKey, Global->DirectFieldOrdinal);
                            if (!Mangled.empty() && EmittedRuntimeSyms.insert(Mangled.Name).second)
                            {
                                RecordPayloadWriter RP;
                                State.writeEntityRef(RP, Plan.Def);
                                RP.writeLocalRef(State.encodeInstance(Plan.InstanceKey));
                                RP.writeFramedString(runtimeSymbolKindName(RuntimeSymbolKind::GlobalVar));
                                RP.writeFramedString(wire::machineLinkageKindName(Plan.Linkage));
                                RP.writeFramedString(runtimeFfiDirectionName(RuntimeFfiDirection::None));
                                RP.writeLocalRef(LocalRef::null());
                                RP.writeLocalRef(State.internString(Mangled.Name));
                                RP.writeLocalRef(State.encodeType(Global->Type));
                                RP.writeLocalRef(LocalRef::null());
                                RP.writeBool(true);
                                RP.writeBool(Global->IsConst);
                                RP.writeBool(Global->IsConst);
                                RP.writeBool(false);
                                (void)State.addRecord(MetaSectionKind::Symbols, MetaRecordKind::RuntimeSymbol, RP.bytes());
                            }
                        }
                    }
                }
            }

            // 2. Closure forwarding stub ODR digests & RuntimeSymbols.
            for (const auto& CPlan : CompileOutput.Reachability->closureEntryPlans())
            {
                const std::string MangledName = Mangler.mangleClosureEntry(CPlan.Key);
                if (!MangledName.empty() && EmittedRuntimeSyms.insert(MangledName).second)
                {
                    RecordPayloadWriter RP;
                    State.writeEntityRef(RP, CPlan.CallTarget);
                    RP.writeLocalRef(State.encodeInstance(CPlan.CallInstance));
                    RP.writeFramedString(runtimeSymbolKindName(RuntimeSymbolKind::ClosureEntry));
                    RP.writeFramedString(wire::machineLinkageKindName(CPlan.Linkage));
                    RP.writeFramedString(runtimeFfiDirectionName(RuntimeFfiDirection::None));
                    RP.writeLocalRef(LocalRef::null());
                    RP.writeLocalRef(State.internString(MangledName));
                    RP.writeLocalRef(State.encodeType(CPlan.Key.TargetFuncType));
                    RP.writeLocalRef(State.encodeType(CPlan.Key.ClosureType));
                    RP.writeBool(false);
                    RP.writeBool(false);
                    RP.writeBool(false);
                    (void)State.addRecord(MetaSectionKind::Symbols, MetaRecordKind::RuntimeSymbol, RP.bytes());
                }
                if (CPlan.Linkage == sema::MachineLinkageKind::LinkOnceOdr)
                {
                    RecordPayloadWriter KeyW;
                    KeyW.writeFramedString("ClosureEntry");
                    KeyW.writeFramedBytes(State.TypeKeys.encodeType(CPlan.Key.ClosureType).Bytes);
                    KeyW.writeFramedBytes(State.TypeKeys.encodeType(CPlan.Key.TargetFuncType).Bytes);
                    RecordPayloadWriter SumW;
                    SumW.writeFramedBytes(State.TypeKeys.encodeDeclPath(CPlan.CallTarget, CPlan.CallInstance));
                    SumW.writeFramedBytes(State.TypeKeys.encodeType(CPlan.Key.ClosureType).Bytes);
                    SumW.writeFramedBytes(State.TypeKeys.encodeType(CPlan.Key.TargetFuncType).Bytes);
                    OdrSummaries.emplace(std::make_pair(std::string("Function"), KeyW.takeBytes()), SumW.takeBytes());
                }
            }

            // 3. Shared Type, VTable, and InterfaceTable ODR digests (schema.md#arch-inkmeta-link).
            for (const hir::TypeId SharedTy : CompileOutput.Reachability->sharedTypes())
            {
                const std::vector<std::uint8_t> TypeKeyBytes = State.TypeKeys.encodeType(SharedTy).Bytes;
                RecordPayloadWriter TypeSumW;
                TypeSumW.writeFramedBytes(TypeKeyBytes);
                if (const auto* Layout = Session.findComputedLayout(SharedTy))
                {
                    TypeSumW.writeBool(true);
                    TypeSumW.writeULEB128(Layout->ByteSize);
                    TypeSumW.writeULEB128(Layout->ByteAlign);
                    TypeSumW.writeULEB128(Layout->RequiredAlign);
                    TypeSumW.writeBool(Layout->IsPacked);
                    TypeSumW.writeBool(Layout->IsReprC);
                    TypeSumW.writeBool(Layout->IsUnion);
                    TypeSumW.writeULEB32(static_cast<std::uint32_t>(Layout->Fields.size()));
                    for (const auto& F : Layout->Fields)
                    {
                        TypeSumW.writeFramedBytes(State.TypeKeys.encodeType(F.FieldType).Bytes);
                        TypeSumW.writeULEB128(F.ByteOffset);
                        TypeSumW.writeULEB128(F.ByteSize);
                        TypeSumW.writeULEB128(F.EffectiveAlign);
                    }
                }
                else
                {
                    TypeSumW.writeBool(false);
                }
                if (const auto* NomInfo = Session.layoutTable().findNominalInfo(SharedTy))
                {
                    TypeSumW.writeBool(true);
                    TypeSumW.writeBool(NomInfo->IsUnion);
                    TypeSumW.writeULEB32(static_cast<std::uint32_t>(NomInfo->Fields.size()));
                    for (const auto& FM : NomInfo->Fields)
                    {
                        TypeSumW.writeFramedString(core::NamePool::instance().text(FM.Name));
                        TypeSumW.writeFramedBytes(State.TypeKeys.encodeType(FM.FieldType).Bytes);
                    }
                }
                else
                {
                    TypeSumW.writeBool(false);
                }
                OdrSummaries.emplace(std::make_pair(std::string("Type"), TypeKeyBytes), TypeSumW.takeBytes());

                if (const auto* VT = Session.layoutTable().findClassVTable(SharedTy))
                {
                    RecordPayloadWriter VTSumW;
                    VTSumW.writeFramedBytes(TypeKeyBytes);
                    VTSumW.writeULEB32(static_cast<std::uint32_t>(VT->MethodSlots.size()));
                    for (const auto& M : VT->MethodSlots)
                    {
                        VTSumW.writeFramedBytes(State.TypeKeys.encodeDeclPath(M.MethodDef, M.InstanceKey));
                    }
                    OdrSummaries.emplace(std::make_pair(std::string("VTable"), TypeKeyBytes), VTSumW.takeBytes());
                }
                if (const auto* Hier = Session.findNominalHierarchy(SharedTy))
                {
                    for (const hir::TypeId IfaceTy : Hier->AllInterfaces)
                    {
                        if (const auto* IT = Session.layoutTable().findInterfaceTable(SharedTy, IfaceTy))
                        {
                            RecordPayloadWriter ITKeyW;
                            ITKeyW.writeFramedBytes(TypeKeyBytes);
                            ITKeyW.writeFramedBytes(State.TypeKeys.encodeType(IfaceTy).Bytes);
                            RecordPayloadWriter ITSumW;
                            ITSumW.writeFramedBytes(TypeKeyBytes);
                            ITSumW.writeFramedBytes(State.TypeKeys.encodeType(IfaceTy).Bytes);
                            ITSumW.writeULEB32(static_cast<std::uint32_t>(IT->MethodImplSlots.size()));
                            for (const auto& Slot : IT->MethodImplSlots)
                            {
                                ITSumW.writeFramedBytes(State.TypeKeys.encodeDeclPath(Slot.ImplMethod.MethodDef, Slot.ImplMethod.InstanceKey));
                                ITSumW.writeBool(Slot.IsAdoptedDefault);
                            }
                            OdrSummaries.emplace(std::make_pair(std::string("InterfaceTable"), ITKeyW.takeBytes()), ITSumW.takeBytes());
                        }
                    }
                }
            }
        }

        for (const auto& [KeyPair, SummaryBytes] : OdrSummaries)
        {
            RecordPayloadWriter OP;
            OP.writeFramedString(KeyPair.first);
            OP.writeFramedBytes(KeyPair.second);
            OP.writeSha256(core::sha256(SummaryBytes));
            OP.writeFramedBytes(SummaryBytes);
            OP.writeLocalRef(LocalRef::null());
            (void)State.addRecord(MetaSectionKind::Symbols, MetaRecordKind::OdrVerificationDigest, OP.bytes());
        }

        for (const auto& Compact : CompileOutput.CompactSymbols)
        {
            RecordPayloadWriter CP;
            CP.writeLocalRef(State.internString(Compact.MangledName));
            CP.writeLocalRef(State.internBlob(Compact.CanonicalPayload));
            CP.writeLocalRef(State.internTokenOrigin(Compact.Source, Compact.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Compact.Module));
            (void)State.addRecord(MetaSectionKind::Symbols, MetaRecordKind::CompactSymbol, CP.bytes());
        }

        for (const auto& Gen : GeneratedSymbols)
        {
            RecordPayloadWriter GP;
            GP.writeLocalRef(State.internString(Gen.FinalSymbolName));
            GP.writeFramedBytes(Gen.DefinitionKey);
            GP.writeFramedString(Gen.ProviderRole == GeneratedLinkSymbol::Role::AllocatorBridge ? "AllocatorBridge" : "Generated");
            GP.writeFramedString(Gen.SymbolKind == GeneratedLinkSymbol::Kind::Data ? "Data" : "Function");
            GP.writeFramedBytes(Gen.PhysicalContract);
            GP.writeLocalRef(State.internTokenOrigin(Gen.Source, Gen.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal));
            (void)State.addRecord(MetaSectionKind::Symbols, MetaRecordKind::GeneratedLinkSymbol, GP.bytes());
        }

        for (const auto& HirMod : CompileOutput.HirModules)
        {
            const sema::ModuleId ModId{HirMod->moduleId()};
            if (!HirMod->dynamicInitEntries().empty())
            {
                RecordPayloadWriter DynP;
                DynP.writeLocalRef(State.internString(HirMod->canonicalPath()));
                DynP.writeLocalRef(State.internString(Mangler.mangleModuleDynamicGlobalInit(ModId)));
                DynP.writeULEB32(static_cast<std::uint32_t>(HirMod->dynamicInitEntries().size()));
                for (const auto& Entry : HirMod->dynamicInitEntries())
                {
                    State.writeEntityRef(DynP, Entry.TargetDecl);
                    DynP.writeLocalRef(LocalRef::null());
                    DynP.writeULEB32(Entry.ExpandedOrder);
                }
                const LocalRef DynRef = State.addRecord(MetaSectionKind::Symbols, MetaRecordKind::ModuleDynamicGlobalInit, DynP.bytes());
                State.DynamicInitByModule.emplace(ModId.Index, DynRef);
            }
            for (const auto& Hook : HirMod->initHooks())
            {
                RecordPayloadWriter HP;
                HP.writeLocalRef(State.internString(HirMod->canonicalPath()));
                State.writeEntityRef(HP, Hook.HookFuncDef);
                HP.writeLocalRef(State.internString(Mangler.mangleFunction(Hook.HookFuncDef, nullptr)));
                HP.writeSLEB128(Hook.Priority);
                HP.writeULEB32(Hook.ExpandedOrder);
                const LocalRef HookRef = State.addRecord(MetaSectionKind::Symbols, MetaRecordKind::StartupInitHook, HP.bytes());
                State.StartupHooksByModule[ModId.Index].push_back(HookRef);
            }
            for (const auto& Glob : HirMod->globals())
            {
                if (!Glob.NeedsExitDestructor)
                {
                    continue;
                }
                const auto* Header = Session.findLoadedDeclHeader(Glob.GlobalDef);
                RecordPayloadWriter ExP;
                State.writeEntityRef(ExP, Glob.GlobalDef);
                ExP.writeLocalRef(State.encodeInstance(Glob.HostInstanceKey));
                ExP.writeLocalRef(State.internString(HirMod->canonicalPath()));
                const bool IsAllocator = Header != nullptr && Header->DecodedAttrs != nullptr && Header->DecodedAttrs->IsGlobalAllocator;
                const bool IsStaticField = (Header != nullptr && Header->Kind == sema::SemDeclKind::StaticField);
                const auto ExitGroup = IsAllocator ? core::ProgramStaticExitDesc::Group::Allocator : (IsStaticField ? core::ProgramStaticExitDesc::Group::StaticField : (Glob.HostInstanceKey != nullptr ? core::ProgramStaticExitDesc::Group::InstanceGlobal : core::ProgramStaticExitDesc::Group::Global));
                ExP.writeFramedString(wire::staticExitGroupName(ExitGroup));
                std::vector<std::uint8_t> OwnerPath;
                if (IsStaticField && Header->OwnerDef.valid())
                {
                    if (const auto OwnerNomTy = Session.typeTable().findNominal(Header->OwnerDef, Glob.HostInstanceKey))
                    {
                        OwnerPath = State.TypeKeys.encodeType(*OwnerNomTy).Bytes;
                    }
                    else
                    {
                        OwnerPath = State.TypeKeys.encodeDeclPath(Header->OwnerDef, Glob.HostInstanceKey);
                    }
                }
                ExP.writeFramedBytes(OwnerPath);
                ExP.writeULEB32(IsStaticField ? Glob.DirectFieldOrdinal : (Header ? Header->ExpandedOrder : 0U));
                ExP.writeLocalRef(State.internString(Mangler.mangleGlobalVar(Glob.GlobalDef, Glob.HostInstanceKey, Glob.DirectFieldOrdinal)));
                ExP.writeLocalRef(State.internString(Mangler.mangleDropInPlace(Glob.Type)));
                (void)State.addRecord(MetaSectionKind::Symbols, MetaRecordKind::StaticExitRegistration, ExP.bytes());
            }
        }

        for (const auto& Plan : CompileOutput.InstanceStartupPlans)
        {
            RecordPayloadWriter IP;
            IP.writeLocalRef(State.internString(Plan.CanonicalModulePath));
            IP.writeFramedBytes(Plan.HostPathBytes);
            IP.writeULEB32(static_cast<std::uint32_t>(Plan.Actions.size()));
            for (const auto& Act : Plan.Actions)
            {
                State.writeEntityRef(IP, Act.TargetDecl);
                IP.writeULEB32(Act.ExpandedOrder);
                IP.writeLocalRef(State.internString(Act.MangledActionSymbol));
                IP.writeBool(Act.Priority.has_value());
                if (Act.Priority.has_value())
                {
                    IP.writeSLEB128(*Act.Priority);
                }
            }
            (void)State.addRecord(MetaSectionKind::Symbols, MetaRecordKind::InstanceStartup, IP.bytes());
            StartupHostCoverage[Plan.HostPathBytes] = static_cast<std::uint32_t>(Plan.Actions.size());
        }

        // Emit WellKnownItemsRecord if any well-known items live in this package.
        LocalRef WellKnownRef = LocalRef::null();
        {
            std::vector<std::pair<sema::WellKnownItemKind, hir::DefId>> OwnedItems;
            for (std::uint32_t K = 0U; K < static_cast<std::uint32_t>(sema::WellKnownItemKind::Count); ++K)
            {
                const auto Kind = static_cast<sema::WellKnownItemKind>(K);
                if (const auto Found = Session.wellKnownItems().tryGet(Kind))
                {
                    if (State.PackageModuleIndices.contains(Found->ModuleIndex))
                    {
                        OwnedItems.emplace_back(Kind, *Found);
                    }
                }
            }
            if (!OwnedItems.empty())
            {
                RecordPayloadWriter WP;
                WP.writeULEB32(static_cast<std::uint32_t>(OwnedItems.size()));
                for (const auto& [Kind, Def] : OwnedItems)
                {
                    WP.writeFramedString(wire::wellKnownItemKindName(Kind));
                    State.writeEntityRef(WP, Def);
                }
                WellKnownRef = State.addRecord(MetaSectionKind::Manifest, MetaRecordKind::WellKnownItemsRecord, WP.bytes());
            }
        }

        // Emit Modules section.
        std::vector<LocalRef> ModuleHeaderRefList;
        ModuleHeaderRefList.reserve(SortedModules.size());
        for (const sema::ModuleId ModId : SortedModules)
        {
            auto* ModIface = Session.getModule(ModId);
            auto* SrcMod = Session.getSourceModule(ModId);
            if (ModIface == nullptr)
            {
                continue;
            }
            const LocalRef ModSlot = State.ModuleHeaderRefs.at(ModId.Index);
            ModuleHeaderRefList.push_back(ModSlot);

            std::vector<LocalRef> ChildModRefs;
            const std::string Prefix = std::string(ModIface->canonicalPath()) + ".";
            for (const sema::ModuleId OtherId : SortedModules)
            {
                if (OtherId == ModId)
                {
                    continue;
                }
                const auto* Other = Session.getModule(OtherId);
                if (Other != nullptr && Other->canonicalPath().starts_with(Prefix))
                {
                    const std::string_view Tail = Other->canonicalPath().substr(Prefix.size());
                    if (Tail.find('.') == std::string_view::npos)
                    {
                        ChildModRefs.push_back(State.ModuleHeaderRefs.at(OtherId.Index));
                    }
                }
            }

            std::vector<LocalRef> EdgeRefs;
            for (const auto& Edge : Session.moduleGraph().dependenciesOf(ModId))
            {
                const auto* TargetMod = Session.getModule(Edge.Target);
                if (TargetMod == nullptr)
                {
                    continue;
                }
                RecordPayloadWriter EP;
                EP.writeLocalRef(State.internString(TargetMod->canonicalPath()));
                EP.writeFramedString(wire::moduleDepKindName(Edge.Kind));
                EP.writeLocalRef(State.internTokenOrigin(Edge.Source, Edge.Span, frontend::tokenizer::Token::InvalidPrePruneOrdinal, ModId));
                EdgeRefs.push_back(State.addRecord(MetaSectionKind::Modules, MetaRecordKind::ModuleImportEdge, EP.bytes()));
            }

            LocalRef RootScopeRef = LocalRef::null();
            if (SrcMod != nullptr && SrcMod->rootScope().valid())
            {
                const auto& ScopeNode = Session.nameResolver().scope(SrcMod->rootScope());
                RecordPayloadWriter SP;
                SP.writeLocalRef(LocalRef::null());
                SP.writeLocalRef(ModSlot);
                SP.writeFramedString(wire::scopeKindName(ScopeNode.Kind));
                SP.writeBool(false);
                SP.writeBool(ScopeNode.IsLocalValueBarrier);
                SP.writeBool(ScopeNode.AllowOuterComptimeConstOnly);
                SP.writeBool(ScopeNode.AllowOuterComptimeVarRead);
                SP.writeBool(ScopeNode.ForbidsSelfUse);
                SP.writeBool(ScopeNode.ForbidsSelfRedecl);
                SP.writeBool(ScopeNode.HasDependentBaseOrTarget);
                SP.writeLocalRef(ScopeNode.BoundSelfType.valid() ? State.encodeType(ScopeNode.BoundSelfType) : LocalRef::null());
                SP.writeULEB32(ScopeNode.CurrentOrder);
                SP.writeBool(ScopeNode.CurrentSegmentScopeMark != 0U);
                if (ScopeNode.CurrentSegmentScopeMark != 0U)
                {
                    const auto [OrigUuid, OrigMark] = State.originOfMark(false, ScopeNode.CurrentSegmentScopeMark);
                    SP.writeUuid(OrigUuid);
                    SP.writeULEB32(OrigMark);
                }
                std::vector<std::pair<std::string, std::string>> Aliases;
                if (const auto* NsRoot = Session.nameResolver().moduleNamespaceTree(ModId))
                {
                    for (const auto& [SegName, ChildNode] : NsRoot->Children)
                    {
                        if (ChildNode && ChildNode->IsAlias && ChildNode->BoundModule)
                        {
                            if (const auto* TargetM = Session.getModule(*ChildNode->BoundModule))
                            {
                                Aliases.emplace_back(std::string(core::NamePool::instance().text(SegName)), std::string(TargetM->canonicalPath()));
                            }
                        }
                    }
                    std::sort(Aliases.begin(), Aliases.end());
                }
                SP.writeULEB32(static_cast<std::uint32_t>(Aliases.size()));
                for (const auto& [AliasName, TargetPath] : Aliases)
                {
                    SP.writeLocalRef(State.internString(AliasName));
                    SP.writeLocalRef(State.internString(TargetPath));
                    SP.writeLocalRef(LocalRef::null());
                }
                struct FlatNsNode
                {
                        std::string Segment;
                        std::optional<std::uint32_t> ParentIdx;
                        std::string TargetModPath;
                        bool IsAlias = false;
                };
                std::vector<FlatNsNode> NsNodes;
                if (const auto* NsRoot = Session.nameResolver().moduleNamespaceTree(ModId))
                {
                    std::function<void(const sema::NamespaceTreeNode&, std::optional<std::uint32_t>)> CollectNs = [&](const sema::NamespaceTreeNode& Node, std::optional<std::uint32_t> Parent)
                    {
                        std::vector<std::pair<std::string, const sema::NamespaceTreeNode*>> Children;
                        for (const auto& [Seg, Child] : Node.Children)
                        {
                            if (Child != nullptr)
                            {
                                Children.emplace_back(std::string(core::NamePool::instance().text(Seg)), Child.get());
                            }
                        }
                        std::sort(Children.begin(), Children.end(), [](const auto& A, const auto& B)
                                  {
                                      return A.first < B.first;
                                  });
                        for (const auto& [SegStr, ChildPtr] : Children)
                        {
                            std::string TargetPath;
                            if (ChildPtr->BoundModule)
                            {
                                if (const auto* TM = Session.getModule(*ChildPtr->BoundModule))
                                {
                                    TargetPath = std::string(TM->canonicalPath());
                                }
                            }
                            const std::uint32_t MyIdx = static_cast<std::uint32_t>(NsNodes.size());
                            NsNodes.push_back({SegStr, Parent, std::move(TargetPath), ChildPtr->IsAlias});
                            CollectNs(*ChildPtr, MyIdx);
                        }
                    };
                    CollectNs(*NsRoot, std::nullopt);
                }
                SP.writeULEB32(static_cast<std::uint32_t>(NsNodes.size()));
                for (const auto& N : NsNodes)
                {
                    SP.writeLocalRef(State.internString(N.Segment));
                    SP.writeBool(N.ParentIdx.has_value());
                    if (N.ParentIdx.has_value())
                    {
                        SP.writeULEB32(*N.ParentIdx);
                    }
                    SP.writeLocalRef(!N.TargetModPath.empty() ? State.internString(N.TargetModPath) : LocalRef::null());
                    SP.writeBool(N.IsAlias);
                    SP.writeLocalRef(LocalRef::null());
                }

                std::vector<std::pair<std::string, const std::vector<sema::ScopeBindingEntry>*>> SortedSyms;
                for (const auto& [Name, Entries] : ScopeNode.Symbols)
                {
                    SortedSyms.emplace_back(std::string(core::NamePool::instance().text(Name)), &Entries);
                }
                std::sort(SortedSyms.begin(), SortedSyms.end(), [](const auto& A, const auto& B)
                          {
                              return A.first < B.first;
                          });
                std::uint32_t TotalBindings = 0U;
                for (const auto& [Name, Entries] : SortedSyms)
                {
                    for (const auto& E : *Entries)
                    {
                        if (E.Def.valid())
                        {
                            ++TotalBindings;
                        }
                    }
                }
                SP.writeULEB32(TotalBindings);
                for (const auto& [Name, Entries] : SortedSyms)
                {
                    for (const auto& E : *Entries)
                    {
                        if (!E.Def.valid())
                        {
                            continue;
                        }
                        SP.writeLocalRef(State.internString(Name));
                        State.writeEntityRef(SP, E.Def);
                        SP.writeULEB32(E.VisibleFromOrder);
                        SP.writeLocalRef(State.internHygiene(E.Hygiene));
                        std::uint8_t Flags = 0U;
                        if (E.IsImported)
                        {
                            Flags |= 0x01U;
                        }
                        if (E.IsWildcardImport)
                        {
                            Flags |= 0x02U;
                        }
                        if (const auto* EHdr = Session.findLoadedDeclHeader(E.Def))
                        {
                            if (EHdr->Kind == sema::SemDeclKind::GlobalVar || EHdr->Kind == sema::SemDeclKind::StaticField || EHdr->Kind == sema::SemDeclKind::Field || EHdr->Kind == sema::SemDeclKind::LocalVar)
                            {
                                Flags |= 0x04U;
                            }
                            if (EHdr->IsComptime)
                            {
                                const auto* VDet = Session.findVarDetail(E.Def, nullptr);
                                if (VDet != nullptr && VDet->Mutability == frontend::ast::MutabilityKind::Var)
                                {
                                    Flags |= 0x10U;
                                }
                                else
                                {
                                    Flags |= 0x08U;
                                }
                            }
                        }
                        SP.writeU8(Flags);
                    }
                }
                SP.writeULEB32(0U);
                RootScopeRef = State.addRecord(MetaSectionKind::Modules, MetaRecordKind::LexicalScope, SP.bytes());
            }

            std::map<std::string, std::vector<hir::DefId>> ExportedByName;
            std::map<std::string, std::uint8_t> HiddenByName;
            if (auto AllExp = ModIface->allExportedDecls())
            {
                for (const hir::DefId Def : *AllExp)
                {
                    const auto* H = Session.findLoadedDeclHeader(Def);
                    if (H != nullptr && H->Name != core::NAME_None)
                    {
                        ExportedByName[std::string(core::NamePool::instance().text(H->Name))].push_back(Def);
                    }
                }
            }
            for (const auto& H : Session.declHeadersInModule(ModId))
            {
                if (H.Name == core::NAME_None || !isSerializableDeclKind(H.Kind))
                {
                    continue;
                }
                if (H.OwnerDef.valid() && H.OwnerDef != ModIface->moduleDef())
                {
                    continue;
                }
                const std::string NameStr(core::NamePool::instance().text(H.Name));
                if (H.isInitHook())
                {
                    HiddenByName[NameStr] |= static_cast<std::uint8_t>(sema::HiddenDeclPresence::HasInitHook);
                }
                else if (H.Visibility != frontend::ast::VisibilityKind::Public)
                {
                    HiddenByName[NameStr] |= static_cast<std::uint8_t>(sema::HiddenDeclPresence::HasPrivateDecl);
                }
            }
            std::set<std::string> AllBucketNames;
            for (const auto& [N, _] : ExportedByName)
            {
                AllBucketNames.insert(N);
            }
            for (const auto& [N, _] : HiddenByName)
            {
                AllBucketNames.insert(N);
            }
            std::vector<LocalRef> BucketRefs;
            BucketRefs.reserve(AllBucketNames.size());
            for (const auto& NameStr : AllBucketNames)
            {
                RecordPayloadWriter BP;
                BP.writeLocalRef(RootScopeRef);
                BP.writeLocalRef(State.internString(NameStr));
                const auto ExpIt = ExportedByName.find(NameStr);
                const std::size_t CandCount = ExpIt != ExportedByName.end() ? ExpIt->second.size() : 0U;
                BP.writeULEB32(static_cast<std::uint32_t>(CandCount));
                if (ExpIt != ExportedByName.end())
                {
                    for (const hir::DefId Def : ExpIt->second)
                    {
                        State.writeEntityRef(BP, Def);
                    }
                }
                const auto HidIt = HiddenByName.find(NameStr);
                BP.writeU8(HidIt != HiddenByName.end() ? HidIt->second : 0U);
                BucketRefs.push_back(State.addRecord(MetaSectionKind::Names, MetaRecordKind::NameBucket, BP.bytes()));
            }

            LocalRef ExtIdxRef = LocalRef::null();
            if (auto Exts = ModIface->ownedPublicExtensions(); Exts && !Exts->empty())
            {
                RecordPayloadWriter XP;
                XP.writeLocalRef(ModSlot);
                XP.writeULEB32(static_cast<std::uint32_t>(Exts->size()));
                for (const hir::DefId ExtDef : *Exts)
                {
                    State.writeEntityRef(XP, ExtDef);
                }
                ExtIdxRef = State.addRecord(MetaSectionKind::Names, MetaRecordKind::ModuleExtensionIndex, XP.bytes());
            }

            RecordPayloadWriter MP;
            MP.writeLocalRef(State.internString(ModIface->canonicalPath()));
            MP.writeBool(ModIface->isConcreteModule());
            MP.writeBool(ModIface->isDirectoryModule());
            MP.writeLocalRef(RootScopeRef);
            std::uint32_t RootMark = 0U;
            if (ModIface->isConcreteModule())
            {
                const sema::HygieneId RootH = Session.hygieneTable().findRootHygieneForModule(ModId);
                if (RootH.valid())
                {
                    const auto Marks = Session.hygieneTable().marksOf(RootH);
                    if (!Marks.empty() && !Marks.front().IsExpansionMark)
                    {
                        RootMark = Marks.front().MarkValue;
                    }
                }
            }
            MP.writeBool(RootMark != 0U);
            if (RootMark != 0U)
            {
                MP.writeULEB32(RootMark);
            }
            MP.writeULEB32(static_cast<std::uint32_t>(ChildModRefs.size()));
            for (const LocalRef R : ChildModRefs)
            {
                MP.writeLocalRef(R);
            }
            MP.writeULEB32(static_cast<std::uint32_t>(EdgeRefs.size()));
            for (const LocalRef R : EdgeRefs)
            {
                MP.writeLocalRef(R);
            }
            MP.writeULEB32(static_cast<std::uint32_t>(BucketRefs.size()));
            for (const LocalRef R : BucketRefs)
            {
                MP.writeLocalRef(R);
            }
            MP.writeLocalRef(ExtIdxRef);
            const auto HookIt = State.StartupHooksByModule.find(ModId.Index);
            const std::size_t HookCount = HookIt != State.StartupHooksByModule.end() ? HookIt->second.size() : 0U;
            MP.writeULEB32(static_cast<std::uint32_t>(HookCount));
            if (HookIt != State.StartupHooksByModule.end())
            {
                for (const LocalRef R : HookIt->second)
                {
                    MP.writeLocalRef(R);
                }
            }
            const auto DynIt = State.DynamicInitByModule.find(ModId.Index);
            MP.writeLocalRef(DynIt != State.DynamicInitByModule.end() ? DynIt->second : LocalRef::null());
            std::vector<LocalRef> ModSrcRefs;
            if (SrcMod != nullptr && SrcMod->sourceId().valid())
            {
                const LocalRef SRef = State.internSourceFile(SrcMod->sourceId());
                if (SRef.isValid())
                {
                    ModSrcRefs.push_back(SRef);
                }
            }
            MP.writeULEB32(static_cast<std::uint32_t>(ModSrcRefs.size()));
            for (const LocalRef R : ModSrcRefs)
            {
                MP.writeLocalRef(R);
            }
            State.fillRecord(ModSlot, MetaRecordKind::ModuleHeader, MP.bytes());
        }

        // Emit CompanionArtifact record (if a code artifact path was reserved).
        std::vector<LocalRef> ArtifactRefs;
        if (!Publication.codeArtifactPath().empty())
        {
            auto CodeBytes = openFileFrozenBytes(Publication.codeArtifactPath());
            if (!CodeBytes)
            {
                return std::unexpected(std::move(CodeBytes.error()));
            }
            auto CodeSha = hashFrozenBytes(**CodeBytes);
            if (!CodeSha)
            {
                return std::unexpected(std::move(CodeSha.error()));
            }
            const std::string RelCodePath = relativeArtifactPath(Publication.manifestPath(), Publication.codeArtifactPath());

            std::vector<std::string> MachineFeats(Session.target().enabledFeatures().begin(), Session.target().enabledFeatures().end());
            std::sort(MachineFeats.begin(), MachineFeats.end());
            MachineFeats.erase(std::unique(MachineFeats.begin(), MachineFeats.end()), MachineFeats.end());

            std::vector<CompilerSupportRef> SortedSupport(RequiredCompilerSupport.begin(), RequiredCompilerSupport.end());
            std::sort(SortedSupport.begin(), SortedSupport.end(), [](const CompilerSupportRef& A, const CompilerSupportRef& B)
                      {
                          return A.HelperName < B.HelperName;
                      });
            SortedSupport.erase(std::unique(SortedSupport.begin(), SortedSupport.end(), [](const CompilerSupportRef& A, const CompilerSupportRef& B)
                                            {
                                                return A.HelperName == B.HelperName;
                                            }),
                                SortedSupport.end());

            std::vector<NativeProviderBinding> SortedNative(NativeImports.begin(), NativeImports.end());
            std::sort(SortedNative.begin(), SortedNative.end(), [](const NativeProviderBinding& A, const NativeProviderBinding& B)
                      {
                          return A.SymbolName < B.SymbolName;
                      });
            SortedNative.erase(std::unique(SortedNative.begin(), SortedNative.end(), [](const NativeProviderBinding& A, const NativeProviderBinding& B)
                                           {
                                               return A.SymbolName == B.SymbolName;
                                           }),
                               SortedNative.end());

            RecordPayloadWriter ArtP;
            ArtP.writeLocalRef(State.internString(RelCodePath));
            ArtP.writeFramedString(wire::artifactKindName(ArtifactKind));
            ArtP.writeSha256(*CodeSha);
            ArtP.writeULEB32(static_cast<std::uint32_t>(MachineFeats.size()));
            for (const auto& F : MachineFeats)
            {
                ArtP.writeFramedString(F);
            }
            ArtP.writeFramedString(wire::relocModelName(Backend.RelocModel, Session.target()));
            ArtP.writeULEB32(static_cast<std::uint32_t>(SortedSupport.size()));
            for (const auto& S : SortedSupport)
            {
                ArtP.writeLocalRef(State.internString(S.HelperName));
                ArtP.writeFramedBytes(S.PhysicalContract);
            }
            ArtP.writeULEB32(static_cast<std::uint32_t>(SortedNative.size()));
            for (const auto& N : SortedNative)
            {
                ArtP.writeFramedString(N.SymbolName);
                ArtP.writeFramedString(wire::nativeProviderKindWireName(N.ProviderKind));
                ArtP.writeFramedString(N.LibraryName);
            }
            ArtifactRefs.push_back(State.addRecord(MetaSectionKind::Manifest, MetaRecordKind::CompanionArtifact, ArtP.bytes()));
        }

        // Emit optional Dependencies section.
        if (Inputs == nullptr || Inputs->IncludeDependenciesSection)
        {
            State.writeBuildInputsRecord(Backend, Inputs, CommittedWarnings);
            // Emit ItemContentVersion records for every package declaration (schema.md#arch-inkmeta-dep-mapping).
            for (const auto& [ModId, Def] : AllPackageDecls)
            {
                const auto VIt = State.DeclContentVersions.find(Def.packed());
                if (VIt == State.DeclContentVersions.end())
                {
                    continue;
                }
                RecordPayloadWriter IVP;
                State.writeEntityRef(IVP, Def);
                IVP.writeU64LE(VIt->second);
                (void)State.addRecord(MetaSectionKind::Dependencies, MetaRecordKind::ItemContentVersion, IVP.bytes());
            }
            // Emit ExternalFileDepRecord records and keep track of their LocalRefs for QueryResultDepRecord.
            std::unordered_map<std::uint64_t, LocalRef> FileDepRefByModAndIdx;
            for (const sema::ModuleId ModId : SortedModules)
            {
                const auto Recorded = Session.sandboxFileReader().recordedDeps(ModId);
                for (std::size_t FileIdx = 0U; FileIdx < Recorded.size(); ++FileIdx)
                {
                    const auto& Dep = Recorded[FileIdx];
                    RecordPayloadWriter FP;
                    const auto* Base = Session.getModule(Dep.BaseModule);
                    const auto* Consumer = Session.getModule(ModId);
                    FP.writeLocalRef(State.internString(Base ? Base->canonicalPath() : std::string_view{}));
                    FP.writeLocalRef(State.internString(Consumer ? Consumer->canonicalPath() : std::string_view{}));
                    FP.writeLocalRef(State.internString(Dep.SourcePackage));
                    FP.writeLocalRef(State.internString(Dep.ExecutingPackage));
                    FP.writeLocalRef(State.internString(Dep.RawPath));
                    FP.writeFramedString(wire::fileReadKindName(Dep.ReadKind));
                    FP.writeLocalRef(State.internString(Dep.BaseDirectory));
                    FP.writeLocalRef(Dep.ResolvedCanonicalPath.empty() ? LocalRef::null() : State.internString(Dep.ResolvedCanonicalPath));
                    FP.writeBool(Dep.ReadSucceeded);
                    FP.writeULEB128(Dep.ContentSize);
                    FP.writeBool(Dep.ReadSucceeded);
                    if (Dep.ReadSucceeded)
                    {
                        FP.writeSha256(Dep.ContentSha256);
                    }
                    const LocalRef FRef = State.addRecord(MetaSectionKind::Dependencies, MetaRecordKind::ExternalFileDepRecord, FP.bytes());
                    FileDepRefByModAndIdx[(static_cast<std::uint64_t>(ModId.Index) << 32U) | static_cast<std::uint64_t>(FileIdx)] = FRef;
                }
            }
            // Emit QueryResultDepRecord for committed queries with complete dependency records.
            for (const auto& [QKey, Edges] : Session.queryEngine().allDependencies())
            {
                if (!Session.queryEngine().dependenciesComplete(QKey))
                {
                    continue;
                }
                const auto Probes = Session.queryEngine().lookupProbesOf(QKey);
                const auto FileReads = Session.queryEngine().fileReadsOf(QKey);
                if (Edges.empty() && Probes.empty() && FileReads.empty())
                {
                    continue;
                }
                RecordPayloadWriter QP;
                QP.writeFramedString(wire::queryKindName(QKey.Kind));
                QP.writeBool(QKey.TargetDef.valid());
                if (QKey.TargetDef.valid())
                {
                    State.writeEntityRef(QP, QKey.TargetDef);
                }
                QP.writeLocalRef(QKey.TargetType.valid() ? State.encodeType(QKey.TargetType) : LocalRef::null());
                QP.writeLocalRef(State.encodeInstance(QKey.InstanceKey));
                std::vector<std::pair<hir::DefId, std::uint64_t>> DepItems;
                std::unordered_set<std::uint64_t> SeenDepDefs;
                for (const auto& Edge : Edges)
                {
                    const hir::DefId DepDef = Edge.Callee.TargetDef.valid() ? Edge.Callee.TargetDef : Edge.Callee.Body.OwnerDef;
                    if (!DepDef.valid() || !SeenDepDefs.insert(DepDef.packed()).second)
                    {
                        continue;
                    }
                    std::uint64_t DepVer = 0ULL;
                    if (const auto VIt = State.DeclContentVersions.find(DepDef.packed()); VIt != State.DeclContentVersions.end())
                    {
                        DepVer = VIt->second;
                    }
                    else if (const auto* DepMod = Session.getModule(sema::ModuleId{DepDef.ModuleIndex}))
                    {
                        if (const auto* DepStore = Registry.findPackage(DepMod->packageName()))
                        {
                            if (const auto LocalRefOpt = DepStore->findLocalDeclRef(DepDef))
                            {
                                if (auto VerRes = DepStore->findDeclContentVersion(*LocalRefOpt); VerRes && VerRes->has_value())
                                {
                                    DepVer = **VerRes;
                                }
                            }
                        }
                    }
                    DepItems.emplace_back(DepDef, DepVer);
                }
                QP.writeULEB32(static_cast<std::uint32_t>(DepItems.size()));
                for (const auto& [DepDef, DepVer] : DepItems)
                {
                    State.writeEntityRef(QP, DepDef);
                    QP.writeU64LE(DepVer);
                }
                QP.writeULEB32(static_cast<std::uint32_t>(Probes.size()));
                for (const auto& Probe : Probes)
                {
                    QP.writeLocalRef(State.internString(Probe.TargetModule));
                    QP.writeLocalRef(Probe.ProbedName != core::NAME_None ? State.internString(core::NamePool::instance().text(Probe.ProbedName)) : LocalRef::null());
                    QP.writeFramedString(wire::lookupProbeKindName(Probe.Kind));
                    QP.writeBool(Probe.Found);
                    QP.writeU64LE(Probe.ResultHash);
                }
                std::vector<LocalRef> QFileRefs;
                for (const auto& FR : FileReads)
                {
                    if (const auto FIt = FileDepRefByModAndIdx.find((static_cast<std::uint64_t>(FR.ConsumingModule.Index) << 32U) | static_cast<std::uint64_t>(FR.Index)); FIt != FileDepRefByModAndIdx.end())
                    {
                        QFileRefs.push_back(FIt->second);
                    }
                }
                QP.writeULEB32(static_cast<std::uint32_t>(QFileRefs.size()));
                for (const LocalRef FRef : QFileRefs)
                {
                    QP.writeLocalRef(FRef);
                }
                (void)State.addRecord(MetaSectionKind::Dependencies, MetaRecordKind::QueryResultDepRecord, QP.bytes());
            }
            // Emit ArtifactSymbolDepRecord binding companion artifact to emitted symbol digest & dependent package UUIDs.
            if (!ArtifactRefs.empty())
            {
                RecordPayloadWriter AP;
                AP.writeLocalRef(ArtifactRefs.front());
                AP.writeULEB32(static_cast<std::uint32_t>(Deps.size()));
                for (const PackageMetadataStore* Dep : Deps)
                {
                    AP.writeLocalRef(State.internString(Dep->packageName()));
                    AP.writeUuid(Dep->buildUuid());
                }
                std::vector<std::string> SortedSyms(EmittedRuntimeSyms.begin(), EmittedRuntimeSyms.end());
                std::sort(SortedSyms.begin(), SortedSyms.end());
                AP.writeULEB32(static_cast<std::uint32_t>(SortedSyms.size()));
                for (const auto& SName : SortedSyms)
                {
                    AP.writeLocalRef(State.internString(SName));
                }
                (void)State.addRecord(MetaSectionKind::Dependencies, MetaRecordKind::ArtifactSymbolDepRecord, AP.bytes());
            }
        }

        // Fill Manifest[0] (PackageManifest) matching manifest_lite.cpp byte-for-byte.
        {
            const auto& Target = Session.target();
            const auto& Opts = Session.options();
            RecordPayloadWriter MP;
            MP.writeLocalRef(State.internString(PackageName));
            MP.writeFramedString(Opts.PackageSemVer);
            MP.writeUuid(Publication.buildUuid());
            MP.writeFramedString(core::DefaultInkVersion.toString());
            MP.writeFramedString(CurrentSemanticsVer);
            MP.writeULEB32(CurrentTypeKeyVer);
            MP.writeULEB32(CurrentTableAbiVer);
            MP.writeULEB32(CurrentInkCallAbiVersion);
            MP.writeFramedString(wire::bootstrapModeName(Opts.Mode));
            MP.writeFramedString(target::targetArchName(Target.arch()));
            MP.writeFramedString(target::targetOSName(Target.os()));
            MP.writeFramedString(target::targetBackendName(Target.backend()));
            MP.writeFramedString(Target.abiEnvironment());

            std::vector<std::string> SortedAbiFlags(Target.abiFlags().begin(), Target.abiFlags().end());
            std::sort(SortedAbiFlags.begin(), SortedAbiFlags.end());
            SortedAbiFlags.erase(std::unique(SortedAbiFlags.begin(), SortedAbiFlags.end()), SortedAbiFlags.end());
            MP.writeULEB32(static_cast<std::uint32_t>(SortedAbiFlags.size()));
            for (const auto& Flag : SortedAbiFlags)
            {
                MP.writeFramedString(Flag);
            }

            MP.writeULEB32(static_cast<std::uint32_t>(Target.pointerWidth()));
            MP.writeULEB32(Target.cIntBitWidth());
            MP.writeBool(Target.supportsCVariadic());
            MP.writeULEB128(Target.maxAlignment());
            MP.writeFramedString(target::byteOrderName(Target.byteOrder()));

            const auto& Preproc = Session.preprocEnvDigest();
            MP.writeBool(Preproc.has_value());
            if (Preproc.has_value())
            {
                MP.writeSha256(Preproc->Sha256);
            }

            std::vector<std::pair<std::string, bool>> SortedFeatures(EffectiveFeatures.begin(), EffectiveFeatures.end());
            std::sort(SortedFeatures.begin(), SortedFeatures.end(), [](const auto& A, const auto& B)
                      {
                          return A.first < B.first;
                      });
            MP.writeULEB32(static_cast<std::uint32_t>(SortedFeatures.size()));
            for (const auto& [Name, Val] : SortedFeatures)
            {
                MP.writeFramedString(Name);
                MP.writeBool(Val);
            }

            MP.writeBool(Opts.ComptimeFileRequest.AllowComptimeAbsIo);
            MP.writeBool(Opts.ComptimeFileRequest.AllowComptimeOutsideIo);
            MP.writeLocalRef(State.internString(Opts.PackageRootDir));

            MP.writeULEB32(static_cast<std::uint32_t>(ModuleHeaderRefList.size()));
            for (const LocalRef R : ModuleHeaderRefList)
            {
                MP.writeLocalRef(R);
            }
            MP.writeULEB32(static_cast<std::uint32_t>(DepPackageRefs.size()));
            for (const LocalRef R : DepPackageRefs)
            {
                MP.writeLocalRef(R);
            }
            MP.writeULEB32(static_cast<std::uint32_t>(ArtifactRefs.size()));
            for (const LocalRef R : ArtifactRefs)
            {
                MP.writeLocalRef(R);
            }

            std::optional<sema::ResolvedGlobalAllocator> Alloc;
            if (CompileOutput.Reachability && CompileOutput.Reachability->globalAllocator() && CompileOutput.Reachability->globalAllocator()->DefinedInCurrentPackage)
            {
                Alloc = CompileOutput.Reachability->globalAllocator();
            }
            MP.writeBool(Alloc.has_value());
            if (Alloc.has_value())
            {
                const LocalRef AllocModRef = State.ModuleHeaderRefs.at(Alloc->DeclDef.ModuleIndex);
                MP.writeLocalRef(AllocModRef);
                State.writeEntityRef(MP, Alloc->DeclDef);
                MP.writeLocalRef(State.encodeInstance(Alloc->InstanceKey));
            }

            MP.writeLocalRef(WellKnownRef);

            MP.writeULEB32(static_cast<std::uint32_t>(OdrSummaries.size()));
            for (const auto& [KeyPair, _] : OdrSummaries)
            {
                MP.writeFramedString(KeyPair.first);
                MP.writeFramedBytes(KeyPair.second);
            }
            MP.writeULEB32(static_cast<std::uint32_t>(StartupHostCoverage.size()));
            for (const auto& [HostBytes, OutputCount] : StartupHostCoverage)
            {
                MP.writeFramedBytes(HostBytes);
                MP.writeULEB32(OutputCount);
            }

            State.fillRecord(ManifestSlot, MetaRecordKind::PackageManifest, MP.bytes());
        }

        // Fill any on-the-fly reserved external/builtin DeclHeader slots so no slot remains unfilled at seal.
        std::unordered_map<std::string, std::uint32_t> ExtraFallbackOrdinals;
        for (std::size_t Idx = 0U; Idx < State.ExtraReservedDecls.size(); ++Idx)
        {
            const auto [ExtraDef, ExtraSlot] = State.ExtraReservedDecls[Idx];
            const auto* ExtraHeader = Session.findLoadedDeclHeader(ExtraDef);
            const sema::ModuleId ExtraModId{ExtraDef.ModuleIndex};
            const auto* ExtraMod = Session.getModule(ExtraModId);
            const std::string ModPath = ExtraMod ? std::string(ExtraMod->canonicalPath()) : std::string{};
            const sema::SemDeclKind Kind = ExtraHeader ? ExtraHeader->Kind : sema::SemDeclKind::Attribute;
            const core::Name ExtraName = ExtraHeader ? ExtraHeader->Name : core::NAME_None;
            const hir::DefId HostDecl = ExtraHeader != nullptr ? (ExtraHeader->Origin.HostDeclDef.valid() ? ExtraHeader->Origin.HostDeclDef : (ExtraHeader->Origin.HostInstanceKey != nullptr ? ExtraHeader->OwnerDef : hir::DefId{})) : hir::DefId{};
            const bool HasHost = ExtraHeader != nullptr && HostDecl.valid() && ExtraHeader->Origin.HostInstanceKey != nullptr;

            std::vector<std::uint8_t> StableKey;
            if (ExtraHeader != nullptr)
            {
                if (ExtraHeader->Origin.HostInstanceKey != nullptr)
                {
                    static_cast<void>(State.TypeKeys.prepareInstantiatedStableDeclKeys(ExtraModId, ExtraHeader->Origin.HostInstanceKey));
                }
                StableKey = State.TypeKeys.encodeStableDeclKey(ExtraDef);
            }
            if (StableKey.empty())
            {
                if (HasHost)
                {
                    State.noteError(makeSerError(MetaErrorKind::InvalidRecordPayload, Publication.manifestPath(), "failed to encode canonical StableDeclKey for cross-package instantiated declaration '" + std::string(ExtraName != core::NAME_None ? core::NamePool::instance().text(ExtraName) : std::string_view{"<unnamed>"}) + "' in module '" + ModPath + "'"));
                    continue;
                }
                RecordPayloadWriter PrefixW;
                PrefixW.writeU8(static_cast<std::uint8_t>(CurrentTypeKeyVer));
                PrefixW.writeFramedString(ModPath);
                PrefixW.writeFramedString(wire::semDeclKindName(Kind));
                PrefixW.writeFramedString(ExtraName != core::NAME_None ? core::NamePool::instance().text(ExtraName) : std::string_view{});
                const std::string PrefixKey(reinterpret_cast<const char*>(PrefixW.bytes().data()), PrefixW.bytes().size());
                const std::uint32_t FallbackOrd = ExtraFallbackOrdinals[PrefixKey]++;
                PrefixW.writeULEB32(FallbackOrd);
                StableKey = PrefixW.takeBytes();
            }

            RecordPayloadWriter DP;
            DP.writeFramedBytes(StableKey);
            const bool HasOwner = ExtraHeader != nullptr && ExtraHeader->OwnerDef.valid() && (!ExtraMod || ExtraHeader->OwnerDef != ExtraMod->moduleDef());
            DP.writeBool(HasOwner);
            if (HasOwner)
            {
                State.writeEntityRef(DP, ExtraHeader->OwnerDef);
            }
            DP.writeLocalRef(LocalRef::null());
            DP.writeFramedString(wire::semDeclKindName(Kind));
            DP.writeLocalRef(ExtraName != core::NAME_None ? State.internString(core::NamePool::instance().text(ExtraName)) : LocalRef::null());
            DP.writeFramedString(wire::visibilityWireName(ExtraHeader ? ExtraHeader->Visibility : frontend::ast::VisibilityKind::Public));
            DP.writeBool(ExtraHeader ? ExtraHeader->IsStatic : false);
            DP.writeBool(ExtraHeader ? ExtraHeader->IsComptime : false);
            DP.writeBool(ExtraHeader ? ExtraHeader->IsAsync : false);
            DP.writeBool(ExtraHeader ? ExtraHeader->IsGenerator : false);
            DP.writeBool(ExtraHeader ? ExtraHeader->IsTemplate : false);
            DP.writeBool(ExtraHeader ? ExtraHeader->IsOpaqueFfi : false);
            DP.writeBool(ExtraHeader ? ExtraHeader->IsSynthesized : true);
            DP.writeULEB32(ExtraHeader ? ExtraHeader->ExpandedOrder : 0U);
            DP.writeU64LE(ExtraHeader ? ExtraHeader->InheritedAllowLintMask : 0ULL);
            DP.writeLocalRef(ExtraHeader ? State.internHygiene(ExtraHeader->Hygiene) : LocalRef::null());
            DP.writeLocalRef(ExtraHeader ? State.internHygiene(ExtraHeader->BodyHygiene) : LocalRef::null());
            DP.writeLocalRef(ExtraHeader ? State.internTokenOrigin(ExtraHeader->Origin.Source, ExtraHeader->Origin.Span, ExtraHeader->Origin.KeywordTokenOrdinal, ExtraModId, ExtraHeader->Origin.KeywordOriginModule) : LocalRef::null());
            DP.writeBool(HasHost);
            if (HasHost)
            {
                const sema::ModuleId HostModId = ExtraHeader->Origin.HostDefModule.valid() ? ExtraHeader->Origin.HostDefModule : sema::ModuleId{HostDecl.ModuleIndex};
                const auto* HostMod = Session.getModule(HostModId);
                DP.writeLocalRef(State.internString(HostMod ? HostMod->canonicalPath() : std::string_view{}));
                State.writeEntityRef(DP, HostDecl);
                DP.writeLocalRef(State.encodeInstance(ExtraHeader->Origin.HostInstanceKey));
            }
            DP.writeULEB32(0U);
            DP.writeLocalRef(LocalRef::null());
            DP.writeLocalRef(LocalRef::null());
            DP.writeLocalRef(LocalRef::null());
            const core::Sha256Digest DeclSha = core::sha256(DP.bytes());
            std::uint64_t ContentVer = 0ULL;
            for (std::size_t B = 0U; B < 8U; ++B)
            {
                ContentVer |= static_cast<std::uint64_t>(DeclSha[B]) << (B * 8U);
            }
            if (ContentVer == 0ULL)
            {
                ContentVer = 1ULL;
            }
            DP.writeU64LE(ContentVer);
            State.fillRecord(ExtraSlot, MetaRecordKind::DeclHeader, DP.bytes());
        }

        if (State.FirstError)
        {
            return std::unexpected(std::move(*State.FirstError));
        }

        return Publication.commit(State.Writer, PackageName, Registry);
    }
} // namespace ink::inkmeta
