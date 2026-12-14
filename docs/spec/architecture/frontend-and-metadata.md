# 前端架构与跨语言 `.inkmeta` 元数据契约 `[OPEN]`

本册属于编译器内部架构层（`architecture/`），定义双语言模式下的共享前端流水线、统一 `.inkmeta` 跨语言元数据 Schema，以及单向包依赖下的 `SemaSession` 与 `QueryEngine` 契约。

- **前置参考**：[00-dual-language-charter.md](../00-dual-language-charter.md)、[../grammar/README.md](../grammar/README.md)、[../interop/01-type-projection-and-abi.md](../interop/01-type-projection-and-abi.md)

---

### arch-dual-frontend

**双模式共享前端（Shared Lexer / Preprocessor / Parameterized Parser）** `[OPEN]`

- Layer 0 词法分析器与 Layer 1 预处理器对 `Ink-Sys` 与 `Ink-Script` **完全统一**，不依赖包模式；
- Layer 2 Parser 与 AST 按 `LanguageMode::Sys | LanguageMode::Script` 参数化运行：共享绝大部分解析逻辑与 AST 节点，仅在类型前缀（`*T`/`&T`）、`template`/`where`/参数包、`comptime`、`quote`/`$(...)`/`@decorator`、`union`、C ABI 变参 vs `Ink-Script` 末尾 `Span[T]` 变参与模式诊断上按当前包模式分支；
  - `Ink-Script` 模式下 Parser 直接拒绝 `comptime`/`template`/`union`/`where`/`quote`/`decorator` 与 `$`/`@` 及各类参数包展开槽位，Sema 明确拒绝 `#[abi]`/`#[repr]`/`#[packed]`/`#[linkImport]`/`#[linkExport]`/`#[tag]` 等 `Ink-Sys` 专属属性及非法变参展开，且不存在代码生成元编程展开通道。
- 待细化：统一 `ASTContext` 节点分类与 `FrontendDependencyBoundaryTest` 模块边界约束。

---

### arch-inkmeta-schema

**跨语言二进制元数据（`.inkmeta`）Schema** `[OPEN]`

`.inkmeta` 是实现“0 胶水代码 + 编译期偏移直读”的唯一跨包信息载体，须至少包含：
1. 包头信息：包身份、`LanguageMode`（`Sys` / `Script`）、`TargetContext` ABI 指纹、依赖包哈希；
2. 符号导出表：稳定跨模块 `DefId`、可见性、函数签名与调用 ABI、**跨界投影资格标记**（可投影 / 屏蔽及屏蔽原因，含纯值类实例方法是否写入 `self` 的静态只读校验标记）；
3. **精确物理布局表**：每个导出 `class` / `enum` 的目标平台 `size`、`align`、vptr 偏移（如有）、每个实例字段的精确字节偏移、是否平凡可拷贝，以及 `__deinit__` 符号索引；
4. 泛型模板体与包级非重叠 `extend` 接口实现表，供跨包单态化与接口查询复用。
- 待细化：`.inkmeta` 版本兼容性与增量缓存外部文件依赖追踪。

---

### arch-sema-query-boundary

**单向包依赖下的 `SemaSession` 与 `QueryEngine`** `[OPEN]`

- `Ink-Sys` 包编译时，仅加载上游 `Ink-Sys` 包的 `.inkmeta`，禁止解析任何 `Ink-Script` 包；
- `Ink-Script` 包编译时，可同时加载上游 `Ink-Script` 包与 `Ink-Sys` 包的 `.inkmeta`；导入 `Ink-Sys` 符号时由 `InteropProjectionResolver` 按 [`xop-type-projection-matrix`](../interop/01-type-projection-and-abi.md#xop-type-projection-matrix) 实时投影为 `Ink-Script` 语义类型（不可投影符号登记为 `BlockedInteropSymbol` 以产出精确诊断）；
- 待细化：包级接口一致性索引，以及 `Ink-Sys` 专属 `ComptimeEvaluator` 求值器与 `HygieneTable` 卫生展开表架构（`Ink-Script` 仅需极轻量的常量属性求值器处理运行期 Tag 与内置属性，无需 `quote` 卫生展开流水线）。
