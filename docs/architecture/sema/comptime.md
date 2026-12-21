# `ink::sema::comptime` 编译期解释器、指针出处模型与跨期物化

- **源码路径**：`src/include/ink/sema/comptime/`（`comptime_value.h`、`comptime_alloc_table.h`、`comptime_evaluator.h`、`value_materializer.h`、`sandbox_file_reader.h`）、`src/lib/sema/comptime/`
- **关联规范**：[`basic-global-init`](../../semantic/01-basic-concepts.md#basic-global-init)、[`arith-comptime-vs-fold`](../../semantic/02-types-and-conversions.md#arith-comptime-vs-fold)、[`arith-float`](../../semantic/02-types-and-conversions.md#arith-float)、[`mem-union-pod`](../../semantic/03-memory-and-ownership.md#mem-union-pod)、[`escape-lifetime`](../../semantic/03-memory-and-ownership.md#escape-lifetime)、[`ct-only-types`](../../semantic/08-comptime-and-metaprog.md#ct-only-types)、[`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize)、[`ct-slot-addressing`](../../semantic/08-comptime-and-metaprog.md#ct-slot-addressing)、[`ct-limits-io`](../../semantic/08-comptime-and-metaprog.md#ct-limits-io)

---

### arch-sema-comptime

**基于单层 HIR 的编译期解释器、分配账本与带寿命代数指针模型** `[DONE]`

`ComptimeEvaluator` 直接在单层定型的 [`hir::HirFuncBody`](../hir/nodes.md#arch-hir-containers) 与 [`hir::HirExpr`](../hir/nodes.md#arch-hir-exprs) 上解释求值，不经过底层机器字节码。普通函数、泛型实例、`comptime func`、`@decorator`、属性求值与全局变量静态初始化器共用同一解释引擎，在精确执行路径上拦截全部编译期禁止操作与内存违约。资源上限配置统一从 [`SemaConfigLimits`](session.md#arch-sema-config) 读取。

## 核心数据结构与不变量

1. **分配账本（`ComptimeAllocTable`）**
   - 为每个局部槽（`ComptimeLocal`）与编译期堆块（`ComptimeHeap`，含 `SingleObject`、`RawBuffer`、`DynamicArray`、`DynamicString`、`ClosureEnv` 五类分配种类）分配唯一 `AllocId`，以元素地址稳定的 `std::deque<ComptimeAllocBlock>` 存储 `{Origin, AllocKind, ElementType, Capacity, ChargedBytes, OwnerEpoch, IsLogicalSlotStorage, IsReadonly, IsFreed, InitBitmap, SlotGenerations, Slots, AllocSource, AllocSpan}`；子对象级只读标记（`const` 字段）、`UnderStage1Construction`、`ReplacementInProgress` 与 `InterfaceViewGeneration` 统一下沉至每个 `ComptimeValue` 节点，从而精确支撑嵌套行内 `class` 子对象、整体替换期间的兄弟字段访问以及 `Outer.__deinit__()` 中的 `const` 字段生命周期。
   - **双计数器堆预算与目标 `isize.MAX` 边界**：有目标 ABI 布局的元素（以及非空动态拼接生成的 `DynamicString` 与堆擦除 `ClosureEnv` 堆缓冲）按 `Capacity * size(ElementType)` 计入 `LiveHeapBytes`，纯编译期元素按 `Capacity` 计入 `LiveHeapSlots`；每次分配（`allocBuffer`、`allocArray`、`new`、`DynamicString` 拼接等）前独立校验总字节数不超过目标 `isize.MAX` 且不超过 `MaxHeapBytes` / `MaxHeapSlots`（超限报 [`INK-S0922`](diagnostics.md#编译期求值反射与封口-ink-s0900) / [`INK-S0923`](diagnostics.md#编译期求值反射与封口-ink-s0900)）；空串拼接 `"" + ""` 零分配直接返回静态空串，不计入 `LiveHeapBytes`；`freeBuffer` / `freeArray` 在 `len == 0` 时按规范空操作放行，非空时与 `delete` 按 `ComptimeAllocKind` 精确核对完整 `[0, Capacity)` 基址范围（拒绝子切片/偏移指针，且 `freeBuffer` 额外校验缓冲区内无残留已初始化的 `!HasTrivialDrop` 元素）并扣除全部用量（混用、非基址、残留活跃非平凡元素或重复释放均报 [`INK-S0914`](diagnostics.md#编译期求值反射与封口-ink-s0900)）；绝不调用用户 [`#[globalAllocator]`](../../semantic/03-memory-and-ownership.md#mem-new-delete)。每当编译期值跨出求值帧驻留为 `comptime const`、泛型值实参、`AttrRetention.Comptime` 属性记录、`quote` 捕获或闭包捕获时，均**递归遍历聚合/元组/数组/活跃联合体字段**将其中所有 `DynamicString` 晋升为 `ConstValPool::ReadonlyBlobs` 并释放对应临时堆块，避免合法 `comptime const S = "a" + "b";`、`Box["a" + "b"]` 或 `quote` 捕获误报泄漏。
   - **槽位初始化与 `union` 活跃态**：`InitBitmap`（`std::vector<std::uint8_t>`）跟踪顶层槽位就绪状态，Stage 1 构造期嵌套子字段初始化状态由 `Slots[i]` 对应 `ComptimeValue::Elements` 中各项的 `ComptimeValueKind::Uninitialized` 精确追踪；每个联合体实例的当前活跃字段由 `ComptimeValue::ActiveUnionFieldIndex` 跟踪（访问非活跃字段报 [`INK-S0912`](diagnostics.md#编译期求值反射与封口-ink-s0900)，编译期禁止运行期位模式双关）；`new[&u.f]` / `new[std.builtin.addrOf(u.f)]`（`HirPlacementNewExpr::IsDirectUnionFieldAddr == true`）与经指针变量中转的 `const p = &u.f; new[p]` 以及直接成员赋值 `u.f = expr`（`AssignmentMode::UnionFieldInit`）均按 [`mem-union-pod`](../../semantic/03-memory-and-ownership.md#mem-union-pod) 校验覆盖前提条件，违约报 [`INK-S0913`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
   - **精确内存违约拦截**：读取/搬移/更新未初始化槽报 [`INK-S0910`](diagnostics.md#编译期求值反射与封口-ink-s0900)；对未初始化槽显式/自动析构或重复析构报 [`INK-S0911`](diagnostics.md#编译期求值反射与封口-ink-s0900)；违反 `new[ptr]` / `u.f = expr` 覆盖条件或类型不匹配报 [`INK-S0913`](diagnostics.md#编译期求值反射与封口-ink-s0900)；重复释放或释放非完整/非配对缓冲区报 [`INK-S0914`](diagnostics.md#编译期求值反射与封口-ink-s0900)；`const` 局部槽与 `const` 字段在所属 `__construct__`/`__init__`/`__deinit__` 期间可写，其余只读存储写入，或经 `ConstPlace` 对 `#[mutable]` 字段取可变指针（`&c.v`）、绑定 `&T` 或调用 `&self` 方法（即使尚未执行写入）均立即报 [`INK-S0915`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
2. **带出处和寿命代数的指针（`ConstPtrVal`）**
   - 严禁将宿主 C++ 内存地址解释为 Ink 指针。每个 `ConstPtrVal` 携带 `{Origin, AllocOrBlobId, TargetSymbolDef, TargetInstance, TargetInterfaceType, InterfaceImplType, Position, BorrowChain, IsReadonly}`（其中 `TargetInterfaceType` 记录接口胖指针的静态目标接口 `I`，`InterfaceImplType` 记录建立视图时的具体实现类型，值类型视图固定使用 `InterfaceImplType`，类视图动态核对当前 `DynamicClassType`）：
     - `Origin` 常数时间区分：`Null`、`ComptimeLocal`、`ComptimeHeap`、`StaticGlobal`、`FunctionSym`、`ComptimeReadonlyCopy`、`StaticReadonlyBytes`、`AttrRecordSlot`。
     - `Position`：无论有布局存储还是纯编译期存储，均保留拥有的 `SubobjectPath`（字段/变体/元素下标链，确保 `optional[u8]` 等同偏移同型 `union` 字段在 `new[&u.item]` 时可无歧义区分活跃字段）；有布局存储同时维护 `ByteOffset`，步进 `p.add(delta)` 按 `Origin` 与当前有效有布局存储对象解析精确字节上界 `ActiveByteSize`（`ComptimeLocal`/`ComptimeHeap` 取对应块有效字节大小，`StaticGlobal`/`ComptimeReadonlyCopy` 取目标类型布局大小，`StaticReadonlyBytes` 取只读字节表长度，位于 `IsComptimeOnly` 外层结构体内部的有布局子字段取该子字段自身布局大小），严格校验新偏移落在 `[0, ActiveByteSize]`（支持结构体跨字段合法步进，禁止在指向派生类对象的 `*Base` 上按基类步幅步进）：**当 `delta == 0` 时原样保留既有 `SubobjectPath` 与 `BorrowChain`（不因同偏移同型联合体字段重算丢路径）**，仅当 `delta != 0` 时按新 `ByteOffset` 重算 `SubobjectPath` 与 `BorrowChain`；纯编译期存储按 [`ct-slot-addressing`](../../semantic/08-comptime-and-metaprog.md#ct-slot-addressing) 使用 `SlotIndex` + `SubobjectPath` + `InnerByteOffset`。指向同一分配尾后位置（one-past-the-end）的指针本身合法，可与同分配指针做 `==`/`!=`/`<`..`>=` 比较；但对尾后位置解引用或越出上界步进立即报 [`INK-S0905`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
     - **`BorrowChain` 分层寿命代数链与接口视图替换状态**：`ComptimeAllocTable` 维护单调递增非零全局代数计数器 `NextGeneration`（自 `1` 起永不回零），每次构造/覆盖写入子对象节点均赋予全新 `ObjectGeneration`（绝不重置为 `0`，杜绝 `x.__deinit__(); new[&x] S(n=2);` 覆写后旧子对象指针 `&x.n` 碰巧匹配默认代数 `0` 的漏洞），`BorrowChain` 保存沿途各级对象的 `{AllocId, SubobjectOrdinal, ExpectedGeneration}`，同时每个 `ComptimeValue` 对象节点独立记录 `InterfaceViewGeneration` 与 `ReplacementInProgress`：
       - `markSlotDeinited`（显式 `__deinit__`）与 `ptrTake` 递增**被销毁对象内部全部子对象节点**的代数（使指向内部字段/元素/切片或已失效子对象的旧借用失效），同时在后续同槽同型原地重建（`writeAt(..., RequireUninitialized = true)`）时**保持直接目标节点自身的外层 `ObjectGeneration` 不变**（仅刷新其内部子对象代数）——确保顶层槽与嵌套子对象槽的同槽同型原地重建（如 `x.__deinit__(); new[&x] Pin(2); (*p).n`、`const p = &o.inner; o.inner.__deinit__(); new[p] Inner(2); (*p).n`、`replaceDerived` 与 `std.builtin.optional.take()`）后既有直接指向该槽的指针继续有效，而指向其旧内部字段 `&o.inner.n` 的指针保持失效；
       - 对于多态 `class` 对象节点的接口视图（[`iface-polymorphism`](../../semantic/06-oop-and-interfaces.md#iface-polymorphism)、[`escape-lifetime`](../../semantic/03-memory-and-ownership.md#escape-lifetime)）：① 整体替换（`d = Derived()` / `DropThenMoveReplace`）开始时将目标对象节点置 `ReplacementInProgress = true`（不递增其自身 `InterfaceViewGeneration`，仅销毁子对象时递增子对象的 `InterfaceViewGeneration`），期间执行 `RollbackClassVptr` 若回退到不再实现 `TargetInterfaceType` 的层级则旧视图暂不可用，待整体重建写入实现 `TargetInterfaceType` 的新 `DynamicClassType` 并清零 `ReplacementInProgress` 后既有整槽接口视图自动恢复有效；② 非整体替换场景（如显式 `d.__deinit__()`、`ptrTake` 或随宿主销毁的子对象）中，当 `RollbackClassVptr` 或析构完成使 `DynamicClassType` 回退到不再实现 `TargetInterfaceType` 的层级（或对象彻底销毁）时，递增该节点的 `InterfaceViewGeneration` 令旧接口视图永久失效（即使后续原地重建亦不可复用）；而在 `Derived.__deinit__()` 回退至同样实现 `TargetInterfaceType` 的基类 `Base` 期间，既有 `*I` 视图保持有效并分派至 `(Base, I)` 表；③ 任意时刻经接口视图访问时均核验 `!ReplacementInProgress`、`InterfaceViewGeneration` 匹配且当前 `DynamicClassType`（类对象）或 `InterfaceImplType`（值类型）实现 **`TargetInterfaceType`**，失配报 [`INK-S0916`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
       - 联合体切换活跃字段递增该联合体节点代数；堆释放或局部作用域退栈置 `IsFreed = true` 并递增根块代数使指向该块的全部指针失效。每次解引用、读取切片元素或访问接口视图前验证整条代数链，失配报悬垂借用 [`INK-S0916`](diagnostics.md#编译期求值反射与封口-ink-s0900)。寿命代数不参与地址判等，也不写入物化产物。
3. **编译期禁用操作与比较拦截（只检查实际执行路径）**
   - 执行 `addr()`、`ptrAddr`、`ptrData`、`byteOffset`、`alignUp`、`fromAddr`、`ptrCast`、`constCast` 以及 `Mutex`/`Atomic[T]` 原语 → 报硬错误 [`INK-S0901`](diagnostics.md#编译期求值反射与封口-ink-s0900)；
   - 调用 `#[linkImport]` 函数、读取 `#[linkImport]` 全局变量或对 `#[linkImport]` 静态符号裸指针解引用/`ptrTake` → 报硬错误 [`INK-S0902`](diagnostics.md#编译期求值反射与封口-ink-s0900)；对 Ink 定义的 `StaticGlobal` 执行 `ptrTake` → 报硬错误 [`INK-S0928`](diagnostics.md#编译期求值反射与封口-ink-s0900)；按 [`basic-global-init`](../../semantic/01-basic-concepts.md#basic-global-init) 与 [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize)，**一切编译期求值统一禁止读取任何运行期全局变量或非 `comptime` 静态字段**（直接读取或经引用/指向 `StaticGlobal` 的裸指针解引用均报硬错误 [`INK-S0917`](diagnostics.md#编译期求值反射与封口-ink-s0900)；仅允许对运行期全局/静态存储取地址 `&G` 而不读取其内容）；在 Stage 1 构造期间对正在构造的对象节点置 `UnderStage1Construction = true`，拦截经别名指针提前读写尚未完成构造的字段或外泄未构造完成对象（[`init-complete`](../../semantic/04-calls-and-lifecycle.md#init-complete)，报 [`INK-S0910`](diagnostics.md#编译期求值反射与封口-ink-s0900) / [`INK-S0915`](diagnostics.md#编译期求值反射与封口-ink-s0900)）；
   - 写入运行期静态存储（全局变量 / 非 `comptime` 静态字段，不含当前初值目标槽构造） → 报 [`INK-S0903`](diagnostics.md#编译期求值反射与封口-ink-s0900)；
   - 跨不同分配来源指针有序比较、任意含 `Null` 指针的有序比较（`<`/`<=`/`>`/`>=`）、指向 `ComptimeReadonlyCopy` 的指针与非空指针判等、或 `#[linkImport]` 符号与另一导入/导出符号判等 → 报硬错误 [`INK-S0904`](diagnostics.md#编译期求值反射与封口-ink-s0900)；对 `nullptr` / 尾后位置解引用或越界步进报 [`INK-S0905`](diagnostics.md#编译期求值反射与封口-ink-s0900)；调用空 `func_ptr` 或对空 `func_ptr` 执行 `FuncPtrToFuncValue` 报 [`INK-S0929`](diagnostics.md#编译期求值反射与封口-ink-s0900)；
   - 整型除零/取余零、数组/切片/`getUnchecked` 单下标越界、倒置切片范围 `start > end`、`fromRawParts` 空指针非零长度、非空 `fromRawParts` 元素类型/对齐/出处/容量溢出或未初始化元素槽、`checkCast` 失败 → 分别报硬错误 [`INK-S0906`](diagnostics.md#编译期求值反射与封口-ink-s0900)、[`INK-S0907`](diagnostics.md#编译期求值反射与封口-ink-s0900)、[`INK-S0933`](diagnostics.md#编译期求值反射与封口-ink-s0900)、[`INK-S0908`](diagnostics.md#编译期求值反射与封口-ink-s0900)、[`INK-S0919`](diagnostics.md#编译期求值反射与封口-ink-s0900)（未初始化元素报 [`INK-S0910`](diagnostics.md#编译期求值反射与封口-ink-s0900)）、[`INK-S0909`](diagnostics.md#编译期求值反射与封口-ink-s0900)；`invokeFunction`、`evaluateExpr` 与 `executeExpansionComptimeBlock` 进入每个 `HirFuncBody` 时均压入隔离式 [`LintSnapshotGuard`](diagnostics.md#arch-sema-lint-allow)`(Session.lintScopes(), Body->InheritedAllowLintMask)`（不叠加调用方外层 `#[allow]`），使 `compileWarning(msg)`（[`INK-S9015`](diagnostics.md#语义告警与-lint-表-ink-s9000)）严格遵循被调函数自身词法环境，而 `compileError(msg)` 发射硬错误 [`INK-S0970`](diagnostics.md#编译期求值反射与封口-ink-s0900)（不可被 SFINAE 抑制）；编译期浮点运算**固定经 `llvm::APFloat` 软件 IEEE-754 实现**确定性求值（禁止依赖宿主浮点或 `#pragma STDC FP_CONTRACT OFF`，彻底消除跨架构与 MSVC 差异），`bitCast` 直接在整型与 `Float32Bits`/`Float64Bits` 的 IEEE-754 无符号位模式间按位重解释，全程保留精确 NaN 符号与载荷位直至物化边界（[`conv-bitcast`](../../semantic/02-types-and-conversions.md#conv-bitcast)）。若解释器遇到非法 `AllocId`、损坏 `ConstPtrVal` 或 HIR 操作数类型失配，立即触发 ICE [`INK-S9904`](diagnostics.md#ice-诊断码表)。
4. **内置类型、多态、反射绑定与闭包在解释器中的表示**
   - 解释 [`HirConditionalExpr`](../hir/nodes.md#arch-hir-exprs) 时仅进入命中路径。地点形式保留选中的 `ConstPtrVal` 及其借用链，后续读写、绑定与取址复用该位置，访问权限取合流后的 `Category`，不修改底层分配的权限。值形式沿用调用方传入的结果槽。
   - `slice` / `mut_slice` 保存 `{ConstPtrVal, SliceLen}`；静态 `string` 保存只读字节表句柄，非空动态拼接构造的 `string` 在 `ComptimeAllocTable` 中分配 `DynamicString` 堆缓冲以纳入 `LiveHeapBytes` 记账与悬垂视图校验；
   - 反射结构体值（`FieldInfo`/`MethodInfo`/`VariantInfo`/`FieldDeclInfo`/`FuncDeclInfo`/`VariantDeclInfo`）通过 `ComptimeValue::HiddenBoundMemberDef` + `HiddenBoundOwnerType` + `HiddenBoundMemberInstance` 保存隐藏成员身份与绑定宿主具体类型，供 `obj.$#(info)` 直接校验实例匹配并提取成员；
   - 双槽 Ink `func` 按 [`closure-fn-value`](../../semantic/04-calls-and-lifecycle.md#closure-fn-value) 判断内联或堆擦除（仅走堆擦除时分配 `ComptimeAllocKind::ClosureEnv` 并计入 `LiveHeapBytes`）；
   - 对 `ClassVirtualSlot` 以及接口有效表中标有 `IsClassVirtualSlot` 的条目，调用 [`HierarchyBuilder::resolveClassVirtual(DynamicClassType, Slot)`](types.md#arch-sema-nominal-hierarchy) 取得方法体。其余接口条目直接使用有效表中的 `ImplMethod`。构造就绪写入与合成 `drop_in_place` 中的 [`HirStmtKind::RollbackClassVptr`](../hir/nodes.md#arch-hir-stmts) 实时更新 `DynamicClassType` 并按上述 `InterfaceViewGeneration`/`ReplacementInProgress` 模型校验旧视图有效性。
5. **沙箱只读文件 I/O 与增量依赖（`SandboxFileReader`）**
   - `SandboxFileReader` 由 [`SemaSession`](session.md#arch-sema-session) 统一持有（经 `Session.sandboxFileReader()` 供 `ComptimeEvaluator` 与 [`InkMetaSerializer`](../inkmeta/schema.md#arch-inkmeta-reuse) 共享），实现 `readFile` 与 `readFileBytes`（[`ct-limits-io`](../../semantic/08-comptime-and-metaprog.md#ct-limits-io)）：严格区分路径解析基准模块 `BaseModule`（调用 Token 所在源文件目录，跨模块 `quote` 使用原 `quote` 文件目录；无源码依赖包经 `Session.options().PackageResourceRoots` 映射原包目录，缺失报 [`INK-S0932`](diagnostics.md#编译期求值反射与封口-ink-s0900)）与消费模块 `ConsumingModule`（增量依赖记录归属 `DepsByModule[ConsumingModule]`）。
   - 规范化 `..` 与符号链接后核验沙箱边界：未授权绝对路径或越出包根直接报编译错误 [`INK-S0930`](diagnostics.md#编译期求值反射与封口-ink-s0900) / [`INK-S0931`](diagnostics.md#编译期求值反射与封口-ink-s0900)（绝不返回空 `optional`）；**文件长度超过目标 `isize.MAX` 时直接报硬错误 [`INK-S0935`](diagnostics.md#编译期求值反射与封口-ink-s0900)（绝不静默返回空 `optional`），并将失败记录写入 `ExternalFileDepEntry`**；沙箱内文件不存在、无权限或 `readFile` 遇非法 UTF-8 返回空 `optional`（文件不存在时 `ResolvedCanonicalPath` 记录词法规范化后的完整路径，确保后续新增文件可触发增量失效）。
   - 将每次实际执行的读取（含返回空 `optional` 或超限的失败记录）记入 `ExternalFileDepEntry`（原始路径、解析基准、规范路径、成功标志、大小、SHA-256），供 `.inkmeta` 增量复验。

---

### arch-sema-materialize

**跨期物化器（`ValueMaterializer`）与求值收尾三步序** `[DONE]`

每次独立顶层求值（`comptime const`、`comptime(expr)`、满足静态初始化条件的全局初值、装饰器、属性或无外层 `comptime var` 的声明级 `comptime { ... }`）在入口向 `BudgetStack` 压入独立的 `EvalBudgetFrame{ExecutedSteps = 0, CallDepthBase = CallStack.size()}` 并记录 `EvaluationMark`（退出时弹栈，确保装饰器重入 `declShape(B)` 等嵌套顶层求值绝不篡改外层步数预算与调用深基准）；同时通过 `beginExpansionBudgetScope` / `endExpansionBudgetScope` / `consumeExpansionStep` 与 [`DeclExpander`](expand.md#arch-sema-expand)（声明级 `comptime for` 与递归 `@decorator`）以及 [`TypeChecker`](check.md#arch-sema-typecheck)（语句级 `comptime for`，内嵌 `comptime(...)` 复用当前展开步数预算而不清零重置）共享展开期步数预算，防止绕过 `ComptimeMaxSteps`。严格按 [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) 三步收尾；对于含局部 `comptime var` 的词法块，堆泄漏检查纪元与词法块级栈 `LexicalBlockComptimeScopes`（按声明顺序记录每个持久 `comptime var` 的 `OuterComptimeVarKey`、`AllocId`、类型与实时活跃态 `Initialized`/`MovedOut`/`Deinited`）绑定到**所属词法块展开结束**（[`ct-var-scope`](../../semantic/08-comptime-and-metaprog.md#ct-var-scope)），通过 `beginLexicalBlockHeapScope` / `endLexicalBlockHeapScopeAndVerify` 及 `registerPersistentComptimeVar` / `readPersistentComptimeVarSnapshot` / `writePersistentComptimeVar` 在整块展开完毕时**按声明逆序析构所有存活的持久 `comptime var`**（对已显式 `__deinit__` 且未重建的非平凡槽报 [`INK-S0911`](diagnostics.md#编译期求值反射与封口-ink-s0900)）后再统一核验堆泄漏（`LocalSlotKind::OuterComptimeVar` 按 `OuterComptimeVarKey` 绑定至对应持久槽），绝不在单条语句级 `comptime { ... }` 结束时提前误报跨语句存活的堆块：

1. 求得顶层表达式值，保持本次求值的语句级临时对象存活；
2. 若需跨越至运行期，调用 `ValueMaterializer::materializeToRuntimeConst(Value, StaticType, TargetKind, Ledger, Span)`：
   - **类型准入检查**：递归检查目标静态类型（含零长数组、元组、`struct` 字段、`union` 全部声明字段；内置 `slice`/`mut_slice`/`string` 及五种运行期反射句柄 `RuntimeTypeInfo`/`RuntimeFieldInfo`/`RuntimeMethodInfo`/`RuntimeVariantInfo`/`RuntimeTagInfo` 按内置身份白名单判定）：原始指针 `*T`/`*const T`/`*I`/`*const I` 与 `mut_slice[T]` 仅要求指向/元素类型满足 `!IsComptimeOnly`（允许 `var P: *Config = nullptr;` 指向 `class` 或带 `__deinit__` 的类型）；其余值位置拒绝 `IsComptimeOnly`、引用、`class`、匿名闭包、双槽 `func`、自定义 `__deinit__`/`__copy__`/`__assign__`；`ReadonlyShared` 额外拒绝 `HasInteriorMutability == true`（允许 `OwnedTargetSlot` 携带内部可变性）；`slice[T]` 要求 `T` 满足 `ReadonlyShared` 准入；违规报 [`INK-S0925`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
   - **实际值递归快照提取**：提取与 `ComptimeAllocTable` 完全脱钩的不可变常量值驻留进 `ConstValPool`（浮点 `NaN` 归一为规范静默 NaN：`f32` 取 `0x7FC0'0000U`，`f64` 取 `0x7FF8'0000'0000'0000ULL`；`string` 置只读标志；`RuntimeTypeInfoVal` 保留规范 `TargetType` 供后端重定位至对应只读 RTTI 元数据；单槽函数指针须为空或指向运行期无捕获静态入口；空切片 `SliceLen == 0` 统一规范化为 `{Null, 0}`；非空可变指针 `*T`/`*I` 与非空 `mut_slice[T]` 拒绝物化报 [`INK-S0926`](diagnostics.md#编译期求值反射与封口-ink-s0900)；非空只读指针 `*const T`/`*const I` 允许引用 `StaticGlobal`、`ComptimeReadonlyCopy`（须同步递归核验底层 `comptime const` 值本身满足 `ReadonlyShared` 物化准入，不可物化则报 [`INK-S0925`](diagnostics.md#编译期求值反射与封口-ink-s0900)/[`INK-S0926`](diagnostics.md#编译期求值反射与封口-ink-s0900)）或 `StaticReadonlyBytes` + 合法子偏移，显式拒绝 `AttrRecordSlot` 跨期物化；非空 `slice[T]` 仅允许借用静态字符串字节、`readFileBytes` 切片、物化只读数组或由 Ink 定义、无内部可变性、采用静态初始化的非导入 `const` 数组，拒绝堆/局部/临时/`var`/动态初始化全局/`AttrRecordSlot` 报 [`INK-S0927`](diagnostics.md#编译期求值反射与封口-ink-s0900)；`union` 须有活跃字段（无活跃字段报 [`INK-S0934`](diagnostics.md#编译期求值反射与封口-ink-s0900)）且仅物化该字段，尾部与填充字节概念补零）。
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
        StaticReadonlyBytes,
        AttrRecordSlot,
    };

    struct BorrowGenerationHop
    {
            std::uint32_t AllocId = 0;
            std::uint32_t SubobjectOrdinal = 0;
            std::uint64_t ExpectedGeneration = 0;
    };

    struct PtrPosition
    {
            bool UsesLogicalSlot = false;
            std::uint64_t ByteOffset = 0;
            std::uint64_t SlotIndex = 0;
            std::vector<std::uint32_t> SubobjectPath;
            std::uint64_t InnerByteOffset = 0;
    };

    struct ConstPtrVal
    {
            PtrOriginKind Origin = PtrOriginKind::Null;
            std::uint32_t AllocOrBlobId = 0;
            hir::DefId TargetSymbolDef;
            const hir::MonomorphKey* TargetInstance = nullptr;
            hir::TypeId TargetInterfaceType; // 接口胖指针视图的静态目标接口 I
            hir::TypeId InterfaceImplType;   // 建立接口视图时的具体实现类型（值类型固定有效，类视图以动态类型核验 TargetInterfaceType）
            std::uint64_t ExpectedInterfaceViewGeneration = 0; // 接口视图绑定时的目标对象节点接口视图代数（区分整体替换与永久失效）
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
            bool ReplacementInProgress = false;        // 节点级整体替换进行中标记（支持兄弟字段独立访问与暂挂旧接口视图）
            std::uint32_t BlobOrFragmentId = 0;
            bool IsDynamicStringHeap = false;
            hir::TypeId MetaTypePayload;
            ConstPtrVal PtrPayload;
            std::uint64_t SliceLen = 0;
            ConstPtrVal ClosureEnvPtr;
            hir::TypeId DynamicClassType;
            std::uint32_t ActiveUnionFieldIndex = 0xFFFF'FFFFU;
            std::uint32_t HiddenAttrRecordSlotId = 0xFFFF'FFFFU;
            hir::DefId HiddenBoundMemberDef; // FieldInfo/MethodInfo/VariantInfo/*DeclInfo 隐藏绑定的成员身份
            hir::TypeId HiddenBoundOwnerType; // 隐藏绑定的具体宿主类型，用于 obj.$#(info) 跨泛型实例错配拦截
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
            std::vector<std::uint8_t> InitBitmap;
            std::vector<std::uint64_t> SlotGenerations;
            std::vector<ComptimeValue> Slots;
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

            // 传入 ConstValPool& 以支持统一读取 ComptimeReadonlyCopy / StaticReadonlyBytes / AttrRecordSlot 指针；按值返回 ComptimeValue 以直接兼容原始字节表解码。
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

    struct ExternalFileDepEntry
    {
            ModuleId BaseModule;      // 路径解析基准模块（跨模块 quote 时为原 quote 所在模块）
            ModuleId ConsumingModule; // 消费并记录本次增量依赖的目标模块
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

    // 不可变编译期逻辑序列存储（用于 slice[FieldInfo]、slice[type]、slice[AttrInfo] 及 quote 捕获序列快照）。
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

            // 可选传入 Allocs 以在驻留前将 DynamicString / SliceView 规范晋升为不可变只读存储快照。
            hir::ConstValId intern(ComptimeValue Value, const ComptimeAllocTable* Allocs = nullptr);
            const ComptimeValue& get(hir::ConstValId Id) const noexcept;
            std::uint32_t internReadonlyBytes(std::vector<std::uint8_t> Bytes);
            std::span<const std::uint8_t> getReadonlyBytes(std::uint32_t BlobId) const noexcept;
            std::uint32_t internReadonlySlot(ComptimeReadonlySlot Slot);
            const ComptimeReadonlySlot& getReadonlySlot(std::uint32_t SlotId) const noexcept;
            std::uint32_t internAttrRecordSlot(ComptimeValue RecordVal);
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
            std::expected<hir::ConstValId, core::Diagnostic> materializeToRuntimeConst(const ComptimeValue& Value, hir::TypeId StaticType, MaterializeTargetKind TargetKind, const ComptimeAllocTable& Ledger, core::SourceId Source, core::SourceRange Span);

        private:
            SemaSession& Session;
    };

    struct EvalBudgetFrame
    {
            std::uint64_t ExecutedSteps = 0;
            std::size_t CallDepthBase = 0;
    };

    struct ComptimeFrame
    {
            const hir::HirFuncBody* Function = nullptr;
            std::vector<std::uint32_t> LocalSlotAllocIds;
            std::vector<std::uint8_t> DropFlags;
            // 按 (CleanupScopeId, ActionIndex) 记录已激活 defer；每次 unwindScopes 退出任意嵌套块/循环作用域时均清除归属已退出作用域的条目。
            std::unordered_set<std::uint64_t> ActivatedDefers;
            ConstPtrVal SretDestination;
            core::SourceId CallSource;
            core::SourceRange CallSpan;
    };

    enum class PersistentComptimeVarState : std::uint8_t
    {
        Initialized = 0,
        MovedOut,
        Deinited,
    };

    struct PersistentComptimeVarEntry
    {
            std::uint64_t OuterComptimeVarKey = 0;
            std::uint32_t AllocId = 0;
            hir::TypeId VarType;
            PersistentComptimeVarState State = PersistentComptimeVarState::Initialized;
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

            // 表达式与展开块入口均接收已完成 FlowAnalyzer 校验与回填的合成 HirFuncBody*（携带 LocalSlots、CleanupScopes 与 DropFlagCount），确保槽位、DropFlag 与清理作用域完备；
            // 一切编译期求值统一禁止读取运行期全局变量与非 comptime 静态字段（INK-S0917）。
            std::expected<ComptimeValue, core::Diagnostic> evaluateExpr(const hir::HirFuncBody* OwningBody, const hir::HirExpr* Expr);
            std::expected<ComptimeValue, core::Diagnostic> invokeFunction(const hir::HirFuncBody* Body, std::span<const ComptimeValue> Args, core::SourceId CallSource, core::SourceRange CallSpan);
            std::expected<hir::ConstValId, core::Diagnostic> evaluateAndMaterialize(const hir::HirFuncBody* OwningBody, const hir::HirExpr* Expr, hir::TypeId ExpectedType, MaterializeTargetKind TargetKind, core::SourceId Source, core::SourceRange Span);
            bool executeExpansionComptimeBlock(const hir::HirFuncBody* OwningBody, const hir::HirBlockStmt* Block, core::SourceId Source, core::SourceRange Span);

            // 供 DeclExpander 与 TypeChecker 在声明级/语句级 comptime for 与递归 @decorator 展开中共享 ComptimeMaxSteps 步数预算。
            void beginExpansionBudgetScope() noexcept;
            void endExpansionBudgetScope() noexcept;
            std::optional<core::Diagnostic> consumeExpansionStep(core::SourceId Source, core::SourceRange Span);

            // 管理含局部 comptime var 词法块的堆泄漏检查纪元与跨语句持久槽栈（存活至整块展开结束并按声明逆序析构）。
            std::uint32_t beginLexicalBlockHeapScope() noexcept;
            std::uint32_t registerPersistentComptimeVar(std::uint64_t OuterComptimeVarKey, hir::TypeId VarType, std::optional<ComptimeValue> InitialValue, core::SourceId Source, core::SourceRange Span);
            std::expected<ComptimeValue, core::Diagnostic> readPersistentComptimeVarSnapshot(std::uint64_t OuterComptimeVarKey, core::SourceId Source, core::SourceRange Span) const;
            std::optional<core::Diagnostic> writePersistentComptimeVar(std::uint64_t OuterComptimeVarKey, ComptimeValue NewValue, core::SourceId Source, core::SourceRange Span);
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
            std::vector<ComptimeFrame> CallStack;
    };
} // namespace ink::sema
```
