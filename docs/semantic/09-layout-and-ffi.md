# 09. 内存布局、FFI 与 AOT / InkVM 穿层边界 `[DONE]`

本册定义 `struct` / `enum` 默认布局自由度、`#[repr("C")]`、`#[packed]`、`#[align(N)]` 与 `#[tag(IntType)]` 的内存布局契约、FFI 安全类型与有效位型边界、`#[abi(...)]` 调用约定与 C ABI 变参规则、`#[linkImport]` / `#[linkExport]` 外部链接符号，以及 AOT 原生引擎层与 InkVM 解释执行层的统一 ABI 与零损耗穿层契约。

- **前置参考**：[02-types-and-conversions.md](02-types-and-conversions.md)（`void`、不透明对象指针与纯标量枚举判别值）、[03-memory-and-ownership.md](03-memory-and-ownership.md)（C++ 风格值/内联 RAII 与 `__deinit__`、`new` / `delete`、`unmanaged` 与 `union` POD）、[04-calls-and-lifecycle.md](04-calls-and-lifecycle.md)（非 Ink `#[abi(...)]` 单槽裸函数指针与聚合体析构序）、[06-oop-and-interfaces.md](06-oop-and-interfaces.md)（值类型无 vptr、引用存在类型 `&Interface` 与指针存在类型 `*Interface`）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`Attribute`、`TopLevelTypeDecl`、`StructDeclCore`、`UnionDeclCore`、`EnumDeclCore`、`EnumCaseDecl`、`TypeBody`、`FuncDecl`、`ParamList`）

---

## 1. 内存布局规则

### layout-pointer-abi

**指针、胖指针与拥有句柄的目标 ABI 槽位与所有权契约** `[DONE]`

所有指针类、胖指针类与堆拥有句柄内置表示的**槽位宽度与对齐均由编译目标 ABI 决定**（通过 [`arch-sema-target`](architecture.md#arch-sema-target) 查询目标数据指针与函数指针的大小和对齐，**不得**在语言规范或前端布局中硬编码 8 字节 / 16 字节；例如主流扁平 64 位目标及当前 InkVM 后端下数据指针与函数指针均为 8 字节、双槽胖指针为 16 字节，主流扁平 32 位目标如 ILP32 下为 4 字节、双槽胖指针为 8 字节）：

| 类型 | 槽位构成 | 宽度与对齐（目标 ABI） | 所有权与析构契约 | FFI 安全 |
| :--- | :--- | :--- | :--- | :--- |
| `*T`、`*const T`、`?*T`、`?*const T`（单槽具体或不透明类型指针） | 单槽 `{raw_ptr}`（1 个数据指针槽） | 目标 C ABI 数据指针大小与对齐（可空形态采用零值空指针表示） | 非拥有原生指针，离开作用域不触发析构；对 `new` 分配的可变 `*T` / `?*T` 执行 `delete` 确定性调用 `T.__deinit__`（`*Base` 走虚析构）并释放堆内存 | 当 `T` 为 FFI 安全类型或 FFI 不透明类型时是 |
| `*Interface`、`*const Interface`、`?*Interface`、`?*const Interface`（指针型存在类型） | 双槽 `{data_ptr, vtable_ptr}`（2 个数据指针槽） | 按目标 ABI 排布的双槽复合布局（可空形态以 `data_ptr == 0` 表示） | 非拥有双槽存在类型指针（满足 `unmanaged`，支持按 `data_ptr` 判等），离开作用域不触发析构；`vtable_ptr` 恒精确指向最派生具体类型 `(MostDerived, Interface)` 的静态只读虚表（从非 `#[final] *Base` 向上转型时于转型点经 `data_ptr->vptr->iface_table_ptr` 动态载入，见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)；内嵌 `type_id`、`rtti_ptr`、`iface_table_ptr`、`size`、`align`、`drop_in_place`、`delete_thunk` 及直调方法槽），`delete` 确定性销毁具体对象并释放堆内存，显式 `(*p).__deinit__()` 仅触发 `drop_in_place` 不释放内存 | 否 |
| `&T`、`&const T`（具体类型 `T` 或 `class`） | 单槽 `{data_ptr}`（1 个非空数据指针槽） | 目标数据指针大小与对齐 | 非拥有引用（不可为空、不可重绑），不触发析构 | 否 |
| `&Interface`、`&const Interface`（引用型存在类型） | 双槽 `{data_ptr, vtable_ptr}`（2 个数据指针槽） | 按目标 ABI 排布的双槽复合布局 | 非拥有引用（不可为空、不可重绑），不触发析构；`vtable_ptr` 绑定契约同 `*Interface` | 否 |
| `string`、`?string` | 双槽紧凑值句柄 `{ptr, tagged_len}`（静态字面量与 `comptime` 物化串携带静态只读标志与末尾 `'\0'`，零堆分配；运行期串独占堆缓冲） | AOT 与 InkVM 共享同一双槽紧凑值布局（`?string` 使用零开销空位型表示） | 拥有型 RAII 值；`__deinit__` 对静态串无操作、对堆串确定性释放；支持 `__copy__` 与 O(1) `move` | 否 |
| 非 Ink `#[abi(...)]` 函数类型（含可空形态 `?#[abi(...)] func(...) -> R`） | 单槽 `{fn_ptr}`（1 个函数指针槽） | 目标 C ABI 函数指针大小与对齐（可空形态采用零值空指针表示） | 非拥有纯代码指针，不触发析构 | 当参数与返回类型均满足 [`layout-repr-c`](#layout-repr-c) 的 C ABI 签名边界（返回类型允许为 `void`）时是 |
| 默认 Ink ABI `func(...) -> R`、`?func(...) -> R` | 双槽 `{fn_ptr, env_ptr}`（1 个函数指针槽 + 1 个数据指针槽） | 按目标 ABI 排布的双槽复合布局（`?func(...) -> R` 以 `fn_ptr == 0` 零开销空位型表示） | 独占 RAII 所有权（不可隐式拷贝，按 `move` 转移）；无捕获 `lambda`、自由函数、`static` 方法与局部函数的 `env_ptr == null`（零堆分配、`__deinit__` 无操作）；有捕获时 `__deinit__` 经环境析构槽确定性析构捕获成员并释放堆环境 | 否 |
| `slice[T]`、`mut_slice[T]`（及 `?slice[T]` / `?mut_slice[T]`） | 双槽 `{ptr, len}`（1 个数据指针槽 + 1 个 `usize` 槽；`len == 0` 空切片规范表示为 `{null, 0}`，故 `?slice[T]` / `?mut_slice[T]` 附带独立可空判别标签） | 按目标 ABI 排布的双槽复合布局 | 非拥有切片视图，不触发析构，悬垂访问属 UB（见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)） | 否 |
| `RuntimeTypeInfo`、`?RuntimeTypeInfo` | 单槽 `{rtti_ptr}`（指向静态只读类型元数据表的不可变句柄；可空形态采用零值空指针表示） | 目标数据指针大小与对齐 | 非拥有静态只读元数据句柄，无析构 | 否 |

- **其余内置复合与可空类型布局**：
  - **`array[T, N]`**：连续排布，字节尺寸为 `N * size(T)`，对齐恒等于 `align(T)`（含 `N == 0`）；
  - **`tuple[T0, ...]`**：保留与默认 `struct` 相同的分量重排优化自由（以减小对齐填充）；
  - **一般 `?T` 与多层可空 `??*T`**：单层可空非空指针、裸函数指针、存在类型指针、`RuntimeTypeInfo`、默认 Ink ABI `func(...) -> R` 与 `string` 采用上述零开销空位型（niche）；其余值类型 `?T`、`?slice[T]` / `?mut_slice[T]` 以及多层可空（如 `??*T`）采用独立判别标签加对齐负载布局（非 FFI 安全）。
