# 03. 表达式、可选语法糖、控制流与模式匹配 `[OPEN]`

本册属于公共核心层（`common/`），定义两门语言共享的运算符优先级、保留的 `?.` / `??` 可选语法糖协议框架、范围表达式与迭代协议、控制流、`defer` 语句框架以及模式匹配。

- **前置参考**：[00-dual-language-charter.md](../00-dual-language-charter.md)（[`charter-nullable-sugar`](../00-dual-language-charter.md#charter-nullable-sugar)）、[02-primitives-and-arith.md](02-primitives-and-arith.md)

---

### expr-precedence-ops

**运算符优先级、结合性与运算符重载协议** `[OPEN]`

- 待细化：一元、乘除、加减、移位、位运算、范围（`..` / `..=`）、空合并（`??`）、比较（含 `is`/`!is`/`in`/`!in`）、逻辑（`&&`/`||`）与复合赋值（`op=`）的优先级表、结合方向及 `__*__` 重载脱糖协议。

---

### expr-optional-sugar

**可选链 `?.` 与空合并 `??` 通用语法糖协议** `[OPEN]`

- 对应 [`charter-nullable-sugar`](../00-dual-language-charter.md#charter-nullable-sugar)：全语言已移除 `?T` 内置可空类型前缀，但保留 `?.` 与 `??` 作为纯表达层语法糖：
  - **空合并 `lhs ?? rhs`**：短路求值；若 `lhs` 为空则求值并返回 `rhs`，否则解包并返回非空值。
  - **可选链 `lhs?.member` / `lhs?.method(...)` / `lhs?.[idx]` / `lhs?.(...)`**：短路求值；若 `lhs` 为空则短路产出空结果（当结果类型为 `void` 时不包装、仅跳过调用）。
- **脱糖目标**：由各模式分册绑定具体支持的可空载体（`Ink-Sys` 的可空指针 `*T`/`*const T`、`Ink-Script` 的可空托管引用，以及双模式通用的标准库 `Optional[T]`）。
- 待细化：链式 `a?.b.c` 的短路传播边界、`Optional[T]` 的协议脱糖接口与结果类型规则。

---

### expr-range-and-iter

**范围表达式（`Range` 6 族）与 `for-in` 迭代协议** `[OPEN]`

- 待细化：`a..b`、`a..=b`、`a..`、`..b`、`..=b`、`..` 对应的 `std.core` 范围类型、`Iterable` / `Iterator` 脱糖协议，以及切片/数组下标范围界定。

---

### flow-control-and-defer

**条件分支、循环、`break`/`continue` 标签与 `defer` 延迟执行** `[OPEN]`

- **条件绑定与布尔判定（`CondHeader`）**：
  - `if`、`while` 与 `IfExpr` 的条件绑定（`CondBinding ( ',' CondBinding )* ( ';' Expr )?`）中，绑定变量保持右侧表达式原类型（不对 `Optional[T]` 等具体库类型做特化自动解包）；
  - 按声明顺序对每个 `CondBinding` 依次走内置布尔判定或类 `__bool__` 协议执行**短路判真**；若存在 `; Expr`，仅当所有前置绑定均判真后才继续求值 `;` 后的附加条件 `Expr`（整体等价于逐项绑定判真 `&& Expr`）。
- 待细化：
  - `if` / `else` 语句与表达式、`while`、`do-while`、经典 `for (init; cond; step)`（保留独立步进块以正确配合 `continue` 与 `defer`）、带标签循环跳转、以及类 `__bool__` 布尔协议完整签名与内置实现范围；
  - `defer` 全延迟求值、LIFO 逆序执行、与 `return expr;` 求值先后关系，以及禁止控制流逃逸出 `defer` 块（`Ink-Sys` 中 `defer` 与 RAII `__deinit__` 的交错顺序由 `sys/` 专门规定）。

---

### flow-match-patterns

**`match` 语句/表达式、模式语义与穷尽性检查** `[OPEN]`

- 待细化：字面量/范围/通配/绑定/路径/枚举解构/数组/元组/或模式（`|`）与守卫（`if (...)`）、穷尽性与不可达分支分析，以及控制流收窄边界。
