# 03. 内存模型、可变性与借用逃逸 `[DONE]`

本册定义 Ink 的双轨内存模型（GC 托管 `class` + 轻量可拷贝值类型 `struct` + POD `union`）、`unmanaged` 四象限持有契约、表达式地点分类与可变性规则，以及借用视图 / 底层指针 / 引用捕获的寿命边界与静态逃逸拦截。

- **前置参考**：[02-types-and-conversions.md](02-types-and-conversions.md)（`slice`/`mut_slice`/`ptr`/`const_ptr`/`Weak`/`GcRoot` 与隐式转换）
- **后续关联**：[04-calls-and-lifecycle.md](04-calls-and-lifecycle.md)（传参、构造、`defer` 与闭包捕获）

---

## 1. 值类型、引用类型与 `union` 的内存模型

### mem-class-gc

**`class` 引用语义与 GC 托管边界** `[DONE]`

- `class` 采用引用语义，在堆上分配并由 **GC（垃圾回收）** 自动管理对象生命周期。
- 语言**不设用户析构函数（无 `__deinit__` 与非确定性 GC Finalizer）**；`class` 可直接按值内嵌任意非 `IsStackOnly` 的 `struct` 字段（见 [`mem-stack-only`](#mem-stack-only)）。
- 非托管资源（文件、锁、原生内存、`GcRoot[T]` 等）的确定性释放统一通过显式 `close()` / `free()` 配合 `defer` 完成（见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)）。

### mem-struct-value

**`struct` 轻量值语义与零隐藏开销** `[DONE]`

- `struct` 采用轻量值语义（栈 / 内联连续存储，无 GC 堆分配、无隐藏 vptr），支持实例/静态方法、`__init__` 构造器、运算符重载、`extend` 与 `interface` 实现。
- `struct` **不设析构函数（无 `__deinit__`）**，离开作用域无隐式析构控制流；原生资源句柄型 `struct`（如 `GcRoot[T]`）通过显式 `free()` / `close()` 配合 `defer` 管理生命周期。

### mem-struct-copy

**`struct` 无条件值拷贝语义** `[DONE]`

- 所有 `struct`（以及 `array`、`tuple`、`enum`、`union`）一律支持**隐式逐字段 / 按位值拷贝**，不设 `__copy__` 或破坏性 `move` 协议：
  - `unmanaged` `struct` 直接按位拷贝；
  - 包含 `class` / `string` / `interface` / 闭包字段的 `struct` 逐字段浅拷贝其指针或双槽胖指针表示，并由 GC 按 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi) 精确追踪其中的 GC 引用槽（`class` 与 `string` 的 `obj_ptr`、`interface` 的 `data_ptr` 与闭包的 `env_ptr`，不追踪 `vtable_ptr` 与 `fn_ptr`）。
