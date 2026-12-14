# 04. 泛型、编译期求值与元编程 `[OPEN]`

本册属于公共核心层（`common/`），定义两门语言共享的模板泛型、两阶段检查与 `where` 断言、参数包与值泛型、阶段 0 预处理条件、`comptime` 编译期求值与物化，以及属性、装饰器与 `quote` 卫生元编程框架。

- **相关文法**：[../grammar/preprocessor-rules.bnf](../grammar/preprocessor-rules.bnf)、[../grammar/common.bnf](../grammar/common.bnf)

---

### gen-templates-and-where

**`template[...]` 泛型、两阶段检查与 `where` 布尔断言** `[OPEN]`

- 待细化：模板定义期语法/非依赖检查 + 实例化期单态化检查、`where (boolExpr, ...)` 编译期布尔断言（不做蕴含偏序消歧，分支特化统一通过 `comptime if` / `comptime match` 表达）、模板递归深度上限。

---

### gen-deduction-and-packs

**泛型实参推导、值泛型参数与参数包展开** `[OPEN]`

- 待细化：位置/命名泛型实参、默认模板实参、类型与值参数包（`Ts: type...`、`Ns: usize...`）、包展开 `...` 与包下标 `Ts...[i]`。

---

### ct-preprocess-cond

**阶段 0 条件编译（`#if` / `#elif` / `#else` / `#endif`）** `[OPEN]`

- 对应 [../grammar/preprocessor-rules.bnf](../grammar/preprocessor-rules.bnf)：
  - 预置只读环境路径涵盖目标平台（`target.os`、`target.arch`、`target.pointerWidth`、`target.byteOrder`）、语言版本（`ink.version`）、构建模式与**包语言模式（`package.mode`）**等；
  - 短路求值且未命中分支不进入 Layer 2 语法解析与语义检查。
- 待细化：完整预置枚举表、查询原语与跨平台条件编写约定。

---

### ct-eval-and-materialize

**`comptime` 求值、编译期专属类型与跨期物化** `[OPEN]`

- 待细化：`comptime const`/`var`/`func`/`if`/`match`/`for`、`comptime(expr)`、`typeof(expr)`、`IsComptimeOnly` 传染规则、资源步数/深度限制、编译期只读 IO 边界，以及结果物化至 `.rodata` 的规则。

---

### ct-meta-attr-quote

**属性（`#[...]`）、装饰器（`@...`）、`quote` 卫生展开与反射** `[OPEN]`

- 待细化：内置属性与自定义 `attribute` 统一模型、`decorator` 展开顺序与槽位、`quote[CodeKind]` + `$(Expr)` / `${ ... }` 词法卫生（`HygieneId`）规则，以及编译期反射 `typeInfo(T)`（各语言模式对运行期反射和布局反射的差异能力由对应模式分册补充）。
