# `ink::codegen` LLVM IR 代码生成与包编译驱动

### arch-codegen

**从单层 HIR 到 LLVM IR 与 AOT / InkVM 后端** `[DONE]`

`ink::codegen` 接收已完成流敏感校验的单层 [`ink::hir`](hir.md#arch-hir) 与 [`ReachabilityCollector`](semantic.md#arch-sema-emission) 产出的符号计划，跳过所有 [`IsComptimeOnly`](../semantic/08-comptime-and-metaprog.md#ct-only-types) 实体，直接按当前编译会话选定的执行后端（`TargetBackend::AOT` 或 `TargetBackend::InkVM`）生成目标专属的 `llvm::Module`，再分别发射物理机目标文件（`.o` / `.obj`）或 InkVM 机器模块（[`ink::vm::MachineModule`](../../src/include/ink/backend/vm/module/machine_module.h)）。

**为什么按选定后端生成 `llvm::Module`，而不共享同一份 `llvm::Module`**

- **预处理与目标特性差异**：Layer 1 [`#if (target.backend == ...)`](../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond) 在进入语法分析前已按目标后端裁剪分支；物理机专有调用约定（`stdcall`、`fastcall`、`vectorcall`）仅在对应 AOT 目标合法（见 [`ffi-abi`](../semantic/09-layout-and-ffi.md#ffi-abi)）。
- **LLVM IR 签名绑定目标 ABI**：C ABI 聚合体拆分、寄存器封送（Win64、SysV AMD64、AAPCS64）、32 位与 64 位指针 `DataLayout` 在构造 `llvm::FunctionType` 时即已固化；而 [`llvm_inkvm`](../../src/include/ink/backend/llvm_inkvm/inkvm_target.h) 固定采用 64 位小端栈槽布局 `e-m:e-p:64:64-i64:64-f64:64-n64-S64`。
- **跨包 `comptime` 不依赖机器码**：跨包编译期求值直接读取 [`.inkmeta` 中的 `CheckedHirEvalBody`](inkmeta.md#arch-inkmeta-bodies) 由 [`ComptimeEvaluator`](comptime.md#arch-sema-comptime) 执行，无需为 AOT 编译额外生成一份 InkVM 字节码；当用户确实需要混合运行 AOT 与 InkVM 模块时，按 [`ffi-aot-vm-boundary`](../semantic/09-layout-and-ffi.md#ffi-aot-vm-boundary) 共享 `(TargetOS, TargetArch)` 前端布局，分别构建对应后端产物即可按位互操作。

[符号修饰与 ABI](#arch-codegen-abi) · [静态存储、虚表与 `linkonce_odr`](#arch-codegen-globals) · [结构化函数降低与清理栈](#arch-codegen-functions) · [后端发射与包编译驱动](#arch-codegen-driver)

---

#### arch-codegen-abi

**符号修饰与调用约定降低（`SymbolMangler` 与 `AbiLowering`）**

1. **符号修饰（`SymbolMangler`）**
   - **显式 FFI 符号**：带 `#[linkImport]` 或 `#[linkExport]` 的函数与全局变量按 [`ffi-link-symbol`](../semantic/09-layout-and-ffi.md#ffi-link-symbol) 取基础符号名，对 C 系 ABI 施加目标平台修饰（Mach-O 前导 `_`；Windows x86 `"C"` / `"cdecl"` 前导 `_`、`"stdcall"` 为 `_name@N`、`"fastcall"` 为 `@name@N`；Windows x86/x64 `"vectorcall"` 为 `name@@N`；Ink ABI 保持基础名不变）。
   - **Ink 内部跨模块与单态化符号**：对所有无显式外部符号名的 Ink 实体（包括提升为跨模块 `External` 的私有辅助函数、在调用方包按需单态化的 `linkonce_odr` 函数/虚表/接口表/`TypeDesc`/运行期静态字段），按 [`ffi-type-key`](../semantic/09-layout-and-ffi.md#ffi-type-key) 的稳定声明路径编码为确定性 ASCII 符号名 `_INKv1_<Len>_<EncodedKeyHexOrBase62>`。**单态化实例始终按模板原定义模块和规范实参修饰**，在任意包 B、C 中实例化同一 `a.Box[i32].get` 均产出完全相同的符号名。
2. **调用约定与参数封送（`AbiLowering`）**
   - **Ink 函数入口与双槽 `func` 分派降低**：按 [`arch-sema-hir-hooks`](semantic.md#arch-sema-hir-hooks)，Ink ABI 普通函数、静态方法、局部函数、无捕获闭包及 `func_ptr` 均生成无隐藏环境形参的 `llvm::FunctionType`（`HasClosureEnvParam = false`）；仅保留匿名类型的有捕获闭包直接入口与双槽 [`func`](../semantic/09-layout-and-ffi.md#layout-pointer-abi) 的 `invoker_fn`、`destroy_fn` 在首部接收环境或 `storage` 槽指针。`FuncPtrToFuncValue` 与 `EraseClosureToFuncValue` 按 [`closure-fn-value`](../semantic/04-calls-and-lifecycle.md#closure-fn-value) 写入 `storage` 并绑定静态只读分派表。
   - **两阶段构造返回链 ABI**：对返回聚合值且 `HirFuncBody::UsesSretSlot == true` 的 Ink ABI 函数，首部传入目标槽指针 `ptr noalias %sret_slot`；当返回类型带 `vptr` 或非空 `__init__` 钩子链（`PassesCompleteObjectFlag == true`）时，额外传入 `i1 %is_complete_target`，并在基类自定义 `__copy__` 需要移交未执行钩子时返回 `i1 %pending_init_hooks`（见 [`arch-sema-construction`](semantic.md#arch-sema-construction)）。
   - **外部 C 系 ABI 与变参**：`TargetBackend::AOT` 按 `(TargetOS, TargetArch, CallingConvention)` 将 `#[repr("C")]` 聚合体映射为目标 ABI 要求的寄存器对、`sret` 或 `byval` 参数，设置对应的 `llvm::CallingConv::ID`；C 变参实参已在 HIR 中完成默认提升（[`ffi-c-variadic`](../semantic/09-layout-and-ffi.md#ffi-c-variadic)）。`TargetBackend::InkVM` 按 [VM 调用约定](../VM-Calling-Convention.md)直接映射为 `llvm::FunctionType` 值参数与返回值。

```cpp
namespace ink::codegen
{
    enum class LoweredParamRole : std::uint8_t
    {
        ClosureEnvPtr,
        SretPointer,
        IsCompleteObjectFlag,
        DirectScalarOrPtr,
        IndirectByValPtr,
        CoercedRegisterAggregate,
    };

    struct LoweredFuncAbi
    {
            llvm::FunctionType* LlvmFuncType = nullptr;
            llvm::CallingConv::ID CallingConv = llvm::CallingConv::C;
            bool HasClosureEnvParam = false;
            bool HasSretParam = false;
            bool HasCompleteTargetFlagParam = false;
            bool ReturnsPendingHooksBool = false;
            std::vector<LoweredParamRole> ParamRoles;
    };

    class SymbolMangler final
    {
        public:
            explicit SymbolMangler(const sema::SemaSession& Session);

            std::string mangleFunction(hir::DefId FuncDef, const hir::MonomorphKey* Instance, hir::AbiKind Abi, core::Name ExplicitLinkName, std::uint32_t Win32ParamStackBytes) const;
            std::string mangleGlobalOrStaticField(hir::DefId VarDef, const hir::MonomorphKey* HostInstance, hir::AbiKind Abi, core::Name ExplicitLinkName) const;
            std::string mangleClassVTable(hir::TypeId ClassType) const;
            std::string mangleInterfaceTable(hir::TypeId ImplType, hir::TypeId InterfaceType) const;
            std::string mangleTypeDescriptor(hir::TypeId ConcreteType) const;
            std::string mangleReflectionRecord(hir::TypeId ConcreteType) const;

        private:
            const sema::SemaSession& Session;
    };

    class AbiLowering final
    {
        public:
            AbiLowering(llvm::LLVMContext& LlvmCtx, const target::TargetContext& Target, bool IsInkVmBackend, const hir::TypeTable& Types, hir::LayoutTable& Layouts);

            llvm::Type* lowerStorageType(hir::TypeId Type);
            LoweredFuncAbi lowerFunctionSignature(const hir::SemFuncSig& Sig, bool HasClosureEnvParam, bool UsesSret, bool PassesCompleteFlag, bool ReturnsPendingHookFlag);

        private:
            llvm::LLVMContext& LlvmCtx;
            const target::TargetContext& Target;
            bool IsInkVmBackend = false;
            const hir::TypeTable& Types;
            hir::LayoutTable& Layouts;
            std::unordered_map<std::uint32_t, llvm::Type*> CachedStorageTypes;
    };
} // namespace ink::codegen
```

---

#### arch-codegen-globals

**静态存储、虚表、反射元数据与 `linkonce_odr` 发射（`GlobalDataEmitter`）**

`GlobalDataEmitter` 采用**两遍符号构建**处理互相引用的全局变量、静态字符串、类虚表、静态接口表、`TypeDesc` 与反射元数据：第一遍预创建带确定链接属性的空 `llvm::GlobalVariable` 符号壳，第二遍递归将物化后的 `ConstValId` 转换为带符号重定位（`llvm::ConstantExpr::getGetElementPtr` / 指针加数）的 `llvm::Constant` 初始化器。

| 发射对象 | LLVM 段与链接策略 | 关键约束 |
| --- | --- | --- |
| 纯只读全局变量 / `static const` | `isConstant = true`（`.rodata`） | 仅当类型无 [`#[mutable]`](../semantic/03-memory-and-ownership.md#place-const-value) 字段时启用 `constant`；单态化泛型静态常量使用 `LinkOnceODRLinkage` + COMDAT |
| 含 `#[mutable]` 的运行期 `const` 及 `var` / `static var` | `isConstant = false`（`.data` / `.bss`） | 禁止标为 LLVM `constant`，防止优化器折叠内部可变字段；单态化泛型静态字段使用 `LinkOnceODRLinkage` + COMDAT，保证跨包同址 |
| 静态字符串字面量与物化串 | `PrivateLinkage` / `LinkerPrivate`，`isConstant = true`，末尾含 `\0` 哨兵字节 | 对应 [`layout-pointer-abi`](../semantic/09-layout-and-ffi.md#layout-pointer-abi)，物化 `{ptr, tagged_len}` 时置 `tagged_len` 最高位为 `1`，零长串指向非空末尾哨兵字节 |
| `TypeDesc`、`InterfaceIndex`、类虚表、静态接口表 `(T, I)`、双槽 `func` 分派表、`#[reflect]` 元数据 | 非泛型类型由定义包发 `ExternalLinkage`（或内部 `InternalLinkage`），单态化泛型实体与按签名共享的 `func` 分派表在各使用包发 `LinkOnceODRLinkage` + COMDAT（局部闭包分派表发 `InternalLinkage`），`isConstant = true` | 严格遵循 [`layout-pointer-abi`](../semantic/09-layout-and-ffi.md#layout-pointer-abi) 的双槽 `func` 只读分派表 `{invoker_fn, destroy_fn}`、虚表 7 槽表头（`type_desc_ptr`、`rtti_ptr`、`iface_table_ptr`、`size`、`align`、`drop_in_place`、`delete_thunk`）及 `InterfaceIndex` 按 `(hash64, key)` 升序排布 |
| 进程堆分配钩子与模块 `#[init]` 启动表 | 分配原语统一调用运行时符号 `__ink_heap_alloc(size, align)` / `__ink_heap_free(ptr, size, align)`；定义了 `#[globalAllocator]` 的模块发射强符号桥接实现 | 请求模块专属的[实例化期顶层 `#[init]` 钩子](../semantic/08-comptime-and-metaprog.md#meta-instantiation-output)以 `InternalLinkage` 发入请求模块自身的初始化函数列表，不设 `linkonce_odr` |

```cpp
namespace ink::codegen
{
    class GlobalDataEmitter final
    {
        public:
            GlobalDataEmitter(llvm::Module& LlvmMod, sema::SemaSession& Session, const sema::ConstValPool& ConstPool, const SymbolMangler& Mangler, AbiLowering& Abi);

            llvm::GlobalVariable* getOrDeclareGlobalVar(const hir::HirGlobalVar& Global, sema::MachineLinkageKind Linkage);
            llvm::GlobalVariable* getOrEmitClassVTable(hir::TypeId ClassType, sema::MachineLinkageKind Linkage);
            llvm::GlobalVariable* getOrEmitInterfaceTable(hir::TypeId ImplType, hir::TypeId InterfaceType, sema::MachineLinkageKind Linkage);
            llvm::GlobalVariable* getOrEmitTypeDescriptor(hir::TypeId ConcreteType, sema::MachineLinkageKind Linkage);
            llvm::GlobalVariable* getOrEmitReflectionMetadata(hir::TypeId ConcreteType, sema::MachineLinkageKind Linkage);

            llvm::Constant* lowerMaterializedConst(hir::ConstValId ValueId, hir::TypeId TargetType);
            void finalizePendingGlobalInitializers();

        private:
            void attachComdatIfSupported(llvm::GlobalObject* Obj, sema::MachineLinkageKind Linkage);

            llvm::Module& LlvmMod;
            sema::SemaSession& Session;
            const sema::ConstValPool& ConstPool;
            const SymbolMangler& Mangler;
            AbiLowering& Abi;
            std::unordered_map<std::string, llvm::GlobalVariable*> EmittedGlobals;
    };
} // namespace ink::codegen
```

---

#### arch-codegen-functions

**无异常结构化函数降低与词法清理栈（`FunctionEmitter` 与 `LexicalCleanupStack`）**

所有自有目标与生成代码均**不生成任何 C++ 异常展开指令**（无 `invoke`、`landingpad`、`cleanuppad` 或 `_Unwind_Resume`）。函数体降低围绕结构化基本块与 `LexicalCleanupStack` 完成：

1. **入口栈帧分配**：在 `entry` 基本块一次性为 `HirFuncBody::LocalSlots` 生成带精确对齐（含过对齐 `#[align(N)]`）的 `alloca` 指令，并为 `0 .. DropFlagCount - 1` 生成初始写入 `false` 的 `alloca i1` 标志槽，使 LLVM `SROA` / `mem2reg` 能直接将标量和简单聚合提升至 SSA 寄存器。
2. **结构化词法清理发射（`LexicalCleanupStack`）**：
   - 正常离开 `HirBlockStmt`、`HirReturnStmt` 返回或 `HirJumpStmt`（`break` / `continue`）跳转时，`emitUnwindToScope(FromScope, StopBeforeScope)` 沿 [`HirCleanupScope`](hir.md#arch-hir-containers) 父链自内向外、同层按 `Actions` 逆序内联发射清理代码：
     - `DropSlotUnconditional`：直接调用类型的析构入口或逐字段析构；
     - `DropSlotIfFlagged`：读取对应 `DropFlag` `i1` 槽，为真时分支进入 `drop.then` 调用析构再汇合到 `drop.cont`；
     - `DeferStmtBlock`：读取该 `defer` 语句的已激活标记，内联发射 `DeferBody` 语句块；
     - `RollbackClassVptrToBase`：在派生类析构体末尾、调用直接基类析构前，将 `self` 首槽 `vptr` 覆写为直接基类虚表地址（满足 [`drop-raii-aggregate`](../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate)）。
   - 经典 `for` 循环的 `continue` 只弹出 `BodyBlock` 对应的 `CleanupScopeId`，随后无条件跳入 `StepBlock`。
3. **两阶段构造与 `#[packed]` 未对齐访存**：
   - `HirConstructExpr` 在 `Plan.TargetKind == CompleteObject` 时依次发射字段/构造器初始化、对 `class` 目标槽首字段写入静态虚表地址（附带禁止跨后续回调重排的内存写语义），再按序发射 `Plan.InitHooksToRun` 的直接调用。
   - 凡 `HirExpr::isUnalignedPacked() == true` 的标量或可移动值读取、首次写入与内置算术复合赋值，`LoadInst` / `StoreInst` / `llvm.memcpy` 的对齐参数强制设为 `llvm::Align(1)`（满足 [`layout-packed`](../semantic/09-layout-and-ffi.md#layout-packed)）。
4. **编译器合成适配桩**：按需在同一 `llvm::Module` 中以 `LinkOnceODRLinkage` 或 `InternalLinkage` 发射虚表头所需的 `drop_in_place(&self)`、`delete_thunk(*self)`（先析构最派生对象，再以静态已知的最派生 `size`、`align` 调用 `__ink_heap_free`）、双槽 `func` 分派表所需的 `(storage_ptr, args...)` 调用转发桩（覆盖静态函数目标、按签名共享的 `func_ptr` 转发、内联捕获闭包与堆捕获闭包）及 `destroy_fn(storage_ptr)` 清理桩，以及接口默认方法的接收者胖指针视图适配桩。

```cpp
namespace ink::codegen
{
    class LexicalCleanupStack final
    {
        public:
            explicit LexicalCleanupStack(const hir::HirFuncBody& Body);

            void markDeferActivated(std::uint32_t DeferActionOrdinal, llvm::Value* FlagAlloca);
            void emitCleanupChain(class FunctionEmitter& Emitter, llvm::IRBuilder<>& IrBuilder, hir::CleanupScopeId FromScope, hir::CleanupScopeId StopBeforeScope);

        private:
            const hir::HirFuncBody& Body;
            std::unordered_map<std::uint32_t, llvm::Value*> DeferActiveFlags;
    };

    class FunctionEmitter final
    {
        public:
            FunctionEmitter(llvm::Module& LlvmMod, sema::SemaSession& Session, const SymbolMangler& Mangler, AbiLowering& Abi, GlobalDataEmitter& Globals);

            llvm::Function* getOrDeclareFunction(hir::DefId FuncDef, const hir::MonomorphKey* Instance, const hir::SemFuncSig& Sig, sema::MachineLinkageKind Linkage);
            bool emitFunctionBody(const hir::HirFuncBody& Body, sema::MachineLinkageKind Linkage);
            llvm::Function* getOrEmitDropInPlaceThunk(hir::TypeId Type, sema::MachineLinkageKind Linkage);
            llvm::Function* getOrEmitDeleteThunk(hir::TypeId Type, sema::MachineLinkageKind Linkage);

        private:
            void allocateEntryFrameSlots(const hir::HirFuncBody& Body, llvm::IRBuilder<>& EntryBuilder);
            void emitBlock(const hir::HirBlockStmt* Block, llvm::IRBuilder<>& Builder, LexicalCleanupStack& Cleanups);
            void emitStmt(const hir::HirStmt* Stmt, llvm::IRBuilder<>& Builder, LexicalCleanupStack& Cleanups);
            llvm::Value* emitPlaceAddr(const hir::HirExpr* PlaceExpr, llvm::IRBuilder<>& Builder);
            llvm::Value* emitRvalue(const hir::HirExpr* Expr, llvm::Value* OptionalDestSlot, llvm::IRBuilder<>& Builder);
            void emitConstructPlan(const hir::HirConstructExpr& Construct, llvm::Value* DestAddr, llvm::IRBuilder<>& Builder);

            llvm::Module& LlvmMod;
            sema::SemaSession& Session;
            const SymbolMangler& Mangler;
            AbiLowering& Abi;
            GlobalDataEmitter& Globals;
            std::vector<llvm::Value*> CurrentSlotAllocas;
            std::vector<llvm::Value*> CurrentDropFlagAllocas;
    };
} // namespace ink::codegen
```

---

#### arch-codegen-driver

**双后端目标发射与包级编译驱动（`BackendEmitter` 与 `PackageCompiler`）**

`PackageCompiler` 是单个包从源码加载到同时产出 `.inkmeta` 与后端代码产物的顶层协调类：

1. 对本包所有 `.ink` 源文件运行词法分析、基于 `(TargetContext, TargetBackend)` 的条件预处理与语法分析；
2. 通过 `PackageMetadataStore` 打开所有直接与传递依赖包的 `.inkmeta`，校验版本与目标 ABI 兼容性并挂载 `InkMetaModuleProvider`；
3. 调用 [`SemaDriver::compilePackage`](semantic.md#arch-sema-driver) 驱动三层混合管线（按模块 SCC 推进五道栅栏、执行三次分层 AST 递归与排空 `MonomorphWorklist`），产出已完成 `FlowAnalyzer` 校验的 `HirModule[]`、物化常量池与 `ReachabilityCollector` 可达性计划；
4. 若语义阶段无错误，首先调用 `LLVMCodeGen` 构建 `llvm::Module` 并通过 `BackendEmitter` 输出物理机 `.o` / `.obj`（当 `TargetBackend == AOT`）或通过 [`emitInkVMMachineModule`](../../src/include/ink/backend/llvm_inkvm/inkvm_target.h) 输出序列化的 InkVM 模块（当 `TargetBackend == InkVM`）；
5. 计算配套代码产物标识后，调用 [`InkMetaSerializer::emitPackageMetadata`](inkmeta.md#arch-inkmeta-reuse) 原子写出本包的 `.inkmeta` 快照。

```cpp
namespace ink::codegen
{
    enum class TargetBackendKind : std::uint8_t
    {
        AOT,
        InkVM,
    };

    struct PackageBuildOptions
    {
            std::string PackageName;
            std::string PackageRootDir;
            std::vector<std::string> SourceFilePaths;
            std::vector<std::string> DependencyInkMetaPaths;
            inkmeta::PackageResourceRootMap DependencyResourceRoots;
            target::TargetContext Target = target::TargetContext::native();
            TargetBackendKind Backend = TargetBackendKind::AOT;
            llvm::CodeGenOptLevel OptLevel = llvm::CodeGenOptLevel::Default;
            std::string OutputInkMetaPath;
            std::string OutputCodeArtifactPath;
    };

    struct PackageBuildResult
    {
            bool Succeeded = false;
            std::unique_ptr<vm::MachineModule> InMemoryVmModule;
    };

    class BackendEmitter final
    {
        public:
            BackendEmitter(const target::TargetContext& Target, TargetBackendKind Backend, llvm::CodeGenOptLevel OptLevel);

            bool runMiddleEndOptimizations(llvm::Module& LlvmMod, std::string& OutError);
            bool emitAotObjectFile(llvm::Module& LlvmMod, std::string_view OutputObjectPath, std::string& OutError);
            std::expected<std::unique_ptr<vm::MachineModule>, std::string> emitInkVmModule(llvm::Module& LlvmMod);

        private:
            const target::TargetContext& Target;
            TargetBackendKind Backend = TargetBackendKind::AOT;
            llvm::CodeGenOptLevel OptLevel = llvm::CodeGenOptLevel::Default;
    };

    class PackageCompiler final
    {
        public:
            PackageCompiler(frontend::FrontendContext& Frontend, const core::ConfigManager& Config);

            PackageBuildResult compilePackage(const PackageBuildOptions& Options);

        private:
            bool parsePackageSources(const PackageBuildOptions& Options, sema::SemaSession& Session, std::vector<frontend::parser::ParsedUnit>& OutParsedUnits, std::vector<sema::ModuleId>& OutPackageModules);
            bool loadDependencyPackages(const PackageBuildOptions& Options, sema::SemaSession& Session, std::vector<std::unique_ptr<inkmeta::PackageMetadataStore>>& OutStores);
            bool emitLlvmIrForPackage(sema::SemaSession& Session, std::span<const hir::HirModule* const> HirModules, const sema::ReachabilityCollector& Reachability, const sema::ConstValPool& ConstPool, bool IsInkVmBackend, llvm::Module& OutLlvmModule);

            frontend::FrontendContext& Frontend;
            const core::ConfigManager& Config;
    };
} // namespace ink::codegen
