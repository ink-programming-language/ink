#ifndef INK_CODEGEN_GLOBAL_DATA_EMITTER_H
#define INK_CODEGEN_GLOBAL_DATA_EMITTER_H

#include "ink/codegen/abi_lowering.h"
#include "ink/codegen/package_emitter.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/layout.h"
#include "ink/hir/types.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/reflect/runtime_reflect_plan.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/types/symbol_mangler.h"

#include <llvm/IR/Constant.h>
#include <llvm/IR/GlobalVariable.h>
#include <llvm/IR/Module.h>

#include <cstdint>
#include <memory>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>

namespace ink::sema
{
    struct ComptimeValue;
    struct ConstPtrVal;
} // namespace ink::sema

namespace ink::codegen
{
    struct PendingDropThunk
    {
            hir::TypeId Type;
            llvm::Function* Fn = nullptr;
    };

    struct PendingDeleteThunk
    {
            hir::TypeId Type;
            llvm::Function* Fn = nullptr;
    };

    struct PendingInterfaceDefaultAdapter
    {
            hir::TypeId ImplType;
            hir::TypeId InterfaceType;
            hir::TypeId DefaultOriginInterface;
            hir::ResolvedMethodRef Method;
            llvm::Function* Fn = nullptr;
            hir::SemFuncSig SlotSig;
    };

    struct PendingInterfaceSlotAdapter
    {
            hir::TypeId ImplType;
            hir::TypeId InterfaceType;
            std::uint32_t SlotIndex = 0;
            hir::ResolvedMethodRef ImplMethod;
            llvm::Function* Fn = nullptr;
            hir::SemFuncSig SlotSig;
    };

    struct PendingClosureEntryStub
    {
            sema::ClosureEntryKey Key;
            llvm::Function* Fn = nullptr;
    };

    using hir::ClosureStorageMode;

    struct PendingFuncDispatchThunks
    {
            sema::FuncDispatchTargetKind TargetKind = sema::FuncDispatchTargetKind::NamedFunc;
            hir::DefId TargetDef;
            const hir::MonomorphKey* InstanceKey = nullptr;
            hir::TypeId ClosureOrFuncType;
            hir::SemFuncSig Sig;
            ClosureStorageMode StorageMode = ClosureStorageMode::ZeroCapture;
            llvm::Function* InvokeFn = nullptr;
            llvm::Function* DestroyFn = nullptr;
            llvm::Function* TakeInvokeFn = nullptr;
    };

    class LocalNameAllocator;

    class GlobalDataEmitter final
    {
        public:
            GlobalDataEmitter(llvm::Module& LlvmMod, sema::SemaSession& Session, const sema::SymbolMangler& Mangler, AbiLowering& Abi, const sema::RuntimeReflectPlan& ReflectPlan);
            ~GlobalDataEmitter();
            LocalNameAllocator& localNames() noexcept
            {
                return *LocalNames;
            }
            llvm::Function* findReflectHelper(std::string_view Role) const;
            llvm::Function* createReflectHelper(std::string_view Role, llvm::FunctionType* Type);

            llvm::GlobalVariable* getOrDeclareGlobalVar(const hir::HirGlobalVar& Global, sema::MachineLinkageKind Linkage, frontend::ast::VisibilityKind SourceVisibility = frontend::ast::VisibilityKind::Public, std::string_view LlvmNameOverride = {});
            bool emitGlobalInitializer(llvm::GlobalVariable& Declaration, const hir::HirGlobalVar& Global, sema::MachineLinkageKind Linkage);
            llvm::GlobalVariable* emitGlobalVar(const hir::HirGlobalVar& Global, sema::MachineLinkageKind Linkage, frontend::ast::VisibilityKind SourceVisibility = frontend::ast::VisibilityKind::Public);
            llvm::GlobalVariable* findDeclaredGlobal(hir::DefId GlobalDef, const hir::MonomorphKey* Host) const noexcept;
            llvm::GlobalVariable* resolveDeclaredGlobal(hir::DefId GlobalDef, const hir::MonomorphKey* Host, std::uint32_t DirectFieldOrdinal = hir::HirGlobalVar::InvalidFieldOrdinal) const;
            void registerDeclaredGlobal(hir::DefId GlobalDef, const hir::MonomorphKey* Host, llvm::GlobalVariable* Value);
            llvm::Function* findDeclaredFunction(const sema::BodyLookupKey& Key) const noexcept;
            llvm::Function* resolveDeclaredFunction(hir::DefId FuncDef, const hir::MonomorphKey* Instance, std::uint32_t WrapLayerDepth = 0U, hir::SynthLifecycleTag SynthTag = hir::SynthLifecycleTag::None) const;
            void registerDeclaredFunction(const sema::BodyLookupKey& Key, llvm::Function* Value);
            llvm::Constant* emitStaticStringConstant(std::string_view Utf8Text);
            llvm::Type* planInitializerType(hir::ConstValId ValId, hir::TypeId ExpectedType);
            llvm::Constant* lowerConstantValue(hir::ConstValId ValId, hir::TypeId ExpectedType);

