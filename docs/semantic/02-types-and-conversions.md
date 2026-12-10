# 02. 类型系统、内置类型、字面量与类型转换 `[DONE]`

本册定义 Ink 的内置基础类型、`void` 边界、内置复合类型与标准库类型的划分、字面量默认推导、隐式转换白名单，以及全位宽整数运算、溢出与常量折叠语义。

- **前置参考**：[01-basic-concepts.md](01-basic-concepts.md)（`std.builtin` 与 Prelude）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`Type`、`NamedType`、`FuncType`、`RangeExpr`、`UnaryExpr`、`CastExpr`）

---

## 1. 内置基础类型与 `void` 边界

### type-builtin-scalar

**内置基础类型** `[DONE]`

以下基础类型均归属 `std.builtin` 并通过隐式 Prelude 可见（见 [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin)）：

- **定宽整数**：`i8`、`i16`、`i32`、`i64`、`u8`、`u16`、`u32`、`u64`。
- **目标指针等宽整数**：`isize`、`usize`，位宽由编译目标指针位宽决定（32 位目标为 32 位，64 位目标为 64 位，内部目标接口见 [`arch-sema-target`](architecture.md#arch-sema-target)），用于数组长度、切片长度、下标及内存大小表达。
- **浮点数**：`f32`、`f64`（IEEE 754 单精度 / 双精度）。
- **其他标量**：`bool`、`char`（32 位 Unicode 标量值）、`void`。
- **编译期元类型、反射元信息族与语法片段类型**：`type`、`Code[Kind]`、`CodeKind`、`AttrRetention`、`MetaTarget`、`DecoratorMode`、`TypeInfo`、`FieldInfo`、`MethodInfo`、`VariantInfo`、`ParamInfo`、`AttrInfo`，仅限编译期使用，受 [`ct-only-types`](08-comptime-and-metaprog.md#ct-only-types) 纯编译期类型传染规则约束。

### type-void

**`void` 与 `tuple[]` 的严格区分** `[DONE]`

- `void` 与 0 元组 `tuple[]`（字面量 `()`）为**严格不同的类型**。
- `void` **仅允许**出现在以下位置：
  1. 函数、方法或 Lambda 的返回类型；
  2. 编译期 `type` 值比较的操作数。
- **禁止**将 `void` 用作变量类型、字段类型、函数形参类型、数组 / 切片 / 指针 / 元组元素类型以及可空类型 `?void`：
  - 无类型原始字节指针统一使用 `ptr[u8]` / `const_ptr[u8]`；
  - FFI 不透明对象统一配合 `#[LinkImport] struct Name;` 使用 `?ptr[Name]`（参见 [`layout-repr-c`](09-layout-and-ffi.md#layout-repr-c)）；
  - 需要零大小占位值类型时（例如泛型占位或无载荷结果），统一使用 `tuple[]`（`()`）。
- 在返回类型为 `void` 的函数体内，允许 `return expr;` 当且仅当 `expr` 的静态类型为 `void`（与 C++ 一致）。
- 单表达式箭头体 `lambda(...) => expr` 当 `expr` 的静态类型为 `void` 时，推导返回类型为 `-> void`。

```ink
func noop() -> void {}
func forward() -> void { return noop(); }  // OK: expr 静态类型为 void

const unit: tuple[] = ();                  // OK: 零大小占位值类型
// var x: void;                            // Error: 禁止用作变量类型
// var p: ?void = null;                    // Error: 禁止 ?void
```

---

## 2. 内置复合类型、内置协议类型与标准库类型边界

设计原则：**凡涉及编译器原生布局 / ABI / 语义特判或语法脱糖直接依赖的底层类型与协议，其声明归属 `std.builtin`（扩展方法与协议实现由标准库 `extend` 挂载）；凡纯标准 Ink 代码即可实现的动态数据结构与算法归属标准库。**完整归属、保留级别与消歧路径统一以 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved) 为准。

### type-builtin-compound

**编译器内置复合类型与 `string`** `[DONE]`

- **`array[T, N]`**：连续内联定长存储；无上下文期望类型时，`[1, 2, 3]` 与 `[0; 4]` 默认推导为 `array[T, N]`。
- **`slice[T]` 与 `mut_slice[T]`**：
  - `slice[T]` 为只读原生 `{ptr, len}` 视图，`mut_slice[T]` 为可变原生 `{ptr, len}` 视图；
  - 扩展方法分别由标准库 `extend slice[T]` 与 `extend mut_slice[T]` 提供；
  - 元素类型 `T` 保持严格类型不变（Invariant）。
- **`ptr[T]` 与 `const_ptr[T]`**：
  - `ptr[T]` 为可变非空底层原生指针，`const_ptr[T]` 为只读非空底层原生指针；可空形态统一使用 `?ptr[T]` / `?const_ptr[T]`；
  - 用于原生非 GC 内存与 FFI，目标类型 `T` 保持严格类型不变（Invariant）；
  - **取地址（前缀 `&x`，对应 BNF `UnaryExpr`）**：对 `MutablePlace` 产出 `ptr[T]`，对 `ConstPlace` 产出 `const_ptr[T]`（地点分类见 [`place-category`](03-memory-and-ownership.md#place-category)，受 [`mem-quadrant`](03-memory-and-ownership.md#mem-quadrant)、[`escape-temp-ptr-capture`](03-memory-and-ownership.md#escape-temp-ptr-capture) 与 [`layout-packed`](09-layout-and-ffi.md#layout-packed) 约束）；
  - **解引用（前缀 `*p`，对应 BNF `UnaryExpr`）**：对 `ptr[T]` 产出 `MutablePlace`，对 `const_ptr[T]` 产出 `ConstPlace`；
  - **成员访问**：非空指针 `p.field` / `p.method(...)` 自动解引用；可空指针配合 `p?.field` / `p?.method(...)` 使用。
- **`tuple[T1, ...]`、`?T`、`func(...) -> R`、`Code[Kind]`**：均为编译器内置复合类型。
- **`string`**：编译器内置不可变 UTF-8 底层布局，字符串字面量落在静态只读区，扩展方法由标准库 `extend string` 提供。

### type-builtin-runtime

**编译器内置运行期反射元信息与 GC 跨界句柄** `[DONE]`

以下类型因强依赖编译器元数据生成、运行时 GC 表 ABI 或编译器硬编码语义特判，统一归属 `std.builtin`（软预声明，见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)）：

- **`RuntimeTypeInfo`**：运行期只读反射元数据类型（`IsComptimeOnly = false`、`unmanaged`、非 FFI 安全）；由编译器为标注 `#[reflect]` 的类型在 `.rodata` 自动生成静态常量，并通过 `class` vtable 头部指针槽支持多态动态反射（详见 [`reflect-runtime`](08-comptime-and-metaprog.md#reflect-runtime)）。
- **`Weak[T]`**：基于运行时 Weak Handle Table 的弱引用值句柄（`unmanaged`、禁止 `comptime` 物化、非 FFI 安全），要求 `T` 为 `class`；目标对象迁移时自动更新，目标被 GC 回收后自动置 `null`。
- **`GcRoot[T]`**：基于运行时 Root Table 的显式强根值句柄（`unmanaged`、禁止 `comptime` 物化、非 FFI 安全），要求 `T` 为 `class`；通过 `GcRoot.alloc(obj)` 登记并通过 `root.free()` 显式注销（栈上临时使用配合 `defer root.free();`），用于在非 GC 原生内存中安全持有 `class`（详见 [`mem-quadrant`](03-memory-and-ownership.md#mem-quadrant)）。

### type-builtin-range

**编译器内置 `Range` 族与迭代协议接口** `[DONE]`

为保证 `RangeExpr` 与 `for-in` 语法脱糖零外部库依赖，以下轻量值结构体与协议接口的声明归属 `std.builtin`（软预声明，见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)），具体扩展方法与协议实现由标准库 `extend` 挂载：

- **`Range` 6 族形态映射**（与 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf) `RangeExpr` 的 6 种形态严格一一对应）：

| `RangeExpr` 形态 | `std.builtin` 具名轻量 `struct` | `Iterable`（`for-in`） | `__contains__`（`in` / `!in`） | 切片 / 容器下标 |
| :--- | :--- | :---: | :---: | :---: |
| `a..b` | `Range[T]` | 支持 | 支持 | 支持 |
| `a..=b` | `RangeInclusive[T]` | 支持 | 支持 | 支持 |
| `a..` | `RangeFrom[T]` | 支持 | 支持 | 支持 |
| `..b` | `RangeTo[T]` | 不支持（无起点） | 支持 | 支持 |
| `..=b` | `RangeToInclusive[T]` | 不支持（无起点） | 支持 | 支持 |
| `..` | `RangeFull` | 不支持（无起点） | 支持 | 支持 |

- **端点类型规则**：双端范围（`a..b`、`a..=b`）要求两端具有一致类型——若一端为未定型数字字面量而另一端为具体数值类型 `T`，则未定型字面量按 `T` 定型并做编译期范围校验（如 `0..len` 中 `0` 定型为 `usize`）；若两端均为未定型字面量，则按 [`type-literal-default`](#type-literal-default) 定型；不同具体数值类型之间遵循 [`conv-numeric-explicit`](#conv-numeric-explicit) 报编译错误。
- **迭代协议接口**：`Iterable` 与 `Iterator` 接口声明归属 `std.builtin`，作为 `for-in` 脱糖目标协议（签名与脱糖规则见 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in)）；仅上表中有下界的 3 种形态（`Range[T]`、`RangeInclusive[T]`、`RangeFrom[T]`）实现 `Iterable`，无下界的 3 种形态（`RangeTo[T]`、`RangeToInclusive[T]`、`RangeFull`）因无迭代起点不实现 `Iterable`。

### type-stdlib-bridge

**标准库动态集合与字面量协议桥接** `[DONE]`

- **动态集合**：`Map[K, V]`（及 `List[T]`、`Set[T]` 等）由纯标准 Ink 代码在标准库模块中实现（**不归属 `std.builtin`**，Prelude 归属见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)）；字面量 `[:]` / `["k": v]` 在无上下文期望类型时默认绑定标准库 `Map[K, V]`，有上下文期望类型时支持按字面量协议构造目标类型。

---

## 3. 字面量推导与隐式 / 显式转换

### type-literal-default

**字面量无上下文默认类型** `[DONE]`

在没有上下文期望类型时，各字面量的默认类型如下：

- **整数字面量**：默认推导为 `i64`（若数值超出 `i64` 范围，必须存在上下文期望类型或显式标注 / `as` 转换，否则报编译错误）；
- **浮点字面量**：默认推导为 `f64`；
- **字符字面量**：`char`；
- **字符串字面量**：`string`；
- **布尔字面量**：`true` / `false` 为 `bool`。

### conv-numeric-explicit

**严格禁止隐式数值转换** `[DONE]`

- 不同整数类型之间（如 `i32` ↔ `i64`、`i32` ↔ `u32`）、不同浮点类型之间（`f32` ↔ `f64`）以及整数与浮点之间**严格禁止隐式转换**，必须使用显式 `as`（对应 BNF `CastExpr`）。

### conv-implicit

**隐式转换严格白名单** `[DONE]`

隐式转换**仅**适用于按值传递 / 初始化 / 赋值，以及 `const ref` 形参的合法临时物化（见 [`call-param-const-ref`](04-calls-and-lifecycle.md#call-param-const-ref)）；**绝不适用于可写 `ref` 形参绑定**（见 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)）。除下列 5 类白名单条目外，不存在其他隐式转换：

#### conv-implicit-literal

**未定型数字字面量定型**

未定型整数或浮点字面量按期望数值类型定型，并在编译期执行精确范围与溢出校验。

#### conv-implicit-nullable

**可空包装与 `null` 转换**

- `T` → `?T`（仅自动包装一层，不自动多层嵌套，`T` 不得为 `void`）；
- `null` → 任意 `?T`。

#### conv-implicit-polymorphic

**继承与接口多态转换**

- **引用向上转型**：派生 `class` → 基类 `class`（零拷贝，保留动态类型；见 [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch)）；
- **存在类型向上转型（仅限 `class` 与子接口）**：满足接口的 `class` 实例（或子接口存在类型） → 满足对象安全条件 [`iface-object-safety`](06-oop-and-interfaces.md#iface-object-safety) 的 `interface`（零堆装箱分配，直接构造 `{obj_ptr, vtable_ptr}`；`struct` / `enum` / `union` 及内置值类型禁止隐式转换或装箱至运行期存在类型，仅用于静态泛型 `where (T is Interface)` 约束，见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)）。

#### conv-implicit-view-ptr

**数组、切片与指针的只读性安全转换**（元素或目标类型 `T` 本身严格不变）

- **可变左值 `array[T, N]`**（`MutablePlace`，排除 `#[packed]` 字段，见 [`layout-packed`](09-layout-and-ffi.md#layout-packed)） → `mut_slice[T]` 或 `slice[T]`；
- **只读左值 `array[T, N]`**（`ConstPlace`，含 `.rodata` 的 `comptime const` 数组，排除 `#[packed]` 字段） → 仅允许转为只读 `slice[T]`，禁止转为 `mut_slice[T]`；
- **临时右值 `array[T, N]`**（`Rvalue`，如 `[1, 2, 3]`） → 仅允许在**完整调用语句的实参位置**临时转为只读 `slice[T]`（临时数组寿命延续至该完整语句结束；禁止用于初始化 / 赋值给跨语句变量，亦禁止转为 `mut_slice[T]`，见 [`escape-temp-array-slice`](03-memory-and-ownership.md#escape-temp-array-slice)）；
- **单向只读退化**：`mut_slice[T]` → `slice[T]`、`ptr[T]` → `const_ptr[T]`（反向严格禁止；`ptr[Cat]` 禁止隐式转为 `ptr[Animal]`，`slice[Cat]` / `mut_slice[Cat]` 禁止隐式转为 `slice[Animal]` / `mut_slice[Animal]`）。

#### conv-implicit-callable

**函数值与闭包转换**（详见 [`closure-fn-value`](04-calls-and-lifecycle.md#closure-fn-value)）

- **任意 Ink `lambda`（无捕获或带捕获）或默认 Ink ABI 自由函数** → 签名兼容的默认 Ink ABI `func(...) -> R`（匿名闭包擦除为 16 字节 `{fn_ptr, env_ptr}` 胖指针；有捕获时装箱至 GC 堆，无捕获与自由函数 `env_ptr` 为空、零堆分配；见 [`closure-capture-value`](04-calls-and-lifecycle.md#closure-capture-value)）；
- **无捕获 `lambda[]` 或对应 ABI 自由函数** → 签名与 ABI 兼容的非 Ink `#[abi(...)]` 函数类型（退化为 8 字节纯裸函数指针；带捕获 `lambda` 严格禁止转换至非 Ink ABI 函数类型）。

---

## 4. 整数运算、溢出与常量折叠语义

以下规则对全位宽整型（`i8`–`i64` / `u8`–`u64` / `isize` / `usize`）统一生效，并与 InkVM 指令语义对齐。

### arith-int-wrapping

**运行期加、减、乘与一元取负** `[DONE]`

- 运行期 `+`、`-`、`*` 与一元 `-` 统一采用目标位宽的**二进制补码回绕（wrapping）**语义，不触发运行期陷阱。

### arith-int-div-rem

**运行期除法与取余** `[DONE]`

- **除零（`rhs == 0`）**：对所有有符号与无符号整型统一触发**运行期陷阱**（底层运行期错误映射见 [`arch-sema-target`](architecture.md#arch-sema-target)）。
- **有符号最小值除以 `-1`**：全位宽统一采用**回绕语义**，不触发运行期陷阱：
  - `T.MIN / -1` 结果为 `T.MIN`；
  - `T.MIN % -1` 结果为 `0`。

### arith-int-shift

**运行期移位** `[DONE]`

- 有符号整型 `>>` 为**算术右移**（补符号位）；无符号整型 `>>` 为**逻辑右移**（补 `0`）。
- 右操作数允许为任意整型，实际移位量按目标位宽掩码取模 **`rhs & (N - 1)`**（8 / 16 / 32 / 64 位分别 `& 7` / `& 15` / `& 31` / `& 63`），无分支、不触发陷阱。

### arith-comptime-vs-fold

**显式编译期求值 vs 运行期常量折叠** `[DONE]`

- **显式编译期求值上下文**（包括 `comptime const`、`comptime(...)`、`comptime if / match / for`、数组长度、泛型值实参、属性实参、未定型字面量定型等）：
  - 发生加减乘 / 一元取负溢出、除零、`T.MIN / -1`、`T.MIN % -1` 或移位量 `< 0` / `>= N` 时，一律**报编译错误**。
- **普通运行期表达式的编译器常量折叠**：
  - 严格遵守**运行期 as-if 语义**（参见 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order)）；
  - 常量加减乘溢出、`T.MIN / -1`、越界移位按运行期回绕 / 掩码规则折叠（允许发出静态告警，但**不得**将合法运行期语义变成编译错误）；
  - 常量除零保留运行期陷阱（不得按 UB 消除，且不得在静态不可达分支如 `if (false)` 中错误阻断编译）。
