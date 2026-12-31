#include "ink/toolchain/inspect/abi_differ.h"
#include "metadata_surface_walker.h"

#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/enum_codec.h"
#include "ink/core/support/hex.h"
#include "ink/frontend/context.h"
#include "ink/hir/layout.h"
#include "ink/inkmeta/program_link_verifier.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/types/type_key_encoder.h"
#include "ink/target/target_context.h"
#include "ink/toolchain/formats/json_mini.h"
#include "ink/toolchain/inspect/hir_printer.h"

#include <algorithm>
#include <map>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace ink::toolchain::inspect
{
    namespace
    {
        struct TemplateParamSurface
        {
                std::string Name;
                bool IsTypeParam = true;
                bool IsPack = false;
                bool HasDefault = false;
                std::string ValueParamTypeKey;

                bool operator==(const TemplateParamSurface&) const = default;
        };

        struct FuncSurface
        {
                std::string ModulePath;
                std::string Name;
                bool IsTemplate = false;
                std::vector<TemplateParamSurface> TemplateParams;
                std::string ReceiverTypeKey;
                std::vector<std::string> ParamTypeKeys;
                std::vector<std::string> ParamNames;
                std::vector<bool> ParamAnonymous;
                std::vector<bool> ParamDefaults;
                std::vector<bool> ParamForward;
                std::string ReturnTypeKey;
                hir::AbiKind Abi = hir::AbiKind::Ink;
                bool IsCVariadic = false;
                bool IsNoReturn = false;
                bool IsAsync = false;
                bool IsGenerator = false;
                bool ComptimeCallable = false;
                std::string LinkExportName;
                std::vector<std::uint8_t> PhysicalContract;

                std::string signatureIdentity() const
                {
                    std::ostringstream S;
                    if (IsTemplate)
                    {
                        S << "<" << TemplateParams.size() << ">";
                    }
                    S << ReceiverTypeKey << "(";
                    for (std::size_t I = 0U; I < ParamTypeKeys.size(); ++I)
                    {
                        if (I > 0U)
                        {
                            S << ",";
                        }
                        S << ParamTypeKeys[I];
                    }
                    S << ")->" << ReturnTypeKey;
                    return std::move(S).str();
                }
        };

        struct VarSurface
        {
                std::string ModulePath;
                std::string Name;
                std::string TypeKey;
                bool IsConst = false;
        };

        struct FieldSurface
        {
                std::string Name;
                std::string TypeKey;
                std::uint64_t ByteOffset = 0;
                std::uint64_t ByteSize = 0;
                std::uint64_t EffectiveAlign = 1;
                bool IsConst = false;
                bool IsRef = false;
                bool IsMutable = false;
                bool IsPublic = false;

                bool operator==(const FieldSurface&) const = default;
        };

        struct NominalSurface
        {
                std::string ModulePath;
                std::string Name;
                sema::SemDeclKind Kind = sema::SemDeclKind::Struct;
                bool IsTemplate = false;
                std::vector<TemplateParamSurface> TemplateParams;
                std::uint64_t ByteSize = 0;
                std::uint64_t ByteAlign = 1;
                std::uint64_t RequiredAlign = 1;
                bool IsPacked = false;
                bool IsReprC = false;
                bool IsUnion = false;
                std::string BaseClassKey;
                std::vector<std::string> DirectParentInterfaceKeys;
                std::string EnumStorageKey;
                std::vector<std::pair<std::string, std::uint64_t>> EnumVariants;
                std::vector<FieldSurface> Fields;
                std::vector<std::string> VTableSlotKeys;
                std::vector<std::string> InterfaceMethodSlotKeys;
                std::map<std::string, std::vector<std::string>> ITableSlotKeys;
        };

        struct ExportSymbolSurface
        {
                std::string FinalName;
                inkmeta::RuntimeSymbolKind SymbolKind = inkmeta::RuntimeSymbolKind::Function;
                std::string TypeKeyHex;
                std::optional<bool> IsReadonly;
                std::uint64_t ByteSize = 0;
                std::uint64_t ByteAlign = 0;
                std::vector<std::uint8_t> PhysicalContract;
        };

        struct PackageSurface
        {
                std::map<std::string, std::vector<FuncSurface>> PublicFunctions; // key: "module.name"
                std::map<std::string, VarSurface> PublicVars;                    // key: "module.name"
                std::map<std::string, NominalSurface> PublicNominals;            // key: "module.name"
                std::map<std::string, ExportSymbolSurface> ExplicitExports;      // key: FinalName
        };

        std::expected<PackageSurface, inkmeta::MetaError> extractSurface(inkmeta::PackageStoreRegistry& Registry, inkmeta::PackageMetadataStore& Store)
        {
            if (auto Wired = Registry.wireAndVerifyAllDependencies(); !Wired)
            {
                return std::unexpected(std::move(Wired.error()));
            }
            if (auto StructOk = Store.verifyAllRecordsStructure(); !StructOk)
            {
                return std::unexpected(std::move(StructOk.error()));
            }

            const target::TargetContext Target = inkmeta::targetFromManifest(Store.manifest());
            PackageSurface Surface;

            // 1. Recover physical contracts for all runtime symbols first (recoverPhysicalContract creates its own isolated session).
            auto RuntimeSyms = Store.readAllRuntimeSymbols();
            if (!RuntimeSyms)
            {
                return std::unexpected(std::move(RuntimeSyms.error()));
            }
            std::unordered_map<std::string, std::vector<std::uint8_t>> ContractByMangled;
            for (const auto& Sym : *RuntimeSyms)
            {
                auto ContractRes = inkmeta::ProgramLinkVerifier::recoverPhysicalContract(Store, Sym.RecordRef, Target);
                if (ContractRes)
                {
                    ContractByMangled[Sym.MangledSymbolName] = std::move(*ContractRes);
                }
            }

            // 2. Attach all packages ONCE into a clean SemaSession for surface & layout inspection.
            auto InspRes = inkmeta::MetadataInspectionSession::open(Registry, Store, Target);
            if (!InspRes)
            {
                return std::unexpected(std::move(InspRes.error()));
            }
            sema::SemaSession& Session = InspRes->session();

            sema::TypeKeyEncoder KeyEnc(Session);
            const auto EncodeTypeHex = [&](hir::TypeId T) -> std::string
            {
                if (!T.valid())
                {
                    return {};
                }
                return core::toLowerHex(KeyEnc.encodeType(T).Bytes);
            };

            const auto EnsureHydratedLayout = [&](hir::TypeId T) -> const hir::TypeLayout*
            {
                if (!T.valid())
                {
                    return nullptr;
                }
                if (const auto* Existing = Session.findComputedLayout(T); Existing != nullptr)
                {
                    return Existing;
                }
                if (auto Dec = Store.decodeOrGetLayoutForType(Session, T); Dec.has_value() && *Dec != nullptr)
                {
                    return *Dec;
                }
                for (const auto& DepStore : Registry.stores())
                {
                    if (DepStore.get() == &Store)
                    {
                        continue;
                    }
                    if (auto Dec = DepStore->decodeOrGetLayoutForType(Session, T); Dec.has_value() && *Dec != nullptr)
                    {
                        return *Dec;
                    }
                }
                return Session.findComputedLayout(T);
            };

            const auto ExtractTemplateParams = [&](sema::ModuleInterface& Mod, hir::DefId Def) -> std::vector<TemplateParamSurface>
            {
                std::vector<TemplateParamSurface> Params;
                if (auto SkelRes = Mod.loadTemplateSkeleton(Def); SkelRes.has_value() && *SkelRes != nullptr)
                {
                    for (const auto& P : (*SkelRes)->Params)
                    {
                        TemplateParamSurface Ps;
                        Ps.Name = P.Name != core::NAME_None ? std::string(core::NamePool::instance().text(P.Name)) : "";
                        Ps.IsTypeParam = P.IsTypeParam;
                        Ps.IsPack = P.IsPack;
                        Ps.HasDefault = P.HasDefault;
                        if (!P.IsTypeParam && P.ResolvedValueParamType.valid())
                        {
                            Ps.ValueParamTypeKey = EncodeTypeHex(P.ResolvedValueParamType);
                        }
                        Params.push_back(std::move(Ps));
                    }
                }
                return Params;
            };

            const auto EncodeLogicalMethodSlot = [&](hir::DefId MethodDef, const hir::MonomorphKey* Instance) -> std::string
            {
                if (!MethodDef.valid())
                {
                    return "<invalid>";
                }
                auto* MethodMod = Session.getModule(sema::ModuleId{MethodDef.ModuleIndex});
                const sema::SemDeclHeader* MethodHdr = Session.findLoadedDeclHeader(MethodDef);
                if (MethodHdr == nullptr && MethodMod != nullptr)
                {
                    if (auto Loaded = MethodMod->loadDeclHeader(MethodDef); Loaded.has_value())
                    {
                        MethodHdr = *Loaded;
                    }
                }
                const std::string MethodName = (MethodHdr != nullptr && MethodHdr->Name != core::NAME_None) ? std::string(core::NamePool::instance().text(MethodHdr->Name)) : "<anon>";
                const sema::SemFunctionDetail* FnDetail = Session.findFunctionDetail(MethodDef, Instance);
                if (FnDetail == nullptr && MethodMod != nullptr)
                {
                    if (auto Loaded = MethodMod->loadFunctionDetail(MethodDef, Instance); Loaded.has_value())
                    {
                        FnDetail = *Loaded;
                    }
                }
                std::ostringstream Out;
                Out << MethodName;
                if (MethodHdr != nullptr)
                {
                    Out << "[async=" << (MethodHdr->IsAsync ? 1 : 0) << ",gen=" << (MethodHdr->IsGenerator ? 1 : 0) << "]";
                }
                if (FnDetail != nullptr)
                {
                    Out << "(";
                    for (std::size_t I = 0U; I < FnDetail->Signature.CanonicalSig.Params.size(); ++I)
                    {
                        if (I > 0U)
                        {
                            Out << ",";
                        }
                        Out << EncodeTypeHex(FnDetail->Signature.CanonicalSig.Params[I].Type);
                    }
                    Out << ")->" << EncodeTypeHex(FnDetail->Signature.CanonicalSig.ReturnType) << "|abi=" << static_cast<int>(FnDetail->Signature.CanonicalSig.Abi) << "|var=" << (FnDetail->Signature.CanonicalSig.IsCVariadic ? 1 : 0) << "|nr=" << (FnDetail->IsNoReturn ? 1 : 0);
                }
                return std::move(Out).str();
            };

            std::unordered_map<hir::DefId, std::vector<std::uint8_t>, hir::DefIdHash> ContractByDef;
            for (const auto& Sym : *RuntimeSyms)
            {
                if (const auto CIt = ContractByMangled.find(Sym.MangledSymbolName); CIt != ContractByMangled.end() && (!Sym.InstanceRef.has_value() || !Sym.InstanceRef->isValid()))
                {
                    if (auto ResolvedDef = Store.resolveWireEntityRef(Session, Sym.Entity); ResolvedDef.has_value() && ResolvedDef->valid())
                    {
                        ContractByDef.try_emplace(*ResolvedDef, CIt->second);
                    }
                }
                if (Sym.FfiDirection == inkmeta::RuntimeFfiDirection::Export)
                {
                    ExportSymbolSurface Exp;
                    Exp.FinalName = Sym.MangledSymbolName;
                    Exp.SymbolKind = Sym.SymbolKind;
                    Exp.IsReadonly = Sym.IsReadonly;
                    if (const auto CIt = ContractByMangled.find(Sym.MangledSymbolName); CIt != ContractByMangled.end())
                    {
                        Exp.PhysicalContract = CIt->second;
                    }
                    if (Sym.SymbolTypeRef.isValid())
                    {
                        if (auto Ty = Store.decodeOrGetType(Session, Sym.SymbolTypeRef); Ty.has_value())
                        {
                            Exp.TypeKeyHex = EncodeTypeHex(*Ty);
                            if (const auto* Layout = EnsureHydratedLayout(*Ty); Layout != nullptr)
                            {
                                Exp.ByteSize = Layout->ByteSize;
                                Exp.ByteAlign = Layout->ByteAlign;
                            }
                            else if (const auto Prim = hir::primitiveLayout(Session.typeTable(), Session.typeTable().get(*Ty), Target); Prim.has_value())
                            {
                                Exp.ByteSize = Prim->first;
                                Exp.ByteAlign = Prim->second;
                            }
                        }
                    }
                    Surface.ExplicitExports[Exp.FinalName] = std::move(Exp);
                }
            }

            auto WalkRes = detail::forEachPackageExportedDecl(Session, Store, std::nullopt, false, [&](sema::ModuleInterface& Mod, hir::DefId Def, const sema::SemDeclHeader* Hdr) -> std::expected<void, inkmeta::MetaError>
                                                              {
                                                                  if (Hdr == nullptr || Hdr->Visibility != frontend::ast::VisibilityKind::Public)
                                                                  {
                                                                      return {};
                                                                  }
                                                                  const std::string Name = Hdr->Name != core::NAME_None ? std::string(core::NamePool::instance().text(Hdr->Name)) : "<anon>";
                                                                  const std::string Key = std::string(Mod.canonicalPath()) + "." + Name;

                                                                  if (Hdr->Kind == sema::SemDeclKind::Function)
                                                                  {
                                                                      FuncSurface Fs;
                                                                      Fs.ModulePath = std::string(Mod.canonicalPath());
                                                                      Fs.Name = Name;
                                                                      Fs.IsTemplate = Hdr->IsTemplate;
                                                                      Fs.IsAsync = Hdr->IsAsync;
                                                                      Fs.IsGenerator = Hdr->IsGenerator;
                                                                      if (Hdr->IsTemplate)
                                                                      {
                                                                          Fs.TemplateParams = ExtractTemplateParams(Mod, Def);
                                                                      }
                                                                      auto FnRes = Mod.loadFunctionDetail(Def);
                                                                      if (!FnRes || *FnRes == nullptr)
                                                                      {
                                                                          if (Hdr->IsTemplate)
                                                                          {
                                                                              Surface.PublicFunctions[Key].push_back(std::move(Fs));
                                                                          }
                                                                          return {};
                                                                      }
                                                                      const auto* Fn = *FnRes;
                                                                      Fs.ReceiverTypeKey = EncodeTypeHex(Fn->Signature.CanonicalSig.ReceiverType);
                                                                      Fs.ReturnTypeKey = EncodeTypeHex(Fn->Signature.CanonicalSig.ReturnType);
                                                                      Fs.Abi = Fn->Signature.CanonicalSig.Abi;
                                                                      Fs.IsCVariadic = Fn->Signature.CanonicalSig.IsCVariadic;
                                                                      Fs.IsNoReturn = Fn->IsNoReturn;
                                                                      Fs.ComptimeCallable = Hdr->supportsComptimeCall(Fs.Abi, false);
                                                                      if (Hdr->DecodedAttrs != nullptr && Hdr->DecodedAttrs->IsLinkExport && Hdr->DecodedAttrs->ExplicitLinkSymbol.has_value())
                                                                      {
                                                                          Fs.LinkExportName = *Hdr->DecodedAttrs->ExplicitLinkSymbol;
                                                                          if (const auto It = ContractByMangled.find(Fs.LinkExportName); It != ContractByMangled.end())
                                                                          {
                                                                              Fs.PhysicalContract = It->second;
                                                                          }
                                                                      }
                                                                      if (Fs.PhysicalContract.empty())
                                                                      {
                                                                          if (const auto It = ContractByDef.find(Def); It != ContractByDef.end())
                                                                          {
                                                                              Fs.PhysicalContract = It->second;
                                                                          }
                                                                      }
                                                                      for (const auto& P : Fn->Signature.Params)
                                                                      {
                                                                          Fs.ParamTypeKeys.push_back(EncodeTypeHex(P.Type));
                                                                          Fs.ParamNames.push_back(P.Name != core::NAME_None ? std::string(core::NamePool::instance().text(P.Name)) : "");
                                                                          Fs.ParamAnonymous.push_back(P.IsAnonymous);
                                                                          Fs.ParamDefaults.push_back(P.DefaultAst != nullptr);
                                                                          Fs.ParamForward.push_back(P.IsForward);
                                                                      }
                                                                      if (Fs.ParamTypeKeys.empty() && !Fn->Signature.CanonicalSig.Params.empty())
                                                                      {
                                                                          for (const auto& P : Fn->Signature.CanonicalSig.Params)
                                                                          {
                                                                              Fs.ParamTypeKeys.push_back(EncodeTypeHex(P.Type));
                                                                              Fs.ParamNames.emplace_back();
                                                                              Fs.ParamAnonymous.push_back(true);
                                                                              Fs.ParamDefaults.push_back(false);
                                                                              Fs.ParamForward.push_back(false);
                                                                          }
                                                                      }
                                                                      Surface.PublicFunctions[Key].push_back(std::move(Fs));
                                                                  }
                                                                  else if (Hdr->Kind == sema::SemDeclKind::GlobalVar)
                                                                  {
                                                                      auto VarRes = Mod.loadVarDetail(Def);
                                                                      if (!VarRes || *VarRes == nullptr)
                                                                      {
                                                                          return {};
                                                                      }
                                                                      const auto* Var = *VarRes;
                                                                      VarSurface Vs;
                                                                      Vs.ModulePath = std::string(Mod.canonicalPath());
                                                                      Vs.Name = Name;
                                                                      Vs.TypeKey = EncodeTypeHex(Var->Type);
                                                                      Vs.IsConst = (Var->Mutability == frontend::ast::MutabilityKind::Const);
                                                                      Surface.PublicVars[Key] = std::move(Vs);
                                                                  }
                                                                  else if (detail::isInspectableNominalKind(Hdr->Kind))
                                                                  {
                                                                      NominalSurface Ns;
                                                                      Ns.ModulePath = std::string(Mod.canonicalPath());
                                                                      Ns.Name = Name;
                                                                      Ns.Kind = Hdr->Kind;
                                                                      Ns.IsTemplate = Hdr->IsTemplate;
                                                                      if (Hdr->IsTemplate)
                                                                      {
                                                                          Ns.TemplateParams = ExtractTemplateParams(Mod, Def);
                                                                      }
                                                                      if (!Hdr->IsTemplate)
                                                                      {
                                                                          const hir::TypeId NomTy = detail::internNominalForInspection(Session, Def, Hdr->Kind);
                                                                          if (auto LayoutRes = Mod.loadTypeLayout(NomTy); LayoutRes && *LayoutRes != nullptr)
                                                                          {
                                                                              const auto* Layout = *LayoutRes;
                                                                              Ns.ByteSize = Layout->ByteSize;
                                                                              Ns.ByteAlign = Layout->ByteAlign;
                                                                              Ns.RequiredAlign = Layout->RequiredAlign;
                                                                              Ns.IsPacked = Layout->IsPacked;
                                                                              Ns.IsReprC = Layout->IsReprC;
                                                                              Ns.IsUnion = Layout->IsUnion;
                                                                              Ns.EnumStorageKey = EncodeTypeHex(Layout->EnumStorageType);
                                                                              for (const auto& F : Layout->Fields)
                                                                              {
                                                                                  FieldSurface Fl;
                                                                                  Fl.Name = F.Name != core::NAME_None ? std::string(core::NamePool::instance().text(F.Name)) : "";
                                                                                  Fl.TypeKey = EncodeTypeHex(F.FieldType);
                                                                                  Fl.ByteOffset = F.ByteOffset;
                                                                                  Fl.ByteSize = F.ByteSize;
                                                                                  Fl.EffectiveAlign = F.EffectiveAlign;
                                                                                  Fl.IsConst = F.IsConst;
                                                                                  Fl.IsRef = F.IsRef;
                                                                                  Fl.IsMutable = F.IsMutableAttr;
                                                                                  if (auto FHdrRes = Mod.loadDeclHeader(F.FieldDef); FHdrRes && *FHdrRes != nullptr)
                                                                                  {
                                                                                      Fl.IsPublic = ((*FHdrRes)->Visibility == frontend::ast::VisibilityKind::Public);
                                                                                  }
                                                                                  Ns.Fields.push_back(std::move(Fl));
                                                                              }
                                                                          }
                                                                          const hir::NominalTypeInfo* NomInfo = nullptr;
                                                                          if (auto InfoRes = Mod.loadNominalTypeInfo(NomTy); InfoRes && *InfoRes != nullptr)
                                                                          {
                                                                              NomInfo = *InfoRes;
                                                                              Ns.BaseClassKey = EncodeTypeHex(NomInfo->DirectBaseType);
                                                                              for (const hir::TypeId Iface : NomInfo->DirectParentInterfaces)
                                                                              {
                                                                                  Ns.DirectParentInterfaceKeys.push_back(EncodeTypeHex(Iface));
                                                                              }
                                                                              for (const auto& V : NomInfo->EnumVariants)
                                                                              {
                                                                                  Ns.EnumVariants.emplace_back(V.Name != core::NAME_None ? std::string(core::NamePool::instance().text(V.Name)) : "", V.DiscriminantBits);
                                                                              }
                                                                              if (Ns.Fields.empty())
                                                                              {
                                                                                  for (const auto& F : NomInfo->Fields)
                                                                                  {
                                                                                      FieldSurface Fl;
                                                                                      Fl.Name = F.Name != core::NAME_None ? std::string(core::NamePool::instance().text(F.Name)) : "";
                                                                                      Fl.TypeKey = EncodeTypeHex(F.FieldType);
                                                                                      Fl.EffectiveAlign = F.ExplicitAlign;
                                                                                      Fl.IsConst = F.IsConst;
                                                                                      Fl.IsRef = F.IsRef;
                                                                                      Fl.IsMutable = F.IsMutableAttr;
                                                                                      if (auto FHdrRes = Mod.loadDeclHeader(F.FieldDef); FHdrRes && *FHdrRes != nullptr)
                                                                                      {
                                                                                          Fl.IsPublic = ((*FHdrRes)->Visibility == frontend::ast::VisibilityKind::Public);
                                                                                      }
                                                                                      Ns.Fields.push_back(std::move(Fl));
                                                                                  }
                                                                              }
                                                                          }
                                                                          if (Hdr->Kind == sema::SemDeclKind::Class)
                                                                          {
                                                                              if (auto VtRes = Mod.loadClassVTable(NomTy); VtRes && *VtRes != nullptr)
                                                                              {
                                                                                  for (const auto& Slot : (*VtRes)->MethodSlots)
                                                                                  {
                                                                                      Ns.VTableSlotKeys.push_back(EncodeLogicalMethodSlot(Slot.MethodDef, Slot.InstanceKey));
                                                                                  }
                                                                              }
                                                                          }
                                                                          if (Hdr->Kind == sema::SemDeclKind::Interface)
                                                                          {
                                                                              if (auto ShapeRes = Mod.loadDeclShape(Def, nullptr); ShapeRes && *ShapeRes != nullptr)
                                                                              {
                                                                                  for (const hir::DefId MemberDef : (*ShapeRes)->OrderedDecls)
                                                                                  {
                                                                                      if (auto MHdr = Mod.loadDeclHeader(MemberDef); MHdr && *MHdr != nullptr && (*MHdr)->Kind == sema::SemDeclKind::Function)
                                                                                      {
                                                                                          Ns.InterfaceMethodSlotKeys.push_back(EncodeLogicalMethodSlot(MemberDef, nullptr));
                                                                                      }
                                                                                  }
                                                                              }
                                                                          }
                                                                          if (NomInfo != nullptr)
                                                                          {
                                                                              for (const hir::TypeId Iface : NomInfo->DirectParentInterfaces)
                                                                              {
                                                                                  if (auto ItRes = Mod.loadInterfaceTable(NomTy, Iface); ItRes && *ItRes != nullptr)
                                                                                  {
                                                                                      std::vector<std::string> Slots;
                                                                                      for (const auto& Entry : (*ItRes)->MethodImplSlots)
                                                                                      {
                                                                                          Slots.push_back(EncodeLogicalMethodSlot(Entry.ImplMethod.MethodDef, Entry.ImplMethod.InstanceKey));
                                                                                      }
                                                                                      Ns.ITableSlotKeys[EncodeTypeHex(Iface)] = std::move(Slots);
                                                                                  }
                                                                              }
                                                                          }
                                                                      }
                                                                      Surface.PublicNominals[Key] = std::move(Ns);
                                                                  }
                                                                  return {};
                                                              });
            if (!WalkRes)
            {
                return std::unexpected(std::move(WalkRes.error()));
            }

            return Surface;
        }
        constexpr core::EnumEntry<AbiDiffEntry::Impact> ImpactTable[] = {
            {AbiDiffEntry::Impact::None, "none"},
            {AbiDiffEntry::Impact::Addition, "addition"},
            {AbiDiffEntry::Impact::Changed, "changed"},
            {AbiDiffEntry::Impact::Breaking, "breaking"},
        };

        static_assert(core::hasUniqueEnumNames(ImpactTable));
    } // namespace

    std::string_view impactName(AbiDiffEntry::Impact Value) noexcept
    {
        return core::lookupEnumName(ImpactTable, Value, "none");
    }

    std::expected<std::vector<AbiDiffEntry>, inkmeta::MetaError> AbiSurfaceDiffer::compare(inkmeta::PackageStoreRegistry& BaselineRegistry, inkmeta::PackageMetadataStore& Baseline, inkmeta::PackageStoreRegistry& CandidateRegistry, inkmeta::PackageMetadataStore& Candidate)
    {
        auto BaseSurf = extractSurface(BaselineRegistry, Baseline);
        if (!BaseSurf)
        {
            return std::unexpected(std::move(BaseSurf.error()));
        }
        auto CandSurf = extractSurface(CandidateRegistry, Candidate);
        if (!CandSurf)
        {
            return std::unexpected(std::move(CandSurf.error()));
        }

        std::vector<AbiDiffEntry> Diffs;
        using Impact = AbiDiffEntry::Impact;

        // 1. Compare explicit FFI exports (covers hidden/non-public data & function exports too!).
        for (const auto& [SymName, OldExp] : BaseSurf->ExplicitExports)
        {
            const auto It = CandSurf->ExplicitExports.find(SymName);
            if (It == CandSurf->ExplicitExports.end())
            {
                Diffs.push_back({Impact::None, Impact::Breaking, "", SymName, "explicitly exported symbol removed"});
                continue;
            }
            const auto& NewExp = It->second;
            if (OldExp.SymbolKind != NewExp.SymbolKind)
            {
                Diffs.push_back({Impact::None, Impact::Breaking, "", SymName, "exported symbol kind changed from " + std::string(inkmeta::runtimeSymbolKindName(OldExp.SymbolKind)) + " to " + std::string(inkmeta::runtimeSymbolKindName(NewExp.SymbolKind))});
            }
            else if (OldExp.TypeKeyHex != NewExp.TypeKeyHex || OldExp.IsReadonly != NewExp.IsReadonly || OldExp.ByteSize != NewExp.ByteSize || OldExp.ByteAlign != NewExp.ByteAlign || OldExp.PhysicalContract != NewExp.PhysicalContract)
            {
                Diffs.push_back({Impact::None, Impact::Breaking, "", SymName, "exported symbol ABI contract, type, readonly, or alignment changed"});
            }
        }
        for (const auto& [SymName, NewExp] : CandSurf->ExplicitExports)
        {
            if (!BaseSurf->ExplicitExports.contains(SymName))
            {
                Diffs.push_back({Impact::None, Impact::Addition, "", SymName, "explicitly exported symbol added"});
            }
        }

        // 2. Compare public variables.
        for (const auto& [Key, OldVar] : BaseSurf->PublicVars)
        {
            const auto It = CandSurf->PublicVars.find(Key);
            if (It == CandSurf->PublicVars.end())
            {
                Diffs.push_back({Impact::Breaking, Impact::Breaking, OldVar.ModulePath, OldVar.Name, "public variable removed"});
                continue;
            }
            const auto& NewVar = It->second;
            if (OldVar.TypeKey != NewVar.TypeKey)
            {
                Diffs.push_back({Impact::Breaking, Impact::Breaking, OldVar.ModulePath, OldVar.Name, "public variable type changed"});
            }
            else if (!OldVar.IsConst && NewVar.IsConst)
            {
                Diffs.push_back({Impact::Breaking, Impact::None, OldVar.ModulePath, OldVar.Name, "public variable tightened from mutable to readonly"});
            }
            else if (OldVar.IsConst && !NewVar.IsConst)
            {
                Diffs.push_back({Impact::Changed, Impact::None, OldVar.ModulePath, OldVar.Name, "public variable changed from readonly to mutable"});
            }
        }
        for (const auto& [Key, NewVar] : CandSurf->PublicVars)
        {
            if (!BaseSurf->PublicVars.contains(Key))
            {
                Diffs.push_back({Impact::Addition, Impact::Addition, NewVar.ModulePath, NewVar.Name, "public variable added"});
            }
        }

        // 3. Compare public functions & overloads.
        for (const auto& [Key, OldList] : BaseSurf->PublicFunctions)
        {
            const auto It = CandSurf->PublicFunctions.find(Key);
            if (It == CandSurf->PublicFunctions.end())
            {
                for (const auto& OldFn : OldList)
                {
                    Diffs.push_back({Impact::Breaking, Impact::Breaking, OldFn.ModulePath, OldFn.Name, "public function removed"});
                }
                continue;
            }
            const auto& NewList = It->second;
            std::vector<bool> MatchedNew(NewList.size(), false);
            for (const auto& OldFn : OldList)
            {
                std::size_t BestIdx = NewList.size();
                for (std::size_t J = 0U; J < NewList.size(); ++J)
                {
                    if (!MatchedNew[J] && NewList[J].signatureIdentity() == OldFn.signatureIdentity())
                    {
                        BestIdx = J;
                        break;
                    }
                }
                if (BestIdx == NewList.size() && OldList.size() == 1U && NewList.size() == 1U && !MatchedNew[0U])
                {
                    BestIdx = 0U;
                }
                if (BestIdx == NewList.size())
                {
                    Diffs.push_back({Impact::Breaking, Impact::Breaking, OldFn.ModulePath, OldFn.Name, "public function overload removed"});
                    continue;
                }
                MatchedNew[BestIdx] = true;
                const auto& NewFn = NewList[BestIdx];
                const bool SigChanged = (OldFn.IsTemplate != NewFn.IsTemplate || OldFn.ReceiverTypeKey != NewFn.ReceiverTypeKey || OldFn.ParamTypeKeys != NewFn.ParamTypeKeys || OldFn.ReturnTypeKey != NewFn.ReturnTypeKey || OldFn.Abi != NewFn.Abi || OldFn.IsCVariadic != NewFn.IsCVariadic || OldFn.IsNoReturn != NewFn.IsNoReturn || OldFn.IsAsync != NewFn.IsAsync || OldFn.IsGenerator != NewFn.IsGenerator || OldFn.ParamForward != NewFn.ParamForward);
                const bool LinkChanged = (OldFn.LinkExportName != NewFn.LinkExportName || (!OldFn.PhysicalContract.empty() && OldFn.PhysicalContract != NewFn.PhysicalContract));
                if (SigChanged || LinkChanged)
                {
                    Diffs.push_back({SigChanged ? Impact::Breaking : Impact::None, Impact::Breaking, OldFn.ModulePath, OldFn.Name, (OldFn.IsAsync != NewFn.IsAsync || OldFn.IsGenerator != NewFn.IsGenerator) ? "function coroutine ABI (async/generator) changed" : "function signature or physical ABI contract changed"});
                    continue;
                }
                if (OldFn.TemplateParams != NewFn.TemplateParams)
                {
                    const bool BreakingTemplate = (OldFn.TemplateParams.size() != NewFn.TemplateParams.size()) || [&]()
                    {
                        for (std::size_t T = 0U; T < OldFn.TemplateParams.size(); ++T)
                        {
                            const auto& O = OldFn.TemplateParams[T];
                            const auto& N = NewFn.TemplateParams[T];
                            if (O.IsTypeParam != N.IsTypeParam || O.IsPack != N.IsPack || O.ValueParamTypeKey != N.ValueParamTypeKey || O.Name != N.Name || (O.HasDefault && !N.HasDefault))
                            {
                                return true;
                            }
                        }
                        return false;
                    }();
                    Diffs.push_back({BreakingTemplate ? Impact::Breaking : Impact::Changed, Impact::None, OldFn.ModulePath, OldFn.Name, "function template parameter list or defaults changed"});
                }
                bool SourceOnlyBreak = false;
                std::string Reason;
                for (std::size_t P = 0U; P < OldFn.ParamNames.size() && P < NewFn.ParamNames.size(); ++P)
                {
                    if (!OldFn.ParamAnonymous[P] && (NewFn.ParamAnonymous[P] || OldFn.ParamNames[P] != NewFn.ParamNames[P]))
                    {
                        SourceOnlyBreak = true;
                        Reason = "named parameter '" + OldFn.ParamNames[P] + "' renamed or anonymized";
                        break;
                    }
                    if (OldFn.ParamDefaults[P] && !NewFn.ParamDefaults[P])
                    {
                        SourceOnlyBreak = true;
                        Reason = "default argument removed from parameter " + std::to_string(P);
                        break;
                    }
                }
                if (!SourceOnlyBreak && OldFn.ComptimeCallable && !NewFn.ComptimeCallable)
                {
                    SourceOnlyBreak = true;
                    Reason = "lost cross-package comptime callability";
                }
                if (SourceOnlyBreak)
                {
                    Diffs.push_back({Impact::Breaking, Impact::None, OldFn.ModulePath, OldFn.Name, std::move(Reason)});
                }
            }
            for (std::size_t J = 0U; J < NewList.size(); ++J)
            {
                if (!MatchedNew[J])
                {
                    Diffs.push_back({Impact::Addition, Impact::Addition, NewList[J].ModulePath, NewList[J].Name, "public function overload added"});
                }
            }
        }
        for (const auto& [Key, NewList] : CandSurf->PublicFunctions)
        {
            if (!BaseSurf->PublicFunctions.contains(Key))
            {
                for (const auto& NewFn : NewList)
                {
                    Diffs.push_back({Impact::Addition, Impact::Addition, NewFn.ModulePath, NewFn.Name, "public function added"});
                }
            }
        }

        // 4. Compare public nominal types (layouts, fields, enums, inheritance, vtables, ordered direct parent interfaces).
        for (const auto& [Key, OldNom] : BaseSurf->PublicNominals)
        {
            const auto It = CandSurf->PublicNominals.find(Key);
            if (It == CandSurf->PublicNominals.end())
            {
                Diffs.push_back({Impact::Breaking, Impact::Breaking, OldNom.ModulePath, OldNom.Name, "public type removed"});
                continue;
            }
            const auto& NewNom = It->second;
            if (OldNom.Kind != NewNom.Kind || OldNom.IsTemplate != NewNom.IsTemplate)
            {
                Diffs.push_back({Impact::Breaking, Impact::Breaking, OldNom.ModulePath, OldNom.Name, "type kind or template status changed"});
                continue;
            }
            if (OldNom.TemplateParams != NewNom.TemplateParams)
            {
                const bool BreakingTemplate = (OldNom.TemplateParams.size() != NewNom.TemplateParams.size()) || [&]()
                {
                    for (std::size_t T = 0U; T < OldNom.TemplateParams.size(); ++T)
                    {
                        const auto& O = OldNom.TemplateParams[T];
                        const auto& N = NewNom.TemplateParams[T];
                        if (O.IsTypeParam != N.IsTypeParam || O.IsPack != N.IsPack || O.ValueParamTypeKey != N.ValueParamTypeKey || O.Name != N.Name || (O.HasDefault && !N.HasDefault))
                        {
                            return true;
                        }
                    }
                    return false;
                }();
                Diffs.push_back({BreakingTemplate ? Impact::Breaking : Impact::Changed, Impact::None, OldNom.ModulePath, OldNom.Name, "type template parameter list or defaults changed"});
            }
            if (OldNom.ByteSize != NewNom.ByteSize || OldNom.ByteAlign != NewNom.ByteAlign || OldNom.RequiredAlign != NewNom.RequiredAlign || OldNom.IsPacked != NewNom.IsPacked || OldNom.IsReprC != NewNom.IsReprC)
            {
                Diffs.push_back({Impact::None, Impact::Breaking, OldNom.ModulePath, OldNom.Name, "type layout size, alignment, or representation changed"});
            }
            if (OldNom.BaseClassKey != NewNom.BaseClassKey)
            {
                Diffs.push_back({Impact::Breaking, Impact::Breaking, OldNom.ModulePath, OldNom.Name, "base class changed"});
            }
            if (OldNom.DirectParentInterfaceKeys != NewNom.DirectParentInterfaceKeys)
            {
                bool LostParent = false;
                for (const std::string& OldParent : OldNom.DirectParentInterfaceKeys)
                {
                    if (!std::ranges::contains(NewNom.DirectParentInterfaceKeys, OldParent))
                    {
                        LostParent = true;
                        break;
                    }
                }
                Diffs.push_back({LostParent ? Impact::Breaking : Impact::Changed, Impact::Breaking, OldNom.ModulePath, OldNom.Name, LostParent ? "direct parent interface removed" : "ordered direct parent interface list changed"});
            }
            if (OldNom.InterfaceMethodSlotKeys != NewNom.InterfaceMethodSlotKeys)
            {
                Diffs.push_back({Impact::Breaking, Impact::Breaking, OldNom.ModulePath, OldNom.Name, "interface method table slots changed"});
            }
            if (OldNom.EnumStorageKey != NewNom.EnumStorageKey || OldNom.EnumVariants != NewNom.EnumVariants)
            {
                Diffs.push_back({Impact::Breaking, Impact::Breaking, OldNom.ModulePath, OldNom.Name, "enum storage type or variant discriminants changed"});
            }
            if (OldNom.Fields != NewNom.Fields)
            {
                bool PublicFieldBreak = false;
                for (const auto& OldF : OldNom.Fields)
                {
                    if (!OldF.IsPublic)
                    {
                        continue;
                    }
                    const auto FIt = std::ranges::find(NewNom.Fields, OldF.Name, &FieldSurface::Name);
                    if (FIt == NewNom.Fields.end() || !FIt->IsPublic || FIt->TypeKey != OldF.TypeKey || FIt->IsRef != OldF.IsRef || (!OldF.IsConst && FIt->IsConst))
                    {
                        PublicFieldBreak = true;
                        break;
                    }
                }
                Diffs.push_back({PublicFieldBreak ? Impact::Breaking : Impact::None, Impact::Breaking, OldNom.ModulePath, OldNom.Name, "type field layout or field signatures changed"});
            }
            if (OldNom.VTableSlotKeys != NewNom.VTableSlotKeys)
            {
                Diffs.push_back({Impact::None, Impact::Breaking, OldNom.ModulePath, OldNom.Name, "class vtable slot layout changed"});
            }
            if (OldNom.ITableSlotKeys != NewNom.ITableSlotKeys)
            {
                Diffs.push_back({Impact::None, Impact::Breaking, OldNom.ModulePath, OldNom.Name, "static interface table slots changed"});
            }
        }
        for (const auto& [Key, NewNom] : CandSurf->PublicNominals)
        {
            if (!BaseSurf->PublicNominals.contains(Key))
            {
                Diffs.push_back({Impact::Addition, Impact::Addition, NewNom.ModulePath, NewNom.Name, "public type added"});
            }
        }

        return Diffs;
    }

    std::vector<AbiDiffEntry> AbiSurfaceDiffer::filterEntries(std::span<const AbiDiffEntry> Entries, bool AbiOnly)
    {
        std::vector<AbiDiffEntry> Out;
        for (const auto& E : Entries)
        {
            if (!AbiOnly || E.AbiImpact != AbiDiffEntry::Impact::None)
            {
                Out.push_back(E);
            }
        }
        return Out;
    }

    bool AbiSurfaceDiffer::hasBreakingChange(std::span<const AbiDiffEntry> Entries, bool AbiOnly) noexcept
    {
        for (const auto& E : Entries)
        {
            if (AbiOnly)
            {
                if (E.AbiImpact == AbiDiffEntry::Impact::Breaking)
                {
                    return true;
                }
            }
            else if (E.SourceImpact == AbiDiffEntry::Impact::Breaking || E.AbiImpact == AbiDiffEntry::Impact::Breaking)
            {
                return true;
            }
        }
        return false;
    }

    std::string AbiSurfaceDiffer::formatDiff(std::span<const AbiDiffEntry> Entries, OutputFormat Format, bool AbiOnly)
    {
        const auto Filtered = filterEntries(Entries, AbiOnly);
        if (Format == OutputFormat::Json)
        {
            formats::JsonObject Root;
            Root.emplace("abiOnly", formats::JsonValue{AbiOnly});
            Root.emplace("breaking", formats::JsonValue{hasBreakingChange(Filtered, AbiOnly)});
            formats::JsonArray Arr;
            for (const auto& E : Filtered)
            {
                formats::JsonObject Obj;
                Obj.emplace("sourceImpact", formats::JsonValue{std::string(impactName(E.SourceImpact))});
                Obj.emplace("abiImpact", formats::JsonValue{std::string(impactName(E.AbiImpact))});
                Obj.emplace("module", formats::JsonValue{E.ModulePath});
                Obj.emplace("entity", formats::JsonValue{E.EntityName});
                Obj.emplace("description", formats::JsonValue{E.Description});
                Arr.push_back(formats::JsonValue{std::move(Obj)});
            }
            Root.emplace("entries", formats::JsonValue{std::move(Arr)});
            return formats::serializeJson(formats::JsonValue{std::move(Root)}, true) + "\n";
        }
        std::ostringstream Out;
        if (Filtered.empty())
        {
            Out << "No differences found.\n";
            return std::move(Out).str();
        }
        for (const auto& E : Filtered)
        {
            Out << "[source=" << impactName(E.SourceImpact) << ", abi=" << impactName(E.AbiImpact) << "] ";
            if (!E.ModulePath.empty())
            {
                Out << E.ModulePath << ".";
            }
            Out << E.EntityName << ": " << E.Description << "\n";
        }
        return std::move(Out).str();
    }
} // namespace ink::toolchain::inspect
