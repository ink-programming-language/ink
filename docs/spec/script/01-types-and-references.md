# 01. Ink-Script 纯引用类型体系、未装箱纯值与类型推导 `[OPEN]`

本册属于 `Ink-Script` 脚本语言专属层（`script/`），定义纯引用语义对象模型、标量与纯值类型的底层未装箱语义、可空引用与 `Optional[T]` 的分工、强局部类型推导与 `Any` 动态逃生舱、`string` 与内置集合语义，以及基于只读作用域视图 `Span[T]` 的类型安全变参机制。

- **顶层约束**：[00-dual-language-charter.md](../00-dual-language-charter.md)（[`charter-positioning`](../00-dual-language-charter.md#charter-positioning)、[`charter-nullable-sugar`](../00-dual-language-charter.md#charter-nullable-sugar)）
- **公共基础**：[../common/02-primitives-and-arith.md](../common/02-primitives-and-arith.md)、[../common/03-expressions-and-flow.md](../common/03-expressions-and-flow.md)
- **相关文法**：[../grammar/script.bnf](../grammar/script.bnf)

---

### scr-ref-object-model

**纯引用语义对象模型（统一 `class`，无 `struct`、无 `*`/`&`）** `[OPEN]`

- `Ink-Script` 面向高层业务、Gameplay 与热重载脚本，开发者无需关心指针、引用修饰符、拷贝构造函数或手动析构：
  - 所有用户声明的 `class` 均采用**堆分配引用语义**（单槽 GC 对象引用 `{obj_ptr}`），由非移动精确增量 GC 自动托管（[`scr-nonmoving-gc`](02-memory-and-gc.md#scr-nonmoving-gc)）；
  - 赋值、传参、返回与字段存储统一传递对象引用；
  - 实例方法接收者统一写作 `self`，不设 `mut self` / `ref` / `&` 参数修饰符，按接收者类别采用清晰且无歧义的双分契约：
    1. **托管引用 `class`**（含 GC 内联投影的 `Ink-Sys` 资源/多态类）：`self` 为不可重绑的托管对象引用槽位，允许通过 `self.field = ...` 修改该对象的实例字段；
    2. **不可变值类型**（内置标量、`tuple`、`enum` 及跨界投影的未装箱纯值类，含经 `extend` 扩展的实例方法）：`self` 为不可重绑的**只读值接收者**，仅允许读取字段与调用只读方法，**编译期静态禁止**对 `self` 本身或其任何嵌套字段赋值（如 `self.x = 0`）。
- 待细化：`enum` 与 `tuple[...]` 的值拷贝语义与身份比较规则。

---

### scr-unboxed-values

**标量与纯值的底层未装箱不可变值语义（类 Roblox Luau `Vector3` / Unreal Verse `vector3` / Java Valhalla `value class`）** `[OPEN]`

- 虽然 `Ink-Script` 用户自定义 `class` 均采用 GC 托管引用语义，但以下**不可变纯值类型**在寄存器、局部变量槽、对象内联字段、参数槽与特化容器内均以**未装箱（Unboxed）原始位模式**存储与传递，零 GC 堆分配：
  1. 全部内置标量（`i8..u64`、`isize/usize`、`f32/f64`、`bool`、`char`）；
  2. 不可变值语义聚合（`tuple[...]`、`enum`，以及跨界投影自 `Ink-Sys` 的可投影纯值 `class`，如 `Vec3` / `Transform` / `Color` / `EntityHandle`）；
  3. **字段只读 + 槽位整值更新 + 左/右值调用统一**：读取字段按编译期偏移直读（如 `v.x`、`entity.transform.pos.x`、`arr[i].pos.x`）；**编译期静态禁止**原地改写纯值内部字段（如 `v.x = 1.0;`、`arr[i].pos.x += dt;`、`obj.getPos().x = 10.0;` 以及 `extend Vec3` 内的 `self.x = 0.0;`）；更新值须对持有该值的可变槽位执行整值赋值（如 `v = Vec3(0.0, v.y, v.z);`、`t.pos = newPos;`、`arr[i] = arr[i].translated(dx, 0.0, 0.0);`）；因纯值不可变且 `self` 恒只读，左值与临时右值（如 `v.length()`、`arr[i].length()`、`getVec().length()`）调用语义完全一致，无需容器借用锁且彻底杜绝重入失效；
  4. 仅当存入 `Any` 或转为运行期 `interface` 存在类型时才按需装箱至 GC 堆；因纯值不可变，装箱副本与原值在语义上完全透明一致。
- 待细化：未装箱纯值类型的 `==` 值相等默认行为、装箱/拆箱规则，以及后续是否引入不占新词法关键字的整值拷贝更新语法糖。

---

### scr-nullable-and-optional

**可空引用、标准库 `Optional[T]` 与 `?.` / `??` 语法糖** `[OPEN]`

- 对应 [`charter-nullable-sugar`](../00-dual-language-charter.md#charter-nullable-sugar)：`Ink-Script` 已取消 `?T` 内置可空类型前缀：
  - **托管引用类型（`class`、`interface`、函数值、`Any`）**：天然允许为 `null`（类似 Python `None` / Java 引用），运行期空引用解引用触发确定性运行期陷阱而非内存 UB；
  - **不可空值类型（标量、未装箱纯值、`enum`）**：需要表达缺失值时使用标准库泛型 `Optional[T]`；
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
- **特化连续数组/容器**：泛型动态列表 `List[T]` 对标量与未装箱纯值采用单态化连续内存布局（而非指针数组 `Object*[]`），便于高频数值循环与跨界零拷贝传递；
- 待细化：`[...]` 与 `[k: v]` 集合字面量协议（`FromListLiteral` / `FromMapLiteral`）与内置切片视图规则。

---

### scr-variadic-span

**基于只读作用域视图 `Span[T]` 的零分配类型安全变参（`args: T...`）** `[PARTIAL]`

`Ink-Script` 不开放模板参数包与 C ABI 裸 `'...'`，转而采用与 C# 13 `params ReadOnlySpan<T>` 和 Go 显式展开 `xs...` 同源的**栈上只读视图变参**：

1. **声明约束（文法层闭合 + 语义层校验）**：
   - 普通函数、方法、Lambda 与函数类型 `func(...) -> R` 均支持**至多 1 个**且**必须位于参数列表末尾**的变参形参：`nums: T...`（函数类型写作 `func(..., T...) -> R`）；
   - 变参形参与默认值 `= Expr` 互斥（0 实参调用天然传递规范空视图 `{null, 0}`）；Lambda 变参必须显式标注具体元素类型 `T`（文法层直接禁止无类型或 `auto...`）；
   - 元素类型 `T` 禁止为 `void` 或嵌套作用域视图（`Span[U]` / `MutSpan[U]`），其余标量、未装箱纯值、`class`、`enum`、`tuple`、对象安全 `interface`、函数值与 `Any` 均合法；
   - `AttributeDecl` 形参禁止使用变参 `T...`。
2. **函数体内视图类型与零逃逸契约**：
   - 变参形参 `nums: T...` 在函数体内的静态类型为只读作用域视图 **`Span[T]`**（支持 `nums.len()`、`nums[i]`、`for (x in nums)` 迭代，禁止修改元素，并服从 [`scr-sandbox-safety`](02-memory-and-gc.md#scr-sandbox-safety) 的非逃逸约束——禁止存入 `class` 字段、全局变量、动态容器、逃逸闭包或直接返回）；
   - 若被调方需持久保存变参内容，显式调用 `nums.toList()` 拷贝至 GC 托管 `List[T]`。
3. **调用点零堆分配降低与显式展开转发（`xs...`）**：
   - **0 实参调用**（如 `sum()`）：直接传递规范空视图 `{null, 0}`，0 栈空间、0 堆分配；
   - **多位置实参调用**（如 `sum(1, 2, 3)`）：在调用方栈帧构造临时定长连续数组，以 `{ptr, len}` 传入，**0 GC 堆分配**；异构场景支持 `Any...`（仅标量/纯值按需装箱，数组本体仍在调用方栈帧）或对象安全接口 `ToString...`（全部 `class` 实参以 `{data_ptr, vtable_ptr}` 写入栈数组，彻底 0 堆分配）；
   - **调用点显式展开转发**（如 `sum(list...)`、`format(fmt, args...)`）：`Argument` 的后缀 `'...'` 在 `Ink-Script` 语义层**严格限定于匹配末尾变参槽位**（禁止用于普通非变参形参或 `#[attr(...)]`），要求实参类型为 `Span[T]`、`MutSpan[T]`、`List[T]` 或 `array[T, N]`，直接 O(1) 零拷贝传递 `{ptr, len}`，彻底避免 Java/C# `params object[]` 传数组时的嵌套二义性；
   - **零隐藏堆分配约束**：为杜绝隐式堆分配拼接，运行期变长容器（`Span` / `MutSpan` / `List`）展开**必须独占变参实参位**（不得与普通变参实参或其他运行期变长展开混排；需要拼接时由调用方显式构造列表后再展开，如 `sum([0, xs..., 99]...)`）。
4. **重载决议、命名实参与统一 ABI**：
   - 重载决议中，非变参精确匹配重载**严格优先于**需要匹配变参的重载（便于为 0/1/2 参热路径提供无临时数组重载）；
   - 降低至统一 `ink::ir` 时，变参函数不引入特殊变参调用约定，底层物理签名与固定参数 `(..., Span[T]) -> R` 完全等价，开发期 InkVM 与发布期 LLVM AOT + LTO 均无额外封送开销。
- 待细化：编译期定长 `array[T, N]` 展开是否允许与普通变参实参在同一栈数组内静态展平、以及使用命名实参调用前置固定形参时与末尾变参槽位的交互边界。
