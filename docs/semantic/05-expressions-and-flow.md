# 05. 运算符协议、可空运算、迭代、模式匹配与控制流 `[PARTIAL]`

本册定义用户自定义类型的双下划线运算符重载协议、可空类型内建运算（`== null` / `?.` / `??`）、`for-in` 迭代器脱糖协议、模式匹配穷尽性与运行期分支表达式统一结果类型规则，以及控制流类型收窄（Smart Cast）。

- **前置参考**：[02-types-and-conversions.md](02-types-and-conversions.md)（字面量定型与隐式转换白名单）、[06-oop-and-interfaces.md](06-oop-and-interfaces.md)（`interface` 与 `extend`）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`NullCoalesceExpr`、`PostfixExpr`、`ForStmt`、`MatchStmt`、`MatchExpr`、`MatchGuard`、`IfExpr`、`Pattern`）

---

## 1. 运算符重载协议（`__*__`）

### op-protocol-table

**双下划线保留协议与脱糖规则** `[DONE]`

内置标量类型（整数、浮点、布尔等）的运算由编译器原生处理（整数规则见 [`arith-int-wrapping`](02-types-and-conversions.md#arith-int-wrapping)–[`arith-int-shift`](02-types-and-conversions.md#arith-int-shift)）；用户自定义类型（含经由 `extend` 扩展的类型）通过实现双下划线保留协议方法支持运算符重载，语义层将其脱糖为常规方法调用：

| 运算符分类 | 语法形式 | 协议方法名 | 约定说明 |
| :--- | :--- | :--- | :--- |
| 二元算术 | `+` `-` `*` `/` `%` | `__add__` `__sub__` `__mul__` `__div__` `__mod__` | 首参 `const ref self`（`class` 可用 `const ref self` 或 `self`） |
| 二元位运算 | `&` `\|` `^` `<<` `>>` | `__bitand__` `__bitor__` `__bitxor__` `__shl__` `__shr__` | 同上 |
| 一元运算 | `+a` `-a` `~a` | `__pos__` `__neg__` `__bitnot__` | 单参 `const ref self` |
| 复合赋值 | `+=` `-=` `*=` `/=` `%=` `&=` `\|=` `^=` `<<=` `>>=` | `__iadd__` `__isub__` `__imul__` ... | 优先查找原地修改版本（`ref self` / `class` 的 `self`）；未定义时自动回退为 `a = a.__op__(b)` |
| 相等比较 | `==` `!=` | `__eq__` | `!=` 自动脱糖为 `!a.__eq__(b)`；与 `null` 比较为内置规则，不调用 `__eq__` |
| 顺序比较 | `<` `<=` `>` `>=` | `__lt__` `__le__` `__gt__` `__ge__` | 四个独立协议方法，各自返回 `bool` |
| 成员包含 | `x in c` / `x !in c` | `__contains__` | `!in` 自动脱糖为 `!c.__contains__(x)` |
| 下标访问 | `a[k]` / `a[k] = v` | `__getitem__` / `__setitem__` | 读走 `__getitem__`，写走 `__setitem__` |

### op-nullable-ops

**可空类型内建运算（`== null`、`?.`、`??`）与布尔条件约束** `[DONE]`

- **嵌套可空不自动合并**：`??T` 保留两层可空包装，`null` 字面量始终代表最外层为空（单层隐式包装见 [`conv-implicit-nullable`](02-types-and-conversions.md#conv-implicit-nullable)）。
- **判空不走 `__eq__`**：`x == null` 与 `x != null` 属于内置语义规则，不要求底层类型 `T` 实现 `__eq__`（见 [`op-protocol-table`](#op-protocol-table)）。
- **禁止隐式判空**：`if`、`while`、`match` 守卫以及逻辑运算符的条件表达式静态类型必须严格为 `bool`，**禁止** `if (x)` 形式的隐式可空判断。
- **可选链扁平化（`?.`）**：当 `a` 为可空类型 `?T`（含 `?ptr[T]` / `?const_ptr[T]`，见 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)）时，`a?.b` / `a?.m(...)` 在 `a == null` 时短路返回 `null`；若成员 `b` 或方法返回类型本身已是 `?U`，则整个可选链表达式的结果类型**扁平化为 `?U`**（而非 `??U`）。
- **空合并（`??`）**：`a ?? b` 对 `?T` 左侧执行短路判空——非空时解包返回内层值，为空时才求值右侧 `b`。

---

## 2. `for-in` 迭代协议

### iter-for-in

**基于 `Iterable` / `Iterator` 的脱糖协议** `[DONE]`

- `for (binding in expr)` 统一基于归属 `std.builtin` 的迭代器接口协议（见 [`type-builtin-range`](02-types-and-conversions.md#type-builtin-range)）脱糖：
  - 被迭代对象实现 `Iterable` 协议：`assoc Iter : Iterator; func __iter__(const ref self) -> Self.Iter;`；
  - 迭代器对象实现 `Iterator` 协议：`assoc Item; func __next__(ref self) -> ?Self.Item;`；
  - 循环每轮调用 `__next__()`：返回 `null` 时正常结束循环，非空时解包并绑定至循环变量。
- 内置 `array[T, N]`、`slice[T]`、`mut_slice[T]` 以及有下界 `Range` 族（`Range[T]`、`RangeInclusive[T]`、`RangeFrom[T]`，见 [`type-builtin-range`](02-types-and-conversions.md#type-builtin-range)）通过标准库 `extend` 实现上述协议（无下界 `RangeTo[T]` / `RangeToInclusive[T]` / `RangeFull` 不实现 `Iterable`）；后端优化阶段可将已知内置类型的迭代循环内联为计数循环。

---

## 3. 模式匹配与分支表达式结果类型

### match-exhaustiveness

**`MatchExpr` 与 `MatchStmt` 统一强制穷尽** `[DONE]`

- **`MatchExpr` 与 `MatchStmt` 均强制要求穷尽（Exhaustive）**：若静态分析发现存在未覆盖的可能值，一律报编译错误。
- 通配兜底分支按语法位置分别书写：
  - **`MatchStmt`**（分支体为 `NonDeclStmt`，支持代码块）：不关心的分支可写作 `_ => {}`；
  - **`MatchExpr`**（分支体仅允许单个 `Expr`，不支持 `Block`）：兜底分支必须给出类型兼容的表达式，例如 `_ => 0`、`_ => null`（结果为 `?T` 时）或 `_ => ()`（结果为零大小占位类型 `tuple[]` 时，见 [`type-void`](02-types-and-conversions.md#type-void)）。

### match-guard-or-reach

**`MatchGuard`、Or-pattern、剩余解构唯一性与不可达分支** `[DONE]`

- **守卫分支不计覆盖**：带有 `MatchGuard`（`if (cond)`）的分支在穷尽性分析中视为不保证命中，不可单独承担覆盖证明。
- **Or-pattern 绑定一致性**：`P1 | P2` 要求所有备选子模式引入**完全相同的绑定变量名集合、可变性与一致的静态类型**。
- **剩余项唯一性约束**：每个 `ArrayPattern`、`ParenOrTuplePattern` 以及变量 / 循环解构 `TupleBinding` 中，**最多允许出现 1 个剩余项 `...`**（可位于头、中、尾任意位置，按前后固定元素个数唯一切分）；范围模式（`RangeOrLiteralPattern` / `PathPattern` 范围形态）写出的端点须求值为编译期有序标量常量。
- **不可达分支诊断**：已被前置无守卫模式完全覆盖的分支产生静态诊断（警告或错误，默认告警）。

### branch-result-type

**运行期 `MatchExpr` 与 `IfExpr` 的共同结果类型规则** `[DONE]`

本规则仅适用于运行期 `MatchExpr` 与 `IfExpr`；`ComptimeMatchExpr` / `ComptimeIfExpr` 仅对命中分支做语义检查（各分支可异类型，见 [`gen-two-phase`](07-generics.md#gen-two-phase)），不适用本规则。

- **有上下文期望类型 `E`（双向检查模式）**：
  - 将 `E` 下推至每个分支表达式；
  - 要求每个分支均满足 `E`（允许触发 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 隐式转换白名单转换为 `E`）；
  - 整体表达式静态类型为 `E`。
- **无上下文期望类型（推导模式）**：按以下四条确定性规则依次统一各分支结果类型 `R`：
  1. **同类型**：全部分支静态类型相同，则 `R` 为该类型（全为 `void` 时结果亦为 `void`，仅可用于 [`type-void`](02-types-and-conversions.md#type-void) 允许的 `void` 表达式上下文）；
  2. **未定型数字字面量定型**：若分支中仅包含未定型数字字面量与唯一具体数值类型 `T`（同属整型或同属浮点型），未定型字面量按 `T` 定型并执行编译期范围 / 溢出校验，结果为 `T`；若全为未定型整数字面量则默认定型为 `i64`，全为未定型浮点字面量则默认定型为 `f64`；不同具体数值类型之间（如 `i32` 与 `i64`、`i64` 与 `f64`）遵循 [`conv-numeric-explicit`](02-types-and-conversions.md#conv-numeric-explicit) 直接报错；
  3. **可空合并（`T` / `?T` / `null`）**：若分支仅由 `null`、类型 `T`（或可经规则 2 定型为 `T` 的未定型字面量）与 `?T` 组成（`T` 非 `void`），则统一提升为 `?T`（仅自动包装一层；若仅含未定型数字字面量与 `null`，字面量先取默认类型 `i64` / `f64` 再包装，如 `if (c) 5 else null` 推导为 `?i64`）；全部分支均为 `null` 且无期望类型时报编译错误；
  4. **其余异类型分支**：类继承多态、接口存在类型向上转型、`array[T, N]` 与 `slice[T]` / `mut_slice[T]`、`ptr[T]` 与 `const_ptr[T]`、不同匿名 `lambda` 闭包等在无上下文期望类型时**不做隐式公共超类型推导或隐式装箱 / 擦除**，直接报分支类型不一致错误，要求通过变量标注、函数签名或显式 `as` 提供期望类型。

---

## 4. 控制流类型收窄（Smart Cast）

### flow-smart-cast

**控制流类型收窄（Smart Cast）** `[PARTIAL]`

- **已定基础收窄子集**：
  - 在 `if (x != null)` 的真分支内，或紧随必然提前退出的判空守卫（例如 `if (x == null) { return; }`）之后的后续路径中，若 `x` 为局部不可变绑定（`const`）或在该路径区间内未被修改的局部 `var` 变量，则 `x` 自动收窄为非空类型 `T`；
  - 除控制流自动收窄外，可空解包亦支持 `match` 中带类型的绑定模式 `v: T`、可选链 `?.` 与空合并 `??`（见 [`op-nullable-ops`](#op-nullable-ops)）。
- **待细化 `[OPEN]`**：扩展触发条件（`is`、`!is` 及其逻辑组合 `&&` / `||` / `!`）、允许收窄的复合表达式范围（如只读字段路径）以及在重新赋值、传给 `ref` 形参或跨闭包捕获时的收窄失效规则，待进入 Phase 2 时敲定（编译器内部控制流状态预留通道见 [`arch-sema-hir-hooks`](architecture.md#arch-sema-hir-hooks)）。
