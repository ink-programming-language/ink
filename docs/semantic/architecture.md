# `ink::semantic` 编译器内部架构契约 `[DONE]`

本文定义 `ink::semantic` 的内部设计，覆盖数据结构、查询流程、配置和预留接口。`[DONE]` 表示设计已确定。当前主干尚未实现语义分析，已提供的功能见[项目说明](../../README.md)。

外部可见的语言行为由[语义规范各分册](README.md)定义。只调整内部类或处理流程时，保留原有语言规则及编号。

---

### arch-sema-session

**`SemaSession`、`QueryEngine`、跨模块元数据与封闭式接口虚表索引** `[DONE]`

- **稳定跨模块身份**：模块导出统一以 `DefId{ModuleId, LocalIndex}` 作为稳定跨模块身份标识；`SemaSession` 按规范化全限定模块路径分配并缓存唯一 `ModuleId`，同时维护规范物理文件身份索引以拦截多路径别名指向同一源文件（对应 [`basic-module-path`](01-basic-concepts.md#basic-module-path)）。
- **增量元数据复用**：支持通过 `ModuleInterface` 与 `.inkmeta` 缓存直接导入已编译模块的语义元数据（含泛型模板体，供跨包单态化使用），无需重跑被导入模块的词法与语法阶段。
- **循环模块组（SCC）**：同包模块循环 `import`（对应 [`basic-module-cycle`](01-basic-concepts.md#basic-module-cycle)）在 `SemaSession` 中将强连通分量（SCC）交由 `QueryEngine` 联合解析。
- **封闭式运行期接口与虚表索引**按 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)、[`iface-class-ref-self`](06-oop-and-interfaces.md#iface-class-ref-self) 与 [`iface-disambig`](06-oop-and-interfaces.md#iface-disambig) 按类型局部独立构建（无需包级孤儿规则、包级一阶合一一致性求解或跨函数体前汇总，顶层、嵌套与 `LocalTypeDecl` 统一适用）：
  1. `QueryEngine` 校验每个 `interface`（含泛型接口实例化体）的父接口继承 DAG（用 `InProgress` 检测继承环），并校验接口体内仅含合法运行期实例方法（无 `Self`、无默认实参、按接口契约单次检查默认方法体），按 [`iface-disambig`](06-oop-and-interfaces.md#iface-disambig) 合并多父接口方法表并检测菱形默认冲突与不兼容签名；
  2. 对每个在主定义 `BaseClause` 中声明实现 `interface` 的 `struct` / `class` / `enum` / `union`（含 `class` 沿单继承链自动继承的全部基类接口），校验所有必需方法均以 `public` 且逐项严格一致的签名兑现；对 `class` 将所有兑现接口的方法与继承的接口默认方法并入类虚表；
  3. 在类型定义编译单元内直接为该具体类型生成**封闭静态接口表**及每个 `(T, I)` 的 `.rodata` 静态虚表（`{type_id, rtti_ptr, iface_table_ptr, size, align, drop_in_place, delete_thunk, methods...}`）并随元数据导出，支撑 AOT 与 InkVM 跨层 O(1)/定长 `is`、`dynCast`、`checkCast` 与多父接口向上转型。
  4. 纯方法扩展 `extend TargetType { ... }` 按 [`extend-template-params`](06-oop-and-interfaces.md#extend-template-params) 与 [`extend-methods`](06-oop-and-interfaces.md#extend-methods) 仅登记于其定义模块的导入级扩展表中（随显式 `import` 或 `std.core` Prelude 生效），不参与接口表构建。
- **循环依赖检测**由 `QueryEngine` 维护 `InProgress` 状态，覆盖编译期值、运行期全局变量与静态字段的静态初始化器、类型定义和元编程展开。检测到循环时按 [`basic-decl-order`](01-basic-concepts.md#basic-decl-order) 和 [`meta-expand-order`](08-comptime-and-metaprog.md#meta-expand-order) 报编译错误。
- **全局变量与静态字段**采用两类独立查询，见 [`basic-global-init`](01-basic-concepts.md#basic-global-init)。
  - `GlobalDeclType(G)` 只求值 `TypedVarBinding` 要求的显式类型标注 `: Type`，不触发初值查询。
  - `GlobalInitValue(G)` 求值静态初值。若初始化器只通过 `&G` 取符号地址，不在编译期解引用，则对目标仅查询 `GlobalDeclType(G)`。
  - 声明类型无环时允许符号地址互指。初值按值依赖环、声明类型求值环（如 `typeof` 或 `using` 互指）以及类型与初值的交叉依赖环仍须报告。

---

### arch-sema-core-items

**`std.core` 语言项绑定、自举与语法脱糖管线** `[DONE]`

对应语言规范 [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin)、[`type-builtin-range`](02-types-and-conversions.md#type-builtin-range)、[`type-stdlib-bridge`](02-types-and-conversions.md#type-stdlib-bridge)、[`op-builtin-eq-string`](05-expressions-and-flow.md#op-builtin-eq-string)、[`op-collection-literal`](05-expressions-and-flow.md#op-collection-literal) 与 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in)，`ink::semantic` 通过轻量的已知语言项映射表将语法脱糖解耦至零依赖核心包 `std.core` 的 Ink 源码实现：

- **已知语言项表（`WellKnownItems`）**：`SemaSession` 维护 `WellKnownItemKind -> DefId` 映射表，记录语法脱糖与标准库桥接所需的 `std.core` 声明（包括 `Range` 6 族结构体与 `swap` 交换原语；其中 `swap`、`allocBuffer` / `freeBuffer` 等底层内存操作由受限编译器内建原语支撑以同时在运行期与 `comptime` 可用；内置类型的 `toString`、`__iter__` / `__iter_ref__` / `__iter_mut__` 随 `std.core` 隐式 Prelude 扩展自动可见，无需名义协议接口锚定），以及可选的上层标准库默认字典桥接项（`DefaultMap`，即上层标准库 `Map[K, V]`，仅在加载上层标准库时绑定；未加载时仅当源码触发无期望类型默认字典绑定才报告缺失诊断，不影响自定义字典字面量协议期望类型）。
- **核心包绑定与自举（Bootstrap）**：
  - 编译 `std.core` 自身时，驱动开启内部构建模式（如 `--building-core`，关闭外部 `std.core` 自动加载）；Sema 按编译器内部语言项绑定（受限内部语言项属性或固定知名路径，不作为用户公开属性暴露）收集并校验各语言项的声明与签名契约，随后将 `WellKnownItemKind -> DefId` 表与泛型模板体一并写入 `std.core` 元数据（`.inkmeta`）；
  - 编译普通包时，`SemaSession` 默认自动加载随工具链分发的 `std.core` 元数据，恢复 `WellKnownItems` 与隐式 Prelude；在显式无核心包模式（如极简前端单测）下，仅当源码触发对应语法脱糖且缺失所需语言项时报告明确诊断错误。
- **Sema 脱糖与 Codegen 解耦**：Sema 阶段查询 `WellKnownItems` 与结构化协议方法，将 `RangeExpr`、`for-in`、非 `string` 右操作数的 `string + rhs` / `string += rhs` 拼接以及目标为协议集合的 `CollectionLiteral` 解析并脱糖为常规结构体构造、普通成员方法调用（`rhs.toString()`、`__iter__` / `__next__`、`__list_builder__` / `__list_push__` / `__list_finish__`、`__map_builder__` / `__map_insert__` / `__map_finish__`）及 `for-in` 展开循环（HIR）。后续单态化、`ComptimeEvaluator` 编译期求值、MIR / IR 降低及 VM 链接完全复用普通 Ink 函数管线；优化或 lowering 阶段可按 `DefId` 可选识别已知核心实现以直接内联为计数循环或快速格式化路径，并在满足运行期 as-if 语义时将协议字面量中连续的纯常量项合并为 `.rodata` 常量表循环插入以控制代码体积。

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

- **编译期纯净求值与符号重定位模型（`ConstPtrVal` / `RuntimeTypeInfoVal`）**：对应 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)，`ComptimeEvaluator` 禁止在编译期执行底层裸指针算术/强转与外部 FFI（无 `byteOffset` / `alignUp` / `ptrCast` / `constCast` / `fromAddr` / `ptrAddr` / `ptrData`、无外部 `#[linkImport]` 调用、禁止解引用 `StaticGlobal` 静态符号地址），同时允许在受控解释器内存模型内对 `ComptimeLocal` 与 `ComptimeHeap`（含 `new` / `new[ptr]` / `delete`、`(*ptr).__deinit__()`、`allocBuffer` / `freeBuffer`、`IsComptimeOnly` 元素与在界类型化 `ptr.add(i)`）执行逐槽位初始化态与边界校验的解引用；静态符号取址 `&Global` 表示为结构化符号重定位值 `{OriginKind, TargetId, ByteOffset}`（附带只读 / 可写来源标记），反射句柄单独表示为 `RuntimeTypeInfoVal(TypeId)`：
  - 可物化静态来源：`Null`、`StaticGlobal(DefId)`（含 `.rodata` 只读 `const` / `static const` / `#[linkImport] const` 与 `.data` / `.bss` 可写 `var` / `static var` / `#[linkImport] var`，`ByteOffset` 仅来自静态字段或定长数组常量下标投影）、`FunctionSym(DefId)` 与 `PromotedRodata`；
  - 禁止物化来源：`ComptimeLocal` 与 `ComptimeHeap`；
  - 物化判定按 `OriginKind` O(1) 分发，并直接携带符号身份与 `i64` addend 供下游发射重定位（`RuntimeTypeInfoVal(TypeId)` 直接映射为 `.rodata` 静态元数据符号句柄）。
- 编译期只读文件 IO（如 `readFile(path)`）自动写入所属模块的外部文件依赖表，供 `.inkmeta` 增量缓存比对文件哈希；具外部副作用的 IO 需通过 `--allow-comptime-io` 等显式选项启用，并标记模块不可直接复用纯编译缓存。

---

### arch-sema-quote-hygiene

**`quote` 词法卫生上下文表（`HygieneTable` / `HygieneId`）与阶段插值契约** `[DONE]`

对应语言规范 [`meta-quote-hygiene`](08-comptime-and-metaprog.md#meta-quote-hygiene) 与 [`meta-quote-splice`](08-comptime-and-metaprog.md#meta-quote-splice)：

- **轻量 `HygieneId` 与双模式展开条目**：`Code[Kind]` 中的标识符与声明节点仅附加单个 32 位整数 `HygieneId`（普通源码默认为 `0`），索引至 `SemaSession` 维护的紧凑只增表 `HygieneTable`，不按 Token 复制符号表快照，也不做字符串后缀改名。每次 `quote` 构造或装饰器展开分配 1 个共享的唯一 `ExpansionMark`（关联本次展开的 `OriginModule` 与外层活跃词法块标记集合 `ScopeMarks`），并按需为同一次展开提供 `DefinitionSite`（`IsCallSite = false`）与 `CallSite`（`IsCallSite = true`）两种绑定模式对应的不同 `HygieneId`（共享同一 `ExpansionMark` 的成对 `HygieneEntry`）：
  - 本层模板新生成的普通裸符号引用、顶层默认 `private` 静态辅助声明以及函数体 / 语句块内静态局部声明，默认赋予 `DefinitionSite` `HygieneId`；
  - 依据 [`meta-quote-hygiene`](08-comptime-and-metaprog.md#meta-quote-hygiene) 采用展开点可见性或显式打破卫生的节点——包括经 `$#(Expr)`（`DynamicIdent`）动态拼接的 `DeclName` / `BindingName`、非限定动态符号引用（表达式位 `$#(name)` 与 `NamedType` 起始段 `$#(typeName)`）、`CodeKind.Decl` / `TypeMember` / `InterfaceMember` 顶层显式 `public` 静态声明、`EnumCaseDecl`、保留协议方法（`__*__`）与类型主定义中兑现 `interface` 契约的方法——则赋予同展开共享 `ExpansionMark` 的 `CallSite` `HygieneId`（独立 `CodeKind.TypeMember` 模板中兑现接口契约的方法若构造期尚未知目标接口，则在展开登记至目标类型主定义时转为同展开的 `CallSite` `HygieneId`）。
- **阶段化插值与零覆写嵌入**：`ComptimeEvaluator` 复用前端 `ast::SpliceExpr`（及 `DynamicIdent`）的 `SubstitutionOwner` 与 `SubstitutionIndex`，每次 `parseCodeSlot` 展开均从 `ASTContext` 分配唯一的绝对归属标识 `ParsedCodeSlot::SubstitutionOwner`，在构造期仅对满足 `Splice.belongsToQuoteOwner(Slot.SubstitutionOwner)` 的当前层 Quote 插值表达式（`$(Expr)` / `$#(Expr)`）于当前求值帧求值（既避免把 `SubstitutionOwner == InvalidSubstitutionOwner` 的普通展开点插值——例如 `$$(Expr)` / `$$#(Expr)` 剥离一层 `$` 后的展开点插值——误作当前层构造期插值，又在多层嵌套 `quote` 与内嵌 `QuoteExpr` 重放时保持绝对归属一致，无需任何 AST 阶段移位重写）；嵌入子 `Code[Kind]` 时**原样保留子节点原有的 `HygieneId`**，仅对本层模板新生成的节点按上述规则赋予本次展开的 `DefinitionSite` 或 `CallSite` `HygieneId`；嵌入 `type` 与可物化常量值时直接挂接已解析语义节点。
- **两段式名称查找与非闭包保证**：展开期名称解析仅查两处——先沿当前展开点正在编译的活跃词法作用域栈由内向外查找（仅当 `Binding.Marks ⊆ Ref.Marks` 时命中局部绑定，不跨函数访问原函数栈变量，也不误捕展开点同名局部）；活跃栈未命中时，`DefinitionSite` 条目（`IsCallSite == false`）跳至 `HygieneEntry.OriginModule` 作用域查找，`CallSite` 条目（`IsCallSite == true`）则在展开点作用域与展开模块查找；跨模块成员 `private` 可见性统一按展开归属模块校验。

---

### arch-sema-hir-hooks

**模板产物与分阶段预留钩子** `[DONE]`

- **模板实例化产物**：对应 [`gen-two-phase`](07-generics.md#gen-two-phase) 与 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward)，模板实例化将类型、编译期值、参数包以及各 `forward` 形参的调用点传递模式（`MutRef` / `ConstRef` / `OwnedRvalue`）统一纳入单态化键并代入后，仅对命中分支产出独立 `HirBody`。
- **确定性 RAII 析构（`__deinit__` / `DropFlag`）、`new` / `delete`、反射表与 AOT / InkVM 统一桥接**：
  - 对应 [`mem-class-raii`](03-memory-and-ownership.md#mem-class-raii)、[`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete)、[`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move)、[`mem-raii-assign`](03-memory-and-ownership.md#mem-raii-assign)、[`place-const-value`](03-memory-and-ownership.md#place-const-value)、[`drop-order`](04-calls-and-lifecycle.md#drop-order)、[`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate) 与 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)：Ink 采用 C++ 风格确定性值/内联 RAII 与 `new` / `new[ptr]` / `delete` 手动堆与原地内存管理模型（无 GC 堆、无 StackMap / TypeMap、无写屏障，不提供内存安全保证；全程序至多允许 1 个 `#[globalAllocator]` 统一替换 AOT 与 InkVM 共享的进程堆分配器）；所有拥有型 RAII 对象（带 `__deinit__` 的 `struct`、`class`、`string` 与带捕获 `func(...) -> R`）在 `HIR → MIR Lowering` 阶段与 `defer` 共享同一条逆序清理路径，对条件分支部分 `move` 或部分初始化的局部绑定自动在栈上插入布尔 `DropFlag` 决定离开作用域或再赋值时是否触发析构；`#[nonmovable]` 类型的直接构造与纯右值返回链经隐式目标槽地址（sret）保证零搬移就地构造；含 `#[mutable]` 内部可变字段（`HasInteriorMut == true`）的运行期 `const` 全局变量强制发射至可写 `.data` 而非 `.rodata`，并对 `#[mutable]` 子区间禁用 `readonly` / 常量传播折叠；静态字符串字面量与 `comptime` 物化 `string` 带静态只读标志发射至 `.rodata`（`__deinit__` 跳过释放）；`delete expr` 对 `*Base` 经 `class` 虚表析构槽销毁派生类，对 `*Interface` 经 `.rodata` 静态虚表内嵌 `delete_thunk` 确定性销毁具体对象（非 `#[final] class` 经 `data_ptr->vptr` 虚分派）并归还统一进程堆分配器，对 `new mut_slice[T](...)` 逆序析构元素并释放堆块，带捕获 `func(...) -> R` 经环境析构桩确定性销毁捕获成员并释放堆环境；显式 `(*ptr).__deinit__()` 对具体 `*T`、`*Base` 与 `*Interface`（经虚表 `drop_in_place` 槽）均仅触发析构链而不释放内存；
  - 对应 [`reflect-runtime`](08-comptime-and-metaprog.md#reflect-runtime) 与 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)：标注 `#[reflect]` 类型的静态元数据表（含字段/方法表、读写/调用 thunk 与运行期 Tag 表）在 `HIR → MIR Lowering` 阶段发射至 `.rodata`（Sema / `ComptimeEvaluator` 无需提前布局发射其字节内容）；`runtimeTypeInfo(T)`、`runtimeTypeOf(obj)`、`runtimeSizeOf(obj)` 与 `runtimeAlignOf(obj)` 原语同步降低为 `.rodata` `RuntimeTypeInfo` 句柄加载或 vtable 头部槽位读取，物化初值中的 `StaticGlobal(DefId, ByteOffset)`、`RuntimeTypeInfoVal(TypeId)` 与 `FunctionSym(DefId)` 常量则直接降低为静态数据段中的符号重定位记录（对应后端 `MachineGlobalRelocation`，完整保留 `i64` addend）；
  - 对应 [`ffi-aot-vm-boundary`](09-layout-and-ffi.md#ffi-aot-vm-boundary)：AOT 编译模块与 InkVM 解释执行模块共享完全一致的目标 ABI 二进制内存布局、统一进程堆分配器（支撑跨层 `new` / `delete` 与 RAII 析构）、不可搬迁的模块只读/虚表地址页与轻量调用 / 析构适配桩（trampoline）。
- **经典 `for` 循环、`switch` 与 `#[noreturn]` 降低约束**：
  - 对应 [`flow-for-classic`](05-expressions-and-flow.md#flow-for-classic)，语义降低与代码生成不得将 `for (init; cond; step) { body }` 简单脱糖为 `{ init; while (cond) { body; step; } }`，必须保留独立的步进块以保证无标签及带标签 `continue` 在当轮 `Block` 的 `defer` 与局部 `__deinit__` 清理后执行 `step`；
  - 对应 [`flow-switch`](05-expressions-and-flow.md#flow-switch)，离散整型 / `char` / `enum` / `bool` 的 `switch` 直接降低为原生多路分支指令（跳转表 / 二分查找，不强制退化为线性 `if` 链），并保留各分支块独立的 LIFO `defer` / `__deinit__` 清理边界；`string` `switch` 按长度与内容比较降低；
  - 对应 [`flow-noreturn`](05-expressions-and-flow.md#flow-noreturn)，对标注 `#[noreturn]` 的函数发射不可返回属性并在直接调用点后发射 `unreachable` 终结指令。
- **构造期与析构期虚表对称切换**：对应 [`init-definite`](04-calls-and-lifecycle.md#init-definite) 与 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)，派生类指定 `__init__` 降低至 MIR / IR 时，在 `super(...)` 返回后保持直接基类虚表不变，仅在每条执行路径上完成基类及本级全部必需实例字段确定性初始化的就绪切换点发射本级虚表指针写入；对称地，派生类 `__deinit__` 在执行完本级析构体并逆序析构全部本级字段后、调用直接基类 `__deinit__` 之前，将对象虚表指针逐层回退至直接基类虚表。
- **流敏感状态（`FlowState`）预留通道**：对应 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move)、[`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward)、[`init-definite`](04-calls-and-lifecycle.md#init-definite) 与 [`drop-order`](04-calls-and-lifecycle.md#drop-order)，Sema 接口层通过 `FlowState` 跟踪已移出（Moved-From / Maybe-Moved，含 `OwnedRvalue` `forward` 形参及包元素的独立移出态）、延迟与构造期确定性初始化（含引用字段绑定状态与就绪虚表切换点）、`DropFlag` 需求及活跃 `defer` 移动冲突检查（语言已移除 Smart Cast 控制流类型收窄）。
- **预留特性占位钩子**：
  - **[`try`](README.md#reserved-try)** 在 Phase 1–7 保留独立的 Sema 接口，处理语义待 Phase 8 确定。
  - **`yield`（[`reserved-yield`](README.md#reserved-yield)）**：Phase 1–7 在 Sema 中统一报 `NotYetImplemented`，待 MIR 层就绪后接入状态机切分。

---

### arch-sema-target

**目标平台与底层运行期错误映射** `[DONE]`

- **目标指针位宽、阶段 0 环境路径、执行后端解耦与 C ABI 布局查询**：[`type-builtin-scalar`](02-types-and-conversions.md#type-builtin-scalar) 的 `isize` / `usize` 位宽由 `TargetContext::pointerWidth()` 提供；[`ct-preprocess-cond`](08-comptime-and-metaprog.md#ct-preprocess-cond) 中的阶段 0 预置枚举与 `target.os` / `target.arch` / `target.backend` / `target.pointerWidth` / `target.byteOrder` 直接对齐自有类型 `ink::target::TargetContext`（非 LLVM 类型；将执行后端 `ExecutionBackend::AOT` / `ExecutionBackend::InkVM` 与目标 CPU `TargetArch` / 宿主 `TargetOS` 正交解耦，使 InkVM 编译目标继承宿主/目标平台的 OS、Arch、位宽与数据布局对齐，保证 [`ffi-aot-vm-boundary`](09-layout-and-ffi.md#ffi-aot-vm-boundary) 同构布局一致）；[`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)、[`layout-repr-c`](09-layout-and-ffi.md#layout-repr-c)、[`layout-align`](09-layout-and-ffi.md#layout-align)、[`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag) 与 [`ffi-c-variadic`](09-layout-and-ffi.md#ffi-c-variadic) 所需的数据指针、函数指针、C `int` 位宽（`cIntBitWidth()` / `cIntByteWidth()`）、标量对齐、最大支持对齐上限（`maxAlignment()`）及尾部填充规则由 `TargetContext` 统一查询。
- **目标调用约定与 C 变参降低**：
  - [`ffi-c-variadic`](09-layout-and-ffi.md#ffi-c-variadic) 规定的 C 变参默认参数提升在降低阶段于 `call` 前生成显式数值扩展指令完成封送；
  - [`ffi-abi`](09-layout-and-ffi.md#ffi-abi) 与 [`ffi-c-variadic`](09-layout-and-ffi.md#ffi-c-variadic) 的两阶段校验在语言层合法 ABI 名称校验通过后，由 Sema 经 `TargetContext` 查询 `isVariadicCapableCallingConvention(...)`、`supportsCallingConvention(...)`、`supportsCVariadic()` 与 `supportsVariadicCallingConvention(...)`（基于 `arch()` 与 `os()`），对当前编译目标不支持的调用约定或尚未实现的 C 变参降低直接报编译错误；同时后端降低阶段（包括 `ink::backend::llvm_inkvm` 的 `emitInkVMMachineModule` 与 `InkVMTargetLowering`）亦显式校验并拒绝不受支持的调用约定与变参降低，禁止静默忽略或降级为默认调用约定。
- **运行期陷阱与底层算术/转换指令映射**：[`arith-int-div-rem`](02-types-and-conversions.md#arith-int-div-rem) 规定的运行期整型除零陷阱、[`op-indexing-slicing`](05-expressions-and-flow.md#op-indexing-slicing) 规定的数组/切片下标与范围切片越界陷阱以及 [`conv-explicit-cast`](02-types-and-conversions.md#conv-explicit-cast) 规定的 `checkCast` 运行期解包/动态转型失败陷阱，在 InkVM 后端统一映射为 `VMExecutionFailed`；[`conv-explicit-cast`](02-types-and-conversions.md#conv-explicit-cast) 的 `cast` 浮点到整型饱和截断对齐 InkVM `F64tosi64rr` / `F64toui64rr`，[`arith-int-div-rem`](02-types-and-conversions.md#arith-int-div-rem) 的向零截断除余对齐 `sdiv64rrr` / `srem64rrr`，[`arith-float`](02-types-and-conversions.md#arith-float) 的 IEEE 754 比较对齐 `fcmp64o*` / `fcmp64une`。
