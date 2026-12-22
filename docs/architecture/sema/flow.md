# `ink::sema::flow` 结构化流敏感分析：构造、移动、清理与发散

- **源码路径**：`src/include/ink/sema/flow/`（`flow_analyzer.h`、`flow_state.h`、`constructor_flow.h`、`divergence_checker.h`）、`src/lib/sema/flow/`
- **关联规范**：[`mem-copy-protocol`](../../semantic/03-memory-and-ownership.md#mem-copy-protocol)、[`mem-struct-copy`](../../semantic/03-memory-and-ownership.md#mem-struct-copy)、[`mem-raii-move`](../../semantic/03-memory-and-ownership.md#mem-raii-move)、[`mem-copy-assign`](../../semantic/03-memory-and-ownership.md#mem-copy-assign)、[`mem-move-assign`](../../semantic/03-memory-and-ownership.md#mem-move-assign)、[`escape-ub-contract`](../../semantic/03-memory-and-ownership.md#escape-ub-contract)、[`mem-raii-assign`](../../semantic/03-memory-and-ownership.md#mem-raii-assign)、[`place-const-ref-view`](../../semantic/03-memory-and-ownership.md#place-const-ref-view)、[`init-syntax-scope`](../../semantic/04-calls-and-lifecycle.md#init-syntax-scope)–[`init-complete`](../../semantic/04-calls-and-lifecycle.md#init-complete)、[`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order)、[`drop-rebuild`](../../semantic/04-calls-and-lifecycle.md#drop-rebuild)–[`drop-defer-control`](../../semantic/04-calls-and-lifecycle.md#drop-defer-control)、[`flow-for-classic`](../../semantic/05-expressions-and-flow.md#flow-for-classic)、[`flow-switch`](../../semantic/05-expressions-and-flow.md#flow-switch)、[`flow-noreturn`](../../semantic/05-expressions-and-flow.md#flow-noreturn)

---

### arch-sema-flow

**基于单层 HIR 的前向格数据流分析框架** `[DONE]`

Ink 的控制流完全结构化（无 `goto`、无 `switch` 贯穿、无异常展开），`FlowAnalyzer` 直接在 [`TypeChecker`](check.md#arch-sema-typecheck) 经 [`HirBuilder::sealBeforeFlow`](../hir/builder.md#arch-hir-builder) 产出的可控可变视图 [`hir::MutableHirFuncBody`](../hir/builder.md#arch-hir-builder)（零 `const_cast`、底层 `std::deque` 缓冲防扩容悬垂）上执行结构化前向数据流遍历，随后由 [`HirBuilder::finalizeAfterFlow`](../hir/builder.md#arch-hir-builder) 封口冻结为只读 `const HirFuncBody*`。流分析同步完成五项强耦合校验与回填：

1. 两阶段构造器委托环与字段精确一次初始化检查（[`arch-sema-construction`](#arch-sema-construction)）；
2. 局部绑定首次初始化、移出、重建、循环回边、同调用表达式直接借用 vs 移出冲突（[`INK-S0822`](diagnostics.md#所有权构造与流分析-ink-s0800)）与 `return x` 隐式移动判定（回填 `HirReturnStmt::TransferKind`，[`arch-sema-move-drop`](#arch-sema-move-drop)）；
3. `HirAssignStmt::Mode`、`Plan` 与临时清理回填，`DropFlagId` 条件清理标志分配（含跨退出点汇合与循环体入口清零）。
4. `defer` 直接绑定、移出与跳转限制，以及实际访问点的失效别名检查。
5. 纯结构化控制流不可落出（含块体 `comptime for` 的 `HirBlockStmt::BreakTargetId`）与 `#[noreturn]` 验证（[`arch-sema-divergence`](#arch-sema-divergence)）。

## `FlowState` 五态汇合与循环不动点

对函数内每个拥有槽 `LocalSlotId` 维护 `SlotState`。`FlowState::join` 只汇合可达分支，均不可达时保持 `IsDiverged`。对两个可达状态，`joinSlot` 按以下顺序匹配，左右对称。

| 条件 | 结果 |
| --- | --- |
| 相同 | 保留原状态 |
| 任一侧是 `MaybeInitialized` | `MaybeInitialized` |
| 任一侧是 `Initialized` | `MaybeInitialized` |
| 两侧均无活值且状态不同 | `DeadAfterMaybeInit` |

`DeadAfterMaybeInit` 表示没有活值但可能有过初始化。按 [`mem-raii-assign`](../../semantic/03-memory-and-ownership.md#mem-raii-assign) 对可写绑定使用重建路径，不能据此证明延迟 `const` 从未写过。其余状态按分量汇合。基类已构造的 `AllPaths` 和 `ManuallyDestroyed` 取交集，`AnyPath` 取并集。字段位图见[构造检查](#arch-sema-construction)，各目标循环的未恢复移出集合见[回边校验](#arch-sema-move-drop)。[借用和恢复事实](#arch-sema-flow-lifetimes)独立于 `SlotState` 汇合。

**循环求解**

1. 按循环层初始化[追踪集合](#arch-sema-move-drop)，将首次进入状态保存在 `EntrySnapshot`。经典 `for` 在头部初始化完成后保存。从该状态开始，按 [`flow-for-classic`](../../semantic/05-expressions-and-flow.md#flow-for-classic) 构造入边和回边。对 `while`、经典 `for`，循环头是条件入口。条件真路径进入体，正常体尾与靶向本轮的 `continue` 在清理后汇合，再经可选步进回到条件入口。对 `do-while`，循环头是体入口，正常体尾与本轮 `continue` 汇合后执行条件，只有真路径返回体入口。条件发散时不产生真假后继，省略条件或 `CondIsLiteralTrue` 时不产生假边。`do-while` 的 `break` 直接进入循环出口，不经过尾条件。
2. `analyzeFunction` 先静默求解（`EmitDiagnostics = false`）。每轮重建跳转累积器，以 `join(EntrySnapshot, 所有可达回边)` 计算新循环头，与本轮头的完整 `FlowState` 比较。不相等时丢弃本轮出口和对外跳转，继续求解。相等时保留本轮的 `StableHead`、`ExitState` 和 `OuterJumps`。出口汇合条件假路径和靶向本循环的可达 `break`，二者都不存在时循环不可落出。指向外层的跳转按目标 ID 和种类分别汇合，保存的是沿该边清理并退出内层后的状态。
3. 静默阶段每个 `LoopTargetId` 只缓存最近一次稳定的 `LoopSummary`。同一循环在外层下一轮的完整入口状态及活跃目标的追踪集合不变时，直接复用出口和对外跳转。输入改变则重新求解该循环，嵌套各层按各自输入判断。求得或复用稳定结果时，只向调用层本轮的累积器提交一次对外跳转，不再遍历稳定轮。静默转移与正式遍历计算相同的流状态，不发诊断，不写 `JoinedExitStateBySlot`，不分配标志，也不修改 HIR。
4. 全函数收敛后从函数入口做一次正式遍历（`EmitDiagnostics = true`）。每次到达循环时用第 3 步的相同条件核对输入，直接以匹配的 `StableHead` 检查一轮，按实际访问的语句提交诊断、回填和跳转，不再叠加缓存的跳转。若多个退出点共用含循环的 `defer` 体且当前输入已被替换，只为该输入静默补求稳定头，不向正式遍历提交试算跳转。回填不得改变已经求解的控制流和转移结果。

**回归检查**。20 层入口状态不变、首轮即稳定的 `while` 嵌套，最内层 `ping();` 在静默求解和正式遍历中各访问一次。另测外层回边改变内层入口、跨层 `continue` 与 `break`，核对外层汇合只收到最终输入下的贡献。

- **块体 `comptime for` 可跳出块（`HirBlockStmt::BreakTargetId != 0`）**：进入带非零 `BreakTargetId` 的块时压入 `LoopExitAccumulator`，将块内靶向该 ID 的可达 `break`/`continue` 状态与正常块尾状态在块出口执行 `FlowState::join` 并更新发散标志。
- **逻辑短路与条件表达式**。`&&`、`||`、`orelse` 和 [`HirConditionalExpr`](../hir/nodes.md#arch-hir-exprs) 按[脱糖后保留的路径](check.md#arch-sema-desugar)分析，在正常出口用 `FlowState::join` 合并状态。条件地点在各分支内检查目标是否已初始化且未移出。合流时另取各正常入边直接依赖的根槽集合的并集，沿后续内联投影传递，供[直接借用与移出冲突](../../semantic/03-memory-and-ownership.md#mem-raii-move)和[赋值目标检查](../../semantic/03-memory-and-ownership.md#mem-raii-assign)使用。合流不产生新的可移出槽，不能用其中一个根槽的初始化标志代表整个选择。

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
  - 校验目标为可整体移出的局部拥有绑定（或临时宿主的合法部分移出投影，见 [`mem-raii-move`](../../semantic/03-memory-and-ownership.md#mem-raii-move)）；禁移动 `comptime const`、引用、闭包捕获、全局/静态、持久左值子投影（[`INK-S0811`](diagnostics.md#所有权构造与流分析-ink-s0800)），禁移动 `isSlotBoundByActiveDefer(slot) == true` 的绑定（[`INK-S0813`](diagnostics.md#所有权构造与流分析-ink-s0800)）；
  - 若处于非泛型处且类型平凡可拷贝，发出可抑制告警 [`INK-S9002`](diagnostics.md#语义告警与-lint-表-ink-s9000)；
  - 将整槽移出目标置为 `SlotState::MovedFrom`。
- **循环回边与 `continue` 不变量**：
  - 按 [`mem-raii-move`](../../semantic/03-memory-and-ownership.md#mem-raii-move) 为每个活跃循环收集 `TrackedSlots`，包含首次入口尚未初始化的外层拥有绑定和经典 `for` 头单槽。每轮独立声明的体内局部值和 `for-in` 绑定不计入该轮的集合。延迟 `const` 的循环写入另按 [`flow-for-classic`](../../semantic/05-expressions-and-flow.md#flow-for-classic) 与首次入口快照检查（[`INK-S0804`](diagnostics.md#所有权构造与流分析-ink-s0800)）。
  - `FlowState::PendingMovesByLoop` 与活跃循环栈逐层对应。整槽移出在全部跟踪该槽的层上置位，整体重建成功后清除，路径汇合取并集。在每条可达 `continue`（含标签）、步进入口和回边上检查目标层，非空报 [`INK-S0814`](diagnostics.md#所有权构造与流分析-ink-s0800)。转出内层时先保留仍活跃的外层记录再汇入目标，重新进入下一轮时仅清空本层。退出循环的边移除该层，槽本身的状态仍参与出口汇合。
- **返回值取得**。对运行期函数和 `comptime func`，剥去括号后检查是否按值直接返回精确同型的局部拥有槽。显式移出照常检查 `MoveSlot`。按值上转、持久投影、条件地点、引用返回、`comptime const` 和已冻结的 `comptime var` 快照等保留[类型检查](check.md#arch-sema-hir-hooks)产生的转换、借用或物化，不提升为移出。对候选槽按 [`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order) 选择首个命中的动作。
  1. `IsNonMovable` 先报 [`INK-S0815`](diagnostics.md#所有权构造与流分析-ink-s0800)。
  2. `IsUnmanaged` 或仅受 `isSlotBoundByActiveDefer(x)` 限制时，解析返回值拷贝，回填 `MutableBody.patchReturnTransfer(ReturnStmt, DirectOrCopy, CopyCtor)`，保留原槽与标志。后者所需的拷贝不可用时报 [`INK-S0816`](diagnostics.md#所有权构造与流分析-ink-s0800)。
  3. 对其余允许移出的槽回填 `MutableBody.patchReturnTransfer(ReturnStmt, ImplicitMove)`，按移出更新原槽状态和清理标志。随后才在返回边检查清理动作的间接访问。

## 2. 赋值模式判定与 `DropFlag` 按需分配

按 [`mem-raii-assign`](../../semantic/03-memory-and-ownership.md#mem-raii-assign) 在右侧求值结束后复核目标，结合[类型检查](check.md#arch-sema-hir-hooks)保留的来源信息和投影定位结果，回填 [`MutableBody.patchAssignStmt`](../hir/builder.md#arch-hir-builder)。普通转换取转换结果的类别。派生类按值上转仅在初始化操作中执行，更新时保留完整派生来源，向[选择器](types.md#arch-sema-nominal-hierarchy)传入基类只读视图。直接变量、引用目标、解引用及条件地点均按目标静态类型选择更新入口。

| 目标与右侧求值后的状态 | [`AssignmentMode` 和计划](../hir/nodes.md#arch-hir-stmts) |
| --- | --- |
| 允许首次写入的 `Uninitialized`、可重建的 `MovedFrom` / `DeadAfterMaybeInit` 或通过[构造流检查](#arch-sema-construction)的字段 | `FirstOrRebuildInit`。为 `Init` 选择直接初始化、拷贝或 `ClassValueSliceCopy`。校验所需的拷贝构造，失败报 [`INK-S0819`](diagnostics.md#所有权构造与流分析-ink-s0800)。`x = move(x)` 在整槽移出后进入本行。复合赋值不能使用本行 |
| 已有对象，包括要求已初始化的投影和复合赋值目标 | `Update`。递归记录选定的更新操作。拷贝赋值或右值更新不可用分别报 [`INK-S0820`](diagnostics.md#所有权构造与流分析-ink-s0800)、[`INK-S0823`](diagnostics.md#所有权构造与流分析-ink-s0800)。仅能证明等价时使用按位写入 |
| `MaybeInitialized` 的可写局部拥有槽 | `ConditionalInitOrUpdate`。分别构建并验证 `Init` 与 `Update` |

按 [HIR 赋值结果槽](../hir/nodes.md#arch-hir-assign-result)检查各结果分支在首次用到目的地址处的流状态。能证明目的地唯一时直接转发，否则保留选址所需的标志和两个候选槽。合成入口以 `BorrowsOwnedSubobject` 传递外层右值的投影，禁止对该项再登记拥有槽或 `MoveSlot`。

将 `OwnedSourceSlot` 的清理按初始化完成顺序并入 `StmtTemporaries` 一次。若仅部分路径保留独立值，另配 `ConditionFlag`，仅在该槽构造完成后置真，被 `Init` 消耗后清零。更新借用、拷贝回退和派生类视图保留完整右值的清理。

**初始化标志与清理动作**

1. 正式遍历时，用 `JoinedExitStateBySlot` 汇合声明作用域内所有可达退出点（块尾、`return`、`break`、`continue`）。记录每个需分流的赋值点，包括[联合体整值写入](types.md#arch-sema-nominal-hierarchy)。
2. 局部槽需要动态选址或条件赋值时，以及需要自动析构且出口汇合为 `MaybeInitialized` 时，由 `ensureDropFlag` 为该槽分配一个 `DropFlagId`。选址或分流需要的标志不受 `HasTrivialDrop` 影响。对联合体，该标志只记录绑定是否已初始化，不标识活跃字段。封口前让该槽的全部写入、移出和清理点引用同一编号，包括早于分配点的语句。
3. 清理动作独立按 [`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order) 和 [`drop-trivial`](../../semantic/04-calls-and-lifecycle.md#drop-trivial) 选择。按[临时对象的清理条件](../hir/nodes.md#临时对象的清理条件)保留已有标志和排除路径。需自动析构且带排除路径的槽用 `DropSlotWithPartialExclusion`，仅部分路径有活值时，复用该槽的标志作为 `ConditionFlag`。其余需自动析构的槽按出口恒有或可能有活值分别用 `DropSlotUnconditional`、`DropSlotIfFlagged`。无活值或无需机器析构时，用 `replaceCleanupAction` 原位置为 [`Inactive`](../hir/nodes.md#arch-hir-containers)，保持 `ActionIndex`，联合体拥有槽也保留逻辑清理位置。不得据此删除语句或条件临时的登记。是否还须检查恢复义务由[解释器](comptime.md#arch-sema-comptime)按实际路径判定。
4. **帧入口**。解释器与代码生成器先将标志清零。合成求值体的 `OuterComptimeVar` 槽从[持久绑定](comptime.md#arch-sema-persistent-slots)导入流状态与标志，清理归外层词法块。根据[物理签名](../hir/types.md#arch-hir-types)完成绑定后，按值形参、按值 `self` 与 `OwnedRvalue` 槽从 `Initialized` 开始，已分配的标志置真。引用槽不登记为拥有槽。合成逐字段构造直接使用[字段目标槽](types.md#arch-sema-nominal-hierarchy)。
5. **帧内更新**。`SlotInit` 或 `Assign` 完成初始化或重建后置真，已有对象的更新保持原值。`HirMoveSlotExpr`、隐式移动返回和已执行的条件析构清零对应标志。循环内有标志的局部槽在其声明所属容器入口由 `MutableBody.buildSetDropFlag(Flag, false)` 构造清零语句并按容器种类插入：普通块调用 `MutableBody.prependStmtToBlock`（包括循环内嵌套块），循环体内 `switch` / 经典 `for` 的头部 `InitStmts` 分别调用 `MutableBody.prependStmtToSwitchInit` / `MutableBody.prependStmtToForInit`，外层存活槽不随内层重置。

## 3. `defer` 校验与流分析辅助告警

- 按 `(CleanupScopeId, ActionIndex)` 索引 `DeferEntries`。`BoundSlots` 只收录 `DeferBody` 直接引用的外层局部槽。登记时逐一校验 `SlotState == Initialized`，否则报 [`INK-S0840`](diagnostics.md#所有权构造与流分析-ink-s0800)。
- 结构化遍历按 [HIR 的词法清理前缀](../hir/nodes.md#arch-hir-stmts)用 `DeferPrefixEnds` 保存各层游标。`isSlotBoundByActiveDefer` 只查当前各层前缀内的直接绑定。在退出边按当前流状态执行清理转移并检查访问。检查跳转不改变其他路径的词法位置。`FlowState` 无须保存登记位。[间接访问](#arch-sema-flow-lifetimes)取清理时的借用事实，初始化标志按[赋值模式](#2-赋值模式判定与-dropflag-按需分配)单独处理。
- 在克隆后的 `FlowState` 上检查 `DeferBody` 本身（每层压入 `ActiveDeferBoundaryScopes`）：禁止移出声明于当前 `defer` 边界之外的局部绑定（[`INK-S0841`](diagnostics.md#所有权构造与流分析-ink-s0800)）并禁止 `return`/`break`/`continue` 逃出 `defer` 块（[`INK-S0860`](diagnostics.md#所有权构造与流分析-ink-s0800)）。
- **回归检查**。`defer a(); if (c) { return; } defer b();` 的提前返回边只调用 `a`，正常块尾先调用 `b` 再调用 `a`。将同一结构放入循环体并改用 `continue`，本轮提前退出不能执行上一轮登记的 `b`。

### arch-sema-flow-lifetimes

**借用来源与恢复责任**

- **静态索引**。分析前按 HIR 中的借用点、访问点、移出点与清理位置编号，保留源码位置。为可跟踪的地点登记根槽（含 `self`、`other`）、具体类型和内联字段、基类、元组及数组投影路径。借用绑定关联借用点，继续投影或经别名写回时保留原始来源。对非恒定下标保留已知前缀，不能由未知下标证明命中某一个元素。
- **按检查点收集依赖**。每次借用访问、每条恢复义务和每个源借用去向分别从需要核验的点反向追踪，包括退出边[清理前缀](../hir/nodes.md#arch-hir-stmts)中的实际访问。按 HIR 的定义与使用关系穿过条件地点、投影、别名写回和清理动作，在 `RequiredFactsByCheck` 中记录影响该项判定的借用、移出、恢复及其来源位置。循环传播到所需位置集合稳定。只有一次判定需要同时知道多个事实时，才从它们分流前开始共同跟踪。多个借用仅共享可能的根槽不产生联合判定。
- **保留同一路径上的关联**。`FlowState::LifetimeProjections` 按检查编号保存 `LifetimeAlternative` 集合。每项检查在函数入口从一条空记录开始，每条记录只含同一路径上该项仍需的事实。借用事实包含借用点、目标路径、有效性、失效原因和首次移出位置。完整槽移出使该槽和子路径上的旧借用失效，部分移出只更新受影响的路径。按 [`escape-lifetime`](../../semantic/03-memory-and-ownership.md#escape-lifetime) 在对象就绪后判定可恢复的借用。整槽重建不会清除元素的失效记录，普通更新也不等于结束目标寿命。
- **恢复与转交**。`__move_assign__` 中仅对 [`mem-move-assign`](../../semantic/03-memory-and-ownership.md#mem-move-assign) 要求恢复的目标记录空槽。显式析构、`ptrTake` 与就地构造按相同的根和路径更新；同一对象或包含它的完整对象按原类型恢复就绪后，清除相应责任。记录 `other` 借用流向的存储，按实际覆盖和清理结果检查是否传出。未知来源或可能别名保留不确定性，不作为已证明失效、逃逸或已完成恢复的依据。
- **汇合与循环**。每个检查只在自己的记录上应用转移，沿各边移除后续不再需要的事实。不可达状态不贡献记录，合流逐项取并集去重。禁止将独立求得的可能借用和可能移出交叉配对。退出作用域按该边的清理顺序转移后再移除离域绑定，保留仍可访问的外层借用及其失效事实。每个静态位置只记录当前事实，重新执行同一借用点时更新本轮绑定。索引只取自本函数的有限位置和路径，等价事实共用编号，不使用动态轮次、地址或无界历史。以每项检查去重后的集合参与 [`FlowState` 相等比较和循环判稳](#flowstate-五态汇合与循环不动点)。
- **检查访问**。在实际读取、借用和写入点核验，包括右侧求值结束后经已定位别名的写回。各正常退出边按[清理顺序](../../semantic/04-calls-and-lifecycle.md#drop-order)核对将执行的 `defer` 和析构所能确定的访问，返回边使用已应用返回操作后的状态。按 [`escape-ub-contract`](../../semantic/03-memory-and-ownership.md#escape-ub-contract) 能确定移出后仍失效时在访问点报 [`INK-S0824`](diagnostics.md#所有权构造与流分析-ink-s0800)，附 `BorrowedHere` 和 `FirstMovedHere`。仅可疑的 `defer` 间接访问沿用可抑制告警 [`INK-S9012`](diagnostics.md#语义告警与-lint-表-ink-s9000)。
- **移动赋值方法体**。仅对 [`__move_assign__`](../../semantic/03-memory-and-ownership.md#mem-move-assign) 检查此契约。`other` 是借用槽，直接移出沿用 [`INK-S0811`](diagnostics.md#所有权构造与流分析-ink-s0800)。按每条正常返回边执行完应有清理后的状态，若可证明源借用传出调用或任一侧仍有须恢复的空槽，报 [`INK-S0825`](diagnostics.md#所有权构造与流分析-ink-s0800)。借用资源字段本身与转交其中的独立资源须区分。联合体只检查[活跃状态](../../semantic/03-memory-and-ownership.md#mem-union-pod)。无法证明的间接操作遵循 [`escape-ub-contract`](../../semantic/03-memory-and-ownership.md#escape-ub-contract)。
- **回归检查**。统计各检查的记录数和总数峰值。第一组用 20 个独立槽，各有一个直接借用，各自经独立条件决定是否移出。第二组仅用两个槽 `x`、`y`，对 20 个独立条件分别执行 `const pi = if (ci) &x else &y;`。两组均在最后一次汇合后分别读取各指针指向的值，此时 20 项读取检查各有 2 条记录，共 40 条。另测延迟初始化的 `const p: *i32;`。给定两个已初始化的可写 `i32` 局部变量，一个分支令 `p = &x` 并移出 `y`，另一分支令 `p = &y` 并移出 `x`。合流后 `*p` 可读，不能把不同分支的借用与移出配对。若前一分支改为移出 `x`，合流访问应报 `INK-S0824`。清理时也要覆盖仅在借用有效分支登记的间接访问，以及移出后由已登记动作访问的情形。
- **流分析辅助告警**：离开每个词法清理作用域时，对未被读取或借用的具名局部绑定发 [`INK-S9001`](diagnostics.md#语义告警与-lint-表-ink-s9000)，跳过 [`Name == core::NAME_None` 的匿名槽](check.md#arch-sema-typecheck)。对 `HirExprKind::PlacementNew`（排除 `IsDirectUnionFieldAddr` 标记的[直接字段定位](../../semantic/03-memory-and-ownership.md#mem-union-pod)）指向处于 `Initialized`/`MaybeInitialized` 态且满足 `!HasTrivialDrop || IsNonMovable` 的局部槽（如 `Pin` 或 RAII 句柄，同时维护建议性 `ManuallyDestroyed` 标记位在 `ExplicitDeinit`/`PtrTake` 时置位并在重建时清零，避免对合法的 `x.__deinit__(); new[&x] T();` 误报）发 [`INK-S9013`](diagnostics.md#语义告警与-lint-表-ink-s9000)。

---

### arch-sema-divergence

**纯结构化控制流不可落出与 `#[noreturn]` 校验** `[DONE]`

`FlowAnalyzer` 在同一遍历中严格落实 [`flow-noreturn`](../../semantic/05-expressions-and-flow.md#flow-noreturn)、[`flow-for-classic`](../../semantic/05-expressions-and-flow.md#flow-for-classic) 与 [`flow-switch`](../../semantic/05-expressions-and-flow.md#flow-switch)，**绝不对一般运行期条件做常量折叠**，直接消费 HIR 节点上的 `CondIsLiteralTrue` 与 `CasesCoverFullDomain` 标志：

- **发散语句归纳**。对 `return`、`break`、`continue`、`HirUnreachableStmt` 和无条件求值静态发散表达式的语句，截断当前后继。对 `if` 依次遍历[分支头所在块](../hir/builder.md#分支头的构建)中的语句，对 `switch` 和循环先处理实际存在的头部初始化及前置判定，再按控制流汇合。含 `else` 的 `if` 要求所有分支均发散。静态穷举的 `switch` 要求所有可达分支发散且无靶向可达 `break`。可跳出块须无正常块尾和可达跳出。循环使用[循环求解](#flowstate-五态汇合与循环不动点)得到的出口，不把 `do-while` 尾条件作为初始判定。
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

    // 各集合元素为本函数内驻留的事实索引，按语义内容去重。
    struct LifetimeAlternative
    {
            std::set<std::size_t> BorrowFacts;
            std::set<std::size_t> RecoveryFacts;
            std::set<std::size_t> SourceBorrowDestinations;

            auto operator<=>(const LifetimeAlternative& Other) const = default;
    };

    struct FlowState
    {
            std::vector<SlotState> LocalSlotStates;
            std::vector<std::uint8_t> ManuallyDestroyed; // 建议性标记，仅用于抑制合法 __deinit__/ptrTake 后 new[&x] 的 INK-S9013 误报
            std::vector<std::vector<std::uint64_t>> PendingMovesByLoop;
            std::vector<std::set<LifetimeAlternative>> LifetimeProjections;
            std::vector<std::uint64_t> MustInitFieldBits;
            std::vector<std::uint64_t> MayInitFieldBits;
            bool BaseConstructedOnAllPaths = false;
            bool BaseConstructedOnAnyPath = false;
            bool IsDiverged = false;

            bool operator==(const FlowState& Other) const noexcept = default;
            static FlowState join(const FlowState& Left, const FlowState& Right);
            static SlotState joinSlot(SlotState Left, SlotState Right) noexcept;
    };

    struct OuterJump
    {
            std::uint32_t TargetLoopOrSwitchId = 0;
            bool IsContinue = false;
            FlowState State;
    };

    struct LoopSummary
    {
            FlowState EntrySnapshot;
            std::vector<std::vector<std::uint64_t>> TrackedSlotsByTarget;
            FlowState StableHead;
            FlowState ExitState;
            std::vector<OuterJump> OuterJumps;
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
            bool isSlotBoundByActiveDefer(hir::LocalSlotId Slot) const noexcept;
            void recordScopeExitStates(hir::CleanupScopeId Scope, const FlowState& ExitState);
            hir::DropFlagId ensureDropFlag(hir::LocalSlotId Slot);

            SemaSession& Session;
            const SemaServices& Services;
            hir::MutableHirFuncBody& MutableBody;
            std::optional<ConstructorFlowChecker> CtorChecker;
            std::vector<LoopExitAccumulator> ActiveControlTargets;
            std::vector<hir::CleanupScopeId> ActiveDeferBoundaryScopes;
            std::unordered_map<std::uint32_t, LoopSummary> StableLoops;
            std::vector<DeferEntryMeta> DeferEntries;
            std::vector<std::size_t> DeferPrefixEnds;
            std::vector<std::set<std::size_t>> RequiredFactsByCheck;
            std::vector<std::optional<SlotState>> JoinedExitStateBySlot;
            bool HasErrors = false;
    };
} // namespace ink::sema
```
