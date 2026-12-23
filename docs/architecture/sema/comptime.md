# `ink::sema::comptime` 编译期解释器、指针出处模型与跨期物化

- **源码路径**：`src/include/ink/sema/comptime/`（`comptime_value.h`、`comptime_alloc_table.h`、`comptime_evaluator.h`、`value_materializer.h`、`sandbox_file_reader.h`）、`src/lib/sema/comptime/`
- **关联规范**：[`basic-global-init`](../../semantic/01-basic-concepts.md#basic-global-init)、[`arith-comptime-vs-fold`](../../semantic/02-types-and-conversions.md#arith-comptime-vs-fold)、[`arith-float`](../../semantic/02-types-and-conversions.md#arith-float)、[`mem-union-pod`](../../semantic/03-memory-and-ownership.md#mem-union-pod)、[`escape-lifetime`](../../semantic/03-memory-and-ownership.md#escape-lifetime)、[`ct-only-types`](../../semantic/08-comptime-and-metaprog.md#ct-only-types)、[`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize)、[`ct-slot-addressing`](../../semantic/08-comptime-and-metaprog.md#ct-slot-addressing)、[`ct-limits-io`](../../semantic/08-comptime-and-metaprog.md#ct-limits-io)

---

### arch-sema-comptime

**基于单层 HIR 的编译期解释器、分配账本与带寿命代数指针模型** `[DONE]`

`ComptimeEvaluator` 直接在单层定型的 [`hir::HirFuncBody`](../hir/nodes.md#arch-hir-containers) 与 [`hir::HirExpr`](../hir/nodes.md#arch-hir-exprs) 上解释求值。普通函数、泛型实例、`comptime func`、`@decorator`、属性求值与全局变量静态初始化器共用同一解释引擎，在精确执行路径上拦截全部编译期禁止操作与内存违约。资源上限配置统一从 [`SemaConfigLimits`](session.md#arch-sema-config) 读取。

## 核心数据结构与不变量

1. **分配账本（`ComptimeAllocTable`）**
   - 账本借用会话的只读 `TypeTable` 和 `LayoutTable`。`Types.target()` 提供 `pointerWidth()` 和 `byteOrder()`，按[目标布局判据](types.md#arch-sema-layout-ffi)取元素步幅、对齐和字段偏移。调用方在分配前完成所需布局查询，禁止把布局暂缺当作纯编译期存储。局部、堆、只读槽的定位和标量编解码使用同一组输入。
   - 为每个局部槽（`ComptimeLocal`）和堆块（`ComptimeHeap`，种类见 `ComptimeAllocKind`）分配唯一 `AllocId`，块表采用 `std::deque<ComptimeAllocBlock>`。同一逻辑对象的子对象只读性、`UnderStage1Construction` 与 `InterfaceViewGeneration` 沿内联路径记录到相应 `ComptimeValue` 节点，分别处理嵌套的 `class` 和 `Outer.__deinit__()` 中 `const` 字段的寿命。
   - **双计数器堆预算与目标 `isize.MAX` 边界**：有目标 ABI 布局的元素（以及非空动态拼接生成的 `DynamicString` 与堆擦除 `ClosureEnv` 堆缓冲）按 `Capacity * size(ElementType)` 计入 `LiveHeapBytes`，纯编译期元素按 `Capacity` 计入 `LiveHeapSlots`；每次分配（`allocBuffer`、`allocArray`、`new`、`DynamicString` 拼接等）前独立校验总字节数不超过目标 `isize.MAX` 且不超过 `MaxHeapBytes` / `MaxHeapSlots`（超限报 [`INK-S0922`](diagnostics.md#编译期求值反射与封口-ink-s0900) / [`INK-S0923`](diagnostics.md#编译期求值反射与封口-ink-s0900)）；空串拼接 `"" + ""` 零分配直接返回静态空串，不计入 `LiveHeapBytes`；`freeBuffer` / `freeArray` 在 `len == 0` 时按规范空操作放行，非空时与 `delete` 按 `ComptimeAllocKind` 精确核对完整 `[0, Capacity)` 基址范围（拒绝子切片/偏移指针，且 `freeBuffer` 额外校验缓冲区内无残留已初始化的 `!HasTrivialDrop` 元素）并扣除全部用量（混用、非基址、残留活跃非平凡元素或重复释放均报 [`INK-S0914`](diagnostics.md#编译期求值反射与封口-ink-s0900)）；绝不调用用户 [`#[globalAllocator]`](../../semantic/03-memory-and-ownership.md#mem-new-delete)。
   - **封存字符串**。按 [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize)遍历要封存的结果图，包括聚合活跃项和捕获。先按原 `DynamicString` 分配身份登记，再处理其中的视图，不能依赖成员遍历次序。封存的串值改用 `ReadonlyBlobs`，后续 `bytes()` 从该表形成 `StaticReadonlyBytes`。只为取内容调用驻留接口不修改活的原串。
     - 对封存原串时仍有效的旧借用，以原分配为键登记独立的 `RetainedStringBytes` 只读槽，保存整段 `u8` 字节、范围、别名关系与借用寿命，不与等内容的其他动态分配或静态字节表合并。会话内以原 `AllocId` 索引转交记录，帧或外层持有的旧别名也经它校验和比较。原宿主到期则失效，不能借封存复活。只把随常量拥有者持续有效的来源写入[常量图](../inkmeta/schema.md#arch-inkmeta-values)。
     - 待完整图处理成功，才把已转交的动态块从堆账本扣除一次。仍由活动对象持有的动态分配按原寿命和预算处理。核对同一内容的两次动态拼接、聚合内封存前的借用、只物化封存后的视图，以及交换字段顺序和跨包读回后的来源判定。
   - **槽位初始化与 `union` 活跃态**。`InitBitmap` 按位跟踪顶层槽位是否就绪。`ObjectSlots` 内的 `ComptimeValue::Elements` 用 `ComptimeValueKind::Uninitialized` 标识尚未构造或已结束寿命的子对象。每个联合体实例以 `ComptimeValue::ActiveUnionFieldIndex` 实现 [`mem-union-pod`](../../semantic/03-memory-and-ownership.md#mem-union-pod)。
     - 字段投影核对活跃索引，非活跃访问报 [`INK-S0912`](diagnostics.md#编译期求值反射与封口-ink-s0900)。赋值定位时保存下述 `BorrowChain`，写回前复核代数与索引，再执行字段类型的更新计划。更新本身不改字段的代数或活跃索引。
     - [`HirPlacementNewExpr::IsDirectUnionFieldAddr`](../hir/nodes.md#arch-hir-exprs) 只免除定位时最后一级字段的活跃检查。经指针中转的 `new[p]` 仍按下述代数链定位。开始原地构造时检查原活跃对象能否被覆盖，结束其寿命并清除索引，构造完成后登记新索引。
     - 执行[整值更新计划](types.md#arch-sema-nominal-hierarchy)时，先保存来源值和索引，再校验旧活跃字段的覆盖条件。`BuiltinCopy` 复制索引与对应字段值，`BuiltinMove` 将两者转交目标并清空源索引。
   - **精确内存违约拦截**：读取/搬移/更新未初始化槽报 [`INK-S0910`](diagnostics.md#编译期求值反射与封口-ink-s0900)；对未初始化槽显式/自动析构或重复析构报 [`INK-S0911`](diagnostics.md#编译期求值反射与封口-ink-s0900)；`new[ptr]` 目标类型不符、原地构造或联合体整值写入违反覆盖条件报 [`INK-S0913`](diagnostics.md#编译期求值反射与封口-ink-s0900)；重复释放或释放非完整/非配对缓冲区报 [`INK-S0914`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
   - **[手动移出](../../semantic/03-memory-and-ownership.md#mem-raii-move)**。解释 [`HirMovePlaceExpr`](../hir/nodes.md#arch-hir-exprs) 时只定位一次 `PlaceExpr`。用 `ConstPtrVal` 复核[实际来源](#arch-sema-callable)、路径、借用代数、可写权限与就绪状态，按 [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) 核对槽的实际类型。全部通过后将值交给结果槽，按 `SlotEndKind::MovePlace` 调用 `markSlotDeinited`，只清空命中的对象。取出联合体活跃字段时清除宿主的活跃索引。清理责任另见[逻辑清理](#arch-sema-materialize)。
   - **[集合缓冲搬出](../../semantic/03-memory-and-ownership.md#mem-buffer-take)**。按实参顺序取得 `TakeBufferElement` 的缓冲和下标，以实际 `AllocId` 核对 `RawBuffer`、根路径、起点、容量及分配元素类型与 `IntrinsicTargetType`。字节缓冲与逻辑槽分别按[同一地址模型](../../semantic/08-comptime-and-metaprog.md#ct-slot-addressing)定位，要求可写且槽内完整对象匹配，类还须核对实际类型。完整缓冲或精确类型核对失败报 [`INK-S0935`](diagnostics.md#编译期求值反射与封口-ink-s0900)，越界、未初始化与借用失效沿用各自检查。通过后把元素移交结果槽，以同一 `SlotEndKind::MovePlace` 结束原槽寿命，保留其他槽及整块额度。失败前不搬出，后续按实际就绪位清理已转交和剩余元素。
     - 用含 `type` 字段的非终类执行 `List` 追加、借用、移除和扩容，核对连续槽和析构次数。另测空缓冲、二次取出、子切片、基类投影及部分搬出后失败。
   - [运行期原始字节存储](../../semantic/03-memory-and-ownership.md#mem-new-delete)的覆盖路径不给解释器引入换型权限。`new[p]` 按账本的实际槽类型验证，`delete` 从原单对象分配取具体类型，核对完整对象和派生到基类的合法回收路径。实参与槽位操作的检查仍按原地构造的时点执行。
   - **只读状态**。分别记录拥有绑定与各内联子对象施加的只读限制。按 [`init-syntax-scope`](../../semantic/04-calls-and-lifecycle.md#init-syntax-scope) 在结果交付时启用拥有绑定的限制。初始化字段的首次写入按 [`init-definite`](../../semantic/04-calls-and-lifecycle.md#init-definite) 检查，完成后该 `const` 字段自身的限制立即生效。`__init__` 不重开字段初始化权限。按 [`drop-raii-aggregate`](../../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate) 在各对象开始自动析构时逐层解除对应限制，外层析构期间仍检查字段自身的限制。通过别名写入时核对实际路径上生效的限制。对 `#[mutable]` 字段保留 [`place-const-value` 的编译期专门检查](../../semantic/03-memory-and-ownership.md#place-const-value)，包括尚未写入的可写借用、取址与方法调用。违约报 [`INK-S0915`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
   - **持久槽权限**。以实际 `AllocId` 找回[原槽](#arch-sema-persistent-slots)和声明时的 `ExpansionBoundary`。建立独立求值帧时依据 [检查帧](check.md#arch-sema-typecheck) 的当前边界和原槽登记，初始化 `WritableOriginalSlots`，被调帧从调用点继承，进入受限区域时按 [`ct-var-scope`](../../semantic/08-comptime-and-metaprog.md#ct-var-scope) 收窄，离开时恢复。通过既有指针、引用或切片操作时，`checkOriginalSlotAccess` 在建立可写借用、写入、移出、交换两端及结束或重建寿命前，按实际分配和内联路径复核。无权操作报 [`INK-S0915`](diagnostics.md#编译期求值反射与封口-ink-s0900)。沿指针访问独立分配时检查该分配的权限。
2. **带出处和寿命代数的指针（`ConstPtrVal`）**
   - 严禁将宿主 C++ 内存地址解释为 Ink 指针。每个 `ConstPtrVal` 携带 `{Origin, AllocOrBlobId, TargetSymbolDef, TargetInstance, ClosureEntry, TargetInterfaceType, InterfaceImplType, Position, BorrowChain, IsReadonly}`（其中 `TargetInterfaceType` 记录接口胖指针的静态目标接口 `I`，`InterfaceImplType` 记录建立视图时的具体实现类型，值类型视图固定使用 `InterfaceImplType`，类视图动态核对当前 `DynamicClassType`）：
     - `FunctionSym` 用 `TargetSymbolDef` 和可选的 `TargetInstance` 表示具名入口，或用 `ClosureEntry` 表示[闭包的单槽入口](types.md#闭包的单槽入口)，两种载荷互斥。判等、驻留、解释调用和重定位均保留所选入口的完整身份。
     - 只读槽按 `Origin` 分流。`ComptimeReadonlyCopy` 标识为物化 `comptime const` 建立的副本，`ReadonlySequence` 标识反射清单等独立的编译期只读序列。`RetainedStringBytes` 见上方封存步骤。三者用 `AllocOrBlobId` 引用 `ComptimeReadonlySlot`。取子视图、捕获、驻留和[跨包重建](../inkmeta/schema.md#arch-inkmeta-values)保留原来源、原槽身份和位置。不能按元素内容合并独立存储，也不能因切片绑定到常量就把底层序列改成物化副本。
     - `Position` 保存 `SubobjectPath`（字段、变体、元素下标链）。纯逻辑位置用 `SlotIndex` 和路径。沿路径进入[有布局范围](../../semantic/08-comptime-and-metaprog.md#ct-slot-addressing)时，按路径类型重建首个有布局节点及前缀，在宿主逻辑槽内用 `InnerByteOffset` 记录距此节点的偏移。整块有布局则直接使用 `ByteOffset`。比较键取来源、范围前缀及相对偏移，不能用内部字段路径替代范围前缀。同偏移的联合体字段做访问检查时仍按各自路径区分。
     - `ActiveByteSize` 从该范围的布局取得。整块时，局部或堆取有效字节数，`StaticGlobal` 和 `ComptimeReadonlyCopy` 取目标布局，`StaticReadonlyBytes` 取字节表长度，有布局的只读序列取长度乘步幅。`p.add(delta)` 检查[步进资格](../../semantic/02-types-and-conversions.md#type-builtin-compound)及闭区间 `[0, ActiveByteSize]`。零步进保留完整路径和 `BorrowChain`，非零步进按下项重定位。尾后位置只可参与允许的比较与反向步进，解引用或越界步进报 [`INK-S0905`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
     - **原始偏移**。有布局区域内按[步进规则](../../semantic/02-types-and-conversions.md#type-builtin-compound)先校验来源、仍有效的宿主路径和边界。结果可唯一定位到目标槽时，附对应路径及代数链。落在填充区、尾后或不能指定唯一目标时，只保留原分配、有布局区域的宿主路径与代数链及精确偏移，允许比较和继续步进。此状态由路径所指类型、起始位置和实际偏移核验，无须额外磁盘位。不能通过重算修复已失效的借用。取借用、读写或 `new[p]` 时必须按相应操作解析出合法目标，再检查类型、对齐、代数、联合体活跃态、就绪及覆盖条件。测试 `u8` 字段间隔一个填充区时分两次步进，允许经过填充区，在其中读取则失败。
     - 路径分量与 `BorrowChain` 对应序号均用 `std::uint64_t`。沿宿主类型逐级校验。数组下标须符合目标 `usize` 与实际元素范围，字段、变体和元组序号在核对相应表长及索引位宽后才可转换为表索引。尾后位置沿用位置表示，不解码成可访问元素。检查 `array[u8, 4294967297]` 的下标 `4294967296` 在 64 位目标上写出再恢复后仍与元素 0 不同。
     - **`BorrowChain` 与对象寿命**。`ComptimeAllocTable::NextGeneration` 分配单调递增的非零代数。`BorrowChain` 保存沿途各级 `{AllocId, SubobjectOrdinal, ExpectedGeneration}`。对象节点分别保存 `ObjectGeneration` 与 `InterfaceViewGeneration`，按 [`escape-lifetime`](../../semantic/03-memory-and-ownership.md#escape-lifetime) 维护。
       - `markSlotDeinited` 按 `SlotEndKind` 记录寿命结束原因，清除就绪位并刷新全部内联子对象的代数。目标自身的旧代数暂留至重建，用于验证[定位空槽](../../semantic/03-memory-and-ownership.md#escape-lifetime)。`&x`、`addrOf(x)` 的存储定位和 `new[p]` 校验分配、外层路径、代数与权限，定位只免除末级就绪检查，不读取旧值，联合体直接构造另查活跃字段。空槽取址还核对绑定的首次初始化及移出状态。
       - 重建开始时以结束原因和完整槽身份决定代数。仅 `SlotEndKind::MoveSlot` 中符合[绑定移出后直接借用恢复条件](../../semantic/03-memory-and-ownership.md#escape-lifetime)的完整槽沿用该代数。其他重建均发新代数。构造结果和新借用记录新链，旧地址及中转副本不能借更新后的就绪位取得访问权。
       - [接口视图](../../semantic/06-oop-and-interfaces.md#iface-polymorphism)绑定时记录 `ExpectedInterfaceViewGeneration`。对象寿命结束时刷新 `InterfaceViewGeneration`，即使原址重建也不复用旧代数。每次经视图访问时校验代数和当前类型对 `TargetInterfaceType` 的实现，类用当前动态类型，值类型用 `InterfaceImplType`。回退时仍实现的接口继续按当前层分派，失效访问报 [`INK-S0916`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
       - [析构回退](../../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate)前结束本级类视图资格。处理 `RollbackClassVptr` 时更新 `DynamicClassType`。按实际访问所用的静态类视图核对当前层及仍有效的基类，禁止经已结束的层级读取字段、转换或查表，违例报 [`INK-S0916`](diagnostics.md#编译期求值反射与封口-ink-s0900)。不据此刷新已独立借用的字段代数。用协变覆写和只在派生类新增的虚槽验证在分派前拦截旧派生指针，再核对基类分派及未到期的字段访问。
       - 联合体字段被覆盖时刷新该字段及其子对象的代数，包括原字段同型重建。堆释放或局部作用域退栈置 `IsFreed = true` 并递增根块代数使指向该块的全部指针失效。每次解引用、读取切片元素或访问接口视图前验证整条代数链，失配报悬垂借用 [`INK-S0916`](diagnostics.md#编译期求值反射与封口-ink-s0900)。寿命代数不参与地址判等，也不写入物化产物。
       - [`swap`](../../std/memory.md#槽位交换)先按路径判断是否同一槽。自交换不刷新代数。异槽按位交换载荷与活跃字段索引，两个目标各自保留根代数、接口视图代数及槽权限。刷新两侧被替换内联路径的对象与视图代数，包括同型同路径、标量区借用及两边同一活跃字段。外部指针载荷保留对被指对象的借用链，不刷新指向独立分配的代数。

#### 账本的物理存储

[目标预算](../../semantic/08-comptime-and-metaprog.md#ct-limits-io)只按上述计数器核验。`Capacity` 是目标容量，不据此预构造同等数量的解释器对象。

- 定宽数值、布尔、字符及原始字节缓冲的值区用 `ScalarBytes`，按目标字节序读写，保留浮点位模式。`readAt` 仅在操作数边界解码当前元素。对象、指针及需要隐藏信息的值用 `ObjectSlots` 按索引存放，只为实际构造中的、有值或仍需跟踪寿命的槽建立记录。空槽不从字节内容推断。
- 连续定宽标量区包括嵌套定长数组的标量叶子。沿维度和元素步幅核算偏移，按区域保存标量字节和就绪位，嵌入对象时由该对象引用区域。数组层级由类型还原，不为每个叶子创建 `ComptimeValue`。常量快照和只读序列用 `PackedElements` 持有只读标量区，与逐项的 `Elements` 互斥。反射、物化、常量驻留、类型键和[常量图](../inkmeta/schema.md#arch-inkmeta-values)编解码共用按类型逐项访问的逻辑视图，存储选择不改变值身份和线格式。
- 标量的寿命代数在首次需要记录借用时由 `allocateGeneration` 分配，按区域内槽索引（嵌套数组用含层级的路径）纳入 `BorrowedGenerations`。代数的保留和刷新严格按上文 `BorrowChain` 处理，包括 `new[p]` 定位及完整槽同型重建的例外。只要仍有这种定位义务，即使就绪位为假也保留记录。校验时记录缺失或代数不符均失败，不能在校验旧借用时补建。复杂对象使用节点本身的代数。
- 释放后立即归还值区、位图和借用元数据，只保留失效身份与诊断所需信息。验证 64 MiB 的 `u8` 缓冲时，连续值区占 64 MiB，位图占 8 MiB，从未借用的槽不分配代数项。另测少量借用后重建、释放和多轮重新分配，核对旧借用失效和宿主峰值。
- 将同量 `u8` 分别置于单层缓冲、嵌套定长数组及其快照，核对常驻对象数不随标量叶子数增长。批量构造和复制仍通过[执行预算](#arch-sema-eval-budget)入口。

### arch-sema-callable

**编译期调用与存储访问** `[DONE]`

按 [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) 对已解析的具体目标判定调用资格。直接调用、函数值、函数指针和动态分派在确定实际入口之后、请求本地 HIR 或读取依赖包求值体之前执行同一判定。导入函数报 [`INK-S0902`](diagnostics.md#编译期求值反射与封口-ink-s0900)，其他外部 ABI 函数报 [`INK-S0901`](diagnostics.md#编译期求值反射与封口-ink-s0900)，即使本包有定义也不取体。通过后才可向 `invokeFunction` 提交已验证的函数体。[发布求值体](emission.md#arch-sema-template-reachability)时只查询资格，不产生调用诊断。未执行路径、仅对符号取址均不触发调用检查。

实际目标的 `SemDeclHeader` 带 `IsAsync`、`IsGenerator` 中任一标记，或方法 `DefId` 命中 [`AsyncGeneratorNext`](session.md#arch-sema-task-items) 时，在进入工厂或适配器前报 [`INK-S0901`](diagnostics.md#编译期求值反射与封口-ink-s0900)，无须加载 `CoroutinePlan`。普通函数即使返回协程句柄也只按[实际路径](../../semantic/08-comptime-and-metaprog.md#ct-materialize)拦截建帧和驱动。先遇到[运行库适配器](../runtime/README.md#arch-runtime-task)的原生导入时沿用上述导入诊断。词法权限由[等待检查](check.md#arch-sema-async)与[生成器检查](check.md#arch-sema-generators)判定。

**实际执行路径上的诊断**

   - 执行 `addr()`、`ptrAddr`、`ptrData`、`byteOffset`、`alignUp`、`fromAddr`、`ptrCast`、`constCast` 以及[并发模块私有原语](session.md#arch-sema-core-items) → 报硬错误 [`INK-S0901`](diagnostics.md#编译期求值反射与封口-ink-s0900)；
   - 按 [`basic-global-init`](../../semantic/01-basic-concepts.md#basic-global-init) 与 [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) 区分取址与访问。访问在界静态存储时，读取、解引用或手动移出 `#[linkImport]` 符号报 [`INK-S0902`](diagnostics.md#编译期求值反射与封口-ink-s0900)。对 Ink 定义的 `StaticGlobal` 及其内联子对象，`MovePlace` 报 [`INK-S0928`](diagnostics.md#编译期求值反射与封口-ink-s0900)，普通读取（含经引用或裸指针读取）报 [`INK-S0917`](diagnostics.md#编译期求值反射与封口-ink-s0900)。单独对符号取址不触发读取诊断。
   - 在 Stage 1 构造期间对正在构造的对象节点置 `UnderStage1Construction = true`，拦截经别名指针提前读写尚未完成构造的字段或外泄未构造完成对象（[`init-complete`](../../semantic/04-calls-and-lifecycle.md#init-complete)，报 [`INK-S0910`](diagnostics.md#编译期求值反射与封口-ink-s0900) / [`INK-S0915`](diagnostics.md#编译期求值反射与封口-ink-s0900)）。
   - 写入运行期静态存储（全局变量 / 非 `comptime` 静态字段，不含当前初值目标槽构造） → 报 [`INK-S0903`](diagnostics.md#编译期求值反射与封口-ink-s0900)；
   - 先按 [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) 和 [`ct-slot-addressing`](../../semantic/08-comptime-and-metaprog.md#ct-slot-addressing) 检查比较，禁止的组合报 [`INK-S0904`](diagnostics.md#编译期求值反射与封口-ink-s0900)。`ReadonlySequence` 按底层序列及位置比较，不套用 `ComptimeReadonlyCopy` 的非空判等限制。回归覆盖非空 `typeInfo(S).fields.asPtr()` 与自身判等为真、物化副本指针与自身判等报错、两者各自与 `nullptr` 判等为假。空指针或尾后位置解引用及越界步进报 [`INK-S0905`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
   - 对[单槽函数指针调用](../../semantic/04-calls-and-lifecycle.md#closure-fn-value)，在 `OrderedEvalArgs` 求值和绑定完成后检查先前保存的入口，再对非空入口判定调用资格。入口为空或对空 `func_ptr` 执行 `FuncPtrToFuncValue` 均报 [`INK-S0929`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
   - 整型除零/取余零、数组/切片/`getUnchecked` 单下标越界、倒置切片范围 `start > end`、`fromRawParts` 空指针非零长度、非空 `fromRawParts` 元素类型/对齐/出处/容量溢出或未初始化元素槽、`checkCast` 失败 → 分别报硬错误 [`INK-S0906`](diagnostics.md#编译期求值反射与封口-ink-s0900)、[`INK-S0907`](diagnostics.md#编译期求值反射与封口-ink-s0900)、[`INK-S0933`](diagnostics.md#编译期求值反射与封口-ink-s0900)、[`INK-S0908`](diagnostics.md#编译期求值反射与封口-ink-s0900)、[`INK-S0919`](diagnostics.md#编译期求值反射与封口-ink-s0900)（未初始化元素报 [`INK-S0910`](diagnostics.md#编译期求值反射与封口-ink-s0900)）、[`INK-S0909`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
   - `invokeFunction`、`evaluateExpr` 与 `executeExpansionComptimeBlock` 进入每个 `HirFuncBody` 时均按[独立词法环境](diagnostics.md#arch-sema-lint-allow)压入隔离式 [`LintSnapshotGuard`](diagnostics.md#arch-sema-lint-allow)`(Session.lintScopes(), Body->InheritedAllowLintMask)`。`compileWarning(msg)` 经 `emitWarning` 按[候选副作用归属](diagnostics.md#arch-sema-candidate-effects)处理 [`INK-S9015`](diagnostics.md#语义告警与-lint-表-ink-s9000)，`compileError(msg)` 发射硬错误 [`INK-S0970`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
   - [定型整数移位](../../semantic/02-types-and-conversions.md#arith-int-shift)在当前帧取右操作数的原位宽值，先依其符号性检测负值，命中报 [`INK-S0715`](diagnostics.md#表达式转换调用与控制流-ink-s0700)。再与左操作数的目标位宽比较，达到或超过时直接构造填充值，只把范围内的移位量传给移位操作。复合赋值沿用已定位的目标和已求得的操作数。用形参传入负数，分别核对执行移位与跳过移位两条路径，不将帧内实参反推为类型检查时已知的值。
   - 编译期浮点运算固定用 `llvm::APFloat` 执行，不依赖宿主浮点或 `#pragma STDC FP_CONTRACT OFF`。[`bitCast`](../../semantic/02-types-and-conversions.md#conv-bitcast) 直接读写整型位模式和 `Float32Bits` / `Float64Bits`，不经过[物化器](#arch-sema-materialize)。
   - 若解释器遇到非法 `AllocId`、损坏 `ConstPtrVal` 或 HIR 操作数类型失配，立即触发 ICE [`INK-S9904`](diagnostics.md#ice-诊断码表)。

#### arch-sema-eval-destination

**求值目的地与调用帧**

1. `evaluateExpr` 的 `Destination` 按 [HIR 逻辑目的地](../hir/nodes.md#arch-hir-exprs)传入。已选位置用 `ConstPtrVal` 表示分配、元素及内联路径，保留借用链和访问权限。须[动态选址](../hir/nodes.md#arch-hir-assign-result)时，`PendingAssignmentDestination` 保留已定位的目标和当前帧内的赋值计划，直到命中分支首次需要地址时才取标志并解析一次。条件值仅向命中分支转发，`HirStmtExpr` 传给结果表达式，聚合构造逐项派生子地址。[动态数组初始化](../hir/nodes.md#arch-hir-element-init)以本轮元素为目的地。
2. `invokeFunction` 的返回槽参数只接收已解析的可选目的地，将地址写入新帧 `SretDestination`。`SretTarget` 是这一路径的别名，访问时取完整地址，不能只查 `LocalSlotAllocIds`。需要落位而调用方未给出地址时，先在调用方建立带清理责任的结果槽。返回操作按 [`TransferKind`](../hir/nodes.md#arch-hir-stmts) 向该位置取得结果。被调帧不拥有该位置。
3. 成功结果 `EvalResult` 的 `InitializedDestination` 分支交回已完成的地址，调用方只接管责任，不再写回、重建或二次清理。独立值用 `ComptimeValue`，无值用 `std::monostate`。失败或暂挂沿 `ExpansionResult` 上交，不提交未完成的目的地。用 [`SelfNode`](../../semantic/03-memory-and-ownership.md#mem-raii-move) 覆盖普通、条件和字段初始化，检查自指地址及退出清理。
4. `CallStack` 只在尾端压入和弹出帧。嵌套调用与退出清理期间可保留仍存活的帧引用，不能保存跨压栈的迭代器或使用已弹出的引用。预算栈与词法块栈在重入后按下标重新访问。

**实参交接**。按[实参绑定](../../semantic/04-calls-and-lifecycle.md#call-arg-syntax)遍历已定型的求值序列，含按值接收者。每项用 `PreparedArgument` 记录目标形参槽及一种载荷。无需原址身份的直接值由形参接收，借用传完整 `ConstPtrVal`，拥有实参需落位时由调用方预留局部槽并作为 `Destination`，用 `InitializedDestination` 记录已构造的地址。合成构造器直接走字段目的地。[容器展开](../../semantic/05-expressions-and-flow.md#op-collection-literal)按绑定计划分别执行各项的移出、拷贝或借用。用引用键和拥有值组合的字典项验证只搬空被选定移出的槽。

所有实参就绪且允许进入实际入口后，`invokeFunction` 一次性接管直接值和拥有槽。把已落位实参的原 `AllocId` 登记到形参的 `LocalSlotAllocIds`，同步转移清理责任和退役责任，撤销调用方对应登记。借用不转交底层槽。此前的失败或暂挂由调用方撤销未交接记录，按所属尝试清理或回滚。用自指的 `SelfNode` 按值传参，验证入口地址、形参内自指和唯一一次清理。

**解释器中的值和调用帧**

   - 解释 [`HirConditionalExpr`](../hir/nodes.md#arch-hir-exprs) 时仅进入命中路径。地点形式保留选中的 `ConstPtrVal` 及其借用链，后续读写、绑定与取址复用该位置，访问权限取合流后的 `Category`，不修改底层分配的权限。值形式沿用调用方传入的结果槽。[直接借用来源](../../semantic/03-memory-and-ownership.md#escape-lifetime)的逐支静态检查须在生成该 HIR 前完成，解释器仅验证实际路径上的寿命，不能用本次未选中替代静态拒绝。
   - `slice` / `mut_slice` 保存 `{ConstPtrVal, SliceLen}`；静态 `string` 保存只读字节表句柄，字符串拼接在申请缓冲前按 [`op-builtin-eq-string`](../../semantic/05-expressions-and-flow.md#op-builtin-eq-string) 检查目标长度上限，超限走缓冲容量错误。非空动态拼接构造的 `string` 在 `ComptimeAllocTable` 中分配 `DynamicString` 堆缓冲以纳入 `LiveHeapBytes` 记账与悬垂视图校验。
   - [串与聚合运算](../../semantic/05-expressions-and-flow.md#op-builtin-eq-string)的左操作数先按地点保存 `ConstPtrVal` 或在临时宿主落位。求得右侧后复核左借用链并加载当前描述符，按实际参与比较的顺序读取元素。回归让右侧改写左串，核对拼接使用新内容。另在首项不等的聚合后项放置不可访问的借用，验证短路时不读取该项。
   - 对[保留到解释阶段的 `type` 比较](check.md#arch-sema-desugar)，在当前调用帧取两侧的 `MetaTypePayload`，按规范类型身份计算 `Eq` / `Ne`。不把本次形参值折叠回共享函数体。
   - [带声明身份的记录](reflect.md#arch-sema-reflect-comptime)用 `ComptimeValue::HiddenBoundMemberDef` 保存声明，用 `HiddenBoundOwnerType` 和 `HiddenBoundMemberInstance` 保存已确定的具体宿主和实例键。按值复制或移动、嵌套聚合复制、常量驻留和 `quote` 捕获时连同 `Elements` 一并传递。执行 `SynthesizedMemberwiseCopy` 时也复制隐藏绑定。[阶段视图](reflect.md#arch-sema-stage-views)和[属性挂载槽](expand.md#arch-sema-attr-pipeline)也沿用这一传递路径。驻留键须区分不同绑定、阶段视图和槽号，不能仅按公开字段合并。跨包还原见[常量图](../inkmeta/schema.md#arch-inkmeta-values)。
   - 双槽 Ink `func` 按 [`closure-fn-value`](../../semantic/04-calls-and-lifecycle.md#closure-fn-value) 判断内联或堆擦除（仅走堆擦除时分配 `ComptimeAllocKind::ClosureEnv` 并计入 `LiveHeapBytes`）。解释双槽函数调用时先以 `ConstPtrVal` 保存函数地点，等[实参交接](#arch-sema-eval-destination)前最后一次绑定完成后复核该地点，从当前值一次取得入口及环境，再检查实际入口资格。[协程入口](#arch-sema-callable)在此处被拒绝，不能先拷贝环境或执行接管桩。允许执行的同步调用保留环境借用链，环境失效时拒绝访问。单槽函数指针沿用自身的取值和判空顺序。用实参内从堆捕获改成内联、从内联改成无捕获和只改单槽指针三例核对。
   - 对 `ClassVirtualSlot`，调用 [`HierarchyBuilder::resolveClassVirtual(DynamicClassType, Slot)`](types.md#arch-sema-nominal-hierarchy) 取得方法体。接口调用直接使用有效表中的 `ImplMethod`。构造就绪写入与合成 `drop_in_place` 中的 [`HirStmtKind::RollbackClassVptr`](../hir/nodes.md#arch-hir-stmts) 实时更新 `DynamicClassType` 并按上述模型校验旧视图有效性。
   - **[拷贝基类的交接](../../semantic/04-calls-and-lifecycle.md#init-complete)**。在用户拷贝的内部构造完成后允许以当前基类身份调用。若其结果在最终槽中交给外层合成拷贝，把该槽的 `PendingOuterReady` 关联到最派生构造目标，在所有别名访问入口核验这段暂停期（违例报 [`INK-S0910`](diagnostics.md#编译期求值反射与封口-ink-s0900)），不执行析构、刷新代数或提前安装派生表。最派生目标就绪时一次解除全部关联，再依当前动态类型核验视图。移出独立结果不转移原槽借用。回归在基类钩子、后续字段的拷贝体、交付后各发起一次调用。
   - **赋值与返回**。解释器消费[流分析回填](flow.md#arch-sema-move-drop)的 [`AssignmentPlan` 与 `TransferKind`](../hir/nodes.md#arch-hir-stmts)。定位目标后按[求值目的地](#arch-sema-eval-destination)解释右侧。`InitBitmap` 表示物理槽就绪，与绑定标志分开。经旧指针手动恢复槽位不恢复绑定标志，绑定重建时另按 [`mem-new-delete`](../../semantic/03-memory-and-ownership.md#mem-new-delete) 核验覆盖前提。`Init` 对已直接构造的结果沿用其槽位代数，`Update` 以原址调用已解析方法、按序解释逐项计划或执行内置更新。类更新保留目标代数和 `DynamicClassType`。借用的源投影沿用完整右值的 `ConstPtrVal` 路径，临时槽按[临时对象的清理条件](../hir/nodes.md#临时对象的清理条件)处理。`DirectOrCopy` 执行计划指定的直接写入或拷贝，`ImplicitMove` 按 `SlotEndKind::MoveSlot` 结束源对象寿命并清除原槽标志。返回值取得后再执行清理，对清理中的每次实际访问检查借用链。
   - **[赋值协议寿命](../../semantic/03-memory-and-ownership.md#mem-raii-assign)**。进入协议时用 `ComptimeFrame::ProtectedAssignmentTargets` 记录完整目标及受保护基类的分配、路径和代数，嵌套调用逐层压栈。析构、搬空、覆盖构造及释放在改变账本前核对所有活动保护项。直接命中或结束其宿主从而使其失效均报 [`INK-S0826`](diagnostics.md#所有权构造与流分析-ink-s0800)，不能等返回时仅核对最终类型和就绪位。单独替换未受保护的字段仍走对应子对象的寿命规则。
   - **[解构赋值](../../semantic/03-memory-and-ownership.md#place-category)**。按降级后的顺序先保存全部非忽略目标的 `ConstPtrVal` 或 `__setitem__` 的接收者及下标实参，再求右侧并保存拥有快照及引用叶地点，最后从左到右执行原类别对应的写入计划。写入时复核借用链，不重新求取目标。直接进入最终槽时先保留已构造结果及清理责任，直到写入步骤才让绑定就绪。以元组交换、计数拷贝、引用叶及[自定义下标](../../semantic/05-expressions-and-flow.md#op-index-protocol)核对操作顺序。
   - **[匿名闭包整体更新](../../semantic/04-calls-and-lifecycle.md#closure-type-anon)**。先取得新环境的全部捕获，再按清理计划逆序销毁旧捕获，更新捕获槽代数。引用载荷保留所指对象的借用链，不能通过给旧捕获地点赋值去改写该对象。核对同一闭包表达式的两份引用捕获、自赋值及不可拷贝捕获的右值转交。
   - **移动赋值调用**。以源 `ConstPtrVal` 的分配和内联路径跟踪本次调用派生的借用。记录写向外部存储的相关位置，在正常返回时复核仍存活的外部写入及两侧槽位的就绪状态。实际违反[方法体契约](flow.md#arch-sema-move-drop)报 [`INK-S0825`](diagnostics.md#所有权构造与流分析-ink-s0800)，丢弃本次调用的检查记录。
   - `HirComptimeTypeQueryExpr` 的 `IsMoveAssignable` 携带冻结的两个模块身份 进入[协议查询](query.md#4-协议能力查询缓存protocolquerycache)，不构造操作数或执行方法体。

### arch-sema-file-reads

**沙箱只读文件 I/O 与增量依赖（`SandboxFileReader`）** `[DONE]`

   - `SandboxFileReader` 由 [`SemaSession`](session.md#arch-sema-session) 持有，供求值、[依赖发布和复验](../inkmeta/schema.md#arch-inkmeta-reuse)共用。`BaseModule` 和 `CallSource` 确定[来源文件与包](../../semantic/08-comptime-and-metaprog.md#ct-limits-io)。无源码依赖经 `PackageResourceRoots` 映射原包根，缺失报 [`INK-S0932`](diagnostics.md#编译期求值反射与封口-ink-s0900)。`ConsumingModule` 用于归集读取依赖，执行包取本轮求值会话 `CurrentPackageName`，不从被调定义、工作目录或导入别名推断。
   - 在打开文件或使用此前读得的内容前，从 [`PackageFileAccess`](session.md#arch-sema-session) 取得来源和执行双方的[有效许可](../toolchain/workspace/manifest.md#arch-workspace-comptime-access)，缺项按未授权处理。依 [`ct-limits-io`](../../semantic/08-comptime-and-metaprog.md#ct-limits-io) 对原路径检查绝对路径资格，按已解析目标检查包外资格，违反时分别报 [`INK-S0930`](diagnostics.md#编译期求值反射与封口-ink-s0900)、[`INK-S0931`](diagnostics.md#编译期求值反射与封口-ink-s0900)。目标缺失时解析已有前缀（含符号链接），将规范化后的余段附到其后写入 `ResolvedCanonicalPath`。复验按原调用路径重新解析，不能直接打开旧的最终路径。
   - `ExternalFileDepEntry` 记录双方规范包名与当时的有效许可。按[外部依赖映射](../inkmeta/schema.md#arch-inkmeta-dep-mapping)从清单和读取记录恢复原输入，复验先核对当前授权。分别测试绝对路径、相对越界、两条件并存，调换来源与执行双方的开关，对模板、`quote` 和撤销许可后的缓存命中复测。
   - 读取长度在窄化到目标整数、分配内容缓冲或创建只读字节表前按 [`ct-limits-io`](../../semantic/08-comptime-and-metaprog.md#ct-limits-io) 核验。超长与其他可恢复失败一样写入读取依赖。回归覆盖 32 位目标读取 2 GiB 沙箱内文件后缩短为有效文本，复验应发现两个入口均由无值变为有值。
   - 资源字节来自当前沙箱实际文件，与[编辑器源码覆盖层](../toolchain/ide/analysis.md#arch-ide-snapshot-inputs)分开。相同路径既是源码又被 `readFileBytes` 读取时，分别改变未保存文本和磁盘文件，检查前者只改变源码输入，保存后按新读取结果复验资源。
   - 两个读取入口在任何可恢复失败前即确定 `FileReadKind`。实际尝试的每次读取都以 `ExternalFileDepEntry` 追加到消费模块的 `DepsByModule`。通过 `Session.queryEngine().recordFileRead` 把模块与追加序号登记到当前查询的[输入集](query.md#arch-sema-query-dependencies)，不能只按路径去重。未读到字节与成功读到空文件须可区分。复验沿用[原读取模式](../inkmeta/schema.md#arch-inkmeta-dep-mapping)。回归覆盖同一路径从缺失变成仅含字节 `FF` 的文件，文本仍无值，原始字节读取成功。

---

### arch-sema-materialize

**跨期物化器（`ValueMaterializer`）与求值收尾三步序** `[DONE]`

#### arch-sema-eval-budget

**执行步数与展开链** `[DONE]`

以 [`ct-limits-io`](../../semantic/08-comptime-and-metaprog.md#ct-limits-io) 的逻辑事件计步。每次独立[顶层求值](../../semantic/08-comptime-and-metaprog.md#ct-materialize)在 `BudgetStack` 压入 `EvalBudgetFrame{ExecutedSteps = 0, CallDepthBase = CallStack.size()}`，记录 `EvaluationMark`，退出时弹栈。普通被调函数沿用该帧。重入 `declShape(B)` 等触发的独立顶层求值不能重置外层帧。由 `DeclExpander` 或 `TypeChecker` 发起最外层展开事件时建立展开链计数，包含其内部的循环、递归装饰器和实际执行的求值。嵌套 `comptime(...)` 不重置此计数。

| 入口 | 扣费时点及归属 |
| --- | --- |
| `stepAndCheckBudget` | 解释前识别本次操作对应的逻辑事件，对当前求值帧及活动展开链各扣一次。普通调用同时检查调用深度。若同一操作被拆成多个 HIR 节点，只在实现该语义操作的入口计步。合成跳转、地址中转等辅助节点不另计 |
| 批量执行 | 以语义元素下标记录进度。已发出逐项求值或清理事件的项不再收取等价批量费用。可整批预扣无副作用、无提前退出且能确定长度的连续项，剩余额度不足时只执行可完成的前缀，在下一项定位错误。其他情形逐项或按可确定前缀推进 |
| `consumeExpansionStep` | 展开器在每个展开事件之前扣活动链额度。对解释器另行计入的同一事件不重复扣费。最外层 `beginExpansionBudgetScope` 建立计数器，嵌套入口借用，最外层 `endExpansionBudgetScope` 释放 |

按[有效限制](session.md#arch-sema-config)在计数增长前检查剩余额度，恰好达到上限允许，超限在首次无法执行的操作或展开点报 [`INK-S0920`](diagnostics.md#编译期求值反射与封口-ink-s0900)。回归比较声明级与语句级循环、嵌套求值、暂挂和临界额度的结果。

[展开工作项](expand.md#arch-sema-expansion-recheck)以逻辑链为单位用 `saveBudget` 和 `restoreBudget` 交换 `EvalBudgetCheckpoint`，另随工作项保留对应游标与状态版本。进入可撤销段前记录活动求值帧和展开计数，暂挂时保存保留前缀及其恢复点，调度其他工作项前卸下原链。对 `Discard` 段恢复入口计数、批量游标和持久槽版本，`Retain` 段沿用完成点，`Commit` 仅转交一次。外层回滚同时撤销嵌套段在本链上的贡献。真实执行中已触发的硬错误不转化成等待。防止无进展重试按[展开复核](expand.md#arch-sema-expansion-recheck)和[请求取消](query.md#arch-sema-query-cancellation)处理，调度开销不得并入语义额度。

同一链已完成的逻辑事件用原结果，新的调用即使共享 HIR 也要计步。跨请求按[完整复验](../inkmeta/schema.md#arch-inkmeta-reuse)沿用结果，部分命中若会替代原本要实际执行的事件，须有足以按原顺序重放事件、调用深度、堆用量及首个超限位置的证据，否则重算。用同一重复数组的紧凑与逐项表示，在首项、中途和末项嵌套暂挂，核对冷算、恢复和复验时限额恰好足够及少一步的结果。

**逻辑清理**。解释器按 [HIR 清理登记](../hir/nodes.md#arch-hir-containers)和 [`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order) 执行实际经过的出口。`DeferPrefixEnds` 按[词法清理前缀](../hir/nodes.md#arch-hir-stmts)维护当前帧的块游标栈，退出每层块完成清理后弹出该层游标。每个拥有槽单独记录清理责任。初始化或绑定重建成功时激活，整槽 `MoveSlot` 或 `ImplicitMove` 取消相应责任。对 `MovePlace` 和 `ExplicitDeinit` 保留这份记录，不能从 `InitBitmap` 反推是否需要清理。即使动作已变为 `Inactive`，仍对负有责任的槽按 [`drop-rebuild`](../../semantic/04-calls-and-lifecycle.md#drop-rebuild) 核验恢复状态，并沿 `PartialMoveExclusions` 以外的内联路径检查子对象。联合体结束寿命前按 [`mem-union-pod`](../../semantic/03-memory-and-ownership.md#mem-union-pod) 检查遗留的活跃字段，不替持有者析构。未履行责任报 [`INK-S0911`](diagnostics.md#编译期求值反射与封口-ink-s0900)，无须执行机器析构代码的槽也参加检查。

按 [`ct-for`](../../semantic/08-comptime-and-metaprog.md#ct-for) 路径 B 的作用域读取清理登记，平铺体不在最后一轮主动释放右值源或所需借用宿主。普通块与平铺体各以 `defer`、提前返回和向外跳转核对临时宿主实际退役点。[迭代转换](../../semantic/05-expressions-and-flow.md#iter-for-in)的隐式拥有槽由当轮作用域退役。验证清理 `optional` 返回槽后仍能经当轮切片读取数组，跨轮保存的旧视图不能访问复用的宿主。

**局部退役**。清理与恢复检查结束后，当前帧依 `OwnsLocalAllocation` 对退出范围内的本地分配恰好执行一次 `releaseLocalSlot`。按分配种类核验后使根失效并归还值区，不扣堆预算。再次进入声明时分配新 `AllocId`。`markSlotDeinited` 只结束对象寿命，不退役存储。借用、返回目标和外层持久槽不归当前帧退役，已交接的拥有实参由接收帧退役。持久槽由所属词法块在清理核验后、泄漏检查前统一退役。回归覆盖循环重入、同槽复建和调用返回后的悬垂借用。

#### arch-sema-persistent-slots

**跨语句持久槽**

`beginLexicalBlockHeapScope` 以[所属词法块](../../semantic/08-comptime-and-metaprog.md#ct-var-scope)为单位建立纪元。`registerPersistentComptimeVar` 按声明顺序登记槽及声明时的展开边界，`OuterComptimeVarKey` 将各语句帧绑定至同一持久槽。非引用局部 `comptime var` 和 `comptime const` 都用此入口。先建立 `Uninitialized` 槽，再按[求值目的地](#arch-sema-eval-destination)将声明初值或首次合法写入落到原槽。没有初值时保留空槽。

- 每个合成求值体开始检查前，`FlowAnalyzer` 按键用 `persistentBinding` 读取本次展开的绑定状态，`Uninitialized`、`Initialized`、`MovedOut` 分别映射到 `Uninitialized`、`Initialized`、`MovedFrom`，同时传入可写性。求值帧的绑定标志取同一份入口状态。快照读取先检查绑定再核验实际槽位，不能从空槽生成常量。
- 初次写入成功后，经 `commitPersistentWrite` 将绑定置为 `Initialized`。`IsConst` 为真时同步冻结为只读，后续写入按[赋值流检查](flow.md#arch-sema-move-drop)拒绝。可变绑定的更新、绑定移出和重建按实际路径维护状态和[清理责任](#arch-sema-materialize)。[显式析构、手动移出与原址恢复](../../semantic/04-calls-and-lifecycle.md#drop-rebuild)只改变物理状态，不用 `InitBitmap` 覆盖绑定状态。
- [使用点快照](../../semantic/08-comptime-and-metaprog.md#ct-var-scope)按展开顺序形成。每次写入、移出、重建、清理及通过别名改变值时更新槽版本，取值时固定所需的值或只读存储，不保留指向可变原槽的运行期地址。[候选](query.md#arch-sema-candidate-results)从同一入口版本试探，按使用点暂存写入及结果，只有选中路径向外移交。已提交的写入不因复查再执行。候选淘汰不撤销[须交付的告警](diagnostics.md#arch-sema-candidate-effects)。对元组、命名实参和实际使用的默认值逐项核对读写顺序，再交换物理候选遍历顺序复测。
- 嵌套展开共享作用域内的当前记录。下一段合成体只继承前段成功执行后的状态，不取静态分支汇合值。暂挂或淘汰时回滚受影响的记录与账本，保留[展开等待关系](query.md#arch-sema-expansion-wait)。整块展开完成时，`endLexicalBlockHeapScopeAndVerify` 按声明逆序执行上述逻辑清理，再检查本纪元泄漏。单条语句级编译期块退出时不清理外层持久槽。

#### 独立求值收尾

独立求值按 [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) 收尾。


1. 在构造用于求值的 HIR 时，先保留内部表达式的 `PlaceCategory`，用[初始化检查](check.md#arch-sema-typecheck)选择取值计划。`comptime(expr)` 的外层右值和 `quote` 常量插槽不能替代这一步。解释计划得到 [`EvalResult`](#arch-sema-eval-destination)，保持结果及临时对象存活。已落位时编码器从实际地址读取，不再次请求拷贝或移动。
2. 若需跨越至运行期，调用 `ValueMaterializer::materializeToRuntimeConst(Value, StaticType, TargetKind, Ledger, Source, Span)`：
   - **类型准入检查**。按 [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) 以 `(TypeId, TargetKind)` 建立[资格查询](query.md#arch-sema-qualification)。共享与独立类别分别映射到 `ReadonlyShared` 和 `OwnedTargetSlot`，仅为需要递归检查的类型建边。运行期属性声明与实际物化复用同一检查。失败沿原因边报 [`INK-S0925`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
   - **实际值递归快照提取**：提取与 `ComptimeAllocTable` 完全脱钩的不可变常量值驻留进 `ConstValPool`（两类 `TargetKind` 共用浮点叶节点的[位模式处理](../../semantic/02-types-and-conversions.md#arith-float)，只转换快照中的 `Float32Bits` / `Float64Bits`，不回写求值帧；`string` 置只读标志；`RuntimeTypeInfoVal` 保留规范 `TargetType` 供后端重定位至对应只读 RTTI 元数据；单槽函数指针须为空或指向运行期无捕获静态入口；空切片 `SliceLen == 0` 统一规范化为 `{Null, 0}`；非空可变指针 `*T`/`*I` 与非空 `mut_slice[T]` 拒绝物化报 [`INK-S0926`](diagnostics.md#编译期求值反射与封口-ink-s0900)；非空只读指针 `*const T`/`*const I` 允许引用 `StaticGlobal`、`ComptimeReadonlyCopy`（须同步递归核验底层 `comptime const` 值本身满足 `ReadonlyShared` 物化准入，不可物化则报 [`INK-S0925`](diagnostics.md#编译期求值反射与封口-ink-s0900)/[`INK-S0926`](diagnostics.md#编译期求值反射与封口-ink-s0900)）或 `StaticReadonlyBytes` + 合法子偏移，不能把 `ReadonlySequence`、`RetainedStringBytes` 或 `AttrRecordSlot` 直接作为运行期地址；非空 `slice[T]` 按 [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) 检查来源、寿命和范围，静态符号基底读取[已核验的初始化类别](query.md#arch-sema-global-init)，保留原始出处和偏移而不读取元素，来源不合格报 [`INK-S0927`](diagnostics.md#编译期求值反射与封口-ink-s0900)；`union` 按 [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) 保存活跃字段快照，无活跃字段报 [`INK-S0934`](diagnostics.md#编译期求值反射与封口-ink-s0900)）。
3. **清理与可达性**。完成[逻辑清理](#arch-sema-eval-budget)及局部退役后，`verifyNoUnfreedHeapBlocks(EpochMark, PersistentRootAllocIds)` 从[持久绑定](#arch-sema-persistent-slots)中所有已初始化且实际仍存活的拥有槽取根，包括本次初始化完成的只读槽。沿活跃子对象、指针和切片等实际持有关系追踪仍有效的分配，以 `AllocId` 去重防环。跨语句保留者按最外层可达根更新 `OwnerEpoch`，额度保持累计。退出词法块时先移除已清理的根，再用尚存活的外层根复核。对本纪元的新分配和已保留块，若不再可达且仍未释放，报 [`INK-S0924`](diagnostics.md#编译期求值反射与封口-ink-s0900)，定位原 `AllocSpan`。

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
        RetainedStringBytes,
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
            std::uint32_t Float32Bits = 0; // IEEE-754 binary32 原始位模式
            std::uint64_t Float64Bits = 0; // IEEE-754 binary64 原始位模式
            std::string RawFloatLiteralText;
            std::uint64_t ObjectGeneration = 0;        // 节点级寿命代数，用于子对象析构/联合体切字段/堆释放借用失效判定
            std::uint64_t InterfaceViewGeneration = 0; // 节点级接口视图代数（支持顶层与嵌套行内 class 子对象）
            bool IsReadonly = false;                   // 节点级只读标记（精确支撑 const 字段与嵌套只读子对象）
            bool UnderStage1Construction = false;      // 节点级 Stage 1 构造中标记，拦截经别名提前读写未完成构造的子对象
            bool PendingOuterReady = false; // 基类在最派生结果槽中完成交接，外层尚未就绪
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
            std::shared_ptr<const std::vector<std::uint8_t>> PackedElements;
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

    enum class SlotEndKind : std::uint8_t
    {
        MoveSlot,
        ExplicitDrop,
        MovePlace,
        Other,
    };

    struct ComptimeAllocBlock
    {
            std::uint32_t AllocId = 0;
            std::uint32_t OwnerEpoch = 0; // 支持嵌套块把新分配堆块移交给外层持久槽时晋升归属纪元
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
            std::map<std::vector<std::uint64_t>, std::uint64_t> BorrowedGenerations;
            std::map<std::vector<std::uint64_t>, SlotEndKind> EndedSlots; // 仅保留仍有恢复或定位义务的路径
            std::unordered_map<std::uint64_t, ComptimeValue> ObjectSlots;
            core::SourceId AllocSource;
            core::SourceRange AllocSpan;
    };

    class ComptimeAllocTable final
    {
        public:
            ComptimeAllocTable(const hir::TypeTable& Types, const hir::LayoutTable& Layouts, std::uint64_t MaxHeapBytes, std::uint64_t MaxHeapSlots);

            std::uint64_t allocateGeneration() noexcept; // 全局单调递增非零代数（自 1 起永不回零）
            std::uint32_t markEvaluationEpoch() const noexcept;
            std::uint32_t allocateLocalSlot(hir::TypeId Type, bool IsReadonly, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> releaseLocalSlot(std::uint32_t AllocId, core::SourceId Source, core::SourceRange Span);
            std::expected<std::uint32_t, core::Diagnostic> allocateHeapBlock(ComptimeAllocKind AllocKind, hir::TypeId ElemType, std::uint64_t Count, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> freeHeapBlock(std::uint32_t AllocId, ComptimeAllocKind ExpectedKind, core::SourceId Source, core::SourceRange Span);

            // 传入 ConstValPool& 以支持统一读取 ComptimeReadonlyCopy / ReadonlySequence / RetainedStringBytes / StaticReadonlyBytes / AttrRecordSlot 指针；按值返回 ComptimeValue 以直接兼容原始字节表解码。
            std::expected<ComptimeValue, core::Diagnostic> readAt(const ConstPtrVal& Ptr, hir::TypeId ExpectedType, const class ConstValPool& Pool, core::SourceId Source, core::SourceRange Span) const;
            std::optional<core::Diagnostic> writeAt(const ConstPtrVal& Ptr, ComptimeValue Value, bool RequireUninitialized, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> markSlotDeinited(const ConstPtrVal& Ptr, SlotEndKind End, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> validateBorrowChain(const ConstPtrVal& Ptr, core::SourceId Source, core::SourceRange Span) const;

            std::optional<core::Diagnostic> verifyNoUnfreedHeapBlocks(std::uint32_t EpochMark, std::span<const std::uint32_t> PersistentRootAllocIds);

        private:
            const hir::TypeTable& Types;
            const hir::LayoutTable& Layouts;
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
            std::string SourcePackage;
            std::string ExecutingPackage;
            PackageFilePermission SourceAccess;
            PackageFilePermission ExecutionAccess;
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
            std::shared_ptr<const std::vector<std::uint8_t>> PackedElements;
    };

    // 按规范值身份去重（忽略 ObjectGeneration 与动态/静态字符串来源差异，按内容去重 ReadonlyBlobs），
    // 确保 MonomorphKey::operator== 直接比较 ConstValId 即可保证 Box["a" + "b"] 与 Box["ab"] 为同一类型。
    class ConstValPool final
    {
        public:
            ConstValPool() = default;

            // Allocs 用于取得动态字符串内容。SliceView 保留出处、偏移和寿命信息，不持久化局部借用。
            hir::ConstValId intern(ComptimeValue Value, const ComptimeAllocTable* Allocs = nullptr);
            const ComptimeValue& get(hir::ConstValId Id) const noexcept;
            std::uint32_t internReadonlyBytes(std::vector<std::uint8_t> Bytes);
            std::span<const std::uint8_t> getReadonlyBytes(std::uint32_t BlobId) const noexcept;
            std::uint32_t internReadonlySlot(ComptimeReadonlySlot Slot);
            std::uint32_t retainStringBytes(std::uint32_t OriginalAllocId, ComptimeReadonlySlot Slot);
            const ComptimeReadonlySlot& getReadonlySlot(std::uint32_t SlotId) const noexcept;
            std::uint32_t allocateAttrRecordSlot(ComptimeValue RecordVal);
            const ComptimeValue& getAttrRecordSlot(std::uint32_t SlotId) const noexcept;

        private:
            std::deque<ComptimeValue> Values;
            std::unordered_map<std::size_t, std::vector<hir::ConstValId>> CanonicalValueBuckets; // 规范值哈希桶去重表
            std::deque<std::vector<std::uint8_t>> ReadonlyBlobs;
            std::unordered_map<std::string_view, std::uint32_t> ReadonlyBlobDedup;
            std::deque<ComptimeReadonlySlot> ReadonlySlots;
            std::unordered_map<std::uint32_t, std::uint32_t> RetainedSlotByAlloc;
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

    struct EvalBudgetCheckpoint
    {
            std::vector<EvalBudgetFrame> Frames;
            std::uint64_t ExpansionSteps = 0;
            std::size_t ExpansionScopeDepth = 0;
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

    struct PreparedArgument
    {
            hir::LocalSlotId Parameter;
            std::variant<ComptimeValue, ConstPtrVal, InitializedDestination> Payload;
    };

    struct ComptimeFrame
    {
            const hir::HirFuncBody* Function = nullptr;
            std::vector<std::uint32_t> LocalSlotAllocIds;
            std::vector<bool> OwnsLocalAllocation;
            std::vector<std::uint32_t> WritableOriginalSlots; // 按 AllocId，受调用点和当前展开边界共同限制
            std::vector<ConstPtrVal> ProtectedAssignmentTargets; // 整体赋值目标及其基类身份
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
            std::uint64_t ExpansionBoundary = 0;
            bool HasCleanupObligation = false;
            bool IsConst = false;
            std::uint64_t ValueVersion = 0; // 当前展开尝试中的值版本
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
            ExpansionResult<EvalResult> invokeFunction(const hir::HirFuncBody* Body, std::vector<PreparedArgument>&& Args, core::SourceId CallSource, core::SourceRange CallSpan, std::optional<ConstPtrVal> Destination);
            ExpansionResult<hir::ConstValId> evaluateAndMaterialize(const hir::HirFuncBody* OwningBody, const hir::HirExpr* Expr, hir::TypeId ExpectedType, MaterializeTargetKind TargetKind, core::SourceId Source, core::SourceRange Span);
            bool executeExpansionComptimeBlock(const hir::HirFuncBody* OwningBody, const hir::HirBlockStmt* Block, core::SourceId Source, core::SourceRange Span);

            // 供 DeclExpander 与 TypeChecker 在声明级/语句级 comptime for 与递归 @decorator 展开中共享 ComptimeMaxSteps 步数预算。
            void beginExpansionBudgetScope() noexcept;
            void endExpansionBudgetScope() noexcept;
            std::optional<core::Diagnostic> consumeExpansionStep(core::SourceId Source, core::SourceRange Span);
            EvalBudgetCheckpoint saveBudget() const;
            void restoreBudget(const EvalBudgetCheckpoint& Checkpoint);

            // 管理含局部持久编译期绑定的词法块的堆泄漏检查纪元与跨语句持久槽栈（存活至整块展开结束并按声明逆序析构）。
            std::uint32_t beginLexicalBlockHeapScope() noexcept;
            std::uint32_t registerPersistentComptimeVar(std::uint64_t OuterComptimeVarKey, std::uint64_t ExpansionBoundary, hir::TypeId VarType, bool IsConst, core::SourceId Source, core::SourceRange Span);
            PersistentComptimeVarEntry persistentBinding(std::uint64_t OuterComptimeVarKey) const;
            std::expected<ComptimeValue, core::Diagnostic> readPersistentComptimeVarSnapshot(std::uint64_t OuterComptimeVarKey, core::SourceId Source, core::SourceRange Span) const;
            std::optional<core::Diagnostic> commitPersistentWrite(std::uint64_t OuterComptimeVarKey, const InitializedDestination& Written, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> endLexicalBlockHeapScopeAndVerify(std::uint32_t BlockEpoch);

            const ComptimeAllocTable& allocTable() const noexcept;
            const SandboxFileReader& fileReader() const noexcept; // 委托返回 Session.sandboxFileReader()

        private:
            std::optional<core::Diagnostic> stepAndCheckBudget(core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> checkOriginalSlotAccess(const ComptimeFrame& Frame, const ConstPtrVal& Address, core::SourceId Source, core::SourceRange Span) const;
            std::optional<core::Diagnostic> executeStmt(ComptimeFrame& Frame, const hir::HirStmt* Stmt);
            std::optional<core::Diagnostic> unwindScopes(ComptimeFrame& Frame, hir::CleanupScopeId FromScope, hir::CleanupScopeId StopBeforeScope);

            SemaSession& Session;
            const SemaServices& Services;
            ComptimeAllocTable Ledger;
            ValueMaterializer Materializer;
            std::vector<EvalBudgetFrame> BudgetStack; // 每次独立顶层求值压栈，支持重入求值互不干扰
            std::uint64_t ExpansionSteps = 0;
            std::size_t ExpansionScopeDepth = 0;
            std::vector<LexicalBlockComptimeScope> LexicalBlockScopes;
            std::unordered_map<std::uint64_t, std::uint32_t> PersistentComptimeVarAllocIds;
            std::deque<ComptimeFrame> CallStack;
    };
} // namespace ink::sema
```
