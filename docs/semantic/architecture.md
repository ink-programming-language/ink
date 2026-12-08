# `ink::semantic` 编译器内部架构契约 `[DONE]`

本文档记录 `ink::semantic` 内部实现的数据结构、查询管线、配置项与阶段预留钩子。这些约定属于编译器内部设计，与对外可见的语言语义规范（`01`–`09`）解耦；重构内部 C++ 类或管线时只需同步本文件，不影响语言规则编号与契约。

- **语言规范总览**：[README.md](README.md)

---

### arch-sema-session

**`SemaSession`、`QueryEngine` 与跨模块元数据** `[DONE]`

- **稳定跨模块身份**：模块导出统一以 `DefId{ModuleId, LocalIndex}` 作为稳定跨模块身份标识。
- **增量元数据复用**：支持通过 `ModuleInterface` 与 `.inkmeta` 缓存直接导入已编译模块的语义元数据，无需重跑被导入模块的词法与语法阶段。
- **循环模块组（SCC）**：同包模块循环 `import`（对应 [`basic-module-cycle`](01-basic-concepts.md#basic-module-cycle)）在 `SemaSession` 中将强连通分量（SCC）交由 `QueryEngine` 联合解析。
- **环检测状态**：`QueryEngine` 对编译期值、类型定义及元编程展开维护 `InProgress` 状态，检测到环时直接报编译期循环依赖 / 循环展开错误（对应 [`basic-decl-order`](01-basic-concepts.md#basic-decl-order) 与 [`meta-expand-order`](08-comptime-and-metaprog.md#meta-expand-order)）。

---

### arch-sema-attr-pipeline

**属性统一注册与两阶段处理管线** `[DONE]`

对应语言规范 [`attr-model`](08-comptime-and-metaprog.md#attr-model)–[`reflect-runtime`](08-comptime-and-metaprog.md#reflect-runtime)，`ink::semantic` 内部采用统一数据模型与两阶段处理：

1. **统一注册（`AttributeDef`）**：
   - 13 个编译器内置属性在 `SemaContext` 启动时注册到内建虚拟模块 `std.builtin` 并导入隐式 Prelude；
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

- 在 `src/include/ink/core/config/config.def` 中统一配置编译期解释器硬上限：
  - `ComptimeMaxSteps`：最大执行步数；
  - `ComptimeMaxCallDepth`：最大调用深度。
- 编译期只读文件 IO（如 `readFile(path)`）自动写入所属模块的外部文件依赖表，供 `.inkmeta` 增量缓存比对文件哈希；具外部副作用的 IO 需通过 `--allow-comptime-io` 等显式选项启用，并标记模块不可直接复用纯编译缓存。

---

### arch-sema-hir-hooks

**模板产物与分阶段预留钩子** `[DONE]`

- **模板实例化产物**：对应 [`gen-two-phase`](07-generics.md#gen-two-phase)，模板实例化将类型、编译期值与参数包统一表示为 `ConstValId` 并代入后，仅对命中分支产出独立 `HirBody`。
- **运行期反射表生成时机**：对应 [`reflect-runtime`](08-comptime-and-metaprog.md#reflect-runtime)，标注 `#[reflect]` 类型的 `RuntimeTypeInfo` 静态常量在 `HIR → MIR Lowering` 阶段发射至 `.rodata`。
- **Smart Cast 预留通道**：对应 [`flow-smart-cast`](05-expressions-and-flow.md#flow-smart-cast)，Sema 接口层自 Phase 0 起通过 `FlowState` 预留控制流状态传递通道。
- **预留特性占位钩子**：
  - **`try`（[`reserved-try`](README.md#reserved-try)）**：Phase 1–7 在 Sema 中保留独立占位钩子，待 Phase 8 专题拍板；
  - **`yield`（[`reserved-yield`](README.md#reserved-yield)）**：Phase 1–7 在 Sema 中统一报 `NotYetImplemented`，待 MIR 层就绪后接入状态机切分。

---

### arch-sema-target

**目标平台与底层运行期错误映射** `[DONE]`

- **目标指针位宽与 C ABI 布局查询**：[`type-builtin-scalar`](02-types-and-conversions.md#type-builtin-scalar) 的 `isize` / `usize` 位宽由 `TargetContext::pointerWidth()` 提供；[`layout-repr-c`](09-layout-and-ffi.md#layout-repr-c) 的 C ABI 标量对齐与尾部填充规则由 `TargetContext` 统一查询。
- **运行期整型除零陷阱映射**：[`arith-int-div-rem`](02-types-and-conversions.md#arith-int-div-rem) 规定的运行期整型除零陷阱在 InkVM 后端统一映射为 `VMExecutionFailed`。