            llvm::StructType* typeDescStructType();
            llvm::StructType* interfaceIndexEntryType();
            llvm::StructType* interfaceIndexHeaderType();
            llvm::StructType* vtableHeaderType();
            llvm::StructType* funcDispatchTableType();
            llvm::StructType* rttiKeySliceType();
            llvm::StructType* rttiTagMetadataType();
            llvm::StructType* rttiFieldMetadataType();
            llvm::StructType* rttiMethodMetadataType();
            llvm::StructType* rttiVariantMetadataType();
            llvm::StructType* rttiTypeMetadataType();

            llvm::GlobalVariable* getOrEmitTypeDescriptor(hir::TypeId Type);
            llvm::GlobalVariable* getOrEmitRuntimeTypeMetadata(hir::TypeId Type);
            llvm::GlobalVariable* getOrEmitKeySliceGlobal(std::uint64_t Hash64, std::span<const std::uint8_t> Bytes);
            llvm::GlobalVariable* getOrEmitInterfaceIndex(hir::TypeId ImplType);
            llvm::GlobalVariable* getOrEmitClassVTable(hir::TypeId ClassType);
            llvm::GlobalVariable* getOrEmitInterfaceTable(hir::TypeId ImplType, hir::TypeId InterfaceType);
            llvm::Function* getOrDeclareDropInPlaceThunk(hir::TypeId Type);
            llvm::Function* getOrDeclareDeleteThunk(hir::TypeId Type);
            llvm::Function* getOrDeclareClosureEntry(const sema::ClosureEntryKey& Key, sema::MachineLinkageKind Linkage = sema::MachineLinkageKind::LinkOnceOdr);
            llvm::GlobalVariable* getOrEmitFuncDispatchTable(sema::FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType, const hir::SemFuncSig& Sig, sema::MachineLinkageKind Linkage = sema::MachineLinkageKind::LinkOnceOdr);
            bool emitAllPlannedRuntimeTables();

            std::span<const PendingClosureEntryStub> pendingClosureEntries() const noexcept
            {
                return PendingClosureEntries;
            }

            std::span<const PendingFuncDispatchThunks> pendingFuncDispatchThunks() const noexcept
            {
                return PendingFuncThunks;
            }

            std::span<const PendingDropThunk> pendingDropThunks() const noexcept
            {
                return PendingDrops;
            }

            std::span<const PendingDeleteThunk> pendingDeleteThunks() const noexcept
            {
                return PendingDeletes;
            }

            std::span<const PendingInterfaceDefaultAdapter> pendingDefaultAdapters() const noexcept
            {
                return PendingDefaults;
            }

            std::span<const PendingInterfaceSlotAdapter> pendingSlotAdapters() const noexcept
            {
                return PendingSlotAdapters;
            }

            static llvm::GlobalValue::LinkageTypes toLlvmLinkage(sema::MachineLinkageKind Linkage) noexcept;
            static void applyVisibilityAndComdat(llvm::Module& Mod, llvm::GlobalObject& Obj, sema::MachineLinkageKind Linkage, bool IsExplicitFfi, frontend::ast::VisibilityKind SourceVisibility);