- **内联 `class` 布局与确定性 RAII 契约**：内联 `class` 实例本身按值存储，物理布局为 `[vptr | 基类字段... | 本级字段...]`（其中 `vptr` 为 1 个数据指针槽，指向静态只读虚表；虚表头部包含 `type_id`、`rtti_ptr`、`iface_table_ptr`、`size`、`align`、虚析构槽及类虚方法槽）。同一继承层级内部字段保留重排优化自由，但派生类本级字段严格自基类完整尺寸 `size(Base)` 之后起排布（不复用基类尾部填充），确保单继承前缀布局兼容，使 `&Base` / `&const Base` 与 `*Base` / `*const Base` 均可零拷贝多态访问。所有拥有型 RAII 对象由编译器静态生成的 `__deinit__` 链与按需栈上 `DropFlag`（见 [`arch-sema-hir-hooks`](architecture.md#arch-sema-hir-hooks)）确定性释放。

### layout-struct-default

**默认 `struct` 内存布局与真零大小类型（ZST）** `[DONE]`

- 未标注 `#[repr("C")]` 或 `#[packed]` 的普通 `struct`，保留编译器布局优化自由（可按声明序排布或重排字段以减少对齐填充）。
- 所有 `struct`（包括在主定义中实现了任意数量运行期 `interface` 的 `struct`）均无隐藏虚表指针（无 `vptr`，见 [`value-no-inherit`](06-oop-and-interfaces.md#value-no-inherit)），完整保留 `#[repr("C")]`、`unmanaged` 与 FFI 内存布局兼容性。
- **真零大小类型（ZST）与空聚合边界**：
  - 未标注 `#[repr("C")]` 的 0 字段空 `struct`（`struct Empty {}`）、全部实例字段均为 ZST 的非 `#[repr("C")]` `struct`、`tuple[]` 与全 ZST `tuple`、0 变体未标注 `enum Empty {}` 以及元素为非不透明 ZST 的 `array[ZST, N]`，均为**真零大小类型**：字节尺寸为 `0`，默认对齐为 `1`（若标注 `#[align(N)]` 或含高对齐 ZST 成员，对齐取提升后的最大值而尺寸仍为 `0`）；
  - **`array[T, 0]` 对齐规则**：元素为非不透明具体类型 `T` 的空定长数组 `array[T, 0]` 字节尺寸为 `0`，但其对齐**恒等于 `align(T)`**（不降为 `1`，例如 `array[u64, 0]` 尺寸为 `0`、对齐为 `8`，嵌入结构体时强制其对齐满足 `align(T)`）；
  - **0 字段 `#[repr("C")] struct`、0 字段 `union` 与 0 变体 `enum`**：0 字段 `#[repr("C")] struct Empty {}` 在 Ink 内部尺寸为 `0`、对齐为 `1`（但按 [`layout-repr-c`](#layout-repr-c) 禁止用于 C ABI 按值签名）；0 字段 `union Empty {}` 按 [`mem-union-pod`](03-memory-and-ownership.md#mem-union-pod) 在声明点直接禁止；0 变体 `enum Empty {}` 标注 `#[tag(IntType)]` 时尺寸与对齐等同于 `IntType`，标注 `#[repr("C")]` 时等同于目标 C `int`（按 [`layout-enum-tag`](#layout-enum-tag) 均非 FFI 安全）；
  - 语言**不保证**不同 ZST 实例或相邻 ZST 字段拥有互异的内存地址（`&a == &b` 合法成立），使泛型容器中的空分配器、空比较器或幽灵标记字段自动占用 **0 字节**；
  - `class` 始终包含虚表指针 `vptr`，永不为 ZST；ZST 的 `new` / `delete` / `allocBuffer` / `ptr.add` 哨兵地址契约见 [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete)。
- **不设原生位域语法**：压缩位字段与确定位序布局通过 `@decorator` 与 `comptime` 元编程在库层生成。

### layout-repr-c

**`#[repr("C")]` 布局与 FFI 安全类型边界** `[DONE]`

- 标注 `#[repr("C")]` 的 `struct` 严格按**字段声明顺序**以及目标平台 C ABI 的标量对齐与尾部填充规则排布（内部目标查询接口见 [`arch-sema-target`](architecture.md#arch-sema-target)）；0 字段的空 `#[repr("C")] struct Empty {}` 禁止直接用作 C ABI 按值参数或返回值（C 标准不支持空结构体 ABI，FFI 不透明句柄统一使用不透明类型配合 `?*Opaque`）。
- 标注 `#[repr("C")]` 的带体 `union` 严格按目标平台 C ABI `union` 规则排布（全部字段位于偏移 `0`，整体对齐取各字段对齐最大值，大小为最大字段尺寸向上对齐），且要求在满足 [`mem-union-pod`](03-memory-and-ownership.md#mem-union-pod) 底层 POD 字段准入的前提下全部字段为 FFI 安全类型，满足时整体属于 FFI 安全类型（未标注 `#[repr("C")]` 的普通 `union` 虽满足 `mem-union-pod`，但不保证 C ABI 布局，非 FFI 安全）。
- `#[repr("C")]` 结构体 / 联合体及 FFI 外部边界**禁止包含非 FFI 安全类型**，例如：
  - `class`（含隐式 `vptr` 与虚析构）、`string`，以及定义了 `__deinit__` 或 `__copy__` 的非 `unmanaged` RAII `struct`（FFI 文本边界显式传递 `*const u8` 与长度，或经静态字面量 / 显式 C 字符串指针传递）；
  - 全部引用类型 `&T` / `&const T`（含引用存在类型 `&Interface` / `&const Interface`）与双槽指针存在类型 `*Interface` / `*const Interface`（见 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound) 与 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)）；
  - `slice[T]` / `mut_slice[T]`、匿名元组 `tuple[...]`（元组保留编译器布局自由），以及除单层可空指针 `?*T` / `?*const T` 与单层可空非 Ink 裸函数指针 `?#[abi(...)] func(...) -> R` 之外的一切可空类型（包括 `?i32`、`?MyStruct` 与多层 `??*T`）；
  - `RuntimeTypeInfo`；
  - 默认 Ink ABI 的双槽 RAII 函数值 `func(...) -> R`（FFI 回调须使用带非 Ink `#[abi(...)]` 的单槽纯裸函数指针，宽度与对齐严格遵循目标 C ABI，见 [`layout-pointer-abi`](#layout-pointer-abi) 与 [`closure-fn-value`](04-calls-and-lifecycle.md#closure-fn-value)）。
- **FFI 安全类型清单**：
  - 全部内置定宽与指针等宽整型（`i8`–`u64`、`isize`、`usize`）、`f32`、`f64`、`bool`（对应 C `_Bool` 1 字节）、`char`（对应 C `uint32_t` 4 字节 Unicode 标量值）；其中 `bool`、`char` 与下述非空指针、枚举均属于具受限有效位型的 FFI 安全类型，须严格遵守 [`layout-ffi-validity`](#layout-ffi-validity) 有效位型契约；
  - 元素类型为 FFI 安全类型的非空定长数组 `array[T, N]`（`N > 0`，连续排布对应 C `T[N]`；仅限内存布局、指针目标与外部全局变量等位置，**禁止**直接用作 C ABI 按值形参、返回值或变参实参，见下方位置边界规则）；
  - `*T`、`*const T`、`?*T`、`?*const T`，当 `T` 为 FFI 安全类型（含 `array[U, N]` 与 `IsNonMovable` `#[repr("C")]` 结构体）或 FFI 不透明类型（例如 `#[linkImport] struct Opaque;` 配合 `?*Opaque`，见 [`type-void`](02-types-and-conversions.md#type-void)）；
  - 参数与返回类型均满足本节 **C ABI 签名边界**（返回类型允许为 `void`）的非 Ink `#[abi(...)]` 单槽裸函数指针及其单层可空形态 `?#[abi(...)] func(...) -> R`（见 [`layout-pointer-abi`](#layout-pointer-abi)）；
  - 全部字段为 FFI 安全类型且无用户 `__deinit__` / `__copy__` 的非空 `#[repr("C")]` `struct` / `union`（含 `#[repr("C"), packed]` 与 `#[repr("C"), align(N)]`；若标注了 `#[nonmovable]` 或含 `IsNonMovable` 字段，仅限内存布局、指针目标与外部全局变量，禁止 C ABI 按值传返），以及满足 [`layout-enum-tag`](#layout-enum-tag) 契约的非空（至少包含 1 个变体）`#[repr("C")]` / `#[tag(IntType)]` 枚举。
- **定长数组 `array[T, N]`、`IsNonMovable` 结构体与 C ABI 签名位置边界**：
  - C 语言中数组不可按值传返（Ink 不执行 C 风格的数组→裸指针隐式退化），且 `IsNonMovable`（`#[nonmovable]`）对象禁止按位搬移/按值拷贝（如操作系统原语 `CRITICAL_SECTION` / `pthread_mutex_t`）。非 Ink `#[abi(...)]` 函数 / `FuncType` / `LambdaExpr` 的 **C ABI 签名边界**要求全部参数与返回类型在满足上述 FFI 安全类型的同时，额外排除裸定长数组 `array[T, N]`、`IsNonMovable` `#[repr("C")]` 结构体与 0 字段空 `#[repr("C")]` 结构体（返回类型允许为 `void`）：

| 使用位置 | 规则 |
| :--- | :--- |
| `#[repr("C")]` `struct` / `union` 字段、多维数组元素 | **允许**非空定长数组 `array[T, N]`（`N > 0`，连续排布对应 C `T[N]`）与 `IsNonMovable` `#[repr("C")]` 结构体（外层同步传染 `IsNonMovable`） |
| 指针目标类型（`*T` / `*const T` 及其可空形态）与导入 / 导出全局变量 | **允许** `array[T, N]`（对应 C `T (*)[N]` / `extern T sym[N]`）与 `IsNonMovable` `#[repr("C")]` 结构体（对应按址访问的系统原语） |
| 包含数组且可移动的非空 `#[repr("C")]` `struct` / `union` | **允许**直接用作 C ABI 按值形参、返回值与变参实参，按目标平台 C 聚合体（aggregate）ABI 处理 |
| C ABI 直接按值形参（含 C 变参 `'...'` 实参） | **禁止**直接使用 `array[T, N]`、`IsNonMovable` 结构体与空 `#[repr("C")]` 结构体（传地址须显式写 `*T` / `*const T`） |
| C ABI 直接返回值 | **禁止**直接返回 `array[T, N]`、`IsNonMovable` 结构体与空 `#[repr("C")]` 结构体（改用调用方传入的输出指针参数，或将可移动数组封装于 `#[repr("C")]` 结构体） |

```ink
#[repr("C")]
struct Int4 {
    var data: array[i32, 4];                             // OK: C 布局结构体字段允许定长数组
}

#[abi("C")] #[linkImport] func readPtr(a: *const i32) -> i32;               // OK: 对应 C `int readPtr(const int a[4])`
#[abi("C")] #[linkImport] func readArrPtr(a: *const array[i32, 4]) -> i32;  // OK: 对应 C `int readArrPtr(const int (*a)[4])`
#[abi("C")] #[linkImport] func readStruct(s: Int4) -> i32;                  // OK: 按目标 C 聚合体 ABI 传值
#[abi("C")] #[linkImport] func createStruct() -> Int4;                      // OK: 按目标 C 聚合体 ABI 返回
// #[abi("C")] #[linkImport] func badParam(a: array[i32, 4]) -> i32;        // Error: C ABI 按值形参禁止裸定长数组
// #[abi("C")] #[linkImport] func badReturn() -> array[i32, 4];             // Error: C ABI 返回值禁止直接返回数组
```

### layout-packed

**`#[packed]` 布局与未对齐访存防护** `[DONE]`

- `#[packed]` 仅允许标注在带体 `struct` 与 `union` 上（禁止标注在无体不透明类型及 `class` / `enum` / `interface` 上），将字段对齐压至 1 字节；支持与 `#[repr("C")]` 正交组合（`#[repr("C"), packed]` 按声明序 1 字节紧密排布，满足字段 FFI 安全时整体为 FFI 安全类型），**与 `#[align(N)]` 严格互斥**（见 [`layout-align`](#layout-align)；且 `#[packed]` 类型的任何实例字段均禁止标注 `#[align(N)]`）。为防止隐式构造、析构、拷贝或禁止移动就地构造向未对齐内联字段传入要求对齐的 `&self` / `&const self`，**禁止 `#[packed]` 结构体直接或递归包含 `class` 字段、`IsNonMovable` 字段（[`#[nonmovable]`](03-memory-and-ownership.md#mem-raii-move)）、带用户自定义 `__init__` / `__copy__` 的字段，或带（用户或合成）`__deinit__` 的非平凡 RAII 字段**（如 `string`、带捕获 `func(...) -> R` 及需析构 `struct`；平凡合成的成员构造器如无用户 `__init__` 的纯值 `struct Inner` 允许内嵌，亦允许指向任意类型的单槽原生指针 `*T` / `*const T`）。
- **未对齐左值（Packed Place）的嵌套传播与解引用重置**：
  - **触发点**：对任意 `#[packed]` `struct` / `union` 左值访问其字段 `e.field`（含经 `*P` / `*const P` 自动解引用访问字段）即进入**未对齐左值**状态（`#[packed]` 类型整体本身对齐为 1 字节，对其整体取 `&p`、绑定 `&P` 或调用 `P` 自身的 `&self` / `&const self` 方法仍合法，限制仅自进入其字段起触发）；
  - **沿内联投影传播**：若基左值 `e` 已处于未对齐左值状态，则括号分组 `(e)` 以及所有**内联成员投影**——内嵌 `struct` / `union` 字段 `e.field`、定长数组与元组下标 `e[i]` 及编译期成员投影 `e.$#(name)`——均**继承**未对齐左值状态（例如 `#[packed]` 结构以 `u8` 开头后接 `xs: array[i32, 2]` 或 `inner: Inner` 时，`p.xs`、`p.xs[0]`、`p.inner.a` 均属未对齐左值）；
  - **经独立指针 / 引用 / 切片跳转时重置**：读取字段值本身并跳转到独立目标存储的操作，按新目标重新判定对齐状态，**不再继承外层未对齐状态**：
    1. 显式解引用 `*T` / `*const T` / `*Interface` / `*const Interface`（`*e`）、单层自动解引用目标成员访问（`e.member`，及可空指针 `e?.method(...)`），或穿透引用字段 `&T` / `&const T` / `&Interface` / `&const Interface` 访问其指向的目标对象：读取指针或引用槽位本身由编译器生成未对齐加载，随后按目标类型正常对齐重新判定（若目标类型本身亦为 `#[packed]` 且继续访问其字段，则自该字段起重新进入未对齐状态）；
    2. 通过 `slice[T]` / `mut_slice[T]` 字段下标访问元素（`e[i]`）：加载切片 `{ptr, len}` 后跳转至独立底层缓冲区，重置未对齐状态；
    - 注意：对上述指针 / 切片字段**槽位本身**取址或引用借用（如 `&p.rawPtr`）仍属直接操作未对齐字段，严格禁止。
- 为防止硬件未对齐访存导致未定义行为，**禁止**对任意未对齐左值（`#[packed]` 类型字段及其内联嵌套成员）执行以下操作：
  1. 绑定至可写 `&T` 引用（含形参、局部变量与字段）、直接取地址绑定至 `&const T` 引用、作为 `comptime for` 的 `&` / `&const` 别名源，或直接在其上调用 `&self` / `&const self` 实例方法（含脱糖为 `&self` / `&const self` 方法的运算符协议、结构化 `toString`、`for-in` 迭代，以及可空 `#[packed]` 值经 `?.` 访问内联字段再原地调用方法，如 `p.packedField.method()`、`p.xs[0].method()`、`optPacked?.inner.method()`，须先按值拷贝到对齐局部临时后再调用；见 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)、[`call-param-const-ref`](04-calls-and-lifecycle.md#call-param-const-ref)、[`op-optional-chain`](05-expressions-and-flow.md#op-optional-chain) 与 [`ct-for`](08-comptime-and-metaprog.md#ct-for)）；
  2. 通过 `&` 取 `*T` / `*const T` 指针（如 `&p.xs`、`&p.xs[0]`、`&p.inner.a`；见 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)）；
  3. 将其数组成员隐式转换为 `slice[T]` / `mut_slice[T]` 或对其执行 `Range` 切片（如 `p.xs[0..2]`；见 [`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr) 与 [`op-indexing-slicing`](05-expressions-and-flow.md#op-indexing-slicing)）；
  4. 对其执行按引用闭包捕获 `[&]` / `[&const]`（如 `[&x = p.xs[0]]`；见 [`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref)）。

```ink
struct Inner { var a: i32; }

#[packed]
struct Packed {
    var tag: u8;
    var xs: array[i32, 2];
    var inner: Inner;
    var raw: *Inner;
}

func packedPlaceDemo(buf: *Inner) -> void {
    var p = Packed(tag = 0, xs = [1, 2], inner = Inner(a = 3), raw = buf);
    const pp: *Packed = &p;                        // OK: 局部 Packed 整体对齐为 1 字节
    const x: i32 = p.xs[0];                        // OK: 按值读取由编译器执行未对齐加载
    const ok: *i32 = &(*p.raw).a;                  // OK: 解引用独立 *Inner 后重置对齐状态（等价于 &p.raw.a）
    // const bad1 = &p.xs[0];                      // Error: layout-packed（沿数组下标传播未对齐状态）
    // const bad2 = &p.inner.a;                    // Error: layout-packed（沿内嵌 struct 字段传播未对齐状态）
    // const bad3 = &p.raw;                        // Error: layout-packed（取 raw 字段槽位自身地址仍未对齐）
    // const bad4 = &(*pp).xs[0];                  // Error: layout-packed（解引用 *Packed 后进入其字段重新触发）
    _ = (pp, x, ok);
}
```

### layout-align

**`#[align(N)]` 显式对齐提升、`#[repr("C")]` 组合与过对齐分配契约** `[DONE]`

`#[align(N)]`（硬保留的内置属性，对应 C++ `alignas(N)`，见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)）用于显式**提升**类型、成员字段或变量的内存对齐要求（例如缓存行 64 字节对齐防伪共享、SIMD / GPU 16 或 32 字节对齐，以及配合 `array[u8, N]` 与 Placement `new[ptr]` 构建自定义 `MaybeUninit` / `SmallVec` / `Variant` 内联存储）：

- **参数与数值约束**：
  - 接受且仅接受 **1 个编译期 `usize` 实参 `N`**（支持模板值参数与编译期表达式，如 `#[align(64)]`、`#[align(checkCast[usize](typeInfo(T).align))]`）；
  - `N` 必须为 **2 的正整数次幂**（`N >= 1 && (N & (N - 1)) == 0`），且不得超过当前编译目标支持的最大对齐上限（通过 [`arch-sema-target`](architecture.md#arch-sema-target) 的 `TargetContext::maxAlignment()` 查询），违者报编译错误；
  - `#[align(N)]` **只能提升、永不降低**自然对齐：有效对齐恒为 `max(NaturalAlign, N)`（当 `N` 小于自然对齐时保持自然对齐不变，不报错）。
- **允许挂载目标与布局效果**：
  1. **`struct` / `class` / `union` 声明**（`MetaTarget.Struct`、`Class`、`Union`，**禁止**用于无体 FFI 不透明类型 `struct Name;` / `union Name;`、`enum`、`interface` 或 `extend`）：
     - 将类型自身对齐提升至 `max(NaturalAlign(T), N)`，同时将类型字节尺寸向上圆整至该有效对齐的整数倍（维持 `size(T) % align(T) == 0`，保证 `array[T, K]` 与切片步幅对齐）；
     - 对派生 `class`（`Derived : Base`），最终对齐不低于直接基类与本级字段及 `#[align(N)]` 三者最大值；
     - `typeInfo(T).align`、`typeInfo(T).size`、`runtimeAlignOf(obj)` 与 `runtimeSizeOf(obj)` 均反映提升后的精确对齐与尺寸；
  2. **复合类型成员字段**（`MetaTarget.Field`，涵盖非 `comptime` 的实例字段与 `static var/const` 字段；**禁止**用于 `static comptime const`、以及 `#[packed]` 类型的任何字段）：
     - 对 `struct` / `class` 实例字段：该字段偏移按 `max(align(FieldTy), N)` 对齐，且宿主类型整体对齐同步不低于该值（对 `union` 实例字段：所有字段偏移仍为 `0`，宿主 `union` 整体对齐不低于该值）；
     - 对 `static var/const` 字段：仅提升该静态存储槽的符号对齐，不改变字段类型本身；
  3. **运行期顶层全局变量**（`MetaTarget.TopLevelVar`；**禁止**用于 `comptime const` 与 `#[linkImport]` 导入全局变量；顶层与成员 `TypedVarDecl` 均为单绑定，与前置属性严格 1:1 对应；局部栈变量禁止直接挂载属性，需提高局部栈槽对齐时以 `#[align(N)]` 结构体包装，如 `#[align(32)] struct SimdBuf { public var data: array[f32, 8]; }`）：
     - 仅提升该全局存储槽的符号对齐至 `max(align(VarTy), N)`，**不改变**变量静态类型 `VarTy`（因此 `&buf` 仍产出常规 `*VarTy`，可直接配合 `ptrCast` 与 Placement `new[ptr]` 使用）。
- **与 `#[packed]`、`#[repr("C")]` 及堆分配的交互**：
  - **与 `#[packed]` 严格互斥**：同一 `struct` / `union` 声明禁止同时标注 `#[packed]` 与 `#[align(N)]`；`#[packed]` 类型的任何字段禁止标注 `#[align(N)]`；若 `#[packed]` 类型内嵌了标注 `#[align(N)]` 的子类型字段，访问该字段遵循 [`layout-packed`](#layout-packed) 未对齐左值规则（禁止对其取 `&` 或绑定 `&T`/`&const T`）；
  - **与 `#[repr("C")]` 正交组合**：`#[repr("C"), align(N)]` 按声明序排布字段并套用 C ABI 标量对齐与上述对齐提升规则（对齐于 C11 `_Alignas` / C++11 `alignas`），全部字段 FFI 安全时整体仍属 FFI 安全类型；
  - **过对齐堆分配与栈分配保证**：[`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete) 中的单对象 `new Type(...)`、`delete`、`std.builtin.allocBuffer[T](cap)` / `freeBuffer(buf)` 及 `std.core.allocArray[T]` / `freeArray` 一律按 `align(T)` 执行对齐分配与释放（含超过目标默认堆对齐的过对齐 `#[align(N)]` 类型），AOT 与 InkVM 保持一致（[`ffi-aot-vm-boundary`](#ffi-aot-vm-boundary)）。

```ink
#[repr("C"), align(64)]
struct CacheLineCounter {
    public var value: u64;
}

template[T: type]
struct InlineStorage {
    #[align(checkCast[usize](typeInfo(T).align))]
    private var raw: array[u8, checkCast[usize](typeInfo(T).size)];
}

#[align(32)]
struct SimdBuf {
    public var data: array[f32, 8];
}

func alignDemo() -> void {
    var simdBuf = SimdBuf(data = [0.0; 8]);                       // 栈槽按 32 字节对齐
    const p: *CacheLineCounter = new CacheLineCounter(value = 0); // 堆分配保证 64 字节对齐
    defer delete p;
    _ = simdBuf;
}
```

### layout-enum-tag

**`#[tag(IntType)]`、`enum` 布局与 `#[repr("C")]` 正交组合** `[DONE]`

`#[repr("C")]` 保持纯 C ABI 布局职责，枚举底层判别值的精确整数类型由独立内置属性 `#[tag(IntType)]`（硬保留的内置属性，见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved) 与 [`attr-model`](08-comptime-and-metaprog.md#attr-model)）表达，两者正交组合：

- **`#[tag(IntType)]` 声明约束**：
  - 仅允许标注在 `enum` 声明上（`target = MetaTarget.Enum`，`repeatable = false`；禁止标注在 `struct` / `class` / `union` 或其他声明上）；
  - 接受且仅接受 **1 个编译期 `type` 位置实参**，该类型必须为内置整数类型之一（`i8`、`i16`、`i32`、`i64`、`u8`、`u16`、`u32`、`u64`、`isize`、`usize`；非整型或非 `type` 实参直接报编译错误）；
  - 同时决定该枚举的判别值定型与范围校验类型（见 [`type-enum-discriminant`](02-types-and-conversions.md#type-enum-discriminant)）以及物理 tag 槽位的整数表示。
- **四种布局组合契约（纯标量判别值，禁止判别值重映射）**：
  - Ink `enum` 均为纯标量整数判别值类型（见 [`type-enum-discriminant`](02-types-and-conversions.md#type-enum-discriminant)）。除不可构造的 0 变体空枚举外，全部 `enum` 直接存储当前变体的**已声明判别值**（禁止重映射为其他内部序号），与 [`layout-ffi-validity`](#layout-ffi-validity) 的物理有效位型契约严格统一：
  1. **无 `#[tag]` 且无 `#[repr("C")]`**（默认）：编译器可选取能容纳全部已声明判别值的最小内置整型作为物理表示（禁止判别值重映射），不属于 FFI 安全类型；
  2. **仅 `#[tag(IntType)]`**：非空 `enum`（至少包含 1 个变体）的内存大小、对齐与 ABI 表示严格等同于 `IntType`，**属于 FFI 安全类型**；
  3. **仅 `#[repr("C")]`**：采用目标平台 C ABI 的有符号 `int`（通过 [`arch-sema-target`](architecture.md#arch-sema-target) 查询，主流目标为有符号 32 位 `i32`；若判别值超出该类型范围则直接报编译错误，须配合 `#[tag(IntType)]` 显式扩宽）；非空 `enum` 严格按 C ABI 枚举布局排布，**属于 FFI 安全类型**；
  4. **`#[repr("C"), tag(IntType)]`（正交组合）**：同时固定物理判别类型为 `IntType` 并采用 C ABI 布局规则，非空 `enum` **属于 FFI 安全类型**。
- **0 变体空枚举与封闭有效判别值边界**：
  - **0 变体空枚举（`enum Empty {}`）不属于 FFI 安全类型**：0 变体空枚举不含任何合法判别值（不可构造，见 [`type-enum-discriminant`](02-types-and-conversions.md#type-enum-discriminant)），即使标注 `#[tag(IntType)]` 或 `#[repr("C")]`（其中 `#[tag(IntType)]` 仍可固定 Ink 内部物理宽度），亦**禁止**用作 C ABI 函数签名、导入 / 导出全局变量、`#[repr("C")]` 复合类型字段或 FFI 指针目标；
  - **封闭有效判别值契约**：上述 FFI 安全 `enum` 仅保证物理布局与 ABI 表示一致，**不放宽** Ink 枚举的封闭值域不变量；跨 FFI 或裸指针边界传入 / 读出未声明判别值一律遵循 [`layout-ffi-validity`](#layout-ffi-validity) 属外部违约导致的未定义行为（UB）。

```ink
#[tag(u8)]
enum Status { case Ok = 0, Err = 1; }                   // 1 字节 u8 布局，FFI 安全

#[repr("C"), tag(u16)]
enum EventKind {
    case Quit = 0;
    case Resize = 1;                                    // 2 字节 C ABI u16 布局，FFI 安全
}
```

### layout-ffi-validity

**FFI 与裸指针边界的受限有效位型契约（Validity Invariants）** `[DONE]`

布局兼容（[`layout-repr-c`](#layout-repr-c)、[`layout-enum-tag`](#layout-enum-tag)）仅承诺二进制内存排布一致，**不放宽** Ink 类型系统的有效位型不变量（与 [`mem-union-pod`](03-memory-and-ownership.md#mem-union-pod) 及 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract) 共用同一套受限有效位型模型）：

- **受限有效位型清单**：
  1. **`bool`**：单字节位模式必须严格为 `0x00`（`false`）或 `0x01`（`true`）；
  2. **`char`**：32 位无符号码点必须为合法 Unicode 标量值（`0x0000..=0xD7FF` 或 `0xE000..=0x10FFFF`，排除代理项码点与 `> 0x10FFFF`）；
  3. **非空原生指针与非空非 Ink `#[abi(...)]` 裸函数指针**（`*T`、`*const T`、`#[abi(...)] func(...) -> R`）：槽位值不得为零值空指针 `0`（单层可空形态 `?*T`、`?*const T`、`?#[abi(...)] func(...) -> R` 允许 `0` 表示 `null`）；
  4. **封闭 `enum`**：物理判别槽位的值必须严格等于该 `enum` 某一个**已声明变体的判别值**（语言**不允许** `enum` 携带未声明的“未知判别值”）。
- **递归嵌套覆盖规则**：
  - 上述有效位型不变量对复合类型**按值递归生效**：
    - `#[repr("C")] struct`（含 `#[repr("C"), packed]`）的每个字段（Ink 内部经 `ptrCast` / 裸指针读取普通 `unmanaged` `struct` 或 `tuple` 时同适用其各字段 / 元素）；
    - 定长数组 `array[T, N]` 的每个元素（含多维数组与内嵌于结构体中的数组）；
    - Ink 内部经 `ptrCast` 读取非裸指针 `?T` 时同要求可空标签有效且非空时内层值递归有效。
  - **`union` 与指针目标的判定时机**：
    - `union`（FFI 边界为 `#[repr("C")] union`）无运行期判别位（且按 [`mem-union-pod`](03-memory-and-ownership.md#mem-union-pod) 禁止直接或间接包含 `enum`），按值跨边界传递时不要求全部重叠字段同时满足各自有效位型，但在运行期实际读取某一字段 `u.f` 时，偏移 `[0, size(TypeOf(f)))` 处的底层字节必须满足 `TypeOf(f)` 的递归有效位型；
    - 传递 `*T` / `*const T` / `?*T` / `?*const T`（含结构体 / 数组中嵌套的指针字段）时，指针槽位本身仅校验上述指针非空规则（允许将指向未初始化缓冲区的 `*T` 作为输出参数传给外部写入）；当通过解引用 `*p` 或成员访问读取 `T` 的值时，目标存储中的字节必须满足 `T` 的递归有效位型。
- **适用边界与违约语义（外部违约属 UB）**：
  - 本契约统一覆盖全部外部数据与低层内存读入路径：`#[linkImport]` 外部函数返回值、外部代码经由输出指针写入后被 Ink 读取的内存、`#[linkExport]` 导出函数与非 Ink `#[abi(...)]` 回调被外部调用方传入的实参、`#[linkImport]` 或被外部修改的全局变量读取，以及 Ink 内部经 [`conv-explicit-cast`](02-types-and-conversions.md#conv-explicit-cast) 的 `ptrCast` / `fromAddr` 构造裸指针后解引用读取的存储；
  - 外部调用方或外部数据违反有效位型契约时，行为未定义。Ink 不在 FFI 边界为 `enum`、`bool`、`char` 或嵌套聚合插入隐式校验陷阱。
  - 后端可根据封闭 `enum`、`bool` 与 `char` 的有效值域执行分支优化；调试或校验模式可在读取边界执行诊断性检查，但语言不保证此类检查触发可恢复陷阱。
- **开放枚举 / 未校验外部值的推荐 FFI 写法**：
  - 当外部 C 接口可能传入、返回或经结构体字段传递未在 Ink 枚举中列举的判别值（如 C 可扩展错误码、协议版本号、位掩码 flags 或前向兼容 C `enum`）时，FFI 签名与 `#[repr("C")]` 结构体字段**不应直接声明为 `enum E`**，而应声明为对应底层整数类型（如 `u8`、`i32`、`u32`），并在 Ink 侧通过显式 `if` 校验辅助函数转换为 `?E` / `E`。

```ink
#[tag(u8)]
enum Status { case Ok = 0, Err = 1; }

#[repr("C")]
struct Packet {
    var status: Status;       // 契约：外部传入 / 返回 Packet 时 status 必须为 0 或 1，否则属 UB
    var payload: u32;
}

// 仅当外部 C 侧严格保证返回值属于 {0, 1} 时可直接声明为 Status：
#[abi("C")] #[linkImport] func strictStatus() -> Status;

// 若外部 C 侧可能返回未知判别值（如 7），FFI 边界应接收底层整型并显式校验：
#[abi("C")] #[linkImport] func rawStatus() -> u8;

func parseStatus(raw: u8) -> ?Status {
    if (raw == 0) {
        return Status.Ok;
    }
    if (raw == 1) {
        return Status.Err;
    }
    return null;
}
```

---

## 2. 调用约定（`#[abi(...)]`）、外部链接与符号命名

ABI、内存布局与外部链接（Linkage）三者正交，统一通过内置属性显式表达，语言不引入 `extern` 关键字。

### ffi-abi

**`#[abi(...)]` 合法调用约定清单、目标平台支持校验、上下文边界与 C ABI 变参** `[DONE]`

- **两阶段校验原则（名称合法性与目标平台支持性分离检查）**：
  1. **阶段一：语言层 ABI 名称合法性检查（目标无关）**：
     - `#[abi(...)]` 接受且仅接受 **1 个编译期 `string` 实参**（区分大小写），合法 C 系 ABI 名称仅限以下 **5 个**（其他任意字符串或大小写不匹配，如 `"c"` / `"StdCall"`，在任意编译目标下均报编译错误）：
       - `"C"`：当前编译目标的标准默认 C 调用约定；
       - `"cdecl"`：显式 C `cdecl` 调用约定；
       - `"stdcall"`：显式 `stdcall` 调用约定；
       - `"fastcall"`：显式 `fastcall` 调用约定；
       - `"vectorcall"`：显式 `vectorcall` 调用约定。
     - 省略 `#[abi(...)]` 时采用默认 **Ink ABI**（目标调用约定与内部目标查询见 [`arch-sema-target`](architecture.md#arch-sema-target)）。
  2. **阶段二：目标平台支持性检查（目标相关）**：
     - 通过名称合法性检查后，对**活跃编译路径**上的所有 `#[abi(...)]` 声明、`FuncType` 与 `LambdaExpr`（阶段 0 `#if` 裁剪掉的分支与语义期 `comptime if` 未命中分支不触发目标校验）按当前编译目标核验其调用约定及 C 变参支持性，对照下表判定；
     - 若活跃代码指定了当前编译目标不支持的调用约定或尚未支持的 C 变参，**必须报编译错误**，不得静默忽略、降级为告警或改写为默认调用约定；
     - 跨平台绑定 Windows 32/64 位外部符号时，通过 Layer 1 `#if` 按目标平台（`target.os` / `target.arch` / `target.backend`）显式分支选择调用约定（例如 Windows x86 选用 `#[abi("stdcall")]`，Windows x64 及其他平台选用 `#[abi("C")]`）。

| `#[abi(...)]` | 裸 `'...'` 变参 | 目标平台支持范围 |
| :--- | :---: | :--- |
| `"C"` | 允许（须目标支持 C 变参） | 所有支持 C FFI 的编译目标（绑定至该目标的标准默认 C ABI，如 Windows x64 的 Microsoft x64、Linux/macOS x64 的 SysV AMD64、AArch64 的 AAPCS64、x86-32 的 `cdecl` 及 InkVM 默认 C FFI 约定） |
| `"cdecl"` | 允许（须目标支持 `"cdecl"` 与 C 变参） | 仅 **x86-32** 目标（原生调用方清栈 `cdecl`）与 **Windows x86-64** 目标（遵循 Win64 标准 C 约定，在 Ink 类型系统中仍保持独立于 `"C"` 的 `FuncType` 规范身份）；非 Windows x86-64（SysV）、AArch64 / RISC-V 等非 x86 目标及 InkVM 均**不支持** |
| `"stdcall"` | **禁止**（所有目标报编译错误） | 仅 **x86-32** 目标（原生被调方清栈 `stdcall`）；Windows x86-64、Linux/macOS x86-64、AArch64 / RISC-V 及 InkVM 均**不支持** |
| `"fastcall"` | **禁止**（所有目标报编译错误） | 仅 **x86-32** 目标（原生寄存器 + 被调方清栈 `fastcall`）；Windows x86-64、Linux/macOS x86-64、AArch64 / RISC-V 及 InkVM 均**不支持** |
| `"vectorcall"` | **禁止**（所有目标报编译错误） | 仅 **Windows x86-32** 与 **Windows x86-64** 目标（原生向量寄存器传参约定）；非 Windows 目标、AArch64 / RISC-V 及 InkVM 均**不支持** |
- **禁止与 `comptime` 共存**：任何带 `#[abi(...)]` 的函数、方法或 `lambda` 均禁止同时标注 `comptime`（`comptime lambda` 亦禁止 `#[abi(...)]`）。
- **允许声明与表达式上下文**（对应 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context)）：
  - **顶层函数**：允许（外部导入原型或本模块指定 ABI 定义 / 回调）；
  - **复合类型与 `extend`**：仅允许标注在 `static` 方法上，禁止用于实例方法与 `__init__`；
  - **`interface`**：禁止标注 `#[abi(...)]`；
  - **局部函数 / `LambdaExpr` / `FuncType`**：允许用于无捕获回调与裸函数指针类型（局部函数恒禁止捕获；带非 Ink `#[abi(...)]` 的 `LambdaExpr` 严格禁止任何外部变量捕获，见 [`closure-fn-value`](04-calls-and-lifecycle.md#closure-fn-value)）。
- **非 Ink `#[abi(...)]` 签名边界**：所有带非 Ink `#[abi(...)]` 的函数声明、静态方法、局部函数、`LambdaExpr` 与 `FuncType`，其参数与返回类型均须满足 [`layout-repr-c`](#layout-repr-c) 的 **C ABI 签名边界**（返回类型允许为 `void`；禁止直接以定长数组 `array[T, N]` 或 0 字段空 `#[repr("C")]` 结构体作为按值形参或返回值），且**禁止使用引用类型 `&T` / `&const T` 与 `forward` 转发形参**（Ink 的 `&T` / `&const T` 属语言层引用，C ABI 传址统一使用显式 `*T` / `*const T`）。
- **`FuncType` 前置属性限制与类型等价判定**：
  - 前置 `Attribute*` 在内置属性中**仅允许 `#[abi(...)]`**，并允许目标包含 `MetaTarget.FuncType` 的自定义属性；**禁止** `#[inline]`、`#[cold]`（函数类型并无函数体，语义上仅适用于带体函数与 `LambdaExpr`，见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)）以及 `#[linkImport]`、`#[linkExport]`、`#[allow(...)]` 等声明级属性；
  - `FuncType` 的规范类型身份与类型等价判定（含 `type` 值 `==` 比较、赋值兼容性、重载决议与泛型单态化键）**仅由调用约定（`#[abi(...)]`，省略时为默认 Ink ABI）、参数列表（各参数类型，含 `&T` / `&const T` 引用类型）、是否含 C ABI 变参 `'...'` 以及返回类型决定**；即使在 `"C"` 与 `"cdecl"` 底层落到同一目标机器调用约定的平台上（如 x86-32 与 Windows x86-64），两者在类型系统中仍保留各自独立的规范身份（`#[abi("C")] func(i32) -> i32 != #[abi("cdecl")] func(i32) -> i32`）；挂载在 `FuncType` 上的自定义 `MetaTarget.FuncType` 属性仅作为该类型出现处的静态校验与元信息附着，**不参与函数类型身份与等价判定**（例如 `#[CustomAttr] func(i32) -> void == func(i32) -> void` 恒为 `true`）。
- **`LambdaExpr` 前置属性限制**：
  - 前置 `Attribute*` 在内置属性中允许 **`#[abi(...)]`、`#[inline]`、`#[cold]`、`#[noreturn]`**，并允许目标包含 `MetaTarget.Lambda` 的自定义属性（见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)），禁止挂载 `#[linkImport]`、`#[linkExport]`、`#[allow(...)]` 等声明级属性。

#### ffi-c-variadic

**C ABI 裸 `'...'` 变参调用约定限制、FFI 安全边界与默认参数提升** `[DONE]`

- **允许的调用约定与声明边界**：
  - 裸 `'...'` **严格仅允许**出现在以下 2 种形态的参数列表末尾，且前面**必须至少包含 1 个固定形参**（与 ISO C99/C11 保持一致，避免无固定锚点参数的变参歧义）：
    1. 标注了 `#[linkImport]` 的**无体顶层外部函数原型**（`func name(fixed: T, ...) -> R;`）；
    2. **`FuncType` 裸函数指针类型**（如 `#[abi("C")] func(*const u8, ...) -> i32`）；
  - **禁止在任何带函数体的 Ink 函数中定义 C ABI 变参 `'...'`**（含普通顶层带体函数与 `#[linkExport]` 导出函数；Ink 不提供 `va_list` 消费原语，Ink 侧变长参数统一使用泛型形参包 `args: Ts...`）；
  - 其 `#[abi(...)]` 仅限支持变参的调用方清栈 C 调用约定——**`"C"` 与 `"cdecl"`**，同时须当前编译目标支持该调用约定与 C 变参（不支持时直接报编译错误，不得静默忽略）；
  - **`"stdcall"`、`"fastcall"` 与 `"vectorcall"` 在所有目标平台上均禁止携带裸 `'...'` 变参**：无论在 x86-32 还是 Windows x86-64 上一律报编译错误，不得降级为告警或改写为默认调用约定；
  - 默认 Ink ABI 顶层函数禁止使用裸 `'...'`；复合类型 / `extend` / `interface` 方法（含 `static` 方法与 `__init__`）、局部函数（`LocalFuncDecl`）、`LambdaExpr`、`AttributeDecl` 与 `DecoratorDecl` 均在文法层由 `NormalParamList` / `LambdaParamList` 直接排除裸 `'...'`；同一签名内禁止同时使用 C ABI 裸 `'...'` 与泛型形参包（`args: Ts...`）；
  - C ABI 变参函数的所有固定形参及返回类型均须满足 [`layout-repr-c`](#layout-repr-c) 的 C ABI 签名边界（返回类型允许为 `void`，禁止直接传/返 `array[T, N]`、`IsNonMovable` 结构体与 0 字段空 `#[repr("C")]` 结构体）。
- **调用点实参约束（字面量、`null` 与 FFI 安全检查）**：
  - `'...'` 位置仅接受 **0 个或多个按值传递的位置实参**（禁止命名实参标签绑定 `'...'` 位；传入任何变参实参前须按常规规则完成全部固定形参绑定）；
  - 因 `'...'` 位置不存在期望形参类型：
    - 未定型整数表达式按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 默认定型为 **`i64`**（不按格式字符串猜测 C 32 位 `int`；若 C 端期望 32 位 `int`，须显式写作 `cast[i32](42)` 或传入 `i32` 值）；
    - 未定型浮点表达式按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 默认定型为 **`f64`**；
    - 裸 `null` 字面量无期望可空类型，**禁止**直接传入 `'...'`（须显式定型，例如 `cast[?*u8](null)`）；
    - 字符串字面量默认类型为 RAII 拥有型 `string`（非 FFI 安全），**禁止**直接传入 `'...'`（须显式传递以 `'\0'` 结尾的 C 字符串裸指针 `*const u8`）；
  - 定型后的每个可变实参均必须满足 [`layout-repr-c`](#layout-repr-c) 的 C ABI 按值参数边界（禁止传入 `void` 表达式、0 字段空 `#[repr("C")]` 结构体，或直接传入定长数组 `array[T, N]`；Ink 不执行 C 风格的数组→裸指针隐式退化，如需传地址须显式传入元素裸指针，如需按值传递须封装于 `#[repr("C")]` 结构体）。
- **C 变参默认参数提升（Default Argument Promotions）**：
  - 对齐 ISO C 变参默认参数提升规则，调用点传入 `'...'` 的每个合法实参均按当前目标平台 C `int` 位宽（主流 ILP32 / LP64 / LLP64 目标及 InkVM 均为 32 位 `i32`；目标查询见 [`arch-sema-target`](architecture.md#arch-sema-target)）执行以下 ABI 提升后再传递至底层调用：

| 变参实参源类型（定型后） | 提升后 C ABI 传递类型 | 提升规则说明 |
| :--- | :--- | :--- |
| `f32` | **`f64`** | IEEE 754 无损提升（对应 ISO C `float → double`） |
| `f64` | `f64` | 保持不变 |
| `i8`、`i16`（及窄于目标 C `int` 的有符号整型） | **目标 C `int`**（主流为 **`i32`**） | 符号扩展（sign-extend） |
| `bool`、`u8`、`u16`（及窄于目标 C `int` 的无符号整型） | **目标 C `int`**（主流为 **`i32`**；若目标 C `int` 无法容纳该类型全值域，则提升为目标 C `unsigned int`） | 零扩展（zero-extend；`bool` 按 `false → 0`、`true → 1`） |
| `i32`、`u32`、`i64`、`u64`、`isize`、`usize`、`char`（不窄于目标 C `int`） | 保持原类型 | 不提升，按原位宽与符号性传递（`char` 对应 32 位无符号 `u32`） |
| FFI 安全 `enum`（`#[tag(IntType)]` / `#[repr("C")]`） | 按其底层判别整型套用上述整型提升规则 | 例如 `#[tag(u8)]` 零扩展至 `i32`，`#[tag(i16)]` 符号扩展至 `i32`，`#[tag(u32)]` / `#[tag(i64)]` 保持原类型 |
| 非空 `#[repr("C")]` `struct` / `union` | 保持原类型 | 不做标量提升，按目标平台 C ABI 变参聚合体规则按值传递 |
| `*T`、`*const T`、`?*T`、`?*const T`、非 Ink `#[abi(...)]` 单槽裸函数指针（含可空形态） | 保持原类型 | 不提升，按目标 C ABI 指针宽度传递 |

- **与常规类型系统的边界隔离**：上述默认参数提升**仅发生在 C ABI 变参调用点 `'...'` 的底层封送边界**（降低细节见 [`arch-sema-target`](architecture.md#arch-sema-target)），不适用于 C ABI 函数的固定形参，也不放宽普通 Ink 代码中 [`conv-numeric-explicit`](02-types-and-conversions.md#conv-numeric-explicit) 禁止隐式数值转换的约束。

```ink
#[abi("C")]
#[linkImport("printf")]
func cPrintf(fmt: *const u8, ...) -> i32;           // OK: 目标支持 C 变参时合法

#if (target.backend == TargetBackend.AOT && target.os == TargetOS.Windows && target.arch == TargetArch.X86)
#[abi("stdcall")]
#[linkImport("GetStdHandle")]
func getStdHandle(nStdHandle: u32) -> ?*u8;         // OK: AOT Windows x86 非变参 stdcall
#else
#[abi("C")]
#[linkImport("GetStdHandle")]
func getStdHandle(nStdHandle: u32) -> ?*u8;         // OK: InkVM 或非 x86-32 目标显式选用平台默认 C ABI
#endif

// #[abi("vectorcall")] #[linkImport] func bad1(x: i32, ...) -> i32; // Error: vectorcall 禁止变参
// #[abi("stdcall")]    #[linkImport] func bad2(x: i32, ...) -> i32; // Error: stdcall 禁止变参（所有目标均报错）
// #[abi("fastcall")]   #[linkImport] func bad3(x: i32, ...) -> i32; // Error: fastcall 禁止变参（所有目标均报错）
// #[abi("unknown")]    #[linkImport] func bad4(x: i32) -> i32;      // Error: 非法 ABI 名称

func callVarargDemo(fmt: *const u8, b: bool, small: i8, half: f32) -> void {
    // b -> i32(zext), small -> i32(sext), half -> f64(fpext), cast[i32](42) -> i32, cast[?*u8](null) -> ?*u8
    _ = cPrintf(fmt, b, small, half, cast[i32](42), cast[?*u8](null));
    // _ = cPrintf(fmt, null);                      // Error: 裸 null 无期望可空类型，禁止直接传入 '...'
    // _ = cPrintf(fmt, "hello");                   // Error: string 为 RAII 拥有型非 FFI 安全类型
}
```

### ffi-link-symbol

**`#[linkImport]` / `#[linkExport]` 外部链接、符号名与不透明类型** `[DONE]`

- **Linkage 映射**：`#[linkImport]` 对应 `Linkage = import`，`#[linkExport]` 对应 `Linkage = export`，缺省为 `Linkage = none`。
- **符号名规则**：
  - 省略实参或显式传入 `null`（如 `#[linkImport]`、`#[linkImport(null)]`）时，默认使用声明本身的**非修饰标识符**作为外部链接符号名；
  - 显式给出编译期 `string` 实参（如 `#[linkImport("GetStdHandle")]` 或编译期拼接字符串）时，以该字符串作为外部链接符号名；显式传入空串 `""` 直接报编译错误（与 [`attr-model`](08-comptime-and-metaprog.md#attr-model) 一致）。
- **`#[linkImport]` 上下文与约束**（对应 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context)）：
  - 仅允许标注在**模块顶层非泛型、非 `comptime` 声明**上，复合类型成员、`extend`、`interface` 与局部块内一律禁止；
  - **导入函数**：配合无函数体原型 `func ...;`（模块顶层无体函数原型亦仅允许在带 `#[linkImport]` 时声明）；配合非 Ink `#[abi(...)]` 时参数与返回类型须满足 [`layout-repr-c`](#layout-repr-c) 的 C ABI 签名边界（返回类型允许为 `void`）；
  - **导入全局变量**：`#[linkImport] var/const` 必须省略初始化器（且是模块顶层唯一允许无初始化器的 `var` / `const` 声明）；用于 Ink 模块间链接时允许任意合法运行期类型，用于与 C 外部符号对接时支持包括非空定长数组 `array[T, N]` 与 `IsNonMovable` `#[repr("C")]` 结构体在内的 [`layout-repr-c`](#layout-repr-c) FFI 安全类型（对应 C `extern T sym[N]`）；
  - **FFI 不透明类型**：无体类型声明 `struct Name;` / `union Name;`（`TypeBody ::= ';'`）仅允许出现在模块顶层、**非泛型（禁止 `TemplateHeader`）**且标注 `#[linkImport]`（须省略符号名参数）或 `#[repr("C")]` 时，表示布局未知的 FFI 不完整不透明类型（带体 `struct`/`union` 禁止标注 `#[linkImport]`；普通空类型统一写作 `{ }`；不透明类型禁止写 `BaseClause`、`#[packed]`、`#[align]`、`#[nonmovable]` 与 `#[reflect]`）：
    - 仅允许用作 `*Name`、`*const Name`、`?*Name`、`?*const Name` 的目标类型（允许在 `extend Name` 中定义 `static` 辅助方法，或在 `extend *Name` / `extend *const Name` 中封装指针方法）；
    - **禁止**按值用作变量、形参、返回值、字段、数组/元组元素、构造引用 `&Name` / `&const Name`、声明 `extend Name` 实例方法、实现任何 `interface`、解引用 `*p`、类型化步进 `p.add(delta)`、`new Name(...)`、`delete p` 或直接构造实例。
- **`#[linkExport]` 上下文与约束**：
  - 仅允许标注在模块顶层**非泛型、非 `comptime`、带函数体的函数**以及模块顶层**非 `comptime` 运行期全局变量（`var` / `const`）**上（Ink 模块间导出全局变量允许任意运行期类型，面向 C FFI 导出时应选用 FFI 安全类型）；复合类型成员、`extend`、`interface`、局部块及泛型/`comptime` 声明一律禁止；
  - 同一链接单元内不同声明（含同名重载函数）产出相同导出符号名时直接报重复符号冲突错误（重载函数如需导出须显式指定不同字符串符号名，如 `#[linkExport("calc_i32")]`）；
  - 配合非 Ink `#[abi(...)]` 导出时，函数参数与返回类型须满足 [`layout-repr-c`](#layout-repr-c) 的 C ABI 签名边界（返回类型允许为 `void`）。
- **导入函数的函数值类型**：`#[linkImport]` 导入函数作为一等函数值使用时，其静态类型与对应 ABI 的普通函数完全一致（默认 Ink ABI 为 `func(...) -> R`，非 Ink ABI 为 `#[abi(...)] func(...) -> R`）。
- **互斥约束**：`#[linkImport]` 与 `#[linkExport]` 严格互斥；`#[linkImport]` 禁止与 `#[init]` 共存（见 [`basic-init-hook`](01-basic-concepts.md#basic-init-hook)）。

```ink
#[linkImport("ext_ink_fn")]
func extInkFn(x: i32) -> i32;                                    // OK: 默认 Ink ABI 外部导入函数

#[abi("C")]
#[linkImport("c_fn")]
func extCFn(x: i32) -> i32;                                      // OK: C ABI 外部导入函数

func linkImportFnValueDemo() -> i32 {
    const fInk: func(i32) -> i32 = extInkFn;                     // OK: 默认 Ink ABI 双槽函数值（env_ptr == null）
    const fC: #[abi("C")] func(i32) -> i32 = extCFn;             // OK: C ABI 单槽裸函数指针
    const fInferred = extInkFn;                                  // OK: 推导类型为 func(i32) -> i32
    return fInk(2) + fC(3) + fInferred(4);
}
```

---

## 3. AOT 原生引擎层与 InkVM 解释执行层的统一 ABI 与穿层边界

### ffi-aot-vm-boundary

**AOT 与 InkVM 共享内存布局、统一堆分配与零损耗穿层调用** `[DONE]`

Ink 面向“底层引擎 AOT 原生编译 + 上层 Gameplay 逻辑 InkVM 解释执行与热重载”的一体化架构，确保同一套 Ink 类型与对象在 AOT 与 InkVM 之间无损互通，无需传统双语言架构（如 C++ + Lua/Python）的跨界封送、代理对象或双内存管理运行时桥接：

- **目标平台与执行后端解耦、同一套内存表示与零封送（Zero-Marshaling）数据共享**：
  - 在目标描述模型中，**目标平台（`target.os`、`target.arch`、指针位宽、字节序与标量对齐）**与**执行后端（`target.backend`：`TargetBackend.AOT` vs `TargetBackend.InkVM`，见 [`ct-preprocess-cond`](08-comptime-and-metaprog.md#ct-preprocess-cond) 与 [`arch-sema-target`](architecture.md#arch-sema-target)）**严格正交解耦——同一宿主/目标下，AOT 模块与 InkVM 模块共享相同的 `target.os` / `target.arch` 与 `#if` 平台裁剪结果，并对所有 Ink 类型采用**完全一致的二进制内存布局**：
    1. 所有内联值类型（内置标量、`struct`、`class`、`enum`、`union`、`array`、`tuple`、`?T`）；
    2. 所有拥有型 RAII 句柄与 `.rodata` 元数据布局（`string`、`RuntimeTypeInfo` 及标准库智能指针 `struct`）；
    3. 所有视图、引用、原生指针与双槽胖指针（`slice[T]` / `mut_slice[T]`、`*T` / `*const T`、`&T` / `&const T`、`*Interface` / `*const Interface`、`&Interface` / `&const Interface`、默认 Ink ABI `func(...) -> R` `{fn_ptr, env_ptr}`）；
  - 跨 AOT ↔ InkVM 边界传递上述值类型、视图、指针、存在类型与闭包时，直接按原位内存布局传参、零拷贝借用或经 `move` 转移所有权，**零序列化、零封送拷贝、零代理包装对象**。
  - **InkVM 只读段与虚表地址稳定性契约**：为保证 AOT 侧长期持有的 InkVM 字符串字面量、`vptr`、`vtable_ptr`、`RuntimeTypeInfo` 与函数/闭包 `fn_ptr` 在后续动态加载其他 InkVM 模块时不因段扩容搬迁变为悬垂指针，InkVM 装载器的只读数据段、虚表与代码段须采用按模块分块独立不可搬迁页（或稳定虚拟地址预留），仅允许在宿主安全点卸载对应模块时回收其页面。
- **单一共享进程堆分配器（含 `#[globalAllocator]`）与跨层 `new` / `delete` / RAII 析构**：
  - AOT 模块与 InkVM 解释器共享同一进程堆分配器（当程序通过 [`#[globalAllocator]`](03-memory-and-ownership.md#mem-new-delete) 注册了唯一进程级全局分配器时，AOT 与 InkVM 统一路由至该分配器）及统一的虚析构 / 类型擦除析构释放槽协议（`delete` 对 `*Base` 经虚表析构槽、对 `*Interface` 经 `.rodata` 虚表释放槽、带捕获 `func(...) -> R` 经环境析构桩、`string` 经统一堆释放）；
  - InkVM 中通过 `new` / `std.core.allocArray` 分配的堆对象（`*T`、`*Base`、`*Interface`、`mut_slice[T]`）、`string`、带捕获闭包或库智能指针可直接交由 AOT 引擎场景树持有，并由 AOT 侧执行 `delete` / `freeArray` 或确定性 `__deinit__` 归还同一进程分配器；反之 AOT 分配的对象亦可在 InkVM 中直接访问与销毁，零跨堆所有权孤岛。
- **跨层调用与动态多态边界**：
  - **具体非泛型签名直通与封闭静态接口表**：直接跨越 AOT ↔ InkVM 动态加载 / 热重载边界导出的函数与接口方法须为具体非泛型签名，并使用默认 Ink ABI 或平台 `"C"` ABI（泛型模板在各自编译 / 加载期依据元数据 `.inkmeta` 单态化）；运行期开放动态多态通过 `class` 虚表（`&Base` / `&const Base` / `*Base` / `*const Base`）、封闭式运行期 `interface` 存在类型（`&Interface` / `&const Interface` / `*Interface` / `*const Interface`，见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)）以及默认 Ink ABI `func(...) -> R` 胖指针完成；由于所有接口实现封闭于类型主定义，跨 AOT ↔ InkVM 边界的 `is`、`dynCast` 与 `checkCast`（含跨接口转型）直接经静态只读封闭接口表完成，无需全局动态一致性注册表；
  - **统一调用适配桩与热重载管理**：`class` / `interface` 虚表槽位（含虚析构与类型擦除释放槽）与默认 Ink ABI `func(...) -> R` 的 `fn_ptr` 槽位在底层通过轻量统一调用桩（trampoline，见 [`arch-sema-hir-hooks`](architecture.md#arch-sema-hir-hooks)）屏蔽 AOT 机器码与 InkVM 字节码的调用差异；InkVM 模块热重载由宿主在安全点协调析构旧模块持有状态后再替换字节码函数入口表。
