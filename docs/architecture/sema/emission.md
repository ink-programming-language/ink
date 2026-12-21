# `ink::sema::emission` 包级封口、可达性规划与 `#[init]` 调度

- **源码路径**：`src/include/ink/sema/emission/`（`reachability_collector.h`、`init_hook_scheduler.h`、`package_seal_validators.h`）、`src/lib/sema/emission/`
- **关联规范**：[`basic-init-hook`](../../semantic/01-basic-concepts.md#basic-init-hook)、[`basic-init-order`](../../semantic/01-basic-concepts.md#basic-init-order)、[`basic-program-entry`](../../semantic/01-basic-concepts.md#basic-program-entry)、[`basic-vis-default`](../../semantic/01-basic-concepts.md#basic-vis-default)、[`mem-new-delete`](../../semantic/03-memory-and-ownership.md#mem-new-delete)、[`ffi-link-symbol`](../../semantic/09-layout-and-ffi.md#ffi-link-symbol)

---

### arch-sema-emission

**包级可达性收集、链接可见性提升与全局唯一性封口校验** `[DONE]`

Phase 5（[`SemaDriver::runPhase5SealPackage`](driver.md#arch-sema-driver)）在所有模块 SCC 完成 Phase 1–4 且零语义错误后执行，负责把会话内分散的 HIR 模块、泛型单态化产物与全局声明收拢为确定性的链接与元数据发布计划。

## 1. 全局唯一性与 FFI 符号冲突封口校验

1. **`GlobalAllocatorValidator`（[`mem-new-delete`](../../semantic/03-memory-and-ownership.md#mem-new-delete)）**：
   - 扫描本包 `PackageModules` 及 `Session.loadedDependencyModules()`（经 `ModuleInterface::globalAllocator()`）中的 `#[globalAllocator]` 标记：同一编译包（及可见依赖图）内出现多个 `#[globalAllocator]` 报 [`INK-S0960`](diagnostics.md#编译期求值反射与封口-ink-s0900)（无直接依赖关系的兄弟包冲突另由链接期 `__ink_heap_alloc`/`__ink_heap_free` 强符号重定义检测兜底）。
   - 目标须为非 `#[linkImport]` 的运行期顶层 `const` 全局变量（`TopLevelVar`），**且满足 [`basic-global-init`](../../semantic/01-basic-concepts.md#basic-global-init) 编译期静态初始化条件（`HirGlobalVar::InitKind == GlobalInitKind::StaticMaterialized`，违者报 [`INK-S0966`](diagnostics.md#编译期求值反射与封口-ink-s0900)）**，其类型为具体 `struct`、`enum` 或 `union`（**允许具体泛型实例如 `PoolAllocator[4096]`**，禁止 `class` 与 `IsComptimeOnly`），且在其**主定义内**（非 `extend`）声明公开、非泛型、非 `comptime`、Ink ABI、非 `#[noreturn]` 且无额外形参（含默认形参）的实例方法 `alloc(&const self, size: usize, align: usize) -> *u8` 与 `free(&const self, ptr: *u8, size: usize, align: usize) -> void`，否则报 [`INK-S0961`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
   - 记录 `DefinedInCurrentPackage` 标记，使仅引用上游依赖包分配器的下游包不重复发射 `__ink_heap_alloc` / `__ink_heap_free` 桥接强符号。
2. **`FfiSymbolConflictChecker`（[`ffi-link-symbol`](../../semantic/09-layout-and-ffi.md#ffi-link-symbol)）**：
   - 统一经 [`hir::computeWin32ParamStackBytes`](../hir/types.md#arch-hir-types)（不计隐藏 `sret`）与 [`TargetContext::decorateExternalSymbol`](session.md#arch-sema-target)（与 `codegen` 零反向依赖）计算每条 `#[linkImport]` / `#[linkExport]` 声明的最终外部链接符号名并全包核对：
     - 同一声明同时标注 `#[linkImport]` 与 `#[linkExport]`，或同包两条独立声明分别导入与导出同一最终外部符号名，均报 [`INK-S0962`](diagnostics.md#编译期求值反射与封口-ink-s0900)；
     - 同包多个 `#[linkExport]` 解析到相同最终外部符号名报 [`INK-S0963`](diagnostics.md#编译期求值反射与封口-ink-s0900)；
     - 同包多个 `#[linkImport]` 解析到相同外部符号名时：若实体种类（函数 vs 全局变量）不一致，或同为函数时 ABI 或签名（含变参）不一致，或同为全局变量时可变性（`const` vs `var`）或类型不一致（全局变量不携带调用约定，不比对 ABI），均报 [`INK-S0964`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
3. **`OdrVerificationDigestBuilder`（供 `.inkmeta` 跨包 ODR 核验）**：
   - 在 Phase 5 为包内发射的全部 `LinkOnceOdr` 符号（共享泛型函数、泛型静态字段的静态物化常量或动态初始化体与 `InitGuard`、泛型虚表/接口表与泛型 RTTI）基于规范 HIR/类型键/物化常量载荷计算确定性 SHA-256 摘要，写入 [`.inkmeta` `OdrVerificationDigest`](../inkmeta/schema.md#arch-inkmeta-reuse) 供链接期与增量复验使用。

## 2. 运行期与跨包编译期双重可达性收集（`ReachabilityCollector`）

`ReachabilityCollector` 在 HIR 图上执行两趟相互独立的 BFS：

1. **运行期机器码可达集（驱动 `EmittedSymbolPlan` 与 `RuntimeReflectPlanner`）**：
   - **根集合**：包内全部 `public` 具体运行期函数/方法/全局变量、`public` `extend` 方法、库级 `public` 具体名义类型与接口（包含其私有/合成生命周期方法 `__construct__`/`__init__`（`CompleteInitHookChain`）/`__copy__`/`__assign__`/`__deinit__`/`drop_in_place`/`delete_thunk`、私有字段生命周期方法以及 `public struct`/`union` 字段行内默认值表达式与 `public attribute`/`decorator` 默认实参所引用的辅助函数/全局）、全部 `#[linkExport]` 符号、全部 `#[init]` 钩子、全部运行期动态初始化全局变量与静态字段的 `DynamicGlobalInit` 函数体（及其 `NeedsExitDestructor == true` 时的 `drop_in_place`、`NeedsInitGuard == true` 时的 `InitGuard` 以及模块级聚合入口 `mangleModuleDynamicGlobalInit(M)`）、本包定义的 `#[globalAllocator]` **顶层 `const` 全局变量本体**及其 `alloc`/`free` 分配器方法、可达运行期名义类型的全部虚表与接口表槽位（[`VTableLayout::MethodSlots` 与 `InterfaceTableLayout::MethodImplSlots`](../hir/types.md#arch-hir-types)）、所有 `public comptime const` 与 `public static comptime const` 可物化常量及其引用的内部函数/静态全局/`TypeDesc`/`RuntimeTypeInfoVal`/`InterfaceImplType`/`ComptimeReadonlyCopy`、已物化运行期 Tag 常量 `RuntimeTagRecord::MaterializedRecordConst` 所引用的内部函数/全局符号、被 `public` 默认实参/`public` `quote` 或 `public` 模板 `Phase1Binding` 引用的同包 `private` 辅助函数与全局变量，以及通过 `EntryPointResolverHook` 预留的 `[OPEN]` 程序入口点（[`basic-program-entry`](../../semantic/01-basic-concepts.md#basic-program-entry)）。在 [`basic-vis-consistency`](../../semantic/01-basic-concepts.md#basic-vis-consistency) `[OPEN]` 规范定稿前，若 `private` 类型出现在 `public` 签名或 `public using` 别名中，保守将其纳入可达集合并按需提升其元数据/生命周期符号为 `ExternalStrong`。
   - **链接可见性决策（`MachineLinkageKind`）**：
     - 源码级 `VisibilityKind::Private` 与机器级链接属性严格正交（[`basic-vis-default`](../../semantic/01-basic-concepts.md#basic-vis-default)）：凡模块 `A` 内的 `private` 辅助函数、全局变量、生命周期方法（含 `private __init__`/`__deinit__`/`drop_in_place`/`delete_thunk`）、显式接口实现或私有非泛型类型的元数据（`TypeDesc`/虚表/接口表）被本包另一模块 `B` **或者被本包任意对外公开接口**（包括**单模块库包**内的 `public` 类型、`public` 默认实参、`public` 模板 `Phase1Binding`、`public` `quote`、公开 `#[reflect]` 元数据或公开 `comptime const` 物化值）直接或间接引用，`.inkmeta` 中仍标记 `Private`，但机器码链接属性必须提升为 `ExternalStrong`（使用带定义方规范模块路径的唯一修饰名，不污染 C 符号空间；AOT DSO 默认配 `HiddenVisibility`），彻底杜绝单模块库包跨包链接出现未定义符号。
     - 调用方本地单态化生成的**共享泛型函数、共享泛型名义类型运行期静态字段及其动态初始化体与一次性 `InitGuard`、成员方法/虚表/接口表/`TypeDesc`/RTTI**使用 `LinkOnceOdr` 并绑定由 [`SymbolMangler`](types.md#arch-sema-mangler) 派生的规范 COMDAT 组名（Mach-O 目标仅发 `LinkOnceOdr` 不附 COMDAT，见 [`codegen/emit.md`](../codegen/emit.md#arch-codegen-globals)），确保多目标文件链接时自动归并。
     - 归属各请求模块的实例化顶层产物（[`ModuleInstantiationRegistry`](expand.md#arch-sema-decorators)，含 `#[init]` 钩子与请求模块顶层全局/导出）按 [`meta-instantiation-output`](../../semantic/08-comptime-and-metaprog.md#meta-instantiation-output) **绝不使用 `LinkOnceOdr`**，而按其请求模块身份发射为 `ExternalStrong`（模块内未跨模块且未对外可达的私有项可为 `LocalInternal`）；其中全部 `#[init]` 钩子与各模块运行期动态全局初始化入口 `mangleModuleDynamicGlobalInit(M)` 统一发射为 `ExternalStrong`（DSO 下为 `HiddenVisibility`）并向 `.inkmeta` 写入 `StartupInitHook` / `ModuleDynamicGlobalInit` 记录，供 AOT 最终链接阶段跨包按三阶段启动序统一合成启动调用桩。
     - `#[linkImport]` 声明生成 `ExternalDecl`（仅声明不发射定义体）。`AvailableExternally` 仅预留给跨包优化内联视图，不作为强符号发射。
   - **可达类型与类型级链接收集**：同步记录运行期根类型（含库级 `public` 具体名义类型/接口）、运行期表达式、全局变量、虚表、`dynCast`/`is`、`runtimeTypeInfo`/`runtimeTypeOf`/`runtimeSizeOf`/`runtimeAlignOf` 及泛型反射查询 `findMethod[I]`/`getPtr[T]`/`getMutPtr[T]`/`findTag[T]`/`asPtr[T]` 触及的所有具体类型与接口（及其完整基类祖先链）；除所有 `#[reflect]` 类型外，**还必须遍历全部对外导出的可继承非 `#[final]` `public class` 与 `public interface`（即使其自身未标注 `#[reflect]`）的全部字段类型、实现接口与全部运行期 Tag 记录类型**，将其中涉及的 `#[reflect]` 类型、接口与 Tag 记录类型提升为 `ExternalStrong`（确保下游包派生自该基类/接口并标注 `#[reflect]` 时不会丢失基类字段/接口/Tag 的 RTTI 符号）；将每个可达类型连同其 `MachineLinkageKind`（封装为 `EmittedTypePlan`）交由 [`RuntimeReflectPlanner`](reflect.md#arch-sema-reflect-runtime) 生成最小必要 `TypeDescRecord` 与 `RuntimeTypeMetadataRecord`。
2. **跨包编译期求值体可达集（驱动 `.inkmeta` [`CheckedHirEvalBody`](../inkmeta/schema.md#arch-inkmeta-bodies)）**：
   - **根集合**：包内全部可跨包调用、带 Ink 定义体且属 Ink ABI（排除 [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) 禁用的 `#[linkImport]` 与外部 ABI 函数）的具体函数与方法——包括全部 `public` 非模板普通函数、`public` `extend` 方法、公开或可达名义类型的非模板方法与协议方法、`public` 非模板 `comptime func`、展开期与校验期 `public decorator`，以及全部被 `public comptime const`、`public static comptime const`、属性、`public struct`/`union` 字段默认值、`public attribute`/`decorator` 默认实参、`public` 函数默认实参或 `public` 模板 `Phase1Binding` 引用的具体函数（若构建 `std.builtin` / `std.core`，额外包含全部绑定语言项方法），与 [`arch-inkmeta-bodies`](../inkmeta/schema.md#arch-inkmeta-bodies) 保持严格一致。
   - **传递闭包**：沿全部 HIR 可达调用与引用边——包括直接调用 `HirCallExpr`、函数值/指针引用 `HirFuncRefExpr`、闭包构造 `HirMakeClosureExpr`（含闭包调用体与析构体）、构造计划 `ConstructPlan`（构造器与 `InitHooksToRun`）、数组重复初始化 `HirArrayInitExpr`（`DefaultInitElement` / `CopyInitElement` 所触发的默认构造与拷贝构造）、拷贝与赋值 `HirAssignStmt`（自定义或合成 `__copy__`/`__assign__`）及 `HirCastKind::ClassValueSliceCopy`（基类拷贝构造）、显式/堆/作用域析构 `HirExplicitDeinitExpr`/`HirHeapDeleteExpr`/`HirCleanupAction`（`__deinit__`/`drop_in_place`/`delete_thunk`）以及可达多态类的**全部虚表与接口表槽位**（`VTableLayout::MethodSlots` 与 `InterfaceTableLayout::MethodImplSlots`）——向下收集所调用或引用的一切同包具体函数（包括被公开编译期函数调用的同包 `private` 辅助函数），将它们的 `ExportInInkMetaEvalBody` 置 `true`，保证下游包仅持 `.inkmeta` 即可在零源码条件下解释执行（含编译期虚分派），同时保持 `private` 辅助函数对外部名称查找不可见。

> [!NOTE]
> **`[OPEN]` 程序入口**：[`basic-program-entry`](../../semantic/01-basic-concepts.md#basic-program-entry) 尚未规定可执行入口 `main` 的签名形式；全局与静态对象的运行期动态初始化及退出逆序析构规则已由 [`basic-global-init`](../../semantic/01-basic-concepts.md#basic-global-init) 与 [`basic-init-order`](../../semantic/01-basic-concepts.md#basic-init-order) 正式定案。`ReachabilityCollector` 通过可选接口 `EntryPointResolverHook` 预留入口根注入点，在 `main` 规范定案前默认仅收集库级导出根与显式指定入口。

```cpp
namespace ink::sema
{
    enum class MachineLinkageKind : std::uint8_t
    {
        LocalInternal,       // 仅本目标文件内部可见（未跨模块且未对外公开接口可达的 private 符号）
        ExternalStrong,      // 强外部定义（public、#[linkExport]、#[init] 钩子，或被本包其他模块/本包公开接口可达的 private 辅助与生命周期符号）
        ExternalDecl,        // 外部声明（#[linkImport] 或跨包依赖定义）
        LinkOnceOdr,         // 可归并 ODR 定义（调用方本地单态化函数/静态字段/方法/虚表/接口表与泛型反射元数据）
        AvailableExternally, // 仅限优化内联视图，不发射强符号
    };

    struct EmittedTypePlan
    {
            hir::TypeId Type;
            MachineLinkageKind Linkage = MachineLinkageKind::LocalInternal;
    };

    struct EmittedSymbolPlan
    {
            hir::DefId Def;
            const hir::MonomorphKey* InstanceKey = nullptr;
            std::uint32_t WrapLayerDepth = 0;
            hir::SynthLifecycleTag SynthTag = hir::SynthLifecycleTag::None;
            ModuleId EmittingModule;
            frontend::ast::VisibilityKind SourceVisibility = frontend::ast::VisibilityKind::Default;
            MachineLinkageKind Linkage = MachineLinkageKind::LocalInternal;
            bool EmitRuntimeMachineCode = false;
            bool ExportInInkMetaEvalBody = false;
    };

    struct ResolvedGlobalAllocator
    {
            hir::DefId DeclDef;
            const hir::MonomorphKey* InstanceKey = nullptr;
            bool DefinedInCurrentPackage = false;
    };

    class GlobalAllocatorValidator final
    {
        public:
            explicit GlobalAllocatorValidator(SemaSession& Session);

            // 返回已绑定的全局分配器顶层 const 变量信息（无自定义分配器时返回空 optional）；违规报错 INK-S0960 / INK-S0961 / INK-S0966。
            std::expected<std::optional<ResolvedGlobalAllocator>, core::Diagnostic> validatePackageAllocator(std::span<const ModuleId> PackageModules) const;

        private:
            SemaSession& Session;
    };

    class FfiSymbolConflictChecker final
    {
        public:
            explicit FfiSymbolConflictChecker(SemaSession& Session);

            bool validatePackageFfiSymbols(std::span<const ModuleId> PackageModules) const;

        private:
            SemaSession& Session;
    };

    class ReachabilityCollector final
    {
        public:
            using EntryPointResolverHook = std::function<std::vector<hir::DefId>(const SemaSession&, std::span<const ModuleId>)>;

            ReachabilityCollector(SemaSession& Session, const SemaServices& Services);

            void setEntryPointResolverHook(EntryPointResolverHook Hook);
            bool collectPackageReachability(std::span<const ModuleId> PackageModules, std::span<const hir::HirModule* const> HirModules, std::span<const hir::HirInitHookEntry> InitHooks, std::optional<ResolvedGlobalAllocator> GlobalAllocator);

            std::span<const EmittedSymbolPlan> symbolPlans() const noexcept;
            std::span<const EmittedTypePlan> reachableRuntimeTypes() const noexcept;
            std::span<const EmittedTypePlan> reachableReflectTypes() const noexcept;
            std::optional<ResolvedGlobalAllocator> globalAllocator() const noexcept;

        private:
            void traceRuntimeRoots(std::span<const ModuleId> PackageModules, std::span<const hir::HirModule* const> HirModules, std::span<const hir::HirInitHookEntry> InitHooks, std::optional<ResolvedGlobalAllocator> GlobalAllocator);
            void traceComptimeEvalBodyRoots(std::span<const ModuleId> PackageModules, std::span<const hir::HirModule* const> HirModules);

            SemaSession& Session;
            const SemaServices& Services;
            EntryPointResolverHook EntryPointHook;
            std::vector<EmittedSymbolPlan> Plans;
            std::vector<EmittedTypePlan> RuntimeTypes;
            std::vector<EmittedTypePlan> ReflectTypes;
            std::optional<ResolvedGlobalAllocator> BoundGlobalAllocator;
    };
} // namespace ink::sema
```

---

### arch-sema-init-order

**三阶段启动调度：模块 `#[init]` 钩子与运行期动态全局初始化** `[DONE]`

`InitHookScheduler` 严格按 [`basic-init-hook`](../../semantic/01-basic-concepts.md#basic-init-hook)、[`basic-global-init`](../../semantic/01-basic-concepts.md#basic-global-init) 与 [`basic-init-order`](../../semantic/01-basic-concepts.md#basic-init-order) 分两阶段协作：单包 Phase 5 完成包内校验与元数据发布，AOT 最终链接阶段（及 InkVM 模块加载阶段）完成跨包三阶段全局启动归并调度：

1. **收集与按 `i64` 优先级分组**：
   - 在 Phase 5 排序前，先为 Phase 3/4 经 [`ModuleInstantiationRegistry`](expand.md#arch-sema-decorators) 生成并归属各请求模块的**全部顶层产物**（含动态初始化全局变量、`#[init]` 钩子与其他顶层声明），紧接请求模块 Phase 1 展开声明之后按 [`meta-instantiation-output`](../../semantic/08-comptime-and-metaprog.md#meta-instantiation-output) 确定性顺序补配连续 `ExpandedOrder`。随后收集包内所有合法 `#[init]` 顶层函数（按 `Priority: i64` 升序分桶），以及包含至少一个运行期动态初始化全局/静态字段（`GlobalInitKind::DynamicRuntime`）的模块动态初始化聚合入口（`mangleModuleDynamicGlobalInit(M)`），并将 `(Priority: i64, CanonicalModulePath, ExpandedOrder, MangledHookSymbol)`、`ModuleDynamicGlobalInit` 与过滤后的 `ModuleImportEdge` 一并写入 [`.inkmeta`](../inkmeta/schema.md#arch-inkmeta-interface)。
2. **构建模块级传递依赖闭包**：
   - 单包校验使用本包 [`ModuleGraph`](resolve.md#arch-sema-module-graph)；AOT 最终链接阶段汇聚全部参与链接包的 `.inkmeta` 模块导入边（显式 `import` / `from ... import` 并集隐式基础模块依赖 `std.builtin` / `std.core` / `DefaultMap`，**严格过滤 `ModuleDepKind::DisambiguationProbe` 探针边**；其中普通模块的 `ImplicitCore` 展开为全部 `std.core` 模块，而 `BootstrapMode::BuildingCore` 下 `std.core` 内部模块不产生自依赖），在全程序参与模块集合上计算跨包传递可达矩阵 `TransitivelyDependsOn(A, B)`。
   - **穿透无钩子中间模块**：即使中间模块 `M`（无论同包或跨包）在当前优先级组 `P` 内未声明任何 `#[init]` 函数，只要 `A` 依赖 `M` 且 `M` 依赖 `B`，仍诱导优先级组 `P` 内的约束边 `B -> A`（`B` 先于 `A`）。
3. **阶段 1 与阶段 3：`#[init]` 组内环检测与确定性拓扑排序（Kahn + 最小堆）**：
   - 将全部 `#[init]` 钩子按 `Priority < 0`（阶段 1）与 `Priority >= 0`（阶段 3）拆分为两组区间，区间内按 `i64` 优先级升序依次调度各优先级组 `P`。
   - 对每个 `i64` 优先级组 `P` 独立构造参与模块集合 `V_P` 与诱导边集 `E_P = { (B, A) | A, B ∈ V_P, A != B, TransitivelyDependsOn(A, B) }`。
   - 维护所有入度为 `0` 的模块组成的最小堆，比较键为**逐段 UTF-8 字节序规范模块路径**（`compareCanonicalModuleSegments`：按 `.` 切分后逐段做无符号字节序比较，较短前缀排在较长路径前，如 `a.b` 早于 `a.b.c`）。
   - 每次弹出最小模块 `M`，将其在组 `P` 内的所有 `#[init]` 函数按 [`ExpandedOrder`](session.md#arch-sema-session) 升序写入结果序列，并递减后继模块入度。
   - 若堆空后仍有未输出模块，则组 `P` 内存在同包模块循环依赖（跨包循环已在 Phase 0 经 [`INK-S0110`](diagnostics.md#模块导入与查询环-ink-s0100) 拦截）：定位环上最小字典序 SCC，输出完整闭环路径并报告 [`INK-S0965`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
4. **阶段 2：运行期动态全局与静态字段初始化（SCC 缩点拓扑序 + 循环 SCC 内确定性字典序）**：
   - 在全部 `priority < 0` `#[init]` 钩子之后、默认 `priority = 0` 及全部 `priority >= 0` `#[init]` 钩子之前执行。
   - 对全程序过滤后的模块依赖图执行 Tarjan SCC 缩点（得到无环 SCC DAG；跨包无环已由 Phase 0 保证）：
     - 在 SCC DAG 上执行 Kahn + 最小堆拓扑排序：以每个入度为 `0` 的 SCC 内**最小规范模块路径**（`compareCanonicalModuleSegments`）作为堆比较键，保证被依赖模块（含所有上游依赖包）先于依赖方执行；
     - **同包循环导入 SCC 内部不报编译错误**：同一 SCC 内的全部模块直接按 `compareCanonicalModuleSegments` 升序依次调用其模块级动态全局初始化聚合入口 `mangleModuleDynamicGlobalInit(M)`；
     - 每个模块内部按声明的 `ExpandedOrder` 升序依次执行各运行期动态全局/静态字段的 `DynamicGlobalInit` 函数体（带 `NeedsInitGuard == true` 的泛型动态静态字段经一次性 `InitGuard` 保证跨 TU 仅构造并登记退出析构一次；`NeedsExitDestructor == true` 的对象在构造完成后立即经 `__ink_register_global_dtor` 注册逆序退出析构）。
5. **跨优先级组与 AOT 链接期合成**：不同优先级组 `P1 != P2` 分别建图排定，所有 `priority < 0` 钩子严格先于阶段 2 动态全局初始化，阶段 2 严格先于所有 `priority >= 0` 钩子；AOT 最终链接驱动调用 `scheduleProgramStartup` 获取全程序三阶段有序启动计划 `ProgramStartupPlan`（所有符号名均由 [`sema::SymbolMangler`](types.md#arch-sema-mangler) 统一生成，不含 `\01` 前缀），并由 [`AotProgramInitSynthesizer`](../codegen/driver.md#arch-codegen-driver) 合成单一确定性入口桩 `__ink_run_all_init_hooks()`。

```cpp
namespace ink::sema
{
    struct InitHookCandidate
    {
            hir::DefId FuncDef;
            ModuleId OwnerModule;
            std::int64_t Priority = 0;
            std::uint32_t ExpandedOrder = 0;
            core::SourceId Source;
            core::SourceRange Span;
    };

    struct ProgramInitHookDesc
    {
            std::string CanonicalModulePath;
            std::string MangledHookSymbol;
            std::int64_t Priority = 0;
            std::uint32_t ExpandedOrder = 0;
    };

    struct ProgramModuleDynamicInitDesc
    {
            std::string CanonicalModulePath;
            std::string MangledModuleDynamicInitSymbol;
    };

    struct ProgramModuleDepDesc
    {
            std::string FromModulePath;
            std::string ToModulePath;
    };

    struct ProgramStartupPlan
    {
            std::vector<ProgramInitHookDesc> NegativeInitHooks;              // 阶段 1：priority < 0
            std::vector<ProgramModuleDynamicInitDesc> ModuleDynamicGlobalInits; // 阶段 2：SCC 拓扑 + 循环 SCC 内字典序动态全局初始化
            std::vector<ProgramInitHookDesc> NonNegativeInitHooks;           // 阶段 3：priority >= 0
    };

    class InitHookScheduler final
    {
        public:
            explicit InitHookScheduler(const SemaSession& Session);

            // 单包 Phase 5：校验包内同优先级组无环并输出包级 HirInitHookEntry[] 供 .inkmeta 发布。
            std::expected<std::vector<hir::HirInitHookEntry>, core::Diagnostic> validateAndCollectPackageInitHooks(std::span<const ModuleId> PackageModules, std::span<const InitHookCandidate> Candidates) const;

            // AOT 最终链接阶段：跨全部参与包归并 StartupInitHook、ModuleDynamicGlobalInit 与模块导入边，输出全局确定性三阶段启动计划；同优先级组内成环报 INK-S0965。
            static std::expected<ProgramStartupPlan, core::Diagnostic> scheduleProgramStartup(std::span<const ProgramInitHookDesc> AllHooks, std::span<const ProgramModuleDynamicInitDesc> AllDynamicInits, std::span<const ProgramModuleDepDesc> AllModuleEdges);

            // 规范模块路径逐段 UTF-8 字节序比较（短前缀优先于长路径）。
            static int compareCanonicalModuleSegments(std::string_view LeftPath, std::string_view RightPath) noexcept;

        private:
            std::vector<std::vector<std::uint8_t>> computeTransitiveModuleClosure(std::span<const ModuleId> PackageModules) const;

            const SemaSession& Session;
    };
} // namespace ink::sema
```
