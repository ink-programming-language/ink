# 02. 类型系统、内置类型、字面量与类型转换 `[DONE]`

本册规定类型的使用范围、字面量定型、隐式与显式转换，以及运行期和编译期的算术行为。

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
- `type`、编译期枚举和编译期反射元信息仅供编译期使用，见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved) 与 [`ct-only-types`](08-comptime-and-metaprog.md#ct-only-types)。运行期反射类型见 [`type-builtin-runtime`](#type-builtin-runtime)。

**标量关联常量与核心方法**

`std.core` 随隐式 Prelude 为所有内置整型提供静态编译期常量 `T.MIN` 和 `T.MAX`，为 `f32` 和 `f64` 提供 `INF` 和 `NAN` 常量。以下公开扩展方法在运行期和 `comptime` 均可调用。

| 扩展目标 | 实例方法 | 静态方法 |
| --- | --- | --- |
| `f32` | `public func toBits(&const self) -> u32` | `public static func fromBits(bits: u32) -> f32` |
| `f64` | `public func toBits(&const self) -> u64` | `public static func fromBits(bits: u64) -> f64` |
| `char` | — | `public static func fromU32(code: u32) -> ?char` |

- `toBits` 和 `fromBits` 分别对接收者的值和参数 `bits` 执行 [`bitCast`](#conv-bitcast)，目标类型为方法的返回类型。
- `char.fromU32` 在 `code` 属于 [`char` 的有效标量范围](09-layout-and-ffi.md#layout-ffi-validity)时返回对应字符，其他 `u32` 值返回 `null`。例如 `char.fromU32(0)` 返回 `'\0'`，`char.fromU32(0xD800)` 和 `char.fromU32(0x110000)` 均返回 `null`。

### type-void

**`void` 与零元组** `[DONE]`

`void` 表示无返回值。需要占位值时用空元组 `tuple[]`，其唯一值为 `()`，布局见 [`layout-struct-default`](09-layout-and-ffi.md#layout-struct-default)。

- `void` 可作函数、方法、静态校验装饰器、闭包和 `FuncType` 的返回类型。返回 `void` 的函数可用 `return;`、`return voidExpr;` 或自然落出。正常退出时的清理顺序见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)。非 `void` 函数的所有可达路径必须返回兼容值或静态不可落出。`#[noreturn]` 的限制与发散表达式对任意期望类型的兼容规则见 [`flow-noreturn`](05-expressions-and-flow.md#flow-noreturn)。
- `void` 表达式可独立成句或写为 `_ = voidExpr;`。两种形式都须符合 `SimpleStmt` 语法，也可用于 `for`、`if`、`switch` 的 `SimpleStmtList` 或 `defer`。句首的 `if` 按语句解析，直接用 `IfExpr` 成句须给整个表达式加括号。
- 括号、`comptime(voidExpr)` 和 `delete` 均可产生 `void`。条件表达式的结果类型见 [`branch-result-type`](05-expressions-and-flow.md#branch-result-type)，可选调用见 [`op-optional-chain`](05-expressions-and-flow.md#op-optional-chain)，箭头闭包推导见 [`closure-type-inference`](04-calls-and-lifecycle.md#closure-type-inference)。
- 局部 `var` 和 `const` 声明中，仅当整个 `VarBinding` 为未标注类型的 `_ = Expr` 时，初值才可定型为 `void`。该项仍按声明顺序求值，不引入名字，也不为 `void` 结果分配存储或安排析构。具名绑定推导出 `void` 或对 `_` 显式标注 `void` 均报编译错误。非 `void` 结果的丢弃与匿名绑定见 [`place-category`](03-memory-and-ownership.md#place-category)。
- 编译期可用于类型判等（含 `void is void`）、`typeof(voidExpr)`、`typeInfo(void)`、[比较运算查询](05-expressions-and-flow.md#op-comparison-query)、`using` 及仅在上述合法位置使用该类型的泛型实参。`isUnmanaged(void)` 和 `isMovable(void)` 均为 `false`。
- 禁止将 `void` 用作变量、字段或形参。作为[复合类型的元素、内层或指向目标](#type-builtin-compound)、[扩展目标](06-oop-and-interfaces.md#extend-template-params)和[分配目标](03-memory-and-ownership.md#mem-new-delete)的限制见各自定义。原始字节指针用 `*u8` 或 `*const u8`，不透明 FFI 对象见 [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol)。

```ink
func noop() -> void {}
func forwardVoid() -> void { return noop(); }  // OK: expr 静态类型为 void

func discardVoid(c: bool) -> void {
    (if (c) noop() else forwardVoid());    // OK
    _ = if (c) noop() else forwardVoid();  // OK
    // if (c) noop() else forwardVoid();   // 语法错误，句首的 if 进入语句产生式
    var _ = noop();                        // OK
    const _ = noop();                      // OK
    // var bad: void;                      // 编译错误，变量类型不能为 void
    // var x = noop();                     // 编译错误，具名绑定不能推导为 void
    // const _: void = noop();             // 编译错误，忽略项不能标注 void
    // var p: ?void = null;                // 编译错误，禁止 ?void
}

const unit: tuple[] = ();                  // 空元组的唯一值
```

---

## 2. 复合类型、别名与标准库

`std.builtin`、`std.core` 与上层标准库的三层划界、保留级别与消歧路径统一以 [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin) 和 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved) 为准；本节定义各类内置与核心协议类型的语义契约。

### type-builtin-compound

**内置复合类型的构造与使用** `[DONE]`

`array`、`slice`、`mut_slice`、`tuple` 和 `Code` 仅接受位置泛型实参，禁止 `NamedArgument`。

**元素与内层类型**。数组和切片的元素、元组的各分量以及 `?T` 的内层均禁止 `void`、裸接口和 FFI 不透明类型。在编译期帧内允许使用 [`IsComptimeOnly`](08-comptime-and-metaprog.md#ct-only-types) 类型。上述位置中，只有元组分量允许引用（`&U`、`&const U`）。例如，若 `I` 为接口，`?*I` 和 `tuple[&I]` 合法，`?I`、`?&I` 和 `slice[&I]` 在类型检查时报错。

- **`array[T, N]` 与单对象尺寸上限**：
  - 元素按值连续内联存储。
  - 长度 `N` 须为编译期 `usize` 常量（允许 `N == 0`）；所有具体运行期类型（`array`、`struct`、`class`、`union`、`tuple`、`?T` 等）的静态字节尺寸均不得超过目标 `isize.MAX`（确保有符号 `ptr.add(isize)` 与 `byteOffset(isize)` 可无溢出跨越任意单对象首尾，超限时报编译错误）；数组字面量默认推导见 [`op-collection-literal`](05-expressions-and-flow.md#op-collection-literal)。
  - `std.core` 的扩展方法 `len(&const self) -> usize` 直接返回模板实参 `N`，包括零长数组。
- **`slice[T]` 与 `mut_slice[T]`**：
  - 两种切片均为非拥有视图，前者只读、后者可写，元素类型 `T` 严格不变。槽位和空切片表示见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)。
  - [主定义](#type-builtin-representation)的 `len()` 返回当前视图的元素数。[下标和切片](05-expressions-and-flow.md#op-indexing-slicing)是内置操作，[`getUnchecked`](05-expressions-and-flow.md#op-index-unchecked) 和[迭代方法](05-expressions-and-flow.md#iter-for-in)由核心包扩展。
  - **裸指针访问与原始构造**：
    - 两种切片的 [`asPtr()` 和可写切片的 `asMutPtr()`](#type-builtin-representation) 只提取首地址，不读取元素。对 [`allocBuffer`](03-memory-and-ownership.md#mem-new-delete) 返回的存储可先取得地址，再就地构造元素。
    - `slice[T]` 提供 `static func fromRawParts(ptr: ?*const T, len: usize) -> slice[T]`。`mut_slice[T]` 提供 `static func fromRawParts(ptr: ?*T, len: usize) -> mut_slice[T]`。
    - `len == 0` 时 `fromRawParts` 产出[规范空切片](09-layout-and-ffi.md#layout-pointer-abi)，`asPtr` 和 `asMutPtr` 返回 `null`。`len > 0` 且 `ptr == null` 触发确定性运行期陷阱，`comptime` 报编译错误。
    - 当 `len > 0` 且元素有目标 ABI 布局时，`fromRawParts` 要求 `ptr` 满足 `align(T)` 对齐、`len * size(T) <= isize.MAX`，且整个区间在同一分配内并已初始化。运行期违约属 UB，`comptime` 在调用点报编译错误。
    - 对 `IsComptimeOnly` 元素类型 `T`，上述方法仅限在 `comptime` 求值上下文内调用，按 [`ct-slot-addressing`](08-comptime-and-metaprog.md#ct-slot-addressing) 检查，禁止物化或暴露至运行期。寿命边界见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)。
- **`*T` 与 `*const T`**（单槽具体/不透明指针与双槽存在类型指针 `*Interface` / `*const Interface`）：
  - `*T` 可变，`*const T` 只读，两者非空，可空形式在前面加 `?`。多级前缀中，最左侧的前缀位于最外层。例如，`?*const T` 是可空的只读指针，`*?T` 是指向可空值的非空指针。除 [`conv-implicit-polymorphic`](#conv-implicit-polymorphic) 外，目标类型严格不变。
  - 单槽指针可指向具体类型或 FFI 不透明类型，禁止指向 `void` 和引用。指向 `IsComptimeOnly` 的指针不能离开编译期帧，指向编译器托管属性记录的只读指针可按 [`meta-reflect-attribute`](10-reflection.md#meta-reflect-attribute) 返回给编译期调用方。接口视图的操作见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)。
  - **取址**。`&x` 对可变或只读地点分别产生 `*T` 或 `*const T`。引用透明取目标地址，接口引用产生对应接口指针。右值不可取址，左值须满足[局部初始化](03-memory-and-ownership.md#mem-raii-assign)和[对齐](09-layout-and-ffi.md#layout-packed)要求。对同一 `comptime const` 多次取址不保证地址相同。
  - **类型构造优先**。在 `UnaryExpr` 中，操作数为编译期 `type` 值时，`?`、`*`、`*const`、`&` 和 `&const` 构造类型值。这也适用于类型形参和编译期绑定，如 `comptime func makeRef(T: type) -> type { return &T; }`。若操作数不是编译期 `type` 值，使用 `?`、`*const` 或 `&const` 将在类型检查时报编译错误。
  - `std.builtin.addrOf(expr)` 只接收一个位置左值实参，在运行期与编译期均按取址规则处理，即使实参为 `type`。能实例化为 `T = type` 的泛型代码应使用它取址。
  - **解引用**。`*p` 按指针可变性产生[相应左值](03-memory-and-ownership.md#place-category)，禁止解引用不透明指针。原生指针不支持 `p[i]`，可对可下标的目标写 `(*p)[i]`。单槽指针的方法（含扩展）和目标同名成员的查找顺序见 [`op-deref`](05-expressions-and-flow.md#op-deref)。
  - 以下方法只适用于单槽指针。实例方法按值接收 `self`，可直接作用于[未对齐的指针字段](09-layout-and-ffi.md#layout-packed)。编译期禁用项见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。
    1. `p.addr() -> usize` 等价于 `ptrAddr(p)`。静态 `(*T).fromAddr(addr: usize) -> ?*T` 及只读形式允许不透明目标，地址 `0` 得到 `null`。
    2. `p.add(delta: isize) -> Self` 仅适用于非不透明目标。禁止在指向派生对象的基类指针上按基类步幅步进。有目标 ABI 布局时，运行期和编译期均按 `delta * size(T)` 字节偏移，元素尺寸见 [`layout-struct-default`](09-layout-and-ffi.md#layout-struct-default)。结果须非零且在同一分配的 `[0, len]` 内，禁止解引用尾后位置。纯编译期目标的步进与边界检查见 [`ct-slot-addressing`](08-comptime-and-metaprog.md#ct-slot-addressing)。违约在运行期属 UB，编译期报错。
    3. `std.core` 提供 `p.byteOffset(bytes: isize) -> Self` 和 `p.alignUp(align: usize) -> Self`，含不透明指针。前者要求结果在同一分配范围内，后者要求对齐为 2 的非负整数次幂。结果均不得溢出为零，违约属 UB。
  - **地址提取**。非空数据指针（含接口指针）可用 `std.builtin.ptrAddr(p) -> usize` 或 `std.builtin.ptrData(p) -> *u8`（只读时 `*const u8`）。非 Ink 裸函数指针须在等宽目标上先经 `ptrCast[*const u8]` 转换。编译期调用限制见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。
- **`&T` 与 `&const T`**（非拥有引用，浅绑定与寿命延长语义见 [`place-const-ref-view`](03-memory-and-ownership.md#place-const-ref-view)、[`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime) 与 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)）：
  - `&T` 为可变引用，`&const T` 为只读引用。两者均非空、不可重绑定，在表达式中透明求值为目标对象本身。
  - **允许位置**。函数、方法和 Lambda 形参、返回类型、局部 `const` 引用变量、复合类型 `const` 实例字段、`tuple` 元素、方法接收者（`&self` / `&const self`）、闭包引用捕获、[普通迭代](05-expressions-and-flow.md#iter-for-in)与[编译期循环展开](08-comptime-and-metaprog.md#ct-for)中的引用绑定。禁止用 `var` 声明引用。
  - **目标约束**。目标 `T` 须为非 `void`、非引用、非不透明的具体类型或[接口](06-oop-and-interfaces.md#iface-class-ref-self)。例如 `& &T` 非法。对[纯编译期类型](08-comptime-and-metaprog.md#ct-only-types)的引用仅限编译期帧内使用。禁止顶层或静态全局引用。引用作为 [`union` 字段](03-memory-and-ownership.md#mem-union-pod)或 [`new` 目标](03-memory-and-ownership.md#mem-new-delete)时按各自规则检查。
- **`?T`（可空类型）**：
  - 允许嵌套，`??U` 保留两层可空性。如何用 `null` 初始化或隐式包装见 [`conv-implicit-nullable`](#conv-implicit-nullable)。
  - `asPtr(&const self) -> ?*const T` 和 `asMutPtr(&self) -> ?*T` 在运行期和编译期都可借用内层槽。空值返回 `null`，非空时返回对应地址，不拷贝、移动或延长寿命，受 [`layout-packed`](09-layout-and-ffi.md#layout-packed) 约束。
  - `reset()` 和 `emplace(args...)` 均以 `&self` 接收已初始化的可空值，支持运行期和编译期调用。`reset()` 返回 `void`，`emplace` 返回新载荷的[可写引用 `&T`](04-calls-and-lifecycle.md#call-param-ref)。实参匹配、清空与原地构造见 [`mem-nullable-update`](03-memory-and-ownership.md#mem-nullable-update)。
  - 对 `?Mutex` 等不可移动的值可写 `if (const p = opt.asMutPtr(); p != null) { useLock(*checkCast[*Mutex](p)); }`。`.` 选择可空类型自身方法，`?.` 访问内层同名方法。
- **`tuple[T1, ...]`（匿名元组）**。一元组 `tuple[T]` 与 `T` 是不同类型。
- **函数类型 `FuncType`**。默认 Ink ABI 下，`func(...) -> R` 表示可携带捕获环境的函数值，`func_ptr(...) -> R` 表示函数入口指针。后者直接写 `p(args...)` 调用，不支持数据指针的解引用、步进或地址提取。对存放这两种值的变量取址仍按上面的 `*T` 规则处理。间接调用的实参绑定见 [`call-arg-syntax`](04-calls-and-lifecycle.md#call-arg-syntax)，函数类型身份和外部调用约定见 [`ffi-abi`](09-layout-and-ffi.md#ffi-abi)，转换见 [`conv-implicit-callable`](#conv-implicit-callable)。
- **`Code[Kind]`**。纯编译期语法片段类型，见 [`meta-quote-splice`](08-comptime-and-metaprog.md#meta-quote-splice)。

#### type-string

**字符串的存储、拷贝与借用**

`string` 是拥有型、不可变的 UTF-8 字符串 RAII 值类型。双槽布局、静态标志、空串哨兵和 `?string` 的空位型见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)。

| 来源 | 存储 | 拷贝与析构 |
| --- | --- | --- |
| 所有空串（含运行期拼接结果）、字符串字面量和 [`comptime` 物化串](08-comptime-and-metaprog.md#ct-materialize) | 以 `'\0'` 结尾的静态只读存储，无堆分配 | 只复制静态句柄，析构时无需释放缓冲 |
| 运行期动态构造的非空串 | 独占堆缓冲，不保证末尾有 `'\0'` | 支持 `move(s)` 和 `__copy__` 深拷贝，离开作用域时确定性析构并释放缓冲 |

[主定义](#type-builtin-representation)的 `len()` 返回 UTF-8 字节数，`bytes()` 只读借用这些字节，均不计入静态串末尾的 `'\0'`。空串的 `bytes()` 返回[规范空切片](09-layout-and-ffi.md#layout-pointer-abi)，其 [`asPtr()`](#type-builtin-compound) 返回 `null`。向 C 的 `*const u8` 形参传递时，须显式校验非空或复制到以 `'\0'` 结尾的缓冲。

`std.core` 通过 `extend string` 提供 `subslice(&const self, range: Range[usize]) -> slice[u8]`，等价于 `self.bytes()[range]`，越界处理见 [`op-indexing-slicing`](05-expressions-and-flow.md#op-indexing-slicing)。`chars(&const self) -> std.core.CharIterator` 借用字节视图，按 UTF-8 顺序解码并支持[按值迭代](05-expressions-and-flow.md#iter-for-in) `char`。这些视图和迭代器均不延长源串寿命。`CharIterator` 是核心包公开类型，其短名不自动进入 [Prelude](01-basic-concepts.md#basic-prelude-reserved)。

### type-builtin-representation

**基础模块中的内置类型声明** `[DONE]`

[基础模块](01-basic-concepts.md#basic-prelude-builtin)用 Ink 的 `struct` 语法声明 `slice`、`mut_slice` 和 `string` 的表示字段及普通方法。[绑定](architecture.md#arch-sema-core-items)后，每个声明只定义一个内置类型，[切片](#type-builtin-compound)与[字符串](#type-string)沿用各自的构造与使用规则。其他模块声明相同的字段组合不会取得内置语义。

以下示例给出基础模块的目标实现，列出全部实例字段和访问这些字段的方法。切片的 `fromRawParts` 由编译器提供。字符串长度掩码按目标 `usize` 位宽计算，避免在基础模块中引用核心包的 `isize.MAX`。

```ink
template[T: type]
public struct slice {
    private var data: ?*const T;
    private var count: usize;

    public func len(&const self) -> usize { return self.count; }
    public func asPtr(self) -> ?*const T { return self.data; }
}

template[T: type]
public struct mut_slice {
    private var data: ?*T;
    private var count: usize;

    public func len(&const self) -> usize { return self.count; }
    public func asPtr(self) -> ?*const T { return self.data; }
    public func asMutPtr(self) -> ?*T { return self.data; }
}

public struct string {
    private var data: *const u8;
    private var taggedLen: usize;

    public func len(&const self) -> usize {
        return self.taggedLen & ((~cast[usize](0)) >> 1);
    }

    public func bytes(&const self) -> slice[u8] {
        return slice[u8].fromRawParts(self.data, self.len());
    }
}
```

- 表示字段遵守[模块级私有访问](01-basic-concepts.md#basic-vis-default)。三种类型均不合成[逐字段构造器](04-calls-and-lifecycle.md#init-default-synth)。例如模块外的 `s.count` 和 `slice[i32](data = null, count = 1)` 均报编译错误。可写切片变量仍可整体赋值。
- 编译器按内置类型身份确定[布局](09-layout-and-ffi.md#layout-pointer-abi)、[拷贝](03-memory-and-ownership.md#mem-struct-copy)、[析构](04-calls-and-lifecycle.md#drop-raii-aggregate)、[`unmanaged` 资格](03-memory-and-ownership.md#mem-unmanaged-def)与[反射](10-reflection.md#meta-reflect-comptime)。例如切片赋值只复制视图，[字符串拷贝](#type-string)取决于存储来源，不能从表示字段推导。普通方法的[编译期执行](08-comptime-and-metaprog.md#ct-materialize)与运行期使用同一份 Ink 函数体。

### type-builtin-runtime

**编译器内置运行期反射元信息（`RuntimeTypeInfo` 族）** `[DONE]`

[`std.builtin`](01-basic-concepts.md#basic-prelude-reserved) 提供五种运行期反射只读句柄。编译期与运行期共用的 `TypeKind` 枚举见 [`reflect-type-kind`](10-reflection.md#reflect-type-kind)。查询 API 见 [`reflect-runtime`](10-reflection.md#reflect-runtime)，判等见 [`op-builtin-eq-string`](05-expressions-and-flow.md#op-builtin-eq-string) 和 [`reflect-identity`](10-reflection.md#reflect-identity)，`unmanaged` 资格见 [`mem-unmanaged-def`](03-memory-and-ownership.md#mem-unmanaged-def)，句柄布局见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)。

### type-builtin-range

**范围类型、包含测试与迭代** `[DONE]`

`RangeExpr` 对应以下六种由 `std.core` 用 Ink 实现的结构体。构造范围不要求端点类型 `T` 支持比较。六种范围用作容器下标时的条件见 [`op-indexing-slicing`](05-expressions-and-flow.md#op-indexing-slicing)。名称与绑定见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved) 和 [`arch-sema-core-items`](architecture.md#arch-sema-core-items)。

| `RangeExpr` | `std.core` 结构体 | `__contains__` 的扩展约束 | 绑定端点与 `x` 后的判断式 |
| --- | --- | --- | --- |
| `a..b` | `Range[T]` | `where (hasLe(T) && hasLt(T))` | `a <= x && x < b` |
| `a..=b` | `RangeInclusive[T]` | `where (hasLe(T))` | `a <= x && x <= b` |
| `a..` | `RangeFrom[T]` | `where (hasLe(T))` | `a <= x` |
| `..b` | `RangeTo[T]` | `where (hasLt(T))` | `x < b` |
| `..=b` | `RangeToInclusive[T]` | `where (hasLe(T))` | `x <= b` |
| `..` | `RangeFull` | 无约束 | `true` |

**端点类型**

- 期望类型为具体 `Range*[E]` 时（含剥离单层可空后），将 `E` 下推给端点。内置数组和切片下标按[下标的端点要求](05-expressions-and-flow.md#op-indexing-slicing)下推，[`for-in`](05-expressions-and-flow.md#iter-for-in) 按迭代绑定下推。对 `lhs in rangeExpr` 和 `lhs !in rangeExpr`，若 `lhs` 是内置具体整型、`f32`、`f64` 或 `char`，则向直接写出的 `RangeExpr` 下推 `typeof(lhs)`。例如 `myU8 in 0..10` 和 `myF32 in 0.0..1.0` 均合法。
- 无期望类型时，双端范围要求两端类型一致。一端为未定型数字而另一端为同类具体类型 `T` 时按 `T` 定型。纯未定型双端或单端范围在当前落地边界按 [`type-literal-default`](#type-literal-default) 默认定型为 `i64` 或 `f64`。不同具体数值类型或异类未定型数字混用时报编译错误。

**包含测试**

`std.core` 通过带上述 `where` 的[泛型扩展](06-oop-and-interfaces.md#extend-methods)为有端点的范围提供 [`__contains__`](05-expressions-and-flow.md#op-protocol-table)，以 `&const T` 接收 `x`。[比较运算查询](05-expressions-and-flow.md#op-comparison-query)在[筛选扩展候选](07-generics.md#gen-two-phase)时进行，与方法体中的比较使用同一查找作用域。`RangeFull` 直接提供 `template[T: type] public func __contains__(&const self, _: &const T) -> bool`，也接受不可拷贝和 `IsNonMovable` 的值。

下例中 `Stamp` 的主定义只提供 `<=`。假设没有其他可用扩展。

```ink
struct Stamp {
    public const tick: i32;
    public func __le__(&const self, rhs: &const Self) -> bool {
        return self.tick <= rhs.tick;
    }
}

func within(a: Stamp, b: Stamp, x: Stamp) -> bool {
    const r = a..b;        // 可以构造 Range[Stamp]
    // _ = x in r;         // 编译错误，hasLt(Stamp) 为 false，没有匹配的包含方法
    return x in a..=b;     // hasLe(Stamp) 为 true
}
```

**按值迭代**

`std.core` 仅为有下界的三种范围（`a..b`、`a..=b`、`a..`）提供 `__iter__`，端点类型 `T` 须为内置整数或 `char`。内置容器的迭代扩展见 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in)。

- 倒置范围（`a > b`）执行 0 轮。
- `RangeInclusive[T]` 在 `b == T.MAX`、`RangeFrom[T]` 在产出 `T.MAX`（`char` 为 `U+10FFFF`）后安全结束，不回绕。
- `char` 步进自动跳过 UTF-16 代理区 `U+D800..=U+DFFF`。

### type-alias-using

**透明类型别名 `using`** `[DONE]`

- **完全透明别名**：`using Alias = Expr;`（含泛型别名，右侧须在编译期求值为 `type`，允许为 `void`）不创建新名义类型，对重载、类型相等、`is`、显式转换、`typeInfo` 与 `extend` 目标解析完全透明。
- **构造与扩展穿透**。`Alias(...)` 和 `Alias.Variant` 按展开后的类型适用[构造规则](04-calls-and-lifecycle.md#init-syntax-scope)，泛型实参推导见 [`gen-deduction`](07-generics.md#gen-deduction)。用作 `extend Alias` 目标时须满足 [`extend-template-params`](06-oop-and-interfaces.md#extend-template-params)。
- **环检测**：直接或间接 `using` 循环（含无限展开泛型别名）在编译期报错。

### type-stdlib-bridge

**标准库动态集合与结构化字面量构造协议** `[DONE]`

标准库的 `Map`、`List`、`Set` 和自定义集合均通过构建器协议接收字面量。未加载上层标准库时，仅在无期望类型的字典字面量需要默认绑定 `Map` 时报错，自定义集合协议不受影响。默认类型、空字面量和协议签名见 [`op-collection-literal`](05-expressions-and-flow.md#op-collection-literal)，`Map` 的模块路径见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)。

### type-enum-discriminant

**纯标量枚举判别值、自动递增与唯一性** `[DONE]`

Ink 的 `enum` 仅支持**纯标量整数判别值变体**（物理布局与 `#[tag(IntType)]` 见 [`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag)）：

- **判别值表达式与类型校验**：
  - `= Expr` 须为编译期整型常量表达式（支持未定型 `comptime_int` 或与目标判别类型精确一致的具体整型；不同具体整型按 [`conv-numeric-explicit`](#conv-numeric-explicit) 报错），允许前向引用同 `enum` 内其他变体（写作 `Self.Variant` 或 `EnumName.Variant`，其静态类型为 `Self`，参与整型运算须显式 `cast[TagInt](Self.Variant)`；环依赖报错）；
  - 判别值优先按 `#[tag(IntType)]` 指定的整数类型定型。未指定时，带 `#[repr("C")]` 的枚举使用与目标 C `int` 同宽的有符号定宽整数类型，其余枚举使用 `i64`。定型类型决定表达式检查和递增范围，也用于[整数转换](#conv-cast)与[判别值反射](10-reflection.md#reflect-enum)。实际存储类型见 [`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag)。
- **自动赋值与递增**。变体按[展开后的声明顺序](08-comptime-and-metaprog.md#meta-expand-order)排列。省略 `= Expr` 时，首个变体取 `0`，后续变体取前一变体的值加 `1`。溢出目标判别类型最大值时报编译错误。
- **唯一性**：同一 `enum` 内所有变体判别值须两两互异；别名常量使用 `static comptime const Alias: E = E.Variant;` 表达。
- 空枚举 `enum Empty {}` 合法但不可构造。运行期标量枚举满足 [`isUnmanaged`](03-memory-and-ownership.md#mem-unmanaged-def)。枚举用作值泛型参数见 [`gen-packs-and-value-params`](07-generics.md#gen-packs-and-value-params)。有效位型、判等与整数转换分别见 [`layout-ffi-validity`](09-layout-and-ffi.md#layout-ffi-validity)、[`op-builtin-eq-string`](05-expressions-and-flow.md#op-builtin-eq-string) 和 [`conv-cast`](#conv-cast)。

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

**字面量默认类型与定型时机** `[DONE]`

Ink 只在当前表达式中双向推导，不跨语句回溯。未定型数字在纯数字运算中保持未定型，离开该范围时按 [`conv-implicit-literal`](#conv-implicit-literal) 检查期望类型。没有期望类型时应用下表。

| 字面量或表达式 | 默认类型 |
| --- | --- |
| 未定型整数 | `i64`。超出范围须提供具体期望整型或用 `cast[T]` 定型 |
| 未定型浮点数 | `f64` |
| 字符、字符串、布尔值 | 分别为 `char`、`string`、`bool` |
| `null` | 无默认类型，`const x = null;`、`identity(null)`、`null == null` 均报错 |

常见定型位置包括以下几类。

- 省略类型标注的局部绑定（含 `comptime` 和经典 `for` 初始化）、无上下文的闭包形参默认值和返回值推导。
- 独立表达式语句、无外层期望的范围、集合、元组、`IfExpr` 和 `orelse`。
- 裸模板形参 `T` 的实参，如 `identity(1 + 2)` 推导 `T = i64`，以及立即调用闭包的实参、[`ffi-c-variadic`](09-layout-and-ffi.md#ffi-c-variadic) 的变参和 [`ct-typeof`](08-comptime-and-metaprog.md#ct-typeof) 的操作数。

### conv-numeric-explicit

**严格禁止隐式数值转换** `[DONE]`

具体数值类型之间、枚举和整数之间须显式转换，见 [`conv-cast`](#conv-cast)。[`ffi-c-variadic`](09-layout-and-ffi.md#ffi-c-variadic) 的默认参数提升只适用于 C 变参位置。

### conv-implicit

**隐式转换严格白名单** `[DONE]`

隐式转换只用于按值传参、按值返回、初始化、赋值、[`op-builtin-eq-string`](05-expressions-and-flow.md#op-builtin-eq-string) 规定的内置比较和 [`call-param-const-ref`](04-calls-and-lifecycle.md#call-param-const-ref) 的只读绑定。可写引用仅允许 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref) 的多态绑定例外。允许的五类转换及组合如下。

#### conv-implicit-literal

**未定型数字表达式求值、推导顺序与定型**

- **未定型类型域与严格同类约束**：
  - 未定型整数表达式（编译器内部不可拼写类型 `comptime_int`，以精确 256 位有符号整数语义 `[-2^255, 2^255 - 1]` 求值）**仅**按期望内置**整型**（`i8`–`i64`、`u8`–`u64`、`isize`、`usize`）定型，**不**隐式定型为浮点型（如 `const f: f64 = 1;` 非法，须写 `1.0`）；定型落地时在编译期校验最终精确值落在目标整型闭区间 `[T.MIN, T.MAX]` 内，超界报编译错误。
  - 未定型浮点数 `comptime_float` 只能定型为 `f32` 或 `f64`。以下舍入均采用 [`arith-float`](#arith-float) 的向最近偶数舍入模式。
    - 单个字面量（可带括号和一元正负号）定型时从十进制直接舍入到目标精度，转为 `f32` 时不经过 `f64`。
    - 纯未定型浮点复合运算使用 IEEE 754 binary64 精度。各字面量先舍入到该精度，再按表达式分组逐步运算，每步结果均舍入到该精度。复合结果定型为 `f32` 时再舍入一次。禁止取余和位运算。
    - 字面量、每步运算和最终定型均以相应精度的舍入结果判定溢出。例如 `3.4028235e38` 定型为 `f32` 得到最大有限值。产生无穷或 `NaN` 时报编译错误，例如 `1.0 / 0.0`、`0.0 / 0.0`。下溢按 IEEE 754 舍入，可得到次正规数或带符号的零。
- **求值与推导顺序（纯未定型算术闭合，优先于默认定型与外层目标下推）**：
  1. **纯未定型表达式先求值，再定型**。若全部操作数都是同类未定型数字（含内嵌 `comptime(untypedExpr)`），先按[主文法](../Ink-grammar-Rules.bnf)的 `UnaryExpr`、`MulExpr` 至 `BitOrExpr` 分组，在 `comptime_int` 或 `comptime_float` 域内求值。求值精度不决定表达式的类型。结果保持未定型，直到外层定型边界才校验目标类型的范围。不提前采用默认类型 `i64` / `f64`，也不把外层期望类型下推到中间运算。
     - 此规则适用于括号分组、一元 `+` 和 `-`、二元 `+`、`-`、`*`、`/`。整数还支持一元 `~` 以及二元 `%`、`&`、`|`、`^`、`<<`、`>>`。
     - 纯 `comptime_int` 除法 `/` 与取余 `%` 遵循 [`arith-int-div-rem`](#arith-int-div-rem) 的向零截断与被除数同号余数规则；按位运算 `~`、`&`、`|`、`^` 与算术右移 `>>` 按 256 位二进制补码语义定义（`~v == -(v + 1)`，如 `~0 == -1` 定型为有符号整型合法、定型为无符号整型报范围错误，无符号全 1 写作 `~cast[u8](0)` 或 `0xFF`；右移 `k >= 256` 对非负数产出 `0`、对负数产出 `-1`；左移 `0 << k == 0` 对任意 `k >= 0` 合法）；
     - 纯 `comptime_int` 表达式中发生除零（`1 / 0`、`1 % 0`）、负移位量（`1 << -1`、`1 >> -1`）或字面量/任意中间运算超出 256 位有符号整数上限（`[-2^255, 2^255 - 1]`）时，直接报编译错误；`comptime_int` 与 `comptime_float` 禁止直接混合运算或比较（如 `1 + 2.0`、`1 == 1.0` 直接报类型错误）；
     - 由此，`const b: i32 = 1 + 2;`、`const a: i8 = -128;`、`const y: i8 = 128 - 1;`、`const mask: u8 = (1 << 8) - 1;` 均在 `comptime_int` 域求得精确值后合法定型；而 `const x: i8 = 127 + 1;` 在定型至 `i8` 时报编译期范围溢出错误。
  2. **纯未定型比较**。`==`、`!=`、`<`、`<=`、`>`、`>=` 均返回 `bool`。两侧均为 `comptime_int` 时按精确整数值比较，不先定型为 `i64`。两侧均为 `comptime_float` 时，单个字面量先舍入到 binary64，复合表达式直接使用上述求值结果，再按 [`arith-float`](#arith-float) 比较。
  3. **与具体类型混合的二元运算**：
     - 普通算术、按位与比较运算（`+`、`-`、`*`、`/`、`%`、`&`、`|`、`^`、`==`、`!=`、`<`、`<=`、`>`、`>=`）：若一侧为具体数值类型 `T` 而另一侧为同类未定型表达式，先按上述规则将未定型侧定型为 `T` 并校验范围，再按 `T` 的规则运算。算术和按位运算返回 `T`，比较返回 `bool`。异类混用报错。
     - 移位运算（`<<`、`>>`、`<<=`、`>>=`）：
       - 左侧为具体整型 `T`、右侧为 `comptime_int`：右侧统一按 `i64` 定型校验范围（超出 `i64` 范围报编译错误），随后按 [`arith-int-shift`](#arith-int-shift) 规则掩码移位（对 `< 0` 或 `>= N` 的常量移位量可发出静态告警）；
       - 左侧为 `comptime_int`、右侧为具体整型 `S`：左侧不采纳 `S`，若外层存在具体期望整型 `E` 则下推 `E` 给左侧定型校验，否则左侧默认定型为 `i64`。
- **局部双向期望类型下推与阻断边界**：
  - **向下透传期望类型 `E` 的构造**：
    1. 括号分组 `(expr)`、`ComptimeExpr`（`comptime(expr)`）与 `ComptimeIfExpr`；
    2. 可空期望类型 `?U` 的下推顺序见 [`conv-implicit-composition`](#conv-implicit-composition)。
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
    const maxU64: u64 = (1 << 64) - 1;             // OK: 精确 256 位中间值 2^64 - 1 合法定型为 u64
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

    // 5. 浮点比较
    _ = 1.0000000000000001 == 1.0;                 // true，两侧舍入到同一 binary64 值
    _ = 0.1 + 0.2 == 0.3;                          // false，两侧为相邻的 binary64 值
    _ = (1e16 + 1.0) - 1e16 == 0.0;                // true，加法结果先舍入回 1e16
    // _ = 1e308 * 2.0 > 0.0;                      // 编译错误，比较前的乘法已产生无穷
    const one: f32 = 1.0;
    _ = one == 1.0000000596046448;                 // false，直接舍入到 1.0 的下一个更大的 f32 值
    _ = one == (1.0000000596046448 + 0.0);         // true，binary64 结果恰在两个 f32 的中点

    _ = (a, b, c, d, mask, maxU64, wrapped, bit, defaultShift, s1, s2, rDefault, okBranch);
}
```

#### conv-implicit-nullable

**可空包装与 `null` 转换**

目标 `?T` 必须满足 [`type-builtin-compound`](#type-builtin-compound) 的内层类型约束。

- `T → ?T` 将一个 `T` 值包装为非空的可空值。与其他转换的组合次数见 [`conv-implicit-composition`](#conv-implicit-composition)。
- `null` 字面量直接一步转为任意合法的 `?T`，表示最外层为空。例如目标为 `??i32` 时，`null` 与把值为 `null` 的 `?i32` 再包装一层不同。

#### conv-implicit-polymorphic

**类与接口的向上转型**

以下各对来源 `S` 和目标 `T` 均允许指针和引用向上转型。

- 派生类 `Derived` 到其直接或间接基类 `Base`。
- 在主定义实现接口的 `struct`、`class`、`enum` 或 `union` 到该接口。
- 子接口到父接口。

**指针**。`*S` 可转为 `*T` 或 `*const T`，`*const S` 只可转为 `*const T`。单层可空指针保留可空性并遵循相同规则。转换不重新分配对象。接口指针的空值转换与有效表解析见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)。

**引用**。`MutablePlace` 可绑定 `&T`，可变、只读地点和临时右值均可绑定 `&const T`，包括通过源引用或解引用取得的地点。绑定不拷贝对象，临时对象按实际类型析构。寿命见 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)，基类写入与步进限制见 [`mem-raii-assign`](03-memory-and-ownership.md#mem-raii-assign) 和 [`type-builtin-compound`](#type-builtin-compound)。

**按值**。按值上转仅适用于派生类到基类的转换。`Derived → Base` 选取源对象中的 `Base` 子对象。初始化独立的 `Base` 值时按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 处理。向已有对象赋值时按 [`mem-raii-assign`](03-memory-and-ownership.md#mem-raii-assign) 选择写入方式。

#### conv-implicit-view-ptr

**数组、切片、引用与指针的只读性转换**（元素类型 `T` 严格不变；指针与引用的 `class` 与 `interface` 向上转型见 [`conv-implicit-polymorphic`](#conv-implicit-polymorphic)）

`array[T, N]` 隐式转换为切片或使用[范围下标](05-expressions-and-flow.md#op-indexing-slicing)时均须满足 [`layout-packed`](09-layout-and-ffi.md#layout-packed) 的对齐要求。按数组的[地点分类](03-memory-and-ownership.md#place-category)确定切片类型。

| 来源 | 范围下标结果 | 允许隐式转换到 |
| --- | --- | --- |
| `MutablePlace` | `mut_slice[T]` | `mut_slice[T]` 或 `slice[T]` |
| `ConstPlace`（含只读静态存储中的 `comptime const` 数组）、`Rvalue`（如 `[1, 2, 3]`） | `slice[T]` | 仅 `slice[T]` |

底层数组寿命与局部切片初始化检查见 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)，悬垂访问见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)，切片物化见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。

- **单向只读退化**：`mut_slice[T]` → `slice[T]`、`*T` → `*const T`、`?*T` → `?*const T`、`*Interface` → `*const Interface`、`?*Interface` → `?*const Interface`、`&T` → `&const T`、`&Interface` → `&const Interface`（反向严格禁止；`slice[Derived]` / `mut_slice[Derived]` 禁止隐式转为 `slice[Base]` / `mut_slice[Base]`，避免数组步幅错位）。

#### conv-implicit-callable

**函数名、闭包与函数指针的转换**

由函数名（自由函数、静态方法或局部函数）或匿名闭包形成 `FuncType` 时，转换和推导均要求调用目标具有[运行期入口](08-comptime-and-metaprog.md#ct-only-types)，即使在编译期求值中也如此。[只能直接调用的转发函数](04-calls-and-lifecycle.md#call-param-forward)也不能取作函数值。

有期望 `FuncType` 时，形参数量、类型（含引用修饰）、C 变参标记和返回类型须一致。忽略形参名、默认实参及 `#[noreturn]`。捕获列表展开后没有任何槽位才算无捕获，引用捕获也占槽位。

| 目标类型 | 允许的转换来源 |
| --- | --- |
| `func_ptr(P...) -> R` | Ink ABI 的函数名或无捕获匿名闭包 |
| `func(P...) -> R` | Ink ABI 的函数名、可移动匿名闭包或同签名的 `func_ptr(P...) -> R` |
| 非 Ink ABI 的 `#[abi(...)] func(P...) -> R` | 同 ABI 的函数名，以及未标注 ABI 或标注同 ABI 的无捕获匿名闭包 |

每项转换在 [`conv-implicit-composition`](#conv-implicit-composition) 的阶段 1 计一步。由 `func_ptr` 构造 Ink `func` 时保留调用目标，环境为空，源指针仍可使用。反向转换即使在环境已知为空时也不成立。不同 ABI 的函数值或函数指针不能隐式互转，可用闭包显式包装。运行期所有权见 [`closure-fn-value`](04-calls-and-lifecycle.md#closure-fn-value)。

无期望类型时，函数名须能独立确定签名。Ink 函数名推导为 `func`，外部 ABI 函数名保留其 ABI。匿名闭包保留[自身类型](04-calls-and-lifecycle.md#closure-type-anon)，此时无需运行期入口。

函数名取值时，结合 [`gen-deduction`](07-generics.md#gen-deduction) 的推导与 `where` 检查筛选符合上述条件的候选。没有候选时无法形成函数值，多个候选时报歧义错误。禁止对函数名直接取址。

```ink
func tick() -> void {}

func saveCallback() -> void {
    var p: func_ptr() -> void = tick;
    const copy = p;
    var f: func() -> void = p;
    const slot: *func() -> void = &f;
    const entrySlot: *func_ptr() -> void = &p;
    copy();
    (*slot)();
    (*entrySlot)();

    const offset: i32 = 1;
    const next: func_ptr(i32) -> i32 = lambda(x) => x + 1;
    // const bad: func_ptr(i32) -> i32 = lambda[offset](x) => x + offset; // 捕获了 offset
    // const lost: func_ptr() -> void = f;                                // 不能从 func 提取入口
    // const addr = &tick;                                                 // tick 是函数名
    _ = next(2);
}
```

下例对比函数名取值、[直接调用](08-comptime-and-metaprog.md#ct-eval-forms)和 [`typeof`](08-comptime-and-metaprog.md#ct-typeof) 的静态检查。

```ink
struct Meta {
    const t: type;
    static func one() -> i32 { return 1; }
}

func readOne() -> i32 {
    // const p: func_ptr() -> i32 = Meta.one; // 编译错误，静态方法没有运行期入口
    // const f = Meta.one;                    // 编译错误，无法推导为函数值
    // var a: (typeof(Meta.one));             // 编译错误，函数名没有可推导的值类型
    // var b: (typeof(Meta.one())) = 0;       // 编译错误，运行期位置不能直接调用
    const n: (typeof(comptime(Meta.one()))) = comptime(Meta.one());
    return n;                               // typeof 得到 i32，仅初始化器执行 one
}

comptime {
    const f = comptime lambda() -> i32 { return 1; };
    _ = f();                                // 保留匿名闭包类型
    // const g: func() -> i32 = f;          // 编译错误，闭包没有运行期入口
}
```

#### conv-implicit-composition

**两段式隐式转换组合规则与边界**

上述 5 类隐式转换按固定两段式顺序组合，一次隐式转换序列**至多执行 2 步**（阶段 1 至多 1 步 + 阶段 2 至多 1 步）：

- **阶段 1（核心转换，0 或 1 步）**：恒等（0 步），或从以上 4 类核心转换中应用**至多 1 步**（[`conv-implicit-literal`](#conv-implicit-literal)、[`conv-implicit-polymorphic`](#conv-implicit-polymorphic)、[`conv-implicit-view-ptr`](#conv-implicit-view-ptr) 或 [`conv-implicit-callable`](#conv-implicit-callable)，彼此不再继续串接；多态向上转型伴随的只读退化与多级继承向上转型均计为单步）。
- **阶段 2（单层可空包装，0 或 1 步）**。保持阶段 1 的结果，或对其类型 `U` 应用一次 [`conv-implicit-nullable`](#conv-implicit-nullable) 的 `U → ?U`。
- **双向期望类型下推顺序**。期望类型为[合法的可空类型](#type-builtin-compound) `?U` 时，若源表达式为分组 `(expr)` 或 `comptime(expr)`，先将完整的 `?U` [透传](#conv-implicit-literal)给 `expr`。连续嵌套时逐层透传，直到遇到其他形式的表达式，再按以下顺序判断。透传不计转换步数，也不重启转换序列。[地点分类](03-memory-and-ownership.md#place-category)和 [`comptime` 求值规则](08-comptime-and-metaprog.md#ct-eval-forms)不变。
  1. 对 `null` 字面量使用 [`conv-implicit-nullable`](#conv-implicit-nullable) 的直接转换。静态类型已与 `?U` 精确匹配时无需转换。
  2. 对 `IfExpr`、`ComptimeIfExpr`、`orelse` 和 `CollectionLiteral`，将完整的 `?U` 交由该构造自身的规则处理。
  3. 若 `?U` 为单层可空原生指针（`?*...`）且源表达式自身静态类型已为单层可空原生指针 `?*S`，当 `?*S → ?U` 满足阶段 1 单层可空指针协变（[`conv-implicit-polymorphic`](#conv-implicit-polymorphic) 或 [`conv-implicit-view-ptr`](#conv-implicit-view-ptr)）时，直接按“1 步阶段 1 + 0 步阶段 2”完成（不剥离外层 `?`）；
  4. 其余情形剥离最外层 1 层 `?`（不递归剥离第二层），将 `U` 作为阶段 1 期望类型下推给源表达式，阶段 1 成功后在阶段 2 包装为 `?U`。
- **明确禁止的组合与前置约束继承**：
  1. **多层可空目标**。禁止 `T → ?T → ??T`、`1 → i32 → ?i32 → ??i32` 或 `new Derived() → *Base → ?*Base → ??*Base`（仅当源表达式静态类型本身已为 `?S` 时，允许经阶段 1 保持 `?S` 或单层可空指针协变为 `?T` 后，再执行 1 次阶段 2 单层包装为 `??T`）；
  2. **禁止多层可空与非指针可空容器内部协变**：除阶段 1 明确放行的单层可空原生指针转换外，不允许穿透外层 `?` 对内层执行隐式转换——多层可空指针 `??*Derived → ??*Base`、`??*T → ??*const T` 以及非指针可空复合类型 `?Derived → ?Base`、`?mut_slice[T] → ?slice[T]`、`?array[T, N] → ?slice[T]` 与 `?lambda → ?func(...)` 均**非法**（须显式通过 `if`、`?.` 或解包重建表达）；
  3. **约束继承**。阶段 2 不放宽阶段 1 的地点、只读性、对齐与寿命约束。
  4. **重载匹配等级**：单步与两段式组合转换在函数重载决议中的优先级由 [`call-overload-ranking`](04-calls-and-lifecycle.md#call-overload-ranking) 规定。

设 `c: bool`，且已有局部绑定 `const inner: ?i32 = null;`。下表以 `??i32` 为期望类型。

| 源表达式 | 结果 |
| --- | --- |
| `null`、`(null)`、`comptime(null)`、`(comptime((null)))` | 外层为空 |
| `(inner)` | 外层非空，内层为空 |
| `(if (c) inner else null)` | `c` 为真时外层非空、内层为空，为假时外层为空 |
| `(1)`、`comptime(1)` | 编译错误，需要两次可空包装 |

下例假设 `Derived` 继承 `Base`，`Derived` 可无参构造，`Base` 可公开拷贝。

```ink
func takeOptSlice(s: ?slice[i32]) -> void {}

func compositionDemo(optDerived: ?*Derived, optMutPtr: ?*i32, optMutSlice: ?mut_slice[i32], nestedDerived: ??*Derived) -> void {
    const a: ?i32 = 1;                       // OK: comptime_int -> i32 -> ?i32（两段式）
    const b: ?*Base = new Derived();         // OK: *Derived -> *Base -> ?*Base（两段式）
    defer delete b;
    const value: ?Base = Derived();         // OK: Derived -> Base -> ?Base，包装独立的基类值

    var x: i32 = 0;
    const p: ?*const i32 = &x;               // OK: *i32 -> *const i32 -> ?*const i32（两段式）
    const f: ?func(i32) -> i32 = lambda(v) => v + 1; // OK: 双向推导出 v: i32，擦除后包装为 ?func(...)

    const upBase: ?*Base = optDerived;       // OK: ?*Derived -> ?*Base（阶段 1 单层可空指针多态协变）
    const roPtr: ?*const i32 = optMutPtr;    // OK: ?*i32 -> ?*const i32（阶段 1 单层可空指针只读退化）

    var arr: array[i32, 3] = [1, 2, 3];
    const s1: ?slice[i32] = arr;             // OK: MutablePlace array -> slice -> ?slice
    takeOptSlice([1, 2, 3]);                 // OK: 临时数组 -> slice -> ?slice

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

**显式转换原语** `[DONE]`

Ink 不设中缀 `CastExpr`（关键字 `as` 仅用于模块导入别名），所有显式值转换统一通过 6 个**编译器特殊原语（Special Form）**表达（复用 `PostfixExpr` 泛型实参语法；符号归属与消歧见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)）：

- **通用 Special Form 约束**：
  - 6 个值转换原语（`cast`、`dynCast`、`checkCast`、`constCast`、`ptrCast`、`bitCast`）**仅限直接调用形态 `<name>[TargetType](expr)`**（严格 1 个编译期 `type` 位置实参与 1 个位置值实参，禁止命名实参、参数包展开、作为独立函数值传递或取地址）；其表达式结果地点分类恒为 **`Rvalue`**（[`place-category`](03-memory-and-ownership.md#place-category)）；
  - 除下列各原语明确放行的规则外，其余转换组合一律报编译错误。

#### conv-cast

**静态显式转换 `cast[TargetType](expr)`**

目标不能是 `void`、引用、裸接口或不透明类型。先应用下列内建规则，只有不匹配时才查找 [`op-cast-protocol`](05-expressions-and-flow.md#op-cast-protocol) 规定的 `__cast__` 与 `__cast_from__`。用户协议不能覆写内建规则。
- **未定型数字表达式的 `cast` 规则**：
  - **同类定型（含单层可空）**：若 `expr` 为纯未定型整数 `comptime_int` 且 `TargetType` 为内置整型（或 `?Int`），或 `expr` 为纯未定型浮点 `comptime_float` 且 `TargetType` 为内置浮点（或 `?Float`），则下推 `TargetType` 并按 [`conv-implicit-literal`](#conv-implicit-literal) 执行编译期范围校验（如 `cast[i8](127 + 1)`、`cast[u8](300)` 直接报范围溢出错误；如需截断，先定型为具体整型再转换，如 `cast[i8](cast[i64](127) + 1)`）；
  - **跨类标量转换**：若 `expr` 为 `comptime_int` 而 `TargetType` 为浮点（如 `cast[f64](1)`），或 `expr` 为 `comptime_float` 而 `TargetType` 为整型（如 `cast[i32](3.7)`），先按默认类型（`i64` / `f64`，校验范围）定型，再执行下述显式标量转换；
  - **目标为用户复合类型**：若 `expr` 为纯未定型数字表达式且 `TargetType` 为用户复合类型（如 `cast[Fixed32](1)`、`cast[Fixed32](3.5)`），不提前默认定型为 `i64`/`f64`，直接对目标侧的 `TargetType.__cast_from__(expr)` 进行常规重载决议与字面量定型校验（若存在多个可匹配的同级数值重载，按 [`call-overload-ranking`](04-calls-and-lifecycle.md#call-overload-ranking) 报重载歧义）。
- **整型 ↔ 整型**（`i8`–`i64` / `u8`–`u64` / `isize` / `usize`）：
  - 宽 → 窄保留低位截断；窄 → 宽按**源类型**符号性做符号扩展或零扩展；同宽有/无符号按补码位模式重解释；运行期与 `comptime` 行为一致，零陷阱。
- **浮点 ↔ 整型与浮点 ↔ 浮点**（`f32` / `f64`）：
  - **浮点 → 整型**：运行期与 `comptime` 统一采用**饱和向零截断**（`NaN -> 0`，`>= T.MAX` / `+Inf -> T.MAX`，`<= T.MIN` / `-Inf -> T.MIN`，范围内向零截断），无 UB、零陷阱；
  - **整型 → 浮点**与 **`f64 → f32`**：IEEE 754 向最近偶数舍入；**`f32 → f64`**：无损精确提升。
- **`bool` ↔ 整型**：仅允许 `cast[Int](boolVal)`（`false -> 0`、`true -> 1`），禁止 `cast[bool](intVal)`。
- **`char` ↔ 整型**。允许 `cast[Int](charVal)`（无符号 32 位码点截断或扩展）与 `cast[char](u8Val)`。禁止其他整型直接 `cast[char]`。从 `u32` 构造字符见 [`char.fromU32`](#type-builtin-scalar)。
- **纯标量 `enum` 与整型**。`cast[Int](e)` 将枚举的[定型判别值](#type-enum-discriminant)按上述整型转换规则转为 `Int`。从存储中读取时，先按[存储类型](09-layout-and-ffi.md#layout-enum-tag)解释位型，恢复判别值，再以定型类型为源执行转换。编译期已知判别值时无需先求布局。整数到枚举没有内建转换。对整数 `n`，`cast[EnumType](n)` 按下文的用户协议查找目标侧 `EnumType.__cast_from__(n)`。
- **隐式白名单显式化与同类型恒等**：除引用类型与 `void` 外，任意满足 [`conv-implicit`](#conv-implicit) 白名单（含两段式组合）及同类型恒等 `cast[T](T)` 均可写作 `cast[TargetType](expr)`（显式标量转换如具体 `i64 -> i32` 或用户 `__cast__` / `__cast_from__` 转换均**不**自动与 `T -> ?T` 合并于单次 `cast[?Target](expr)`）。
- **用户协议**。转换不自动解引用原生指针或实现了 `__deref__` 的类型。要转换所指对象，显式写 `cast[TargetType](*ptr)`。剥离引用和别名后，按模块可见性在用户复合类型两侧分别查找候选。
  1. 源侧查找泛型实例方法 `expr.__cast__[TargetType]()`。未定型数字没有源侧方法。派生类可以独立声明 `__cast__`。主候选从派生类到基类逐层筛选，首个有可行候选的层级胜出。转入扩展查找的条件见 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable)。
  2. 用 `[TargetType]` 实例化源侧方法，检查接收者地点。`where` 求值、候选淘汰与硬错误见 [`gen-two-phase`](07-generics.md#gen-two-phase)。
  3. 目标侧匹配静态方法 `TargetType.__cast_from__(expr)`，仅查目标自身定义和可见扩展，不继承基类同名方法。重载决议见 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable) 至 [`call-overload-tiebreak`](04-calls-and-lifecycle.md#call-overload-tiebreak)。
  4. 两侧按[转换协议签名](05-expressions-and-flow.md#op-cast-protocol)检查返回类型，代入后须与目标类型完全一致。模板内扩展的可见性见 [`extend-methods`](06-oop-and-interfaces.md#extend-methods)。
  5. 只有一侧有唯一最佳候选时调用该方法。两侧都可行时报歧义，调用方可显式指定其中一个方法。两侧都不可行时报非法转换。
- 协议不参与隐式转换或实参转换分级，也不会自动串联。结果是右值，可直接就地构造不可移动目标。普通纯实现可在运行期和编译期调用，标注 `comptime` 的实现仅限编译期。
- 不允许用 `cast` 做动态向下或跨接口转型、可空解包、去只读、指针重解释或整数与指针互转。对应操作分别见 [`conv-dyncast`](#conv-dyncast)、[`conv-checkcast`](#conv-checkcast)、[`conv-constcast`](#conv-constcast)、[`conv-ptrcast`](#conv-ptrcast) 与 [`type-builtin-compound`](#type-builtin-compound)。

#### conv-dyncast

**`dynCast[TargetType](expr) -> ?TargetType`（动态指针转型）**

`dynCast` 支持类指针向下转型和跨接口转型，运行期和编译期均可执行。操作不分配堆内存、不转移所有权、不释放对象。源指针为空时直接返回 `null`，不读取对象。动态匹配失败也返回 `null`，不触发陷阱。成功时返回非空的 `?TargetType`，保留原数据地址。

**指针与静态可达性**。目标 `TargetType` 必须为非空原生指针（含接口指针）。来源为具体或多态指针，可带一层可空。可变指针可转为可变或只读指针，只读指针只能转为只读指针。禁止裸 `null`。

静态可证明必不成立时报编译错误，例如从 `#[final]` 类转为无关类或未实现的接口。静态必成立时放行，非泛型代码中可告警。若 `Animal` 未标注 `#[final]` 且未实现 `IDrawable`，其派生类仍可能实现该接口。此时 `*Animal` 与 `*IDrawable` 之间的两个转型方向均静态可达。

**非空对象的动态匹配**。对接口视图，先按 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism) 取得当前有效接口表。直接通过类指针或引用访问对象时，取当前 `vptr` 指向的类虚表。两者均由[表头](09-layout-and-ffi.md#layout-pointer-abi)的 `type_desc_ptr` 确定当前实现类型。直接指向非类具体类型的指针以其静态指向类型为准。构造与析构期间的动态类型分别见 [`init-complete`](04-calls-and-lifecycle.md#init-complete) 和 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)。

下表按目标类型 `U` 判定。指针转型或测试取 `*U` 或 `*const U` 的指向类型，直接[测试对象](05-expressions-and-flow.md#op-type-test-is)时取右侧的对象类型。匹配使用 [`layout-type-desc`](09-layout-and-ffi.md#layout-type-desc) 的基类链和接口索引，类型身份按 [`ffi-type-key`](09-layout-and-ffi.md#ffi-type-key) 精确比较，不要求 `#[reflect]`。

| 目标 | 匹配条件 |
| --- | --- |
| 类 | 当前实现类型须为类。从该类自身开始，沿 `base` 逐级查找，任一级与目标相同即成功 |
| 接口 `J` | 在当前实现类型的接口索引中找到 `J`。转型时取该项的接口表建立目标视图，父接口上转按 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism) 处理 |
| 其他具体类型 | 当前实现类型与目标相同 |

例如，以下类型均未标注 `#[reflect]`。

```ink
interface I {}
interface J {}
class Base : I {}
class Mid : Base {}
class Derived : Mid, J {}
struct Record : I {}
```

设 `p: *Base` 与 `q: *I` 指向同一个构造完成的 `Derived`，`r: *I` 指向一个 `Record`。`p is *Mid` 为 `true`，`dynCast[*Base](q)` 与 `dynCast[*J](q)` 均成功。`dynCast[*Base](r)` 返回 `null`，`dynCast[*Record](r)` 成功。

#### conv-checkcast

**`checkCast[TargetType](expr) -> TargetType`**

`TargetType` 不得为 `void`，实参不得为未定型的 `null`。按实参的静态类型和目标类型依次匹配，只执行首个匹配项。

1. **同类型恒等**。源与目标同型时按值返回整个值，保留所有可空层，不做判空检查。仍须满足[拷贝](03-memory-and-ownership.md#mem-struct-copy)或[移动](03-memory-and-ownership.md#mem-raii-move)规则。非泛型处可提示转换冗余。
2. **单层可空解包**。源类型恰为 `?TargetType` 时只检查最外层。该层为空则检查失败，非空则按 [`mem-nullable-extract`](03-memory-and-ownership.md#mem-nullable-extract) 取出目标值。
3. **多态指针向下或跨接口转型**。指针类型、只读性、静态可达性和动态匹配按 [`conv-dyncast`](#conv-dyncast) 判定。源指针为空或动态匹配失败时检查失败，成功时返回转型后的非空指针。

解包或指针转型的检查失败时，运行期触发确定性陷阱，显式 `comptime` 求值报编译错误。普通运行期表达式的常量折叠须保留陷阱。

例如 `x: ?i32` 为空时，`checkCast[?i32](x)` 返回 `null`。对 `y: ??i32`，`checkCast[?i32](y)` 在外层非空、内层为空时返回 `null`，外层为空时检查失败。`checkCast[i32](y)` 需要连续解包两层，报编译错误。

#### conv-constcast

**`constCast[TargetType](expr) -> TargetType`（原生指针显式去 / 加只读）**

`constCast` 仅改变原生指针只读限定（`comptime` 禁用见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)）。

- 仅允许非空或单层可空的原生指针（含接口指针）。保持指向类型与可空性，仅添加、移除或保留顶层只读限定。同类型恒等在非泛型处可提示冗余。经去只读指针写入只读存储或非 `#[mutable]` 的 `const` 对象属 UB，见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)。

#### conv-ptrcast

**`ptrCast[TargetType](expr) -> TargetType`（单槽原生指针与 FFI 裸函数指针重解释）**

`ptrCast` 不得移除只读限定，不得在指针与整数之间转换（`comptime` 禁用见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)）。

- **允许形态**（保持 0 层或 1 层可空性一致，仅限单槽指针，禁止双槽 `*Interface`）：
  1. **单槽数据指针重解释**：`*T → *U`、`*const T → *const U`、`*T → *const U`（及单层可空形态）；禁止 `*const T → *U`；
  2. **非 Ink `#[abi(...)]` 裸函数指针重解释**。允许非 Ink 单槽裸函数指针互转。当目标满足函数指针与数据指针等宽时，允许 `*u8` / `*const u8` 转为非 Ink 裸函数指针，反向仅允许转为只读 `*const u8`。Ink ABI 的 `func_ptr` 和 `func` 均不参与。
- **禁止与位型边界**。禁止用于整数与指针互转或切片。`ptrCast` 仅校验顶层指针只读性，多级指针重解释如 `**const T -> **T` 由调用方保证只读契约。解引用时的对齐要求与读出值的有效性分别见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract) 和 [`layout-ffi-validity`](09-layout-and-ffi.md#layout-ffi-validity)。

#### conv-bitcast

**`bitCast[TargetType](expr) -> TargetType`（等宽标量位模式重解释）**

`bitCast` 在等位宽数值标量间无损重解释位模式，不触发陷阱。运行期和 `comptime` 均保留全部位，包括负零的符号位、无穷以及 `NaN` 的符号和载荷。浮点值物化到静态运行期存储时的处理见 [`arith-float`](#arith-float)。

- **允许形态（平台无关静态校验）**：
  1. **定宽数值同位宽组内互转**：8 位组 `{i8, u8}`、16 位组 `{i16, u16}`、32 位组 `{i32, u32, f32}`、64 位组 `{i64, u64, f64}` 内部任意互转；
  2. **目标指针等宽整型互转**：`isize ↔ usize`（禁止 `isize`/`usize` 与定宽 `i32`/`i64`/`f64` 直接 `bitCast`，确保跨 32/64 位目标类型检查一致）；
  3. **同类型恒等**：允许同类型 `bitCast[T](x)`（非泛型处可发冗余告警）。
- **禁止形态**。以上恒等转换也仅适用于列出的数值类型。禁止用于未定型数字表达式（须先定型为具体源类型以确定源位宽）、指针、引用、`bool`、`char`、`enum`、复合类型或不等宽类型。

下例假设 `Circle` 继承 `Shape`。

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

public struct Fixed32 {
    private var raw: i32;

    public static func __cast_from__(v: i32) -> Self {
        return Fixed32(raw = v << 16);
    }

    public static func __cast_from__(v: f64) -> Self {
        return Fixed32(raw = cast[i32](v * 65536.0));
    }

    template[Target: type]
    where (Target == f64 || Target == i32)
    public func __cast__(&const self) -> Target {
        comptime if (Target == f64) {
            return cast[f64](self.raw) / 65536.0;
        } else {
            return self.raw >> 16;
        }
    }
}

func customCastDemo() -> void {
    const a: Fixed32 = cast[Fixed32](3);                    // OK: 未定型 3 匹配 __cast_from__(v: i32)
    const b: Fixed32 = cast[Fixed32](1.5);                  // OK: 未定型 1.5 匹配 __cast_from__(v: f64)
    const f: f64 = cast[f64](b);                            // OK: 脱糖为 b.__cast__[f64]()
    const n: i32 = cast[i32](a);                            // OK: 脱糖为 a.__cast__[i32]()
    // const bad1: Fixed32 = 3;                             // Error: __cast_from__ 不参与隐式转换
    // const bad2: f64 = b;                                 // Error: __cast__ 不参与隐式转换
    // const bad3: ?Fixed32 = cast[?Fixed32](3);            // Error: 用户 cast 不自动与 T -> ?T 合并
    _ = (a, b, f, n);
}
```

---

## 4. 算术与常量折叠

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
  - `%` 为**截断取余（remainder）**。对已定型整型，当 `rhs != 0` 时，按[目标位宽回绕](#arith-int-wrapping)计算，`(lhs / rhs) * rhs + (lhs % rhs) == lhs` 恒成立。非零余数的符号与被除数 `lhs` 相同，例如 `-7 % 3 == -1`、`7 % -3 == 1`、`-7 % -3 == -1`。
  - 显式 `comptime` 求值上下文下的合法除法与取余同样遵循本条向零截断与被除数同号余数规则。
- **除零（`rhs == 0`）**：对所有有符号与无符号整型统一触发**运行期陷阱**（底层运行期错误映射见 [`arch-sema-target`](architecture.md#arch-sema-target)）。
- **有符号最小值除以 `-1`**：全位宽统一采用**回绕语义**，不触发运行期陷阱：
  - `T.MIN / -1` 结果为 `T.MIN`；
  - `T.MIN % -1` 结果为 `0`。

### arith-int-shift

**运行期移位** `[DONE]`

- 有符号整型 `>>` 为**算术右移**（补符号位）；无符号整型 `>>` 为**逻辑右移**（补 `0`）。
- `<<`、`>>`、`<<=` 和 `>>=` 的右操作数可为任意整型。设左操作数位宽为 `N`，实际移位量为 `rhs & (N - 1)`，不会因移位量越界触发陷阱。例如 32 位整数的移位量取 `rhs & 31`。涉及未定型 `comptime_int` 时见 [`conv-implicit-literal`](#conv-implicit-literal)。

### arith-comptime-vs-fold

**编译期求值与运行期常量折叠一致性** `[DONE]`

- **具体定型整型在运行期与 `comptime` 保持统一语义**：
  - 已定型整型的 `+`、`-`、`*` 与移位在运行期、常量折叠和显式 `comptime` 求值中遵循相同的回绕与移位量掩码规则。有符号整型的一元 `-`、`T.MIN / -1`、`T.MIN % -1` 同样如此。编译器可对常量溢出或越界移位发出告警，不得报错。无符号整型的一元 `-` 仍按 [`arith-int-wrapping`](#arith-int-wrapping) 禁止。
  - **整型除零（`rhs == 0`）**：在显式 `comptime` 求值上下文（含全局变量静态初始化器）直接报**编译错误**；在普通运行期表达式常量折叠中保留运行期陷阱（不得按 UB 消除，且不得误阻断静态不可达分支）。
- **纯未定型整数 `comptime_int` 与字面量定型校验**：
  - 未定型整数按 [`conv-implicit-literal`](#conv-implicit-literal) 求值，因精确算术、非法操作或定型范围引起的编译错误不适用运行期回绕规则。

### arith-float

**浮点运算与物化** `[DONE]`

- **IEEE 754 算术**：`f32` 与 `f64` 的 `+`、`-`、`*`、`/` 与一元 `+`、`-` 严格遵循 IEEE 754 binary32 / binary64 语义，默认舍入模式为向最近偶数舍入（roundTiesToEven），禁止改变求值精度的隐式 FMA 收缩；浮点除零不触发陷阱。例如 `x` 为正的有限 `f64` 时，`x / 0.0` 为 `+Inf`，`-x / 0.0` 为 `-Inf`，`cast[f64](0.0) / 0.0` 为 `NaN`。
- **禁止浮点 `%`**：`f32` 与 `f64` 不支持 `%` / `%=` 运算符；浮点取余由数学库以具名方法显式提供。
- **IEEE 754 比较与 `NaN`**：`+0.0 == -0.0` 为 `true`；任一操作数为 `NaN` 时，`==`/`<`/`<=`/`>`/`>=` 恒为 `false`，`!=` 恒为 `true`。
- 具体浮点数在编译期遵循相同算术规则，允许物化无穷和 `NaN`。写入静态存储时将所有 `NaN` 归一为静默 `NaN`，`f32` 使用 `0x7FC00000`，`f64` 使用 `0x7FF8000000000000`。对已定型浮点数除以字面量 `0.0` 可发告警。未定型浮点运算见 [`conv-implicit-literal`](#conv-implicit-literal)。