- 避免大 `struct` 拷贝或需要原地修改时，通过 `const ref` / `ref` 形参（见 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)、[`call-param-const-ref`](04-calls-and-lifecycle.md#call-param-const-ref)）或 `ptr[T]` / `const_ptr[T]` 借用传递。

### mem-union-pod

**无标签 `union` 的底层 POD 字段准入、运行期重叠读写有效位型与 `comptime` 活跃字段契约** `[DONE]`

无标签 `union` 专用于 C FFI 互操作与底层零开销重叠内存布局（代数数据类型统一使用带载荷 `enum`），全部实例字段重叠于偏移 `0` 且无运行期判别位，遵守以下四层契约：

- **底层 POD 字段准入白名单（严格窄于 `unmanaged`）**：
  - **允许作为 `union` 实例字段（及递归成员）的类型**仅限：
    1. 全部内置定宽与指针等宽整型（`i8`–`i64`、`u8`–`u64`、`isize`、`usize`）及浮点数（`f32`、`f64`）；
    2. `bool`、`char`；
    3. 原生数据指针与非 Ink `#[abi(...)]` 单槽裸函数指针及其**单层可空形态**：`ptr[T]`、`const_ptr[T]`、`?ptr[T]`、`?const_ptr[T]`、`#[abi(...)] func(...) -> R`、`?#[abi(...)] func(...) -> R`（按 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi) 均采用单槽零值空指针表示）；
    4. 元素类型递归满足本白名单的定长数组 `array[T, N]`；
    5. 全部实例字段递归满足本白名单的非不透明 `struct` 与 `union`（不含无体 FFI 不透明类型，见 [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol)）。
  - **显式禁止进入 `union` 的类型（编译期直接报错）**：
    - 一切托管引用、胖指针、`IsStackOnly` 与 `IsComptimeOnly` 类型（`class`、`string`、存在类型 `interface`、默认 Ink ABI 双槽 `func(...) -> R`、`slice[T]` / `mut_slice[T]`、闭包等）；
    - **一切 `enum`（含纯无载荷、含载荷及 0 变体空枚举 `Empty`）**：从编译期根除经 `union` 伪造非法判别值击穿 [`match-exhaustiveness`](05-expressions-and-flow.md#match-exhaustiveness) 或构造空类型的隐患（C FFI `union` 中的 C `enum` 字段统一按其底层整型如 `i32` / `u32` 声明）；
    - **`Weak[T]`、`GcRoot[T]` 与 `RuntimeTypeInfo`**：杜绝通过重叠整数字节伪造运行时 GC 句柄表索引或反射元数据；
    - **`tuple[...]` 以及单层可空单槽裸指针 / 裸函数指针以外的一切 `?T`（含 `?bool`、`?i32`、`?Struct` 与多层 `??ptr[T]`）**：禁止穿透或伪造编译器内部判别位与 niche 压缩表示。
  - 满足上述准入的 `union` 恒属于 [`mem-unmanaged-def`](#mem-unmanaged-def) 的 `unmanaged` 子集，支持隐式按位拷贝。
- **构造清零与字段原地覆写语义**：
  - **构造表达式 `UnionName(f = expr)`（含单默认字段无参 `UnionName()`，见 [`init-syntax-scope`](04-calls-and-lifecycle.md#init-syntax-scope)）**：先将整个 `union` 存储槽的全部字节（含超出 `sizeof(TypeOf(f))` 的尾部字节与内部对齐填充字节）**确定性清零**，再于偏移 `0` 写入 `f` 的值表示（杜绝栈未初始化脏字节跨 FFI 泄漏，并使静态物化字节唯一确定）；
  - **已有实例字段赋值 `u.f = expr`（或经 `ref` / `ptr` 原地修改 `u.f`）**：仅原地改写偏移 `[0, sizeof(TypeOf(f)))` 范围内的字段字节（不隐式整块清零），超出 `sizeof(TypeOf(f))` 的尾部字节保留覆写前原字节；写入含对齐填充字节的 `struct` 字段后，其填充字节位置的取值未指明（Unspecified）。
- **运行期跨字段重叠读取（Type Punning）与有效位型 UB 边界**：
  - **允许跨字段字节重解释**：运行期写入字段 `a` 后允许读取或借用（`const ref` / `ref` / `&`）另一重叠字段 `b`，语义为按 `TypeOf(b)` 的内存表示重解释偏移 `[0, sizeof(TypeOf(b)))` 处的底层字节（后端优化器不得假设同一 `union` 的不同字段互不别名）；
  - **布局确定性分界**：参与重叠读写的字段均为确定布局类型（基础标量、单槽指针 / 裸函数指针及其单层可空形态、定长数组，以及标注 `#[repr("C")]` 或 `#[packed]` 的 `struct` / `union`）且满足下方有效位型时，结果按目标平台字节序与 ABI 确定性定义；若涉及未标注 `#[repr("C")]` / `#[packed]` 的普通 `struct` / `union`（见 [`layout-struct-default`](09-layout-and-ffi.md#layout-struct-default)），底层字节排布属**实现定义（Implementation-Defined）**；
  - **类型有效位型不变量（Validity Invariants —— 违反即属 UB）**：
    - **全位模式有效（无位型 UB）**：全部内置整型、`f32` / `f64`，以及完全由它们递归构成的 `array`、`struct`、`union`，任意已初始化字节组合均为有效值（读取含未指明填充字节的位置产出目标类型的未指明合法位值）；
    - **受限有效位型（读出非法位模式即属未定义行为 UB，归入 [`escape-ub-contract`](#escape-ub-contract)，对嵌套 `struct` 字段与 `array` 元素递归生效）**：
      1. **`bool`**：单字节位值必须严格为 `0x00`（`false`）或 `0x01`（`true`），读出 `0x02..=0xFF` 属 UB；
      2. **`char`**：32 位无符号码点必须为合法 Unicode 标量值（`0x0000..=0xD7FF` 或 `0xE000..=0x10FFFF`），读出代理项码点或 `> 0x10FFFF` 属 UB；
      3. **非空 `ptr[T]`、`const_ptr[T]` 与非空非 Ink `#[abi(...)]` 裸函数指针**：位模式不得为零值空指针 `0`（读出 `0` 属 UB；单层可空形态允许 `0` 为 `null`），伪造地址后解引用或调用同受 [`escape-ub-contract`](#escape-ub-contract) 约束；
      - （注：`enum` 已被上方白名单禁止进入 `union`，但在 FFI 与 `ptrCast` / 裸指针读取边界同样属于受限有效位型，其封闭判别值与活跃载荷递归有效位型契约详见 [`layout-ffi-validity`](09-layout-and-ffi.md#layout-ffi-validity)。）
- **编译期（`comptime`）严格活跃字段追踪（零 UB）**：
  - 在 `comptime` 求值器中，每个 `union` 值显式维护**当前活跃字段（Active Field）**：`U(f = v)`（或默认 `U()`）将活跃字段设为 `f`，对顶层字段整体赋值 `u.g = v` 将活跃字段切换为 `g`（原地修改当前活跃字段的子成员保持 `f` 活跃）；
  - **编译期禁止访问非活跃字段**：在 `comptime` 求值期间，读取非当前活跃字段、对非活跃字段绑定 `ref` / `const ref`、取 `&u.other` 解引用或直接修改非活跃字段的嵌套子成员（如活跃字段为 `a` 时执行 `u.b.x = 1`），**一律直接报编译错误**（保护编译期符号指针 Provenance 不被拆解为宿主机地址字节，并避免跨平台编译依赖宿主机字节序；编译期标量位模式互转统一使用 `std.core` 的 `toBits` / `fromBits` 等纯方法）；
  - **跨期物化**：按 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 物化至静态数据段时，按当前活跃字段编码值（含静态符号重定位），其余未覆盖尾部与填充字节确定性补零落盘。

```ink
#[repr("C")]
union FloatBits {
    public var f: f32;
    public var bits: u32;
}

// union BadEnumUnion { var raw: u8; var c: Color; }    // Error: mem-union-pod（禁止 enum 进入 union）
// union BadRootUnion { var raw: usize; var r: GcRoot[Node]; } // Error: mem-union-pod（禁止 GcRoot 进入 union）

func runtimePunDemo() -> u32 {
    const u = FloatBits(f = cast[f32](1.0));            // 构造时未覆盖字节清零，写入 f
    return u.bits;                                      // OK（运行期）：确定性读取 IEEE 754 位模式 0x3F800000
}
```

---

## 2. `unmanaged` 与四象限持有契约

本节规则同时兼容初期非移动 GC 与未来分代 / 移动压缩 GC。

### mem-unmanaged-def

**`unmanaged`（纯原生值类型）定义** `[DONE]`

不含任何 GC 强引用（`class`、`string`）、动态 `interface` 存在类型、闭包环境引用或 `IsStackOnly` 视图 / 引用捕获（见 [`mem-stack-only`](#mem-stack-only)）的值类型称为 `unmanaged`，涵盖：

- 全部基础标量类型（见 [`type-builtin-scalar`](02-types-and-conversions.md#type-builtin-scalar)）；
- `ptr[T]`、`const_ptr[T]`、`?ptr[T]`、`?const_ptr[T]`（目标类型 `T` 受 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound) 硬约束为 `unmanaged` 或 FFI 不透明类型）；
- 非 Ink `#[abi(...)]` 裸函数指针及其可空形态（不含 GC 闭包环境指针，见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)）；
- `RuntimeTypeInfo`（`.rodata` 静态只读反射元数据，内部字段以只读裸指针与长度存储，不含 `string`、`slice` 或可搬迁 GC 堆引用）、`Weak[T]`、`GcRoot[T]`（见 [`type-builtin-runtime`](02-types-and-conversions.md#type-builtin-runtime)）；
- `union`（由 [`mem-union-pod`](#mem-union-pod) 保证）；
- 全部字段 / 元素 / 变体载荷均为 `unmanaged` 的 `?T`、`struct`、`array`、`tuple`、`enum`。

> **注**：`string` 为 GC 托管的不可变单槽引用对象 `{obj_ptr}`（见 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound) 与 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)），**不属于 `unmanaged`**，禁止放入 `union` 字段或手动非 GC 原生指针 `ptr[T]`。

### mem-stack-only

**`IsStackOnly`（仅限栈上非逃逸视图）定义、传染与存储边界** `[DONE]`

为在不引入跨函数生命周期标注的前提下，从静态类型层面彻底封堵指向栈内存或 GC 托管 `class` 内部字段的视图 / 引用捕获逃逸至堆对象或全局变量（对标 C# `Span<T>` / `ref struct`），Ink 定义可传染类型属性 **`IsStackOnly`**（与纯编译期属性 [`ct-only-types`](08-comptime-and-metaprog.md#ct-only-types) 同构）：

- **基础 `IsStackOnly` 类型**：
  1. `slice[T]`、`mut_slice[T]`（只读 / 可变借用视图）；
  2. 含 `[ref]` / `[const ref]` 按引用捕获的匿名闭包类型（见 [`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref)）。
- **传染规则**：任意递归包含 `IsStackOnly` 字段、元素、载荷或按值捕获成员的复合值类型（`?T`、`struct`、`tuple`、`array`、`enum` 及匿名闭包类型）自动标记为 `IsStackOnly`（`union` 受 [`mem-union-pod`](#mem-union-pod) 约束仅允许底层 POD 子集，天然不包含 `IsStackOnly`）。
- **允许位置**：局部变量、函数 / 方法形参、按值返回值（受 [`escape-static-checks`](#escape-static-checks) 约束）以及同步泛型模板类型实参（含静态 `where (T is Iface)` 约束，如 `std.core` 的切片 `Iterable` / `Iterator` 实现与泛型回调 `template[F: type]`）。
- **静态存储与堆逃逸禁令**：**严格禁止**将任意 `IsStackOnly` 类型用于以下位置：
  1. **`class` 实例字段**（禁止视图或引用捕获闭包进入 GC 堆对象）；
  2. **运行期全局变量与类型静态变量**（模块顶层运行期 `var` / `const` 及复合类型 `static var` / `static const`）；
  3. **擦除装箱至 GC 堆的默认 Ink ABI 函数值 `func(...) -> R`**（`IsStackOnly` 匿名闭包仅允许保留匿名值类型留在栈上直接调用或传给泛型模板，见 [`closure-fn-value`](04-calls-and-lifecycle.md#closure-fn-value)、[`closure-capture-value`](04-calls-and-lifecycle.md#closure-capture-value)、[`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref)）；
  4. **`ptr[T]` / `const_ptr[T]` 的目标类型与 `union` 字段**（与 [`mem-unmanaged-def`](#mem-unmanaged-def) 及 [`mem-quadrant`](#mem-quadrant) 一致；基于 `class` 或原生堆 `ptr[T]` 实现的动态容器如 `List[slice[T]]` 在模板实例化时自动被拒绝）。
- **`.rodata` 纯编译期常量豁免**：仅限编译期求值并物化至只读数据区的 `comptime const` / `static comptime const`（含挂载期物化的 `retention = AttrRetention.Runtime` 静态表，见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)）允许包含静态只读 `slice[T]`（因其运行期只读、不可能被写入运行期借用）；运行期读取该常量时，按值产出具有静态寿命（`Static`）的栈上 `slice[T]` 视图。

### mem-quadrant

**`class` 与 `struct` 四象限持有契约** `[DONE]`

| 持有方向 | 语义与安全契约 |
| :--- | :--- |
| **`class` → `class`**（GC 全托管） | 强引用 `MyClass` 与 `Weak[MyClass]` 均由 GC 自动管理；对象迁移时自动更新地址，`Weak[MyClass]` 在目标回收后自动置 `null`。 |
| **`class` → `struct`**（内联值或原生指针自管） | `class` 可直接按值内嵌任意非 `IsStackOnly` 的 `struct`（见 [`mem-class-gc`](#mem-class-gc) 与 [`mem-stack-only`](#mem-stack-only)，其内部的 `class` 字段随宿主一起由 GC 追踪），也可通过 `ptr[S]` / `const_ptr[S]` 持有手动分配的原生内存或外部 `struct`；GC 扫描 `class` 时直接忽略 `ptr` / `const_ptr` 字段（不追踪、不释放），生命周期完全由开发者管理，错用属未定义行为（UB）。 |
| **`struct` → `class`**（严禁裸指针穿透 GC 堆） | 遵守下列 4 条强制约束（见下文）。 |
| **`struct` → `struct`**（C++ 性能侧） | 允许自由使用按值、`ref`、`ptr[T]` / `const_ptr[T]`、`slice[T]` / `mut_slice[T]`；原生指针与切片不保活底层栈或手动分配对象，超期访问属 UB，编译期明显必悬垂模式按 [`escape-static-checks`](#escape-static-checks) 静态拦截。 |

**`struct` → `class` 四条强制约束**：

1. **托管区自动追踪**：`struct` 位于栈上、其他 `class` 内或 GC 托管数组内时，其 `class` 强引用字段由编译器生成的 StackMap / TypeMap 精确追踪（持有期间宿主 `class` 绝不回收，移动式 GC 迁移时自动更新槽位地址）。
2. **非 GC 原生内存与 `ptr[T]` 类型构造硬约束**：`ptr[T]` / `const_ptr[T]` 在类型构造层硬限定目标类型仅允许 `unmanaged` 或 FFI 不透明类型（见 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)）；非 GC 原生内存中的 `struct` 如需持有 `class`，统一使用基于运行时 Handle / Root Table 的 `Weak[MyClass]`（迁移自动更新、回收自动置 `null`）或显式 `GcRoot.alloc(obj)` / `root.free()` 管理的 `GcRoot[MyClass]`。
3. **禁止穿透取裸指针（含内联嵌套成员传播与解引用重置）**：**禁止**对存储归属为 **GC 堆或来源未知** 的左值通过 `&` 直接取非托管裸指针 `ptr[T]` / `const_ptr[T]`。左值的存储归属沿表达式投影链递归判定：
   - **受限起点（GC 堆 / 来源未知）**：`class` 实例成员访问（`c.field`）、`ref` / `const ref` 形参、`[ref]` / `[const ref]` 闭包捕获、[`ct-for`](08-comptime-and-metaprog.md#ct-for) 的 `ref` / `const ref` 循环别名绑定，以及 `slice[T]` / `mut_slice[T]` 下标元素（`s[i]`）；
   - **非 GC 起点**：局部变量、按值形参、模块全局变量、静态变量与已物化 `.rodata` 常量自身所在的栈或静态存储槽；
   - **沿内联投影传播**：若基左值 `e` 属于 GC 堆或来源未知，则括号分组 `(e)` 以及所有**内联成员投影**——内嵌 `struct` / `union` 字段 `e.field`、元组元素 `e.0`、定长数组下标 `e[i]` 及编译期成员投影 `e.$(name)`——均**继承**受限状态，严格禁止取 `&`（例如 `&h.header[0]`、`&h.nested.x`、`&refParam.buf[0]`、`&s[0].field` 一律禁止）；
   - **经独立指针 / 引用 / 切片跳转时重新判定来源**：
     - 显式解引用非托管裸指针 `ptr[T]` / `const_ptr[T]`（`*p`）或单层自动解引用目标成员访问（`p.member` / `p.0`）时，结果跳转至独立的非 GC 存储，**重置**为非 GC 来源（例如 `class Wrapper { public var raw: ptr[NativeBuf]; }` 中，`&w.raw` 取 `class` 字段槽位自身地址仍**禁止**，而 `&(*w.raw).data[0]` / `&w.raw.data[0]` 经解引用 `w.raw` 跳转至原生内存，**允许**；同理对 `slice[ptr[NativeBuf]]` 禁止 `&s[0]`，但允许 `&(*s[0]).data[0]`）；
     - 反向同理：从栈或原生存储中的值继续通过 `class` 引用字段访问实例成员（如 `&localStruct.holder.header[0]`）或下标访问 `slice[T]` / `mut_slice[T]`（如 `&localStruct.view[0].x`）时，跳转进入 GC 堆或未知缓冲区，**重新判定**为受限状态，严格禁止取 `&`。
   - 向 FFI 传递切片底层地址统一通过显式原语 `s.asPtr() -> ?const_ptr[T]` / `s.asMutPtr() -> ?ptr[T]`（`len == 0` 时返回 `null`），并受 [`escape-slice-raw-ptr`](#escape-slice-raw-ptr) 的语句期自动 Pin、过程内防呆与跨函数非留存 UB 契约约束。
4. **栈上托管内部指针（安全视图与引用借用）**：借用 `class` 内部值字段或 GC `string` 产出的 `slice[T]` / `mut_slice[T]`（如 `const s: slice[u8] = p.header;`、`const b = str.bytes();`、`for (x in p.header)`）、`ref` / `const ref` 形参（如 `p.items.push(x)` 的 `ref self`）、[`ct-for`](08-comptime-and-metaprog.md#ct-for) 的 `ref` / `const ref` 循环别名绑定以及 `[ref]` / `[const ref]` 闭包捕获均受 [`mem-stack-only`](#mem-stack-only) 限定仅存于调用栈（绝不进入 `class` 字段、全局变量、动态容器或擦除装箱闭包），并由编译器生成的 **StackMap 登记为栈上托管内部指针**（见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)）：GC 扫描栈帧时自动忽略 `len == 0` 的空切片及指向栈 / `.rodata` / 原生堆的非 GC 地址，对落入 GC 堆的地址按堆元数据反查宿主对象头以保活（初期非移动 GC）或在对象搬迁时同步按偏移更新栈槽地址（未来移动压缩 GC）。上述安全视图与引用借用因此无需语句级留存禁令，仅凭 `IsStackOnly` 与 StackMap 托管内部指针即可 **100% 守住 GC 内存安全不变量**；仅当显式通过 `asPtr()` / `asMutPtr()` 降格为不受 GC 追踪的非托管裸指针时转入 [`escape-slice-raw-ptr`](#escape-slice-raw-ptr) 约束。

---

## 3. 可变性（`var` / `const`）与地点分类

### place-category

**表达式地点分类（Place Classification）** `[DONE]`

每个值表达式在静态语义上归属以下三类之一：

- **`MutablePlace`（可变左值）**：`var` 局部变量 / 全局变量 / 按值形参、`ref` 形参 / 捕获 / `comptime for` `ref` 别名、可变值类型的 `var` 字段 / 数组元素 / 元组元素（`t.0`）、`mut_slice[T]` 下标元素、`ptr[T]` 解引用目标、`class` 实例的 `var` 字段。
- **`ConstPlace`（只读左值）**：`const` 绑定、已物化 `.rodata` 的 `comptime const` 常量、`const ref` 形参 / 捕获 / `comptime for` `const ref` 别名、只读字段、只读值类型的数组元素 / 元组元素、`slice[T]` 下标元素、`const_ptr[T]` 解引用目标。
- **`Rvalue`（临时右值）**：字面量、函数按值返回值、自定义下标读取 `c[k]`（`__getitem__`）、算术 / 构造表达式结果、临时值类型的成员 / 元组元素 / 数组下标结果等无持久存储槽的临时值。
- **左值投影的静态内存属性**：除上述可变性地点分类外，每个左值表达式在静态语义上还沿左值投影链维护两项正交属性——**未对齐状态（[`layout-packed`](09-layout-and-ffi.md#layout-packed)）**与**GC 堆 / 未知存储归属（[`mem-quadrant`](#mem-quadrant) 第 3 条）**：两者均沿括号分组与内联成员投影（`.field`、`.0`、定长 `array[i]`、`.$(name)`）向下继承，并在解引用独立指针 / 引用或下标切片跳转至新存储区域时按新目标重新判定。
- **自定义下标可写回目标（`c[k]`）**：自定义下标 `c[k]` 在普通值位置（读取、`&` 取址、`ref` 形参、`[ref]` 捕获，以及作为外层值类型成员 / 嵌套下标基址如 `c[k].x = 1`）**恒归属 `Rvalue`**（无持久存储槽；若 `c[k]` 返回 `class` 引用，访问其 `var` 字段 `c[k].varField` 指向堆对象槽位，仍属 `MutablePlace`）；仅当 `c[k]` 直接作为普通赋值 `=` 或复合赋值 `op=` 的**顶层左操作数**时，作为特殊的可写回目标按 `__setitem__` / [`op-compound-assign`](05-expressions-and-flow.md#op-compound-assign) 协议脱糖写回（要求容器 `c` 满足 `__setitem__` 的接收者可变性约束：值类型容器须为 `MutablePlace`，`class` 容器按浅绑定放行）。
- **匿名忽略位 `_` 与元组解构赋值**：
  - `_` 不属于可读取的值表达式，**仅允许**作为普通赋值 `=` 的左值（如 `_ = foo();`）或元组解构左值的忽略位（如 `(_, b) = pair();`）；禁止对 `_` 执行复合赋值（如 `_ += 1;`）、取地址、绑定 `ref` / `const ref` 或在其他表达式位置求值（对应 BNF `PrimaryExpr` 约束）；
  - **元组解构赋值**：`SimpleStmt` 左侧为元组字面量形态（如 `(a, b) = rhs;`、`(_, (b, c)) = rhs;`）且运算符为普通 `=` 时，要求 `rhs` 与左侧同构元组类型，且左侧每个非 `_` 叶子项均为 `MutablePlace`（禁止在解构赋值中使用复合赋值或剩余项 `...`）；求值顺序固定为**先完整求值右侧 `rhs`，再按从左到右顺序依次定位并写入各左值项**（保证 `(a, b) = (b, a);` 交换语义确定无覆盖）。

### place-const-value

**值类型 `const` 深度不可变语义** `[DONE]`

`const` 采用**绑定级不可重赋值语义**。对值类型（标量、`struct`、`enum`、`union`、`array`、`tuple`）表现为**深度不可变**：

- 禁止对绑定本身重新赋值；
- 禁止修改其任意嵌套字段或数组 / 元组元素；
- 禁止绑定到可写 `ref` 形参（[`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)）或调用 `ref self` 方法；
- 禁止隐式转为 `mut_slice[T]`（[`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr)）或取可变 `ptr[T]`（[`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)）。

### place-const-ref-view

**引用类型与视图 / 指针的浅绑定语义** `[DONE]`

- **引用类型（`class` 与 `string`）**：`class` 的 `const`、`const ref` 与 `const ref self` 全域统一为**浅绑定不可重赋值**语义——禁止对变量或引用槽位本身重新绑定（`c = other` 非法），但允许通过其访问和修改 `MyClass` 内部声明为 `var` 的实例字段；若需防止外部修改类实例状态，通过 `private var` 字段封装或 `const` 字段表达；`string` 本身为不可变 GC 对象，无论绑定为 `var` 或 `const` 均不可原地修改字符内容（`var s: string` 仅允许重绑定指向新字符串）。
- **视图与指针类型（`slice[T]`、`mut_slice[T]`、`ptr[T]`、`const_ptr[T]`）**：同样为**浅绑定不可重赋值**——变量上的 `var` / `const` 仅决定能否对切片或指针变量自身重新赋值，元素或指向目标是否可写完全由类型本身（只读 vs 可变）决定：
  - 通过只读 `slice[T]` 下标或 `const_ptr[T]` 解引用得到的地点为 `ConstPlace`（值类型元素深度只读，`class` 元素禁止重绑定槽位但允许修改其 `var` 字段）；
  - 通过 `mut_slice[T]` 下标或 `ptr[T]` 解引用得到的地点为 `MutablePlace`。

---

## 4. 借用视图、底层指针与引用捕获的寿命边界与逃逸规则

### escape-lifetime

**真实寿命边界** `[DONE]`

借用目标的寿命以**被引用对象的实际生命周期**为准，而非所属函数栈帧的存活期：

- **块内局部变量（含 `for` / `while` 循环体内声明的变量）**：寿命自初始化完成起，止于**声明它的最内层词法块结束**（含单次循环迭代结束、`break` / `continue` / `return` 离开该块，即栈槽可复用点）；即使外层函数栈帧仍在运行，离开内层块后该变量寿命亦已结束。
- **同块变量相对寿命**：按声明顺序进入作用域，退出时相关 `defer` 按 [`drop-order`](04-calls-and-lifecycle.md#drop-order) LIFO 逆序执行，先声明变量在静态寿命序上严格长寿于后声明变量。
- **临时右值**：寿命止于所在完整语句结束。
- **全局变量与已物化 `.rodata` `comptime const` 常量**：静态寿命（`Static`），程序运行期全程有效。
- **手动分配的原生 `ptr[T]` 内存**：由开发者自行保证从分配至释放的有效期。

### escape-ub-contract

**非拥有契约、静态拦截与 UB 责任边界** `[DONE]`

- `slice[T]`、`mut_slice[T]`、`ptr[T]`、`const_ptr[T]`、闭包的按引用捕获 `[ref y]` / `[const ref y]`（见 [`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref)），以及**递归包含上述借用成分的复合值类型（`?T` / `struct` / `tuple` / `array` / `enum` / `union`）与按值捕获闭包（[`closure-capture-value`](04-calls-and-lifecycle.md#closure-capture-value)）**，均**不保活**底层栈对象或手动分配对象（即使闭包环境本身擦除装箱至 GC 堆，GC 亦不保活其中的底层借用目标）。对于指向 GC 堆 `class` 内部字段或 `string` 的栈上 `slice[T]` / `mut_slice[T]`、`ref` / `const ref` 与 `[ref]` / `[const ref]` 闭包，则由 GC StackMap 托管内部指针保活并在迁移时自动更新地址（见 [`mem-quadrant`](#mem-quadrant) 与 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)）；但经 `asPtr()` / `asMutPtr()` 产出的非托管可空裸指针 `?const_ptr[T]` / `?ptr[T]`（含解包后的 `const_ptr[T]` / `ptr[T]`）不受 GC 追踪，不保活任何 GC 对象。
- 在目标真实寿命（[`escape-lifetime`](#escape-lifetime)）结束后读写或调用上述借用句柄（含经由可空值、聚合或闭包间接访问），或在 [`escape-slice-raw-ptr`](#escape-slice-raw-ptr) 规定语句期自动 Pin 结束后读写经 `asPtr()` / `asMutPtr()` 留存的裸指针，均属未定义行为（UB）。
- **静态硬拦截与调用者责任分界**：Ink 不引入跨函数生命周期参数标注；对指向 GC 堆对象的安全视图与引用借用（不调用 `asPtr()` / `asMutPtr()`），编译器通过 [`mem-stack-only`](#mem-stack-only) 阻止其进入堆 / 全局存储并由运行时 StackMap 托管内部指针 100% 兜底；对指向局部栈存储的借用与 `asPtr()` / `asMutPtr()` 非托管裸指针，编译器通过过程内借用来源追踪静态硬拦截 [`escape-static-checks`](#escape-static-checks) 规定的五类必悬垂逃逸（含经由局部变量、可空包装、聚合构造与按值捕获闭包透传的借用）；超出过程内追踪边界的借用（如形参传入的裸指针 / 栈切片、手动原生堆 `ptr[T]`、经 `asPtr()` / `asMutPtr()` 传入其他函数或不透明 FFI 的裸指针，或经由不透明调用封装进聚合的借用）允许在各自类型边界（含 [`mem-stack-only`](#mem-stack-only) 约束）内传递与返回，其底层目标在后续读写或闭包调用期间的存活期与地址稳定性完全由调用方与被调方契约保证。

### escape-static-checks

**编译期必悬垂模式的静态硬拦截** `[DONE]`

**过程内借用来源传播（Provenance Propagation）**：局部栈存储来源的 `slice[T]` / `mut_slice[T]`、`ptr[T]` / `const_ptr[T]`、`[ref]` / `[const ref]` 闭包，以及经非静态 `.rodata` 切片的 `asPtr()` / `asMutPtr()` 取得的语句期裸指针，在同函数内经由局部变量绑定、**可空包装（`T -> ?T` 及多层 `??T`）**、聚合构造（`struct` / `tuple` / `array` / `enum` / `union`）或**按值捕获闭包**（如 `lambda[p]`、`lambda[p = &x]`、`lambda[v]`、`lambda[inner]`）包装传递后，其结果整体继承全部组成成分中**最短的局部借用寿命 / 语句期裸指针来源标记**；同理，上述值的只读退化（`mut_slice[T] -> slice[T]`、`ptr[T] -> const_ptr[T]`）、显式转换原语（`cast` / `checkCast` / `constCast` / `ptrCast`，见 [`conv-explicit-cast`](02-types-and-conversions.md#conv-explicit-cast)）、解包（控制流收窄、`match` 绑定）、成员 / 下标提取（含可选链 `?.`）、合并表达式（空合并 `??`、运行期 `if` / `match` 分支），以及将携带上述借用来源的实参传入函数 / 方法调用（含 `s.subslice(...)` 等）且返回类型为 `IsStackOnly` 或递归包含 `ptr[T]` / `const_ptr[T]` 时，均同样保守继承参与成分中最短的局部借用寿命 / 语句期裸指针来源标记（`null` 本身不携带局部借用来源；源自 GC 堆 `class` 字段或 `string` 的安全 `slice[T]` / `mut_slice[T]`、`ref` / `const ref` 与 `[ref]` / `[const ref]` 闭包由栈上托管内部指针保活，不携带局部栈寿命或语句期受限标记），并持续受以下五条规则硬拦截：

#### escape-return-local

**禁止直接或透传 `return` 指向局部栈存储的借用**

禁止函数返回由局部栈 `array` / 局部变量槽直接取得，或经由可空包装、聚合构造与按值捕获闭包透传携带的 `slice[T]` / `mut_slice[T]`、`ptr[T]` / `const_ptr[T]` 或含 `[ref]` / `[const ref]` 捕获的局部闭包（若全部借用成分的来源均为静态全局变量 / `.rodata` 常量、GC 堆 `class` 实例字段或 `string` 的安全视图与引用借用、形参传入的有效切片 / 指针或手动原生堆分配，则允许返回）。

#### escape-outer-slot

**禁止内层块或同块后声明局部栈变量的借用向外逃逸**

禁止将内层词法块（含循环体）局部栈变量槽直接取得，或经由可空包装、聚合构造与按值捕获闭包透传携带的借用值（切片、指针、含引用捕获闭包或携带上述成分的可空值 / 聚合 / 闭包）赋值给声明在**更外层词法块**或同块**更早声明**的变量（正面拦截内层块结束与同块逆序 `defer` 清理悬垂；若借用目标位于 GC 堆 `class` 实例内部字段或 `string` 而非内层块栈槽本身，则安全视图与引用借用由 StackMap 托管内部指针保活，不受本条局部栈槽限制）。

#### escape-temp-array-slice

**禁止临时右值数组初始化跨语句切片变量**

临时右值数组（如 `[1, 2, 3]`、`makeArr()`）仅可在完整调用语句实参位置临时转为只读 `slice[T]`（含经 [`conv-implicit-composition`](02-types-and-conversions.md#conv-implicit-composition) 两段式组合转为 `?slice[T]`，见 [`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr)），用于初始化或赋值给变量时直接报错。

#### escape-slice-raw-ptr

**`s.asPtr()` / `s.asMutPtr()` 非托管裸指针的语句期自动 Pin、过程内防呆与 UB 契约**

安全切片视图（`slice[T]` / `mut_slice[T]`）、`ref` / `const ref` 与 `[ref]` / `[const ref]` 闭包借用 `class` 实例内部字段或 GC 托管 `string` 时，统一由 [`mem-stack-only`](#mem-stack-only) 与栈上 GC 托管内部指针（[`mem-quadrant`](#mem-quadrant)、[`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)）100% 保证 GC 安全，允许自由绑定至跨语句局部栈变量、在栈上传递或按值返回（仅当切片底层为局部栈存储时仍受 [`escape-return-local`](#escape-return-local)、[`escape-outer-slot`](#escape-outer-slot) 与 [`escape-temp-array-slice`](#escape-temp-array-slice) 约束）。当需要向 FFI 或底层接口传递裸地址而显式调用 `s.asPtr()` / `s.asMutPtr()` 时，结果降格为不受 GC 追踪的非托管可空裸指针 **`?const_ptr[T]` / `?ptr[T]`**（`len == 0` 时统一返回 `null`，严格维持 `ptr[T]` / `const_ptr[T]` 的非空不变量），遵守以下分层契约：

1. **空切片表示与语句期自动 Pin**：空切片（`len == 0`，如 `[]`、`array[T, 0]` 转换或零长子切片）的规范表示为 `{null, 0}`；调用 `s.asPtr()` / `s.asMutPtr()` 时，若 `len == 0` 则一律不触发 GC Pin 并直接返回 `null`（绝不向非空 `ptr[T]` 产出 `0`，亦不暴露已回收或未随迁的旧 GC 堆地址）。若切片非空（`len > 0`）且底层地址落入 GC 堆，则在包含 `s.asPtr()` / `s.asMutPtr()` 的**当前完整语句**（含以之为被匹配表达式的完整 `match` 语句）执行期间，运行时保证其宿主 GC 对象不被回收且不被搬迁（初期非移动 GC 下由编译器保留至该完整语句结束的栈上托管临时槽位自然保活，无需额外 Pin 表；未来移动压缩 GC 下在语句执行期间按内部指针反查并 Pin 宿主对象，语句结束后自动解除；仅当切片静态可证明来源于 `.rodata` 静态字面量 / `comptime const` 时豁免，具备静态寿命 `Static`）；
2. **过程内防呆硬拦截与单条 `match` / `checkCast` 解包出口**：所有非静态 `.rodata` 来源的 `s.asPtr()` / `s.asMutPtr()`（无论接收者源自 `class` 字段、`string`、局部栈数组还是来源未知的 `slice[T]` / `mut_slice[T]` 形参，亦包含经可空包装、解包、`cast` / `checkCast` / `constCast` / `ptrCast` 转换、聚合构造、按值捕获闭包或返回含裸指针类型的函数调用透传后的值）均携带语句期裸指针来源标记，**禁止**在同函数内用于初始化或赋值给跨语句变量（局部变量、`class` 字段、运行期全局变量 / `static var`）或 `return`；面向要求非空 `const_ptr[T]` / `ptr[T]` 的调用场景，允许在同一调用语句内直接使用 `checkCast[const_ptr[T]](s.asPtr())` / `checkCast[ptr[T]](s.asMutPtr())`，或在单条 `match (s.asPtr())` / `match (s.asMutPtr())`（`MatchStmt` / `MatchExpr`）的非空分支中将其解包绑定至分支只读模式变量（如 `p: const_ptr[u8] => ...`），两者均受当前完整语句 / `match` 语句期自动 Pin 保护，但仍继承语句期裸指针来源标记，严禁逃逸出该语句（禁止赋给外层变量、`class` 字段、运行期全局变量 / `static var`、逃逸闭包或 `return`）；
3. **跨函数与不透明调用的 UB 责任边界**：`asPtr()` / `asMutPtr()` 属于面向 FFI 与底层互操作的非托管逃生舱；上述第 2 条仅为过程内必悬垂防呆护栏，编译器**不对跨函数调用或不透明 `#[linkImport]` FFI 做全程序不逃逸证明**。将 `s.asPtr()` / `s.asMutPtr()`（或经单条 `match` 解包得到的非空指针）传入任何 Ink 函数或外部 FFI 函数时（例如 `cWrite(fd, h.header.asPtr(), 64)`），调用方与被调方共同承担**被调方不得在当前完整语句结束后继续留存或访问该裸指针**的契约责任——若被调函数将其保存进按值传入的 `class` 字段、全局变量、`static var` 或异步 I/O 队列并在语句结束后解引用，均属未定义行为（UB）。需要跨语句或异步持有数据时，须先显式拷贝至独立原生缓冲区或使用受管理的固定句柄。

#### escape-temp-ptr-capture

**禁止对临时右值取持久指针或做引用捕获**

`[ref x = expr]`、`[const ref x = expr]` 与取指针目标 `&expr` 均禁止绑定临时右值（闭包需捕获表达式结果时统一使用按值初始化捕获 `[x = expr]`，见 [`closure-capture-value`](04-calls-and-lifecycle.md#closure-capture-value)）。

```ink
struct View {
    var data: slice[i32];
}

func badReturn() -> slice[i32] {
    var local: array[i32, 3] = [1, 2, 3];
    return local;              // Error: escape-return-local
}

func badReturnNullable() -> ?ptr[i32] {
    var x: i32 = 0;
    const p: ?ptr[i32] = &x;
    return p;                  // Error: escape-return-local（可空包装仍继承局部借用来源）
}

func badReturnCoalesce(fallback: ptr[i32]) -> ptr[i32] {
    var x: i32 = 0;
    const p: ?ptr[i32] = &x;
    return p ?? fallback;      // Error: escape-return-local（?? 继承参与成分中较短寿命）
}

func badCapturePtr() -> func() -> i32 {
    var x: i32 = 1;
    const p = &x;
    return lambda[p]() => *p;  // Error: escape-return-local（按值捕获局部指针仍继承局部借用来源）
}

func badCaptureView() -> func() -> i32 {
    var local: array[i32, 3] = [1, 2, 3];
    const v = View(data = local);
    return lambda[v]() => v.data[0]; // Error: mem-stack-only & escape-return-local（View 含切片属 IsStackOnly，禁止擦除为 func(...)）
}

struct NativeBuf {
    var data: array[u8, 16];
}

class Holder {
    public var header: array[u8, 64] = [0; 64];
    public var raw: ptr[NativeBuf];
    // public var leaked: slice[u8]; // Error: mem-stack-only（class 字段禁止存放 IsStackOnly 类型）
}

func id(s: slice[u8]) -> slice[u8] {
    return s;
}

func classSliceAndRawPtr(h: Holder, paramSlice: slice[u8], dst: ptr[u8]) -> slice[u8] {
    const s: slice[u8] = h.header;                   // OK: 栈上托管内部指针由 GC StackMap 自动保活与随迁
    const s2: slice[u8] = id(s);                     // OK: IsStackOnly 视图始终位于栈上
    const okRaw: ptr[u8] = &(*h.raw).data[0];        // OK: 解引用独立原生指针 h.raw 后重置来源（等价于 &h.raw.data[0]）
    // const badElem: ptr[u8] = &h.header[0];        // Error: mem-quadrant（沿数组下标传播 GC 堆存储归属）
    // const badSlot: ptr[ptr[NativeBuf]] = &h.raw;  // Error: mem-quadrant（取 class 字段槽位自身地址仍在 GC 堆内）
    // const p: ?const_ptr[u8] = h.header.asPtr();   // Error: escape-slice-raw-ptr（禁止过程内跨语句留存裸指针）
    // const p2: ?const_ptr[u8] = paramSlice.asPtr();// Error: escape-slice-raw-ptr（未知来源切片的 asPtr() 同受过程内防呆约束）
    cWrite(1, h.header.asPtr(), 64);                 // OK: 接受可空 ?const_ptr[u8] 的 FFI，语句期自动 Pin
    match (paramSlice.asPtr()) {                     // OK: 单条 match 解包非空 const_ptr[u8]，自动 Pin 覆盖整个 match 语句
        p: const_ptr[u8] => cMemcpy(dst, p, paramSlice.len());
        null => {}
    }
    return s2;                                       // OK: 返回至调用方栈槽，继续由 StackMap 托管内部指针保活
}

func badOuter() -> void {
    var s: ?slice[i32] = null;
    {
        var inner: array[i32, 2] = [1, 2];
        const v: slice[i32] = inner;
        s = v;                 // Error: escape-outer-slot
    }
}

func badTemp() -> void {
    var s: slice[i32] = [1, 2]; // Error: escape-temp-array-slice
}
```
