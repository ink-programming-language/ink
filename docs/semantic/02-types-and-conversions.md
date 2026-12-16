# 02. 类型系统、内置类型、字面量与类型转换 `[DONE]`

本册定义 Ink 的内置基础类型、`void` 边界、内置复合类型与标准库类型的划分、枚举判别值语义、字面量默认推导、隐式转换白名单、显式转换原语（`cast` / `dynCast` / `checkCast` / `constCast` / `ptrCast`）规则矩阵，以及整数与浮点数运算、溢出与常量折叠语义。

- **前置参考**：[01-basic-concepts.md](01-basic-concepts.md)（`std.builtin`、`std.core` 与 Prelude）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`Type`、`NamedType`、`FuncType`、`EnumCaseDecl`、`EnumVariant`、`RangeExpr`、`UnaryExpr`、`PostfixExpr`）

---

## 1. 内置基础类型与 `void` 边界

### type-builtin-scalar

**内置基础类型** `[DONE]`

以下基础类型均归属 `std.builtin` 并通过隐式 Prelude 可见（见 [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin)）：

- **定宽整数**：`i8`、`i16`、`i32`、`i64`、`u8`、`u16`、`u32`、`u64`。
- **目标指针等宽整数**：`isize`、`usize`，位宽由编译目标指针位宽决定（32 位目标为 32 位，64 位目标为 64 位，内部目标接口见 [`arch-sema-target`](architecture.md#arch-sema-target)）；两者为**独立名义类型**，即使在 64 位目标上亦严格区别于 `i64` / `u64`。
- **浮点数**：`f32`、`f64`（IEEE 754 单精度 / 双精度）。
- **其他标量**：`bool`、`char`（32 位 Unicode 标量值）、`void`。
- **编译期元类型与反射元信息族**：`type`、`CodeKind`、`AttrRetention`、`MetaTarget`、`DecoratorMode`、`TypeKind`、`TypeInfo`、`TemplateParamInfo`、`FieldInfo`、`MethodInfo`、`ParamInfo`、`VariantInfo`、`DiscriminantValue`、`AttrInfo`、`DeclInfo`、`FuncInfo`，仅限编译期使用，受 [`ct-only-types`](08-comptime-and-metaprog.md#ct-only-types) 约束（语法片段复合类型 `Code[Kind]` 见 [`type-builtin-compound`](#type-builtin-compound)）。

### type-void

**`void` 与 `tuple[]` 的严格区分** `[DONE]`

- `void` 与 0 元组 `tuple[]`（字面量 `()`）为**严格不同的类型**。
- `void` **仅允许**出现在以下位置：
  1. 函数、方法、Lambda 及 `FuncType` 的返回类型；
  2. 独立表达式语句、忽略赋值 `_ = voidExpr;`（便于泛型模板统一丢弃返回值）、返回 `void` 的 `return voidExpr;`，以及按 [`flow-noreturn`](05-expressions-and-flow.md#flow-noreturn) 判定为静态发散并被 `orelse` 右侧或 `IfExpr` 分支吸收的发散子表达式（不产出运行期 `void` 值）；
  3. 编译期 `type` 表达式与元编程位置：`type` 判等、`typeof(voidExpr)`、`typeInfo(void)`、`isUnmanaged(void)`（`false`）、`isMovable(void)`（`false`）、`using` 类型别名，以及仅将模板参数用于上述合法 `void` 位置的泛型实例化。
- **禁止**将 `void` 用作变量类型、字段类型、函数形参类型、引用目标（`&void`/`&const void`）、数组/切片/指针/元组元素类型、`?void`、`extend void` 或 `new void()`：
  - 无类型原始字节指针统一使用 `*u8` / `*const u8`；
  - FFI 不透明对象统一配合 `#[linkImport] struct Name;` 使用 `?*Name`（参见 [`layout-repr-c`](09-layout-and-ffi.md#layout-repr-c)）；
  - 需要零大小占位值类型时（例如泛型占位或无载荷结果），统一使用 `tuple[]`（`()`）。
- 在返回类型为 `void` 的函数体内，允许裸 `return;`、省略函数体末尾的 `return`，以及 `return expr;` 当且仅当 `expr` 的静态类型为 `void`（与 C++ 一致）；标注 `#[noreturn]` 的函数体禁止出现可达 `return` 或可达落出（见 [`flow-noreturn`](05-expressions-and-flow.md#flow-noreturn)）；非 `void` 函数的所有可达控制流路径均须显式 `return` 兼容值（或终止于静态不可落出语句，见 [`flow-for-classic`](05-expressions-and-flow.md#flow-for-classic)、[`flow-switch`](05-expressions-and-flow.md#flow-switch) 与 [`flow-noreturn`](05-expressions-and-flow.md#flow-noreturn)）。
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

以下内置复合类型构造器（`array`、`slice`、`mut_slice`、`tuple`、`Code`）仅接受位置泛型实参（禁止命名 `GenericArg`）。

- **`array[T, N]`**：
  - 连续内联定长存储；元素类型 `T` 禁止为 `void`、FFI 不透明类型、裸 `Interface` 与引用类型 `&U` / `&const U`（允许编译期帧内的 `IsComptimeOnly` 类型）；
  - 长度 `N` 须为编译期 `usize` 常量（允许 `N == 0`），且运行期总字节大小 `N * size(T)` 溢出 `usize` 时报编译错误；无期望类型时 `[1, 2, 3]` 与 `[0; 4]` 默认推导为 `array[T, N]`。
- **`slice[T]` 与 `mut_slice[T]`**：
  - 共享非拥有原生视图布局 `{ptr, len}`，前者只读、后者可写，空切片规范表示为 `{null, 0}`；元素类型 `T` 严格不变（禁止 `void`、FFI 不透明类型、裸 `Interface` 与引用类型，允许编译期帧内的 `IsComptimeOnly`）；
  - `std.core` 随隐式 Prelude 通过 `extend` 提供基础方法及 `__iter__` / `__iter_ref__` / `__iter_mut__`；
  - **裸指针访问与原始构造**：
    - `slice[T]` 提供 `func asPtr(self) -> ?*const T` 与 `static func fromRawParts(ptr: ?*const T, len: usize) -> slice[T]`；
    - `mut_slice[T]` 提供 `func asPtr(self) -> ?*const T`、`func asMutPtr(self) -> ?*T` 与 `static func fromRawParts(ptr: ?*T, len: usize) -> mut_slice[T]`；
    - `len == 0` 时 `fromRawParts` 产出 `{null, 0}`，`asPtr`/`asMutPtr` 返回 `null`；`len > 0` 且 `ptr == null` 触发确定性运行期陷阱（`comptime` 报编译错误）；
    - 对 `IsComptimeOnly` 元素类型 `T`，上述方法仅限在 `comptime` 求值上下文内调用（支撑纯 Ink 自举 `List[FieldInfo]` 等编译期容器），禁止物化或暴露至运行期；切片及取出的裸指针均不延长底层缓冲区寿命（见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）。
- **`*T` 与 `*const T`**（单槽具体/不透明指针与双槽存在类型指针 `*Interface` / `*const Interface`）：
  - `*T` 为可变非空原生指针，`*const T` 为只读非空原生指针，可空形态为 `?*T` / `?*const T`；多级指针按前缀从左到右组合；除 [`conv-implicit-polymorphic`](#conv-implicit-polymorphic) 外目标类型 `T` 严格不变。
  - **目标类型约束**：
    - **单槽指针（`*T` / `*const T`）**：目标 `T` 须为非 `void`、非引用类型（禁止 `*&U`）的具体类型或 FFI 不透明类型；`IsComptimeOnly` 目标类型仅允许在 `comptime` 求值帧内使用（支撑编译期 `new` / `new[ptr]` / `allocBuffer` / `ptrTake` 容器自举），禁止逃逸至运行期；
    - **双槽存在类型指针（`*Interface` / `*const Interface`）**：所有具体/已实例化封闭运行期 `interface` 均允许构造，表示为 `{data_ptr, vtable_ptr}`（可空以 `data_ptr == 0` 表示，满足 `isUnmanaged == true`）；支持单层自动解引用 `.method(...)`、`==`/`!=`（按 `data_ptr`）、`(*p).__deinit__()`、`delete p`、`is`、`dynCast`、`checkCast`、`constCast`、`ptrAddr(p)`、`ptrData(p)`、`runtimeTypeOf`/`runtimeSizeOf`/`runtimeAlignOf`；**不挂载内置成员方法**，不支持 `ptrCast`、`fromAddr`、指针步进、FFI 与 `union` 字段。
  - **取地址（`&x`）与解引用（`*p`）**：
    - 对普通值地点，`&x` 将 `MutablePlace` 转为 `*T`、`ConstPlace` 转为 `*const T`（引用目标透明取被指对象地址；禁止对 `Rvalue` 或 `#[packed]` 未对齐地点取 `&`）；
    - `*p` 将 `*T`/`*Interface` 转为 `MutablePlace`、`*const T`/`*const Interface` 转为 `ConstPlace`（禁止解引用不透明指针；对 `*Interface` 解引用得到的地点仅可用于成员/方法调用、`__call__`、显式 `(*p).__deinit__()`、`&(*p)`、`(*p) is ...` 或绑定 `&Interface`/`&const Interface`，禁止拷贝、赋值或 `move`；用户类型可通过 `__deref__` 重载 `*p`）；
    - **表达式位 `type` 构造前缀优先级（`UnaryExpr`）**：当操作数静态类型为编译期 `type` 时（含 `T: type` 形参或 `comptime const T: type` 绑定），前缀 `?`、`*`、`*const`、`&`、`&const` **恒执行编译期类型构造**（产出对应 `type` 值，如 `comptime func makeRef(T: type) -> type { return &T; }` 返回 `&i32`），不按普通值取址/解引用解析。
  - **自动解引用、方法遮蔽与底层步进原语**：
    - 非空指针 `p.field` / `p.method(...)` 执行**单层自动解引用**（不穿透 `**T`）；对单槽 `*T`/`*const T`，指针自身方法（含 `extend *T`/`extend *const T`）按**名称级**优先于 `T` 的同名字段或方法（访问目标同名成员须显式写作 `(*p).member`）；
    - 非空单槽指针提供内置方法 `p.addr() -> usize`（运行期专用，`comptime` 禁止）、类型化步进 `p.add(delta: isize) -> Self`（按元素步幅 `delta * size(T)` 偏移，非不透明类型可用，运行期与 `comptime` 均支持；形成数组尾后 1 位哨兵指针合法，越界解引用在运行期属 UB、在 `comptime` 报错）及静态构造 `(*T).fromAddr(addr: usize) -> ?*T` / `(*const T).fromAddr(addr: usize) -> ?*const T`（`0 -> null`，运行期专用，含不透明指针）；
    - `std.core` 为运行期单槽指针（含不透明指针）提供 `p.byteOffset(bytes: isize) -> Self` 与 `p.alignUp(align: usize) -> Self`（要求 `align` 为 2 的正整数次幂且结果不溢出为 `0`，违约属 UB；两者均禁用于 `comptime`）；
    - 所有非空指针（含单槽与双槽 `*Interface`）均可通过 `std.builtin.ptrAddr(p) -> usize` 与 `std.builtin.ptrData(p) -> *u8` / `*const u8` 提取地址或裸字节指针；原生指针不支持直接下标 `p[i]`（须写 `(*p)[i]`）。
- **`&T` 与 `&const T`**（非拥有不可空引用，详见 [`place-const-ref-view`](03-memory-and-ownership.md#place-const-ref-view) 与 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)）：
  - `&T` 为可变非空引用，`&const T` 为只读非空引用；**不可为空、不可重绑定**，表达式中透明求值为目标对象本身（`r = v;` 写入目标，`&r` 取目标地址）；
  - **允许位置**：函数/方法/Lambda 形参、返回类型、局部 `const` 引用变量、复合类型 `const` 实例字段、`tuple` 元素、方法接收者（`&self`/`&const self`）、闭包引用捕获、运行期 `for-in` 与语句级 `comptime for` 引用绑定（禁止 `var` 声明引用）；
  - **目标约束与禁令**：目标 `T` 须为非 `void`、非引用、非不透明的具体类型或封闭运行期 `interface`（`IsComptimeOnly` 仅允许在 `comptime` 帧内使用）；禁止 `&&T`、`?&T`、`*&T`、引用数组/切片、`union` 引用字段、顶层/静态全局引用及 `new &T(...)`；
  - 除直接初始化局部 `const r: &const T = tempExpr;` 按 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime) 延长临时寿命外，引用不延长目标寿命。
- **`?T`（可空类型）**：`T` 须为非 `void`、非引用、非裸 `Interface`、非 FFI 不透明类型（允许嵌套 `??U` 及编译期帧内的 `IsComptimeOnly`）。
- **`tuple[T1, ...]`（匿名元组）**：元素类型禁止为 `void`、裸 `Interface` 与 FFI 不透明类型（允许 `&U`/`&const U` 及编译期帧内的 `IsComptimeOnly`）；1 元组 `tuple[T]` 与 `T` 为严格不同类型。
- **`func(...) -> R` 与 `Code[Kind]`**：函数类型（含默认 Ink ABI 与非 Ink `#[abi(...)]`，详见 [`closure-fn-value`](04-calls-and-lifecycle.md#closure-fn-value)、[`ffi-abi`](09-layout-and-ffi.md#ffi-abi)）与纯编译期语法片段类型（详见 [`meta-quote-splice`](08-comptime-and-metaprog.md#meta-quote-splice)）。
- **`string`**（拥有型不可变 UTF-8 字符串 RAII 值类型）：
  - 字面量与 `comptime` 物化串存放于静态只读存储（末尾带 `'\0'`，零堆分配、`__deinit__` 无操作、拷贝仅复制静态句柄）；
  - 运行期动态构造串独占堆缓冲，离开作用域时确定性析构，支持 `move(s)` 与 `__copy__` 深拷贝；
  - 零拷贝字节视图由 `std.core` 的 `extend string` 提供 `slice[u8]`（不延长源串寿命）。

### type-builtin-runtime

**编译器内置运行期反射元信息（`RuntimeTypeInfo` 族）** `[DONE]`

以下运行期反射值类型归属 `std.builtin`（`IsComptimeOnly = false`、`unmanaged`、非 FFI 安全，零堆分配指向静态只读元数据表；完整方法签名见 [`reflect-runtime`](08-comptime-and-metaprog.md#reflect-runtime)）：

- `RuntimeTypeKind`、`RuntimeTypeInfo`（单槽静态元数据指针句柄，支持按规范类型身份 `==` / `!=`）、`RuntimeFieldInfo`、`RuntimeMethodInfo`、`RuntimeVariantInfo`、`RuntimeTagInfo`。

### type-builtin-range

**`std.core` 范围族与结构化迭代协议支持** `[DONE]`

以下 `Range` 6 族轻量值结构体以纯 Ink 源码定义于 `std.core`（符号归属与 Prelude 规则见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)，脱糖绑定机制见 [`arch-sema-core-items`](architecture.md#arch-sema-core-items)）：

- **`Range` 6 族形态映射**（与 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf) `RangeExpr` 的 6 种形态严格一一对应）：

| `RangeExpr` 形态 | `std.core` 具名轻量 `struct` | 按值迭代（`for-in`） | `__contains__`（`in` / `!in`） | 切片 / 容器下标 |
| :--- | :--- | :---: | :---: | :---: |
| `a..b` | `Range[T]` | 支持 | 支持 | 支持 |
| `a..=b` | `RangeInclusive[T]` | 支持 | 支持 | 支持 |
| `a..` | `RangeFrom[T]` | 支持 | 支持 | 支持 |
| `..b` | `RangeTo[T]` | 不支持（无起点） | 支持 | 支持 |
| `..=b` | `RangeToInclusive[T]` | 不支持（无起点） | 支持 | 支持 |
| `..` | `RangeFull` | 不支持（无起点） | 支持 | 支持 |

- **端点类型规则**：
  - **有上下文期望类型**：期望为具体 `Range*[E]`（含单层可空剥离、内置数组/切片下标期望 `usize` 与 `for-in` 受限下推）时，将 `E` 下推作为端点期望类型；
  - **无上下文期望类型**：双端范围（`a..b`、`a..=b`）要求两端类型一致（一端为未定型数字而另一端为同类具体类型 `T` 时按 `T` 定型）；纯未定型双端/单端范围在当前落地边界按 [`type-literal-default`](#type-literal-default) 默认定型为 `i64` / `f64`；不同具体数值类型或异类未定型混用直接报错。构造范围结构体本身不强制 `T` 实现顺序比较，顺序比较约束在调用 `__contains__` 时校验。
- **结构化迭代与包含协议**：
  - `Range` 6 族的 `__contains__` 定义于 `std.core`（其中 `RangeFull.__contains__` 为泛型方法，接受任意类型 `T` 并恒返回 `true`）；
  - 仅 3 种有下界形态且端点类型 `T` 为**内置整数或 `char`** 时提供 `__iter__`：
    - 倒置范围（`a > b`）执行 0 轮；
    - `RangeInclusive[T]` 在 `b == T.MAX`、`RangeFrom[T]` 在产出 `T.MAX`（`char` 为 `U+10FFFF`）后安全结束，不回绕亦不死循环；
    - `char` 步进自动跳过 UTF-16 代理区 `U+D800..=U+DFFF`；
  - `std.core` 通过隐式 Prelude 扩展为 `array`、`slice`、`mut_slice` 提供 `__iter__` / `__iter_ref__` / `__iter_mut__`（见 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in)）。

### type-alias-using

**透明类型别名 `using`（`TypeAliasDecl` / `LocalTypeAliasDecl`）** `[DONE]`

- **完全透明别名**：`using Alias = Expr;`（含泛型别名，右侧须在编译期求值为 `type`，允许为 `void`）不创建新名义类型，对重载、类型相等、`is`、显式转换、`typeInfo` 与 `extend` 目标解析完全透明。
- **构造、推导与扩展穿透**：展开为具体复合类型或枚举时可直接 `Alias(...)` / `Alias.Variant` 构造（泛型别名若模板实参可由调用实参唯一推导亦支持省略 `[...]`）；展开为任意满足 [`extend-template-params`](06-oop-and-interfaces.md#extend-template-params) 的合法刚性目标类型时，均可直接用作 `extend Alias` 目标。
- **环检测**：直接或间接 `using` 循环（含无限展开泛型别名）在编译期报错。

### type-stdlib-bridge

**标准库动态集合与结构化字面量构造协议** `[DONE]`

- 集合字面量通过结构化 Builder 协议对接标准库集合（`Map[K, V]`、`List[T]`、`Set[T]`）及任意自定义类型，完整方法签名、期望类型分派与空字面量规则统一以 [`op-collection-literal`](05-expressions-and-flow.md#op-collection-literal) 为准。
- **无期望类型默认绑定**：非空列表默认推导为 `array[T, N]`；非空字典与字典纯展开默认绑定上层标准库 `Map[K, V]`（经编译器语言项桥接，不受同名遮蔽影响）；空字面量 `[]` 与 `[:]` 在无期望类型时因无法推导元素/键值类型直接报错。

### type-enum-discriminant

**纯标量枚举判别值、自动递增、唯一性与显式整数转换** `[DONE]`

Ink 的 `enum` 仅支持**纯标量整数判别值变体**（底层物理布局与 `#[tag(IntType)]` 见 [`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag)）：

- **判别值表达式与类型校验**：
  - `= Expr` 须为编译期整型常量表达式（支持未定型 `comptime_int` 或与目标判别类型精确一致的具体整型；不同具体整型按 [`conv-numeric-explicit`](#conv-numeric-explicit) 报错），允许前向引用同 `enum` 内其他变体（环依赖报错）；
  - 目标判别类型优先级：`#[tag(IntType)]` → `#[repr("C")]` 对应目标平台 C ABI 有符号 `int` → 默认 `i64`。
- **自动赋值与递增**：按展开后声明序，首变体省略 `= Expr` 取 `0`，后续变体取前一变体 `+ 1`；溢出目标判别类型最大值时报编译错误。
- **唯一性**：同一 `enum` 内所有变体判别值须两两互异；别名常量使用 `static comptime const Alias: E = E.Variant;` 表达。
- **空枚举（`enum Empty {}`）**：允许声明为不可构造的空类型，但不属于 FFI 安全类型（布局见 [`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag)）。
- **封闭有效判别值不变量**：运行期任意 `enum` 值的物理位模式须等于某个已声明变体的判别值；经 FFI 或 `ptrCast`/`fromAddr` 读入非法判别值属 UB（见 [`layout-ffi-validity`](09-layout-and-ffi.md#layout-ffi-validity)）。
- **与整数之间的转换**：
  - 禁止 `enum` 与整数之间的隐式转换；
  - 允许显式 `cast[IntType](e)` 转为内置整型（按源判别类型的符号性执行低位截断、有符号符号扩展或无符号零扩展），默认内建 `==`/`!=`，满足 `isUnmanaged(E) == true` 且可用作值泛型参数；
  - 禁止从整数直接 `cast[EnumType](x)` 强转为枚举。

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
- **布尔字面量**：`true` / `false` 为 `bool`；
- **空字面量 `null`**：**无默认类型**；在无期望 `?T` 上下文时（如 `const x = null;`、`identity(null)`、`null == null`）直接报编译错误。
- **单表达式 / 语句落地边界（无跨语句延迟统一）**：Ink 全语言遵循**局部双向类型检查**模型（与 [`closure-type-inference`](04-calls-and-lifecycle.md#closure-type-inference) 一致，不做跨语句 Hindley-Milner 类型变量统一）。`comptime_int` / `comptime_float` 为编译器内部不可拼写纯编译期类型（见 [`ct-only-types`](08-comptime-and-metaprog.md#ct-only-types)），离开纯未定型表达式组合到达具体类型落地边界时必须立即定型——存在具体期望类型则按 [`conv-implicit-literal`](#conv-implicit-literal) 校验定型，不存在期望类型则按本条默认落地为 `i64` / `f64`。无期望类型的典型默认落地边界包括：
  1. 省略 `: Type` 标注的变量绑定（局部 `const` / `var`、局部 `comptime const` / `comptime var`、经典 `for` 初始化绑定，以及无上下文 `lambda` 形参默认值，如 `const x = 1 + 2;` 落地为 `i64`）；
  2. 孤立表达式语句，以及无外层期望类型的 `RangeExpr`（如 `const range = 1..3;` 落地为 `Range[i64]`）、`CollectionLiteral`、元组字面量、`IfExpr`、`orelse` 与省略 `-> ReturnType` 的 `lambda` 返回推导；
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
     - 纯 `comptime_int` 表达式中发生除零（`1 / 0`、`1 % 0`）、负移位量（`1 << -1`、`1 >> -1`）或字面量/任意中间运算超出编译器编译期整数位宽上限（编译器保证至少支持 256 位精度）时，直接报编译错误；纯 `comptime_float` 算术遵循 IEEE 754 `f64`（如 `1e308 * 10.0 -> +Inf`），`comptime_int` 与 `comptime_float` 禁止直接混合运算或比较（如 `1 + 2.0`、`1 == 1.0` 直接报类型错误）；
     - 由此，`const b: i32 = 1 + 2;`、`const a: i8 = -128;`、`const y: i8 = 128 - 1;`、`const mask: u8 = (1 << 8) - 1;` 均在 `comptime_int` 域求得精确值后合法定型；而 `const x: i8 = 127 + 1;` 在定型至 `i8` 时报编译期范围溢出错误。
  2. **纯未定型比较运算**：当 `==`、`!=`、`<`、`<=`、`>`、`>=` 两侧均为 `comptime_int`（或均为 `comptime_float`）时，直接在未定型域按精确值比较，结果类型为 `bool`（不先默认定型为 `i64`）。
  3. **与具体类型混合的二元运算**：
     - 普通算术、按位与比较运算（`+`、`-`、`*`、`/`、`%`、`&`、`|`、`^`、`==`、`!=`、`<`、`<=`、`>`、`>=`）：若一侧为具体数值类型 `T` 而另一侧为同类未定型表达式，先求得未定型侧精确值并按 `T` 定型校验范围，整表达式随后成为具体类型 `T` 的普通运算；异类混用直接报错；
     - 移位运算（`<<`、`>>`、`<<=`、`>>=`）：
       - 左侧为具体整型 `T`、右侧为 `comptime_int`：右侧统一按 `i64` 定型校验范围（超出 `i64` 范围报编译错误），随后按 [`arith-int-shift`](#arith-int-shift) 规则掩码移位（对 `< 0` 或 `>= N` 的常量移位量可发出静态告警）；
       - 左侧为 `comptime_int`、右侧为具体整型 `S`：左侧不采纳 `S`，若外层存在具体期望整型 `E` 则下推 `E` 给左侧定型校验，否则左侧默认定型为 `i64`。
- **局部双向期望类型下推与阻断边界**：
  - **向下透传期望类型 `E` 的构造**：
    1. 括号分组 `(expr)`、`ComptimeExpr`（`comptime(expr)`）与 `ComptimeIfExpr`；
    2. 单层可空期望类型 `?U`（先交由可原生处理 `?U` 的复合构造如 `IfExpr`、`orelse`、`CollectionLiteral`，其余按 [`conv-implicit-composition`](#conv-implicit-composition) 剥离 1 层 `?` 下推 `U`）；
    3. `IfExpr`（[`branch-result-type`](05-expressions-and-flow.md#branch-result-type)）、`orelse`（[`op-nullable-ops`](05-expressions-and-flow.md#op-nullable-ops)）与立即调用无标注 `lambda` 的返回体（[`closure-type-inference`](04-calls-and-lifecycle.md#closure-type-inference)）；
    4. `CollectionLiteral`（[`op-collection-literal`](05-expressions-and-flow.md#op-collection-literal)）、元组字面量 `(e1, e2, ...)`（期望 `tuple[E1, ...]` 逐位下推 `Ei`）、`RangeExpr`（[`type-builtin-range`](#type-builtin-range)）以及同类别 `cast[E](expr)`（[`conv-cast`](#conv-cast)）；
    5. 带显式非引用类型标注（`BindingTarget : ElemE`）的 `for-in` / `comptime for` 对有下界 `RangeExpr` 与数组字面量源的受限下推；
    6. 移位表达式 `lhs << rhs` / `lhs >> rhs` 当左侧为 `comptime_int` 且右侧为具体整型时，仅向左侧 `lhs` 下推外层期望整型 `E`。
  - **阻断下推的边界**：
    - 纯未定型算术表达式（如 `1 + 2`、`127 + 1`）先闭合求值再于顶层校验定型，不把外层期望类型下推至子节点执行定宽运算；
    - 含非纯未定型子表达式的一般一元 / 二元算术与位运算（如 `(if (c) 1 else 2) + 3`、`(opt orelse 0) + 1`）**不**将外层期望类型向下透传给子表达式——子表达式按自身无期望上下文独立推导后参与二元运算规则（例如 `const bad: i32 = (if (c) 1 else 2) + 3;` 中 `if` 独立落地为 `i64`，整表达式类型为 `i64`，赋给 `i32` 按 [`conv-numeric-explicit`](#conv-numeric-explicit) 报编译错误；需要 `i32` 时应写作 `cast[i32](if (c) 1 else 2) + 3` 或拆出带类型标注的中间绑定）；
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

- **指针多态向上转型（零重分配，支持 `new` / `delete` 堆多态、普通对象指针及其单层可空指针形态）**：
  - `*Derived` → `*Base` 或 `*const Base`，`*const Derived` → `*const Base`，以及单层可空形态 `?*Derived` → `?*Base` 或 `?*const Base`、`?*const Derived` → `?*const Base`（单对象指针零拷贝调整，空值 `null` 保持零值表示，保留动态虚表，`delete` 经虚析构 `__deinit__` 销毁实际派生类；禁止经 `*Base` / `?*Base` 做数组步进或切片覆写）；
  - `*T`（`T` 在主定义中实现了封闭运行期接口 `Interface`，涵盖 `struct`、`class`、`enum`、`union`）或 `*SubIface` → `*Interface` 或 `*const Interface`、`*const T` / `*const SubIface` → `*const Interface`，以及单层可空形态 `?*T` / `?*SubIface` → `?*Interface` 或 `?*const Interface`、`?*const T` / `?*const SubIface` → `?*const Interface`（非空时零重分配构造双槽胖指针 `{data_ptr, vtable_ptr}`，虚表内嵌类型身份、封闭接口表、对象尺寸/对齐、`drop_in_place` 与 `delete_thunk`；源为 `null` 时直接产出 `{0, 0}` 空胖指针且不解引用空 `data_ptr`；见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism) 与 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)）。
- **引用多态绑定（`&Base` / `&const Base` 与 `&Interface` / `&const Interface`，详见 [`call-param-const-ref`](04-calls-and-lifecycle.md#call-param-const-ref) 与 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)）**：
  - `Derived`（含左值、`Rvalue` 临时对象、`&Derived` 或 `&const Derived`）→ `&const Base`（只读零拷贝直绑；绑定纯右值临时时遵循 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)）；`Derived` `MutablePlace`（或 `&Derived`）→ `&Base`（可变借用直绑，禁止对非 `#[final]` `&Base` 整体赋值或 `move`）；
  - 任意实现了运行期接口 `Interface` 的类型 `T`（含左值、`Rvalue` 临时对象、`&T` / `&SubIface` / `*p` 解引用）→ `&const Interface`（或对 `MutablePlace` → `&Interface`），构造零堆分配双槽引用胖指针 `{data_ptr, vtable_ptr}`（见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)）。

#### conv-implicit-view-ptr

**数组、切片、引用与指针的只读性转换**（元素类型 `T` 严格不变；指针与引用的 `class` 与 `interface` 向上转型见 [`conv-implicit-polymorphic`](#conv-implicit-polymorphic)）

- **可变左值 `array[T, N]`**（`MutablePlace`，排除 `#[packed]` 字段及其内联嵌套成员，见 [`layout-packed`](09-layout-and-ffi.md#layout-packed)） → `mut_slice[T]` 或 `slice[T]`；
- **只读左值 `array[T, N]`**（`ConstPlace`，含 `.rodata` 的 `comptime const` 数组，排除 `#[packed]` 字段及其内联嵌套成员） → 仅允许转为只读 `slice[T]`，禁止转为 `mut_slice[T]`；
- **临时右值 `array[T, N]`**（`Rvalue`，如 `[1, 2, 3]`） → 允许转为只读 `slice[T]`，禁止转为 `mut_slice[T]`（临时数组寿命止于所在完整语句结束，跨语句保留该切片属悬垂 UB，见 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime) 与 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）；
- **单向只读退化**：`mut_slice[T]` → `slice[T]`、`*T` → `*const T`、`?*T` → `?*const T`、`*Interface` → `*const Interface`、`?*Interface` → `?*const Interface`、`&T` → `&const T`、`&Interface` → `&const Interface`（反向严格禁止；`slice[Derived]` / `mut_slice[Derived]` 禁止隐式转为 `slice[Base]` / `mut_slice[Base]`，避免数组步幅错位）。

#### conv-implicit-callable

**函数值与闭包转换**（详见 [`closure-fn-value`](04-calls-and-lifecycle.md#closure-fn-value)）

- **签名兼容判定**：形参个数、各形参静态类型与返回类型须严格一致（不变），忽略形参名、默认实参与 `#[noreturn]`；重载函数名或泛型函数名作为值赋给期望 `FuncType` 时，按期望签名唯一筛选/推导目标函数（存在歧义或无法唯一推导时报编译错误）。
- **向默认 Ink ABI `func(...) -> R` 转换**：非 `comptime` 的 `lambda`、自由函数、`static` 方法或局部函数转为签名兼容的 `func(...) -> R`（双槽 RAII `{fn_ptr, env_ptr}`；无捕获者 `env_ptr == null` 零堆分配，有捕获者独占堆环境并在 `__deinit__` 确定性销毁；**禁止 `comptime func` 与 `comptime lambda` 转为运行期 `func(...) -> R`**，编译期高阶回调通过泛型 `F: type` 传递）。
- **向非 Ink `#[abi(...)]` 函数类型转换**：无捕获非 `comptime` `lambda`（未标注 `#[abi]` 或标注同 ABI）及对应 ABI 的非 `comptime` 自由函数、`static` 方法、局部函数转为签名与 ABI 兼容的单槽裸函数指针（带捕获 `lambda` 严格禁止）。

#### conv-implicit-composition

**两段式隐式转换组合规则与边界**

上述 5 类隐式转换按固定两段式顺序组合，一次隐式转换序列**至多执行 2 步**（阶段 1 至多 1 步 + 阶段 2 至多 1 步）：

- **阶段 1（核心转换，0 或 1 步）**：恒等（0 步），或从以下 4 类核心转换中应用**至多 1 步**（彼此不再继续串接；多态向上转型伴随的只读退化直接并入 `polymorphic` 单条规则）：
  - [`conv-implicit-literal`](#conv-implicit-literal)（未定型数字表达式定型）；
  - [`conv-implicit-polymorphic`](#conv-implicit-polymorphic)（`class` / `interface` 指针、单层可空指针与引用向上转型，含同步只读退化；多级向上转型均计为单步）；
  - [`conv-implicit-view-ptr`](#conv-implicit-view-ptr)（`array[T, N]` → `mut_slice[T]` / `slice[T]`、`mut_slice[T]` → `slice[T]`、`*T` → `*const T`、`?*T` → `?*const T`、`*Interface` → `*const Interface`、`?*Interface` → `?*const Interface`、`&T` → `&const T`、`&Interface` → `&const Interface`）；
  - [`conv-implicit-callable`](#conv-implicit-callable)（兼容闭包 / 自由函数 / `static` 方法 / 局部函数 → `FuncType`）。
- **阶段 2（单层可空包装，0 或 1 步）**：恒等（0 步），或在阶段 1 产出非 `void`、非引用中间类型 `U` 之后应用至多 1 次 [`conv-implicit-nullable`](#conv-implicit-nullable)（`U → ?U`）。
- **`null` 字面量直达规则**：`null → ?T`（`T` 非 `void` 且非引用，含 `??U`，代表最外层为空）直接作为单步 [`conv-implicit-nullable`](#conv-implicit-nullable) 完成。
- **双向期望类型下推顺序**：当上下文期望类型为 `?U`（`U` 非 `void`）时：
  1. 若源表达式为 `null` 或静态类型已与 `?U` 精确匹配，直接完成；
  2. 若源表达式为可原生处理 `?U` 期望类型的复合构造（`IfExpr`、`ComptimeIfExpr`、`orelse`、`CollectionLiteral`），先将完整 `?U` 交由该构造自身规则处理（保证如 `const x: ??i32 = if (c) someOpt else null;` 中 `null` 表示外层为空而非 `Some(null)`）；
  3. 若 `?U` 为单层可空原生指针（`?*...`）且源表达式自身静态类型已为单层可空原生指针 `?*S`，当 `?*S → ?U` 满足阶段 1 单层可空指针协变（[`conv-implicit-polymorphic`](#conv-implicit-polymorphic) 或 [`conv-implicit-view-ptr`](#conv-implicit-view-ptr)）时，直接按“1 步阶段 1 + 0 步阶段 2”完成（不剥离外层 `?`）；
  4. 其余情形剥离最外层 1 层 `?`（不递归剥离第二层），将 `U` 作为阶段 1 期望类型下推给源表达式，阶段 1 成功后在阶段 2 包装为 `?U`。
- **明确禁止的组合与前置约束继承**：
  1. **禁止多层自动可空包装**：阶段 2 至多执行 1 次，禁止 `T → ?T → ??T`、`1 → i32 → ?i32 → ??i32` 或 `new Derived() → *Base → ?*Base → ??*Base`（仅当源表达式静态类型本身已为 `?S` 时，允许经阶段 1 保持 `?S` 或单层可空指针协变为 `?T` 后，再执行 1 次阶段 2 单层包装为 `??T`）；
  2. **禁止多层可空与非指针可空容器内部协变**：除阶段 1 明确放行的**单层可空原生指针**（`?*Derived → ?*Base` / `?*const Base`、`?*T → ?*Interface` / `?*const Interface`、`?*T → ?*const T`、`?*Interface → ?*const Interface`）外，不允许穿透外层 `?` 对内层执行隐式转换——多层可空指针 `??*Derived → ??*Base`、`??*T → ??*const T` 以及非指针可空复合类型 `?mut_slice[T] → ?slice[T]`、`?array[T, N] → ?slice[T]` 与 `?lambda → ?func(...)` 均**非法**（须显式通过 `if`、`?.` 或解包重建表达）；
  3. **完整继承阶段 1 地点、只读性与对齐边界**：叠加阶段 2 不放宽阶段 1 的任何限制——`ConstPlace` 数组禁止转为 `?mut_slice[T]`；`#[packed]` 成员禁止经数组/切片转换进入 `?slice[T]`；临时右值数组转 `?slice[T]` 后仅在当前语句内有效，跨语句使用属 UB（[`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）；
  4. **重载匹配等级**：单步与两段式组合转换在函数重载决议中的优先级由 [`call-overload-ranking`](04-calls-and-lifecycle.md#call-overload-ranking) 规定。

```ink
func takeOptSlice(s: ?slice[i32]) -> void {}

func compositionDemo(optDerived: ?*Derived, optMutPtr: ?*i32, optMutSlice: ?mut_slice[i32], nestedDerived: ??*Derived) -> void {
    const a: ?i32 = 1;                       // OK: comptime_int -> i32 -> ?i32（两段式）
    const b: ?*Base = new Derived();         // OK: *Derived -> *Base -> ?*Base（两段式）
    defer delete b;

    var x: i32 = 0;
    const p: ?*const i32 = &x;               // OK: *i32 -> *const i32 -> ?*const i32（两段式）
    const f: ?func(i32) -> i32 = lambda(v) => v + 1; // OK: 双向推导出 v: i32，擦除后包装为 ?func(...)

    const upBase: ?*Base = optDerived;       // OK: ?*Derived -> ?*Base（阶段 1 单层可空指针多态协变）
    const roPtr: ?*const i32 = optMutPtr;    // OK: ?*i32 -> ?*const i32（阶段 1 单层可空指针只读退化）

    var arr: array[i32, 3] = [1, 2, 3];
    const s1: ?slice[i32] = arr;             // OK: MutablePlace array -> slice -> ?slice
    takeOptSlice([1, 2, 3]);                 // OK: 临时数组 -> slice -> ?slice（语句结束销毁临时数组）

    const opt1: ?i32 = a;
    const nested: ??i32 = opt1;              // OK: 源类型已为 ?i32，仅执行 1 次阶段 2 包装

    // const bad1: ??i32 = 1;                // Error: 禁止叠加两层可空包装（阶段 2 至多 1 次）
    // const bad2: ??*Base = new Derived();  // Error: 禁止叠加两层可空包装
    // const bad3: ??*Base = nestedDerived;  // Error: 禁止多层可空指针 ??*Derived -> ??*Base 内部协变
    // const bad4: ?slice[i32] = optMutSlice; // Error: 禁止非指针可空容器 ?mut_slice[T] -> ?slice[T] 内部协变
    _ = (p, move(f), upBase, roPtr, s1, nested, optMutSlice, nestedDerived);
}
```

### conv-explicit-cast

**显式转换原语（`cast` / `dynCast` / `checkCast` / `constCast` / `ptrCast`）** `[DONE]`

Ink 不设中缀 `CastExpr`（关键字 `as` 仅用于模块导入别名），所有显式值转换统一通过 5 个**编译器特殊原语（Special Form）**表达（复用 `PostfixExpr` 泛型实参语法；符号归属与消歧见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)）：

- **通用 Special Form 约束**：
  - 5 个值转换原语（`cast`、`dynCast`、`checkCast`、`constCast`、`ptrCast`）**仅限直接调用形态 `<name>[TargetType](expr)`**（严格 1 个编译期 `type` 位置实参与 1 个位置值实参，禁止命名实参、参数包展开、作为独立函数值传递或取地址）；其表达式结果地点分类恒为 **`Rvalue`**（[`place-category`](03-memory-and-ownership.md#place-category)）；
  - 除下列各原语明确放行的规则外，其余转换组合一律报编译错误。

#### conv-cast

**`cast[TargetType](expr) -> TargetType`（静态显式转换：零陷阱）**

专用于静态可判定的标量转换与非引用、非 `void` 的 [`conv-implicit`](#conv-implicit) 白名单显式书写（`TargetType` 禁止为 `void` 或引用类型 `&U` / `&const U`）：

- **未定型数字表达式的 `cast` 规则**：
  - **同类定型（含单层可空）**：若 `expr` 为纯未定型整数 `comptime_int` 且 `TargetType` 为内置整型（或 `?Int`），或 `expr` 为纯未定型浮点 `comptime_float` 且 `TargetType` 为内置浮点（或 `?Float`），则下推 `TargetType` 并按 [`conv-implicit-literal`](#conv-implicit-literal) 执行编译期范围校验（如 `cast[i8](127 + 1)`、`cast[u8](300)` 直接报范围溢出错误；如需截断，先定型为具体整型再转换，如 `cast[i8](cast[i64](127) + 1)`）；
  - **跨类标量转换**：若 `expr` 为 `comptime_int` 而 `TargetType` 为浮点（如 `cast[f64](1)`），或 `expr` 为 `comptime_float` 而 `TargetType` 为整型（如 `cast[i32](3.7)`），先按默认类型（`i64` / `f64`，校验范围）定型，再执行下述显式标量转换。
- **整型 ↔ 整型**（`i8`–`i64` / `u8`–`u64` / `isize` / `usize`）：
  - 宽 → 窄保留低位截断；窄 → 宽按**源类型**符号性做符号扩展或零扩展；同宽有/无符号按补码位模式重解释；运行期与 `comptime` 行为一致，零陷阱。
- **浮点 ↔ 整型与浮点 ↔ 浮点**（`f32` / `f64`）：
  - **浮点 → 整型**：运行期与 `comptime` 统一采用**饱和向零截断**（`NaN -> 0`，`>= T.MAX` / `+Inf -> T.MAX`，`<= T.MIN` / `-Inf -> T.MIN`，范围内向零截断），无 UB、零陷阱；
  - **整型 → 浮点**与 **`f64 → f32`**：IEEE 754 向最近偶数舍入；**`f32 → f64`**：无损精确提升。
- **`bool` ↔ 整型**：仅允许 `cast[Int](boolVal)`（`false -> 0`、`true -> 1`），禁止 `cast[bool](intVal)`。
- **`char` ↔ 整型**：允许 `cast[Int](charVal)`（无符号 32 位码点截断/扩展）与 `cast[char](u8Val)`；禁止其他整型直接 `cast[char]`（使用 `char.fromU32(x) -> ?char`）。
- **纯标量 `enum` ↔ 整型**：允许 `cast[Int](e)`（按源判别类型符号性截断/符号扩展/零扩展）；禁止整数 `cast[EnumType]`。
- **隐式白名单显式化与同类型恒等**：除引用类型与 `void` 外，任意满足 [`conv-implicit`](#conv-implicit) 白名单（含两段式组合）及同类型恒等 `cast[T](T)` 均可写作 `cast[TargetType](expr)`（显式标量转换如具体 `i64 -> i32` 不自动与 `T -> ?T` 合并于单次 `cast[?i32](myI64)`）。
- **`cast` 显式禁令**：禁止引用类型 `&U`/`&const U`、禁止 `void`、禁止动态向下/跨接口转型（用 `dynCast`/`checkCast`）、禁止按值对象切片、禁止可空解包 `?T -> T`、禁止去只读（用 `constCast`）、禁止指针重解释（用 `ptrCast`）、禁止整数 ↔ 指针转换（用 `ptrAddr`/`addr`/`fromAddr`）。

#### conv-dyncast

**`dynCast[TargetType](expr) -> ?TargetType`（动态指针转型）**

`dynCast` 用于多态 `class` 指针与接口存在类型指针的动态向下转型 / 跨接口转型（不转移所有权、不释放对象）。

- **类型约束**：`TargetType` 须为非可空 `*Target` 或 `*const Target`；`expr` 须为同只读级别或更强可变性的多态指针（`*Base`/`?*Base`/`*Interface`/`?*Interface` 可转 `*Target`/`*const Target`；`*const ...` 仅可转 `*const Target`；泛型单态化后源为实现接口的具体类型指针如 `*Quad` 时亦合法放行）。
- **语义与静态可达性**：
  - `expr == null` 或动态类型不满足 `Target` 时返回 `null`，满足时返回非空 `?TargetType`（零堆分配、零陷阱）；
  - 静态可证明必不可能成立时报错（如 `#[final]` 类转无关类或未实现接口；注意非 `#[final] class Animal` 虽自身未实现 `IDrawable`，但可能存在派生类同时继承 `Animal` 并实现 `IDrawable`，故 `dynCast[*Animal](d: *IDrawable)` 与 `dynCast[*IDrawable](a: *Animal)` 均属静态可达）；静态必成立时放行（非泛型处可告警）。

#### conv-checkcast

**`checkCast[TargetType](expr) -> TargetType`（运行期检查解包与断言转型：失败确定性陷阱）**

- **允许形态**：
  1. **单层可空解包**：`?T → T`（含 `??U → ?U`，`TargetType` 非 `void`；若 `T` 为 `IsNonMovable` 则禁止按值解包搬移；若 `T` 可移动但不可隐式拷贝，要求 `expr` 为右值或 `move(opt)`）；
  2. **多态指针向下 / 跨接口转型**：同 `dynCast` 指针约束，返回非可空 `TargetType`。
- **失败契约**：运行期遇 `null` 或动态类型不匹配时触发**确定性运行期陷阱**；显式 `comptime` 求值中失败直接报**编译错误**；普通运行期常量折叠遵循 as-if 原则保留陷阱。静态必不可能成立时报错，泛型单态化同类型时合法放行。

#### conv-constcast

**`constCast[TargetType](expr) -> TargetType`（原生指针显式去 / 加只读）**

`constCast` 仅改变原生指针只读限定（`comptime` 禁止执行，见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)）。

- **允许形态**：仅允许 0 层或 1 层可空的 `*const T ↔ *T`、`?*const T ↔ ?*T`、`*const Interface ↔ *Interface`、`?*const Interface ↔ ?*Interface`（以及泛型单态化后源目标同类型恒等），要求目标指向类型与可空性（非空对非空、单层 `?` 对单层 `?`）严格一致。
- **未定义行为边界**：经去只读指针写入只读静态存储或非 `#[mutable]` 的 `const` 对象属 UB。

#### conv-ptrcast

**`ptrCast[TargetType](expr) -> TargetType`（单槽原生指针与 FFI 裸函数指针重解释）**

`ptrCast` 不得移除只读限定，不得在指针与整数之间转换（`comptime` 禁止执行）。

- **允许形态**（保持 0 层或 1 层可空性一致，仅限单槽指针，禁止双槽 `*Interface`）：
  1. **单槽数据指针重解释**：`*T → *U`、`*const T → *const U`、`*T → *const U`（及单层可空形态）；禁止 `*const T → *U`；
  2. **非 Ink `#[abi(...)]` 裸函数指针重解释**：允许非 Ink 单槽裸函数指针互转；当目标满足函数指针与数据指针等宽时，允许 `*u8`/`*const u8` 转为非 Ink 裸函数指针，反向仅允许转为只读 `*const u8`（禁止默认 Ink ABI 双槽 `func(...) -> R` 参与）。
- **禁止与位型边界**：禁止用于整数 ↔ 指针转换或切片；解引用重解释指针须满足对齐与 [`layout-ffi-validity`](09-layout-and-ffi.md#layout-ffi-validity) 有效位型不变量，否则属 UB。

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

**编译期求值与运行期常量折叠一致性** `[DONE]`

- **具体定型整型在运行期与 `comptime` 保持统一语义**：
  - 无论在普通运行期代码、编译器常量折叠，还是在显式 `comptime` 求值上下文（`comptime const`、`comptime(...)`、`comptime func`、运行期全局变量 / 静态字段静态初始化器、被 `comptime` 调用的普通 `func`）中，**已定型的具体整型**（`i8`–`u64` / `isize` / `usize`）的 `+`、`-`、`*`、一元 `-`、`T.MIN / -1`、`T.MIN % -1` 及移位掩码 `rhs & (N - 1)` **一律保持与运行期完全一致的回绕 / 掩码语义**（确保同一普通 `func` 如哈希、CRC 算法在运行期与 `comptime` 产出完全一致的结果；编译器可对明显常量溢出或越界移位发出静态告警，不得变成编译错误）；
  - **整型除零（`rhs == 0`）**：在显式 `comptime` 求值上下文（含全局变量静态初始化器）直接报**编译错误**；在普通运行期表达式常量折叠中保留运行期陷阱（不得按 UB 消除，且不得误阻断静态不可达分支）。
- **纯未定型整数 `comptime_int` 与字面量定型校验**：
  - 纯未定型 `comptime_int` 表达式（如 `const x: i8 = 127 + 1;`、`1 / 0`、`1 << -1`）始终执行精确任意精度算术与定型范围校验，除零、负移位量或超出目标区间 `[T.MIN, T.MAX]` 一律直接报**编译错误**（见 [`conv-implicit-literal`](#conv-implicit-literal)）。

### arith-float

**浮点数运算、比较、`%` 禁用与 `comptime` IEEE 754 语义** `[DONE]`

- **IEEE 754 算术**：`f32` 与 `f64` 的 `+`、`-`、`*`、`/` 与一元 `+`、`-` 严格遵循 IEEE 754 binary32 / binary64 语义，默认舍入模式为向最近偶数舍入（roundTiesToEven），禁止改变求值精度的隐式 FMA 收缩；浮点除零不触发陷阱（`+x / 0.0 → +Inf`、`-x / 0.0 → -Inf`、`0.0 / 0.0 → NaN`）。
- **禁止浮点 `%`**：`f32` 与 `f64` 不支持 `%` / `%=` 运算符；浮点取余由数学库以具名方法显式提供。
- **IEEE 754 比较与 `NaN`**：`+0.0 == -0.0` 为 `true`；任一操作数为 `NaN` 时，`==`/`<`/`<=`/`>`/`>=` 恒为 `false`，`!=` 恒为 `true`。
- **`comptime` 浮点与物化一致性**：编译期浮点算术与运行期保持 IEEE 754 一致，允许在 `comptime` 求值并物化 `±Inf` 与 `NaN`（跨宿主物化 `NaN` 统一规范化为目标静默 `NaN` 位型；`std.core` 提供 `f32.INF`/`f64.INF`/`f32.NAN`/`f64.NAN` 常量；编译器可对字面量浮点除零发出静态告警）。
