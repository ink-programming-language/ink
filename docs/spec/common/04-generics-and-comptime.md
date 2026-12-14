# 04. 泛型、编译期求值与元编程 `[OPEN]`

本册属于公共核心层（`common/`），定义两门语言共享的阶段 0 预处理条件（`#if`）、泛型实参消费（`Name[Args]`）与声明式属性（`#[...]` / `AttributeDecl`），以及在 `Ink-Sys` 视图中开放的模板泛型（`template[...]` / `where` / 参数包）、`comptime` 求值与 `quote` / `$(...)` / `@decorator` 卫生代码生成元编程语义（注：`Ink-Script` 仅消费泛型实参并使用声明式 `#[attribute]` 与运行期 Tag，不提供 `template[...]`、`comptime`、`quote`、`$(...)` 及 `@decorator`）。

- **相关文法**：[../grammar/preprocessor-rules.bnf](../grammar/preprocessor-rules.bnf)、[../grammar/common.bnf](../grammar/common.bnf)、[../grammar/sys.bnf](../grammar/sys.bnf)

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

- 待细化：`comptime` 常量与局部绑定（无 `var`/`const` 关键字）/`comptime func`/`if`/`match`/`for`、`comptime(expr)`、`typeof(expr)`、`IsComptimeOnly` 传染规则、资源步数/深度限制、编译期只读 IO 边界，以及结果物化至 `.rodata` 的规则（完整 `comptime` 求值器与代码生成元编程均仅开放于 `Ink-Sys` 模式）。

---

### ct-meta-attr-quote

**声明式属性（`#[...]`）与 `Ink-Sys` 专属 `@decorator` / `quote` 卫生展开** `[OPEN]`

- **双模式分工**：
  - **共享声明式属性（`#[...]` / `AttributeDecl`）**：`Ink-Sys` 与 `Ink-Script` 共享属性语法与统一实参校验；`Ink-Script` 仅允许使用脚本侧合法内置属性（`#[override]`、`#[final]`、`#[reflect]`、`#[inline]`、`#[cold]`、`#[deprecated]`、`#[allow(...)]`、`#[init]` 及控制流提示）与 `retention = AttrRetention.Runtime` 运行期 Tag 自定义属性，语义层明确拒绝 `#[abi]`、`#[repr]`、`#[packed]`、`#[linkImport]`、`#[linkExport]`、`#[tag]` 等 `Ink-Sys` 专属属性以及含 `IsComptimeOnly` / 变参形参的属性声明；
  - **`Ink-Sys` 专属代码生成元编程**：`decorator` 声明与 `@decorator` 挂载（仅修饰顶层/成员/接口声明及局部函数/类型/别名，不修饰 `LocalVarDecl`）、`quote[CodeKind]`、`$(Expr)` / `${ ... }` 词法卫生（`HygieneId`）以及编译期反射 `typeInfo(T)` 仅归属 `Ink-Sys`，`Ink-Script` 无编译期代码生成元编程，杜绝展开代码绕过脚本模式检查。
- 待细化：内置属性与自定义 `attribute` 统一模型、`Ink-Sys` `decorator` 展开顺序与槽位、`quote` 词法卫生规则及运行期 `#[reflect]` 差异边界。
