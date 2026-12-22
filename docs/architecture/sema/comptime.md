# `ink::sema::comptime` 编译期解释器、指针出处模型与跨期物化

- **源码路径**：`src/include/ink/sema/comptime/`（`comptime_value.h`、`comptime_alloc_table.h`、`comptime_evaluator.h`、`value_materializer.h`、`sandbox_file_reader.h`）、`src/lib/sema/comptime/`
- **关联规范**：[`basic-global-init`](../../semantic/01-basic-concepts.md#basic-global-init)、[`arith-comptime-vs-fold`](../../semantic/02-types-and-conversions.md#arith-comptime-vs-fold)、[`arith-float`](../../semantic/02-types-and-conversions.md#arith-float)、[`mem-union-pod`](../../semantic/03-memory-and-ownership.md#mem-union-pod)、[`escape-lifetime`](../../semantic/03-memory-and-ownership.md#escape-lifetime)、[`ct-only-types`](../../semantic/08-comptime-and-metaprog.md#ct-only-types)、[`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize)、[`ct-slot-addressing`](../../semantic/08-comptime-and-metaprog.md#ct-slot-addressing)、[`ct-limits-io`](../../semantic/08-comptime-and-metaprog.md#ct-limits-io)

---

### arch-sema-comptime

**基于单层 HIR 的编译期解释器、分配账本与带寿命代数指针模型** `[DONE]`

`ComptimeEvaluator` 直接在单层定型的 [`hir::HirFuncBody`](../hir/nodes.md#arch-hir-containers) 与 [`hir::HirExpr`](../hir/nodes.md#arch-hir-exprs) 上解释求值。普通函数、泛型实例、`comptime func`、`@decorator`、属性求值与全局变量静态初始化器共用同一解释引擎，在精确执行路径上拦截全部编译期禁止操作与内存违约。资源上限配置统一从 [`SemaConfigLimits`](session.md#arch-sema-config) 读取。

## 核心数据结构与不变量

1. **分配账本（`ComptimeAllocTable`）**
   - 为每个局部槽（`ComptimeLocal`）和堆块（`ComptimeHeap`，种类见 `ComptimeAllocKind`）分配唯一 `AllocId`，块表采用 `std::deque<ComptimeAllocBlock>`。同一逻辑对象的子对象只读性、`UnderStage1Construction` 与 `InterfaceViewGeneration` 沿内联路径记录到相应 `ComptimeValue` 节点，分别处理嵌套的 `class` 和 `Outer.__deinit__()` 中 `const` 字段的寿命。
   - **双计数器堆预算与目标 `isize.MAX` 边界**：有目标 ABI 布局的元素（以及非空动态拼接生成的 `DynamicString` 与堆擦除 `ClosureEnv` 堆缓冲）按 `Capacity * size(ElementType)` 计入 `LiveHeapBytes`，纯编译期元素按 `Capacity` 计入 `LiveHeapSlots`；每次分配（`allocBuffer`、`allocArray`、`new`、`DynamicString` 拼接等）前独立校验总字节数不超过目标 `isize.MAX` 且不超过 `MaxHeapBytes` / `MaxHeapSlots`（超限报 [`INK-S0922`](diagnostics.md#编译期求值反射与封口-ink-s0900) / [`INK-S0923`](diagnostics.md#编译期求值反射与封口-ink-s0900)）；空串拼接 `"" + ""` 零分配直接返回静态空串，不计入 `LiveHeapBytes`；`freeBuffer` / `freeArray` 在 `len == 0` 时按规范空操作放行，非空时与 `delete` 按 `ComptimeAllocKind` 精确核对完整 `[0, Capacity)` 基址范围（拒绝子切片/偏移指针，且 `freeBuffer` 额外校验缓冲区内无残留已初始化的 `!HasTrivialDrop` 元素）并扣除全部用量（混用、非基址、残留活跃非平凡元素或重复释放均报 [`INK-S0914`](diagnostics.md#编译期求值反射与封口-ink-s0900)）；绝不调用用户 [`#[globalAllocator]`](../../semantic/03-memory-and-ownership.md#mem-new-delete)。每当编译期值跨出求值帧驻留为 `comptime const`、泛型值实参、`AttrRetention.Comptime` 属性记录、`quote` 捕获或闭包捕获时，均**递归遍历聚合/元组/数组/活跃联合体字段**将其中所有 `DynamicString` 晋升为 `ConstValPool::ReadonlyBlobs` 并释放对应临时堆块，避免合法 `comptime const S = "a" + "b";`、`Box["a" + "b"]` 或 `quote` 捕获误报泄漏。
   - **槽位初始化与 `union` 活跃态**。`InitBitmap` 按位跟踪顶层槽位是否就绪。Stage 1 中，`ObjectSlots` 内已开始构造的 `ComptimeValue::Elements` 用 `ComptimeValueKind::Uninitialized` 标识未初始化子字段。每个联合体实例以 `ComptimeValue::ActiveUnionFieldIndex` 实现 [`mem-union-pod`](../../semantic/03-memory-and-ownership.md#mem-union-pod)。
     - 字段投影核对活跃索引，非活跃访问报 [`INK-S0912`](diagnostics.md#编译期求值反射与封口-ink-s0900)。赋值定位时保存下述 `BorrowChain`，写回前复核代数与索引，再执行字段类型的更新计划。更新本身不改字段的代数或活跃索引。
     - [`HirPlacementNewExpr::IsDirectUnionFieldAddr`](../hir/nodes.md#arch-hir-exprs) 只免除定位时最后一级字段的活跃检查。经指针中转的 `new[p]` 仍按下述代数链定位。开始原地构造时检查原活跃对象能否被覆盖，结束其寿命并清除索引，构造完成后登记新索引。
     - 执行[整值更新计划](types.md#arch-sema-nominal-hierarchy)时，先保存来源值和索引，再校验旧活跃字段的覆盖条件。`BuiltinCopy` 复制索引与对应字段值，`BuiltinMove` 将两者转交目标并清空源索引。
   - **精确内存违约拦截**：读取/搬移/更新未初始化槽报 [`INK-S0910`](diagnostics.md#编译期求值反射与封口-ink-s0900)；对未初始化槽显式/自动析构或重复析构报 [`INK-S0911`](diagnostics.md#编译期求值反射与封口-ink-s0900)；`new[ptr]` 目标类型不符、原地构造或联合体整值写入违反覆盖条件报 [`INK-S0913`](diagnostics.md#编译期求值反射与封口-ink-s0900)；重复释放或释放非完整/非配对缓冲区报 [`INK-S0914`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
   - **只读状态**。分别记录拥有绑定与各内联子对象施加的只读限制。按 [`init-syntax-scope`](../../semantic/04-calls-and-lifecycle.md#init-syntax-scope) 在结果交付时启用拥有绑定的限制。初始化字段的首次写入按 [`init-definite`](../../semantic/04-calls-and-lifecycle.md#init-definite) 检查，完成后该 `const` 字段自身的限制立即生效。`__init__` 不重开字段初始化权限。按 [`drop-raii-aggregate`](../../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate) 在各对象开始自动析构时逐层解除对应限制，外层析构期间仍检查字段自身的限制。通过别名写入时核对实际路径上生效的限制。对 `#[mutable]` 字段保留 [`place-const-value` 的编译期专门检查](../../semantic/03-memory-and-ownership.md#place-const-value)，包括尚未写入的可写借用、取址与方法调用。违约报 [`INK-S0915`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
2. **带出处和寿命代数的指针（`ConstPtrVal`）**
   - 严禁将宿主 C++ 内存地址解释为 Ink 指针。每个 `ConstPtrVal` 携带 `{Origin, AllocOrBlobId, TargetSymbolDef, TargetInstance, ClosureEntry, TargetInterfaceType, InterfaceImplType, Position, BorrowChain, IsReadonly}`（其中 `TargetInterfaceType` 记录接口胖指针的静态目标接口 `I`，`InterfaceImplType` 记录建立视图时的具体实现类型，值类型视图固定使用 `InterfaceImplType`，类视图动态核对当前 `DynamicClassType`）：
     - `FunctionSym` 用 `TargetSymbolDef` 和可选的 `TargetInstance` 表示具名入口，或用 `ClosureEntry` 表示[闭包的单槽入口](types.md#闭包的单槽入口)，两种载荷互斥。判等、驻留、解释调用和重定位均保留所选入口的完整身份。
     - 只读槽分用两种 `Origin`。`ComptimeReadonlyCopy` 标识为物化 `comptime const` 建立的副本，`ReadonlySequence` 标识反射清单等独立的编译期只读序列。两者用 `AllocOrBlobId` 引用 `ComptimeReadonlySlot`。取子视图、捕获、驻留和[跨包重建](../inkmeta/schema.md#arch-inkmeta-values)保留原来源、原槽身份和位置。不能按元素内容合并独立存储，也不能因切片绑定到常量就把底层序列改成物化副本。
     - `Position`：无论有布局存储还是纯编译期存储，均保留拥有的 `SubobjectPath`（字段/变体/元素下标链，确保 `optional[u8]` 等同偏移同型 `union` 字段在 `new[&u.item]` 时可无歧义区分活跃字段）；有布局存储同时维护 `ByteOffset`，步进 `p.add(delta)` 按 `Origin` 与当前有效有布局存储对象解析精确字节上界 `ActiveByteSize`（`ComptimeLocal`/`ComptimeHeap` 取对应块有效字节大小，`StaticGlobal`/`ComptimeReadonlyCopy` 取目标类型布局大小，`StaticReadonlyBytes` 取只读字节表长度，`ReadonlySequence` 的有布局元素用底层序列长度和元素布局计算范围，位于 `IsComptimeOnly` 外层结构体内部的有布局子字段取该子字段自身布局大小），严格校验新偏移落在 `[0, ActiveByteSize]`（支持结构体跨字段合法步进，禁止在指向派生类对象的 `*Base` 上按基类步幅步进）：**当 `delta == 0` 时原样保留既有 `SubobjectPath` 与 `BorrowChain`（不因同偏移同型联合体字段重算丢路径）**，仅当 `delta != 0` 时按新 `ByteOffset` 重算 `SubobjectPath` 与 `BorrowChain`；纯编译期存储按 [`ct-slot-addressing`](../../semantic/08-comptime-and-metaprog.md#ct-slot-addressing) 使用 `SlotIndex` + `SubobjectPath` + `InnerByteOffset`。指向同一分配尾后位置（one-past-the-end）的指针本身合法，比较仍须通过下文的来源检查；但对尾后位置解引用或越出上界步进立即报 [`INK-S0905`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
     - 路径分量与 `BorrowChain` 对应序号均用 `std::uint64_t`。沿宿主类型逐级校验。数组下标须符合目标 `usize` 与实际元素范围，字段、变体和元组序号在核对相应表长及索引位宽后才可转换为表索引。尾后位置沿用位置表示，不解码成可访问元素。检查 `array[u8, 4294967297]` 的下标 `4294967296` 在 64 位目标上写出再恢复后仍与元素 0 不同。
     - **`BorrowChain` 与对象寿命**。`ComptimeAllocTable::NextGeneration` 分配单调递增的非零代数。`BorrowChain` 保存沿途各级 `{AllocId, SubobjectOrdinal, ExpectedGeneration}`。对象节点分别保存 `ObjectGeneration` 与 `InterfaceViewGeneration`，按 [`escape-lifetime`](../../semantic/03-memory-and-ownership.md#escape-lifetime) 维护。
       - `MoveSlot`、隐式移出、`markSlotDeinited` 与 `ptrTake` 清除目标就绪状态，刷新其内部全部子对象的代数。保留目标自身的原代数供 [`new[p]`](../../semantic/03-memory-and-ownership.md#mem-new-delete) 核验定位权限，定位时仅免除最后一级就绪检查，仍核对完整代数链和宿主寿命。重建子对象时分配新代数，只有原存储持续有效的完整对象槽同型重建后才沿用直接借用的代数。联合体直接字段构造另走活跃字段检查。
       - [接口视图](../../semantic/06-oop-and-interfaces.md#iface-polymorphism)绑定时记录 `ExpectedInterfaceViewGeneration`。对象寿命结束时刷新 `InterfaceViewGeneration`，即使原址重建也不复用旧代数。析构中 `RollbackClassVptr` 只更新当前 `DynamicClassType`。每次经视图访问时校验代数和当前类型对 `TargetInterfaceType` 的实现，类用当前动态类型，值类型用 `InterfaceImplType`。回退时仍实现的接口继续按当前层分派，失效访问报 [`INK-S0916`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
       - 联合体字段被覆盖时刷新该字段及其子对象的代数，包括原字段同型重建。堆释放或局部作用域退栈置 `IsFreed = true` 并递增根块代数使指向该块的全部指针失效。每次解引用、读取切片元素或访问接口视图前验证整条代数链，失配报悬垂借用 [`INK-S0916`](diagnostics.md#编译期求值反射与封口-ink-s0900)。寿命代数不参与地址判等，也不写入物化产物。

#### 账本的物理存储

[目标预算](../../semantic/08-comptime-and-metaprog.md#ct-limits-io)只按上述计数器核验。`Capacity` 是目标容量，不据此预构造同等数量的解释器对象。

- 定宽数值、布尔、字符及原始字节缓冲的值区用 `ScalarBytes`，按目标字节序读写，保留浮点位模式。`readAt` 仅在操作数边界解码当前元素。对象、指针及需要隐藏信息的值用 `ObjectSlots` 按索引存放，只为实际构造中的、有值或仍需跟踪寿命的槽建立记录。空槽不从字节内容推断。
- 标量的寿命代数在首次需要记录借用时由 `allocateGeneration` 分配，按索引纳入 `BorrowedGenerations`。代数的保留和刷新严格按上文 `BorrowChain` 处理，包括 `new[p]` 定位及完整槽同型重建的例外。只要仍有这种定位义务，即使就绪位为假也保留记录。校验时记录缺失或代数不符均失败，不能在校验旧借用时补建。复杂对象使用节点本身的代数。
- 释放后立即归还值区、位图和借用元数据，只保留失效身份与诊断所需信息。验证 64 MiB 的 `u8` 缓冲时，连续值区占 64 MiB，位图占 8 MiB，从未借用的槽不分配代数项。另测少量借用后重建、释放和多轮重新分配，核对旧借用失效和宿主峰值。

### arch-sema-callable

**编译期调用与存储访问**

按 [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) 对已解析的具体目标判定调用资格。直接调用、函数值、函数指针和动态分派在确定实际入口之后、请求本地 HIR 或读取依赖包求值体之前执行同一判定。导入函数报 [`INK-S0902`](diagnostics.md#编译期求值反射与封口-ink-s0900)，其他外部 ABI 函数报 [`INK-S0901`](diagnostics.md#编译期求值反射与封口-ink-s0900)，即使本包有定义也不取体。通过后才可向 `invokeFunction` 提交已验证的函数体。[发布求值体](emission.md#arch-sema-template-reachability)时只查询资格，不产生调用诊断。未执行路径、仅对符号取址均不触发调用检查。

**实际执行路径上的诊断**

   - 执行 `addr()`、`ptrAddr`、`ptrData`、`byteOffset`、`alignUp`、`fromAddr`、`ptrCast`、`constCast` 以及 `Mutex`/`Atomic[T]` 原语 → 报硬错误 [`INK-S0901`](diagnostics.md#编译期求值反射与封口-ink-s0900)；
   - 读取 `#[linkImport]` 全局变量或对在界的 `#[linkImport]` 静态符号裸指针解引用/`ptrTake` → 报硬错误 [`INK-S0902`](diagnostics.md#编译期求值反射与封口-ink-s0900)；对 Ink 定义的 `StaticGlobal` 执行 `ptrTake` → 报硬错误 [`INK-S0928`](diagnostics.md#编译期求值反射与封口-ink-s0900)；按 [`basic-global-init`](../../semantic/01-basic-concepts.md#basic-global-init) 与 [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize)，**一切编译期求值统一禁止读取任何运行期全局变量或非 `comptime` 静态字段**（直接读取 Ink 定义的对象或经引用/指向 Ink 定义的 `StaticGlobal` 的在界裸指针解引用均报硬错误 [`INK-S0917`](diagnostics.md#编译期求值反射与封口-ink-s0900)；仅允许对运行期全局/静态存储取地址 `&G` 而不读取其内容）；在 Stage 1 构造期间对正在构造的对象节点置 `UnderStage1Construction = true`，拦截经别名指针提前读写尚未完成构造的字段或外泄未构造完成对象（[`init-complete`](../../semantic/04-calls-and-lifecycle.md#init-complete)，报 [`INK-S0910`](diagnostics.md#编译期求值反射与封口-ink-s0900) / [`INK-S0915`](diagnostics.md#编译期求值反射与封口-ink-s0900)）；
   - 写入运行期静态存储（全局变量 / 非 `comptime` 静态字段，不含当前初值目标槽构造） → 报 [`INK-S0903`](diagnostics.md#编译期求值反射与封口-ink-s0900)；
   - 先按 [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) 和 [`ct-slot-addressing`](../../semantic/08-comptime-and-metaprog.md#ct-slot-addressing) 检查比较，禁止的组合报 [`INK-S0904`](diagnostics.md#编译期求值反射与封口-ink-s0900)。`ReadonlySequence` 按底层序列及位置比较，不套用 `ComptimeReadonlyCopy` 的非空判等限制。回归覆盖非空 `typeInfo(S).fields.asPtr()` 与自身判等为真、物化副本指针与自身判等报错、两者各自与 `nullptr` 判等为假。空指针或尾后位置解引用及越界步进报 [`INK-S0905`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
   - 对[单槽函数指针调用](../../semantic/04-calls-and-lifecycle.md#closure-fn-value)，在 `OrderedEvalArgs` 求值和绑定完成后检查先前保存的入口，再对非空入口判定调用资格。入口为空或对空 `func_ptr` 执行 `FuncPtrToFuncValue` 均报 [`INK-S0929`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
   - 整型除零/取余零、数组/切片/`getUnchecked` 单下标越界、倒置切片范围 `start > end`、`fromRawParts` 空指针非零长度、非空 `fromRawParts` 元素类型/对齐/出处/容量溢出或未初始化元素槽、`checkCast` 失败 → 分别报硬错误 [`INK-S0906`](diagnostics.md#编译期求值反射与封口-ink-s0900)、[`INK-S0907`](diagnostics.md#编译期求值反射与封口-ink-s0900)、[`INK-S0933`](diagnostics.md#编译期求值反射与封口-ink-s0900)、[`INK-S0908`](diagnostics.md#编译期求值反射与封口-ink-s0900)、[`INK-S0919`](diagnostics.md#编译期求值反射与封口-ink-s0900)（未初始化元素报 [`INK-S0910`](diagnostics.md#编译期求值反射与封口-ink-s0900)）、[`INK-S0909`](diagnostics.md#编译期求值反射与封口-ink-s0900)；`invokeFunction`、`evaluateExpr` 与 `executeExpansionComptimeBlock` 进入每个 `HirFuncBody` 时均压入隔离式 [`LintSnapshotGuard`](diagnostics.md#arch-sema-lint-allow)`(Session.lintScopes(), Body->InheritedAllowLintMask)`（不叠加调用方外层 `#[allow]`），使 `compileWarning(msg)`（[`INK-S9015`](diagnostics.md#语义告警与-lint-表-ink-s9000)）严格遵循被调函数自身词法环境，而 `compileError(msg)` 发射硬错误 [`INK-S0970`](diagnostics.md#编译期求值反射与封口-ink-s0900)（不可被 SFINAE 抑制）；编译期浮点运算**固定经 `llvm::APFloat` 软件 IEEE-754 实现**确定性求值（禁止依赖宿主浮点或 `#pragma STDC FP_CONTRACT OFF`，彻底消除跨架构与 MSVC 差异），`bitCast` 直接在整型与 `Float32Bits`/`Float64Bits` 的 IEEE-754 无符号位模式间按位重解释，全程保留精确 NaN 符号与载荷位直至物化边界（[`conv-bitcast`](../../semantic/02-types-and-conversions.md#conv-bitcast)）。若解释器遇到非法 `AllocId`、损坏 `ConstPtrVal` 或 HIR 操作数类型失配，立即触发 ICE [`INK-S9904`](diagnostics.md#ice-诊断码表)。

#### arch-sema-eval-destination

**求值目的地与调用帧**

1. `evaluateExpr` 的 `Destination` 按 [HIR 逻辑目的地](../hir/nodes.md#arch-hir-exprs)传入。已选位置用 `ConstPtrVal` 表示分配、元素及内联路径，保留借用链和访问权限。须[动态选址](../hir/nodes.md#arch-hir-assign-result)时，`PendingAssignmentDestination` 保留已定位的目标和当前帧内的赋值计划，直到命中分支首次需要地址时才取标志并解析一次。条件值仅向命中分支转发，`HirStmtExpr` 传给结果表达式，聚合构造逐项派生子地址。[动态数组初始化](../hir/nodes.md#arch-hir-element-init)以本轮元素为目的地。
2. `invokeFunction` 只接收已解析的可选目的地，将地址写入新帧 `SretDestination`。`SretTarget` 是这一路径的别名，访问时取完整地址，不能只查 `LocalSlotAllocIds`。需要落位而调用方未给出地址时，先在调用方建立带清理责任的结果槽。返回操作按 [`TransferKind`](../hir/nodes.md#arch-hir-stmts) 向该位置取得结果。被调帧不拥有该位置。
3. 成功结果 `EvalResult` 的 `InitializedDestination` 分支交回已完成的地址，调用方只接管责任，不再写回、重建或二次清理。独立值用 `ComptimeValue`，无值用 `std::monostate`。失败或暂挂沿 `ExpansionResult` 上交，不提交未完成的目的地。用 [`SelfNode`](../../semantic/03-memory-and-ownership.md#mem-raii-move) 覆盖普通、条件和字段初始化，检查自指地址及退出清理。
4. `CallStack` 只在尾端压入和弹出帧。嵌套调用与退出清理期间可保留仍存活的帧引用，不能保存跨压栈的迭代器或使用已弹出的引用。预算栈与词法块栈在重入后按下标重新访问。

**解释器中的值和调用帧**

   - 解释 [`HirConditionalExpr`](../hir/nodes.md#arch-hir-exprs) 时仅进入命中路径。地点形式保留选中的 `ConstPtrVal` 及其借用链，后续读写、绑定与取址复用该位置，访问权限取合流后的 `Category`，不修改底层分配的权限。值形式沿用调用方传入的结果槽。
   - `slice` / `mut_slice` 保存 `{ConstPtrVal, SliceLen}`；静态 `string` 保存只读字节表句柄，字符串拼接在申请缓冲前按 [`op-builtin-eq-string`](../../semantic/05-expressions-and-flow.md#op-builtin-eq-string) 检查目标长度上限，超限走缓冲容量错误。非空动态拼接构造的 `string` 在 `ComptimeAllocTable` 中分配 `DynamicString` 堆缓冲以纳入 `LiveHeapBytes` 记账与悬垂视图校验；
   - 对[保留到解释阶段的 `type` 比较](check.md#arch-sema-desugar)，在当前调用帧取两侧的 `MetaTypePayload`，按规范类型身份计算 `Eq` / `Ne`。不把本次形参值折叠回共享函数体。
   - [带声明身份的记录](reflect.md#arch-sema-reflect-comptime)用 `ComptimeValue::HiddenBoundMemberDef` 保存声明，用 `HiddenBoundOwnerType` 和 `HiddenBoundMemberInstance` 保存已确定的具体宿主和实例键。按值复制或移动、嵌套聚合复制、常量驻留和 `quote` 捕获时连同 `Elements` 一并传递。执行 `SynthesizedMemberwiseCopy` 时也复制隐藏绑定。[阶段视图](reflect.md#arch-sema-stage-views)和[属性挂载槽](expand.md#arch-sema-attr-pipeline)也沿用这一传递路径。驻留键须区分不同绑定、阶段视图和槽号，不能仅按公开字段合并。跨包还原见[常量图](../inkmeta/schema.md#arch-inkmeta-values)。
   - 双槽 Ink `func` 按 [`closure-fn-value`](../../semantic/04-calls-and-lifecycle.md#closure-fn-value) 判断内联或堆擦除（仅走堆擦除时分配 `ComptimeAllocKind::ClosureEnv` 并计入 `LiveHeapBytes`）；
   - 对 `ClassVirtualSlot`，调用 [`HierarchyBuilder::resolveClassVirtual(DynamicClassType, Slot)`](types.md#arch-sema-nominal-hierarchy) 取得方法体。接口调用直接使用有效表中的 `ImplMethod`。构造就绪写入与合成 `drop_in_place` 中的 [`HirStmtKind::RollbackClassVptr`](../hir/nodes.md#arch-hir-stmts) 实时更新 `DynamicClassType` 并按上述模型校验旧视图有效性。
   - **赋值与返回**。解释器消费[流分析回填](flow.md#arch-sema-move-drop)的 [`AssignmentPlan` 与 `TransferKind`](../hir/nodes.md#arch-hir-stmts)。定位目标后按[求值目的地](#arch-sema-eval-destination)解释右侧。`InitBitmap` 表示物理槽就绪，与绑定标志分开。经旧指针手动恢复槽位不恢复绑定标志，绑定重建时另按 [`mem-new-delete`](../../semantic/03-memory-and-ownership.md#mem-new-delete) 核验覆盖前提。`Init` 对已直接构造的结果沿用其槽位代数，`Update` 以原址调用已解析方法、按序解释逐项计划或执行内置更新。类更新保留目标代数和 `DynamicClassType`。借用的源投影沿用完整右值的 `ConstPtrVal` 路径，临时槽按[临时对象的清理条件](../hir/nodes.md#临时对象的清理条件)处理。`DirectOrCopy` 执行计划指定的直接写入或拷贝，`ImplicitMove` 使来源失效并清除原槽标志。返回值取得后再执行清理，对清理中的每次实际访问检查借用链。
   - **移动赋值调用**。以源 `ConstPtrVal` 的分配和内联路径跟踪本次调用派生的借用。记录写向外部存储的相关位置，在正常返回时复核仍存活的外部写入及两侧槽位的就绪状态。实际违反[方法体契约](flow.md#arch-sema-move-drop)报 [`INK-S0825`](diagnostics.md#所有权构造与流分析-ink-s0800)，丢弃本次调用的检查记录。
   - `HirComptimeTypeQueryExpr` 的 `IsMoveAssignable` 携带原 `QueryingModuleIndex` 进入[协议查询](query.md#4-协议能力查询缓存protocolquerycache)，不构造操作数或执行方法体。

### arch-sema-file-reads

**沙箱只读文件 I/O 与增量依赖（`SandboxFileReader`）**

   - `SandboxFileReader` 由 [`SemaSession`](session.md#arch-sema-session) 统一持有（经 `Session.sandboxFileReader()` 供 `ComptimeEvaluator` 与 [`InkMetaSerializer`](../inkmeta/schema.md#arch-inkmeta-reuse) 共享），实现 `readFile` 与 `readFileBytes`（[`ct-limits-io`](../../semantic/08-comptime-and-metaprog.md#ct-limits-io)）：严格区分路径解析基准模块 `BaseModule`（调用 Token 所在源文件目录，跨模块 `quote` 使用原 `quote` 文件目录；无源码依赖包经 `Session.options().PackageResourceRoots` 映射原包目录，缺失报 [`INK-S0932`](diagnostics.md#编译期求值反射与封口-ink-s0900)）与消费模块 `ConsumingModule`（增量依赖记录归属 `DepsByModule[ConsumingModule]`）。
   - 按 [`ct-limits-io`](../../semantic/08-comptime-and-metaprog.md#ct-limits-io) 规范化路径、检查授权并区分读取失败。未经许可的绝对路径和越界路径分别报 [`INK-S0930`](diagnostics.md#编译期求值反射与封口-ink-s0900)、[`INK-S0931`](diagnostics.md#编译期求值反射与封口-ink-s0900)。文件不存在时，`ResolvedCanonicalPath` 记录词法规范化后的完整路径，以便新增文件后重新检查。
   - 读取长度在窄化到目标整数、分配内容缓冲或创建只读字节表前按 [`ct-limits-io`](../../semantic/08-comptime-and-metaprog.md#ct-limits-io) 核验。超长与其他可恢复失败一样写入读取依赖。回归覆盖 32 位目标读取 2 GiB 沙箱内文件后缩短为有效文本，复验应发现两个入口均由无值变为有值。
   - 两个读取入口在任何可恢复失败前即确定 `FileReadKind`。实际尝试的每次读取都以 `ExternalFileDepEntry` 追加到消费模块的 `DepsByModule`。通过 `Session.queryEngine().recordFileRead` 把模块与追加序号登记到当前查询的[输入集](query.md#arch-sema-query-dependencies)，不能只按路径去重。未读到字节与成功读到空文件须可区分。复验沿用[原读取模式](../inkmeta/schema.md#arch-inkmeta-dep-mapping)。回归覆盖同一路径从缺失变成仅含字节 `FF` 的文件，文本仍无值，原始字节读取成功。

---

### arch-sema-materialize

**跨期物化器（`ValueMaterializer`）与求值收尾三步序** `[DONE]`

每次独立顶层求值（`comptime const`、`comptime(expr)`、满足静态初始化条件的全局初值、装饰器、属性或无外层 `comptime var` 的声明级 `comptime { ... }`）在入口向 `BudgetStack` 压入独立的 `EvalBudgetFrame{ExecutedSteps = 0, CallDepthBase = CallStack.size()}` 并记录 `EvaluationMark`（退出时弹栈，确保装饰器重入 `declShape(B)` 等嵌套顶层求值绝不篡改外层步数预算与调用深基准）；同时通过 `beginExpansionBudgetScope` / `endExpansionBudgetScope` / `consumeExpansionStep` 与 [`DeclExpander`](expand.md#arch-sema-expand)（声明级 `comptime for` 与递归 `@decorator`）以及 [`TypeChecker`](check.md#arch-sema-typecheck)（语句级 `comptime for`，内嵌 `comptime(...)` 复用当前展开步数预算而不清零重置）共享展开期步数预算，防止绕过 `ComptimeMaxSteps`。

**逻辑清理**。解释器按 [HIR 清理登记](../hir/nodes.md#arch-hir-containers)和 [`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order) 执行实际经过的出口。`DeferPrefixEnds` 按[词法清理前缀](../hir/nodes.md#arch-hir-stmts)维护当前帧的块游标栈，退出每层块完成清理后弹出该层游标。每个拥有槽单独记录清理责任。初始化成功时激活，合法移出时取消，按绑定重建时重新激活。显式析构与 `ptrTake` 清除槽的就绪状态，保留原有清理责任。即使动作已变为 `Inactive`，仍对负有责任的槽按 [`drop-rebuild`](../../semantic/04-calls-and-lifecycle.md#drop-rebuild) 核验恢复状态，并沿 `PartialMoveExclusions` 以外的内联路径检查子对象。联合体结束寿命前按 [`mem-union-pod`](../../semantic/03-memory-and-ownership.md#mem-union-pod) 检查遗留的活跃字段，不替持有者析构。未履行责任报 [`INK-S0911`](diagnostics.md#编译期求值反射与封口-ink-s0900)，无须执行机器析构代码的槽也参加检查。

#### arch-sema-persistent-slots

**跨语句持久槽**

`beginLexicalBlockHeapScope` 以[所属词法块](../../semantic/08-comptime-and-metaprog.md#ct-var-scope)为单位建立纪元。`registerPersistentComptimeVar` 按声明顺序登记槽，`OuterComptimeVarKey` 将各语句帧绑定至同一持久槽。非引用局部 `comptime var` 和 `comptime const` 都用此入口。先建立 `Uninitialized` 槽，再按[求值目的地](#arch-sema-eval-destination)将声明初值或首次合法写入落到原槽。没有初值时保留空槽。

- 每个合成求值体开始检查前，`FlowAnalyzer` 按键用 `persistentBinding` 读取本次展开的绑定状态，`Uninitialized`、`Initialized`、`MovedOut` 分别映射到 `Uninitialized`、`Initialized`、`MovedFrom`，同时传入可写性。求值帧的绑定标志取同一份入口状态。快照读取先检查绑定再核验实际槽位，不能从空槽生成常量。
- 初次写入成功后，经 `commitPersistentWrite` 将绑定置为 `Initialized`。`IsConst` 为真时同步冻结为只读，后续写入按[赋值流检查](flow.md#arch-sema-move-drop)拒绝。可变绑定的更新、合法移出和重建按实际路径维护状态和[清理责任](#arch-sema-materialize)。[显式析构与原址恢复](../../semantic/04-calls-and-lifecycle.md#drop-rebuild)只改变物理状态，不用 `InitBitmap` 覆盖绑定状态。
- 嵌套展开共享作用域内的当前记录。下一段合成体只继承前段成功执行后的状态，不取静态分支汇合值。暂挂或淘汰时回滚受影响的记录与账本，保留[展开等待关系](query.md#arch-sema-expansion-wait)。整块展开完成时，`endLexicalBlockHeapScopeAndVerify` 按声明逆序执行上述逻辑清理，再检查本纪元泄漏。单条语句级编译期块退出时不清理外层持久槽。

#### 独立求值收尾

独立求值按 [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) 收尾。


1. 求得顶层表达式的 [`EvalResult`](#arch-sema-eval-destination)，保持结果槽和本次求值的语句级临时对象存活。已落位时从实际地址读取快照，不把读取视为一次 Ink 拷贝构造。
2. 若需跨越至运行期，调用 `ValueMaterializer::materializeToRuntimeConst(Value, StaticType, TargetKind, Ledger, Span)`：
   - **类型准入检查**。按 [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) 以 `(TypeId, TargetKind)` 建立[资格查询](query.md#arch-sema-qualification)。共享与独立类别分别映射到 `ReadonlyShared` 和 `OwnedTargetSlot`，仅为需要递归检查的类型建边。运行期属性声明与实际物化复用同一检查。失败沿原因边报 [`INK-S0925`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
   - **实际值递归快照提取**：提取与 `ComptimeAllocTable` 完全脱钩的不可变常量值驻留进 `ConstValPool`（浮点 `NaN` 归一为规范静默 NaN：`f32` 取 `0x7FC0'0000U`，`f64` 取 `0x7FF8'0000'0000'0000ULL`；`string` 置只读标志；`RuntimeTypeInfoVal` 保留规范 `TargetType` 供后端重定位至对应只读 RTTI 元数据；单槽函数指针须为空或指向运行期无捕获静态入口；空切片 `SliceLen == 0` 统一规范化为 `{Null, 0}`；非空可变指针 `*T`/`*I` 与非空 `mut_slice[T]` 拒绝物化报 [`INK-S0926`](diagnostics.md#编译期求值反射与封口-ink-s0900)；非空只读指针 `*const T`/`*const I` 允许引用 `StaticGlobal`、`ComptimeReadonlyCopy`（须同步递归核验底层 `comptime const` 值本身满足 `ReadonlyShared` 物化准入，不可物化则报 [`INK-S0925`](diagnostics.md#编译期求值反射与封口-ink-s0900)/[`INK-S0926`](diagnostics.md#编译期求值反射与封口-ink-s0900)）或 `StaticReadonlyBytes` + 合法子偏移，不能把 `ReadonlySequence` 或 `AttrRecordSlot` 直接作为运行期地址；非空 `slice[T]` 按 [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) 检查来源、寿命和范围，静态符号基底读取[已核验的初始化类别](query.md#arch-sema-global-init)，保留原始出处和偏移而不读取元素，来源不合格报 [`INK-S0927`](diagnostics.md#编译期求值反射与封口-ink-s0900)；`union` 按 [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) 保存活跃字段快照，无活跃字段报 [`INK-S0934`](diagnostics.md#编译期求值反射与封口-ink-s0900)）。
3. **统一清理与所有权可达性堆泄漏检查**：按 [`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order) 清理本次求值的全部局部对象与临时对象（不向运行期移交编译期析构责任），随后在对应求值纪元或所属词法块展开结束点调用 `ComptimeAllocTable::verifyNoUnfreedHeapBlocks(EpochMark, OuterPersistentRootAllocIds)`：若某堆块仍被尚未退出的外层 `comptime var` 可达（如嵌套块内重新分配并赋给外层 `comptime var`），则将其所有权晋升至对应外层纪元而不误报泄漏；其余任意未释放堆块时报 [`INK-S0924`](diagnostics.md#编译期求值反射与封口-ink-s0900) 并指向原分配 `AllocSpan`。

## 核心类、字段与接口

```cpp
namespace ink::sema
{
    enum class PtrOriginKind : std::uint8_t
    {
        Null,
        ComptimeLocal,
        ComptimeHeap,
        StaticGlobal,
        FunctionSym,
        ComptimeReadonlyCopy,
        ReadonlySequence,
        StaticReadonlyBytes,
        AttrRecordSlot,
    };

    struct BorrowGenerationHop
    {
            std::uint32_t AllocId = 0;
            std::uint64_t SubobjectOrdinal = 0;
            std::uint64_t ExpectedGeneration = 0;
    };

    struct PtrPosition
    {
            bool UsesLogicalSlot = false;
            std::uint64_t ByteOffset = 0;
            std::uint64_t SlotIndex = 0;
            std::vector<std::uint64_t> SubobjectPath;
            std::uint64_t InnerByteOffset = 0;
    };

    struct ConstPtrVal
    {
            PtrOriginKind Origin = PtrOriginKind::Null;
            std::uint32_t AllocOrBlobId = 0;
            hir::DefId TargetSymbolDef;
            const hir::MonomorphKey* TargetInstance = nullptr;
            std::optional<ClosureEntryKey> ClosureEntry;
            hir::TypeId TargetInterfaceType; // 接口胖指针视图的静态目标接口 I
            hir::TypeId InterfaceImplType;   // 建立接口视图时的具体实现类型（值类型固定有效，类视图以动态类型核验 TargetInterfaceType）
            std::uint64_t ExpectedInterfaceViewGeneration = 0; // 接口视图绑定时的目标对象节点接口视图代数
            PtrPosition Position;
            std::vector<BorrowGenerationHop> BorrowChain;
            bool IsReadonly = true;
    };

    enum class ComptimeValueKind : std::uint8_t
    {
        Uninitialized,
        Void,
        Bool,
        Char,
        Integer,
        Float32,
        Float64,
        UntypedFloatLiteral,
        String,
        MetaType,
        CodeFragment,
        RuntimeTypeInfoVal,
        Pointer,
        SliceView,
        FuncValue,
        Aggregate,
        Union,
        AttrInfoHandle,
    };

    struct ComptimeValue
    {
            ComptimeValueKind Kind = ComptimeValueKind::Uninitialized;
            hir::TypeId Type;
            std::optional<core::IntegerBits> IntBits;
            std::uint32_t Float32Bits = 0; // IEEE-754 binary32 位模式，运算经 llvm::APFloat，保留 NaN 载荷
            std::uint64_t Float64Bits = 0; // IEEE-754 binary64 位模式，运算经 llvm::APFloat，保留 NaN 载荷
            std::string RawFloatLiteralText;
            std::uint64_t ObjectGeneration = 0;        // 节点级寿命代数，用于子对象析构/联合体切字段/堆释放借用失效判定
            std::uint64_t InterfaceViewGeneration = 0; // 节点级接口视图代数（支持顶层与嵌套行内 class 子对象）
            bool IsReadonly = false;                   // 节点级只读标记（精确支撑 const 字段与嵌套只读子对象）
            bool UnderStage1Construction = false;      // 节点级 Stage 1 构造中标记，拦截经别名提前读写未完成构造的子对象
            std::uint32_t BlobOrFragmentId = 0;
            bool IsDynamicStringHeap = false;
            hir::TypeId MetaTypePayload;
            ConstPtrVal PtrPayload;
            std::uint64_t SliceLen = 0;
            ConstPtrVal ClosureEnvPtr;
            hir::TypeId DynamicClassType;
            std::uint32_t ActiveUnionFieldIndex = 0xFFFF'FFFFU;
            std::optional<StageViewId> HiddenStageView;
            std::uint32_t HiddenAttrRecordSlotId = 0xFFFF'FFFFU;
            hir::DefId HiddenBoundMemberDef; // 记录所指的声明，含非成员函数声明
            hir::TypeId HiddenBoundOwnerType; // 已具体化的绑定宿主，无宿主或仅有开放骨架时无效
            const hir::MonomorphKey* HiddenBoundMemberInstance = nullptr;
            std::vector<ComptimeValue> Elements;
    };

    enum class ComptimeAllocKind : std::uint8_t
    {
        LocalSlot = 0,
        SingleObject,
        RawBuffer,
        DynamicArray,
        DynamicString,
        ClosureEnv,
    };

    struct ComptimeAllocBlock
    {
            std::uint32_t AllocId = 0;
            std::uint32_t OwnerEpoch = 0; // 支持嵌套块把新分配堆块移交给外层 comptime var 时晋升归属纪元
            PtrOriginKind Origin = PtrOriginKind::ComptimeLocal;
            ComptimeAllocKind AllocKind = ComptimeAllocKind::LocalSlot;
            hir::TypeId ElementType;
            std::uint64_t Capacity = 0;
            std::uint64_t ChargedBytes = 0;
            bool IsLogicalSlotStorage = false;
            bool IsReadonly = false;
            bool IsFreed = false;
            std::vector<bool> InitBitmap;
            std::vector<std::uint8_t> ScalarBytes;
            std::unordered_map<std::uint64_t, std::uint64_t> BorrowedGenerations;
            std::unordered_map<std::uint64_t, ComptimeValue> ObjectSlots;
            core::SourceId AllocSource;
            core::SourceRange AllocSpan;
    };

    class ComptimeAllocTable final
    {
        public:
            ComptimeAllocTable(std::uint64_t MaxHeapBytes, std::uint64_t MaxHeapSlots);

            std::uint64_t allocateGeneration() noexcept; // 全局单调递增非零代数（自 1 起永不回零）
            std::uint32_t markEvaluationEpoch() const noexcept;
            std::uint32_t allocateLocalSlot(hir::TypeId Type, bool IsReadonly, core::SourceId Source, core::SourceRange Span);
            std::expected<std::uint32_t, core::Diagnostic> allocateHeapBlock(ComptimeAllocKind AllocKind, hir::TypeId ElemType, std::uint64_t Count, std::uint64_t ElemByteSize, bool IsComptimeOnlyElem, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> freeHeapBlock(std::uint32_t AllocId, ComptimeAllocKind ExpectedKind, core::SourceId Source, core::SourceRange Span);

            // 传入 ConstValPool& 以支持统一读取 ComptimeReadonlyCopy / ReadonlySequence / StaticReadonlyBytes / AttrRecordSlot 指针；按值返回 ComptimeValue 以直接兼容原始字节表解码。
            std::expected<ComptimeValue, core::Diagnostic> readAt(const ConstPtrVal& Ptr, hir::TypeId ExpectedType, const class ConstValPool& Pool, core::SourceId Source, core::SourceRange Span) const;
            std::optional<core::Diagnostic> writeAt(const ConstPtrVal& Ptr, ComptimeValue Value, bool RequireUninitialized, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> markSlotDeinited(const ConstPtrVal& Ptr, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> validateBorrowChain(const ConstPtrVal& Ptr, core::SourceId Source, core::SourceRange Span) const;

            std::optional<core::Diagnostic> verifyNoUnfreedHeapBlocks(std::uint32_t EpochMark, std::span<const std::uint32_t> OuterPersistentRootAllocIds);

        private:
            std::uint64_t NextGeneration = 1;
            std::uint64_t MaxHeapBytes = 0;
            std::uint64_t MaxHeapSlots = 0;
            std::uint64_t LiveHeapBytes = 0;
            std::uint64_t LiveHeapSlots = 0;
            std::deque<ComptimeAllocBlock> Blocks;
    };

    enum class FileReadKind : std::uint8_t
    {
        Utf8Text,
        RawBytes,
    };

    struct ExternalFileDepEntry
    {
            ModuleId BaseModule;      // 路径解析基准模块（跨模块 quote 时为原 quote 所在模块）
            ModuleId ConsumingModule; // 消费并记录本次增量依赖的目标模块
            FileReadKind ReadKind = FileReadKind::Utf8Text;
            std::string RawPath;
            std::string BaseDirectory;
            std::string ResolvedCanonicalPath;
            bool ReadSucceeded = false;
            std::uint64_t ContentSize = 0;
            std::array<std::uint8_t, 32> ContentSha256{};
    };

    class SandboxFileReader final
    {
        public:
            explicit SandboxFileReader(SemaSession& Session);

            std::expected<std::optional<std::string>, core::Diagnostic> readUtf8File(std::string_view RawPath, ModuleId BaseModule, ModuleId ConsumingModule, core::SourceId CallSource, core::SourceRange CallSpan);
            std::expected<std::optional<std::uint32_t>, core::Diagnostic> readRawBytesBlob(std::string_view RawPath, ModuleId BaseModule, ModuleId ConsumingModule, core::SourceId CallSource, core::SourceRange CallSpan);
            std::span<const ExternalFileDepEntry> recordedDeps(ModuleId ConsumingModule) const noexcept;

        private:
            SemaSession& Session;
            std::unordered_map<std::uint32_t, std::vector<ExternalFileDepEntry>> DepsByModule;
    };

    // 存储内容共用此结构，指针保留实际的 PtrOriginKind。
    struct ComptimeReadonlySlot
    {
            hir::TypeId ElementType;
            std::vector<ComptimeValue> Elements;
    };

    // 按规范值身份去重（忽略 ObjectGeneration 与动态/静态字符串来源差异，按内容去重 ReadonlyBlobs），
    // 确保 MonomorphKey::operator== 直接比较 ConstValId 即可保证 Box["a" + "b"] 与 Box["ab"] 为同一类型。
    class ConstValPool final
    {
        public:
            ConstValPool() = default;

            // Allocs 用于取得动态字符串内容。普通 SliceView 保留出处、偏移和寿命信息，待展开序列由拼接入口先行快照。不持久化局部借用。
            hir::ConstValId intern(ComptimeValue Value, const ComptimeAllocTable* Allocs = nullptr);
            const ComptimeValue& get(hir::ConstValId Id) const noexcept;
            std::uint32_t internReadonlyBytes(std::vector<std::uint8_t> Bytes);
            std::span<const std::uint8_t> getReadonlyBytes(std::uint32_t BlobId) const noexcept;
            std::uint32_t internReadonlySlot(ComptimeReadonlySlot Slot);
            const ComptimeReadonlySlot& getReadonlySlot(std::uint32_t SlotId) const noexcept;
            std::uint32_t allocateAttrRecordSlot(ComptimeValue RecordVal);
            const ComptimeValue& getAttrRecordSlot(std::uint32_t SlotId) const noexcept;

        private:
            std::deque<ComptimeValue> Values;
            std::unordered_map<std::size_t, std::vector<hir::ConstValId>> CanonicalValueBuckets; // 规范值哈希桶去重表
            std::deque<std::vector<std::uint8_t>> ReadonlyBlobs;
            std::unordered_map<std::string_view, std::uint32_t> ReadonlyBlobDedup;
            std::deque<ComptimeReadonlySlot> ReadonlySlots;
            std::deque<ComptimeValue> AttrRecordSlots;
    };

    enum class MaterializeTargetKind : std::uint8_t
    {
        ReadonlyShared,
        OwnedTargetSlot,
    };

    class ValueMaterializer final
    {
        public:
            explicit ValueMaterializer(SemaSession& Session);

            bool checkTypeAdmissible(hir::TypeId StaticType, MaterializeTargetKind TargetKind, core::SourceId Source, core::SourceRange Span) const;
            ExpansionResult<hir::ConstValId> materializeToRuntimeConst(const ComptimeValue& Value, hir::TypeId StaticType, MaterializeTargetKind TargetKind, const ComptimeAllocTable& Ledger, core::SourceId Source, core::SourceRange Span);

        private:
            SemaSession& Session;
    };

    struct EvalBudgetFrame
    {
            std::uint64_t ExecutedSteps = 0;
            std::size_t CallDepthBase = 0;
    };

    struct PendingAssignmentDestination
    {
            ConstPtrVal Target;
            const hir::AssignmentPlan* Plan = nullptr;
    };

    using EvalDestination = std::variant<std::monostate, ConstPtrVal, PendingAssignmentDestination>;

    struct InitializedDestination
    {
            ConstPtrVal Address;
    };

    using EvalResult = std::variant<std::monostate, ComptimeValue, InitializedDestination>;

    struct ComptimeFrame
    {
            const hir::HirFuncBody* Function = nullptr;
            std::vector<std::uint32_t> LocalSlotAllocIds;
            std::vector<std::uint8_t> DropFlags;
            std::vector<std::uint8_t> CleanupObligations; // 按 LocalSlotId，与物理就绪位及机器 DropFlag 独立
            std::vector<std::size_t> DeferPrefixEnds; // 与当前帧的活跃词法块一一对应
            std::optional<ConstPtrVal> SretDestination;
            core::SourceId CallSource;
            core::SourceRange CallSpan;
    };

    enum class PersistentComptimeVarState : std::uint8_t
    {
        Uninitialized = 0,
        Initialized,
        MovedOut,
    };

    struct PersistentComptimeVarEntry
    {
            std::uint64_t OuterComptimeVarKey = 0;
            std::uint32_t AllocId = 0;
            hir::TypeId VarType;
            bool HasCleanupObligation = false;
            bool IsConst = false;
            PersistentComptimeVarState State = PersistentComptimeVarState::Uninitialized;
    };

    struct LexicalBlockComptimeScope
    {
            std::uint32_t BlockEpoch = 0;
            std::vector<PersistentComptimeVarEntry> VarsInDeclOrder;
    };

    class ComptimeEvaluator final
    {
        public:
            ComptimeEvaluator(SemaSession& Session, const SemaServices& Services);

            // 待展开的输入以 ExpansionResult 的等待分支上交，不能生成临时常量。
            // 表达式与展开块入口均接收已完成 FlowAnalyzer 校验与回填的合成 HirFuncBody*（携带 LocalSlots、CleanupScopes 与 DropFlagCount），确保槽位、DropFlag 与清理作用域完备；
            // invokeFunction 仅接收已通过实际调用资格检查的函数体。
            ExpansionResult<EvalResult> evaluateExpr(const hir::HirFuncBody* OwningBody, const hir::HirExpr* Expr, EvalDestination Destination);
            ExpansionResult<EvalResult> invokeFunction(const hir::HirFuncBody* Body, std::span<const ComptimeValue> Args, core::SourceId CallSource, core::SourceRange CallSpan, std::optional<ConstPtrVal> Destination);
            ExpansionResult<hir::ConstValId> evaluateAndMaterialize(const hir::HirFuncBody* OwningBody, const hir::HirExpr* Expr, hir::TypeId ExpectedType, MaterializeTargetKind TargetKind, core::SourceId Source, core::SourceRange Span);
            bool executeExpansionComptimeBlock(const hir::HirFuncBody* OwningBody, const hir::HirBlockStmt* Block, core::SourceId Source, core::SourceRange Span);

            // 供 DeclExpander 与 TypeChecker 在声明级/语句级 comptime for 与递归 @decorator 展开中共享 ComptimeMaxSteps 步数预算。
            void beginExpansionBudgetScope() noexcept;
            void endExpansionBudgetScope() noexcept;
            std::optional<core::Diagnostic> consumeExpansionStep(core::SourceId Source, core::SourceRange Span);

            // 管理含局部持久编译期绑定的词法块的堆泄漏检查纪元与跨语句持久槽栈（存活至整块展开结束并按声明逆序析构）。
            std::uint32_t beginLexicalBlockHeapScope() noexcept;
            std::uint32_t registerPersistentComptimeVar(std::uint64_t OuterComptimeVarKey, hir::TypeId VarType, bool IsConst, core::SourceId Source, core::SourceRange Span);
            PersistentComptimeVarEntry persistentBinding(std::uint64_t OuterComptimeVarKey) const;
            std::expected<ComptimeValue, core::Diagnostic> readPersistentComptimeVarSnapshot(std::uint64_t OuterComptimeVarKey, core::SourceId Source, core::SourceRange Span) const;
            std::optional<core::Diagnostic> commitPersistentWrite(std::uint64_t OuterComptimeVarKey, const InitializedDestination& Written, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> endLexicalBlockHeapScopeAndVerify(std::uint32_t BlockEpoch);

            const ComptimeAllocTable& allocTable() const noexcept;
            const SandboxFileReader& fileReader() const noexcept; // 委托返回 Session.sandboxFileReader()

        private:
            std::optional<core::Diagnostic> stepAndCheckBudget(core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> executeStmt(ComptimeFrame& Frame, const hir::HirStmt* Stmt);
            std::optional<core::Diagnostic> unwindScopes(ComptimeFrame& Frame, hir::CleanupScopeId FromScope, hir::CleanupScopeId StopBeforeScope);

            SemaSession& Session;
            const SemaServices& Services;
            ComptimeAllocTable Ledger;
            ValueMaterializer Materializer;
            std::vector<EvalBudgetFrame> BudgetStack; // 每次独立顶层求值压栈，支持重入求值互不干扰
            std::vector<LexicalBlockComptimeScope> LexicalBlockScopes;
            std::unordered_map<std::uint64_t, std::uint32_t> PersistentComptimeVarAllocIds;
            std::deque<ComptimeFrame> CallStack;
    };
} // namespace ink::sema
```
