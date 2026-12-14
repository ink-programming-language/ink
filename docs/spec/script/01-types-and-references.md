# 01. Ink-Script 纯引用类型体系、未装箱小值与类型推导 `[OPEN]`

本册属于 `Ink-Script` 脚本语言专属层（`script/`），定义纯引用语义对象模型、不可变标量/小值的底层未装箱优化语义、可空引用与 `Optional[T]` 的分工、强局部类型推导与 `Any` 动态逃生舱，以及 `string` 和内置集合语义。

- **顶层约束**：[00-dual-language-charter.md](../00-dual-language-charter.md)（[`charter-positioning`](../00-dual-language-charter.md#charter-positioning)、[`charter-nullable-sugar`](../00-dual-language-charter.md#charter-nullable-sugar)）
- **公共基础**：[../common/02-primitives-and-arith.md](../common/02-primitives-and-arith.md)、[../common/03-expressions-and-flow.md](../common/03-expressions-and-flow.md)
- **相关文法**：[../grammar/script.bnf](../grammar/script.bnf)

---

### scr-ref-object-model

**纯引用语义对象模型（统一 `class`，无 `struct`、无 `*`/`&`）** `[OPEN]`

- `Ink-Script` 面向高层业务、Gameplay 与热重载脚本，开发者无需关心指针、引用修饰符、拷贝构造函数或手动析构：
  - 所有用户声明的 `class` 均采用**堆分配引用语义**（单槽 GC 对象引用 `{obj_ptr}`），由非移动精确增量 GC 自动托管（[`scr-nonmoving-gc`](02-memory-and-gc.md#scr-nonmoving-gc)）；
  - 赋值、传参、返回与字段存储统一传递对象引用（浅绑定语义：`const x = Obj();` 禁止重绑定 `x`，但允许修改 `x` 内部的 `var` 字段）；
  - 实例方法接收者统一写作 `self`（不可重绑定浅绑定槽位），不设 `ref` / `&` 参数修饰符。
- 待细化：`enum` 与 `tuple[...]` 的不可变值拷贝语义与身份比较规则。

---

### scr-unboxed-values

**不可变标量与小值的底层未装箱优化语义** `[OPEN]`

- 虽然 `Ink-Script` 在心智模型上保持 Python 式的统一对象体验（无需区分栈分配还是堆分配、无取址操作），但以下**不可变类型**在语义上禁止原地修改字段，因此编译器与 InkVM 在寄存器、局部变量槽、参数槽与特化容器内均以**未装箱（Unboxed）原始位模式**存储与传递，零堆分配：
  1. 全部内置标量（`i8..u64`、`isize/usize`、`f32/f64`、`bool`、`char`）；
  2. 不可变纯值聚合（如纯标量 `tuple[...]`、无载荷 `enum`，以及跨界投影而来的不可变纯值对象）；
  3. 仅当显式存入 `Any` 或动态异构容器时才按需装箱至 GC 堆。
- 待细化：不可变值对象的字段更新语法糖（如 `with` 或具名构造拷贝）与 `==` 值相等默认行为。

---

### scr-nullable-and-optional

**可空引用、标准库 `Optional[T]` 与 `?.` / `??` 语法糖** `[OPEN]`

- 对应 [`charter-nullable-sugar`](../00-dual-language-charter.md#charter-nullable-sugar)：`Ink-Script` 已取消 `?T` 内置可空类型前缀：
  - **托管引用类型（`class`、`interface`、函数值、`Any`）**：天然允许为 `null`（类似 Python `None` / Java 引用），运行期空引用解引用触发确定性运行期陷阱而非内存 UB；
  - **不可空值类型（标量、不可变纯值、`enum`）**：需要表达缺失值时使用标准库泛型 `Optional[T]`；
  - **`?.` 与 `??` 语法糖**：统一接入 [`expr-optional-sugar`](../common/03-expressions-and-flow.md#expr-optional-sugar)，同时支持可空引用与 `Optional[T]`。
- 待细化：`if (x != null)` 控制流收窄提示、与 `match` 的 `null` 模式配合边界。

---

### scr-inference-and-any

**静态类型检查、强局部类型推导与 `Any` 动态逃生舱** `[OPEN]`

- `Ink-Script` 坚持**静态类型 + 强局部类型推导**（而非纯动态哈希表分派）：
  - 局部变量、`for-in` 绑定、`lambda` 形参与返回类型均支持强局部双向推导，日常书写体验接近 Python；
  - 所有字段偏移、虚表槽位与函数重载均在**编译期静态确定**，消除运行期属性字典查找开销；
  - 需要真正动态异构数据时，显式使用内建动态类型 `Any`（配合 `is` / `match` / `dynCast` 收窄），将动态开销严格限制在显式使用点。
- 待细化：函数签名是否必须显式标注参数/返回类型、`Any` 装箱/拆箱规则与 `is` 运行期类型测试。

---

### scr-string-and-collections

**`string`、特化连续 `List[T]` 与集合字面量协议** `[OPEN]`

- **`string`**：GC 托管的不可变 UTF-8 单槽引用对象（字面量放 `.rodata` 带静态只读头，零运行期分配）；
- **特化连续数组/容器**：泛型动态列表 `List[T]` 对标量与不可变纯值采用单态化连续内存布局（而非指针数组 `Object*[]`），便于高频数值循环与跨界零拷贝传递；
- 待细化：`[...]` 与 `[k: v]` 集合字面量协议（`FromListLiteral` / `FromMapLiteral`）与内置切片视图规则。
