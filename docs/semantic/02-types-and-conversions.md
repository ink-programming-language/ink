# 02. 类型系统、内置类型、字面量与类型转换 `[DONE]`

本册定义 Ink 的内置基础类型、`void` 边界、内置复合类型与标准库类型的划分、枚举判别值语义、字面量默认推导、隐式转换白名单、显式转换原语（`cast` / `dynCast` / `checkCast` / `constCast` / `ptrCast`）与编译期接口限定投影（`implOf`）规则矩阵，以及整数与浮点数运算、溢出与常量折叠语义。

- **前置参考**：[01-basic-concepts.md](01-basic-concepts.md)（`std.builtin`、`std.core` 与 Prelude）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`Type`、`NamedType`、`FuncType`、`EnumCaseDecl`、`EnumVariant`、`RangeExpr`、`UnaryExpr`、`PostfixExpr`）

---

## 1. 内置基础类型与 `void` 边界

### type-builtin-scalar

**内置基础类型** `[DONE]`

以下基础类型均归属 `std.builtin` 并通过隐式 Prelude 可见（见 [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin)）：

- **定宽整数**：`i8`、`i16`、`i32`、`i64`、`u8`、`u16`、`u32`、`u64`。
- **目标指针等宽整数**：`isize`、`usize`，位宽由编译目标指针位宽决定（32 位目标为 32 位，64 位目标为 64 位，内部目标接口见 [`arch-sema-target`](architecture.md#arch-sema-target)），用于数组长度、切片长度、下标及内存大小表达。
- **浮点数**：`f32`、`f64`（IEEE 754 单精度 / 双精度）。
- **其他标量**：`bool`、`char`（32 位 Unicode 标量值）、`void`。
- **编译期元类型、反射元信息族与语法片段类型**：`type`、`Code[Kind]`、`CodeKind`、`AttrRetention`、`MetaTarget`、`DecoratorMode`、`TypeKind`、`TypeInfo`、`FieldInfo`、`MethodInfo`、`VariantInfo`、`DiscriminantValue`、`ParamInfo`、`AttrInfo`，仅限编译期使用，受 [`ct-only-types`](08-comptime-and-metaprog.md#ct-only-types) 纯编译期类型传染规则约束。

### type-void

**`void` 与 `tuple[]` 的严格区分** `[DONE]`

- `void` 与 0 元组 `tuple[]`（字面量 `()`）为**严格不同的类型**。
- `void` **仅允许**出现在以下位置：
  1. 函数、方法、Lambda 及 `FuncType` 的返回类型；
  2. 编译期 `type` 表达式与元编程位置：`type` 值比较、`typeof(voidExpr)`（见 [`ct-typeof`](08-comptime-and-metaprog.md#ct-typeof)）、`typeInfo(void)`、`isUnmanaged(void)`（求值为 `false`，见 [`mem-unmanaged-def`](03-memory-and-ownership.md#mem-unmanaged-def)）、`using` 类型别名、`assoc` 关联类型绑定，以及仅将模板参数用于上述合法 `void` 位置的泛型实例化（如 `template[R: type] func call(f: func() -> R) -> R` 代入 `R = void`）。
- **禁止**将 `void` 用作变量类型、字段类型、函数形参类型、数组 / 切片 / 指针 / 元组元素类型以及可空类型 `?void`：
  - 无类型原始字节指针统一使用 `*u8` / `*const u8`；
  - FFI 不透明对象统一配合 `#[linkImport] struct Name;` 使用 `?*Name`（参见 [`layout-repr-c`](09-layout-and-ffi.md#layout-repr-c)）；
  - 需要零大小占位值类型时（例如泛型占位或无载荷结果），统一使用 `tuple[]`（`()`）。
- 在返回类型为 `void` 的函数体内，允许裸 `return;`、省略函数体末尾的 `return`，以及 `return expr;` 当且仅当 `expr` 的静态类型为 `void`（与 C++ 一致）；非 `void` 函数的所有可达控制流路径均须显式 `return` 兼容值（或终止于静态不可落出语句，见 [`flow-for-classic`](05-expressions-and-flow.md#flow-for-classic)）。
- 单表达式箭头体 `lambda(...) => expr` 当 `expr` 的静态类型为 `void` 时，推导返回类型为 `-> void`（完整 Lambda 返回类型推导与多返回路径统一见 [`closure-type-inference`](04-calls-and-lifecycle.md#closure-type-inference)）。
- 可选链调用返回 `void` 的方法或函数（如 `a?.voidMethod()`、`fn?.()`）时，整体表达式的静态类型为 `void`（而非被禁止的 `?void`，详见 [`op-optional-chain`](05-expressions-and-flow.md#op-optional-chain)），仅可用于上述合法的 `void` 表达式上下文与表达式语句。

```ink
func noop() -> void {}
func forward() -> void { return noop(); }  // OK: expr 静态类型为 void

const unit: tuple[] = ();                  // OK: 零大小占位值类型
// var x: void;                            // Error: 禁止用作变量类型
// var p: ?void = null;                    // Error: 禁止 ?void
```

---

## 2. 内置复合类型、`std.core` 核心协议类型与标准库类型边界

`std.builtin`、`std.core` 与上层标准库的三层划界、保留级别与消歧路径统一以 [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin) 和 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved) 为准；本节定义各类内置与核心协议类型的语义契约。

### type-builtin-compound

**编译器内置复合类型与 `string`** `[DONE]`

- **`array[T, N]`**：连续内联定长存储（元素类型 `T` 禁止为 `void`、FFI 不透明类型及引用类型 `&U` / `&const U`）；无上下文期望类型时，`[1, 2, 3]` 与 `[0; 4]` 默认推导为 `array[T, N]`。
- **`slice[T]` 与 `mut_slice[T]`** 共享原生视图布局 `{ptr, len}`。前者只读，后者可写。空切片表示为 `{null, 0}`。
  - 元素类型 `T` 保持不变（Invariant），禁止 `void`、无体 FFI 不透明类型、裸 `Interface` 与引用类型 `&U` / `&const U`；允许其余任意合法类型（包括 `string`、`class`、`*U`、默认 Ink ABI 函数值、嵌套 `slice[U]` / `mut_slice[U]` 以及编译期上下文中的 `IsComptimeOnly` 类型如反射元数据 `slice[FieldInfo]`）。
  - 基础扩展方法与 `Iterable` 协议实现由默认加载的 `std.core` 通过 `extend slice[T]` 和 `extend mut_slice[T]` 提供。其他高阶算法由上层标准库扩展。
  - **裸指针访问与原始构造/步进方法**：对任意非 `IsComptimeOnly` 的运行期元素类型 `T`，`slice[T]` 提供 `func asPtr(self) -> ?*const T` 与静态构造方法 `static func fromRawParts(ptr: ?*const T, len: usize) -> slice[T]`，`mut_slice[T]` 提供 `func asPtr(self) -> ?*const T`、`func asMutPtr(self) -> ?*T` 与 `static func fromRawParts(ptr: ?*T, len: usize) -> mut_slice[T]`（`len == 0` 产出空切片 `{null, 0}`；`len > 0` 且 `ptr == null` 触发确定性运行期陷阱 / `comptime` 报错；`asPtr` / `asMutPtr` / `fromRawParts` 对 `IsComptimeOnly` 类型不可用，不出现在 `typeInfo(...).methods` 中）。空切片（`len == 0`）调用 `asPtr` / `asMutPtr` 均规范返回 `null`。切片及其取出的裸指针均不延长底层缓冲区寿命，超期访问属 UB（见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）。需要静态限定纯原生按位拷贝缓冲（如原始字节传输或 FFI 缓冲）时，在泛型模板中可声明 `where (isUnmanaged(T))`（[`gen-two-phase`](07-generics.md#gen-two-phase)）。
- **`*T` 与 `*const T`**（前置语法原生指针，含具体类型指针与对象安全接口存在类型指针 `*Interface` / `*const Interface`）：
  - `*T` 为可变非空原生指针，`*const T` 为只读非空原生指针；可空形态统一使用 `?*T` / `?*const T`；多级指针按前缀从左到右组合（如 `**const T` 表示指向“只读 `T` 指针”的可变指针，`*const *T` 表示指向“可变 `T` 指针”的只读指针）；
  - **目标类型构造约束**：
    - **单槽具体类型指针（`*T` / `*const T`）**：目标类型 `T` 必须为非 `void`、非 `IsComptimeOnly`、非引用类型（禁止 `*&U` / `*const &U`）的运行期具体类型（涵盖所有内置标量、`struct`、`class`、`enum`、`union`、`string`、`array`、`slice` / `mut_slice`、`tuple`、`?U`、`func(...) -> R`）或 **FFI 不透明类型**（见 [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol)）；
    - **双槽存在类型指针（`*Interface` / `*const Interface`）**：当 `Interface` 满足对象安全条件（[`iface-object-safety`](06-oop-and-interfaces.md#iface-object-safety)）时，允许构造 `*Interface` / `*const Interface`（及可空 `?*Interface` / `?*const Interface`），运行期表示为双槽胖指针 `{data_ptr, vtable_ptr}`（可空形态以 `data_ptr == 0` 表示，见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism) 与 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)）；支持单层自动解引用 `.method(...)`、`delete p`（经虚表释放槽销毁具体对象并释放堆内存）、`is`、`dynCast`、`checkCast`、`constCast` 与 `runtimeTypeOf`，不支持 `ptrCast`、FFI 与 `union` 字段；
    - 除 [`conv-implicit-polymorphic`](#conv-implicit-polymorphic) 允许的 `class` 与 `interface` 向上转型外，目标类型 `T` 保持严格类型不变（Invariant）；
  - **取地址（前缀 `&x`，对应 BNF `UnaryExpr`）**：对 `MutablePlace` 产出 `*T`，对 `ConstPlace` 产出 `*const T`（若 `x` 本身为具体类型引用 `&T` / `&const T` 或存在类型引用 `&Interface` / `&const Interface`，则透明取所指目标的地址产出 `*T` / `*const T` 或 `*Interface` / `*const Interface`；地点分类见 [`place-category`](03-memory-and-ownership.md#place-category)，要求目标满足上述指针目标约束，且禁止对临时右值 `Rvalue` 或 `#[packed]` 字段及其任意内联嵌套成员取 `&`；所得指针不延长目标寿命，超期解引用属 UB，见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）；
  - **解引用（前缀 `*p`，对应 BNF `UnaryExpr`）**：对 `*T` / `*Interface` 产出 `MutablePlace`，对 `*const T` / `*const Interface` 产出 `ConstPlace`（禁止解引用 FFI 不透明类型指针；对 `*Interface` / `*const Interface` 解引用得到的地点仅可用于成员/方法调用或绑定至 `&Interface` / `&const Interface`，禁止按值拷贝、整体赋值或 `move`；用户自定义智能指针类型可通过 [`op-protocol-table`](05-expressions-and-flow.md#op-protocol-table) 的 `__deref__` 协议重载前缀 `*p` 并自动接入单层 `.` 自动解引用）；
  - **成员访问、自动解引用与类型化元素步进**：非空指针 `p.field` / `p.0` / `p.method(...)` 执行**单层自动解引用**（不递归穿透多级 `**T`；对 `*Base` / `*const Base` 与 `*Interface` / `*const Interface` 调用虚方法/接口方法按动态虚表分派）；当 `*T` / `*const T` 自身（含 `extend *T` / `extend *const T`）与目标类型 `T` 存在同名方法（如 `addr()`、`add(delta)`、`byteOffset(...)`、`alignUp(...)`）时，**指针自身方法优先**，访问目标同名成员须显式写作 `(*p).member`；单槽具体类型指针提供类型化元素步进 `p.add(delta: isize) -> *T` / `*const T`（按元素步幅 `delta * sizeof(T)` 偏移，可在同一连续数组或 `allocBuffer` 缓冲内用于运行期与 `comptime` 指针步进；越界解引用在运行期属 UB、在 `comptime` 报编译错误）；`*T` / `*const T` 不支持直接下标 `p[i]`（须显式写 `(*p)[i]` 或通过 `p.add(...)` / `p.byteOffset(...)` 偏移）；可空指针可配合 `p?.field` / `p?.0` / `p?.method(...)` 使用；调用指针类型的 `static` 方法须加括号分组写作 `(*T).fromAddr(addr)` / `(*const T).fromAddr(addr)`（仅限单槽具体/不透明类型指针，不适用于双槽 `*Interface`）。
- **`&T` 与 `&const T`**（前置语法 C++ 风格非拥有引用类型，详见 [`place-const-ref-view`](03-memory-and-ownership.md#place-const-ref-view) 与 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)）：
  - `&T` 为可变非空引用，`&const T` 为只读非空引用；**恒不可空、不可重绑定（No Reseating）**，与 C++ 引用语义一致——初始化绑定一次后终身指向同一目标，表达式中直接透明求值为目标对象本身（`&T` 产出 `MutablePlace`，`&const T` 产出 `ConstPlace`；`r = v;` 写入目标对象而非重绑定 `r`；`&r` 取目标地址产出 `*T` / `*const T`）；
  - **允许使用位置（与 C++ 一致）**：函数 / 方法 / Lambda 形参（`x: &T` / `x: &const T`）、返回类型（`-> &T` / `-> &const T`）、局部引用变量（`const r: &T = x;` / `const r: &const T = x;`）、`struct` / `class` 实例字段（`public const target: &T;`）、`tuple` 元素、方法接收者（`&self` / `&const self`）、闭包引用捕获（`[&x]` / `[&const x]`）、运行期 `for-in` 引用绑定（`for (&x in list)` / `for (&const x in list)`）及语句级 `comptime for` 别名绑定（`comptime for (&x in args)`）；局部与字段引用声明须使用 `const`（禁止 `var`，避免与不可重绑定语义混淆）并须在声明或构造期完成绑定；含引用成员的 `struct` / `class` / `tuple` 及其复合/可空包装一律禁止默认整体覆写赋值（`a = b;` 禁止，见 [`mem-raii-assign`](03-memory-and-ownership.md#mem-raii-assign)）；
  - **目标类型与复合禁令**：目标类型 `T` 须为非 `void`、非 `IsComptimeOnly`（编译期解释帧内允许 `IsComptimeOnly`）、非引用类型、非 FFI 不透明类型，允许为具体运行期类型或对象安全 `interface`（`&Interface` / `&const Interface` 为双槽引用存在类型）；**禁止**引用之引用（`&&T` / `&const &T`）、可空引用（`?&T` / `?&const T`，语义上可空借用统一由 `?*T` / `?*const T` 承载，消除重绑定与穿透写入二义性）、指向引用的指针（`*&T` / `*const &T`）、引用数组 / 切片（`array[&T, N]` / `slice[&T]` / `mut_slice[&T]`）、`union` 引用字段、顶层/静态全局变量引用及 `new &T(...)`；
  - **寿命契约**：除直接初始化局部 `const r: &const T = tempExpr;` 延长纯临时右值至块尾外，引用不延长目标对象寿命，超期访问悬垂引用属 UB（见 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime) 与 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）。
- **`tuple[T1, ...]`、`?T`、`func(...) -> R`、`Code[Kind]`**：均为编译器内置复合类型。
- **`string`**：编译器内置的 **RAII 拥有型不可变 UTF-8 字符串值类型**（带确定性析构 `__deinit__` 与显式/值拷贝 `__copy__`，非 `unmanaged`、非 FFI 安全，内部表示与 ABI 契约见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)）：
  - 字符串字面量与 `comptime` 物化产出的 `string` 静态存放于只读数据区 `.rodata`（含末尾 `'\0'` 哨兵，程序运行期全程有效，零堆分配、`__deinit__` 为空操作、拷贝仅复制静态句柄）；
  - 运行期动态构造的 `string`（如拼接 `a + b`）独占拥有其堆上 UTF-8 缓冲区，离开作用域时由 `__deinit__` 确定性释放；通过 `move(s)` 执行 O(1) 所有权转移，通过 `__copy__` 或值拷贝按需复制缓冲区；
  - 零拷贝字节视图与子串切片由 `std.core` 的 `extend string` 方法产出只读 `slice[u8]`（非拥有视图，不延长源 `string` 寿命，源串销毁或覆写后继续读写属 UB，见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)），其余高阶文本扩展由上层标准库提供。

### type-builtin-runtime

**编译器内置运行期反射元信息（`RuntimeTypeInfo`）** `[DONE]`

以下运行期反射元信息类型归属 `std.builtin`（符号归属见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)）：

- **`RuntimeTypeInfo`**：运行期只读反射元数据**不可变值句柄**（单槽 `.rodata` 静态元数据指针，`IsComptimeOnly = false`、`unmanaged`、非 FFI 安全、支持 `==` / `!=` 按规范类型身份比较）；由编译器为标注 `#[reflect]` 的类型在 `.rodata` 自动生成静态元数据表，并通过 `class` / `interface` vtable 头部指针槽支持多态动态反射（详见 [`reflect-runtime`](08-comptime-and-metaprog.md#reflect-runtime)）。

### type-builtin-range

**`std.core` 范围族与迭代协议接口** `[DONE]`

以下 `Range` 6 族轻量值结构体与迭代协议接口均以纯 Ink 源码定义于 `std.core`（符号归属与 Prelude 规则见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)，脱糖绑定机制见 [`arch-sema-core-items`](architecture.md#arch-sema-core-items)）：

- **`Range` 6 族形态映射**（与 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf) `RangeExpr` 的 6 种形态严格一一对应）：

| `RangeExpr` 形态 | `std.core` 具名轻量 `struct` | `Iterable`（`for-in`） | `__contains__`（`in` / `!in`） | 切片 / 容器下标 |
| :--- | :--- | :---: | :---: | :---: |
| `a..b` | `Range[T]` | 支持 | 支持 | 支持 |
| `a..=b` | `RangeInclusive[T]` | 支持 | 支持 | 支持 |
| `a..` | `RangeFrom[T]` | 支持 | 支持 | 支持 |
| `..b` | `RangeTo[T]` | 不支持（无起点） | 支持 | 支持 |
| `..=b` | `RangeToInclusive[T]` | 不支持（无起点） | 支持 | 支持 |
| `..` | `RangeFull` | 不支持（无起点） | 支持 | 支持 |

- **端点类型规则（双向期望下推与独立落地边界）**：
  - **有上下文期望类型（双向检查模式）**：当上下文期望类型为具体范围族类型 `Range[E]` / `RangeInclusive[E]` / `RangeFrom[E]` / `RangeTo[E]` / `RangeToInclusive[E]`（含经 [`conv-implicit-composition`](#conv-implicit-composition) 剥离单层 `?` 后的形态，以及内置数组 / 切片下标 [`op-indexing-slicing`](05-expressions-and-flow.md#op-indexing-slicing) 提供的期望端点 `usize` 与 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in) 的受限期望元素类型下推）时，将 `E` 下推作为各端点的期望类型（未定型数字表达式按 `E` 定型并执行编译期范围校验，其他端点按 [`conv-implicit`](#conv-implicit) 检查；例如 `arr[1..3]`、`const r: Range[usize] = 1..3;`、`take(1..3)` 均统一走本规则）；
  - **无上下文期望类型（推导模式）**：双端范围（`a..b`、`a..=b`）要求两端具有一致类型（支持整数、浮点、`char` 及支持顺序比较的自定义类型）——若一端为未定型数字表达式（`comptime_int` / `comptime_float`）而另一端为同类具体数值类型 `T`，则未定型侧先按 [`conv-implicit-literal`](#conv-implicit-literal) 求得精确值后按 `T` 定型并做编译期范围校验（如 `0..len` 中 `0` 定型为 `usize`）；若两端均为同类未定型数字表达式，或单端范围（`a..`、`..b`、`..=b`）的端点为未定型数字表达式，则在当前表达式落地边界按 [`type-literal-default`](#type-literal-default) 默认定型（如 `1..3` 推导为 `Range[i64]`、`0..` 推导为 `RangeFrom[i64]`）；不同具体数值类型之间（或整型与浮点未定型混用）遵循 [`conv-numeric-explicit`](#conv-numeric-explicit) 报编译错误；
  - **提取为无标注局部变量触发默认落地**：遵循全语言局部双向类型检查原则（不做跨语句延迟类型统一，见 [`type-literal-default`](#type-literal-default)），将 `1..3` 提取为无类型标注的局部绑定 `const range = 1..3;` 时，该绑定语句结束即落地为 `Range[i64]`，后续直接用于要求 `Range[usize]` 的数组 / 切片下标 `arr[range]` 会按 [`op-indexing-slicing`](05-expressions-and-flow.md#op-indexing-slicing) 报类型不匹配错误；需跨语句复用切片范围时应显式标注 `const range: Range[usize] = 1..3;` 或定型任一端点（如 `const range = cast[usize](1)..3;`）。
- **迭代协议接口与包级孤儿自洽**：
  - `Iterable` / `Iterator`（按值迭代）、`RefIterable` / `RefIterator`（只读引用迭代，`__next__ -> ?*const Self.Item`）与 `MutIterable` / `MutIterator`（可变引用迭代，`__next__ -> ?*Self.Item`）接口均定义于 **`std.core`**，作为 `for-in` 脱糖目标协议（签名与脱糖规则见 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in)）；
  - `Range` 6 族的 `__contains__` 直接作为结构体成员方法定义于 `std.core`，无需额外导入即可使用 `x in r` / `x !in r`；
  - 仅上表中有下界的 3 种形态（`Range[T]`、`RangeInclusive[T]`、`RangeFrom[T]`）且**仅当端点类型 `T` 为内置整数类型或 `char` 时**实现 `Iterable`（浮点 `f32`/`f64` 等不可离散步进类型以及无下界的 `RangeTo[T]` / `RangeToInclusive[T]` / `RangeFull` 不实现 `Iterable`）；`for-in` 迭代倒置范围（`a > b`）为空迭代（执行 0 轮，不触发陷阱）；`RangeInclusive[T]` 在 `b == T.MAX`（`char` 为 `U+10FFFF`）时以及 `RangeFrom[T]` 在产出 `T.MAX`（如 `for (x in cast[u8](255)..)` 产出 `255`、或 `char` 产出 `U+10FFFF`）后，均通过内部耗尽状态于下一次 `__next__()` 返回 `null` 安全结束，不触发回绕、死循环或运行期陷阱（`RangeFrom[T]` 迭代语义等价于 `a..=T.MAX`，运行期与 `comptime for` 保持一致）；当端点类型为 `char` 时，步进自动跳过 UTF-16 代理区 `U+D800..=U+DFFF`（由 `U+D7FF` 直接步进至 `U+E000`），始终仅产出合法 Unicode 标量值；
  - 由于 `Iterable` / `RefIterable` / `MutIterable` 定义在 `std.core` 包内，按包级孤儿规则（[`extend-orphan`](06-oop-and-interfaces.md#extend-orphan)），`std.core` 内部模块为 `std.builtin` 内置类型（`array[T, N]`、`slice[T]`、`mut_slice[T]`）及同包 `Range` 族编写 `extend ... : Iterable` / `RefIterable` / `MutIterable` 均天然合法，无需任何孤儿规则特例。

### type-alias-using

**透明类型别名 `using`（`TypeAliasDecl` / `LocalTypeAliasDecl`）** `[DONE]`

- **完全透明别名**：`using Alias = Expr;`（含带 `TemplateHeader` 的泛型别名，右侧 `Expr` 必须在编译期求值为 `type` 值，允许求值为 `void`）**不创建新的名义类型**，其静态类型身份与求值结果类型完全等同——对函数重载、类型相等、`is` / `!is`、显式转换原语（`cast` / `dynCast` / `checkCast` / `constCast` / `ptrCast`）、`implOf`、`typeInfo` 以及 `extend` 孤儿规则（[`extend-orphan`](06-oop-and-interfaces.md#extend-orphan)）均完全透明（不能用局部别名绕过外部类型的孤儿规则限制）。
- **构造与扩展穿透**：当 `Alias`（或泛型别名实例 `Alias[Args]`）展开为具体 `struct` / `class` / `union` / `enum` 时，允许直接通过 `Alias(...)` / `Alias.Variant` 构造或作为 `extend Alias` 目标（等价于作用于底层展开类型）。
- **环检测**：直接或间接的 `using` 循环定义（含无限展开的泛型别名递归）按 [`basic-decl-order`](01-basic-concepts.md#basic-decl-order) 在编译期直接报错。

### type-stdlib-bridge

**标准库动态集合与 `std.core` 字面量协议桥接** `[DONE]`

- **协议与实现分层**：
  - 集合字面量脱糖协议接口 **`FromListLiteral` / `ListLiteralBuilder`** 与 **`FromMapLiteral` / `MapLiteralBuilder`** 定义于 `std.core`（符号归属见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)，完整接口签名与脱糖契约见 [`op-collection-literal`](05-expressions-and-flow.md#op-collection-literal)）；
  - 动态集合 `Map[K, V]`、`List[T]`、`Set[T]` 等在上层标准库模块中通过实现上述协议接入集合字面量语法（天然满足包级孤儿规则 [`extend-orphan`](06-oop-and-interfaces.md#extend-orphan)）；任何用户自定义可变或不可变集合实现同一协议即可按期望类型由集合字面量构造。
- **默认目标绑定与空字面量边界**：
  - **无上下文期望类型**：非空列表形态默认推导为内置定长 `array[T, N]`；非空字典形态（`["k": v]`）及字典纯展开默认绑定上层标准库 `Map[K, V]`（经编译器桥接语言项锚定，不受当前作用域同名 `Map` 遮蔽影响；在未加载上层标准库的纯 `std.core` / 独立前端环境下仅在触发默认 `Map` 绑定处报错，显式指定实现 `FromMapLiteral` 的自定义期望类型不受影响）；
  - **空字面量 `[]` 与 `[:]`**：在无上下文期望类型时，**即使 `[:]` 语法上对应字典形态且默认容器指向 `Map`，仍因缺少任何元素或键值样本、无法推导元素类型 `T` 或键值类型 `K`、`V` 而直接报编译错误**（例如 `var a = [];` 与 `var m = [:];` 均非法，必须通过上下文提供期望类型，如 `var m: Map[string, i32] = [:];`）；
  - **有上下文期望类型**：内置 `array[T, N]`、`slice[T]`、`mut_slice[T]` 优先按内置规则构造；其余具体目标类型（及单层可空 `?Target`）按 `std.core` 的 `FromListLiteral` / `FromMapLiteral` 协议构造（详见 [`op-collection-literal`](05-expressions-and-flow.md#op-collection-literal)）。

### type-enum-discriminant

**纯标量枚举判别值、自动递增、唯一性与显式整数转换** `[DONE]`

Ink 的 `enum` 仅支持**纯标量整数判别值变体**（不设带载荷变体 / 代数和类型；对应 BNF `EnumVariant ::= DeclName ( '=' Expr )?`），其判别值遵循以下确定性规则（底层物理标签布局与内置属性 `#[tag(IntType)]` 详见 [`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag)）：

- **判别值表达式与类型校验**：
  - 显式给出的 `= Expr` 必须是**编译期整型常量表达式**，遵循 [`arith-comptime-vs-fold`](#arith-comptime-vs-fold) 的编译期溢出与除零报错规则（禁止浮点、布尔、字符、字符串等非整型表达式）；
  - 若 `enum` 标注了内置属性 `#[tag(IntType)]`（如 `#[tag(u8)]`），所有显式与自动生成的判别值均按 `IntType` 定型并执行精确范围校验；
  - 若未标注 `#[tag(IntType)]` 但标注了 `#[repr("C")]`，判别值按目标平台 C ABI `enum` 默认整数类型（见 [`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag)）定型并做范围校验；
  - 若两者均未标注，判别值统一按默认整数类型 `i64`（与 [`type-literal-default`](#type-literal-default) 一致）定型并做范围校验（物理存储允许编译器选取能容纳全部已声明判别值的最小内置整型，禁止判别值重映射，详见 [`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag)）。
- **自动赋值与递增规则**：
  - 按 `enum` 体内展开后的变体声明顺序（含 `comptime if / for` 与 `$(Expr);` 展开结果）：首个变体省略 `= Expr` 时默认取 `0`；后续变体省略 `= Expr` 时自动取**紧邻前一变体判别值 `+ 1`**；
  - 若自动递增 `prev + 1` 超出目标判别类型的最大值（溢出），直接报编译错误。
- **禁止重复判别值**：
  - 同一 `enum` 内所有变体的判别值必须**两两互异**；无论由显式 `= Expr` 还是自动递增导致重复，一律直接报编译错误；
  - 如需为已有变体提供别名常量，使用 `static comptime const Alias: E = E.Variant;` 表达。
- **空枚举（0 变体 `enum Empty {}`）**：允许声明不含任何 `case` 的空枚举作为不可构造的空类型（Uninhabited Type）；标注 `#[tag(IntType)]` 时仍固定其内部物理 tag 宽度，但因不含任何合法判别值，即使标注 `#[tag(IntType)]` 或 `#[repr("C")]` 亦不属于 FFI 安全类型（见 [`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag)）。
- **封闭有效判别值不变量（含 FFI 与裸指针边界）**：
  - Ink 的 `enum` 始终采用封闭值域模型，不支持携带未声明的“未知判别值”：运行期任意 `enum` 值（含嵌套于 `struct`、`class`、`array` 或 `tuple` 中的字段）的物理 tag 均须严格等于某个已声明变体的判别值；
  - 跨 FFI 边界或经由 `ptrCast` / `fromAddr` 解引用外部/未校验内存读入未声明判别值，均属外部违反类型有效位型契约导致的未定义行为（UB），详见 [`layout-ffi-validity`](09-layout-and-ffi.md#layout-ffi-validity) 与 [`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag)。
- **与整数之间的转换边界**：
  - 严格禁止 `enum` 与整数之间的隐式转换（见 [`conv-numeric-explicit`](#conv-numeric-explicit)）；
  - 所有 `enum` 均允许通过显式 `cast[IntType](e)` 转换为内置整型（按目标整型宽度截断 / 符号扩展规则转换），均默认内建 `==` / `!=`，且均满足 `isUnmanaged(E) == true` 并可用作值泛型参数；
  - 禁止从整数直接 `cast[EnumType](x)` 强转为枚举（防止伪造非法判别值破坏封闭枚举不变量）。

```ink
#[tag(u8)]
enum Color {
    case Red = 1, Green;        // OK: Green 自动取 2
    // case Dup = 1;            // Error: 判别值 1 与 Red 重复
}

func demo(c: Color) -> u8 {
    const code: u8 = cast[u8](c);          // OK: enum 允许显式 cast 转整数
    // const bad1: u8 = c;                 // Error: 禁止隐式转换为整数
    // const bad2 = cast[Color](1);        // Error: 禁止整数直接 cast 强转为 enum
    return code;
}
```

---

## 3. 字面量推导与隐式 / 显式转换

### type-literal-default

**字面量无上下文默认类型与定型落地边界** `[DONE]`

在到达**无上下文期望类型的定型落地边界**时，各字面量及未定型数字表达式的默认类型如下：

- **未定型整数表达式（`comptime_int`，含整数字面量及纯未定型整数常量运算，见 [`conv-implicit-literal`](#conv-implicit-literal)）**：仅在到达无期望类型的定型落地边界时默认推导为 `i64`（若最终精确值超出 `i64` 范围 `[i64.MIN, i64.MAX]`，必须提供具体期望整型或显式 `cast[T](...)` 定型，否则报编译期范围溢出错误）；
- **未定型浮点表达式（`comptime_float`，含浮点字面量及纯未定型浮点常量运算）**：仅在到达无期望类型的定型落地边界时默认推导为 `f64`；
- **字符字面量**：`char`；
- **字符串字面量**：`string`；
- **布尔字面量**：`true` / `false` 为 `bool`。
- **单表达式 / 语句落地边界（无跨语句延迟统一）**：Ink 全语言遵循**局部双向类型检查**模型（与 [`closure-type-inference`](04-calls-and-lifecycle.md#closure-type-inference) 一致，不做跨语句 Hindley-Milner 类型变量统一）。`comptime_int` / `comptime_float` 为编译器内部不可拼写纯编译期类型（见 [`ct-only-types`](08-comptime-and-metaprog.md#ct-only-types)），离开纯未定型表达式组合到达具体类型落地边界时必须立即定型——存在具体期望类型则按 [`conv-implicit-literal`](#conv-implicit-literal) 校验定型，不存在期望类型则按本条默认落地为 `i64` / `f64`。无期望类型的典型默认落地边界包括：
  1. 省略 `: Type` 标注的变量绑定（局部 `const` / `var`、局部 `comptime const` / `comptime var`、经典 `for` 初始化绑定，以及无上下文 `lambda` 形参默认值，如 `const x = 1 + 2;` 落地为 `i64`）；
  2. 孤立表达式语句，以及无外层期望类型的 `RangeExpr`（如 `const range = 1..3;` 落地为 `Range[i64]`）、`CollectionLiteral`、元组字面量、`IfExpr`、`??` 与省略 `-> ReturnType` 的 `lambda` 返回推导；
  3. 泛型调用实参推导对应裸模板类型参数 `T` 的位置（如 `identity(1 + 2)` 推导 `T = i64`）、立即调用 `lambda` 实参、`string + rhs` / `string += rhs` 的非 `string` 右操作数（[`op-builtin-eq-string`](05-expressions-and-flow.md#op-builtin-eq-string)）、C ABI 变参 `'...'` 实参（[`ffi-c-variadic`](09-layout-and-ffi.md#ffi-c-variadic)）以及 `typeof(expr)`（[`ct-typeof`](08-comptime-and-metaprog.md#ct-typeof)）。

### conv-numeric-explicit

**严格禁止隐式数值转换** `[DONE]`

- 不同整数类型之间（如 `i32` ↔ `i64`、`i32` ↔ `u32`）、不同浮点类型之间（`f32` ↔ `f64`）、整数与浮点之间以及 `enum` 与整数之间**严格禁止隐式转换**，必须使用显式 `cast[TargetType](expr)`（见 [`conv-explicit-cast`](#conv-explicit-cast)；`enum` 转换边界见 [`type-enum-discriminant`](#type-enum-discriminant)）。
- 唯一与底层 C ABI 封送相关的例外是 C ABI 变参调用 `'...'` 位置的默认参数提升（如 `f32 → f64` 及窄于目标 C `int` 的小整数 / `bool` 提升，详见 [`ffi-c-variadic`](09-layout-and-ffi.md#ffi-c-variadic)），该规则仅适用于 `'...'` 变参实参边界，不适用于固定形参或普通 Ink 表达式。

### conv-implicit

**隐式转换严格白名单** `[DONE]`

隐式转换**仅**适用于按值传递 / 初始化 / 赋值，以及 `&const T` 只读引用的合法绑定与临时物化（见 [`call-param-const-ref`](04-calls-and-lifecycle.md#call-param-const-ref)）；**不适用于可写 `&T` 引用绑定**（除允许的多态向上绑定外，见 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)）。除下列 5 类白名单条目及其按 [`conv-implicit-composition`](#conv-implicit-composition) 允许的两段式组合外，不存在其他隐式转换：

#### conv-implicit-literal

**未定型数字表达式求值、推导顺序与定型**

- **未定型类型域与严格同类约束**：
  - 未定型整数表达式（编译器内部不可拼写类型 `comptime_int`，以精确任意精度整数语义求值）**仅**按期望内置**整型**（`i8`–`i64`、`u8`–`u64`、`isize`、`usize`）定型，**不**隐式定型为浮点型（如 `const f: f64 = 1;` 非法，须写 `1.0`）；定型落地时在编译期校验最终精确值落在目标整型闭区间 `[T.MIN, T.MAX]` 内，超界报编译错误。
  - 未定型浮点表达式（内部不可拼写类型 `comptime_float`，以确定性 IEEE 754 `f64` 精度求值，与 [`arith-float`](#arith-float) 一致，不支持 `%` 与位运算）**仅**按期望内置**浮点型**（`f32`、`f64`）定型；字面量本身超出 `f64` 有限范围直接报编译错误；定型至 `f32` 时按 IEEE 754 向最近偶数舍入，若有限值超出 `f32` 有限范围导致溢出为 `±Inf` 则报编译期范围溢出错误。
- **求值与推导顺序（纯未定型算术闭合，优先于默认定型与外层目标下推）**：
  1. **纯未定型表达式先求值，再定型**。若全部操作数都是同类未定型数字，先按[主文法](../Ink-grammar-Rules.bnf)的 `UnaryExpr`、`MulExpr` 至 `BitOrExpr` 分组，在 `comptime_int` 或 `comptime_float` 域内求值。结果保持未定型，直到外层定型边界才校验范围。不提前采用默认类型 `i64` / `f64`，也不把外层期望类型下推到中间运算。
     - 此规则适用于括号分组、一元 `+` 和 `-`、二元 `+`、`-`、`*`、`/`。整数还支持一元 `~` 以及二元 `%`、`&`、`|`、`^`、`<<`、`>>`。
     - 纯 `comptime_int` 除法 `/` 与取余 `%` 遵循 [`arith-int-div-rem`](#arith-int-div-rem) 的向零截断与被除数同号余数规则；按位取反 `~v` 按无限位宽二进制补码语义定义为 `-(v + 1)`（故 `~0 == -1`，定型为有符号整型合法、定型为无符号整型报范围错误，无符号全 1 应显式写作 `~cast[u8](0)` 或 `0xFF`）；右移 `>>` 为任意精度二进制补码算术右移（正数补 `0`、负数补 `1`）；
     - 纯 `comptime_int` 表达式中发生除零（`1 / 0`、`1 % 0`）、负移位量（`1 << -1`、`1 >> -1`）或左移结果超出编译器编译期整数位宽上限时，直接报编译错误；
     - 由此，`const b: i32 = 1 + 2;`、`const a: i8 = -128;`、`const y: i8 = 128 - 1;`、`const mask: u8 = (1 << 8) - 1;` 均在 `comptime_int` 域分别求得 `3`、`-128`、`127`、`255` 后合法定型；而 `const x: i8 = 127 + 1;` 求得 `comptime_int(128)`，在定型至 `i8` 时因超出 `[-128, 127]` 直接报**编译期范围溢出错误**（不会下推为 `i8` 后按运行期回绕产生 `-128`；若需运行期回绕语义，须使至少一侧为具体整型，如 `cast[i8](127) + 1`）。
  2. **纯未定型比较运算**：当 `==`、`!=`、`<`、`<=`、`>`、`>=` 两侧均为 `comptime_int`（或均为 `comptime_float`）时，直接在未定型域按精确值比较，结果类型为 `bool`（不先默认定型为 `i64`）。
  3. **与具体类型混合的二元运算**：
     - 普通算术、按位与比较运算（`+`、`-`、`*`、`/`、`%`、`&`、`|`、`^`、`==`、`!=`、`<`、`<=`、`>`、`>=`）：若一侧为具体数值类型 `T` 而另一侧为同类未定型表达式（如 `x + 1`、`x + (1 + 2)`、`x == 0`、`arr[i + 1]`），先求得未定型侧的精确值，再按 `T` 定型并执行编译期范围校验，整表达式随后成为具体类型 `T` 的普通运算（运行期按 [`arith-int-wrapping`](#arith-int-wrapping)–[`arith-comptime-vs-fold`](#arith-comptime-vs-fold) 执行）；具体数值类型与异类未定型混用（如 `f64 + 1`、`i32 + 1.0`）直接报类型错误；
     - 移位运算（`<<`、`>>` 及 `<<=`、`>>=`，对齐 [`arith-int-shift`](#arith-int-shift) 允许任意整型作为右操作数）：
       - 左侧为具体整型 `T`、右侧为 `comptime_int`（如 `x << 3`）：在显式 `comptime` 求值上下文下按 [`arith-comptime-vs-fold`](#arith-comptime-vs-fold) 校验 `0 <= rhs < bitWidth(T)` 后定型为 `usize`；在普通运行期表达式中，右侧 `comptime_int` 按 [`type-literal-default`](#type-literal-default) 默认定型为 `i64`（超出 `i64` 范围报编译错误），随后按运行期掩码 `rhs & (N - 1)` 执行（编译器可对 `< 0` 或 `>= N` 的常量移位量发出静态告警，不阻断合法运行期语义）；
       - 左侧为 `comptime_int`、右侧为运行期具体整型 `S`（如 `1 << shift`）：左侧不采纳右侧移位量类型 `S`，若外层存在具体期望整型 `E`（如 `const m: u32 = 1 << shift;`）则将 `E` 下推给左侧 `comptime_int` 定型校验（结果类型为 `E`），无期望类型时左侧按 [`type-literal-default`](#type-literal-default) 默认定型为 `i64`（结果类型为 `i64`）。
- **局部双向期望类型下推与阻断边界**：
  - **向下透传期望类型 `E` 的构造**：
    1. 括号分组 `(expr)`；
    2. 单层可空期望类型 `?U`（按 [`conv-implicit-composition`](#conv-implicit-composition) 剥离最外层 1 层 `?` 下推 `U`）；
    3. `IfExpr`（[`branch-result-type`](05-expressions-and-flow.md#branch-result-type)）、`??`（[`op-nullable-ops`](05-expressions-and-flow.md#op-nullable-ops)）与立即调用无标注 `lambda` 的返回体（[`closure-type-inference`](04-calls-and-lifecycle.md#closure-type-inference)）；
    4. `CollectionLiteral`（[`op-collection-literal`](05-expressions-and-flow.md#op-collection-literal)）、元组字面量 `(e1, e2, ...)`（期望 `tuple[E1, E2, ...]` 时逐位下推 `Ei`）、`RangeExpr`（期望 `Range*[E]` 或内置下标期望 `usize` 时下推 `E`，见 [`type-builtin-range`](#type-builtin-range)）以及 `cast[E](expr)`（[`conv-explicit-cast`](#conv-explicit-cast)）；
    5. 带显式类型标注（外置 `BindingTarget : ElemE`）的 `for-in` / `comptime for` 对有下界 `RangeExpr` 与数组列表 / 重复字面量源的受限下推（见 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in) 与 [`ct-for`](08-comptime-and-metaprog.md#ct-for)）；
    6. 移位表达式 `lhs << rhs` / `lhs >> rhs` 当左侧为 `comptime_int` 且右侧为具体整型时，仅向左侧 `lhs` 下推外层期望整型 `E`。
  - **阻断下推的边界**：
    - 纯未定型算术表达式（如 `1 + 2`、`127 + 1`）先闭合求值再于顶层校验定型，不把外层期望类型下推至子节点执行定宽运算；
    - 含非纯未定型子表达式的一般一元 / 二元算术与位运算（如 `(if (c) 1 else 2) + 3`、`(opt ?? 0) + 1`）**不**将外层期望类型向下透传给子表达式——子表达式按自身无期望上下文独立推导后参与二元运算规则（例如 `const bad: i32 = (if (c) 1 else 2) + 3;` 中 `if` 独立落地为 `i64`，整表达式类型为 `i64`，赋给 `i32` 按 [`conv-numeric-explicit`](#conv-numeric-explicit) 报编译错误；需要 `i32` 时应写作 `cast[i32](if (c) 1 else 2) + 3` 或拆出带类型标注的中间绑定）；
    - 一旦绑定或子表达式到达 [`type-literal-default`](#type-literal-default) 落地边界成为具体类型，后续引用不再回溯重定型。

```ink
func literalTypingOrderDemo(cond: bool, shift: u8) -> void {
    // 1. 纯未定型算术在 comptime_int 域闭合求值，再于定型边界按期望类型校验
    const a: i32 = 1;
    const b: i32 = 1 + 2;                          // OK: comptime_int(3) -> i32
    const c: i8 = -128;                            // OK: comptime_int(-128) -> i8
    const d: i8 = 128 - 1;                         // OK: comptime_int(127) -> i8
    const mask: u8 = (1 << 8) - 1;                 // OK: comptime_int(255) -> u8（避免先下推 u8 导致 1 << 8 掩码归零）
    const maxU64: u64 = (1 << 64) - 1;             // OK: 任意精度中间值 2^64 - 1 合法定型为 u64
    // const err1: i8 = 127 + 1;                   // Error: comptime_int(128) 超出 i8 范围（不回绕为 -128）
    // const err2: u8 = ~0;                        // Error: comptime_int(-1) 超出 u8 范围；无符号全 1 写作 ~cast[u8](0) 或 0xFF

    // 2. 显式运行期定宽回绕：至少一侧为具体整型
    const wrapped: i8 = cast[i8](127) + 1;         // OK: i8 运行期加法按 arith-int-wrapping 回绕为 -128

    // 3. 移位与期望类型下推
    const bit: u32 = 1 << shift;                   // OK: 外层期望 u32 下推至左侧 1，结果为 u32
    const defaultShift = 1 << shift;               // OK: 无期望类型时左侧 1 默认定型为 i64

    // 4. 独立绑定落地边界与非纯未定型算术阻断下推
    var arr: array[i32, 5] = [1, 2, 3, 4, 5];
    const s1 = arr[1..3];                          // OK: 下标下推 usize，1..3 定型为 Range[usize]
    const rTyped: Range[usize] = 1..3;             // OK: 显式标注下推 usize
    const s2 = arr[rTyped];                        // OK: Range[usize] 匹配下标要求
    const rDefault = 1..3;                         // OK: 无期望类型，于本语句落地为 Range[i64]
    // const badSlice = arr[rDefault];             // Error: Range[i64] 不可用作切片下标（要求 Range[usize]）
    const okBranch: i32 = if (cond) 1 + 2 else 3;  // OK: IfExpr 下推 i32 至各分支
    // const badArith: i32 = (if (cond) 1 else 2) + 3; // Error: 含运行期子表达式的 + 不透传 i32，if 落地为 i64
    _ = (a, b, c, d, mask, maxU64, wrapped, bit, defaultShift, s1, s2, rDefault, okBranch);
}
```

#### conv-implicit-nullable

**可空包装与 `null` 转换**

- `T` → `?T`（仅自动包装一层，不自动多层嵌套，`T` 不得为 `void`）；
- `null` → 任意 `?T`。

#### conv-implicit-polymorphic

**继承与接口多态转换（无对象切片，经指针 / 引用传递）**

`class` 采用 C++ 风格值/内联 RAII 语义（[`mem-class-raii`](03-memory-and-ownership.md#mem-class-raii)），**严格禁止按值向上转型（Object Slicing，例如将 `Derived` 值直接赋给或按值传入 `Base` 槽位）**。运行期多态向上转型仅允许通过以下指针或引用形态发生（保留完整动态类型与虚分派）：

- **指针多态向上转型（零重分配，支持 `new` / `delete` 堆多态与普通对象指针）**：
  - `*Derived` → `*Base` 或 `*const Base`，`*const Derived` → `*const Base`（单对象指针零拷贝调整，保留动态虚表，`delete` 经虚析构 `__deinit__` 销毁实际派生类；禁止经 `*Base` 做数组步进或切片覆写）；
  - `*T`（`T` 实现对象安全接口 `Interface`，涵盖 `struct`、`class`、`enum`、`union` 及内置类型）或 `*SubIface` → `*Interface` 或 `*const Interface`，以及 `*const T` / `*const SubIface` → `*const Interface`（零重分配构造双槽胖指针 `{data_ptr, vtable_ptr}`，虚表内嵌类型擦除析构释放槽供 `delete` 销毁具体对象；见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism) 与 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)）。
- **引用多态绑定（`&Base` / `&const Base` 与 `&Interface` / `&const Interface`，详见 [`call-param-const-ref`](04-calls-and-lifecycle.md#call-param-const-ref) 与 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)）**：
  - `Derived` 左值（或 `&Derived` / `&const Derived`）→ `&const Base`（只读零拷贝直绑），`Derived` `MutablePlace`（或 `&Derived`）→ `&Base`（可变借用直绑，禁止对非 `#[final]` 的 `&Base` 执行整体赋值或 `move`，杜绝对象切片）；
  - 任意实现对象安全接口 `Interface` 的类型 `T`（或 `&T` / `&SubIface` / `*p` 解引用结果）→ `&const Interface` / `&Interface`（构造零堆分配引用胖指针 `{data_ptr, vtable_ptr}`，见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)）。

#### conv-implicit-view-ptr

**数组、切片、引用与指针的只读性转换**（元素类型 `T` 严格不变；指针与引用的 `class` 与 `interface` 向上转型见 [`conv-implicit-polymorphic`](#conv-implicit-polymorphic)）

- **可变左值 `array[T, N]`**（`MutablePlace`，排除 `#[packed]` 字段及其内联嵌套成员，见 [`layout-packed`](09-layout-and-ffi.md#layout-packed)） → `mut_slice[T]` 或 `slice[T]`；
- **只读左值 `array[T, N]`**（`ConstPlace`，含 `.rodata` 的 `comptime const` 数组，排除 `#[packed]` 字段及其内联嵌套成员） → 仅允许转为只读 `slice[T]`，禁止转为 `mut_slice[T]`；
- **临时右值 `array[T, N]`**（`Rvalue`，如 `[1, 2, 3]`） → 允许转为只读 `slice[T]`，禁止转为 `mut_slice[T]`（临时数组寿命止于所在完整语句结束，跨语句保留该切片属悬垂 UB，见 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime) 与 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）；
- **单向只读退化**：`mut_slice[T]` → `slice[T]`、`*T` → `*const T`、`*Interface` → `*const Interface`、`&T` → `&const T`、`&Interface` → `&const Interface`（反向严格禁止；`slice[Derived]` / `mut_slice[Derived]` 禁止隐式转为 `slice[Base]` / `mut_slice[Base]`，避免数组步幅错位）。

#### conv-implicit-callable

**函数值与闭包转换**（详见 [`closure-fn-value`](04-calls-and-lifecycle.md#closure-fn-value)）

- **任意非 `comptime` Ink `lambda`（无捕获、按值/移动捕获或按引用捕获），或默认 Ink ABI 的非 `comptime` 自由函数、`static` 方法、局部函数（局部函数恒禁止捕获）** → 签名兼容的默认 Ink ABI `func(...) -> R`（匿名闭包擦除为 RAII 拥有型双槽胖指针 `{fn_ptr, env_ptr}`，槽位宽度见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)；有捕获时将闭包环境独占分配于堆上并在 `__deinit__` 中确定性析构与释放，无捕获 `lambda`、自由函数、`static` 方法与局部函数的 `env_ptr` 为空、零堆分配；若捕获了局部引用或指针，超期调用属 UB，见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)；**禁止 `comptime func` 与 `comptime lambda` 转换为运行期 `func(...) -> R` 函数值**）；
- **无捕获非 `comptime` `lambda[]`（含省略捕获列表的无捕获 `lambda`），或对应 ABI 的非 `comptime` 自由函数、`static` 方法、局部函数** → 签名与 ABI 兼容的非 Ink `#[abi(...)]` 函数类型（退化为单槽纯裸函数指针，宽度与对齐遵循目标 C ABI，见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)；带捕获 `lambda` 严格禁止转换至非 Ink ABI 函数类型）。

#### conv-implicit-composition

**两段式隐式转换组合规则与边界**

上述 5 类隐式转换允许按固定两段式顺序组合，一次隐式转换序列**至多执行 2 步**（阶段 1 至多 1 步 + 阶段 2 至多 1 步）：

- **阶段 1（非可空核心转换，0 或 1 步）**：恒等（0 步），或从以下 4 类非可空核心转换中应用至多 1 步：
  - [`conv-implicit-literal`](#conv-implicit-literal)（未定型数字表达式定型）；
  - [`conv-implicit-polymorphic`](#conv-implicit-polymorphic)（`*Derived` → `*Base` / `*const Base`、`*const Derived` → `*const Base`、`*T` / `*SubIface` → `*Interface` / `*const Interface`、`*const T` / `*const SubIface` → `*const Interface`、`&Derived` → `&Base` / `&const Base`、`&const Derived` → `&const Base`、`&T` / `&SubIface` → `&Interface` / `&const Interface`；多级继承向上转型或经基类继承获得的接口向上转型均计为单步）；
  - [`conv-implicit-view-ptr`](#conv-implicit-view-ptr)（`array[T, N]` → `mut_slice[T]` / `slice[T]`、`mut_slice[T]` → `slice[T]`、`*T` → `*const T`、`*Interface` → `*const Interface`、`&T` → `&const T`、`&Interface` → `&const Interface`；可变数组直接转为 `slice[T]` 计为单步）；
  - [`conv-implicit-callable`](#conv-implicit-callable)（兼容闭包 / 自由函数 / `static` 方法 / 局部函数 → 默认 Ink ABI 或非 Ink `#[abi(...)]` 函数类型）。
  - 以上 4 类核心转换值域互不衔接，**互不串接**。
- **阶段 2（单层可空包装，0 或 1 步）**：恒等（0 步），或在阶段 1 产出中间类型 `U`（`U` 不得为 `void` 或引用类型 `&W` / `&const W`）之后应用至多 1 次 [`conv-implicit-nullable`](#conv-implicit-nullable) 的单层包装 `U → ?U`。
- **`null` 字面量直达规则**：`null → ?T`（`T` 非 `void` 且非引用，含 `??U`，代表最外层为空）直接作为单步 [`conv-implicit-nullable`](#conv-implicit-nullable) 完成（不经过阶段 1，也不继续叠加包装）。
- **双向期望类型下推**：当上下文期望类型为 `?U`（`U` 非 `void`）且源表达式既不与 `?U` 精确匹配、亦非 `null` 时，剥离最外层 1 层 `?`，将 `U` 作为阶段 1 的期望类型下推给源表达式（不递归剥离第二层 `?`）；阶段 1 成功后在阶段 2 包装为 `?U`。由此支持未定型数字表达式按 `U` 定型并校验范围、无标注形参 `lambda` 按 `U` 推导参数类型（见 [`closure-type-inference`](04-calls-and-lifecycle.md#closure-type-inference)）等。
- **明确禁止的组合与前置约束继承**：
  1. **禁止多层自动可空包装**：阶段 2 至多执行 1 次，禁止 `T → ?T → ??T`、`1 → i32 → ?i32 → ??i32` 或 `new Derived() → *Base → ?*Base → ??*Base`（仅当源表达式静态类型本身已为 `?T` 时，允许按“0 步阶段 1 + 1 步阶段 2”单层包装为 `??T`）；
  2. **禁止可空容器内部协变与反向组合**：不允许穿透已存在的外层 `?` 对内层执行隐式转换——`?*Derived → ?*Base`、`?*T → ?*Interface`、`?*T → ?*const T`、`?mut_slice[T] → ?slice[T]`、`?array[T, N] → ?slice[T]` 与 `?lambda → ?func(...)` 均**非法**（须显式通过 `if`、`?.` 或解包重建表达）；
  3. **完整继承阶段 1 地点、只读性与对齐边界**：叠加阶段 2 不放宽阶段 1 的任何限制——`ConstPlace` 数组禁止转为 `?mut_slice[T]`；`#[packed]` 成员禁止经数组/切片转换进入 `?slice[T]`；临时右值数组转 `?slice[T]` 后仅在当前语句内有效，跨语句使用属 UB（[`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）；
  4. **重载匹配等级**：单步与两段式组合转换在函数重载决议中的优先级由 [`call-overload-ranking`](04-calls-and-lifecycle.md#call-overload-ranking) 规定。

```ink
func takeOptSlice(s: ?slice[i32]) -> void {}

func compositionDemo(optDerived: ?*Derived, optMutPtr: ?*i32) -> void {
    const a: ?i32 = 1;                       // OK: comptime_int -> i32 -> ?i32（两段式）
    const b: ?*Base = new Derived();         // OK: *Derived -> *Base -> ?*Base（两段式）
    defer delete b;

    var x: i32 = 0;
    const p: ?*const i32 = &x;               // OK: *i32 -> *const i32 -> ?*const i32（两段式）
    const f: ?func(i32) -> i32 = lambda(v) => v + 1; // OK: 双向推导出 v: i32，擦除后包装为 ?func(...)

    var arr: array[i32, 3] = [1, 2, 3];
    const s1: ?slice[i32] = arr;             // OK: MutablePlace array -> slice -> ?slice
    takeOptSlice([1, 2, 3]);                 // OK: 临时数组 -> slice -> ?slice（语句结束销毁临时数组）

    const opt1: ?i32 = a;
    const nested: ??i32 = opt1;              // OK: 源类型已为 ?i32，仅执行 1 次阶段 2 包装

    // const bad1: ??i32 = 1;                // Error: 禁止叠加两层可空包装（阶段 2 至多 1 次）
    // const bad2: ??*Base = new Derived();  // Error: 禁止叠加两层可空包装
    // const bad3: ?*Base = optDerived;      // Error: 禁止 ?*Derived -> ?*Base 可空内部协变
    // const bad4: ?*const i32 = optMutPtr;  // Error: 禁止 ?*T -> ?*const T 可空内部协变
    _ = (p, move(f), s1, nested, optDerived, optMutPtr);
}
```

### conv-explicit-cast

**显式转换原语（`cast` / `dynCast` / `checkCast` / `constCast` / `ptrCast`）与编译期接口限定投影（`implOf`）** `[DONE]`

Ink 不设中缀 `CastExpr`（关键字 `as` 仅用于模块导入别名），所有显式值转换与编译期接口限定投影统一通过 6 个**编译器特殊原语（Special Form）**表达（复用 `PostfixExpr` 与 `NamedType` 泛型实参语法；符号归属与消歧见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)）：

- **通用 Special Form 约束**：
  - 5 个值转换原语（`cast`、`dynCast`、`checkCast`、`constCast`、`ptrCast`）**仅限直接调用形态 `<name>[TargetType](expr)`**（严格 1 个编译期 `type` 位置实参与 1 个位置值实参，禁止命名实参、参数包展开、作为独立函数值传递或取地址）；其表达式结果地点分类恒为 **`Rvalue`**（[`place-category`](03-memory-and-ownership.md#place-category)）；
  - `implOf[T, Iface]` **仅限编译期接口限定投影形态**（严格 2 个编译期 `type` 位置实参，必须紧接 `.Member` 消费，禁止孤立使用或加 `(...)` 直接调用）；
  - 除下列各原语明确放行的规则外，其余转换组合一律报编译错误。

#### 1. `cast[TargetType](expr) -> TargetType`（静态显式转换：零陷阱）

专用于静态可判定的标量转换与 [`conv-implicit`](#conv-implicit) 隐式白名单的显式书写：

- **整型 ↔ 整型**（覆盖 `i8`–`i64` / `u8`–`u64` / `isize` / `usize`）：
  - **宽 → 窄**：保留低位截断（truncate）；
  - **窄 → 宽**：按**源类型**决定扩展方式（有符号源类型做符号扩展，无符号源类型做零扩展）；
  - **同宽有 / 无符号互转**：按二进制补码位模式重解释；
  - 运行期不触发陷阱；显式 `comptime` 求值上下文下对具体整型的 `cast` 与运行期执行相同截断 / 扩展 / 位重解释（对未定型数字表达式如 `cast[i8](-128)`、`cast[i8](127 + 1)` / `cast[u8](300)` 则按下方隐式白名单 [`conv-implicit-literal`](#conv-implicit-literal) 执行编译期范围校验；如需对字面量常量结果按目标位宽截断，须先定型为具体整型再转换，如 `cast[i8](cast[i64](127) + 1)`）。
- **浮点 ↔ 整型与浮点 ↔ 浮点**（`f32` / `f64`）：
  - **浮点 → 整型**：统一采用**饱和向零截断（Saturating Truncation）**——`NaN` 映射为 `0`，大于等于目标整型上限（含 `+Inf`）夹紧至 `T.MAX`，小于等于目标整型下限（含 `-Inf`）夹紧至 `T.MIN`，范围内向零截断小数部分；**运行期与 `comptime` 统一采用饱和截断语义**，无 UB、不触发陷阱（底层指令映射见 [`arch-sema-target`](architecture.md#arch-sema-target)）；
  - **整型 → 浮点**：IEEE 754 向最近偶数舍入（不溢出）；
  - **`cast[f32](f64)` / `cast[f64](f32)`**：`f64 → f32` 按 IEEE 754 向最近偶数舍入（超范围变为 `±Inf`，保留 `NaN`）；`f32 → f64` 无损精确提升。
- **`bool` ↔ 整型**：
  - 允许单向 `cast[Int](boolVal)`（`false → 0`、`true → 1`）；
  - **禁止 `cast[bool](intVal)`**（与 [`op-nullable-ops`](05-expressions-and-flow.md#op-nullable-ops) 一致，判断非零须显式写 `x != 0`）。
- **`char` ↔ 整型**：
  - 允许 `cast[Int](charVal)`（按无符号 32 位 Unicode 码点转目标整型，宽转窄截断）；
  - 仅允许 `cast[char](u8Val)`（`0..=255` 恒为合法 Unicode 标量值）；
  - **禁止 `u32` 及其他整型直接 `cast[char](...)`**（防止伪造代理项或超界码点破坏 `char` 不变量）；任意整数构造字符由 `std.core` 提供 `char.fromU32(x) -> ?char`。
- **纯标量 `enum` ↔ 整型**：
  - 所有 `enum` 均允许 `cast[Int](e)`（按底层判别值宽度截断 / 扩展）；**禁止**整数强转为 `enum`（详见 [`type-enum-discriminant`](#type-enum-discriminant)）。
- **隐式白名单显式化与同类型恒等**：
  - 任意满足 [`conv-implicit`](#conv-implicit) 白名单的转换（含双向期望类型下推的未定型数字表达式定型如 `cast[i32](42)`、`cast[i32](1 + 2)`、`cast[?*u8](null)`、`T -> ?T`、`*Derived -> *Base` / `*const Base`、`*T -> *Interface` / `*const Interface`、数组 / 视图 / 指针只读退化、函数值 / 闭包转换，以及 [`conv-implicit-composition`](#conv-implicit-composition) 允许的两段式组合转换如 `cast[?i32](1)`、`cast[?*Base](new Derived())`、`cast[?*const i32](&x)`）及同类型恒等 `cast[T](T)`，均允许通过 `cast[TargetType](expr)` 显式写出（仅限显式标量转换如具体 `i64 → i32` **不**自动与 `T → ?T` 合并于单次 `cast[?i32](myI64)` 中，须先 `cast[i32](myI64)` 再按需隐式包装）。
- **`cast` 显式禁令（由专用原语分担）**：
  - **禁止**动态向下转型或跨接口转型（使用 `dynCast` / `checkCast`）；
  - **禁止**按值对象切片（`Derived -> Base`）；
  - **禁止**可空解包 `?T -> T`（使用 `checkCast`、`?.` 或 `??`）；
  - **禁止**原生指针去只读（使用 `constCast`）与原生指针类型重解释（使用 `ptrCast`）；
  - **禁止**整数 ↔ 指针转换（使用 `p.addr()` 与 `(*T).fromAddr(addr)` / `(*const T).fromAddr(addr)`）。

#### 2. `dynCast[TargetType](expr) -> ?TargetType`（动态指针转型）

`dynCast` 用于多态 `class` 指针与接口存在类型指针的动态向下转型 / 跨接口转型（不转移所有权、不释放对象）。运行期动态类型不匹配或输入为 `null` 时返回 `null`。

- **类型约束**：`TargetType` 必须为非可空的 `*Target` 或 `*const Target`（其中 `Target` 为具体 `class`、实现接口的具体类型或对象安全 `interface`）；`expr` 的静态类型必须为同只读级别的多态指针 `*BaseClass` / `?*BaseClass` / `*Interface` / `?*Interface`（目标为 `*Target` 或 `*const Target`）或 `*const BaseClass` / `?*const BaseClass` / `*const Interface` / `?*const Interface`（目标仅允许 `*const Target`，禁止借 `dynCast` 去除只读限定）。
- **运行期与 `comptime` 语义**：当 `expr` 求值为 `null` 或所指对象动态类型不满足 `Target` 时返回 `null`；满足时返回包装为 `?TargetType` 的非空指针（零堆分配、不触发陷阱、不改变对象所有权，可直接衔接 `?.`、`??` 与 `checkCast`；对悬垂或非法指针调用属 UB）。
- **静态可达性诊断**：若静态可证明必不可能成立（例如对 `#[final]` 类指针转型至无关类或未实现接口），直接报编译错误（与 [`op-type-test-is`](05-expressions-and-flow.md#op-type-test-is) 一致）；若静态可证明必成立（如向上转型或泛型单态化后源目标同类型），合法放行（非泛型代码中可发出冗余转换告警）。

#### 3. `checkCast[TargetType](expr) -> TargetType`（运行期检查解包与断言转型：失败确定性陷阱）

用于调用方断言运行期必然成立的可空解包与多态指针向下转型 / 跨接口转型（结果直接为非可空或解包一层后的 `TargetType`）：

- **允许形态**：
  1. **单层可空解包**：`?T → T`（含 `??U → ?U`，其中 `TargetType` 不得为 `void`；若 `T` 不可隐式拷贝，要求 `expr` 为右值或显式 `move(opt)` 转移所有权）；
  2. **多态指针向下 / 跨接口转型**：`*Base` / `?*Base` / `*Interface` / `?*Interface` → `*Target`（或 `*const Target`），以及 `*const Base` / `?*const Base` / `*const Interface` / `?*const Interface` → `*const Target`（`Target` 为具体 `class`、具体实现类型或对象安全接口，禁止去除只读限定；同时检查非空与动态类型，失败触发确定性陷阱）。
- **失败契约**：
  - 运行期遇 `null` 或动态类型不匹配时，触发**确定性运行期陷阱**（底层映射见 [`arch-sema-target`](architecture.md#arch-sema-target)）；
  - 显式 `comptime` 求值上下文下失败直接报**编译错误**；普通运行期表达式中的常量必失败 `checkCast` 遵循 [`arith-comptime-vs-fold`](#arith-comptime-vs-fold) 的 as-if 原则（允许告警，保留运行期陷阱，不得误阻断不可达分支）。
- **静态校验**：禁止静态可证明必不可能成立的转型（如无关值类型互转、`#[final]` 类转无关类 / 未实现接口），亦禁止替代 `cast`、`constCast` 或 `ptrCast`；泛型单态化后源目标同类型时合法放行（非泛型处可发冗余告警）。

#### 4. `constCast[TargetType](expr) -> TargetType`（原生指针显式去 / 加只读）

`constCast` 只能改变原生指针的只读限定（编译期 `comptime` 求值禁止执行，见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)）。

- **允许形态**：仅允许 `*const T ↔ *T`、`?*const T ↔ ?*T`、`*const Interface ↔ *Interface` 与 `?*const Interface ↔ ?*Interface`，要求**目标指向类型与可空层数与源类型严格一致**（禁止借 `constCast` 同时更改指向类型或剥离 `?`）。
- **未定义行为边界**：运行期经由去只读指针写入只读内存（如 `.rodata` 或 `const` 局部变量）属未定义行为（UB）。

#### 5. `ptrCast[TargetType](expr) -> TargetType`（单槽原生指针与 FFI 裸函数指针重解释）

`ptrCast` 不得移除只读限定，不得在指针与整数之间转换（编译期 `comptime` 求值禁止执行，见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)）。

- **允许形态**（始终保持可空性一致——非空对非空、单层 `?` 对单层 `?`，且要求目标数据指针为**单槽具体或不透明类型指针**，禁止双槽 `*Interface` / `*const Interface` 参与 `ptrCast`）：
  1. **单槽原生数据指针重解释（保只读或增只读）**：`*T → *U`、`*const T → *const U`、`*T → *const U`（及对应的单层可空形态）；**禁止 `*const T → *U`**（同时去只读与改类型须显式组合 `constCast` 与 `ptrCast`）；
  2. **非 Ink `#[abi(...)]` 单槽裸函数指针重解释**：允许非 Ink `#[abi(...)]` 单槽裸函数指针之间互转；当目标平台满足 `functionPointerByteWidth == pointerByteWidth`（见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)）时，允许 `*u8` / `*const u8` 转为非 Ink 裸函数指针（支持 `dlsym` / `GetProcAddress` 动态符号加载），反向**仅允许**非 Ink 裸函数指针转为只读 **`*const u8`**（禁止直接转为可变 `*u8`，杜绝绕过 `constCast` 经函数指针剥离只读限定；及对应单层可空形态；以不匹配 ABI 或签名调用、或向代码指针写入均属 UB；禁止默认 Ink ABI 双槽 `func(...) -> R` 参与）。
- **整数 ↔ 指针与视图禁令**：**禁止**使用 `ptrCast` 执行整数 ↔ 指针转换（常规指针偏移与对齐通过 `std.core` 的 `p.byteOffset(delta)` / `p.alignUp(align)` 完成，底层地址转换统一收口至 `p.addr() -> usize` 与 `(*T).fromAddr(addr: usize) -> ?*T` / `(*const T).fromAddr(addr: usize) -> ?*const T`，`0` 映射为 `null`）；**禁止**对 `slice` / `mut_slice` 或双槽 `*Interface` 使用 `ptrCast`。
- **运行期重解释解引用的有效位型边界**：经 `ptrCast` 或 `fromAddr` 得到的指针解引用读取目标值时，底层字节须满足目标类型的对齐要求与递归有效位型不变量（包括 `bool`、`char`、非空指针、封闭 `enum` 判别值、`class` 虚表与 RAII 内部不变量，违约读出非法位模式属 UB，详见 [`layout-ffi-validity`](09-layout-and-ffi.md#layout-ffi-validity) 与 [`mem-union-pod`](03-memory-and-ownership.md#mem-union-pod)）。

#### 6. `implOf[T, Iface]`（编译期接口限定投影，与 [`op-type-test-is`](05-expressions-and-flow.md#op-type-test-is) 的编译期 `T is U` 对称）

- **操作数与零装箱约束**：接受 2 个编译期 `type` 位置实参——第 1 实参 `T` 求值为具体类型或泛型模板类型参数，第 2 实参 `Iface` 求值为接口类型（含带泛型实参的接口，如 `Converter[i32]`），且 `T` 静态满足 `T is Iface`（含接口继承链，如 `T` 实现子接口 `Sub : Base` 时允许 `implOf[T, Base]`；按 [`iface-self-inheritance`](06-oop-and-interfaces.md#iface-self-inheritance)，非 `#[final]` 的 `class` 仅实现非 `Self` 依赖接口并自动沿继承链传递给派生类）；**不要求 `Iface` 满足对象安全条件**（[`iface-object-safety`](06-oop-and-interfaces.md#iface-object-safety)），对 `struct`、`enum`、`union`、`class` 及内置类型 `extend` 统一零装箱生效。
- **语法与编译期接口限定视图（免外层括号、禁止独立逃逸）**：`implOf[T, Iface]` 在类型位直接走 `NamedType`、在表达式位直接走 `PostfixExpr`（无需外层括号），产出编译期接口限定视图，**既不是独立运行期类型，也不是一等普通 `type` 值**，必须紧接成员投影消费：
  1. **关联类型投影**：`implOf[T, Iface].Assoc`（含泛型关联类型 `implOf[T, Iface].Rebind[Args]`、动态成员名 `implOf[T, Iface].$(name)`、链式 `implOf[T, Iface].Iter.Item`、嵌套 `implOf[implOf[T, I1].Iter, I2].Item` 与可空 `?implOf[T, Iface].Assoc`），唯一投影至 `T` 实现 `Iface` 时的对应关联类型并求值为编译期 `type` 值（模板定义点内遵循 [`gen-two-phase`](07-generics.md#gen-two-phase) 与 [`extend-orphan`](06-oop-and-interfaces.md#extend-orphan) 保留为抽象依赖关联类型，实例化点解析为该无重叠唯一实现）；
  2. **方法限定调用**：在表达式位允许 `implOf[T, Iface].method(receiver, ...)`（实例方法）以及 `implOf[T, Iface].staticMethod(...)` / `comptime` 方法，唯一分派至 `T` 对 `Iface` 的实现；
  3. **禁止孤立使用**：不接后续 `.Member` 而将 `implOf[T, Iface]` 直接用作变量 / 形参 / 返回类型（如 `var x: implOf[User, JsonCodec];`）、绑定至 `type` 常量（如 `comptime const Q: type = implOf[User, JsonCodec];`）、作为泛型类型实参、传入 `typeInfo(...)` / `==` 或直接追加 `(...)` 调用，一律报编译错误。

```ink
func castDemo(x: i32, f: f64, b: bool, c: char, p: *const u8, addr: usize, shapePtr: *const Shape, opt: ?i32) -> void {
    const lo: u8 = cast[u8](x);                             // OK: 低位截断
    const sat: i64 = cast[i64](f);                          // OK: 饱和向零截断（NaN -> 0）
    const flag: i32 = cast[i32](b);                         // OK: false -> 0, true -> 1
    const cp: u32 = cast[u32](c);                           // OK: Unicode 码点
    const ascii: char = cast[char](cast[u8](65));           // OK: u8 -> char 恒合法
    const mp: *u8 = constCast[*u8](p);                      // OK: 显式去只读（写入只读区属 UB）
    const ip: *i32 = ptrCast[*i32](mp);                     // OK: 原生指针类型重解释
    const raw: usize = mp.addr();                           // OK: 取地址值
    const optP: ?*u8 = (*u8).fromAddr(addr);                // OK: 按地址构造可空指针（0 -> null）
    const maybeCircle: ?*const Circle = dynCast[*const Circle](shapePtr); // OK: 动态向下转型（失败返回 null）
    const mustVal: i32 = checkCast[i32](opt);               // OK: 运行期检查解包（null 时确定性 trap）
    // const badBool: bool = cast[bool](x);                 // Error: 禁止 Int 转 bool
    // const badChar: char = cast[char](cp);                // Error: 禁止 u32 转 char，使用 char.fromU32(cp)
    // const badPtr = ptrCast[*u8](addr);                   // Error: 禁止整数转指针，使用 (*u8).fromAddr(addr)
    // const badStrip = ptrCast[*i32](p);                   // Error: ptrCast 禁止剥离只读性，须显式配合 constCast
    // const badDown = cast[*const Circle](shapePtr);       // Error: cast 禁止动态向下转型，使用 dynCast / checkCast
    _ = (lo, sat, flag, cp, ascii, ip, raw, optP, maybeCircle, mustVal);
}
```

---

## 4. 整数、浮点数运算、溢出与常量折叠语义

以下整数规则对全位宽整型（`i8`–`i64` / `u8`–`u64` / `isize` / `usize`）统一生效，浮点规则对 `f32` / `f64` 统一生效（后端指令映射见 [`arch-sema-target`](architecture.md#arch-sema-target)）。

### arith-int-wrapping

**运行期加、减、乘、一元运算与按位运算** `[DONE]`

- 运行期 `+`、`-`、`*` 与有符号整型一元 `-` 统一采用目标位宽的**二进制补码回绕（wrapping）**语义，不触发运行期陷阱。
- **一元 `+` 与无符号一元 `-`**：一元 `+` 对全部内置整型为恒等运算；**禁止对无符号整型（`u8`–`u64` / `usize`）直接使用一元 `-`**（防意外回绕；如需二进制补码取反，显式写作 `0 - x` 或先通过 `cast[...]` 转为有符号整型）。
- **按位运算**：二元 `&`、`|`、`^` 与一元按位取反 `~` 适用于全位宽内置整型（不适用于浮点与 `bool`）。

### arith-int-div-rem

**运行期除法与取余** `[DONE]`

- **向零截断与余数符号**：
  - 所有有符号与无符号整型的 `/` 均采用**向零截断（truncation toward zero）**（例如 `-7 / 3 == -2`、`7 / -3 == -2`、`-7 / -3 == 2`）；
  - `%` 为**截断取余（remainder）**，满足恒等式 `(lhs / rhs) * rhs + (lhs % rhs) == lhs`（除下方 `T.MIN / -1` 回绕特例外），非零余数的符号始终与**被除数 `lhs`** 相同（例如 `-7 % 3 == -1`、`7 % -3 == 1`、`-7 % -3 == -1`）；
  - 显式 `comptime` 求值上下文下的合法除法与取余同样遵循本条向零截断与被除数同号余数规则。
- **除零（`rhs == 0`）**：对所有有符号与无符号整型统一触发**运行期陷阱**（底层运行期错误映射见 [`arch-sema-target`](architecture.md#arch-sema-target)）。
- **有符号最小值除以 `-1`**：全位宽统一采用**回绕语义**，不触发运行期陷阱：
  - `T.MIN / -1` 结果为 `T.MIN`；
  - `T.MIN % -1` 结果为 `0`。

### arith-int-shift

**运行期移位** `[DONE]`

- 有符号整型 `>>` 为**算术右移**（补符号位）；无符号整型 `>>` 为**逻辑右移**（补 `0`）。
- 右操作数允许为任意整型（`<<=` 与 `>>=` 复合赋值右操作数亦同），实际移位量按目标位宽掩码取模 **`rhs & (N - 1)`**（8 / 16 / 32 / 64 位分别 `& 7` / `& 15` / `& 31` / `& 63`），无分支、不触发陷阱（操作数包含未定型 `comptime_int` 时的求值与定型规则见 [`conv-implicit-literal`](#conv-implicit-literal)）。

### arith-comptime-vs-fold

**显式编译期求值 vs 运行期常量折叠** `[DONE]`

- **显式编译期求值上下文**（包括 `comptime const`、`comptime(...)`、`comptime if / for`、数组长度、泛型值实参、属性实参、纯未定型数字表达式求值与定型 [`conv-implicit-literal`](#conv-implicit-literal) 等）：
  - 发生加减乘 / 一元取负溢出、除零、`T.MIN / -1`、`T.MIN % -1`、移位量 `< 0` / `>= N` 或定型落地超界时，一律**报编译错误**（因此 `const x: i8 = 127 + 1;` 作为纯 `comptime_int` 表达式在定型至 `i8` 时报编译错误）。
- **普通运行期表达式的编译器常量折叠**：
  - 仅适用于已定型为具体整型的普通运行期表达式（例如 `const a: i8 = 127; const x: i8 = a + 1;` 或 `const x: i8 = cast[i8](127) + 1;`），严格遵守**运行期 as-if 语义**（参见 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order)）；
  - 常量加减乘溢出、`T.MIN / -1`、越界移位按运行期回绕 / 掩码规则折叠（允许发出静态告警，但**不得**将合法运行期语义变成编译错误）；
  - 常量除零保留运行期陷阱（不得按 UB 消除，且不得在静态不可达分支如 `if (false)` 中错误阻断编译）。

### arith-float

**浮点数运算、比较、`%` 禁用与 `comptime` IEEE 754 语义** `[DONE]`

- **IEEE 754 算术**：`f32` 与 `f64` 的 `+`、`-`、`*`、`/` 与一元 `+`、`-` 严格遵循 IEEE 754 binary32 / binary64 语义；运行期浮点除零不触发陷阱（`+x / 0.0 → +Inf`、`-x / 0.0 → -Inf`、`0.0 / 0.0 → NaN`）。
- **禁止浮点 `%`**：`f32` 与 `f64` **不支持 `%` / `%=` 运算符**（编译期直接报类型错误）；浮点截断取余由 `std.core` / 数学库以具名方法（如 `rem` / `fmod`）显式提供。
- **IEEE 754 比较与 `NaN`**：
  - `+0.0 == -0.0` 为 `true`；
  - 任一操作数为 `NaN` 时，ordered 比较 `==`、`<`、`<=`、`>`、`>=` 一律返回 `false`，unordered 比较 `!=` 一律返回 `true`（特别地，`NaN != NaN` 为 `true`）。
- **`comptime` 浮点与常量折叠**：编译期浮点算术与运行期保持 IEEE 754 一致，允许在 `comptime` 求值并物化 `±Inf` 与 `NaN`（`std.core` 亦提供 `f32.INF` / `f64.INF` / `f32.NAN` / `f64.NAN` 等常量；编译器可对字面量浮点除零发出静态告警）。
