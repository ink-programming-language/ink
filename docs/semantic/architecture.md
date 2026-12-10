# `ink::semantic` 编译器内部架构契约 `[DONE]`

本文档记录 `ink::semantic` 内部实现的数据结构、查询管线、配置项与阶段预留钩子。这些约定属于编译器内部设计，与对外可见的语言语义规范（`01`–`09`）解耦；重构内部 C++ 类或管线时只需同步本文件，不影响语言规则编号与契约。

- **语言规范总览**：[README.md](README.md)

---

### arch-sema-session

**`SemaSession`、`QueryEngine`、跨模块元数据与包级一致性索引** `[DONE]`

- **稳定跨模块身份**：模块导出统一以 `DefId{ModuleId, LocalIndex}` 作为稳定跨模块身份标识。
- **增量元数据复用**：支持通过 `ModuleInterface` 与 `.inkmeta` 缓存直接导入已编译模块的语义元数据（含泛型模板体，供跨包单态化使用），无需重跑被导入模块的词法与语法阶段。
- **循环模块组（SCC）**：同包模块循环 `import`（对应 [`basic-module-cycle`](01-basic-concepts.md#basic-module-cycle)）在 `SemaSession` 中将强连通分量（SCC）交由 `QueryEngine` 联合解析。
- **包级接口实现汇总、全范围查重与特化偏序索引**：每个模块先在登记阶段拦截同模块重复及主定义与同模块 `extend` 的冲突；每个包在编译边界将其全部模块的接口实现汇总写入包级元数据，与已加载依赖包的接口实现表合并后执行全范围重叠冲突检测与严格偏序特化索引构建（对应 [`extend-orphan`](06-oop-and-interfaces.md#extend-orphan) 与 [`extend-specialization`](06-oop-and-interfaces.md#extend-specialization)），保证跨模块与跨包全局一致可见。
- **环检测状态**：`QueryEngine` 对编译期值、运行期全局变量 / 静态字段静态初始化器（对应 [`basic-global-init`](01-basic-concepts.md#basic-global-init)）、类型定义及元编程展开维护 `InProgress` 状态，检测到环时直接报编译期循环依赖 / 循环展开错误（对应 [`basic-decl-order`](01-basic-concepts.md#basic-decl-order) 与 [`meta-expand-order`](08-comptime-and-metaprog.md#meta-expand-order)）。

---

### arch-sema-core-items

**`std.core` 语言项绑定、自举与语法脱糖管线** `[DONE]`

对应语言规范 [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin)、[`type-builtin-range`](02-types-and-conversions.md#type-builtin-range) 与 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in)，`ink::semantic` 通过轻量的已知语言项映射表将语法脱糖解耦至零依赖核心包 `std.core` 的 Ink 源码实现：

- **已知语言项表（`WellKnownItems`）**：`SemaSession` 维护 `WellKnownItemKind -> DefId` 映射表，记录语法脱糖锚定所需的 `std.core` 声明（包括 `Range` 6 族结构体与 `Iterable` / `Iterator` 协议接口）。
- **核心包绑定与自举（Bootstrap）**：
  - 编译 `std.core` 自身时，驱动开启内部构建模式（如 `--building-core`，关闭外部 `std.core` 自动加载）；Sema 按编译器内部语言项绑定（受限内部语言项属性或固定知名路径，不作为用户公开属性暴露）收集并校验各语言项的声明与签名契约，随后将 `WellKnownItemKind -> DefId` 表与泛型模板体一并写入 `std.core` 元数据（`.inkmeta`）；
  - 编译普通包时，`SemaSession` 默认自动加载随工具链分发的 `std.core` 元数据，恢复 `WellKnownItems`、包级接口实现表与隐式 Prelude；在显式无核心包模式（如极简前端单测）下，仅当源码触发对应语法脱糖且缺失所需语言项时报告明确诊断错误。
- **Sema 脱糖与 Codegen 解耦**：Sema 阶段查询 `WellKnownItems` 与接口实现表，将 `RangeExpr` 与 `for-in` 解析并脱糖为常规结构体构造与泛型方法调用（HIR），后续单态化、MIR / IR 降低及 VM 链接完全复用普通 Ink 函数管线；优化或 lowering 阶段可按 `DefId` 可选识别已知核心实现以直接内联为计数循环。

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

**`ComptimeEvaluator` 资源配置与增量缓存依赖** `[DONE]`

对应语言规范 [`ct-limits-io`](08-comptime-and-metaprog.md#ct-limits-io)：

- 在 `src/include/ink/core/config/config.def` 中统一配置编译期解释器与模板实例化硬上限：
  - `ComptimeMaxSteps`：最大执行步数；
  - `ComptimeMaxCallDepth`：最大调用深度；
  - `TemplateMaxInstantiationDepth`：最大模板递归实例化深度（对应 [`gen-packs-and-value-params`](07-generics.md#gen-packs-and-value-params)）。
- 编译期只读文件 IO（如 `readFile(path)`）自动写入所属模块的外部文件依赖表，供 `.inkmeta` 增量缓存比对文件哈希；具外部副作用的 IO 需通过 `--allow-comptime-io` 等显式选项启用，并标记模块不可直接复用纯编译缓存。

---

### arch-sema-quote-hygiene

**`quote` 词法卫生上下文表（`HygieneTable` / `HygieneId`）与阶段插值契约** `[DONE]`

对应语言规范 [`meta-quote-hygiene`](08-comptime-and-metaprog.md#meta-quote-hygiene) 与 [`meta-quote-splice`](08-comptime-and-metaprog.md#meta-quote-splice)：

- **轻量 `HygieneId` 表示**：`Code[Kind]` 中的标识符与声明节点仅附加单个 32 位整数 `HygieneId`（普通源码默认为 `0`），索引至 `SemaSession` 维护的紧凑只增表 `HygieneTable`；每次 `quote` 构造或装饰器展开仅分配 1 条 `HygieneEntry`（记录 `OriginModule`、外层活跃词法块标记集合 `ScopeMarks`、本次展开唯一 `ExpansionMark` 与 `IsCallSite` 标志），不按 Token 复制符号表快照，也不做字符串后缀改名。
- **阶段化插值与零覆写嵌入**：`ComptimeEvaluator` 复用前端 `ast::SpliceExpr` 的 `SubstitutionIndex` 与 `SubstitutionStage`，在构造期仅对 `SubstitutionStage == 0` 的插值表达式于当前求值帧求值；嵌入子 `Code[Kind]` 时**原样保留子节点原有的 `HygieneId`**，仅对本层模板新生成的标识符赋予新 `HygieneId`；嵌入 `type` 与可物化常量值时直接挂接已解析语义节点。
- **两段式名称查找与非闭包保证**：展开期名称解析永远**只查两处**——先沿当前展开点正在编译的活跃词法作用域栈由内向外查找（仅当 `Binding.Marks ⊆ Ref.Marks` 时命中局部绑定，确保绝不跨函数访问原函数栈变量，也不误捕展开点同名局部）；活跃栈未命中时，`IsCallSite == false` 跳至 `HygieneEntry.OriginModule` 作用域查找，`IsCallSite == true`（如动态 `DeclName`、`callSiteIdent(name)`、顶层 `public` 静态声明及接口兑现方法）则在展开点作用域与展开模块查找；跨模块成员 `private` 可见性统一按展开归属模块校验。

---

### arch-sema-hir-hooks

**模板产物与分阶段预留钩子** `[DONE]`

- **模板实例化产物**：对应 [`gen-two-phase`](07-generics.md#gen-two-phase)，模板实例化将类型、编译期值与参数包统一表示为 `ConstValId` 并代入后，仅对命中分支产出独立 `HirBody`。
- **运行期反射表生成时机**：对应 [`reflect-runtime`](08-comptime-and-metaprog.md#reflect-runtime)，标注 `#[reflect]` 类型的 `RuntimeTypeInfo` 静态常量在 `HIR → MIR Lowering` 阶段发射至 `.rodata`，`runtimeTypeInfo(T)` 与 `runtimeTypeOf(obj)` 原语同步降低为 `.rodata` 地址加载或 vtable 头部槽位读取。
- **Smart Cast 预留通道**：对应 [`flow-smart-cast`](05-expressions-and-flow.md#flow-smart-cast)，Sema 接口层自 Phase 0 起通过 `FlowState` 预留控制流状态传递通道。
- **预留特性占位钩子**：
  - **`try`（[`reserved-try`](README.md#reserved-try)）**：Phase 1–7 在 Sema 中保留独立占位钩子，待 Phase 8 专题拍板；
  - **`yield`（[`reserved-yield`](README.md#reserved-yield)）**：Phase 1–7 在 Sema 中统一报 `NotYetImplemented`，待 MIR 层就绪后接入状态机切分。

---

### arch-sema-target

**目标平台与底层运行期错误映射** `[DONE]`

- **目标指针位宽与 C ABI 布局查询**：[`type-builtin-scalar`](02-types-and-conversions.md#type-builtin-scalar) 的 `isize` / `usize` 位宽由 `TargetContext::pointerWidth()` 提供；[`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)、[`layout-repr-c`](09-layout-and-ffi.md#layout-repr-c) 与 [`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag) 所需的数据指针、函数指针、C ABI 默认 `enum` 整数表示、标量对齐及尾部填充规则由 `TargetContext`（`pointerByteWidth()`、`pointerAlignment()`、`functionPointerByteWidth()`、`functionPointerAlignment()`、`integerAlignment()`、`floatAlignment()` 等）统一查询；当前 InkVM 后端固定对应 64 位目标（`PointerWidth::Bits64`）。
- **运行期陷阱与底层算术/转换指令映射**：[`arith-int-div-rem`](02-types-and-conversions.md#arith-int-div-rem) 规定的运行期整型除零陷阱与 [`op-indexing-slicing`](05-expressions-and-flow.md#op-indexing-slicing) 规定的数组/切片下标与范围切片越界陷阱，在 InkVM 后端统一映射为 `VMExecutionFailed`；[`conv-explicit-cast`](02-types-and-conversions.md#conv-explicit-cast) 的浮点到整型饱和截断直接对齐 InkVM `F64tosi64rr` / `F64toui64rr`，[`arith-float`](02-types-and-conversions.md#arith-float) 的 IEEE 754 比较对齐 `fcmp64o*` / `fcmp64une`。
