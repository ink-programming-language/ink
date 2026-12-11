# 02. 类型系统、内置类型、字面量与类型转换 `[DONE]`

本册定义 Ink 的内置基础类型、`void` 边界、内置复合类型与标准库类型的划分、枚举判别值语义、字面量默认推导、隐式转换白名单、显式转换 `as` 规则矩阵，以及整数与浮点数运算、溢出与常量折叠语义。

- **前置参考**：[01-basic-concepts.md](01-basic-concepts.md)（`std.builtin`、`std.core` 与 Prelude）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`Type`、`NamedType`、`FuncType`、`EnumCaseDecl`、`EnumVariant`、`RangeExpr`、`UnaryExpr`、`CastExpr`）

---

## 1. 内置基础类型与 `void` 边界

### type-builtin-scalar

**内置基础类型** `[DONE]`

以下基础类型均归属 `std.builtin` 并通过隐式 Prelude 可见（见 [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin)）：

- **定宽整数**：`i8`、`i16`、`i32`、`i64`、`u8`、`u16`、`u32`、`u64`。
- **目标指针等宽整数**：`isize`、`usize`，位宽由编译目标指针位宽决定（32 位目标为 32 位，64 位目标为 64 位，内部目标接口见 [`arch-sema-target`](architecture.md#arch-sema-target)），用于数组长度、切片长度、下标及内存大小表达。
- **浮点数**：`f32`、`f64`（IEEE 754 单精度 / 双精度）。
- **其他标量**：`bool`、`char`（32 位 Unicode 标量值）、`void`。
- **编译期元类型、反射元信息族与语法片段类型**：`type`、`Code[Kind]`、`CodeKind`、`AttrRetention`、`MetaTarget`、`DecoratorMode`、`TypeInfo`、`FieldInfo`、`MethodInfo`、`VariantInfo`、`DiscriminantValue`、`ParamInfo`、`AttrInfo`，仅限编译期使用，受 [`ct-only-types`](08-comptime-and-metaprog.md#ct-only-types) 纯编译期类型传染规则约束。

### type-void

**`void` 与 `tuple[]` 的严格区分** `[DONE]`

- `void` 与 0 元组 `tuple[]`（字面量 `()`）为**严格不同的类型**。
- `void` **仅允许**出现在以下位置：
  1. 函数、方法、Lambda 及 `FuncType` 的返回类型；
  2. 编译期 `type` 表达式与元编程位置：`type` 值比较、`typeof(voidExpr)`（见 [`ct-typeof`](08-comptime-and-metaprog.md#ct-typeof)）、`typeInfo(void)`、`using` 类型别名、`assoc` 关联类型绑定，以及仅将模板参数用于上述合法 `void` 位置的泛型实例化（如 `template[R: type] func call(f: func() -> R) -> R` 代入 `R = void`）。
- **禁止**将 `void` 用作变量类型、字段类型、函数形参类型、数组 / 切片 / 指针 / 元组元素类型以及可空类型 `?void`：
  - 无类型原始字节指针统一使用 `ptr[u8]` / `const_ptr[u8]`；
  - FFI 不透明对象统一配合 `#[linkImport] struct Name;` 使用 `?ptr[Name]`（参见 [`layout-repr-c`](09-layout-and-ffi.md#layout-repr-c)）；
  - 需要零大小占位值类型时（例如泛型占位或无载荷结果），统一使用 `tuple[]`（`()`）。
- 在返回类型为 `void` 的函数体内，允许裸 `return;`、省略函数体末尾的 `return`，以及 `return expr;` 当且仅当 `expr` 的静态类型为 `void`（与 C++ 一致）；非 `void` 函数的所有可达控制流路径均须显式 `return` 兼容值。
- 单表达式箭头体 `lambda(...) => expr` 当 `expr` 的静态类型为 `void` 时，推导返回类型为 `-> void`。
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

设计原则：**凡涉及编译器原生布局 / ABI / 语义特判的底层基元类型归属 `std.builtin`；凡语言语法脱糖直接依赖但可用零依赖 Ink 源码表达的核心类型、协议接口与内置类型核心实现归属随编译器默认加载的 `std.core` 核心包（编译期绑定机制见 [`arch-sema-core-items`](architecture.md#arch-sema-core-items)）；凡依赖动态集合或 OS / 运行时能力的数据结构与算法归属上层标准库模块。**完整归属、保留级别与消歧路径统一以 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved) 为准。

### type-builtin-compound

**编译器内置复合类型与 `string`** `[DONE]`

- **`array[T, N]`**：连续内联定长存储；无上下文期望类型时，`[1, 2, 3]` 与 `[0; 4]` 默认推导为 `array[T, N]`。
- **`slice[T]` 与 `mut_slice[T]`**：
  - `slice[T]` 为只读原生 `{ptr, len}` 视图，`mut_slice[T]` 为可变原生 `{ptr, len}` 视图，均属于 **`IsStackOnly`（仅限栈上非逃逸视图）**，禁止存入 `class` 字段、运行期全局变量、动态容器或擦除装箱闭包（详见 [`mem-stack-only`](03-memory-and-ownership.md#mem-stack-only)）；空切片（`len == 0`）规范表示为 `{null, 0}`，显式降格非托管裸指针原语 `asPtr()` / `asMutPtr()` 分别返回可空 `?const_ptr[T]` / `?ptr[T]`（`len == 0` 时返回 `null`，不破坏 `ptr[T]` / `const_ptr[T]` 非空不变量，详见 [`escape-slice-raw-ptr`](03-memory-and-ownership.md#escape-slice-raw-ptr)）；
  - 核心基础扩展方法与 `Iterable` 协议实现分别由 `std.core` 通过 `extend slice[T]` 与 `extend mut_slice[T]` 提供（随隐式 Prelude / 默认加载的 `std.core` 自动可用），其余高阶算法扩展由上层标准库提供；
  - 元素类型 `T` 保持严格类型不变（Invariant）。
- **`ptr[T]` 与 `const_ptr[T]`**：
  - `ptr[T]` 为可变非空底层原生指针，`const_ptr[T]` 为只读非空底层原生指针；可空形态统一使用 `?ptr[T]` / `?const_ptr[T]`；
  - **类型构造层硬约束**：目标类型 `T` **必须为 `unmanaged` 类型（见 [`mem-unmanaged-def`](03-memory-and-ownership.md#mem-unmanaged-def)）或 FFI 不透明类型（见 [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol)）**；禁止构造指向 `void`、`IsStackOnly`、`class`、`string`、运行期存在类型 `interface`、默认 Ink ABI 函数值或含托管引用复合类型的裸指针；目标类型 `T` 保持严格类型不变（Invariant）；
  - **取地址（前缀 `&x`，对应 BNF `UnaryExpr`）**：对 `MutablePlace` 产出 `ptr[T]`，对 `ConstPlace` 产出 `const_ptr[T]`（地点分类见 [`place-category`](03-memory-and-ownership.md#place-category)，要求 `T` 满足上述 `unmanaged` 目标约束，并受 [`mem-quadrant`](03-memory-and-ownership.md#mem-quadrant)、[`escape-temp-ptr-capture`](03-memory-and-ownership.md#escape-temp-ptr-capture) 与 [`layout-packed`](09-layout-and-ffi.md#layout-packed) 约束，禁止对 `class` 字段、来源未知 `ref`/`const ref` 形参、`[ref]`/`[const ref]` 捕获及 `slice`/`mut_slice` 元素取 `&`）；
  - **解引用（前缀 `*p`，对应 BNF `UnaryExpr`）**：对 `ptr[T]` 产出 `MutablePlace`，对 `const_ptr[T]` 产出 `ConstPlace`（禁止解引用 FFI 不透明类型指针）；
  - **成员访问与自动解引用边界**：非空指针 `p.field` / `p.0` / `p.method(...)` 执行**单层自动解引用**（不递归穿透多级 `ptr[ptr[T]]`）；当 `ptr[T]` / `const_ptr[T]` 自身（含 `extend`）与目标类型 `T` 存在同名方法（如 `addr()`、`byteOffset(...)`）时，**指针自身方法优先**，访问目标同名成员须显式写作 `(*p).member`；`ptr[T]` / `const_ptr[T]` 不支持直接下标 `p[i]`（须显式写 `(*p)[i]` 或通过 `p.byteOffset(...)` 偏移）；可空指针配合 `p?.field` / `p?.0` / `p?.method(...)` 使用。
- **`tuple[T1, ...]`、`?T`、`func(...) -> R`、`Code[Kind]`**：均为编译器内置复合类型。
- **`string`**：编译器内置的 **GC 托管不可变 UTF-8 单槽指针对象** `{obj_ptr}`（指向不可变对象 `[Header | len | utf8_bytes... | '\0']`，零内部指针，非 `unmanaged`、非 FFI 安全，槽位布局与 GC 追踪契约见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)）；
  - 字符串字面量与 `comptime` 物化产出的 `string` 带静态只读对象头（`Immortal/Static` 标志，GC 跳过搬迁与回收）及末尾 `'\0'` 哨兵直接发射至 `.rodata`，零运行期堆分配；
  - 零拷贝字节视图与子串切片由 `std.core` 的 `extend string` 方法产出只读 `slice[u8]`（`IsStackOnly`，由栈上 GC 托管内部指针保活与随迁，见 [`mem-stack-only`](03-memory-and-ownership.md#mem-stack-only) 与 [`mem-quadrant`](03-memory-and-ownership.md#mem-quadrant)；若显式通过 `asPtr()` 降格为非托管裸指针则受 [`escape-slice-raw-ptr`](03-memory-and-ownership.md#escape-slice-raw-ptr) 约束），其余高阶文本扩展由上层标准库提供。

### type-builtin-runtime

**编译器内置运行期反射元信息与 GC 跨界句柄** `[DONE]`

以下类型因强依赖编译器元数据生成、运行时 GC 表 ABI 或编译器硬编码语义特判，统一归属 `std.builtin`（软预声明，见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)）：

- **`RuntimeTypeInfo`**：运行期只读反射元数据类型（`IsComptimeOnly = false`、`unmanaged`、非 FFI 安全）；由编译器为标注 `#[reflect]` 的类型在 `.rodata` 自动生成静态常量（其内部名称、字段/方法表及 Tag 元数据表均以 `.rodata` 只读裸指针 `const_ptr[u8]` 与长度 `usize` 存储，不直接持有 `string`、`slice[T]` 或可搬迁 / 可回收的 GC 堆对象引用，故严格满足 `unmanaged`），并通过 `class` vtable 头部指针槽支持多态动态反射（详见 [`reflect-runtime`](08-comptime-and-metaprog.md#reflect-runtime)）。
- **`Weak[T]`**：基于运行时 Weak Handle Table 的弱引用值句柄（`unmanaged`、禁止 `comptime` 物化、非 FFI 安全），要求 `T` 为 `class`；目标对象迁移时自动更新，目标被 GC 回收后自动置 `null`。
- **`GcRoot[T]`**：基于运行时 Root Table 的显式强根值句柄（`unmanaged`、禁止 `comptime` 物化、非 FFI 安全），要求 `T` 为 `class`；通过 `GcRoot.alloc(obj)`（或显式 `GcRoot[MyClass].alloc(obj)`，支持泛型类型限定名推导，见 [`gen-deduction`](07-generics.md#gen-deduction)）登记并通过 `root.free()` 显式注销（栈上临时使用配合 `defer root.free();`），用于在非 GC 原生内存中安全持有 `class`（详见 [`mem-quadrant`](03-memory-and-ownership.md#mem-quadrant)）。

### type-builtin-range

**`std.core` 范围族与迭代协议接口** `[DONE]`

为保证 `RangeExpr` 与 `for-in` 语法脱糖不依赖上层标准库（仅依赖编译器随附的零依赖核心包 `std.core`），以下轻量值结构体、协议接口及其面向内置类型的核心实现均以纯 Ink 源码定义于 **`std.core`**（软预声明并经隐式 Prelude 自动可见，见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)；编译器通过内部语言项 / 知名符号表绑定脱糖目标，见 [`arch-sema-core-items`](architecture.md#arch-sema-core-items)）：

- **`Range` 6 族形态映射**（与 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf) `RangeExpr` 的 6 种形态严格一一对应）：

| `RangeExpr` 形态 | `std.core` 具名轻量 `struct` | `Iterable`（`for-in`） | `__contains__`（`in` / `!in`） | 切片 / 容器下标 |
| :--- | :--- | :---: | :---: | :---: |
| `a..b` | `Range[T]` | 支持 | 支持 | 支持 |
| `a..=b` | `RangeInclusive[T]` | 支持 | 支持 | 支持 |
| `a..` | `RangeFrom[T]` | 支持 | 支持 | 支持 |
| `..b` | `RangeTo[T]` | 不支持（无起点） | 支持 | 支持 |
| `..=b` | `RangeToInclusive[T]` | 不支持（无起点） | 支持 | 支持 |
| `..` | `RangeFull` | 不支持（无起点） | 支持 | 支持 |

- **端点类型规则**：双端范围（`a..b`、`a..=b`）要求两端具有一致类型（支持整数、浮点、`char` 及支持顺序比较的自定义类型）——若一端为未定型数字字面量而另一端为同类具体数值类型 `T`，则未定型字面量按 `T` 定型并做编译期范围校验（如 `0..len` 中 `0` 定型为 `usize`）；若两端均为未定型字面量，则按 [`type-literal-default`](#type-literal-default) 定型；不同具体数值类型之间遵循 [`conv-numeric-explicit`](#conv-numeric-explicit) 报编译错误。
- **迭代协议接口与包级孤儿自洽**：
  - `Iterable` 与 `Iterator` 接口均定义于 **`std.core`**，作为 `for-in` 脱糖目标协议（签名与脱糖规则见 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in)）；
  - `Range` 6 族的 `__contains__` 直接作为结构体成员方法定义于 `std.core`，无需额外导入即可使用 `x in r` / `x !in r`；
  - 仅上表中有下界的 3 种形态（`Range[T]`、`RangeInclusive[T]`、`RangeFrom[T]`）且**仅当端点类型 `T` 为内置整数类型或 `char` 时**实现 `Iterable`（浮点 `f32`/`f64` 等不可离散步进类型以及无下界的 `RangeTo[T]` / `RangeToInclusive[T]` / `RangeFull` 不实现 `Iterable`）；`for-in` 迭代倒置范围（`a > b`）为空迭代（执行 0 轮，不触发陷阱），`RangeInclusive[T]` 在 `b == T.MAX` 时通过内部耗尽状态安全结束而不触发回绕或死循环；
  - 由于 `Iterable` 定义在 `std.core` 包内，按包级孤儿规则（[`extend-orphan`](06-oop-and-interfaces.md#extend-orphan)），`std.core` 内部模块为 `std.builtin` 内置类型（`array[T, N]`、`slice[T]`、`mut_slice[T]`）及同包 `Range` 族编写 `extend ... : Iterable` 均天然合法，无需任何孤儿规则特例。

### type-alias-using

**透明类型别名 `using`（`TypeAliasDecl` / `LocalTypeAliasDecl`）** `[DONE]`

- **完全透明别名**：`using Alias = Expr;`（含带 `TemplateHeader` 的泛型别名，右侧 `Expr` 必须在编译期求值为 `type` 值，允许求值为 `void`）**不创建新的名义类型**，其静态类型身份与求值结果类型完全等同——对函数重载、类型相等、`is` / `!is`、`as` 转换、`typeInfo` 以及 `extend` 孤儿规则（[`extend-orphan`](06-oop-and-interfaces.md#extend-orphan)）均完全透明（不能用局部别名绕过外部类型的孤儿规则限制）。
- **构造与扩展穿透**：当 `Alias`（或泛型别名实例 `Alias[Args]`）展开为具体 `struct` / `class` / `union` / `enum` 时，允许直接通过 `Alias(...)` / `Alias.Variant` 构造或作为 `extend Alias` 目标（等价于作用于底层展开类型）。
- **环检测**：直接或间接的 `using` 循环定义（含无限展开的泛型别名递归）按 [`basic-decl-order`](01-basic-concepts.md#basic-decl-order) 在编译期直接报错。

### type-stdlib-bridge

**标准库动态集合与字面量协议桥接** `[DONE]`

- **动态集合**：`Map[K, V]`（及 `List[T]`、`Set[T]` 等）由纯标准 Ink 代码在上层标准库模块中实现（**不归属 `std.builtin` 或 `std.core`**，Prelude 归属见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)）；字面量 `[:]` / `["k": v]` 在无上下文期望类型时默认绑定标准库 `Map[K, V]`，有上下文期望类型时支持按字面量协议构造目标类型。

### type-enum-discriminant

**枚举判别值、自动递增、唯一性与显式整数转换** `[DONE]`

`enum` 变体声明（对应 BNF `EnumVariant ::= DeclName ( '(' EnumPayloadList? ')' )? ( '=' Expr )?`）的判别值遵循以下确定性规则（底层物理标签布局与内置属性 `#[tag(IntType)]` 详见 [`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag)）：

- **判别值表达式与类型校验**：
  - 显式给出的 `= Expr` 必须是**编译期整型常量表达式**，遵循 [`arith-comptime-vs-fold`](#arith-comptime-vs-fold) 的编译期溢出与除零报错规则（禁止浮点、布尔、字符、字符串等非整型表达式）；
  - 若 `enum` 标注了内置属性 `#[tag(IntType)]`（如 `#[tag(u8)]`），所有显式与自动生成的判别值均按 `IntType` 定型并执行精确范围校验；
  - 若未标注 `#[tag(IntType)]` 但标注了 `#[repr("C")]`，判别值按目标平台 C ABI `enum` 默认整数类型（见 [`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag)）定型并做范围校验；
  - 若两者均未标注，判别值统一按默认整数类型 `i64`（与 [`type-literal-default`](#type-literal-default) 一致）定型并做范围校验（未标注时的物理 tag 存储布局仍保留编译器压缩优化自由）。
- **自动赋值与递增规则**：
  - 按 `enum` 体内展开后的变体声明顺序（含 `comptime if / match / for` 与 `$(Expr);` 展开结果）：首个变体省略 `= Expr` 时默认取 `0`；后续变体省略 `= Expr` 时自动取**紧邻前一变体判别值 `+ 1`**；
  - 若自动递增 `prev + 1` 超出目标判别类型的最大值（溢出），直接报编译错误。
- **严禁重复判别值**：
  - 同一 `enum` 内所有变体的判别值必须**两两互异**；无论由显式 `= Expr` 还是自动递增导致重复，一律直接报编译错误，确保 `match` 穷尽性与不可达分支分析语义唯一；
  - 如需为已有无载荷变体提供别名常量，使用 `static comptime const Alias: E = E.Variant;` 表达。
- **无载荷变体与载荷列表变体（含 0 元位置载荷变体）**：
  - 按声明是否带 `(...)` 静态区分两类变体形态：不带 `(...)` 的为**无载荷变体**（如 `case Red;`、`case Cancel;`）；带 `(...)` 的为**载荷列表变体**，包括普通位置载荷、命名载荷、变参位置载荷 `case Invoke(Args...);` 以及 0 个字段的 **0 元位置载荷变体** `case Invoke();`（可直接声明，亦为 `case Invoke(Args...)` 在 0 长度参数包下实例化所得结果，**绝不退化为无载荷变体**，见 [`gen-packs-and-value-params`](07-generics.md#gen-packs-and-value-params)）；
  - 同一载荷列表变体内禁止混用命名载荷字段（`name: T`）与位置载荷字段（`T` / `T...`）。
- **带载荷变体允许显式判别值**：
  - 载荷列表变体（如 `case Data(i32) = 5;`、`case Invoke() = 6;`）允许指定显式判别值，用于显式控制该变体的运行期 tag，与同枚举内的无载荷变体共用同一套 `+ 1` 自动递增、范围校验与唯一性检查。
- **空枚举（0 变体 `enum Empty {}`）**：允许声明不含任何 `case` 的空枚举作为不可构造的空类型（Uninhabited Type）；标注 `#[tag(IntType)]` 时仍固定其物理 tag 宽度，对其执行**语句型运行期 `MatchStmt`（`match (e) {}`）**时 0 分支即满足穷尽性，且该语句静态不可落出（发散，其后路径视为不可达）；表达式型 `MatchExpr` 仍要求至少 1 个分支（见 [`match-exhaustiveness`](05-expressions-and-flow.md#match-exhaustiveness) 与 [`match-pattern-semantics`](05-expressions-and-flow.md#match-pattern-semantics)）。
- **与整数之间的转换边界**：
  - 严格禁止 `enum` 与整数之间的隐式转换（见 [`conv-numeric-explicit`](#conv-numeric-explicit)）；
  - **仅纯无载荷 `enum`**（所有变体均为声明不带 `(...)` 的无载荷变体）允许通过显式 `e as IntType` 转换为内置整型（按目标整型宽度截断 / 符号扩展规则转换）；**含任意载荷列表变体（含 0 元位置载荷变体 `case Invoke();`）的 `enum` 均属含载荷 `enum`，禁止使用 `e as IntType`**（且不默认内建 `==`，不可用作值泛型参数）；
  - 禁止从整数直接 `x as EnumType` 强转为枚举（防止伪造非法判别值破坏 `match` 穷尽性不变量）。

```ink
#[tag(u8)]
enum Packet {
    case Ping = 3;
    case Pong;                  // OK: 自动取 4
    case Data(i32) = 5;         // OK: 带载荷变体允许显式指定 tag = 5
    // case Dup = 3;            // Error: 判别值 3 与 Ping 重复
}

#[tag(u8)]
enum Color {
    case Red = 1, Green;        // OK: Green 自动取 2
}

func demo(c: Color, p: Packet) -> u8 {
    const code: u8 = c as u8;   // OK: 纯无载荷 enum 允许显式 as 转整数
    // const bad1: u8 = c;      // Error: 禁止隐式转换为整数
    // const bad2: u8 = p as u8;// Error: 含载荷 enum 禁止直接 as 转整数
    // const bad3 = 1 as Color; // Error: 禁止整数直接 as 强转为 enum
    return code;
}
```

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

- 不同整数类型之间（如 `i32` ↔ `i64`、`i32` ↔ `u32`）、不同浮点类型之间（`f32` ↔ `f64`）、整数与浮点之间以及 `enum` 与整数之间**严格禁止隐式转换**，必须使用显式 `as`（对应 BNF `CastExpr`；`enum` 转换边界见 [`type-enum-discriminant`](#type-enum-discriminant)）。
- 唯一与底层 C ABI 封送相关的例外是 C ABI 变参调用 `'...'` 位置的默认参数提升（如 `f32 → f64` 及窄于目标 C `int` 的小整数 / `bool` 提升，详见 [`ffi-c-variadic`](09-layout-and-ffi.md#ffi-c-variadic)），该规则仅适用于 `'...'` 变参实参边界，**绝不**适用于固定形参或普通 Ink 表达式。

### conv-implicit

**隐式转换严格白名单** `[DONE]`

隐式转换**仅**适用于按值传递 / 初始化 / 赋值，以及 `const ref` 形参的合法临时物化（见 [`call-param-const-ref`](04-calls-and-lifecycle.md#call-param-const-ref)）；**绝不适用于可写 `ref` 形参绑定**（见 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)）。除下列 5 类白名单条目外，不存在其他隐式转换：

#### conv-implicit-literal

**未定型数字字面量定型**

- 未定型整数字面量（编译器内部不可拼写类型 `comptime_int`）仅按期望**整型**定型，**不**隐式定型为浮点型（如 `const f: f64 = 1;` 非法，须写 `1.0`）；未定型浮点字面量（内部不可拼写类型 `comptime_float`）仅按期望**浮点型**定型；定型时均在编译期执行精确范围与溢出校验。
- **一元负号与二元运算传播**：一元 `-` 与整数字面量整体参与范围校验（例如 `const a: i8 = -128;` 合法，而 `const b: u8 = -1;` 报范围错误）；二元算术、位运算与比较运算中，若一侧为具体数值类型 `T` 而另一侧为同类未定型数字字面量（如 `x + 1`、`x == 0`、`arr[i + 1]`），未定型字面量自动按 `T` 定型并做编译期范围校验。

#### conv-implicit-nullable

**可空包装与 `null` 转换**

- `T` → `?T`（仅自动包装一层，不自动多层嵌套，`T` 不得为 `void`）；
- `null` → 任意 `?T`。

#### conv-implicit-polymorphic

**继承与接口多态转换**

- **引用向上转型**：派生 `class` → 基类 `class`（零拷贝，保留动态类型；见 [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch)）；
- **存在类型向上转型（仅限 `class` 与子接口）**：满足接口的 `class` 实例（或子接口存在类型） → 满足对象安全条件 [`iface-object-safety`](06-oop-and-interfaces.md#iface-object-safety) 的 `interface`（零堆装箱分配，直接构造双槽胖指针 `{data_ptr, vtable_ptr}`，布局与 GC 槽位见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)；`struct` / `enum` / `union` 及内置值类型禁止隐式转换或装箱至运行期存在类型，仅用于静态泛型 `where (T is Interface)` 约束，见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)）。

#### conv-implicit-view-ptr

**数组、切片与指针的只读性安全转换**（元素或目标类型 `T` 本身严格不变）

- **可变左值 `array[T, N]`**（`MutablePlace`，排除 `#[packed]` 字段，见 [`layout-packed`](09-layout-and-ffi.md#layout-packed)） → `mut_slice[T]` 或 `slice[T]`；
- **只读左值 `array[T, N]`**（`ConstPlace`，含 `.rodata` 的 `comptime const` 数组，排除 `#[packed]` 字段） → 仅允许转为只读 `slice[T]`，禁止转为 `mut_slice[T]`；
- **临时右值 `array[T, N]`**（`Rvalue`，如 `[1, 2, 3]`） → 仅允许在**完整调用语句的实参位置**临时转为只读 `slice[T]`（临时数组寿命延续至该完整语句结束；禁止用于初始化 / 赋值给跨语句变量，亦禁止转为 `mut_slice[T]`，见 [`escape-temp-array-slice`](03-memory-and-ownership.md#escape-temp-array-slice)）；
- **单向只读退化**：`mut_slice[T]` → `slice[T]`、`ptr[T]` → `const_ptr[T]`（反向严格禁止；`ptr[Cat]` 禁止隐式转为 `ptr[Animal]`，`slice[Cat]` / `mut_slice[Cat]` 禁止隐式转为 `slice[Animal]` / `mut_slice[Animal]`）。

#### conv-implicit-callable

**函数值与闭包转换**（详见 [`closure-fn-value`](04-calls-and-lifecycle.md#closure-fn-value)）

- **非 `IsStackOnly` 的 Ink `lambda`（无捕获，或仅按值捕获非 `IsStackOnly` 值），或默认 Ink ABI 的自由函数、`static` 方法、局部函数（局部函数恒禁止捕获）** → 签名兼容的默认 Ink ABI `func(...) -> R`（匿名闭包擦除为双槽胖指针 `{fn_ptr, env_ptr}`，槽位宽度与 GC 追踪见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)；有捕获时装箱至 GC 堆，无捕获 `lambda`、自由函数、`static` 方法与局部函数的 `env_ptr` 为空、零堆分配；含 `[ref]` / `[const ref]` 捕获或按值捕获 `IsStackOnly` 值的匿名闭包本身为 `IsStackOnly`，严格禁止擦除至 `func(...) -> R`，仅限栈上直接调用或传给泛型模板，见 [`mem-stack-only`](03-memory-and-ownership.md#mem-stack-only) 与 [`closure-capture-value`](04-calls-and-lifecycle.md#closure-capture-value)）；
- **无捕获 `lambda[]`（含省略捕获列表的无捕获 `lambda`），或对应 ABI 的自由函数、`static` 方法、局部函数** → 签名与 ABI 兼容的非 Ink `#[abi(...)]` 函数类型（退化为单槽纯裸函数指针，宽度与对齐遵循目标 C ABI，见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)；带捕获 `lambda` 严格禁止转换至非 Ink ABI 函数类型）。

### conv-explicit-cast

**显式类型转换 `as`（`CastExpr`）规则矩阵** `[DONE]`

`expr as TargetType`（对应 BNF `CastExpr`）专用于**静态可判定的标量 / 底层指针显式转换**、[`conv-implicit`](#conv-implicit) 隐式白名单的显式书写，以及**编译期 `type` 值的接口限定投影**（见 [`iface-disambig`](06-oop-and-interfaces.md#iface-disambig)）；**绝不承担可能触发运行期动态类型陷阱的 `class` / `interface` 向下转型**。除下列规则外，其余 `as` 转换一律报编译错误：

- **整型 ↔ 整型**（覆盖 `i8`–`i64` / `u8`–`u64` / `isize` / `usize`）：
  - **宽 → 窄**：保留低位截断（truncate）；
  - **窄 → 宽**：按**源类型**决定扩展方式（有符号源类型做符号扩展，无符号源类型做零扩展）；
  - **同宽有 / 无符号互转**：按二进制补码位模式重解释；
  - 运行期不触发陷阱；显式 `comptime` 求值上下文下的显式 `as` 与运行期执行相同截断 / 扩展 / 位重解释（与未定型字面量定型的编译期范围报错严格区分）。
- **浮点 ↔ 整型与浮点 ↔ 浮点**（`f32` / `f64`）：
  - **浮点 → 整型**：统一采用**饱和向零截断（Saturating Truncation）**——`NaN` 映射为 `0`，大于等于目标整型上限（含 `+Inf`）夹紧至 `T.MAX`，小于等于目标整型下限（含 `-Inf`）夹紧至 `T.MIN`，范围内向零截断小数部分；**运行期与 `comptime` 统一采用饱和截断语义**，零 UB、不触发陷阱（与 InkVM `F64tosi64rr` / `F64toui64rr` 指令契约对齐，见 [`arch-sema-target`](architecture.md#arch-sema-target)）；
  - **整型 → 浮点**：IEEE 754 向最近偶数舍入（永不溢出）；
  - **`f64 as f32` / `f32 as f64`**：`f64 as f32` 按 IEEE 754 向最近偶数舍入（超范围变为 `±Inf`，保留 `NaN`）；`f32 as f64` 无损精确提升。
- **`bool` ↔ 整型**：
  - 允许单向 `bool as Int`（`false → 0`、`true → 1`）；
  - **禁止 `Int as bool`**（与 [`op-nullable-ops`](05-expressions-and-flow.md#op-nullable-ops) 一致，判断非零须显式写 `x != 0`）。
- **`char` ↔ 整型**：
  - 允许 `char as Int`（按无符号 32 位 Unicode 码点转目标整型，宽转窄截断）；
  - 仅允许 `u8 as char`（`0..=255` 恒为合法 Unicode 标量值）；
  - **禁止 `u32` 及其他整型直接 `as char`**（防止伪造代理项或超界码点破坏 `char` 不变量）；任意整数构造字符由 `std.core` 提供 `char.fromU32(x) -> ?char`。
- **纯无载荷 `enum` ↔ 整型**：
  - 仅纯无载荷 `enum` 允许 `e as Int`（按底层判别值宽度截断 / 扩展）；**禁止**含载荷 `enum as Int` 与 `Int as Enum`（详见 [`type-enum-discriminant`](#type-enum-discriminant)）。
- **原生指针强转、FFI 裸函数指针强转与整数 ↔ 指针禁令**：
  - 允许原生指针类型重解释：`ptr[T] as ptr[U]`、`const_ptr[T] as const_ptr[U]`、`ptr[T] as const_ptr[U]`，以及显式去只读 `const_ptr[T] as ptr[U]`（经由去只读指针写入只读内存属 UB，由调用方承担），并同样适用于对应的可空指针形态 `?ptr[T]` / `?const_ptr[T]`（要求目标 `U` 满足 [`type-builtin-compound`](#type-builtin-compound) 的指针目标硬约束：`unmanaged` 或 FFI 不透明类型）；
  - 允许非 Ink `#[abi(...)]` 单槽裸函数指针（及其可空形态）之间，以及与 `ptr[u8]` / `const_ptr[u8]`（及其可空形态）之间的显式 `as` 重解释（支持 `dlsym` / `GetProcAddress` 等动态符号加载；以不匹配 ABI 或签名调用属 UB；默认 Ink ABI 双槽 `func(...) -> R` 禁止参与此类强转）；
  - **禁止使用 `as` 执行整数 ↔ 指针转换**（杜绝轻量 `as` 误造野指针并保护指针来源 Provenance）：常规指针偏移与地址对齐统一通过 `std.core` 的指针方法（如 `p.byteOffset(delta)`、`p.alignUp(align)`）完成；FFI 哨兵值（如 `INVALID_HANDLE_VALUE` / `MAP_FAILED`）与 MMIO 等极少数底层地址转换统一收口至显式原语 `p.addr() -> usize` 以及 `ptr[T].fromAddr(addr: usize) -> ?ptr[T]` / `const_ptr[T].fromAddr(addr: usize) -> ?const_ptr[T]`（`0` 映射为 `null`，不破坏非空 `ptr[T]` 不变量）；
  - **禁止**将 `class` 或 `string` 直接 `as ptr[T]` / `as const_ptr[T]`（与 [`mem-quadrant`](03-memory-and-ownership.md#mem-quadrant) 一致）。
- **隐式白名单显式化与禁止动态向下转型**：
  - 任意满足 [`conv-implicit`](#conv-implicit) 白名单的转换（含未定型数字字面量定型、`T -> ?T`、派生 `class` → 基类 `class`、`class` → 对象安全 `interface`、数组 / 视图 / 指针只读退化、函数值 / 闭包转换）及同类型恒等转换 `T as T`，均允许显式写作 `expr as TargetType`；
  - **禁止使用 `as` 执行 `class` 或 `interface` 的运行期动态向下转型**（例如 `base as Derived`、`iface as ConcreteClass` 直接报编译错误）；运行期类型判断与向下转型统一使用 `is` / `!is`（Smart Cast，见 [`flow-smart-cast`](05-expressions-and-flow.md#flow-smart-cast)）与 `match` 类型模式。
- **编译期 `type` 值接口限定投影（`T as Iface`，与 [`op-type-test-is`](05-expressions-and-flow.md#op-type-test-is) 的编译期 `T is U` 对称）**：
  - **操作数与零装箱约束**：左侧 `T` 必须求值为编译期 `type` 值（具体类型或泛型模板类型参数），右侧 `Iface` 必须为接口类型（含带泛型实参的接口，如 `Converter[i32]`），且 `T` 静态满足 `T is Iface`（含接口继承链，如 `T` 实现子接口 `Sub : Base` 时允许 `T as Base`）；**不要求 `Iface` 满足对象安全条件**（[`iface-object-safety`](06-oop-and-interfaces.md#iface-object-safety)），对 `struct`、`enum`、`union`、`class` 及内置类型 `extend` 统一零装箱生效；
  - **编译期接口限定视图（禁止独立逃逸）**：`T as Iface` 产出的是编译期接口限定视图，**既不是独立运行期类型，也不是一等普通 `type` 值**，必须紧接成员投影消费：
    1. **关联类型投影**：`(T as Iface).Assoc`（含泛型关联类型 `(T as Iface).Rebind[Args]`、动态成员名 `(T as Iface).$(name)` 与链式 `.SubAssoc`，对应 BNF `ParenType` 与 `PostfixExpr`），唯一投影至 `T` 实现 `Iface` 时的对应关联类型并求值为编译期 `type` 值（模板定义点内遵循 [`gen-two-phase`](07-generics.md#gen-two-phase) 与 [`extend-specialization`](06-oop-and-interfaces.md#extend-specialization) 保留为抽象依赖关联类型，实例化点解析为唯一最特化实现）；
    2. **方法限定调用**：在表达式位允许 `(T as Iface).method(receiver, ...)`（实例方法）以及 `(T as Iface).staticMethod(...)` / `comptime` 方法，唯一分派至 `T` 对 `Iface` 的实现；
    3. **禁止孤立使用**：不接后续 `.Member` 而将 `(T as Iface)` 直接用作变量 / 形参 / 返回类型（如 `var x: (User as JsonCodec);`）、绑定至 `type` 常量（如 `comptime const Q: type = User as JsonCodec;`）、作为泛型类型实参或传入 `typeInfo(...)` / `==`，一律报编译错误。

```ink
func castDemo(x: i32, f: f64, b: bool, c: char, p: const_ptr[u8], addr: usize) -> void {
    const lo: u8 = x as u8;                      // OK: 低位截断
    const sat: i64 = f as i64;                   // OK: 饱和向零截断（NaN -> 0）
    const flag: i32 = b as i32;                  // OK: false -> 0, true -> 1
    const cp: u32 = c as u32;                    // OK: Unicode 码点
    const ascii: char = (65 as u8) as char;      // OK: u8 -> char 恒合法
    const mp: ptr[u8] = p as ptr[u8];            // OK: 显式去只读（写入只读区属 UB）
    const raw: usize = mp.addr();                // OK: 显式原语取地址
    const optP: ?ptr[u8] = ptr[u8].fromAddr(addr); // OK: 显式原语按地址构造可空指针（0 -> null）
    // const badBool: bool = x as bool;          // Error: 禁止 Int as bool
    // const badChar: char = cp as char;         // Error: 禁止 u32 as char，使用 char.fromU32(cp)
    // const badPtr = addr as ptr[u8];           // Error: 禁止整数 as 指针
}
```

---

## 4. 整数、浮点数运算、溢出与常量折叠语义

以下整数规则对全位宽整型（`i8`–`i64` / `u8`–`u64` / `isize` / `usize`）统一生效，浮点规则对 `f32` / `f64` 统一生效，均与 InkVM 指令语义对齐。

### arith-int-wrapping

**运行期加、减、乘、一元运算与按位运算** `[DONE]`

- 运行期 `+`、`-`、`*` 与有符号整型一元 `-` 统一采用目标位宽的**二进制补码回绕（wrapping）**语义，不触发运行期陷阱。
- **一元 `+` 与无符号一元 `-`**：一元 `+` 对全部内置整型为恒等运算；**禁止对无符号整型（`u8`–`u64` / `usize`）直接使用一元 `-`**（防意外回绕；如需二进制补码取反，显式写作 `0 - x` 或先 `as` 转为有符号整型）。
- **按位运算**：二元 `&`、`|`、`^` 与一元按位取反 `~` 适用于全位宽内置整型（不适用于浮点与 `bool`）。

### arith-int-div-rem

**运行期除法与取余** `[DONE]`

- **除零（`rhs == 0`）**：对所有有符号与无符号整型统一触发**运行期陷阱**（底层运行期错误映射见 [`arch-sema-target`](architecture.md#arch-sema-target)）。
- **有符号最小值除以 `-1`**：全位宽统一采用**回绕语义**，不触发运行期陷阱：
  - `T.MIN / -1` 结果为 `T.MIN`；
  - `T.MIN % -1` 结果为 `0`。

### arith-int-shift

**运行期移位** `[DONE]`

- 有符号整型 `>>` 为**算术右移**（补符号位）；无符号整型 `>>` 为**逻辑右移**（补 `0`）。
- 右操作数允许为任意整型（`<<=` 与 `>>=` 复合赋值右操作数亦同），实际移位量按目标位宽掩码取模 **`rhs & (N - 1)`**（8 / 16 / 32 / 64 位分别 `& 7` / `& 15` / `& 31` / `& 63`），无分支、不触发陷阱。

### arith-comptime-vs-fold

**显式编译期求值 vs 运行期常量折叠** `[DONE]`

- **显式编译期求值上下文**（包括 `comptime const`、`comptime(...)`、`comptime if / match / for`、数组长度、泛型值实参、属性实参、未定型字面量定型等）：
  - 发生加减乘 / 一元取负溢出、除零、`T.MIN / -1`、`T.MIN % -1` 或移位量 `< 0` / `>= N` 时，一律**报编译错误**。
- **普通运行期表达式的编译器常量折叠**：
  - 严格遵守**运行期 as-if 语义**（参见 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order)）；
  - 常量加减乘溢出、`T.MIN / -1`、越界移位按运行期回绕 / 掩码规则折叠（允许发出静态告警，但**不得**将合法运行期语义变成编译错误）；
  - 常量除零保留运行期陷阱（不得按 UB 消除，且不得在静态不可达分支如 `if (false)` 中错误阻断编译）。

### arith-float

**浮点数运算、比较、`%` 禁用与 `comptime` IEEE 754 语义** `[DONE]`

- **IEEE 754 算术**：`f32` 与 `f64` 的 `+`、`-`、`*`、`/` 与一元 `+`、`-` 严格遵循 IEEE 754 binary32 / binary64 语义；运行期浮点除零不触发陷阱（`+x / 0.0 → +Inf`、`-x / 0.0 → -Inf`、`0.0 / 0.0 → NaN`）。
- **禁止浮点 `%`**：`f32` 与 `f64` **不支持 `%` / `%=` 运算符**（编译期直接报类型错误）；浮点截断取余由 `std.core` / 数学库以具名方法（如 `rem` / `fmod`）显式提供。
- **IEEE 754 比较与 `NaN`**：
  - `+0.0 == -0.0` 为 `true`；
  - 任一操作数为 `NaN` 时，ordered 比较 `==`、`<`、`<=`、`>`、`>=` 一律返回 `false`，unordered 比较 `!=` 一律返回 `true`（特别地，`NaN != NaN` 为 `true`；InkVM 对应 `fcmp64o*` 与 `fcmp64une`）。
- **`comptime` 浮点与常量折叠**：编译期浮点算术与运行期保持 IEEE 754 一致，允许在 `comptime` 求值并物化 `±Inf` 与 `NaN`（`std.core` 亦提供 `f32.INF` / `f64.INF` / `f32.NAN` / `f64.NAN` 等常量；编译器可对字面量浮点除零发出静态告警）。
