# `ink::semantic` 编译器内部架构契约 `[DONE]`

本文档记录 `ink::semantic` 内部实现的数据结构、查询管线、配置项与阶段预留钩子。这些约定属于编译器内部设计，与对外可见的语言语义规范（`01`–`09`）解耦；重构内部 C++ 类或管线时只需同步本文件，不影响语言规则编号与契约。

- **语言规范总览**：[README.md](README.md)

---

### arch-sema-session

**`SemaSession`、`QueryEngine`、跨模块元数据与包级一致性索引** `[DONE]`

- **稳定跨模块身份**：模块导出统一以 `DefId{ModuleId, LocalIndex}` 作为稳定跨模块身份标识；`SemaSession` 按规范化全限定模块路径分配并缓存唯一 `ModuleId`，同时维护规范物理文件身份索引以拦截多路径别名指向同一源文件（对应 [`basic-module-path`](01-basic-concepts.md#basic-module-path)）。
- **增量元数据复用**：支持通过 `ModuleInterface` 与 `.inkmeta` 缓存直接导入已编译模块的语义元数据（含泛型模板体，供跨包单态化使用），无需重跑被导入模块的词法与语法阶段。
- **循环模块组（SCC）**：同包模块循环 `import`（对应 [`basic-module-cycle`](01-basic-concepts.md#basic-module-cycle)）在 `SemaSession` 中将强连通分量（SCC）交由 `QueryEngine` 联合解析。
- **包级接口实现汇总、全范围查重与特化偏序索引**：每个模块先在登记阶段仅拦截局部不可逆错误——孤儿规则违例、[`extend-template-params`](06-oop-and-interfaces.md#extend-template-params) 违例，以及同模块内完全等价的重复实现（含主定义与同模块 `extend` 重复实现同一接口），不对互不偏序的交叉重叠提前报错；同时按 [`iface-self-inheritance`](06-oop-and-interfaces.md#iface-self-inheritance) 经 `QueryEngine` 判定并缓存各 `interface` 的 `IsSelfDependent` 标记（跨接口继承链传递并受 `InProgress` 环检测保护）；在包内函数体类型检查与关联类型解析之前，每个包先完整收集其全部模块的接口实现，并与已加载上游依赖包的接口实现表合并为最终全量表，将派生 `class` 沿基类继承链获得的**非 `Self` 依赖接口**实现作为继承实现条目纳入全量查重（同时阻断 `Self` 依赖接口沿 `class` 继承链向下传递），再一次性执行全范围重复 / 精确交集特化闭合校验（含参数包且头部互不偏序时按结构互斥校验、禁止交叉重叠；地面约束求值复用 `QueryEngine` 的 `InProgress` 环检测）与严格偏序特化索引构建，随后写入包级元数据（对应 [`extend-orphan`](06-oop-and-interfaces.md#extend-orphan) 与 [`extend-specialization`](06-oop-and-interfaces.md#extend-specialization)），保证合法性严格独立于同包模块文件拆分与遍历顺序，且跨模块与跨包全局一致可见。
- **环检测状态与全局变量两层查询**：`QueryEngine` 对编译期值、运行期全局变量 / 静态字段静态初始化器（对应 [`basic-global-init`](01-basic-concepts.md#basic-global-init)）、类型定义及元编程展开维护 `InProgress` 状态，检测到环时直接报编译期循环依赖 / 循环展开错误（对应 [`basic-decl-order`](01-basic-concepts.md#basic-decl-order) 与 [`meta-expand-order`](08-comptime-and-metaprog.md#meta-expand-order)）。对运行期全局变量与类型静态字段（文法层 `TypedVarBinding` 已强制显式标注 `: Type`），`QueryEngine` 将查询拆分为**声明类型查询（`GlobalDeclType`）**与**静态初值求值查询（`GlobalInitValue`）**：`GlobalDeclType(G)` 仅求值声明的类型标注 `: Type` 而不触发 `GlobalInitValue(G)`；当初始化器仅取目标符号地址 `&G` 而不触发编译期解引用时，仅查询 `GlobalDeclType(G)`，从而在声明类型本身无循环依赖的前提下支持全局变量纯地址互指而不误报初始化环，同时精确捕获初值按值依赖环、声明类型求值环（如 `(typeof(...))` / `using` 互指）及类型表达式与初值的交叉依赖环。

---

### arch-sema-core-items

**`std.core` 语言项绑定、自举与语法脱糖管线** `[DONE]`

对应语言规范 [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin)、[`type-builtin-range`](02-types-and-conversions.md#type-builtin-range)、[`type-stdlib-bridge`](02-types-and-conversions.md#type-stdlib-bridge)、[`op-builtin-eq-string`](05-expressions-and-flow.md#op-builtin-eq-string)、[`op-collection-literal`](05-expressions-and-flow.md#op-collection-literal) 与 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in)，`ink::semantic` 通过轻量的已知语言项映射表将语法脱糖解耦至零依赖核心包 `std.core` 的 Ink 源码实现：

- **已知语言项表（`WellKnownItems`）**：`SemaSession` 维护 `WellKnownItemKind -> DefId` 映射表，记录语法脱糖锚定所需的 `std.core` 声明（包括 `Range` 6 族结构体、`Iterable` / `Iterator` 迭代协议接口、`FromListLiteral` / `ListLiteralBuilder` / `FromMapLiteral` / `MapLiteralBuilder` 集合字面量协议接口，以及 `ToString` 文本格式化协议接口），以及可选的上层标准库默认字典桥接项（`DefaultMap`，即上层标准库 `Map[K, V]`，仅在加载上层标准库时绑定；未加载时仅当源码触发无期望类型默认字典绑定才报告缺失诊断，不影响自定义 `FromMapLiteral` 期望类型）。
- **核心包绑定与自举（Bootstrap）**：
  - 编译 `std.core` 自身时，驱动开启内部构建模式（如 `--building-core`，关闭外部 `std.core` 自动加载）；Sema 按编译器内部语言项绑定（受限内部语言项属性或固定知名路径，不作为用户公开属性暴露）收集并校验各语言项的声明与签名契约，随后将 `WellKnownItemKind -> DefId` 表与泛型模板体一并写入 `std.core` 元数据（`.inkmeta`）；
  - 编译普通包时，`SemaSession` 默认自动加载随工具链分发的 `std.core` 元数据，恢复 `WellKnownItems`、包级接口实现表与隐式 Prelude；在显式无核心包模式（如极简前端单测）下，仅当源码触发对应语法脱糖且缺失所需语言项时报告明确诊断错误。
- **Sema 脱糖与 Codegen 解耦**：Sema 阶段查询 `WellKnownItems` 与接口实现表，将 `RangeExpr`、`for-in`、非 `string` 右操作数的 `string + rhs` / `string += rhs` 拼接以及目标为协议集合的 `CollectionLiteral` 解析并脱糖为常规结构体构造、接口限定方法调用（如 `implOf[T, std.core.ToString].toString(rhs)` 与 Builder 调用）及 `for-in` 展开循环（HIR），后续单态化、`ComptimeEvaluator` 编译期求值、MIR / IR 降低及 VM 链接完全复用普通 Ink 函数管线；优化或 lowering 阶段可按 `DefId` 可选识别已知核心实现以直接内联为计数循环或快速格式化路径，并在满足运行期 as-if 语义时将协议字面量中连续的纯常量项合并为 `.rodata` 常量表循环插入以控制代码体积。

---

### arch-sema-attr-pipeline

**属性统一注册与两阶段处理管线** `[DONE]`

对应语言规范 [`attr-model`](08-comptime-and-metaprog.md#attr-model)–[`reflect-runtime`](08-comptime-and-metaprog.md#reflect-runtime)，`ink::semantic` 内部采用统一数据模型与两阶段处理：

1. **统一注册（`AttributeDef`）**：
   - 14 个编译器内置属性在 `SemaContext` 启动时注册到内建虚拟模块 `std.builtin` 并导入隐式 Prelude；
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

对应语言规范 [`ct-limits-io`](08-comptime-and-metaprog.md#ct-limits-io) 与 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)：

- 在 `src/include/ink/core/config/config.def` 中统一配置编译期解释器与模板实例化硬上限：
  - `ComptimeMaxSteps`：最大执行步数；
  - `ComptimeMaxCallDepth`：最大调用深度；
  - `TemplateMaxInstantiationDepth`：最大模板递归实例化深度（对应 [`gen-packs-and-value-params`](07-generics.md#gen-packs-and-value-params)）。
- **指针出处模型（`ConstPtrVal` Provenance）**：对应 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)，`ComptimeEvaluator` 不将编译期指针表示为裸宿主机整数，而是表示为结构化三元组 `{OriginKind, TargetId, ByteOffset}`（附带只读 / 可写来源标记）：
  - 可物化静态来源：`Null`、`StaticGlobal(DefId)`（含 `.rodata` 只读 `const` / `static const` / `#[linkImport] const` 与 `.data` / `.bss` 可写 `var` / `static var` / `#[linkImport] var`）、`RuntimeTypeInfoSym(TypeId)`、`FunctionSym(DefId)` 与 `PromotedRodata`；
  - 禁止物化来源：`ComptimeLocal`、`ComptimeHeap` 与 `fromAddr(...)` 构造的 `RawAddr`；
  - 字段 / 数组元素投影、`byteOffset`、`ptrCast` 兼容类型重解释及 `constCast` 均透传 `OriginKind`、`TargetId` 与源区只读标记并累积 `ByteOffset`（校验 `[0, TargetSize]` 边界，且拦截 `.rodata` 来源经 `constCast` 提权为可变 `ptr[U]`）；物化判定只需按 `OriginKind` O(1) 分发，并直接携带符号身份与 `i64` addend 供下游发射重定位。
- 编译期只读文件 IO（如 `readFile(path)`）自动写入所属模块的外部文件依赖表，供 `.inkmeta` 增量缓存比对文件哈希；具外部副作用的 IO 需通过 `--allow-comptime-io` 等显式选项启用，并标记模块不可直接复用纯编译缓存。

---

### arch-sema-quote-hygiene

**`quote` 词法卫生上下文表（`HygieneTable` / `HygieneId`）与阶段插值契约** `[DONE]`

对应语言规范 [`meta-quote-hygiene`](08-comptime-and-metaprog.md#meta-quote-hygiene) 与 [`meta-quote-splice`](08-comptime-and-metaprog.md#meta-quote-splice)：

- **轻量 `HygieneId` 与双模式展开条目**：`Code[Kind]` 中的标识符与声明节点仅附加单个 32 位整数 `HygieneId`（普通源码默认为 `0`），索引至 `SemaSession` 维护的紧凑只增表 `HygieneTable`，不按 Token 复制符号表快照，也不做字符串后缀改名。每次 `quote` 构造或装饰器展开分配 1 个共享的唯一 `ExpansionMark`（关联本次展开的 `OriginModule` 与外层活跃词法块标记集合 `ScopeMarks`），并按需为同一次展开提供 `DefinitionSite`（`IsCallSite = false`）与 `CallSite`（`IsCallSite = true`）两种绑定模式对应的不同 `HygieneId`（共享同一 `ExpansionMark` 的成对 `HygieneEntry`）：
  - 本层模板新生成的普通裸符号引用、顶层默认 `private` 静态辅助声明以及函数体 / 语句块内静态局部声明，默认赋予 `DefinitionSite` `HygieneId`；
  - 依据 [`meta-quote-hygiene`](08-comptime-and-metaprog.md#meta-quote-hygiene) 采用展开点可见性或显式打破卫生的节点——包括动态拼接 `DeclName` / `BindingName`、`CodeKind.Decl` / `TypeMember` / `InterfaceMember` 顶层显式 `public` 静态声明、`AssocTypeDecl`、`EnumCaseDecl`、保留协议方法（`__*__`）、接口兑现方法、`callSiteIdent(name)` 与 `NamedType` 起始非限定动态段 `$(typeName)`——则赋予同展开共享 `ExpansionMark` 的 `CallSite` `HygieneId`（独立 `CodeKind.TypeMember` 模板中兑现接口协议的方法若构造期尚未知目标接口，则在展开登记至目标类型 / `extend` 时转为同展开的 `CallSite` `HygieneId`）。
- **阶段化插值与零覆写嵌入**：`ComptimeEvaluator` 复用前端 `ast::SpliceExpr` 的 `SubstitutionOwner` 与 `SubstitutionIndex`，每次 `parseCodeSlot` 展开均从 `ASTContext` 分配唯一的绝对归属标识 `ParsedCodeSlot::SubstitutionOwner`，在构造期仅对满足 `Splice.belongsToQuoteOwner(Slot.SubstitutionOwner)` 的当前层 Quote 插值表达式于当前求值帧求值（既避免把 `SubstitutionOwner == InvalidSubstitutionOwner` 的普通展开点 `SpliceExpr`——例如 `$$(Expr)` 剥离一层 `$` 后的展开点插值——误作当前层构造期插值，又在多层嵌套 `quote` 与内嵌 `QuoteExpr` 重放时保持绝对归属一致，无需任何 AST 阶段移位重写）；嵌入子 `Code[Kind]` 时**原样保留子节点原有的 `HygieneId`**，仅对本层模板新生成的节点按上述规则赋予本次展开的 `DefinitionSite` 或 `CallSite` `HygieneId`；嵌入 `type` 与可物化常量值时直接挂接已解析语义节点。
- **两段式名称查找与非闭包保证**：展开期名称解析仅查两处——先沿当前展开点正在编译的活跃词法作用域栈由内向外查找（仅当 `Binding.Marks ⊆ Ref.Marks` 时命中局部绑定，不跨函数访问原函数栈变量，也不误捕展开点同名局部）；活跃栈未命中时，`DefinitionSite` 条目（`IsCallSite == false`）跳至 `HygieneEntry.OriginModule` 作用域查找，`CallSite` 条目（`IsCallSite == true`）则在展开点作用域与展开模块查找；跨模块成员 `private` 可见性统一按展开归属模块校验。

---

### arch-sema-hir-hooks

**模板产物与分阶段预留钩子** `[DONE]`

- **模板实例化产物**：对应 [`gen-two-phase`](07-generics.md#gen-two-phase)，模板实例化将类型、编译期值与参数包统一表示为 `ConstValId` 并代入后，仅对命中分支产出独立 `HirBody`。
- **运行期反射表、静态对象头与 GC 跨界句柄内部表示**：
  - 对应 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)、[`type-builtin-runtime`](02-types-and-conversions.md#type-builtin-runtime) 与 [`mem-quadrant`](03-memory-and-ownership.md#mem-quadrant)：静态字符串字面量与 `comptime` 物化 `string` 带 `Immortal/Static` 静态只读对象头标志发射至 `.rodata`（GC 跳过搬迁与回收）；`Weak[T]` 基于运行时 Weak Handle Table 实现，`GcRoot[T]` 基于运行时 Root Table 实现；
  - 对应 [`reflect-runtime`](08-comptime-and-metaprog.md#reflect-runtime) 与 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)：标注 `#[reflect]` 类型的 `RuntimeTypeInfo` 静态常量（含字段/方法表、读写/调用 thunk 与运行期 Tag 表）在 `HIR → MIR Lowering` 阶段发射至 `.rodata`（Sema / `ComptimeEvaluator` 无需提前布局发射其字节内容）；`runtimeTypeInfo(T)` 与 `runtimeTypeOf(obj)` 原语同步降低为 `.rodata` 地址加载或 vtable 头部槽位读取，物化初值中的 `StaticGlobal(DefId, ByteOffset)`、`RuntimeTypeInfoSym(TypeId)` 与 `FunctionSym(DefId)` 常量则直接降低为静态数据段中的符号重定位记录（对应后端 `MachineGlobalRelocation`，完整保留 `i64` addend）。
- **经典 `for` 循环降低约束**：对应 [`flow-for-classic`](05-expressions-and-flow.md#flow-for-classic)，语义降低与代码生成不得将 `for (init; cond; step) { body }` 简单脱糖为 `{ init; while (cond) { body; step; } }`，必须保留独立的步进块以保证无标签及带标签 `continue` 在当轮 `Block` 的 `defer` 清理后执行 `step`。
- **Smart Cast 与过程内借用状态预留通道**：对应 [`flow-smart-cast`](05-expressions-and-flow.md#flow-smart-cast) 与 [`escape-static-checks`](03-memory-and-ownership.md#escape-static-checks)，Sema 接口层自 Phase 0 起通过 `FlowState` 预留控制流状态与过程内借用寿命传播通道。
- **预留特性占位钩子**：
  - **`try`（[`reserved-try`](README.md#reserved-try)）**：Phase 1–7 在 Sema 中保留独立占位钩子，待 Phase 8 专题拍板；
  - **`yield`（[`reserved-yield`](README.md#reserved-yield)）**：Phase 1–7 在 Sema 中统一报 `NotYetImplemented`，待 MIR 层就绪后接入状态机切分。

---

### arch-sema-target

**目标平台与底层运行期错误映射** `[DONE]`

- **目标指针位宽、阶段 0 环境路径与 C ABI 布局查询**：[`type-builtin-scalar`](02-types-and-conversions.md#type-builtin-scalar) 的 `isize` / `usize` 位宽由 `TargetContext::pointerWidth()` 提供；[`ct-preprocess-cond`](08-comptime-and-metaprog.md#ct-preprocess-cond) 中的阶段 0 预置枚举与 `target.os` / `target.arch` / `target.pointerWidth` / `target.byteOrder` 直接对齐 `ink::target::TargetContext`（`os()`、`arch()`、`pointerWidth()`、`byteOrder()`）；[`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)、[`layout-repr-c`](09-layout-and-ffi.md#layout-repr-c)、[`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag) 与 [`ffi-c-variadic`](09-layout-and-ffi.md#ffi-c-variadic) 所需的数据指针、函数指针、C `int` 位宽（`cIntBitWidth()` / `cIntByteWidth()`，用于 C ABI 默认 `enum` 整数表示与 C 变参默认整数提升）、标量对齐及尾部填充规则由 `TargetContext`（`pointerByteWidth()`、`pointerAlignment()`、`functionPointerByteWidth()`、`functionPointerAlignment()`、`integerAlignment()`、`floatAlignment()` 等）统一查询；当前 InkVM 后端对应 `TargetContext::inkVM()`（64 位小端、`TargetArch::InkVM`、`TargetOS::None`）。
- **目标调用约定、IR `CallABI` 映射与 C 变参降低**：
  - [`ffi-abi`](09-layout-and-ffi.md#ffi-abi) 的 `#[abi(...)]` 在 IR 中分别映射为：省略（默认 Ink ABI）→ `ink default`、`"C"` → `c default`、`"cdecl"` → `c cdecl`、`"stdcall"` → `c stdcall`、`"fastcall"` → `c fastcall`、`"vectorcall"` → `c vectorcall`；`FuncType` 映射至 IR `fn[<ABI Convention>](...) -> ReturnType`；
  - [`ffi-c-variadic`](09-layout-and-ffi.md#ffi-c-variadic) 规定的 C 变参默认参数提升在 MIR / IR 降低阶段于 `call` 前生成显式数值扩展指令完成封送；
  - [`ffi-abi`](09-layout-and-ffi.md#ffi-abi) 与 [`ffi-c-variadic`](09-layout-and-ffi.md#ffi-c-variadic) 的两阶段校验在语言层合法 ABI 名称校验通过后，由 Sema 经 `TargetContext` 查询 `isVariadicCapableCallingConvention(...)`、`supportsCallingConvention(...)`、`supportsCVariadic()` 与 `supportsVariadicCallingConvention(...)`（基于 `arch()` 与 `os()`），对当前编译目标不支持的调用约定或尚未实现的 C 变参降低直接报编译错误；同时后端降低阶段（包括 `ink::backend::llvm_inkvm` 的 `emitInkVMMachineModule` 与 `InkVMTargetLowering`）亦显式校验并拒绝不受支持的调用约定与变参降低，禁止静默忽略或降级为默认调用约定。
- **运行期陷阱与底层算术/转换指令映射**：[`arith-int-div-rem`](02-types-and-conversions.md#arith-int-div-rem) 规定的运行期整型除零陷阱、[`op-indexing-slicing`](05-expressions-and-flow.md#op-indexing-slicing) 规定的数组/切片下标与范围切片越界陷阱以及 [`conv-explicit-cast`](02-types-and-conversions.md#conv-explicit-cast) 规定的 `checkCast` 运行期解包/动态转型失败陷阱，在 InkVM 后端统一映射为 `VMExecutionFailed`；[`conv-explicit-cast`](02-types-and-conversions.md#conv-explicit-cast) 的 `cast` 浮点到整型饱和截断对齐 InkVM `F64tosi64rr` / `F64toui64rr`，[`arith-int-div-rem`](02-types-and-conversions.md#arith-int-div-rem) 的向零截断除余对齐 `sdiv64rrr` / `srem64rrr`，[`arith-float`](02-types-and-conversions.md#arith-float) 的 IEEE 754 比较对齐 `fcmp64o*` / `fcmp64une`。
