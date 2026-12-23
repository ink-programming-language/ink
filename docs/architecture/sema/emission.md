# `ink::sema::emission` 包级封口、可达性规划与 `#[init]` 调度

- **源码路径**：`src/include/ink/sema/emission/`（`reachability_collector.h`、`init_hook_scheduler.h`、`package_seal_validators.h`）、`src/lib/sema/emission/`
- **关联规范**：[`basic-init-hook`](../../semantic/01-basic-concepts.md#basic-init-hook)、[`basic-init-order`](../../semantic/01-basic-concepts.md#basic-init-order)、[`basic-program-entry`](../../semantic/01-basic-concepts.md#basic-program-entry)、[`basic-vis-default`](../../semantic/01-basic-concepts.md#basic-vis-default)、[`mem-new-delete`](../../semantic/03-memory-and-ownership.md#mem-new-delete)、[`ffi-link-symbol`](../../semantic/09-layout-and-ffi.md#ffi-link-symbol)

---

### arch-sema-emission

**包级可达性收集、链接可见性提升与全局唯一性封口校验** `[DONE]`

Phase 5（[`SemaDriver::runPhase5SealPackage`](driver.md#arch-sema-driver)）在所有模块 SCC 完成 Phase 1–4 且零语义错误后执行，负责把会话内分散的 HIR 模块、泛型单态化产物与全局声明收拢为确定性的链接与元数据发布计划。

## 1. 全局唯一性与 FFI 符号冲突封口校验

1. **`GlobalAllocatorValidator`（[`mem-new-delete`](../../semantic/03-memory-and-ownership.md#mem-new-delete)）**：
   - 扫描本包 `PackageModules` 及 `Session.loadedDependencyModules()`（经 `ModuleInterface::globalAllocator()`）中的 `#[globalAllocator]` 标记：同一编译包（及可见依赖图）内出现多个 `#[globalAllocator]` 报 [`INK-S0960`](diagnostics.md#编译期求值反射与封口-ink-s0900)（无直接依赖关系的兄弟包由[程序链接前核验](../inkmeta/schema.md#arch-inkmeta-link)检查）。
   - [属性解码](expand.md#arch-sema-attr-pipeline)先检查挂载对象。[初始化分类](query.md#arch-sema-global-init)不满足分配器要求时报 [`INK-S0966`](diagnostics.md#编译期求值反射与封口-ink-s0900)。在具体类型的主定义上按 [`mem-new-delete`](../../semantic/03-memory-and-ownership.md#mem-new-delete) 选取两项方法，检查原声明的属性和签名，不能仅比较擦除 `#[noreturn]` 后的函数类型。方法不合格报 [`INK-S0961`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
   - 记录 `DefinedInCurrentPackage` 标记，使仅引用上游依赖包分配器的下游包不重复发射 `__ink_heap_alloc` / `__ink_heap_free` 桥接强符号。
2. **共享定义的收集**。Phase 5 通过 [`SemaCompileOutput`](driver.md#arch-sema-driver) 交付发射计划、定型 HIR 与反射计划。按 [`ffi-shared-definition`](../../semantic/09-layout-and-ffi.md#ffi-shared-definition) 收齐共享实体及其语义结果，其中 `ReachabilityCollector::sharedTypes()` 还收录没有独立机器符号的具体类型。目标 ABI 就绪后，由 [`InkMetaSerializer` 统一生成比较载荷与摘要](../inkmeta/schema.md#arch-inkmeta-link)。

### arch-sema-link-symbols

**外部符号封口** `[DONE]`

`FfiSymbolConflictChecker` 在包内封口时扫描[外部声明](../../semantic/09-layout-and-ffi.md#ffi-link-symbol)，按定义身份消除重复路径，保留每份声明的来源，包括未使用的导入。以[目标修饰](session.md#arch-sema-target)后的符号名字节为唯一分组键，不按定义模块拆分。

- `checkGroup` 只处理同名组内的显式 FFI 声明投影，直接按 [`ffi-link-symbol`](../../semantic/09-layout-and-ffi.md#ffi-link-symbol) 比较。`TypeKey` 取[完整规范类型键](../../semantic/09-layout-and-ffi.md#ffi-type-key)，`IsReadonly` 对函数为空，对变量取声明只读性，有无值即可区分符号种类。按定义模块规范路径和展开序排列组内声明，各项与首项对照。返回首个冲突及对应下标，供包内、[链接与加载](../codegen/driver.md#arch-codegen-link-symbols)定位双方。
- 包内的导入与导出相撞、重复导出、不兼容导入依次报 [`INK-S0962`、`INK-S0963`、`INK-S0964`](diagnostics.md#编译期求值反射与封口-ink-s0900)，在代码生成前停止。单条声明的互斥检查见[属性解码](expand.md#arch-sema-attr-pipeline)。
- `validatePackageFfiSymbols` 还按当前目标的 C 符号修饰查询[固定运行时入口](../codegen/emit.md#aot-运行时入口)。对已能判定的冲突（如同名普通导出、把函数入口导入为数据）报 [`INK-S0969`](diagnostics.md#编译期求值反射与封口-ink-s0900)。保留同名导入及来源供[发射前核验](../codegen/driver.md#arch-codegen-link-symbols)检查物理签名。生成定义以实际外链计划为准，不能把运行时入口伪装成普通 `#[linkExport]` 交给 `checkGroup`。

## 2. 运行期与跨包编译期双重可达性收集（`ReachabilityCollector`）

### arch-sema-template-reachability

**公开模板和延迟分支** `[DONE]`

`ReachabilityCollector` 在扫描具体 HIR 前，先从公开模板、可对外展开的片段及它们引用的私有模板建立保留集。迭代至没有新依赖，按声明身份与实例键去重。

- 已绑定的引用使用 `Phase1Binding`。尚未定型的分支、拼接与动态成员名遵照[依赖名查找](../../semantic/07-generics.md#gen-dependent-lookup)，按已知的名字、候选类别、查找作用域、接收者静态类型及定义点可见扩展逐步限定集合。只排除确定不可能命中的声明。某项未知就保留该维度的全部可能，完全无法界定时保留定义环境可达的全部声明及所需扩展、成员与生命周期入口。不做分支选择、代入、求值或提前诊断。
- 模板保留[可重放的语法和绑定](../inkmeta/schema.md#arch-inkmeta-template)，包含尚未触发[方法体检查](generics.md#arch-sema-generics-instantiate)的成员。只需语法重放的声明留在模板保留集，可作为实际入口的具体依赖分别加入下列运行期与求值体工作队列。仅私有机器定义被跨包引用时也应用下述链接可见性规则，不改源码可见性。已发布依赖由原定义包提供，不能从缺少具体 HIR 推断分支无依赖。
- 用定义包未实例化的 `f[B]` 回归。仅命中 `B` 时调用私有 `helper()`，消费包只持有产物，首次实例化须能链接或解释调用。未命中时不检查该分支。

**两类可达集**

计算下列两类根集合时，按宿主实例键排除仅因公开性或宿主可达而入选的方法（含泛型 `extend`）。保留由实际使用、分派表和其他必需入口引入的具体实现。Phase 2–4 建立签名、定型操作与分派表时用同一组边和入口收集[实例化任务](generics.md#arch-sema-generics-instantiate)，Phase 5 只遍历已完成的具体结果。

两趟遍历共用下列 HIR 边。沿直接调用、函数引用、闭包构造及其调用与析构体、构造器与初始化钩子、[赋值与返回计划](../hir/nodes.md#arch-hir-stmts)、按值上转、显式与自动清理、虚表及接口表的所有实现槽递归追踪。对 `HirConstructExpr::IsRepeat`，始终访问来源，再按[重复序列的目标槽计划](../hir/nodes.md#重复序列的来源与目标槽)判断是否需要元素拷贝。需要时从已定型的元素类型取得 [`NominalTypeInfo::CopyCtor`](../hir/types.md#arch-hir-types)，数组和元组递归访问子项，不再执行重载决议。对[动态数组元素初始化](../hir/nodes.md#arch-hir-element-init)，`DefaultInitElement` 递归访问 `ElementInit` 整棵子树，保留默认式引用的私有辅助入口及跨包求值体。`CopyInitElement` 按 `IntrinsicTargetType` 追踪拷贝入口。

1. **运行期机器码可达集（驱动 `EmittedSymbolPlan` 与 `RuntimeReflectPlanner`）**：
   - **根集合**：包内全部 `public` 具体运行期函数/方法/全局变量、`public` `extend` 方法、库级 `public` 具体名义类型与接口（包含其私有/合成生命周期方法 `__construct__`/`__init__`（`CompleteInitHookChain`）/`__copy__`/`__assign__`/`__move_assign__`/`__deinit__`/`drop_in_place`/`delete_thunk`、私有字段生命周期方法以及 `public struct`/`union` 字段行内默认值表达式与 `public attribute`/`decorator` 默认实参所引用的辅助函数/全局）、全部 `#[linkExport]` 符号、模块钩子、[实例启动计划](#arch-sema-init-order)中每个动作指向的具体入口与目标、全部运行期动态初始化全局变量与静态字段的 `DynamicGlobalInit` 函数体及其模块级聚合入口 `mangleModuleDynamicGlobalInit(M)`、所有 [`NeedsExitDestructor`](../hir/nodes.md#arch-hir-containers) 为真的存储及对应清理入口、本包定义的 `#[globalAllocator]` **顶层 `const` 全局变量本体**及其 `alloc`/`free` 分配器方法、可达运行期名义类型的全部虚表与接口表槽位（[`VTableLayout::MethodSlots` 与 `InterfaceTableLayout::MethodImplSlots`](../hir/types.md#arch-hir-types)）、所有 `public comptime const` 与 `public static comptime const` 可物化常量及其引用的内部函数/静态全局/`TypeDesc`/`RuntimeTypeInfoVal`/`InterfaceImplType`/`ComptimeReadonlyCopy`、被 `public` 默认实参/`public` `quote` 或 [模板保留集](#arch-sema-template-reachability) 引用的同包 `private` 具体运行期辅助函数与全局变量、[单测分派入口](#单测函数的可达性)以及[选定的程序入口](#程序入口的选择)。[公开签名校验](resolve.md#公开签名校验)不裁剪实现依赖。
   - **协程计划**。从可达的[协程体](../hir/nodes.md#arch-hir-async)追踪 `HirCoroutinePlan::HandleCtor`、`HirAwaitExpr::Operand`、`HirYieldStmt::Value`、结果、元素与保存槽类型，以及只在取消或生成器提前销毁时出现的清理和释放入口，含未启动时的形参和拥有环境析构与部分初始化的子对象析构。工厂沿用原符号计划，[私有调度入口](../codegen/emit.md#arch-codegen-async)随该定义发射。按下述链接规则保留跨包所需的构造器及其依赖。[取项适配器](check.md#arch-sema-generators)由普通调用边触达。对 `HirGeneratorNextExpr` 一并收集三个已绑定构造器的具体实例，含跨包使用的私有入口。句柄槽的[清理依赖](../runtime/README.md#arch-runtime-task)沿 [`NominalTypeInfo::DropInPlace`](../hir/types.md#arch-hir-types) 收集完整析构入口。
   - **链接可见性决策（`MachineLinkageKind`）**：
     - 先按[定义提供方和共享身份](../../semantic/09-layout-and-ffi.md#ffi-shared-definition)区分外部引用、本地共享定义和本地普通定义。由依赖包提供的定义仅记 `ExternalDecl`。本地共享定义即使被继承或公开接口引用也保持下述可合并链接。强定义提升只适用于本地普通定义。
     - 源码级 `VisibilityKind::Private` 与机器级链接属性严格正交（[`basic-vis-default`](../../semantic/01-basic-concepts.md#basic-vis-default)）：对下项共享定义之外的实体，凡模块 `A` 内的 `private` 辅助函数、全局变量、生命周期方法（含 `private __init__`/`__deinit__`/`drop_in_place`/`delete_thunk`）、显式接口实现或私有非泛型类型的元数据（`TypeDesc`/虚表/接口表）被本包另一模块 `B` **或者被本包任意对外公开接口**（包括**单模块库包**内的 `public` 类型、`public` 默认实参、模板保留集、`public` `quote`、公开 `#[reflect]` 元数据或公开 `comptime const` 物化值）直接或间接引用，`.inkmeta` 中仍标记 `Private`，但机器码链接属性必须提升为 `ExternalStrong`（使用带定义方规范模块路径的唯一修饰名，不污染 C 符号空间，物理可见性由[后端符号壳](../codegen/emit.md#arch-codegen-globals)确定），彻底杜绝单模块库包跨包链接出现未定义符号。
     - 调用方本地单态化生成的**共享泛型函数、共享泛型名义类型运行期静态字段、成员方法/虚表/接口表/`TypeDesc`/RTTI**以及[实例私有产物](expand.md#arch-sema-decorators)的可达定义（含辅助全局、动态初始化体和钩子）使用 `LinkOnceOdr`，由[后端](../codegen/emit.md#arch-codegen-globals)根据目标格式和[规范修饰名](types.md#arch-sema-mangler)落实 COMDAT，确保多目标文件链接时自动归并。
     - 普通模块钩子和模块聚合入口 `mangleModuleDynamicGlobalInit(M)` 使用 `ExternalStrong`。静态退出登记引用的存储与清理入口也按跨目标文件引用处理，保留共享定义的链接方式和显式导出名。普通入口与共享入口分别写入[启动清单](../inkmeta/schema.md#arch-inkmeta-module-init)，作为[包优化前保留定义的依据](../codegen/emit.md#arch-codegen-globals)。
     - `#[linkImport]` 声明生成 `ExternalDecl`（仅声明不发射定义体）。`AvailableExternally` 仅预留给跨包优化内联视图，不作为强符号发射。
   - **运行期类型收集**。对根和每条边按[具体实例的运行期资格](../../semantic/10-reflection.md#reflect-runtime)筛选。纯编译期实例只保留编译期视图和[逻辑分派表](types.md#arch-sema-layout-ffi)，不能因公开性、标注或虚槽单独产生机器入口、`TypeDesc` 或 RTTI。不得按单个模板实参的资格裁剪整个实例。
     - `reachableRuntimeTypes()` 收集库级公开具体名义类型和接口、所有标有 `#[reflect]` 的具体运行期实例、运行期表达式与存储所需类型、分派表涉及的实现、直接及间接基类与接口索引中的接口，以及 `dynCast`、`is`、运行期反射查询和字段、Tag 所需的具体目标。仅作身份比较的目标也要保留类型键，无需对象布局。按上述链接决策填写 `EmittedTypePlan`。[运行期反射表](../../semantic/10-reflection.md#reflect-runtime)所需子集由 `reachableReflectTypes()` 返回，含物化句柄的目标。
     - **跨包继承**。对外可继承的 `public class` 和 `public interface` 即使未标注 `#[reflect]`，也遍历其字段类型、实现接口及运行期 Tag 记录类型。把下游生成反射表所需的元数据计为公开接口引用，沿用上述链接决策。
     - **运行期 Tag**。在这些目标及其可反射成员的[绑定属性](expand.md#arch-sema-attr-pipeline)中读取 `AppliedAttribute::MaterializedRuntimeTagVal`，沿已物化常量递归收集记录类型与重定位引用的类型、函数及存储。新发现的目标回到同一工作队列，按完整身份去重。收敛后才由 [`RuntimeReflectPlanner`](reflect.md#arch-sema-reflect-runtime) 组装 `RuntimeTagRecord`。
2. **跨包编译期求值体可达集（驱动 `.inkmeta` [`CheckedHirEvalBody`](../inkmeta/schema.md#arch-inkmeta-bodies)）**：
   - **根集合**：在本包的具体定义中选取全部 `public` 非模板普通函数、`public` `extend` 方法、公开或可达名义类型的非模板方法与协议方法、`public` 非模板 `comptime func`、展开期与校验期 `public decorator`，以及全部被 `public comptime const`、`public static comptime const`、属性、`public struct`/`union` 字段默认值、`public attribute`/`decorator` 默认实参、`public` 函数默认实参或模板保留集引用的具体函数（若构建 `std.builtin` / `std.core`，额外包含全部绑定语言项方法）。
   - **资格与递归**。对根和每条传递边先使用[解释器的调用资格判定](comptime.md#arch-sema-callable)。只为合格的同包具体定义设置 `ExportInInkMetaEvalBody` 并递归扫描其求值体。引用导入函数、外部 ABI 函数或[协程及取项适配器](../inkmeta/schema.md#arch-inkmeta-async)时保留签名和符号，不要求其求值体，也不在扫描时诊断调用。序列化使用[双形态函数体编码](../inkmeta/schema.md#arch-inkmeta-bodies)。

### 闭包入口的可达性

沿 [`HirCastExpr::ClosureToFuncPtr`](../hir/nodes.md#arch-hir-exprs) 及可达常量中的 [`FunctionSym`](../inkmeta/schema.md#arch-inkmeta-values) 追踪具体闭包调用体。运行期转换和静态重定位另按[单槽入口键](types.md#闭包的单槽入口)收集 `closureEntryPlans()`，对同一键只安排一次本包发射。原调用体的提供包按跨包引用保留其入口，覆盖从公开接口取得、在消费包才发生转换的闭包。即使本包没有调用，也要在原调用体的 `EmittedSymbolPlan` 中置 `RetainForExternalUse`，交给[后端保留](../codegen/emit.md#单槽闭包转发桩)。消费包为所用目标生成[转发桩](../codegen/emit.md#单槽闭包转发桩)，通过原调用入口转发，不能因闭包来自依赖就只生成外部声明。

对有捕获异步闭包的直接调用，沿[接收者表达式](../hir/nodes.md#arch-hir-async)追踪实际用到的环境初始化操作。擦除此类闭包时，沿 `EraseClosureToFuncValue` 按[目标表项](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)同时保留常规调用桩、接管桩及所需销毁桩，追踪擦除点选定的捕获拷贝入口、工厂及其清理依赖。即使本包只返回函数值也不得删去仅消费包会使用的桩。各桩分别按[符号身份](types.md#arch-sema-mangler)及相应链接属性登记。

不同包可以独立生成的同键转发桩统一用 `LinkOnceOdr`，其余桩按普通定义的跨模块与公开接口引用确定链接可见性。共享桩参与[共享定义核验](../inkmeta/schema.md#arch-inkmeta-link)与[取址入口合并](../codegen/emit.md#arch-codegen-globals)。

### 单测函数的可达性

在[单测版本](../toolchain/workspace/scheduler.md#arch-workspace-test-graphs)中，Phase 4 收敛后按模块展开序收集[已校验的测试函数](expand.md#arch-sema-test-selection)。每个含测试的模块合成一个 `func(u32) -> void` 分派入口，按从零起的模块内测试序号直接调用相应 `DefId`。在原模块绑定私有目标。合成声明名选模块内首个未使用的 `inkTestDispatchN`，`N` 从 0 递增。用[普通函数符号修饰](types.md#arch-sema-mangler)取得分派符号，与测试、分派入口及序号一起写入 [`SemaSession::recordUnitTest`](session.md#arch-sema-session)。

`ReachabilityCollector` 从同一份记录取得各分派入口，标记 [`RetainForExternalUse`](../codegen/emit.md#arch-codegen-globals)，沿其直接调用边保留测试本体。分派入口按跨目标文件引用生成 `ExternalStrong` 定义，不加入语言模块的公开名称索引。

### 程序入口的选择

`ReachabilityCollector::collectPackageReachability` 在遍历运行期根前读取 [`SemaSessionOptions::IsExecutableRoot`](session.md#arch-sema-session)。为真时，用 `CurrentPackageName` 定位根模块，按 [`basic-program-entry`](../../semantic/01-basic-concepts.md#basic-program-entry) 核对模块根作用域合并后的重载集、定义模块、`SemDeclHeader` 与 `SemFunctionDetail::Signature`。校验失败时，报 [`INK-S0117`](diagnostics.md#模块导入与查询环-ink-s0100) 并停止封口。成功时将 `DefId` 保存为 `ProgramEntry`，即使入口是私有函数也追踪其调用边。非可执行根包保持空值。

[宿主适配器](../codegen/driver.md#宿主入口适配器)通过 `SemaCompileOutput` 的 `Reachability->programEntry()` 取得此结果。回归覆盖单文件私有入口、仅导入同名函数、合并导入后重载、非根模块同名函数和库目标无入口。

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
            bool RetainForExternalUse = false;
            bool ExportInInkMetaEvalBody = false;
    };

    struct EmittedClosureEntryPlan
    {
            ClosureEntryKey Key;
            hir::DefId CallTarget;
            const hir::MonomorphKey* CallInstance = nullptr;
            ModuleId EmittingModule;
            MachineLinkageKind Linkage;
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

    struct FfiSymbolSignature
    {
            bool IsExport;
            std::span<const std::uint8_t> TypeKey;
            std::optional<bool> IsReadonly;
    };

    enum class FfiConflictKind : std::uint8_t
    {
        ImportExport,
        DuplicateExport,
        IncompatibleImports,
    };

    class FfiSymbolConflictChecker final
    {
        public:
            explicit FfiSymbolConflictChecker(SemaSession& Session);

            bool validatePackageFfiSymbols(std::span<const ModuleId> PackageModules) const;
            static std::optional<std::pair<FfiConflictKind, std::size_t>> checkGroup(std::span<const FfiSymbolSignature> Group);

        private:
            SemaSession& Session;
    };

    class ReachabilityCollector final
    {
        public:
            ReachabilityCollector(SemaSession& Session, const SemaServices& Services);

            std::optional<hir::DefId> programEntry() const noexcept;
            bool collectPackageReachability(std::span<const ModuleId> PackageModules, std::span<const hir::HirModule* const> HirModules, std::span<const hir::HirInitHookEntry> InitHooks, std::span<const hir::HirInstanceStartupPlan> InstanceStartups, std::optional<ResolvedGlobalAllocator> GlobalAllocator);

            std::span<const EmittedSymbolPlan> symbolPlans() const noexcept;
            std::span<const EmittedClosureEntryPlan> closureEntryPlans() const noexcept;
            std::span<const hir::TypeId> sharedTypes() const noexcept;
            std::span<const EmittedTypePlan> reachableRuntimeTypes() const noexcept;
            std::span<const EmittedTypePlan> reachableReflectTypes() const noexcept;
            std::optional<ResolvedGlobalAllocator> globalAllocator() const noexcept;

        private:
            void traceRuntimeRoots(std::span<const ModuleId> PackageModules, std::span<const hir::HirModule* const> HirModules, std::span<const hir::HirInitHookEntry> InitHooks, std::span<const hir::HirInstanceStartupPlan> InstanceStartups, std::optional<ResolvedGlobalAllocator> GlobalAllocator);
            void traceComptimeEvalBodyRoots(std::span<const ModuleId> PackageModules, std::span<const hir::HirModule* const> HirModules);

            SemaSession& Session;
            const SemaServices& Services;
            std::optional<hir::DefId> ProgramEntry;
            std::vector<EmittedSymbolPlan> Plans;
            std::vector<EmittedClosureEntryPlan> ClosureEntries;
            std::vector<hir::TypeId> SharedTypes;
            std::vector<EmittedTypePlan> RuntimeTypes;
            std::vector<EmittedTypePlan> ReflectTypes;
            std::optional<ResolvedGlobalAllocator> BoundGlobalAllocator;
    };
} // namespace ink::sema
```

---

### arch-sema-init-order

**三阶段启动调度：模块 `#[init]` 钩子与运行期动态全局初始化** `[DONE]`

`InitHookScheduler` 严格按 [`basic-init-hook`](../../semantic/01-basic-concepts.md#basic-init-hook)、[`basic-global-init`](../../semantic/01-basic-concepts.md#basic-global-init) 与 [`basic-init-order`](../../semantic/01-basic-concepts.md#basic-init-order)处理模块内与跨模块两级计划。

**生成实例启动计划**。Phase 5 遍历已提交的 [`InstanceOutputPlan::Outputs`](expand.md#arch-sema-decorators)，按各自的[声明位置](expand.md#arch-sema-decl-position)依次访问顶层辅助声明及其嵌套具体类型成员。收集钩子和需要动态初始化的全局、静态字段。按展平后的动作顺序从零连续编号为 [`HirInstanceAction::ExpandedOrder`](../hir/nodes.md#arch-hir-containers)，跨所有装饰器和优先级共用一套序号。用[符号修饰器](types.md#arch-sema-mangler)绑定入口。按 `HostPathBytes` 排列各宿主的完整计划，排除会话内任务顺序的影响。计划内的动作不再写入模块钩子表或动态初始化表。

**生成模块内动态初始化全序**。Phase 5 对每个模块调用 `InitHookScheduler::buildModuleDynamicInitEntries`。从本模块 `DynamicRuntime` 定义中排除已进入实例计划的动作，按 [HIR 目标身份](../hir/nodes.md#arch-hir-containers)去重。由[声明位置](expand.md#arch-sema-decl-position)沿父链反转得到模块到声明的 `Path`，按数值字典序排列，公共前缀下短链在前。验证序号可表示后从零连续编号，逐项调用 `HirModule::addDynamicInitEntry`，供[模块初始化表](../inkmeta/schema.md#arch-inkmeta-module-init)使用。

**静态退出登记**。从[启动清单](../inkmeta/schema.md#arch-inkmeta-module-init)接收 `ProgramStaticExitDesc`，以完整 `StorageKey` 归并并核对同一存储的排序信息和两个符号。按[退出清理顺序](../../semantic/01-basic-concepts.md#basic-global-init)对本次新取得的存储排序。模块路径用 `compareCanonicalModuleSegments`，组内路径字节和序号分开比较。

**程序启动计划**。`validateAndCollectPackageInitHooks` 在封口时收集普通模块钩子，联合实例计划校验包内已知的同组依赖。将两类计划和依赖交给[元数据发布](../inkmeta/schema.md#arch-inkmeta-module-init)。最终链接前由[程序级核验器](../inkmeta/schema.md#arch-inkmeta-link)检查完整清单。`scheduleProgramStartup` 只接收核验通过的符号投影，按 `HostPathBytes` 保留每个宿主的一份计划。调度接口的适用范围见[装载边界](#arch-sema-loaded-state)。

1. **固定依赖图**。单包校验读取定格后的 [`ModuleGraph`](resolve.md#arch-sema-module-graph)，程序调度读取[各包启动清单](../inkmeta/schema.md#arch-inkmeta-module-init)。按 [`basic-init-order`](../../semantic/01-basic-concepts.md#basic-init-order) 展开隐式依赖，`ImplicitCore` 展开到实际模块，排除 `ConservativeCandidate` 和 `DisambiguationProbe`。若 A 依赖 B，建边 `B → A`。纳入所有边的端点以及有钩子或动态初始化入口的孤立模块。实例动作按 `CanonicalModulePath` 归组，即使定义模块来自其他包且自身没有入口。
2. **共享缩点图**。每份固定图只做一次 Tarjan 强连通分量（SCC）分解。保留模块到分量的映射、按 `compareCanonicalModuleSegments` 排序的分量成员、去重的分量后继和初始入度。各阶段复用这张有向无环图。按[三阶段顺序](../../semantic/01-basic-concepts.md#basic-init-order)分组，只在需要遍历时重置工作入度和就绪队列。图及工作空间为 `O(V + E)`，无需传递闭包。
3. **钩子组**。预先按阶段、`Priority` 和模块归组。组内只有一个模块时直接按下述模块内顺序输出，跳过标记、重置和遍历。多模块组单独标记本组有钩子的模块。同一分量若标记两个不同模块，取最小违规分量中最小的两个标记模块，沿原图各找一条到对方的路径，拼成闭环报 [`INK-S0965`](diagnostics.md#编译期求值反射与封口-ink-s0900)。路径按模块序广度优先查找。否则每个分量至多有一个标记模块。
   - 用 Kahn 算法处理就绪分量。零入度的无标记分量进普通队列，有标记分量按**标记模块**的规范路径进最小堆。初始及每次弹堆后先排空普通队列，连同在此期间新就绪的无标记分量一起移除，递减后继入度并分流入队。
   - 此时堆中恰为本组没有未执行前驱的模块。弹出堆顶，按[模块内顺序](../../semantic/01-basic-concepts.md#basic-init-order)输出该模块本组钩子。普通项用 `ExpandedOrder`，实例项用 `(HostPathBytes, ExpandedOrder)` 排序。随后移除该分量并更新后继。重复到本组结束。
4. **动态初始化**。在同一缩点图上做一次 Kahn 排序，全部就绪分量按分量最小成员入堆。逐分量按成员顺序输出已有的 `mangleModuleDynamicGlobalInit(M)`（消费上述模块表）及实例动态入口。后者沿用钩子组的实例排序键。析构登记见[启动代码发射](../codegen/emit.md#arch-codegen-functions)。
5. `scheduleProgramStartup` 将静态登记和排好序的启动入口写入 `ProgramStartupPlan`，交给[启动桩](../codegen/driver.md#arch-codegen-driver)。

验收时让 `a` 依赖无钩子的 `z`，`b` 独立，只有 `a` 和 `b` 有同组钩子。应先执行 `a`，直接过滤动态初始化序会误得 `b` 在前。再让 `z` 依赖 `b`，顺序应为 `b`、`a`。构造 `a` 与 `b` 互达，只有两者在同组均有钩子才报环。另用两个包分别请求同一宿主，交换包的输入顺序，确认每个实例动作只出现一次。让两份清单只在一个钩子的优先级上不同，须拒绝合并。

另以大量互异优先级的单模块组验证钩子阶段没有按组扫描全图。加入一个跨模块组，确认仅该组执行图遍历。

#### arch-sema-loaded-state

**初始闭包与追加批次的调度**

[`ProgramLinker`](../toolchain/driver/linker.md#arch-driver-linker) 在普通最终链接时对初始闭包调用 `scheduleProgramStartup`，由[启动桩](../codegen/driver.md#arch-codegen-driver)消费整份计划。调度器不持有跨批状态。支持 [`basic-runtime-loading`](../../semantic/01-basic-concepts.md#basic-runtime-loading) 的进程级装载器接收[受控装载批次](../toolchain/driver/linker.md#arch-driver-managed-load)，从首次装载起维护注册表。首批从空表开始，追加批次从上次提交的状态开始，都按下列顺序执行。

1. **固定输入**。注册表持有已装载各代的固定快照，保留原始定义、符号与启动清单，记录已绑定的入口和存储地址、分配器身份、已完成动作及实际退出登记。将全部固定快照与本批输入交给[程序级核验器](../inkmeta/schema.md#arch-inkmeta-link)。重定位前按 [`ffi-shared-definition`](../../semantic/09-layout-and-ffi.md#ffi-shared-definition) 为每个共享键选定原有绑定或预留新绑定，并检查 [`mem-new-delete`](../../semantic/03-memory-and-ownership.md#mem-new-delete) 的限制。无法将本批引用绑定到选定地址时停止准备。
2. **投影调度输入**。保留完整的 `ProgramModuleDepDesc` 图。其余四组输入先按[启动清单](../inkmeta/schema.md#arch-inkmeta-module-init)核验原始列表，再过滤已登记的 `StorageKey` 和已完成的动作。实例动作以 `HostPathBytes` 与原动作序号定位，普通动作以模块和入口身份定位。把所得五组投影交给同一 `scheduleProgramStartup`，在本批私有表中保留各计划项到原键的映射。
3. **执行与发布**。装载器按本批绑定重定位，在暂存区准备新增存储和静态退出登记。按 `ProgramStartupPlan` 调用入口，依实际完成情况记入动作与 [`basic-global-init`](../../semantic/01-basic-concepts.md#basic-global-init) 所需的退出登记。新绑定、映射和登记由本批独立持有，准备失败时统一释放，启动成功时与完成记录一并提交。失败边界由 [`basic-runtime-loading`](../../semantic/01-basic-concepts.md#basic-runtime-loading) 判定。

验收时先加载 B 的完整闭包，核对首批绑定和实际执行记录，再修改 `G[i32].s`，再加载使用同一实例的 C。核对两方的地址、当前值、函数指针、启动与清理次数。若 C 改了原始定义，在重定位前失败。另测准备失败后重试，核对原绑定、退出登记和运行时身份不变。在独立进程中分别让首个用户钩子刚进入就失败、产生外部副作用后失败，按 [`basic-runtime-loading`](../../semantic/01-basic-concepts.md#basic-runtime-loading) 检查终止和重试边界。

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

    struct ProgramInstanceActionDesc
    {
            std::uint32_t ExpandedOrder = 0;
            std::string MangledActionSymbol;
            std::optional<std::int64_t> Priority;
    };

    struct ProgramInstanceStartupDesc
    {
            std::string CanonicalModulePath;
            std::vector<std::uint8_t> HostPathBytes;
            std::vector<ProgramInstanceActionDesc> Actions;
    };

    struct ProgramStaticExitDesc
    {
            std::vector<std::uint8_t> StorageKey;
            std::string CanonicalModulePath;
            enum class Group : std::uint8_t
            {
                Allocator,
                Global,
                InstanceGlobal,
                StaticField,
            };
            Group OrderGroup;
            std::vector<std::uint8_t> OwnerPath;
            std::uint32_t Ordinal = 0;
            std::string StorageSymbol;
            std::string DropSymbol;
    };

    struct ProgramStartupPlan
    {
            std::vector<ProgramStaticExitDesc> StaticExits;
            std::vector<std::string> NegativeInitHooks;
            std::vector<std::string> ModuleDynamicGlobalInits;
            std::vector<std::string> NonNegativeInitHooks;
    };

    struct DynamicInitCandidate
    {
            const hir::HirGlobalVar* Global = nullptr;
            std::vector<std::uint32_t> Path;
    };

    class InitHookScheduler final
    {
        public:
            explicit InitHookScheduler(const SemaSession& Session);

            std::expected<void, core::Diagnostic> buildModuleDynamicInitEntries(hir::HirModule& Module, std::span<const DynamicInitCandidate> Candidates) const;

            // 单包 Phase 5，结合实例计划验证普通模块钩子，分类发布。
            std::expected<std::vector<hir::HirInitHookEntry>, core::Diagnostic> validateAndCollectPackageInitHooks(std::span<const ModuleId> PackageModules, std::span<const InitHookCandidate> Candidates, std::span<const hir::HirInstanceStartupPlan> InstanceStartups) const;

            // 归并已通过程序级核验的启动清单，按调用顺序输出入口符号。
            static std::expected<ProgramStartupPlan, core::Diagnostic> scheduleProgramStartup(std::span<const ProgramInitHookDesc> AllHooks, std::span<const ProgramModuleDynamicInitDesc> AllDynamicInits, std::span<const ProgramModuleDepDesc> AllModuleEdges, std::span<const ProgramInstanceStartupDesc> AllInstanceStartups, std::span<const ProgramStaticExitDesc> AllStaticExits);

            // 规范模块路径逐段 UTF-8 字节序比较（短前缀优先于长路径）。
            static int compareCanonicalModuleSegments(std::string_view LeftPath, std::string_view RightPath) noexcept;

        private:
            const SemaSession& Session;
    };
} // namespace ink::sema
```
