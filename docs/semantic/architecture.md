# `ink::semantic` 编译器内部架构契约 `[DONE]`

本文定义 `ink::semantic` 的内部设计，覆盖数据结构、查询流程、配置和预留接口。`[DONE]` 表示设计已确定。当前主干尚未实现语义分析，已提供的功能见[项目说明](../../README.md)。

外部可见的语言行为由[语义规范各分册](README.md)定义。只调整内部类或处理流程时，保留原有语言规则及编号。

---

### arch-sema-session

**`SemaSession`、`QueryEngine`、跨模块元数据与封闭式接口虚表索引** `[DONE]`

- **稳定跨模块身份**：模块导出统一以 `DefId{ModuleId, LocalIndex}` 作为稳定跨模块身份标识；`SemaSession` 按规范化全限定模块路径分配并缓存唯一 `ModuleId`，同时维护规范物理文件身份索引以拦截多路径别名指向同一源文件（对应 [`basic-module-path`](01-basic-concepts.md#basic-module-path)）。
- **增量元数据复用**：支持通过 `ModuleInterface` 与 `.inkmeta` 缓存直接导入已编译模块的语义元数据（含泛型模板体，供跨包单态化使用），无需重跑被导入模块的词法与语法阶段。
- **循环模块组（SCC）**：同包模块循环 `import`（对应 [`basic-module-cycle`](01-basic-concepts.md#basic-module-cycle)）在 `SemaSession` 中将强连通分量（SCC）交由 `QueryEngine` 联合解析。
- **封闭式运行期接口与虚表索引**按 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)、[`iface-class-ref-self`](06-oop-and-interfaces.md#iface-class-ref-self) 与 [`iface-disambig`](06-oop-and-interfaces.md#iface-disambig) 在类型定义编译单元内独立构建（顶层、嵌套与 `LocalTypeDecl` 统一适用）：
  1. `QueryEngine` 校验每个 `interface`（含泛型接口实例化体）的父接口继承 DAG（用 `InProgress` 检测继承环），并校验接口体内仅含合法运行期实例方法（无默认实参，按接口契约单次检查默认方法体），按 [`iface-disambig`](06-oop-and-interfaces.md#iface-disambig) 合并多父接口方法表；
  2. 对每个在主定义 `BaseClause` 中声明实现 `interface` 的 `struct` / `class` / `enum` / `union`（含 `class` 沿单继承链自动继承的全部基类接口），校验所有必需方法均以 `public` 且逐项严格一致的签名兑现；对 `class` 将所有兑现接口的方法与继承的接口默认方法并入类虚表；
  3. 在类型定义编译单元内直接为该具体类型生成**封闭静态接口表**及每个 `(T, I)` 的 `.rodata` 静态虚表（`{type_id, rtti_ptr, iface_table_ptr, size, align, drop_in_place, delete_thunk, methods...}`）并随元数据导出；非 `#[final] class` 从 `*Base` / `&Base` 向上转型为 `*Interface` / `&Interface` 时，在转型点通过 `data_ptr->vptr->iface_table_ptr` 查表绑定最派生类的 `(MostDerived, Interface)` 虚表指针，确保后续所有头部元数据查询、析构、方法分派与动态转型均直接命中精确具体虚表；
  4. 纯方法扩展 `extend TargetType { ... }` 按 [`extend-template-params`](06-oop-and-interfaces.md#extend-template-params) 与 [`extend-methods`](06-oop-and-interfaces.md#extend-methods) 仅登记于其定义模块的导入级扩展表中（模板体实例化仅查模板定义模块与隐式 Prelude 的扩展表），不参与接口表构建。
- **循环依赖检测**由 `QueryEngine` 维护 `InProgress` 状态，覆盖编译期值、运行期全局变量与静态字段的静态初始化器、类型定义和元编程展开。检测到循环时按 [`basic-decl-order`](01-basic-concepts.md#basic-decl-order) 和 [`meta-expand-order`](08-comptime-and-metaprog.md#meta-expand-order) 报编译错误。
- **全局变量与静态字段**采用两类独立查询，见 [`basic-global-init`](01-basic-concepts.md#basic-global-init)。
  - `GlobalDeclType(G)` 只求值 `TypedVarBinding` 要求的显式类型标注 `: Type`，不触发初值查询。
  - `GlobalInitValue(G)` 求值静态初值。若初始化器只通过 `&G` 取符号地址，不在编译期解引用，则对目标仅查询 `GlobalDeclType(G)`。
  - 声明类型无环时允许符号地址互指。初值按值依赖环、声明类型求值环（如 `typeof` 或 `using` 互指）以及类型与初值的交叉依赖环仍须报告。

---

### arch-sema-core-items

**`std.core` 语言项绑定、自举与语法脱糖管线** `[DONE]`

对应语言规范 [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin)、[`type-builtin-range`](02-types-and-conversions.md#type-builtin-range)、[`type-stdlib-bridge`](02-types-and-conversions.md#type-stdlib-bridge)、[`op-builtin-eq-string`](05-expressions-and-flow.md#op-builtin-eq-string)、[`op-collection-literal`](05-expressions-and-flow.md#op-collection-literal) 与 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in)，`ink::semantic` 通过轻量的已知语言项映射表将语法脱糖解耦至零依赖核心包 `std.core` 的 Ink 源码实现：

- **已知语言项表（`WellKnownItems`）**：`SemaSession` 维护 `WellKnownItemKind -> DefId` 映射表，记录语法脱糖与标准库桥接所需的 `std.core` 声明：
  - 核心包项：`Range` 6 族结构体、`swap`、`allocArray` / `freeArray`（以纯 Ink 源码基于 `std.builtin.allocBuffer` / `freeBuffer` + `std.builtin.ptrTake` + Placement `new[ptr]` + `(*ptr).__deinit__()` 实现），以及随 `std.core` 隐式 Prelude 扩展提供的 `toString`、`__iter__` / `__iter_ref__` / `__iter_mut__`；
  - 可选上层标准库桥接项：`DefaultMap`（上层标准库 `Map[K, V]`，仅在加载上层标准库时绑定；未加载时仅在源码触发无期望类型默认字典绑定时报错，不影响自定义集合字面量协议）。
- **核心包绑定与自举（Bootstrap）**：
  - 编译 `std.core` 自身时，驱动开启内部构建模式（如 `--building-core`，关闭外部 `std.core` 自动加载）；Sema 校验各语言项的声明与签名契约，将 `WellKnownItemKind -> DefId` 表与泛型模板体写入 `.inkmeta`；
  - 编译普通包时，`SemaSession` 默认自动加载随工具链分发的 `std.core` 元数据，恢复 `WellKnownItems` 与隐式 Prelude；显式无核心包模式下仅当触发缺失语言项的脱糖时报错。
- **Sema 脱糖与 Codegen 解耦**：
  - Sema 查询 `WellKnownItems` 与结构化协议方法，将 `RangeExpr`、`for-in`、非 `string` 右操作数的 `string + rhs` / `string += rhs` 以及协议集合字面量脱糖为常规结构体构造、成员方法调用与 HIR 循环；
  - 后续单态化、`ComptimeEvaluator`、MIR / IR 降低及 VM 链接统一复用普通函数管线；优化阶段可按 `DefId` 识别已知核心实现做计数循环内联，或在满足运行期 as-if 语义时将协议字面量中连续纯常量项合并为 `.rodata` 表循环插入。

---

### arch-sema-attr-pipeline

**属性统一注册与两阶段处理管线** `[DONE]`

对应语言规范 [`attr-model`](08-comptime-and-metaprog.md#attr-model)–[`reflect-runtime`](08-comptime-and-metaprog.md#reflect-runtime)，`ink::semantic` 内部采用统一数据模型与两阶段处理：

1. **统一注册（`AttributeDef`）**：
   - [内置属性表](08-comptime-and-metaprog.md#attr-model)中的属性在 `SemaContext` 启动时注册到内建虚拟模块 `std.builtin` 并导入隐式 Prelude；
   - 与用户通过 `AttributeDecl` 定义的属性共享同构的 `AttributeDef` Schema：
     - `BuiltinAttrKind`
     - `AttrTargetMask`
     - `Repeatable`
     - `AttrRetention`
     - `RawIdentifierArgs`
     - `Params`
     - `MetaRecordType`
2. **Stage 1 通用校验与求值（`AttributeResolver`）**：
   - 内建与自定义属性统一走路径解析、`target` 掩码检查、`repeatable` 检查；
   - 复用函数实参匹配器完成位置 / 命名实参绑定与默认值补全；
   - 由 `ComptimeEvaluator` 将全部实参求值为 `ConstValId` 并产出 `AppliedAttribute`；
   - 仅内置 `#[allow(...)]` 等 Lint 属性开启 `RawIdentifierArgs` 走专用 Lint 名称解析，不污染全局命名空间；
   - 驱动调用 `evalDeclAttributes` 必须早于 `@decorator` 展开。
3. **Stage 2 内建语义解码（`BuiltinAttrDecoder`）**：
   - 仅对 `BuiltinKind != None` 执行互斥与上下文特例校验；
   - 解码写入紧凑强类型结构体 `DeclAttrSummary`，供下游 TypeChecker / Layout / MIR / Codegen 直接 O(1) 读取。

---

### arch-sema-comptime

**`ComptimeEvaluator` 资源配置、指针出处模型与增量缓存依赖** `[DONE]`

编译期资源限制遵循 [`ct-limits-io`](08-comptime-and-metaprog.md#ct-limits-io)。以下三项是计划加入 [`config.def`](../../src/include/ink/core/config/config.def) 的配置，当前构建尚未提供。

| 计划配置项 | 限制 |
| --- | --- |
| `ComptimeMaxSteps` | 编译期解释器最大执行步数 |
| `ComptimeMaxCallDepth` | 编译期解释器最大调用深度 |
| `TemplateMaxInstantiationDepth` | [模板递归实例化](07-generics.md#gen-packs-and-value-params)的最大深度 |

- **编译期纯净求值、地址账本与按类型布局物化模型（`ComptimeAllocTable` / `ConstPtrVal` / `RuntimeTypeInfoVal`）**：对应 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)：
  - `ComptimeEvaluator` 禁止在编译期执行 `addr()` / `ptrAddr` / `ptrData` / `byteOffset` / `alignUp` / `ptrCast` / `constCast` / `fromAddr`、外部 `#[linkImport]` 调用以及解引用 `StaticGlobal` 地址；
  - 编译期执行引擎通过分配账本 `ComptimeAllocTable` 统一追踪 `ComptimeLocal` 与 `ComptimeHeap`（涵盖单对象 `new` / `new[ptr]` / `delete`、`(*ptr).__deinit__()`、`ptrTake`、`allocBuffer` / `freeBuffer`、`allocArray` / `freeArray`、`promoteSlice`、`IsComptimeOnly` 元素与在界 `ptr.add(i)`）：每个分配块记录 `{ElemType, Cap, InitBitmap, IsFreed}`，`new[ptr]` 将对应槽位位置 `1`，`(*ptr).__deinit__()` 与 `ptrTake(ptr)` 将对应槽位位置 `0`，`freeBuffer` 核验非平凡类型 `InitBitmap` 全 `0` 后置 `IsFreed = true`；
  - 静态符号取址表示为结构化重定位值（或在字节码 VM 求值模式下编码为带高位标签的符号句柄并反查账本）`{OriginKind, TargetId, ByteOffset}`（附带只读 / 可写来源标记），反射句柄单独表示为 `RuntimeTypeInfoVal(TypeId)`：
    - 直接可物化静态指针来源：`Null`、`StaticGlobal(DefId)`（含 `.rodata` 只读 `const` / `static const` / `#[linkImport] const` 与 `.data` / `.bss` 可写 `var` / `static var` / `#[linkImport] var`，`ByteOffset` 仅来自静态字段或定长数组常量下标投影）、`FunctionSym(DefId)` 与 `PromotedRodata`（含已提升的 `comptime const` 与静态只读切片数据）；
    - 禁止作为裸指针物化的来源：`ComptimeLocal` 与 `ComptimeHeap`（空 `mut_slice[T] {null, 0}` 直接发射静态零值；非空 `mut_slice[T]` 禁止物化）；
    - **先读取存活内存提升 `slice[T]`、后析构语句临时的物化流水线**：在顶层物化边界（早于完整初始化表达式末尾的语句级临时对象 `__deinit__`）或显式调用 `std.builtin.promoteSlice(s)` 时，物化读取器按静态类型递归读取存活编译期内存——遇到指向 `!IsFreed` 且区间 `InitBitmap` 全 `1` 的 `ComptimeLocal` / `ComptimeHeap` 的 `slice[T]`（要求 `T` 无 `HasInteriorMut` 且无用户 `__deinit__`）时，以 `(OriginAlloc, ByteOffset, TypeId, Len) -> PromotedRodata` 两阶段预留 `.rodata` 符号（自动去重共享子切片并确定性终结有向环），递归序列化全部 `len` 个元素及内嵌符号重定位；顶层物化读取完成后再执行语句级临时对象 `__deinit__` 并在求值结束点核验 `ComptimeHeap` 全部块 `IsFreed == true`；
    - 物化判定按 `OriginKind` O(1) 分发，并直接携带符号身份与 `i64` addend 供下游发射重定位（`RuntimeTypeInfoVal(TypeId)` 直接映射为 `.rodata` 静态元数据符号句柄）。
- 编译期只读文件 IO（`readFile` / `readFileBytes`，无论成功或返回 `null` 的负依赖）自动写入所属模块的外部文件依赖表，供 `.inkmeta` 增量缓存比对；具外部副作用或越出包根的 IO 需通过 `--allow-comptime-io` 显式启用，并标记模块不可直接复用纯编译缓存。

---

### arch-sema-quote-hygiene

**`quote` 词法卫生上下文表（`HygieneTable` / `HygieneId`）与阶段插值契约** `[DONE]`

对应语言规范 [`meta-quote-hygiene`](08-comptime-and-metaprog.md#meta-quote-hygiene) 与 [`meta-quote-splice`](08-comptime-and-metaprog.md#meta-quote-splice)：

- **轻量 `HygieneId` 与 Sets-of-Scopes 标记表**：
  - 每个标识符与声明节点仅附加 32 位整数 `HygieneId`，索引至 `SemaSession` 维护的紧凑只增表 `HygieneTable`（不复制符号表快照，不做字符串改名）。
  - 每个词法块 / 模块作用域分配唯一作用域标记 `ScopeMark`，每次 `quote` 构造或 `@decorator` 展开额外分配唯一 `ExpansionMark`；每条 `HygieneEntry` 记录 `{OriginModule, Marks, IsCallSite}`，其中 `Marks` 为该语法节点所属词法作用域标记与展开标记的集合（**普通源码与 `quote` 模板均携带各自词法作用域标记，杜绝普通源码标记集为空导致的误匹配**）。
  - 本层模板新生成的普通裸符号引用、模块/类型顶层默认或显式 `private` 辅助声明以及函数体/块内静态局部声明，分配 `DefinitionSite` 条目（`IsCallSite = false`，携带模板起源作用域标记与本次 `ExpansionMark`）；
  - 依据 [`meta-quote-hygiene`](08-comptime-and-metaprog.md#meta-quote-hygiene) 采用展开点可见性的节点——包括经 `$#(Expr)` 拼接的 `DeclName` / `BindingName`、非限定动态符号引用、显式 `public` 静态声明（含嵌套公开成员）、`EnumCaseDecl`、`InterfaceFuncDecl`、保留协议方法（`__*__`）与兑现 `interface` 契约的方法——分配同展开的 `CallSite` 条目（`IsCallSite = true`）。
- **阶段化插值与零覆写嵌入**：
  - `ComptimeEvaluator` 复用前端 `ast::SpliceExpr` / `DynamicIdent` 的 `SubstitutionOwner` 与 `SubstitutionIndex`，仅对属于当前层 `ParsedCodeSlot::SubstitutionOwner` 的 `$(Expr)` / `$#(Expr)` 在当前求值帧求值（剥离 1 层 `$` 的多阶段转义内若嵌套了当前层 `$(Expr)` 仍按归属在当前帧求值）；
  - 嵌入子 `Code[Kind]` 时**原样保留子节点原有的 `HygieneId`**（不附加外层 `ExpansionMark`），嵌入 `type` 与可物化常量值时直接挂接已解析语义节点。
- **两段式名称查找与非闭包保证**：
  - 展开期先沿当前展开点活跃词法作用域栈由内向外查找，仅当 `Binding.Marks ⊆ Ref.Marks` 时命中（因普通源码局部绑定携带展开点函数的 `ScopeMark`，不属于外模块 `quote` 节点的 `Marks`，故既不会劫持跨模块卫生符号，又支持同函数 `quote { x }` 经外模块加工后展开回原块时精准命中 `x`）；
  - 活跃栈未命中时，`DefinitionSite` 条目跳转至 `OriginModule` 查找，`CallSite` 条目在展开点作用域与展开模块查找；跨模块成员 `private` 可见性统一按展开归属模块校验。

---

### arch-sema-hir-hooks

**模板产物与分阶段预留钩子** `[DONE]`

- **模板实例化产物**：对应 [`gen-two-phase`](07-generics.md#gen-two-phase) 与 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward)，模板实例化将类型、编译期值、参数包以及各 `forward` 形参的调用点传递模式（`MutRef` / `ConstRef` / `OwnedRvalue`）统一纳入单态化键并代入后，仅对命中分支产出独立 `HirBody`。
- **确定性 RAII 析构（`__deinit__` / `DropFlag`）、`new` / `delete`、反射表与 AOT / InkVM 桥接**：
  - **统一 RAII 清理与 `DropFlag`**：所有拥有型 RAII 对象（带 `__deinit__` 的 `struct`、`class`、`string` 与带捕获 `func(...) -> R`）在 `HIR → MIR Lowering` 阶段与 `defer` 共享同一条逆序清理路径；对条件分支部分 `move` 或部分初始化的局部绑定自动在栈上插入布尔 `DropFlag` 决定离开作用域或再赋值时是否触发析构。
  - **就地构造与内存段映射**：`#[nonmovable]` 类型的保证就地构造与纯右值返回链经隐式目标槽地址（sret）实现零搬移；含 `#[mutable]` 字段（`HasInteriorMut == true`）的运行期 `const` 全局变量强制发射至可写 `.data` 而非 `.rodata`，并对 `#[mutable]` 子区间禁用 `readonly` / 常量传播折叠；静态字符串与 `comptime` 物化 `string` 带静态只读标志发射至 `.rodata`（`__deinit__` 跳过释放）。
  - **单对象堆销毁与全程序分配器**：全程序至多允许 1 个 `#[globalAllocator]` 替换 AOT 与 InkVM 共享的进程堆分配器；`delete expr` 对 `*Base` 走虚析构槽、对 `*Interface` 走虚表 `delete_thunk`（因向上转型已绑定最派生虚表，无需再经 `data_ptr->vptr` 二次间接）并归还进程堆；显式 `(*ptr).__deinit__()` 仅触发析构链（`*Interface` 经 `drop_in_place` 槽）而不释放内存；带捕获 `func(...) -> R` 经环境析构桩销毁捕获成员并释放堆环境。
  - **静态反射表与符号重定位**：标注 `#[reflect]` 类型的 `.rodata` 元数据表在 `HIR → MIR Lowering` 阶段发射；`runtimeTypeInfo` / `runtimeTypeOf` / `runtimeSizeOf` / `runtimeAlignOf` 降低为 `.rodata` 句柄加载或 vtable 头部读取；物化初值中的 `StaticGlobal(DefId, ByteOffset)`、`PromotedRodata`、`RuntimeTypeInfoVal(TypeId)` 与 `FunctionSym(DefId)` 降低为后端 `MachineGlobalRelocation`（保留 `i64` addend）。
  - **AOT / InkVM 同构桥接**：对应 [`ffi-aot-vm-boundary`](09-layout-and-ffi.md#ffi-aot-vm-boundary)，两者共享目标 ABI 二进制布局、统一进程堆分配器、不可搬迁的只读/虚表地址页与轻量调用/析构适配桩。
- **经典 `for`、`switch` 与 `#[noreturn]` 降低约束**：
  - 对应 [`flow-for-classic`](05-expressions-and-flow.md#flow-for-classic)，必须保留独立步进块以保证 `continue` 在当轮 `defer` 与局部析构后执行 `step`；
  - 对应 [`flow-switch`](05-expressions-and-flow.md#flow-switch)，离散整型 / `char` / `enum` / `bool` 降低为原生多路分支指令（跳转表 / 二分查找）并保留分支块独立的 LIFO 清理边界，`string` 按长度与内容比较降低；
  - 对应 [`flow-noreturn`](05-expressions-and-flow.md#flow-noreturn)，对 `#[noreturn]` 函数发射不可返回属性，并在无条件直接调用以及 `orelse` 右侧、`IfExpr` 静态发散分支的基本块末尾发射 `unreachable` 终结指令（发散分支不向表达式求值汇合块传递值）。
- **构造期与析构期虚表对称切换**：对应 [`init-definite`](04-calls-and-lifecycle.md#init-definite) 与 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)，派生类指定 `__init__` 在 `super(...)` 后保持基类虚表，在每条路径完成本级必需字段初始化的就绪点写入本级 `vptr`；派生类 `__deinit__` 在析构本级字段后、调用基类 `__deinit__` 前逐层回退 `vptr`。
- **流敏感状态（`FlowState`）通道**：对应 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move)、[`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward)、[`init-definite`](04-calls-and-lifecycle.md#init-definite) 与 [`drop-order`](04-calls-and-lifecycle.md#drop-order)，跟踪已移出（Moved-From / Maybe-Moved）、构造与延迟确定性初始化、`DropFlag` 需求及活跃 `defer` 移动冲突检查。
- **预留特性占位钩子**：
  - **[`try`](README.md#reserved-try)** 在 Phase 1–7 保留独立的 Sema 接口，处理语义待 Phase 8 确定。
  - **`yield`（[`reserved-yield`](README.md#reserved-yield)）**：Phase 1–7 在 Sema 中统一报 `NotYetImplemented`，待 MIR 层就绪后接入状态机切分。

---

### arch-sema-target

**目标平台与底层运行期错误映射** `[DONE]`

- **目标平台与底层查询接口**：
  - `isize` / `usize` 位宽由 `TargetContext::pointerWidth()` 提供；
  - 阶段 0 环境路径（`target.os` / `target.arch` / `target.backend` / `target.pointerWidth` / `target.byteOrder`）对齐自有类型 `ink::target::TargetContext`（将执行后端 `ExecutionBackend::AOT` / `InkVM` 与 `TargetArch` / `TargetOS` 正交解耦，保证 InkVM 与 AOT 目标 ABI 布局一致）；
  - 数据/函数指针宽度、C `int` 位宽（`cIntBitWidth()` / `cIntByteWidth()`）、标量对齐、最大支持对齐上限（`maxAlignment()`）及尾部填充规则由 `TargetContext` 统一查询。
- **目标调用约定与 C 变参降低**：
  - [`ffi-c-variadic`](09-layout-and-ffi.md#ffi-c-variadic) 规定的 C 变参默认参数提升在降低阶段于 `call` 前生成显式数值扩展指令；
  - 两阶段校验在语言层合法 ABI 名称校验通过后，由 Sema 经 `TargetContext` 查询 `isVariadicCapableCallingConvention(...)`、`supportsCallingConvention(...)`、`supportsCVariadic()` 与 `supportsVariadicCallingConvention(...)`（基于 **`arch()`、`os()` 与 `backend()`**），对当前编译目标或执行后端不支持的调用约定与 C 变参直接报编译错误；后端降低阶段（含 `emitInkVMMachineModule` 与 `InkVMTargetLowering`）同样显式校验并拒绝不受支持的调用约定与变参降低，禁止静默降级。
- **运行期陷阱与底层指令映射**：
  - 整型除零陷阱、数组/切片越界陷阱与 `checkCast` 失败陷阱在 InkVM 后端统一映射为 `VMExecutionFailed`；
  - `cast` 浮点到整型饱和截断对齐 `F64tosi64rr` / `F64toui64rr`，向零截断除余对齐 `sdiv64rrr` / `srem64rrr`，IEEE 754 比较对齐 `fcmp64o*` / `fcmp64une`。
