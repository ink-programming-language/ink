# `ink::inkmeta` 包级语义元数据与二进制容器

- **源码路径**：`src/include/ink/inkmeta/`、`src/lib/inkmeta/`
- **诊断域预留**：`core::DiagnosticDomain::InkMeta = 0x06`（`"INK-M"`），见 [`sema/diagnostics.md`](../sema/diagnostics.md#arch-sema-diagnostics)

| 文档 | 内容与定位 |
| --- | --- |
| [`schema.md`](schema.md) | 记录字段、跨包身份、模板与求值体、[协程声明](schema.md#arch-inkmeta-async)、[调用 ABI 版本](schema.md#arch-inkmeta-call-abi)、[链接核验](schema.md#arch-inkmeta-link)、[发行包特性](schema.md#arch-inkmeta-feature-variant)、[代际发布](schema.md#arch-inkmeta-publication)、[缓存复验与接口](schema.md#arch-inkmeta-reuse) |
| [`format.md`](format.md) | 文件布局、分区与记录编号、[v1 正文编码](format.md#arch-inkmeta-wire)、容器读写器与诊断 |

---

### arch-inkmeta

**独立编译、按需查询与序列化架构** `[DONE]`

编译包 B 时，[`sema::ModuleInterface`](../sema/session.md#arch-sema-session)（由 [`InkMetaModuleProvider`](schema.md#arch-inkmeta-reuse) 实现）经 [`PackageStoreRegistry`](schema.md#arch-inkmeta-reuse) 按模块查询依赖包 A 的 `.inkmeta`。源码模块和元数据模块向 Sema 提供完全相同的查询结果类型，且保持严格的单向依赖：`ink::sema` 不依赖 `ink::inkmeta`，`ink::inkmeta` 消费 [`SemaSession`](../sema/session.md#arch-sema-session) 持久化语义表，并复用 [`sema::SymbolMangler`](../sema/types.md#arch-sema-mangler) 和[外部符号检查](../sema/emission.md#arch-sema-link-symbols)，不反向依赖 `ink::codegen`。B 按需读取声明签名、布局、虚表/接口表、模板 AST 骨架、可求值 HIR 函数体和元编程代码片段，无需合并 A 的完整语法树。机器码执行能力见[代码生成总览](../codegen/README.md#arch-codegen)。

同一套记录支持[增量编译缓存与独立无源码发行](schema.md#arch-inkmeta-reuse)两种使用方式。增量编译按细粒度版本与依赖图判断哪些查询可以复用；独立发行时导入方在没有 A 源码的情况下完整恢复模块接口、跨包 `comptime` 求值能力、模板实例化环境与[跨文件诊断的行号和字节列](schema.md#arch-inkmeta-fragments)。包边界见 [`basic-module-cycle`](../../semantic/01-basic-concepts.md#basic-module-cycle)，会话内身份与查询职责见 [`arch-sema-session`](../sema/session.md#arch-sema-session)。本文描述目标架构设计，当前实现进度见[项目说明](../../../README.md)。

假定包 A 中的 `a.math` 公开了下列声明，包 B 中的模块写了 `import a.math as m;`。下表列出索引就绪后各项查询读取的主要记录，实际加载范围还包括它们引用的依赖。

| B 中的使用 | 从 A 读取 | B 本次完成的工作 |
| --- | --- | --- |
| 在运行期调用无默认参数的普通函数 `m.add(1, 2)` | `NameBucket`、`DeclHeader`、`SignatureDetail`、相关属性与 `RuntimeSymbol` | 决议重载并引用已编译符号，无需解码 `add` 的 `CheckedHirEvalBody` |
| 在编译期调用普通函数 `comptime(m.add(1, 2))` | 上述签名记录及 `FunctionDetail.EvalBodyRef` 指向的 `CheckedHirEvalBody` | 通过 [`HirBuilder::beginDeserializedFunction` / `finishDeserializedFunction`](../hir/builder.md#arch-hir-builder) 两阶段恢复只读 `HirFuncBody`，交由 [`ComptimeEvaluator`](../sema/comptime.md#arch-sema-comptime) 直接求值 |
| 访问具体类型 `m.Point` 的字段 | `CanonicalType`、`NominalTypeDetail`、成员声明与 `ConcreteTypeLayout` | 检查访问权限，取得目标字段字节偏移 |
| 首次实例化 `m.choose[true]()` | `TemplateHeaderRecord`、定义点作用域、第一阶段绑定表及 `TemplateAstBody` | 在 B 会话中完成实参代入、展开、检查与 HIR 构建，在 B 的代码产物中按 `linkonce_odr` 发射实例代码 |
| 用 A 中的生成器构造 `Code[Kind]` | `CheckedHirEvalBody`、引用的常量值、`QuoteTemplate` / `ConstructedCodeFragment` 与 `HygieneContext` | 在当前求值上下文中执行生成器，将结果插入目标语法位置并保持原词法卫生 |
