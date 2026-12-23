# `ink::sema::flow` 结构化流敏感分析：构造、移动、清理与发散

- **源码路径**：`src/include/ink/sema/flow/`（`flow_analyzer.h`、`flow_state.h`、`constructor_flow.h`、`divergence_checker.h`）、`src/lib/sema/flow/`
- **关联规范**：[`mem-copy-protocol`](../../semantic/03-memory-and-ownership.md#mem-copy-protocol)、[`mem-struct-copy`](../../semantic/03-memory-and-ownership.md#mem-struct-copy)、[`mem-raii-move`](../../semantic/03-memory-and-ownership.md#mem-raii-move)、[`mem-copy-assign`](../../semantic/03-memory-and-ownership.md#mem-copy-assign)、[`mem-move-assign`](../../semantic/03-memory-and-ownership.md#mem-move-assign)、[`escape-ub-contract`](../../semantic/03-memory-and-ownership.md#escape-ub-contract)、[`mem-raii-assign`](../../semantic/03-memory-and-ownership.md#mem-raii-assign)、[`place-const-ref-view`](../../semantic/03-memory-and-ownership.md#place-const-ref-view)、[`init-syntax-scope`](../../semantic/04-calls-and-lifecycle.md#init-syntax-scope)–[`init-complete`](../../semantic/04-calls-and-lifecycle.md#init-complete)、[`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order)、[`drop-rebuild`](../../semantic/04-calls-and-lifecycle.md#drop-rebuild)–[`drop-defer-control`](../../semantic/04-calls-and-lifecycle.md#drop-defer-control)、[`flow-for-classic`](../../semantic/05-expressions-and-flow.md#flow-for-classic)、[`flow-switch`](../../semantic/05-expressions-and-flow.md#flow-switch)、[`flow-noreturn`](../../semantic/05-expressions-and-flow.md#flow-noreturn)

---

### arch-sema-flow

**基于单层 HIR 的前向格数据流分析框架** `[DONE]`

Ink 的控制流完全结构化（无 `goto`、无 `switch` 贯穿、无异常展开），`FlowAnalyzer` 直接在 [`TypeChecker`](check.md#arch-sema-typecheck) 经 [`HirBuilder::sealBeforeFlow`](../hir/builder.md#arch-hir-builder) 产出的可控可变视图 [`hir::MutableHirFuncBody`](../hir/builder.md#arch-hir-builder)（零 `const_cast`、底层 `std::deque` 缓冲防扩容悬垂）上执行结构化前向数据流遍历，随后由 [`HirBuilder::finalizeAfterFlow`](../hir/builder.md#arch-hir-builder) 封口冻结为只读 `const HirFuncBody*`。流分析负责下列校验与回填。

1. 两阶段构造器委托环与字段精确一次初始化检查（[`arch-sema-construction`](#arch-sema-construction)）；
2. 局部绑定首次初始化、移出、重建、循环回边、同调用表达式直接借用 vs 移出冲突（[`INK-S0822`](diagnostics.md#所有权构造与流分析-ink-s0800)）与 `return x` 隐式移动判定（回填 `HirReturnStmt::TransferKind`，[`arch-sema-move-drop`](#arch-sema-move-drop)）；
3. `HirAssignStmt::Mode`、`Plan` 与临时清理回填，`DropFlagId` 条件清理标志分配（含跨退出点汇合与循环体入口清零）。
4. `defer` 直接绑定、移出与跳转限制，以及实际访问点的失效别名检查。
5. 纯结构化控制流不可落出（含块体 `comptime for` 的 `HirBlockStmt::BreakTargetId`）与 `#[noreturn]` 验证（[`arch-sema-divergence`](#arch-sema-divergence)）。
6. [挂起点的活跃存储、恢复和取消](#arch-sema-suspend)。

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
- **逻辑短路与条件表达式**。`&&`、`||`、`orelse` 和 [`HirConditionalExpr`](../hir/nodes.md#arch-hir-exprs) 按[脱糖后保留的路径](check.md#arch-sema-desugar)分析，在正常出口用 `FlowState::join` 合并状态。条件地点在各分支内检查目标是否已初始化且未移出。合流时另取各正常入边直接依赖的根槽集合的并集，沿后续内联投影传递，供[直接借用与移出冲突](../../semantic/03-memory-and-ownership.md#mem-raii-move)和[赋值目标检查](../../semantic/03-memory-and-ownership.md#mem-raii-assign)使用。合流不产生新的局部拥有绑定，不能用其中一个根槽的初始化标志代表整个选择。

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

对选定的合成逐字段构造，在建立实参与字段的对应关系时，用已展开字段序号和实际采用的默认实参检查[默认字段顺序](../../semantic/04-calls-and-lifecycle.md#init-default-synth)，命中时在构造点报 [`INK-S9020`](diagnostics.md#语义告警与-lint-表-ink-s9000)。以省略 `b` 和显式传入 `b` 的 `Mixed` 构造作对照，核对两者的字段落位顺序均不因告警改变。

---

### arch-sema-move-drop

**局部绑定状态追踪、赋值模式回填、`DropFlag` 分配与 `defer` 校验** `[DONE]`

进入函数流分析时通过 [`LintSnapshotGuard`](diagnostics.md#arch-sema-lint-allow) 恢复 `Body.InheritedAllowLintMask`。

## 1. 读取、移出与循环回边校验

- **使用前已初始化证明与直接借用/移出冲突**：读取、借用、取址（含 `new[&x]`）、字段/元素投影赋值要求 `SlotState == Initialized`；`Uninitialized` 报 [`INK-S0801`](diagnostics.md#所有权构造与流分析-ink-s0800)，`MovedFrom` / `DeadAfterMaybeInit` 报 [`INK-S0802`](diagnostics.md#所有权构造与流分析-ink-s0800)，`MaybeInitialized` 报 [`INK-S0803`](diagnostics.md#所有权构造与流分析-ink-s0800)。对赋值左侧投影链及 `HirAssignStmt::IsCompoundAssign == true` 的复合赋值（如 `x += take(move(x))`、`arr[consume(arr)] = 1`、`p.f = take(move(p))`），右侧求值完后均核验目标槽/基槽未被同表达式移出；对 `HirCallExpr`、`HirConstructExpr`、`HirHeapNewExpr` 与 `HirPlacementNewExpr`，按求值顺序追踪已被被调方（如双槽函数值调用 `f(consume(move(f)))` 中被借用的可调用槽 `f`）、接收者（`&self`/`&const self`）或前置实参（`HirBindRefExpr`、`forward` `MutRef`/`ConstRef`，**含行内子对象投影如 `g(s.field, move(s))` 的根拥有槽**）直接借用的局部拥有槽，若后续实参移出同一根拥有槽则报 [`INK-S0822`](diagnostics.md#所有权构造与流分析-ink-s0800)。
  - 将[内置串运算与聚合比较](../../semantic/05-expressions-and-flow.md#op-builtin-eq-string)左侧定位加入同一借用检查，区分右侧普通更新和根槽移出。
  - 对[函数值和函数指针](../../semantic/04-calls-and-lifecycle.md#closure-fn-value)，从被调表达式定位到实参全部绑定，保留被调槽的根和投影路径。按移出节点与内层调用实际选中的传递方式检查同槽冲突，命中时报 [`INK-S9021`](diagnostics.md#语义告警与-lint-表-ink-s9000)，以分派种类选择读取时点说明。区分不同字段、指针值相等和槽身份相同。该检查不增加直接借用，不改变入口读取时点，也不替代 `INK-S0822`。
- **移出校验**。沿用[类型检查](check.md#arch-sema-hir-hooks)选定的节点。按 [`mem-raii-move`](../../semantic/03-memory-and-ownership.md#mem-raii-move) 在实际移出点检查读取与借用冲突。
  - `MoveSlot` 按[临时对象的清理条件](../hir/nodes.md#临时对象的清理条件)区分整槽与部分移出。仅前者将目标置为 `SlotState::MovedFrom`。绑定移出包括 `OwnedRvalue` 的 `forward(x)`，若 `isSlotBoundByActiveDefer(slot)` 为真报 [`INK-S0813`](diagnostics.md#所有权构造与流分析-ink-s0800)。
  - [`INK-S9002`](diagnostics.md#语义告警与-lint-表-ink-s9000) 先核对[删去移动的等价条件](../../semantic/03-memory-and-ownership.md#mem-raii-move)。删除建议须通过同一项检查。用 `&const` 绑定移动结果后重建原槽的情形验证不能提示删除 `move`。
  - 对 `MovePlace`，分析 `PlaceExpr` 的定位与访问，将所得路径交给[借用与恢复检查](#arch-sema-flow-lifetimes)。保留原 `SlotState`，后续赋值判定不能据此改走 `FirstOrRebuildInit`。按[手动移出诊断](../../semantic/04-calls-and-lifecycle.md#drop-rebuild)区分自动清理槽、原始缓冲区和来源不明的槽，按适用的恢复责任填写说明，在显式移出点发 [`INK-S9019`](diagnostics.md#语义告警与-lint-表-ink-s9000)。
- **循环回边与 `continue` 不变量**：
  - 按 [`mem-raii-move`](../../semantic/03-memory-and-ownership.md#mem-raii-move) 为每个活跃循环收集 `TrackedSlots`，包含首次入口尚未初始化的外层拥有绑定和经典 `for` 头单槽。每轮独立声明的体内局部值和 `for-in` 绑定不计入该轮的集合。延迟 `const` 的循环写入另按 [`flow-for-classic`](../../semantic/05-expressions-and-flow.md#flow-for-classic) 与首次入口快照检查（[`INK-S0804`](diagnostics.md#所有权构造与流分析-ink-s0800)）。
  - `FlowState::PendingMovesByLoop` 与活跃循环栈逐层对应。绑定移出在全部跟踪该槽的层上置位，绑定重建成功后清除，路径汇合取并集。在每条可达 `continue`（含标签）、步进入口和回边上检查目标层，非空报 [`INK-S0814`](diagnostics.md#所有权构造与流分析-ink-s0800)。转出内层时先保留仍活跃的外层记录再汇入目标，重新进入下一轮时仅清空本层。退出循环的边移除该层，槽本身的状态仍参与出口汇合。
- **返回值取得**。对运行期函数和 `comptime func`，剥去括号后检查是否按值直接返回精确同型的局部拥有槽。显式移出沿用上面的节点检查。未显式移出的按值上转、持久投影、条件地点、引用返回、`comptime const` 和已冻结的 `comptime var` 快照等保留[类型检查](check.md#arch-sema-hir-hooks)产生的转换、借用或物化，不提升为移出。对候选槽按 [`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order) 选择首个命中的动作。
  1. `IsNonMovable` 先报 [`INK-S0815`](diagnostics.md#所有权构造与流分析-ink-s0800)。
  2. `IsUnmanaged` 时解析返回值拷贝，回填 `MutableBody.patchReturnTransfer(ReturnStmt, DirectOrCopy, CopyCtor)`，保留原槽与标志。
  3. 若 `isSlotBoundByActiveDefer(x)` 阻止隐式移出，在返回处报 [`INK-S0816`](diagnostics.md#所有权构造与流分析-ink-s0800) 并关联直接绑定该槽的 `defer`，不探测拷贝资格或回填拷贝。
  4. 对其余允许移出的槽回填 `MutableBody.patchReturnTransfer(ReturnStmt, ImplicitMove)`，按移出更新原槽状态和清理标志。随后才在返回边检查清理动作的间接访问。

## 2. 赋值模式判定与 `DropFlag` 按需分配

按 [`mem-raii-assign`](../../semantic/03-memory-and-ownership.md#mem-raii-assign) 在右侧求值结束后复核目标，结合[类型检查](check.md#arch-sema-hir-hooks)保留的来源信息和投影定位结果，回填 [`MutableBody.patchAssignStmt`](../hir/builder.md#arch-hir-builder)。普通转换取转换结果的类别。派生类按值上转仅在初始化操作中执行，更新时保留完整派生来源，向[选择器](types.md#arch-sema-nominal-hierarchy)传入基类只读视图。直接变量、引用目标、解引用及条件地点均按目标静态类型选择更新入口。

对[解构赋值](../../semantic/03-memory-and-ownership.md#place-category)按降级顺序先遍历所有定位操作，保留各投影依赖的根和地点。整绑定目标记录槽号，不提前读取或置位。随后分析右侧及快照，在每次写回处按当前流状态和原分量类别选计划并复核已保存的地点。某一步发散时，后继按未到达处理。用 `(i, a[i]) = (1, 7)` 核验下标取自写前，另测右侧移出整绑定后在写回点重建。

| 目标与右侧求值后的状态 | [`AssignmentMode` 和计划](../hir/nodes.md#arch-hir-stmts) |
| --- | --- |
| 允许首次写入的 `Uninitialized`、可重建的 `MovedFrom` / `DeadAfterMaybeInit` 或通过[构造流检查](#arch-sema-construction)的字段 | `FirstOrRebuildInit`。为 `Init` 选择直接初始化、拷贝或 `ClassValueSliceCopy`。校验所需的拷贝构造，失败报 [`INK-S0819`](diagnostics.md#所有权构造与流分析-ink-s0800)。`x = move(x)` 在整槽移出后进入本行。复合赋值不能使用本行 |
| 已有对象，包括要求已初始化的投影和复合赋值目标 | `Update`。递归记录选定的更新操作。拷贝赋值或右值更新不可用分别报 [`INK-S0820`](diagnostics.md#所有权构造与流分析-ink-s0800)、[`INK-S0823`](diagnostics.md#所有权构造与流分析-ink-s0800)。仅能证明等价时使用按位写入 |
| `MaybeInitialized` 的可写局部拥有槽 | `ConditionalInitOrUpdate`。分别构建并验证 `Init` 与 `Update` |

正式遍历前按函数体结构登记所有已通过静态检查的赋值节点。仅当[发散分析](#arch-sema-divergence)判定有正常路径经过定位和右侧求值到达写入点，才标记 `ReachedWrites` 并应用上表。正式遍历结束后，对所有未到达的写入调用 `patchAssignStmt` 回填 [`AssignmentMode::Unreachable`](../hir/nodes.md#arch-hir-assignment-plan)。保留写入前可达的求值和清理。静默轮、未完成的分析及已到达但操作校验失败的写入均不得用此模式兜底。回归覆盖 `return` 后的赋值、右侧发散及多个退出边共用同一清理体。

按 [HIR 赋值结果槽](../hir/nodes.md#arch-hir-assign-result)检查各结果分支在首次用到目的地址处的流状态。能证明目的地唯一时直接转发，否则保留选址所需的标志和两个候选槽。[合成入口](types.md#arch-sema-nominal-hierarchy)传来的 `BorrowsOwnedSubobject` 投影不再登记拥有槽。

将 `OwnedSourceSlot` 的清理按初始化完成顺序并入 `StmtTemporaries` 一次。若仅部分路径保留独立值，另配 `ConditionFlag`，仅在该槽构造完成后置真，被 `Init` 消耗后清零。更新借用、拷贝回退和派生类视图保留完整右值的清理。

**初始化标志与清理动作**

1. 正式遍历时，用 `JoinedExitStateBySlot` 汇合声明作用域内所有可达退出点（块尾、`return`、`break`、`continue` 和[取消出口](#arch-sema-suspend)）。记录每个需分流的赋值点，包括[联合体整值写入](types.md#arch-sema-nominal-hierarchy)。
2. 局部槽需要动态选址或条件赋值时，以及需要自动析构且出口汇合为 `MaybeInitialized` 时，由 `ensureDropFlag` 为该槽分配一个 `DropFlagId`。选址或分流需要的标志不受 `HasTrivialDrop` 影响。对联合体，该标志只记录绑定是否已初始化，不标识活跃字段。封口前让该槽的全部绑定写入、绑定移出和清理点引用同一编号，包括早于分配点的语句。
3. 清理动作独立按 [`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order) 和 [`drop-trivial`](../../semantic/04-calls-and-lifecycle.md#drop-trivial) 选择。按[临时对象的清理条件](../hir/nodes.md#临时对象的清理条件)保留已有标志和排除路径。需自动析构且带排除路径的槽用 `DropSlotWithPartialExclusion`，仅部分路径有活值时，复用该槽的标志作为 `ConditionFlag`。其余需自动析构的槽按出口恒有或可能有活值分别用 `DropSlotUnconditional`、`DropSlotIfFlagged`。无活值或无需机器析构时，用 `replaceCleanupAction` 原位置为 [`Inactive`](../hir/nodes.md#arch-hir-containers)，保持 `ActionIndex`，联合体拥有槽也保留逻辑清理位置。不得据此删除语句或条件临时的登记。清理项失活不免除[静态恢复检查](#arch-sema-flow-lifetimes)和[解释器](comptime.md#arch-sema-comptime)按实际路径执行的槽位检查。
4. **帧入口**。首次建立帧时，解释器与代码生成器先将标志清零。[恢复](#arch-sema-suspend)时沿用已有状态。合成求值体的 `OuterComptimeVar` 槽从[持久绑定](comptime.md#arch-sema-persistent-slots)导入流状态与标志，清理归外层词法块。根据[物理签名](../hir/types.md#arch-hir-types)完成绑定后，按值形参、按值 `self`、[拥有的 `ClosureEnv`](../hir/nodes.md#arch-hir-async) 与 `OwnedRvalue` 槽从 `Initialized` 开始，已分配的标志置真。引用槽不登记为拥有槽。合成逐字段构造直接使用[字段目标槽](types.md#arch-sema-nominal-hierarchy)。
5. **帧内更新**。`SlotInit` 或 `Assign` 完成初始化或重建后置真，已有对象的更新保持原值。按[移出校验](#arch-sema-move-drop)确认的整槽 `HirMoveSlotExpr`、隐式移动返回和已执行的条件析构清零对应标志。循环内有标志的局部槽在其声明所属容器入口由 `MutableBody.buildSetDropFlag(Flag, false)` 构造清零语句并按容器种类插入：普通块调用 `MutableBody.prependStmtToBlock`（包括循环内嵌套块），循环体内 `switch` / 经典 `for` 的头部 `InitStmts` 分别调用 `MutableBody.prependStmtToSwitchInit` / `MutableBody.prependStmtToForInit`，外层存活槽不随内层重置。

## 3. `defer` 校验与流分析辅助告警

- 按 `(CleanupScopeId, ActionIndex)` 索引 `DeferEntries`。`BoundSlots` 只收录 `DeferBody` 直接引用的外层局部槽。登记时逐一校验 `SlotState == Initialized`，否则报 [`INK-S0840`](diagnostics.md#所有权构造与流分析-ink-s0800)。
- 结构化遍历按 [HIR 的词法清理前缀](../hir/nodes.md#arch-hir-stmts)用 `DeferPrefixEnds` 保存各层游标。`isSlotBoundByActiveDefer` 只查当前各层前缀内的直接绑定。在退出边按当前流状态执行清理转移并检查访问。检查跳转不改变其他路径的词法位置。`FlowState` 无须保存登记位。[间接访问](#arch-sema-flow-lifetimes)取清理时的借用事实，初始化标志按[赋值模式](#2-赋值模式判定与-dropflag-按需分配)单独处理。
- 在克隆后的 `FlowState` 上检查 `DeferBody` 本身（每层压入 `ActiveDeferBoundaryScopes`）：禁止移出声明于当前 `defer` 边界之外的局部绑定（[`INK-S0841`](diagnostics.md#所有权构造与流分析-ink-s0800)）并禁止 `return`/`break`/`continue` 逃出 `defer` 块（[`INK-S0860`](diagnostics.md#所有权构造与流分析-ink-s0800)）。
- **回归检查**。`defer a(); if (c) { return; } defer b();` 的提前返回边只调用 `a`，正常块尾先调用 `b` 再调用 `a`。将同一结构放入循环体并改用 `continue`，本轮提前退出不能执行上一轮登记的 `b`。

### arch-sema-flow-lifetimes

**借用来源与恢复责任** `[DONE]`

- **静态索引**。分析前按 HIR 中的借用点、访问点、移出点与清理位置编号，保留源码位置。为可跟踪的地点登记根槽（含 `self`、`other`）、具体类型和内联字段、基类、元组及数组投影路径。借用绑定关联借用点，继续投影或经别名写回时保留原始来源。对非恒定下标保留已知前缀，不能由未知下标证明命中某一个元素。
- **按检查点收集依赖**。每次借用访问、每条恢复义务和每个源借用去向分别从需要核验的点反向追踪，包括退出边[清理前缀](../hir/nodes.md#arch-hir-stmts)中的实际访问。按 HIR 的定义与使用关系穿过条件地点、投影、别名写回和清理动作，在 `RequiredFactsByCheck` 中记录影响该项判定的借用、移出、恢复及其来源位置。循环传播到所需位置集合稳定。只有一次判定需要同时知道多个事实时，才从它们分流前开始共同跟踪。多个借用仅共享可能的根槽不产生联合判定。
- **拆分互斥来源**。从同一检查反向遇到选择值的分支时，按实际使用边和到达定义把互斥的来源分开编号。每个编号只在能到达该次使用的边上传播，包含约束该选择的别名写回及其影响的移出和恢复事实。回到已有的静态使用边与定义时合并所需事实，循环只扩充依赖集合，不展开动态路径。只有在同一路径上需要联合核验的来源才保存在同一组，不能将一次选读变成所有候选来源的笛卡尔积。
- **保留同一路径上的关联**。`FlowState::LifetimeProjections` 按 `(检查编号, 来源组编号)` 展平的索引保存 `LifetimeAlternative` 集合。每个来源组在函数入口从一条空记录开始，每条记录只含同一路径上该项仍需的事实。借用事实包含借用点、目标路径、有效性、失效原因和首次移出位置。完整槽移出使该槽和子路径上的旧借用失效，部分移出只更新受影响的路径。记录使对象失效的操作种类，按 [`escape-lifetime`](../../semantic/03-memory-and-ownership.md#escape-lifetime) 在对象就绪后判定可恢复的借用。整槽重建不会清除元素的失效记录，普通更新也不等于结束目标寿命。
- **定位与访问**。对显式析构或手动移出留下的槽，将仅定位的来源标记随地址转存传播。原地构造核对存储和宿主，新返回值及新借用另建来源。清除空槽责任不清除旧借用的失效记录。依次测试构造前保存地址、重建后重借与使用旧指针，另用绑定移出作对照。
- **恢复与转交**。`__move_assign__` 中对 [`mem-move-assign`](../../semantic/03-memory-and-ownership.md#mem-move-assign) 要求恢复的目标记录空槽。显式析构、手动移出与就地构造按相同的根和路径更新。仅在允许恢复的槽按要求重新就绪后清除相应责任。记录 `other` 借用流向的存储，按实际覆盖和清理结果检查是否传出。未知来源或可能别名保留不确定性，不作为已证明失效、逃逸或已完成恢复的依据。
- **自动清理前的手动移出检查**。在 `LifetimeAlternative` 内按自动清理槽和固定投影记录手动移出点。能证明同槽重建时解除责任，可能恢复但无法判定时保留未知状态。按[槽位恢复](../../semantic/04-calls-and-lifecycle.md#drop-rebuild)在普通退出及同步清理边核对每个逻辑清理位置，计入排在前面的 `defer`。已知缺少恢复时报 [`INK-S0828`](diagnostics.md#所有权构造与流分析-ink-s0800)。对照 `move(x)`、经 `const p = &x` 的 `move(*p)`、动态下标移出与先执行 `new[p]` 的清理路径，覆盖平凡类型。
- **连续存活**。按 [`mem-raii-assign`](../../semantic/03-memory-and-ownership.md#mem-raii-assign) 为两种赋值方法的目标建立受保护路径。在直接终止点报 [`INK-S0826`](diagnostics.md#所有权构造与流分析-ink-s0800)，不能等到出口只核对就绪位。以透传基类、自身同型重建和仅替换资源字段区分受保护路径与可恢复路径。
- **视图边界**。按[基类交接](../../semantic/04-calls-and-lifecycle.md#init-complete)、[析构回退](../../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate)和[交换](../../std/memory.md#槽位交换)分别投影暂停的访问、截止的类视图和被替换的子路径。自交换不产生替换。对外部别名的动态事实交给[编译期求值器](comptime.md#arch-sema-comptime)。
- **汇合与循环**。每组只在自己的记录上应用转移，沿各边移除后续不再需要的事实。不可达状态不贡献记录，合流逐项取并集去重。禁止将独立求得的可能借用和可能移出交叉配对。退出作用域按该边的清理顺序转移后再移除离域绑定，保留仍可访问的外层借用及其失效事实。每个静态位置只记录当前事实，重新执行同一借用点时更新本轮绑定。索引只取自本函数的有限位置和路径，等价事实共用编号，不使用动态轮次、地址或无界历史。以每项检查去重后的集合参与 [`FlowState` 相等比较和循环判稳](#flowstate-五态汇合与循环不动点)。
- **检查访问**。在实际读取、借用和写入点核验，包括右侧求值结束后经已定位别名的写回。正常退出边和[取消出口](#arch-sema-suspend)按[清理顺序](../../semantic/04-calls-and-lifecycle.md#drop-order)核对将执行的 `defer` 和析构所能确定的访问，返回边使用已应用返回操作后的状态。按 [`escape-ub-contract`](../../semantic/03-memory-and-ownership.md#escape-ub-contract) 在规定的不可重绑来源范围内确定移出后仍失效时在访问点报 [`INK-S0824`](diagnostics.md#所有权构造与流分析-ink-s0800)，附 `BorrowedHere` 和 `FirstMovedHere`。仅可疑的 `defer` 间接访问沿用可抑制告警 [`INK-S9012`](diagnostics.md#语义告警与-lint-表-ink-s9000)。
  - 投影中的附加推断须保留证明所用的来源种类。只依赖可重绑指针的唯一到达定义等增强信息得到的结论不得转成上述硬错误。用相同控制流分别声明 `const p` 与 `var p`，覆盖直接读取与退出清理。
- **移动赋值方法体**。仅对 [`__move_assign__`](../../semantic/03-memory-and-ownership.md#mem-move-assign) 检查此契约。对 `move(other)` 沿用 [`INK-S0811`](diagnostics.md#所有权构造与流分析-ink-s0800)。`move(other.field)` 按实际字段路径记录恢复责任。按每条正常返回边执行完应有清理后的状态，若可证明源借用传出调用或任一侧仍有须恢复的空槽，报 [`INK-S0825`](diagnostics.md#所有权构造与流分析-ink-s0800)。借用资源字段本身与转交其中的独立资源须区分。联合体只检查[活跃状态](../../semantic/03-memory-and-ownership.md#mem-union-pod)。无法证明的间接操作遵循 [`escape-ub-contract`](../../semantic/03-memory-and-ownership.md#escape-ub-contract)。
- **回归检查**。统计各检查的记录数和总数峰值。第一组用 20 个独立槽，各有一个直接借用，各自经独立条件决定是否移出。第二组仅用两个槽 `x`、`y`，对 20 个独立条件分别执行 `const pi = if (ci) &x else &y;`。两组均在最后一次汇合后分别读取各指针指向的值，此时 20 项读取检查各有 2 条记录，共 40 条。另测延迟初始化的 `const p: *i32;`。给定两个已初始化的可写 `i32` 局部变量，一个分支令 `p = &x` 并移出 `y`，另一分支令 `p = &y` 并移出 `x`。合流后 `*p` 可读，不能把不同分支的借用与移出配对。若前一分支改为移出 `x`，合流访问应报 `INK-S0824`。清理时也要覆盖仅在借用有效分支登记的间接访问，以及移出后由已登记动作访问的情形。
- 将第二组改成一次选择树，在 20 个指针中选一个 `q`，只读取 `*q`。分别统计选择前、各分支及汇合后的存活记录峰值。选择前每个来源只需保存自身两种可能，不应构造 20 项的全组合。再经过两层别名写回，分别令被选来源和未被选来源失效，核对访问判定和峰值。
- **流分析辅助告警**：按 `LocalSlotId` 收集正式遍历中的读取和借用，包括 `defer` 体和取消出口。静默轮不计，退出边不发未使用告警。完整词法区域检查结束后，按声明顺序恢复[声明处掩码](diagnostics.md#arch-sema-lint-allow)，对仍未使用的具名局部绑定各发一次 [`INK-S9001`](diagnostics.md#语义告警与-lint-表-ink-s9000)，跳过 [`Name == core::NAME_None` 的匿名槽](check.md#arch-sema-typecheck)。对 `HirExprKind::PlacementNew`（排除 `IsDirectUnionFieldAddr` 标记的[直接字段定位](../../semantic/03-memory-and-ownership.md#mem-union-pod)）指向处于 `Initialized`/`MaybeInitialized` 态且满足 `!HasTrivialDrop || IsNonMovable` 的局部槽发 [`INK-S9013`](diagnostics.md#语义告警与-lint-表-ink-s9000)。当 `ExplicitDeinit` 或 `MovePlace` 确定结束该局部槽的完整对象寿命时置位 `ManuallyDestroyed`，在该槽重建时清零，避免误报合法恢复。子路径上的操作不能抑制整个宿主的告警。
- `var x = 1; if (c) { return; } use(x);` 不报未使用。删除最后的读取只报一次，改为只在 `defer` 中读取仍不报。

**锁与守卫**。按[标准库声明身份](session.md#arch-sema-task-items)识别操作，复用同一路径上的根槽、投影及清理位置实现 [`drop-guard-checks`](../../semantic/04-calls-and-lifecycle.md#drop-guard-checks)。

- 将取得锁的位置、锁槽和负有解锁责任的守卫槽关联。对 `tryLock` 保留有值与无值的区别，按 `hasValue()` 的判定筛选对应路径。跟踪 `take`、移动与交换后的实际持有者，移动赋值先处理旧目标的解锁，`reset` 或析构后撤销对应记录。未知来源与可能的间接改写不能作为确定持锁的证据。正常清理锁时核对仍有效的持有记录和待执行清理位置，命中时报 [`INK-S0851`](diagnostics.md#所有权构造与流分析-ink-s0800)。
- 在调用结果的使用点区分丢弃、匿名拥有槽及条件临时。对照 `tryLock().hasValue()` 的临时清理边界与[分支头](../../semantic/05-expressions-and-flow.md#flow-if-init)绑定，命中临时守卫告警时在产生结果的调用处报 [`INK-S9022`](diagnostics.md#语义告警与-lint-表-ink-s9000)。
- 回归覆盖守卫早于锁声明、移动至后声明的守卫、移动赋值释放旧锁、`defer` 重置可选守卫以及 `tryLock` 失败不持有新锁。对照 `m.lock();`、`_ = m.lock();` 与 `const _ = m.lock();`，验证最后一种保留守卫。

---

### arch-sema-suspend

**挂起点、恢复与取消出口** `[DONE]`

`FlowAnalyzer` 按[挂起记录](../hir/nodes.md#arch-hir-async)分别计算恢复和退出边。沿用[循环求解](#flowstate-五态汇合与循环不动点)，只在正式遍历中记录最终状态和告警。操作数自身发散或挂起点不可达时，跳过两条转移。

- `analyzeAwait` 先分析 `HirAwaitExpr::Operand`，记录进入等待槽后的状态。对 [`for await`](check.md#arch-sema-generators) 的隐式等待，外围生成器槽和借用它的取项任务同时存活，尚无当轮绑定。循环体内的挂起点改用当轮实际存活状态，不能复用循环头的清理前缀。
- `analyzeYield` 对 `HirYieldStmt::Value` 执行按值初始化的转移，含其中各个独立等待点。成功路径处理 `StmtTemporaries` 后记录产出点。按 [`async-yield`](../../semantic/11-coroutines-and-async.md#async-yield) 保留下一语句的正常入边，并为本次交付后的销毁建立退出边。已移出的绑定在两条边都维持移出事实。

1. **等待的正常后继**。即时完成与挂起后成功共用一个正常后继。遍历未完成的表达式时，保存已绑定的接收者和实参、尚未结束的[直接借用检查](#arch-sema-move-drop)、赋值左侧及已求出的动态下标。仅在结果写入后才将首次初始化目标标为 `Initialized`。`Pending` 回到同一等待状态，不构成源码循环回边。[异步闭包直接调用](../hir/nodes.md#arch-hir-async)的已初始化环境沿用 `Receiver` 预留及待交接清理。拷贝完成后不把来源闭包误记为仍被直接借用。对双槽显式移动调用，挂起点保留移出所得临时及其清理，进入调用前取消时不再访问原槽。
2. **取消和生成器销毁**。在独立状态副本上按 [`async-cleanup`](../../semantic/11-coroutines-and-async.md#async-cleanup) 和[产出后的销毁规则](../../semantic/11-coroutines-and-async.md#async-yield)执行清理转移，记录逐层退出状态，与恢复路径分开。截取各层 `DeferPrefixEnds`，按[协程预留表](../hir/nodes.md#arch-hir-async)从节点、角色和求值项取得槽，依次追踪原始分配、预留、子项就绪、临时初始化、实参绑定和调用交接。在挂起处按该序列的当前前缀生成 `PendingArgs` 和[清理项](../hir/nodes.md#arch-hir-async)。交接或整值构造完成时撤销相应中间责任，避免与被调方或整值清理重叠。未启动的协程另用初始形参及接收者状态向 `ParamCleanupScope` 贡献退出，避免仅按正常返回时已移出的状态删掉形参析构。
3. **借用与恢复义务**。[别名检查](#arch-sema-flow-lifetimes)预先把取消及销毁清理中的访问纳入 `RequiredFactsByCheck`，沿用挂起前的借用来源与移出事实。手动移出或显式析构留下的[恢复义务](../../semantic/04-calls-and-lifecycle.md#drop-rebuild)也纳入取消和销毁出口的检查。按[守卫身份](session.md#arch-sema-task-items)和槽状态检查[持锁告警条件](../../semantic/11-coroutines-and-async.md#async-frame)，命中时在 `await` 或 `yield` 的起源处报 [`INK-S9018`](diagnostics.md#语义告警与-lint-表-ink-s9000) 并标出对应槽的来源。
4. **封口前回填**。退出汇合、赋值模式和清理标志确定后，以正常后继和各退出边的清理为起点反向收集所需槽、标志及已定位地点，循环迭代至集合稳定。将尚未交接的槽、仅由析构或 `defer` 使用的槽、已取址且仍可能被访问的存活槽一并保留。可能仍由子操作或[任务组](../../std/task.md#任务组)访问的存储不能只按恢复后的读操作裁剪。按编号调用 [`MutableHirFuncBody::setSuspendPoint`](../hir/builder.md#arch-hir-builder)，包括遍历中跳过的不可达点，把结果交给[协程发射器](../codegen/emit.md#arch-codegen-async)。

回归时对照 [`upload`](../../semantic/11-coroutines-and-async.md#async-cleanup) 核对等待点的形参标志和待交接槽。另设 `x` 为已初始化且可移动的局部 `var`，`consume` 按值接收，`makeX()` 返回同类型新值。对 `const p = &x; defer _ = *p; consume(move(x)); await yieldNow(); x = makeX();`，正常返回时原槽已经重建，取消清理仍会访问失效对象，应在 `defer` 内报告 [`INK-S0824`](diagnostics.md#所有权构造与流分析-ink-s0800)。把重建移到等待前复验诊断消失。另测匿名守卫、临时守卫和等待前已移出的守卫。对 `yield await fetch();` 核对等待和产出两个编号的活槽与清理差异。对异步循环分别在取项期间取消、循环体内取消和当轮 `break`，核对生成器槽只清理一次。

---

### arch-sema-divergence

**纯结构化控制流不可落出与 `#[noreturn]` 校验** `[DONE]`

`FlowAnalyzer` 在同一遍历中严格落实 [`flow-noreturn`](../../semantic/05-expressions-and-flow.md#flow-noreturn)、[`flow-for-classic`](../../semantic/05-expressions-and-flow.md#flow-for-classic) 与 [`flow-switch`](../../semantic/05-expressions-and-flow.md#flow-switch)，**绝不对一般运行期条件做常量折叠**，直接消费 HIR 节点上的 `CondIsLiteralTrue` 与 `CasesCoverFullDomain` 标志：

- **发散语句归纳**。对 `return`、`break`、`continue`、`HirUnreachableStmt` 和无条件求值静态发散表达式的语句，截断当前后继。对 `if` 依次遍历[分支头所在块](../hir/builder.md#分支头的构建)中的语句，对 `switch` 和循环先处理实际存在的头部初始化及前置判定，再按控制流汇合。含 `else` 的 `if` 要求所有分支均发散。静态穷举的 `switch` 要求所有可达分支发散且无靶向可达 `break`。可跳出块须无正常块尾和可达跳出。循环使用[循环求解](#flowstate-五态汇合与循环不动点)得到的出口，不把 `do-while` 尾条件作为初始判定。
- **函数体出口检查**：
  - 标有 `#[noreturn]` 的带体函数/方法/Lambda：体内发现任何可达 `return` 报 [`INK-S0870`](diagnostics.md#所有权构造与流分析-ink-s0800)，函数体末尾可达落出报 [`INK-S0871`](diagnostics.md#所有权构造与流分析-ink-s0800)。
  - 函数、方法和闭包按体内返回类型检查（[协程实现](check.md#arch-sema-async)取 `BodyResultType`），非 `void` 时末尾可达落出报 [`INK-S0872`](diagnostics.md#所有权构造与流分析-ink-s0800)。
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
            std::vector<std::uint8_t> ManuallyDestroyed; // 仅用于抑制 INK-S9013 误报，不参与绑定状态判定
            std::vector<std::vector<std::uint64_t>> PendingMovesByLoop;
            std::vector<std::set<LifetimeAlternative>> LifetimeProjections; // 按检查与来源组的稳定编号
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
            void analyzeAwait(const hir::HirAwaitExpr* Await, FlowState& State, bool EmitDiagnostics);
            void analyzeYield(const hir::HirYieldStmt* Yield, FlowState& State, bool EmitDiagnostics);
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
            std::vector<std::vector<std::size_t>> ProjectionIdsByCheck;
            std::unordered_set<const hir::HirAssignStmt*> ReachedWrites;
            std::vector<bool> ReadOrBorrowedBySlot;
            std::vector<std::uint64_t> DeclarationLintMasks;
            std::vector<std::optional<SlotState>> JoinedExitStateBySlot;
            bool HasErrors = false;
    };
} // namespace ink::sema
```
