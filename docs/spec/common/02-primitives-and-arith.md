# 02. 基础标量类型、字面量推导与算术语义 `[OPEN]`

本册属于公共核心层（`common/`），定义 `Ink-Sys` 与 `Ink-Script` 完全共享的内置基础标量类型、`void` 与 0 元组边界、未定型数字字面量推导、显式数值转换原则以及整数/浮点算术与常量折叠语义。

- **顶层约束**：[00-dual-language-charter.md](../00-dual-language-charter.md)
- **后续关联**：[03-expressions-and-flow.md](03-expressions-and-flow.md)

---

### core-builtin-scalar

**内置基础标量与编译期元类型** `[OPEN]`

- **定宽整型**：`i8`、`i16`、`i32`、`i64`、`u8`、`u16`、`u32`、`u64`。
- **目标指针等宽整型**：`isize`、`usize`（位宽由编译目标平台决定）。
- **浮点型**：`f32`、`f64`（IEEE 754 单精度 / 双精度）。
- **其他标量**：`bool`、`char`（32 位 Unicode 标量值）、`void`。
- **纯编译期元类型（`Ink-Sys` 专属）**：`type`、`Code[Kind]` 及编译期反射元信息族（仅限 `Ink-Sys` `comptime` / `quote` / `decorator` 上下文；`Ink-Script` 不暴露纯编译期元类型）。
- 待细化：内置 `array[T, N]` 与 `tuple[...]` 的共享基础规则（具体内存与拷贝语义由各模式分册补充）。

---

### core-void-unit

**`void` 与 0 元组 `tuple[]` 的严格区分** `[OPEN]`

- `void` 仅允许用于函数/方法/Lambda 返回类型与编译期 `type` 表达式位置，禁止作为变量、字段、形参或元素类型；零大小占位统一使用 `tuple[]`（`()`）。
- 待细化：空返回路径校验、箭头体 `void` 推导与 `?.` 调用 `void` 方法的表达式类型边界。

---

### core-literal-default

**字面量无上下文默认类型与局部双向定型边界** `[OPEN]`

- 遵循全语言**局部双向类型检查**模型（不做跨语句 Hindley-Milner 延迟统一）：
  - 未定型整型表达式（`comptime_int`）在无期望类型落地边界默认定型为 `i64`；
  - 未定型浮点表达式（`comptime_float`）默认定型为 `f64`；
  - 字符字面量为 `char`、布尔字面量为 `bool`（字符串字面量的具体类型映射由各模式与交互契约对齐 UTF-8 视图/托管串）。
- 待细化：纯未定型算术闭合求值、期望类型下推与阻断边界。

---

### arith-numeric-explicit

**严格禁止隐式数值转换** `[OPEN]`

- 不同整型间、不同浮点间、整型与浮点间以及 `enum` 与整型间一律禁止隐式转换，统一通过显式 `cast[TargetType](expr)` 表达。
- 待细化：浮点转整型饱和截断、整型截断/扩展与纯无载荷 `enum` 显式转换边界。

---

### arith-int-overflow

**整数运行期溢出、除零与移位语义** `[OPEN]`

- 待细化：运行期定宽整数回绕（wrapping）或检查策略、有符号/无符号除余（向零截断与除零确定性陷阱）、移位掩码边界。

---

### arith-float-and-fold

**IEEE 754 浮点语义与编译期求值 / 常量折叠边界** `[OPEN]`

- 待细化：NaN / 有符号零比较与排序语义、显式 `comptime` 严格溢出/除零报错与运行期常量折叠 as-if 等价边界。
