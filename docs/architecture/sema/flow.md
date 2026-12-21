# `ink::sema::flow` 结构化流敏感分析：构造、移动、清理与发散

- **源码路径**：`src/include/ink/sema/flow/`（`flow_analyzer.h`、`flow_state.h`、`constructor_flow.h`、`divergence_checker.h`）、`src/lib/sema/flow/`
- **关联规范**：[`mem-struct-copy`](../../semantic/03-memory-and-ownership.md#mem-struct-copy)、[`mem-raii-move`](../../semantic/03-memory-and-ownership.md#mem-raii-move)、[`mem-copy-assign`](../../semantic/03-memory-and-ownership.md#mem-copy-assign)、[`mem-raii-assign`](../../semantic/03-memory-and-ownership.md#mem-raii-assign)、[`place-const-ref-view`](../../semantic/03-memory-and-ownership.md#place-const-ref-view)、[`init-syntax-scope`](../../semantic/04-calls-and-lifecycle.md#init-syntax-scope)–[`init-complete`](../../semantic/04-calls-and-lifecycle.md#init-complete)、[`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order)、[`drop-rebuild`](../../semantic/04-calls-and-lifecycle.md#drop-rebuild)–[`drop-defer-control`](../../semantic/04-calls-and-lifecycle.md#drop-defer-control)、[`flow-for-classic`](../../semantic/05-expressions-and-flow.md#flow-for-classic)、[`flow-switch`](../../semantic/05-expressions-and-flow.md#flow-switch)、[`flow-noreturn`](../../semantic/05-expressions-and-flow.md#flow-noreturn)

---

### arch-sema-flow

**基于单层 HIR 的前向格数据流分析框架** `[DONE]`

Ink 的控制流完全结构化（无 `goto`、无 `switch` 贯穿、无异常展开），`FlowAnalyzer` 直接在 [`TypeChecker`](check.md#arch-sema-typecheck) 经 [`HirBuilder::sealBeforeFlow`](../hir/builder.md#arch-hir-builder) 产出的可控可变视图 [`hir::MutableHirFuncBody`](../hir/builder.md#arch-hir-builder)（零 `const_cast`、底层 `std::deque` 缓冲防扩容悬垂）上执行结构化前向数据流遍历，随后由 [`HirBuilder::finalizeAfterFlow`](../hir/builder.md#arch-hir-builder) 封口冻结为只读 `const HirFuncBody*`。流分析同步完成五项强耦合校验与回填：

1. 两阶段构造器委托环与字段精确一次初始化检查（[`arch-sema-construction`](#arch-sema-construction)）；
2. 局部绑定首次初始化、移出、重建、循环回边、同调用表达式直接借用 vs 移出冲突（[`INK-S0822`](diagnostics.md#所有权构造与流分析-ink-s0800)）与 `return x` 隐式移动判定（回填 `HirReturnStmt::TransferKind`，[`arch-sema-move-drop`](#arch-sema-move-drop)）；
3. `HirAssignStmt::Mode` 写入分类回填（含隐式 `Derived -> Base` 切片回补）与 `DropFlagId` 条件清理标志分配（含跨退出点汇合与循环体入口清零）；
4. `defer` 绑定初始化检查、按 `defer` 所在块生命周期约束移出冲突与跳转越界封堵；
5. 纯结构化控制流不可落出（含块体 `comptime for` 的 `HirBlockStmt::BreakTargetId`）与 `#[noreturn]` 验证（[`arch-sema-divergence`](#arch-sema-divergence)）。

## `FlowState` 五态汇合与循环不动点

对函数内每个拥有槽 `LocalSlotId` 维护 `SlotState`。`FlowState::join` 只汇合可达分支，均不可达时保持 `IsDiverged`。对两个可达状态，`joinSlot` 按以下顺序匹配，左右对称。

| 条件 | 结果 |
| --- | --- |
| 相同 | 保留原状态 |
| 任一侧是 `MaybeInitialized` | `MaybeInitialized` |
| 任一侧是 `Initialized` | `MaybeInitialized` |
| 两侧均无活值且状态不同 | `DeadAfterMaybeInit` |

`DeadAfterMaybeInit` 表示没有活值但可能有过初始化。按 [`mem-raii-assign`](../../semantic/03-memory-and-ownership.md#mem-raii-assign) 对可写绑定使用重建路径，不能据此证明延迟 `const` 从未写过。其余状态按分量汇合。基类已构造的 `AllPaths` 和 `ManuallyDestroyed` 取交集，`AnyPath` 取并集。字段位图见[构造检查](#arch-sema-construction)，各目标循环的未恢复移出集合见[回边校验](#arch-sema-move-drop)。

**循环求解**

1. 按循环层初始化[追踪集合](#arch-sema-move-drop)，将首次进入状态保存在 `EntrySnapshot`。经典 `for` 在头部初始化完成后保存。从该状态开始，按 [`flow-for-classic`](../../semantic/05-expressions-and-flow.md#flow-for-classic) 构造入边和回边。对 `while`、经典 `for`，循环头是条件入口。条件真路径进入体，正常体尾与靶向本轮的 `continue` 在清理后汇合，再经可选步进回到条件入口。对 `do-while`，循环头是体入口，正常体尾与本轮 `continue` 汇合后执行条件，只有真路径返回体入口。
2. 每轮以 `join(EntrySnapshot, 所有可达回边)` 计算新循环头，直到完整 `FlowState` 与上一轮相等。求解时 `EmitDiagnostics = false`。每轮重建本轮跳转累积器，对外层跳转使用临时副本，不向外提交中间结果。此阶段不发诊断，不写 `JoinedExitStateBySlot`，不分配标志，也不修改 HIR。
3. 在稳定的循环头上再遍历一次，继承外层 `EmitDiagnostics`。仅正式遍历提交诊断和回填，嵌套循环服从同一约束。把指向外层的跳转交给该层本轮的累积器。出口汇合条件假路径和靶向本循环的可达 `break`，可达性由[结构化发散判定](#arch-sema-divergence)决定。

- **`defer` 流敏感活跃位集、作用域清理与嵌套隔离**：`FlowAnalyzer` 在进入函数时为每条静态 `DeferReg` 语句按 `(CleanupScopeId, ActionIndex)` 分配确定性位索引并记录只读元数据表 `DeferEntries`（保存 `{OwnerScope, BoundSlots}`），在 `FlowState` 内以位集 `ActiveDeferBits` 精确追踪当前路径已激活的 `defer`（分支汇合 `FlowState::join` 对 `ActiveDeferBits` 取按位或；正常块退出以及 `break`/`continue` 退出作用域区间 `[FromScope, TargetScope)` 时，清除所有归属被退出作用域的位）。查询 `isSlotBoundByActiveDefer(State, Slot)` 时检查是否存在绑定该槽的活跃位；同时用 `ActiveDeferBoundaryScopes` 栈记录当前所在 `defer` 块边界，分析 `DeferBody` 时在克隆的 `FlowState` 上运行（支持嵌套 `defer` 且允许移出 `defer` 块自身声明的局部变量，仅禁止移出外层绑定）。
- **块体 `comptime for` 可跳出块（`HirBlockStmt::BreakTargetId != 0`）**：进入带非零 `BreakTargetId` 的块时压入 `LoopExitAccumulator`，将块内靶向该 ID 的可达 `break`/`continue` 状态与正常块尾状态在块出口执行 `FlowState::join` 并更新发散标志。
- **逻辑短路与条件表达式**。`&&`、`||`、`orelse` 和 [`HirConditionalExpr`](../hir/nodes.md#arch-hir-exprs) 分别分析可达路径，在正常出口用 `FlowState::join` 合并状态。条件地点在各分支内检查目标是否已初始化且未移出。合流时另取各正常入边直接依赖的根槽集合的并集，沿后续内联投影传递，供[直接借用与移出冲突](../../semantic/03-memory-and-ownership.md#mem-raii-move)和[赋值目标检查](../../semantic/03-memory-and-ownership.md#mem-raii-assign)使用。非 `#[final] class` 地点还须保留可能指向基类子对象的来源信息，供写入模式判定使用。合流不产生新的可移出槽，不能用其中一个根槽的初始化标志代表整个选择。

---

### arch-sema-construction

**两阶段构造的委托环检查、字段确定性初始化与完成点计划** `[DONE]`

`ConstructorFlowChecker` 在 `FlowAnalyzer` 进入 `__construct__` 时激活，完整执行 [`init-definite`](../../semantic/04-calls-and-lifecycle.md#init-definite) 与 [`init-complete`](../../semantic/04-calls-and-lifecycle.md#init-complete)：

1. **首条可执行语句与委托环检测**：
   - `ConstructorFlowChecker` 在 [`TypeChecker` 已展开的构造器首部](check.md#arch-sema-typecheck)核验委托及基类调用的位置和互斥性（[`INK-S0830`](diagnostics.md#所有权构造与流分析-ink-s0800)），检查实参中的 `self` 或 `super` 访问（[`INK-S0831`](diagnostics.md#所有权构造与流分析-ink-s0800)）。
   - `verifyNoDelegationCycle` 沿 [`CtorDelegationTarget`](query.md#查询种类与键定义) 返回的直接委托边遍历，使用 `InstantiatedDeclKey{CtorDef, InstanceKey}` 维护当前路径。先检查目标是否已在路径上，命中即报 [`INK-S0832`](diagnostics.md#所有权构造与流分析-ink-s0800)。对新模板层按[实例化深度规则](generics.md#arch-sema-generics-instantiate)调用 `pushDelegationDepthFrame` 后再跟随该边，退出路径时逆序恢复。遍历只查询直接目标，不请求下一个完整函数体。
2. **`MustInitFieldBits` 与 `MayInitFieldBits` 双位图精确一次追踪**：
   - 对本级每个直接实例字段 `f`（即 `NominalTypeInfo::Fields` 自 `DirectFieldStartIndex` 起的切片）维护两位：`MustInitFieldBits[f]`（所有到达路径均已写）与 `MayInitFieldBits[f]`（至少一条到达路径已写）。汇合点 `MustInitFieldBits` 取按位与，`MayInitFieldBits` 取按位或（在稳定的循环头上检查重复初始化）。
   - 委托构造器（`HirFuncBody::IsDelegatingConstructor == true`）在委托返回后将全部本级字段置为 `MustInit = 1, MayInit = 1`，并同步置位 `State.BaseConstructedOnAllPaths = State.BaseConstructedOnAnyPath = true`。
   - 写入 `self.f = expr`：先按当前状态分析右值 `expr`，再校验目标仅限本级直接实例字段（Stage 1 禁止写入基类字段，违者报 [`INK-S0838`](diagnostics.md#所有权构造与流分析-ink-s0800)）且 `MayInit[f] == 0`（若 `MayInit[f] == 1`，即使 `f` 为 `var` 亦立即报 [`INK-S0834`](diagnostics.md#所有权构造与流分析-ink-s0800)），合法时回填 `AssignmentMode::FirstOrRebuildInit` 并置位 `MustInit`/`MayInit`；禁止分片写入 `self.origin.x = 0` 或解构写入 `(self.a, self.b) = pair`（[`INK-S0835`](diagnostics.md#所有权构造与流分析-ink-s0800)）。
   - 读取/借用/取址本级字段 `self.f`：仅当 `MustInit[f] == 1` 时合法，否则报 [`INK-S0836`](diagnostics.md#所有权构造与流分析-ink-s0800)。
   - 任何正常返回路径出口须满足全部本级字段 `MustInit[f] == 1`，否则逐字段报 [`INK-S0837`](diagnostics.md#所有权构造与流分析-ink-s0800)。
3. **第一阶段 `self` 严格封锁**：
   - 整个 `__construct__` 函数体内（直至正常退出）严禁 `&self`、传出/捕获 `self`、转接口视图、调用自身实例方法（含 `super.m()`、`T.m(self)`、`self.__call__()`）或在 `defer` 中访问 `self` 及其字段，即使最后一个字段已初始化完毕亦报 [`INK-S0838`](diagnostics.md#所有权构造与流分析-ink-s0800)。
4. **目标槽与完成点计划**。在创建 [`ConstructPlan`](../hir/nodes.md#arch-hir-exprs) 时按 [`init-complete`](../../semantic/04-calls-and-lifecycle.md#init-complete) 选择下表首个匹配项，`FlowAnalyzer` 在封口前核对结果。完整对象的普通构造包括由调用点直接降级的合成逐字段构造。

| 目标与操作 | `InstallTargetVptr` | `InitHooksToRun` |
| --- | --- | --- |
| `DelegatedSelf` 或 `BaseSubobject` | `false` | 空 |
| `CompleteObject` 最外层普通构造，包括选中了委托构造器的调用 | 目标为 `class` 时置位 | 目标类型的 `CompleteInitHookChain` |
| `CompleteObject` 的 `SynthesizedMemberwiseCopy` | 目标为 `class` 时置位 | 空 |
| `UserCopyCtorCall`、结果槽转发及其余直接值操作 | `false` | 空 |

普通构造与逐字段拷贝完成后先按标志安装目标虚表，再依序执行计划中的钩子。用户 `__copy__` 按普通返回值方法分析，无隐藏参数或附加返回标志。方法体内部的显式构造表达式独立建计划，即使返回槽由外层拷贝提供，也不继承外层的目标角色。

---

### arch-sema-move-drop

**局部绑定状态追踪、赋值模式回填、`DropFlag` 分配与 `defer` 校验** `[DONE]`

进入函数流分析时通过 [`LintSnapshotGuard`](diagnostics.md#arch-sema-lint-allow) 恢复 `Body.InheritedAllowLintMask`。

## 1. 读取、移出与循环回边校验

- **使用前已初始化证明与直接借用/移出冲突**：读取、借用、取址（含 `new[&x]`）、字段/元素投影赋值要求 `SlotState == Initialized`；`Uninitialized` 报 [`INK-S0801`](diagnostics.md#所有权构造与流分析-ink-s0800)，`MovedFrom` / `DeadAfterMaybeInit` 报 [`INK-S0802`](diagnostics.md#所有权构造与流分析-ink-s0800)，`MaybeInitialized` 报 [`INK-S0803`](diagnostics.md#所有权构造与流分析-ink-s0800)。对赋值左侧投影链及 `HirAssignStmt::IsCompoundAssign == true` 的复合赋值（如 `x += take(move(x))`、`arr[consume(arr)] = 1`、`p.f = take(move(p))`），右侧求值完后均核验目标槽/基槽未被同表达式移出；对 `HirCallExpr`、`HirConstructExpr`、`HirHeapNewExpr` 与 `HirPlacementNewExpr`，按求值顺序追踪已被被调方（如 `f(consume(move(f)))` 中被借用的可调用槽 `f`）、接收者（`&self`/`&const self`）或前置实参（`HirBindRefExpr`、`forward` `MutRef`/`ConstRef`，**含行内子对象投影如 `g(s.field, move(s))` 的根拥有槽**）直接借用的局部拥有槽，若后续实参移出同一根拥有槽则报 [`INK-S0822`](diagnostics.md#所有权构造与流分析-ink-s0800)。
- **移出校验（`HirExprKind::MoveSlot` / `OwnedRvalue` `forward(x)`）**：
  - 校验类型满足 `IsNonMovable == false`（[`INK-S0810`](diagnostics.md#所有权构造与流分析-ink-s0800)）；
  - 校验目标为可整体移出的局部拥有绑定（或临时宿主的合法部分移出投影，见 [`mem-raii-move`](../../semantic/03-memory-and-ownership.md#mem-raii-move)）；禁移动 `comptime const`、引用、闭包捕获、全局/静态、持久左值子投影（[`INK-S0811`](diagnostics.md#所有权构造与流分析-ink-s0800)），禁移动 `isSlotBoundByActiveDefer(State, slot) == true` 的绑定（[`INK-S0813`](diagnostics.md#所有权构造与流分析-ink-s0800)）；
  - 若处于非泛型处且类型平凡可拷贝，发出可抑制告警 [`INK-S9002`](diagnostics.md#语义告警与-lint-表-ink-s9000)；
  - 将整槽移出目标置为 `SlotState::MovedFrom`。
- **循环回边与 `continue` 不变量**：
  - 按 [`mem-raii-move`](../../semantic/03-memory-and-ownership.md#mem-raii-move) 为每个活跃循环收集 `TrackedSlots`，包含首次入口尚未初始化的外层拥有绑定和经典 `for` 头单槽。每轮独立声明的体内局部值和 `for-in` 绑定不计入该轮的集合。延迟 `const` 的循环写入另按 [`flow-for-classic`](../../semantic/05-expressions-and-flow.md#flow-for-classic) 与首次入口快照检查（[`INK-S0804`](diagnostics.md#所有权构造与流分析-ink-s0800)）。
  - `FlowState::PendingMovesByLoop` 与活跃循环栈逐层对应。整槽移出在全部跟踪该槽的层上置位，整体重建成功后清除，路径汇合取并集。在每条可达 `continue`（含标签）、步进入口和回边上检查目标层，非空报 [`INK-S0814`](diagnostics.md#所有权构造与流分析-ink-s0800)。转出内层时先保留仍活跃的外层记录再汇入目标，重新进入下一轮时仅清空本层。退出循环的边移除该层，槽本身的状态仍参与出口汇合。
- **`return x;` 局部拥有绑定三步判定（[`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order)）**：适用于所有运行期函数与 `comptime func` 中与返回类型**精确同型**的局部拥有绑定槽本身（派生类按值上转切片 `Derived -> Base` 须拷贝构造进入返回槽，局部 `comptime const` 与已冻结的 `comptime var` 快照走普通读取/物化，均不适用本规则）：
  1. 若 `x` 为已落位 `IsNonMovable` 绑定 → 报 [`INK-S0815`](diagnostics.md#所有权构造与流分析-ink-s0800)；
  2. 若 `isSlotBoundByActiveDefer(State, x) == true` → 改用拷贝构造返回值（不可拷贝报 [`INK-S0816`](diagnostics.md#所有权构造与流分析-ink-s0800)），经 `MutableBody.patchReturnTransfer(..., ReturnTransferKind::DirectOrCopy)` 保持原槽 `DropFlag`；
  3. 否则提升为隐式 `move(x)`，回填 `MutableBody.patchReturnTransfer(..., ReturnTransferKind::ImplicitMove)`，置 `SlotState::MovedFrom` 并跳过块退出析构。

## 2. 赋值模式判定与 `DropFlag` 按需分配

按 [`mem-raii-assign`](../../semantic/03-memory-and-ownership.md#mem-raii-assign) 以右侧求值结束后的状态选择操作，直接联合体字段写入使用 [`TypeChecker` 预置模式](check.md#arch-sema-hir-hooks)。其余 `HirAssignStmt` 根据最外层隐式转换前的来源类型、`OriginalSourceCategory` 与下表回填 `MutableBody.patchAssignStmt`。

| 目标槽状态与条件 | 回填 `AssignmentMode` |
| --- | --- |
| 延迟初始化 `Uninitialized`（`var` 或 `const`），或可写 `MovedFrom` / `DeadAfterMaybeInit` 绑定整体重建（**复合赋值 `IsCompoundAssign == true` 严禁落入本项**，必须要求目标已初始化） | 若右值来自左值拷贝（非移出/纯右值），先按类型校验可拷贝构造性（普通类型查 `isCopyConstructible`，`union` 查 `isPlainCopyableUnion`，违者报 [`INK-S0819`](diagnostics.md#所有权构造与流分析-ink-s0800)）；回填 `FirstOrRebuildInit`（若源为隐式 `Derived -> Base`，经 `MutableBody.buildCast(...)` 回补 `ClassValueSliceCopy`） |
| 已初始化且选择[拷贝赋值](../../semantic/03-memory-and-ownership.md#mem-copy-assign)的 `struct` 或 `class`。保留 `Derived` 原对象以便经基类视图赋值 | 检查可拷贝赋值性及 `!IsNonMovable`（[`INK-S0820`](diagnostics.md#所有权构造与流分析-ink-s0800)）。按 [`layout-packed`](../../semantic/09-layout-and-ffi.md#layout-packed) 递归检查用户 `__assign__` 涉及的源与目标对齐（[`INK-S0446`](diagnostics.md#类型布局与-ffi-ink-s0400)）。用 `CustomCopyAssign` 保存自定义或合成方法。仅能证明按位写入等价时才退化为 `TrivialBitwiseStore`，未对齐访问用 1 字节对齐 |
| `Initialized` 或 `MaybeInitialized` 的整个 `union` | 按 [`mem-union-pod`](../../semantic/03-memory-and-ownership.md#mem-union-pod) 校验所有可达路径（左值来源校验 `isPlainCopyableUnion`，违者报 [`INK-S0819`](diagnostics.md#所有权构造与流分析-ink-s0800)），合法时使用 `TrivialBitwiseStore` |
| `MaybeInitialized` 的非联合体局部拥有绑定 | 分别验证两条路径，按原始来源类别、类型和派生关系选 `ConditionalInitOrCopyAssign`（分别填 `CopyCtorMethod` 和 `CopyAssignMethod`）或 `ConditionalDropThenMoveReplace`。后者仅在已有值需要析构时执行清理。 |
| 其余已初始化目标（校验非 `IsNonMovable`、无引用/非引用 `const` 字段阻断整体替换，否则报 [`INK-S0821`](diagnostics.md#所有权构造与流分析-ink-s0800)；右值来自左值拷贝时同步校验 `isCopyConstructible`，否则报 [`INK-S0819`](diagnostics.md#所有权构造与流分析-ink-s0800)） | 平凡按位类型取 `TrivialBitwiseStore`（未对齐标量取 `UnalignedPackedScalarOp`），其余非平凡类型取 `DropThenMoveReplace` |

**初始化标志与清理动作**

1. 正式遍历时，用 `JoinedExitStateBySlot` 汇合声明作用域内所有可达退出点（块尾、`return`、`break`、`continue`）。记录每个需分流的赋值点。`union` 不分配槽标志或自动清理动作。
2. 非联合体槽在存在条件赋值，或需要自动析构且出口汇合为 `MaybeInitialized` 时，由 `ensureDropFlag` 为该槽分配一个 `DropFlagId`。条件赋值需要的标志不受 `HasTrivialDrop` 影响。封口前让该槽的全部写入、移出和清理点引用同一编号，包括早于分配点的语句。
3. 清理动作独立按 [`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order) 和 [`drop-trivial`](../../semantic/04-calls-and-lifecycle.md#drop-trivial) 选择。需自动析构且出口恒有活值的槽使用 `DropSlotUnconditional`，可能有活值的槽使用 `DropSlotIfFlagged`。无活值或无需析构时不执行清理，若已经登记了动作，用 `replaceCleanupAction` 原位替换为 `Inactive`。保留 [`ActionIndex`](../hir/nodes.md#arch-hir-stmts) 的稳定性。
4. **帧入口**。解释器与代码生成器先将标志清零。根据[物理签名](../hir/types.md#arch-hir-types)完成绑定后，按值形参、按值 `self` 与 `OwnedRvalue` 槽从 `Initialized` 开始，已分配的标志置真。引用槽不登记为拥有槽。合成逐字段构造直接使用[字段目标槽](types.md#arch-sema-nominal-hierarchy)。
5. **帧内更新**。条件赋值按右侧求值结束时的标志分流。`SlotInit` 或 `Assign` 完成初始化、重建或替换后置真，原地拷贝赋值保持原值。`HirMoveSlotExpr`、隐式移动返回和已执行的条件析构清零对应标志。循环内有标志的局部槽在其声明所属容器入口由 `MutableBody.buildSetDropFlag(Flag, false)` 构造清零语句并按容器种类插入：普通块调用 `MutableBody.prependStmtToBlock`（包括循环内嵌套块），循环体内 `switch` / 经典 `for` 的头部 `InitStmts` 分别调用 `MutableBody.prependStmtToSwitchInit` / `MutableBody.prependStmtToForInit`，外层存活槽不随内层重置。

## 3. `defer` 校验与流分析辅助告警

- 在 `HirStmtKind::DeferReg` 位置：扫描 `DeferBody` 直接引用的全部外层局部槽，逐一校验 `SlotState == Initialized`（否则报 [`INK-S0840`](diagnostics.md#所有权构造与流分析-ink-s0800)）并在 `State.ActiveDeferBits` 中置位该 `defer` 对应的位索引；若 `DeferBody` 经指针或引用别名访问在作用域退出前可能失效的目标，发可抑制告警 [`INK-S9012`](diagnostics.md#语义告警与-lint-表-ink-s9000)；
- 在克隆后的 `FlowState` 上检查 `DeferBody` 本身（压入 `ActiveDeferBoundaryScopes`）：禁止移出声明于当前 `defer` 边界之外的局部绑定（[`INK-S0841`](diagnostics.md#所有权构造与流分析-ink-s0800)）并禁止 `return`/`break`/`continue` 逃出 `defer` 块（[`INK-S0860`](diagnostics.md#所有权构造与流分析-ink-s0800)）。
- **流分析辅助告警**：离开每个词法清理作用域时，对未被读取或借用的具名局部绑定发 [`INK-S9001`](diagnostics.md#语义告警与-lint-表-ink-s9000)，跳过 [`Name == core::NAME_None` 的匿名槽](check.md#arch-sema-typecheck)。对 `HirExprKind::PlacementNew`（豁免 `IsDirectUnionFieldAddr == true` 的合法 `new[&u.f]`）指向处于 `Initialized`/`MaybeInitialized` 态且满足 `!HasTrivialDrop || IsNonMovable` 的局部槽（如 `Pin` 或 RAII 句柄，同时维护建议性 `ManuallyDestroyed` 标记位在 `ExplicitDeinit`/`PtrTake` 时置位并在重建时清零，避免对合法的 `x.__deinit__(); new[&x] T();` 误报）发 [`INK-S9013`](diagnostics.md#语义告警与-lint-表-ink-s9000)。

---

### arch-sema-divergence

**纯结构化控制流不可落出与 `#[noreturn]` 校验** `[DONE]`

`FlowAnalyzer` 在同一遍历中严格落实 [`flow-noreturn`](../../semantic/05-expressions-and-flow.md#flow-noreturn)、[`flow-for-classic`](../../semantic/05-expressions-and-flow.md#flow-for-classic) 与 [`flow-switch`](../../semantic/05-expressions-and-flow.md#flow-switch)，**绝不对一般运行期条件做常量折叠**，直接消费 HIR 节点上的 `CondIsLiteralTrue` 与 `CasesCoverFullDomain` 标志：

- **发散语句归纳**：`return`、`break`、`continue`、`HirUnreachableStmt`、无条件求值静态发散表达式的语句、头部初始化语句 `InitStmts` / 判别式 `Scrutinee` / 初始条件 `Cond` 本身发散的 `if`/`switch`/`while`/`for`/`do-while`、所有分支均发散且含 `else` 的 `if`、无靶向可达 `break` 且省略条件或条件为字面量 `true` 的循环、循环体发散且无靶向可达 `break`/`continue` 的 `do-while`、静态穷举且全部可达分支发散且无靶向可达 `break` 的 `switch`，以及带 `BreakTargetId != 0` 且块尾发散且无靶向可达跳出的可跳出块。
- **函数体出口检查**：
  - 标有 `#[noreturn]` 的带体函数/方法/Lambda：体内发现任何可达 `return` 报 [`INK-S0870`](diagnostics.md#所有权构造与流分析-ink-s0800)，函数体末尾可达落出报 [`INK-S0871`](diagnostics.md#所有权构造与流分析-ink-s0800)。
  - 返回非 `void` 的普通函数/方法/Lambda：函数体末尾可达落出报 [`INK-S0872`](diagnostics.md#所有权构造与流分析-ink-s0800)。
  - 静态不可达后续语句按 [`LintScopeStack`](diagnostics.md#arch-sema-lint-allow) 发告警 [`INK-S9005`](diagnostics.md#语义告警与-lint-表-ink-s9000)（不报错，仍检查静态类型）。

## 核心类、字段与接口

```cpp
namespace ink::sema
{
    enum class SlotState : std::uint8_t
    {
        Uninitialized,
        DeadAfterMaybeInit,
        MovedFrom,
        Initialized,
        MaybeInitialized,
    };

    struct DeferEntryMeta
    {
            hir::CleanupScopeId OwnerScope;
            std::uint32_t ActionIndex = 0;
            std::vector<hir::LocalSlotId> BoundSlots;
    };

    struct FlowState
    {
            std::vector<SlotState> LocalSlotStates;
            std::vector<std::uint8_t> ManuallyDestroyed; // 建议性标记，仅用于抑制合法 __deinit__/ptrTake 后 new[&x] 的 INK-S9013 误报
            std::vector<std::uint64_t> ActiveDeferBits;  // 按 DeferEntryMeta 索引的流敏感活跃 defer 位集（join 取按位或，离开作用域清零对应位）
            std::vector<std::vector<std::uint64_t>> PendingMovesByLoop;
            std::vector<std::uint64_t> MustInitFieldBits;
            std::vector<std::uint64_t> MayInitFieldBits;
            bool BaseConstructedOnAllPaths = false;
            bool BaseConstructedOnAnyPath = false;
            bool IsDiverged = false;

            bool operator==(const FlowState& Other) const noexcept = default;
            static FlowState join(const FlowState& Left, const FlowState& Right);
            static SlotState joinSlot(SlotState Left, SlotState Right) noexcept;
    };

    struct LoopExitAccumulator
    {
            std::uint32_t LoopOrSwitchId = 0;
            bool IsLoop = false;
            FlowState EntrySnapshot;
            std::vector<std::uint64_t> TrackedSlots;
            std::size_t LoopDepthIndex = 0;
            bool HasReachableBreak = false;
            bool HasReachableContinue = false;
            std::optional<FlowState> JoinedBreakState;
            std::optional<FlowState> JoinedContinueState;
    };

    class ConstructorFlowChecker final
    {
        public:
            ConstructorFlowChecker(SemaSession& Session, const SemaServices& Services, hir::TypeId OwnerType);

            bool verifyNoDelegationCycle(hir::DefId StartCtorDef, const hir::MonomorphKey* InstanceKey, core::SourceId Source, core::SourceRange Span) const;
            bool onFieldWrite(std::uint32_t DirectFieldIndex, FlowState& State, core::SourceId Source, core::SourceRange Span) const;
            bool onFieldRead(std::uint32_t DirectFieldIndex, const FlowState& State, core::SourceId Source, core::SourceRange Span) const;
            bool onDirectSelfUse(core::SourceId Source, core::SourceRange Span) const;
            bool verifyNormalExitAllFieldsInitialized(const FlowState& State, core::SourceId Source, core::SourceRange Span) const;

        private:
            SemaSession& Session;
            const SemaServices& Services;
            hir::TypeId OwnerType;
            std::uint32_t DirectFieldStartIndex = 0;
            std::uint32_t DirectFieldCount = 0;
            bool HasDirectBaseClass = false;
    };

    class FlowAnalyzer final
    {
        public:
            FlowAnalyzer(SemaSession& Session, const SemaServices& Services, hir::MutableHirFuncBody& MutableBody);

            // 在 HirBuilder::sealBeforeFlow() 产出的可变视图 MutableHirFuncBody 上执行流分析并回填；调用方随后调用 finalizeAfterFlow() 冻结。
            bool analyzeFunction(bool IsConstructor, hir::TypeId ConstructedOwnerType);

        private:
            void analyzeBlock(const hir::HirBlockStmt* Block, FlowState& State, bool EmitDiagnostics);
            void analyzeStmt(const hir::HirStmt* Statement, FlowState& State, bool EmitDiagnostics);
            void analyzeExpr(const hir::HirExpr* Expression, FlowState& State, bool EmitDiagnostics);
            void classifyAndAnnotateAssign(const hir::HirAssignStmt* Assign, FlowState& State, bool EmitDiagnostics);
            void checkLoopBackEdge(const LoopExitAccumulator& Target, const FlowState& CurrentState, core::SourceRange BackEdgeSpan, bool EmitDiagnostics);
            void checkDeferRegistration(hir::CleanupScopeId DeferScope, std::uint32_t DeferEntryIndex, const hir::HirBlockStmt* DeferBody, FlowState& State, core::SourceRange DeferSpan, bool EmitDiagnostics);
            void clearDeferBitsInScopeRange(FlowState& State, hir::CleanupScopeId FromScope, hir::CleanupScopeId StopBeforeScope) const noexcept;
            bool isSlotBoundByActiveDefer(const FlowState& State, hir::LocalSlotId Slot) const noexcept;
            void recordScopeExitStates(hir::CleanupScopeId Scope, const FlowState& ExitState);
            hir::DropFlagId ensureDropFlag(hir::LocalSlotId Slot);

            SemaSession& Session;
            const SemaServices& Services;
            hir::MutableHirFuncBody& MutableBody;
            std::optional<ConstructorFlowChecker> CtorChecker;
            std::vector<LoopExitAccumulator> ActiveControlTargets;
            std::vector<hir::CleanupScopeId> ActiveDeferBoundaryScopes;
            std::vector<DeferEntryMeta> DeferEntries;
            std::vector<std::optional<SlotState>> JoinedExitStateBySlot;
            bool HasErrors = false;
    };
} // namespace ink::sema
```
