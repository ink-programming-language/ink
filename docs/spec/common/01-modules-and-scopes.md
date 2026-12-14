# 01. 模块、包模式、作用域与求值顺序 `[OPEN]`

本册属于公共核心层（`common/`），定义 `Ink-Sys` 与 `Ink-Script` 完全共享的包与模块路径规则、包模式导入约束、声明位置与保留标识符、词法作用域与可见性、隐式 Prelude 以及求值顺序。

- **顶层约束**：[00-dual-language-charter.md](../00-dual-language-charter.md)（[`charter-package-mode`](../00-dual-language-charter.md#charter-package-mode)、[`charter-dependency-direction`](../00-dual-language-charter.md#charter-dependency-direction)）
- **设计约束**：本册属于 `common/`，不得反向依赖特定语言模式的内存或对象语义。

---

### core-module-path

**模块路径、物理文件唯一性与同包循环导入** `[OPEN]`

- 待细化：全限定模块路径映射规则、相对导入（`from .foo import bar;`）、多路径别名指向同一物理文件的拦截，以及同包循环 `import`（SCC）支持边界。

---

### core-package-mode-import

**包模式声明与单向跨包导入约束** `[OPEN]`

- 对应 [`charter-package-mode`](../00-dual-language-charter.md#charter-package-mode) 与 [`charter-dependency-direction`](../00-dual-language-charter.md#charter-dependency-direction)：
  - 每个 Package 声明唯一模式：`sys` 或 `script`；
  - 同模式包之间可按依赖图正常 `import`；
  - `script` 包可单向 `import` `sys` 包并消费其 `.inkmeta` 导出符号；
  - `sys` 包严格禁止静态 `import` `script` 包。
- 待细化：跨包重导出（re-export）边界与模块初始化钩子（`#[init]`）执行序。

---

### core-decl-context

**声明位置上下文与双下划线保留协议名（`__*__`）** `[OPEN]`

- 待细化：顶层声明、类型成员、接口成员与局部块各自允许的声明集合、`__init__` / `__deinit__` / 运算符协议等 `__*__` 全局保留边界，以及 `Ink-Sys` 侧声明级名称拼接 `$(Expr)` 约束。

---

### core-scopes-visibility

**词法作用域、模块级 `private` 可见性与重载共存维度** `[OPEN]`

- 待细化：默认 `private`（模块内可见）与 `public` 规则、局部遮蔽与确定性初始化、声明期函数/方法重载允许维度与禁止维度。

---

### core-prelude-reserved

**`std.builtin`、`std.core` 与隐式 Prelude 保留分级** `[OPEN]`

- 待细化：核心内建类型与原语归属（硬保留 vs 软预声明）、透明 `using` 别名与命名消歧路径、核心标准库协议（如 `Optional`、`Range`、`Iterable`、`Iterator`、`ToString` 等）在双模式下的共享层归属。

---

### core-eval-order

**表达式求值顺序与全局静态初始化规则** `[OPEN]`

- 待细化：函数实参、二元运算、赋值左右操作数的确定性求值顺序、全局/静态变量声明与静态初值环检测。