        private:
            const sema::TypeDescRecord& typeDescriptor(hir::TypeId Type);
            llvm::Type* planInitializerType(const sema::ComptimeValue& Value, hir::TypeId ExpectedType);
            llvm::Constant* lowerMaterializedConst(const sema::ComptimeValue& Value, hir::TypeId ExpectedType, llvm::Type* PlannedType);
            llvm::Constant* lowerAggregate(const sema::ComptimeValue& Value, hir::TypeId ExpectedType, llvm::Type* PlannedType);
            llvm::Constant* globalAddress(hir::DefId GlobalDef, const hir::MonomorphKey* Host, std::uint64_t ByteOffset);
            llvm::Constant* lowerConstPtrValue(const sema::ConstPtrVal& Ptr);
            llvm::GlobalVariable* emitReadonlyBlobGlobal(std::uint32_t BlobId);
            llvm::GlobalVariable* emitReadonlySlotGlobal(std::uint32_t SlotId);
            sema::MachineLinkageKind linkageForRuntimeType(hir::TypeId Type) const noexcept;
            frontend::ast::VisibilityKind visibilityForRuntimeType(hir::TypeId Type) const noexcept;
            llvm::Constant* buildVTableHeaderConstant(hir::TypeId TargetType);
            llvm::Function* getOrDeclareInterfaceDefaultAdapter(hir::TypeId ImplType, hir::TypeId InterfaceType, hir::TypeId DefaultOriginInterface, hir::ResolvedMethodRef Method, const hir::SemFuncSig& SlotSig);
            llvm::Function* getOrDeclareInterfaceSlotAdapter(hir::TypeId ImplType, hir::TypeId InterfaceType, std::uint32_t SlotIndex, hir::ResolvedMethodRef ImplMethod, const hir::SemFuncSig& SlotSig);

            llvm::Module& LlvmMod;
            sema::SemaSession& Session;
            const sema::SymbolMangler& Mangler;
            AbiLowering& Abi;
            const sema::RuntimeReflectPlan& ReflectPlan;
            std::unique_ptr<LocalNameAllocator> LocalNames;
            std::map<std::string, llvm::Function*, std::less<>> ReflectHelpers;
            std::unordered_map<std::string, llvm::Constant*> StaticStringCache;
            std::unordered_map<sema::InstantiatedDeclKey, llvm::GlobalVariable*, sema::InstantiatedDeclKeyHash> DeclaredGlobals;
            std::unordered_map<sema::BodyLookupKey, llvm::Function*, sema::BodyLookupKeyHash> DeclaredFunctions;
            llvm::Constant* emitKeySliceConstant(std::uint64_t Hash64, std::span<const std::uint8_t> Bytes);
            std::pair<llvm::Constant*, llvm::Constant*> emitRuntimeTagsHandleSlice(std::span<const sema::RuntimeTagRecord> Tags);
            std::unordered_map<hir::TypeId, sema::TypeDescRecord> BasicTypeDescs;
            std::unordered_map<hir::TypeId, llvm::GlobalVariable*> EmittedTypeDescs;
            std::unordered_map<hir::TypeId, llvm::GlobalVariable*> EmittedRuntimeTypeMetas;
            std::unordered_map<hir::TypeId, llvm::GlobalVariable*> EmittedInterfaceIndices;
            struct CachedRuntimeLayoutTypes;
            std::unique_ptr<CachedRuntimeLayoutTypes> CachedRuntimeTypes;
            const CachedRuntimeLayoutTypes& runtimeLayoutTypes();
            std::unordered_map<hir::TypeId, llvm::GlobalVariable*> EmittedClassVTables;
            std::unordered_map<std::uint64_t, llvm::GlobalVariable*> EmittedInterfaceTables;
            std::vector<PendingDropThunk> PendingDrops;
            std::vector<PendingDeleteThunk> PendingDeletes;
            std::vector<PendingInterfaceDefaultAdapter> PendingDefaults;
            std::vector<PendingInterfaceSlotAdapter> PendingSlotAdapters;
            std::unordered_map<std::string, llvm::Function*> EmittedClosureEntries;
            std::unordered_map<std::string, llvm::GlobalVariable*> EmittedFuncDispatchTables;
            std::vector<PendingClosureEntryStub> PendingClosureEntries;
            std::vector<PendingFuncDispatchThunks> PendingFuncThunks;
            std::unordered_map<std::uint32_t, llvm::GlobalVariable*> EmittedReadonlyBlobs;
            std::unordered_map<std::uint32_t, llvm::GlobalVariable*> EmittedReadonlySlots;
            std::unordered_map<std::string, llvm::GlobalVariable*> EmittedKeySliceGlobals;
            std::uint64_t NextStringId = 0;
            std::uint64_t NextKeyBufId = 0;
    };
} // namespace ink::codegen

#endif
