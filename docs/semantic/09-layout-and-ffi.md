# 09. 内存布局、FFI 与 AOT / InkVM 穿层边界 `[DONE]`

本册定义 `struct` / `enum` 默认布局自由度、`#[repr("C")]`、`#[packed]` 与 `#[tag(IntType)]` 的内存布局契约、FFI 安全类型与有效位型边界、`#[abi(...)]` 调用约定与 C ABI 变参规则、`#[linkImport]` / `#[linkExport]` 外部链接符号与 `unsafe` 边界，以及 AOT 原生引擎层与 InkVM 解释执行层的统一 ABI 与零损耗穿层契约。

- **前置参考**：[02-types-and-conversions.md](02-types-and-conversions.md)（`void`、不透明对象指针与枚举判别值）、[03-memory-and-ownership.md](03-memory-and-ownership.md)（非移动精确增量 GC、`GcCleanup`、`unsafe` 安全边界、`unmanaged` 与 `union` POD）、[04-calls-and-lifecycle.md](04-calls-and-lifecycle.md)（非 Ink `#[abi(...)]` 单槽裸函数指针）、[06-oop-and-interfaces.md](06-oop-and-interfaces.md)（值类型无 vptr 与 `Box[T]` 显式装箱）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`Attribute`、`TopLevelTypeDecl`、`StructDeclCore`、`UnionDeclCore`、`EnumDeclCore`、`EnumCaseDecl`、`TypeBody`、`FuncDecl`、`ParamList`）

---

## 1. 内存布局规则

### layout-pointer-abi

**指针、函数值与存在类型的目标 ABI 槽位与 GC 追踪契约** `[DONE]`

所有指针类与胖指针类内置表示的**槽位宽度与对齐均由编译目标 ABI 决定**（通过 [`arch-sema-target`](architecture.md#arch-sema-target) 查询目标数据指针与函数指针的大小和对齐，**不得**在语言规范或前端布局中硬编码 8 字节 / 16 字节；例如主流扁平 64 位目标及当前 InkVM 后端下数据指针与函数指针均为 8 字节、双槽胖指针为 16 字节，主流扁平 32 位目标如 ILP32 下为 4 字节、双槽胖指针为 8 字节）：

| 类型 | 槽位构成 | 宽度与对齐（目标 ABI） | GC 追踪槽 | FFI 安全 |
| :--- | :--- | :--- | :--- | :--- |
| `ptr[T]`、`const_ptr[T]`、`?ptr[T]`、`?const_ptr[T]` | 单槽 `{raw_ptr}`（1 个数据指针槽） | 目标 C ABI 数据指针大小与对齐（可空形态采用零值空指针表示） | 无（GC 忽略） | 当 `T` 为 FFI 安全类型或 FFI 不透明类型时是 |
| `class` 引用（含 `?MyClass`） | 单槽 `{obj_ptr}`（1 个数据指针槽） | 目标数据指针大小与对齐（可空形态采用零值空指针表示） | **`obj_ptr`**（强引用；非移动 GC 存活期地址固定） | 否 |
| `string`（含 `?string`） | 单槽 `{obj_ptr}`（1 个数据指针槽；指向不可变 UTF-8 对象 `[Header \| len \| utf8_bytes... \| '\0']`，零内部指针） | 目标数据指针大小与对齐（可空形态采用零值空指针表示） | **`obj_ptr`**（强引用；非移动 GC 存活期地址固定；`.rodata` 静态字面量与 `comptime` 物化串带静态只读对象头，GC 跳过回收） | 否 |
| 非 Ink `#[abi(...)]` 函数类型（含安全、`unsafe` 及可空形态 `?#[abi(...)] (unsafe)? func(...) -> R`） | 单槽 `{fn_ptr}`（1 个函数指针槽） | 目标 C ABI 函数指针大小与对齐（可空形态采用零值空指针表示） | 无（非 GC 代码指针） | 当参数与返回类型均满足 [`layout-repr-c`](#layout-repr-c) 的 C ABI 签名边界（返回类型允许为 `void`）时是 |
| 默认 Ink ABI `func(...) -> R` / `unsafe func(...) -> R` | 双槽 `{fn_ptr, env_ptr}`（1 个函数指针槽 + 1 个数据指针槽；安全与 `unsafe` 函数类型共享相同物理布局） | 按目标 ABI 排布的双槽复合布局 | **仅 `env_ptr`**（可空 GC 闭包环境指针，无捕获 `lambda`、自由函数、`static` 方法与局部函数为 `null`）；`fn_ptr` 为非 GC 代码 / 适配桩指针，不追踪 | 否 |
| 运行期存在类型 `interface` | 双槽 `{data_ptr, vtable_ptr}`（2 个数据指针槽） | 按目标 ABI 排布的双槽复合布局 | **仅 `data_ptr`**（非空 GC 托管 `class` 或 `Box[T]` 对象引用）；`vtable_ptr` 指向 `.rodata` 静态虚表，不追踪 | 否 |
| `slice[T]`、`mut_slice[T]` | 双槽 `{ptr, len}`（1 个数据指针槽 + 1 个 `usize` 槽；`len == 0` 空切片规范表示为 `{null, 0}`，`unsafe` 方法 `asPtr()` / `asMutPtr()` 仅当 `isUnmanaged(T)` 为 `true` 时可用，分别返回 `?const_ptr[T]` / `?ptr[T]` 并在 `len == 0` 时返回 `null`） | 按目标 ABI 排布的双槽复合布局 | **`ptr`（仅栈上托管内部指针）**（`IsStackOnly`，不出现在堆对象 TypeMap 中，由 StackMap 只读追踪；保活规则见 [`mem-quadrant`](03-memory-and-ownership.md#mem-quadrant) 第 3 条，非托管降格边界见 [`escape-slice-raw-ptr`](03-memory-and-ownership.md#escape-slice-raw-ptr)；`len` 不追踪） | 否 |
| `RuntimeTypeInfo`、`?RuntimeTypeInfo` | 单槽 `{rtti_ptr}`（指向 `.rodata` 静态类型元数据表的不可变安全句柄；可空形态采用零值空指针表示） | 目标数据指针大小与对齐 | 无（静态 `.rodata` 元数据，GC 忽略） | 否 |
| `GcCleanupToken`、`?GcCleanupToken` | 单槽不透明句柄（绑定至运行时 `GcCleanup` 清理条目，属 `unmanaged`，见 [`mem-gc-cleanup`](03-memory-and-ownership.md#mem-gc-cleanup)） | 目标指针等宽大小与对齐 | 无（不构成目标对象强引用，GC 忽略） | 否 |

- **非移动精确增量 GC 槽位与写屏障契约**：编译器生成 StackMap / TypeMap 时，对双槽胖指针仅登记表中标明的 GC 追踪槽（`interface` 仅登记 `data_ptr`，默认 Ink ABI `func(...) -> R` / `unsafe func(...) -> R` 仅登记可空 `env_ptr`，`slice[T]` / `mut_slice[T]` 仅在 StackMap 中将 `ptr` 登记为托管内部指针，同栈上 `ref` / `const ref` 形参、`comptime for` 的 `ref` / `const ref` 别名与 `[ref]` / `[const ref]` 闭包捕获槽），禁止将 `vtable_ptr`、`fn_ptr`、`len`、`rtti_ptr` 或 `GcCleanupToken` 作为 GC 堆指针扫描，并禁止在堆对象 TypeMap 中出现 `IsStackOnly` 内部指针槽。非移动精确增量 GC 对全部槽位执行只读增量三色标记，永不搬迁对象或改写槽位地址，同时由 AOT 与 InkVM 后端在对堆对象 GC 指针槽写入时共同维护增量写屏障（Write Barrier），确保帧内可控分片停顿与零 Pin 开销。

### layout-struct-default

**默认 `struct` 内存布局** `[DONE]`

- 未标注 `#[repr("C")]` 或 `#[packed]` 的普通 `struct`，保留编译器布局优化自由（可按声明序排布或重排字段以减少对齐填充）。
- 所有 `struct` 均无隐藏虚表指针（无 vptr，见 [`value-no-inherit`](06-oop-and-interfaces.md#value-no-inherit)）。

### layout-repr-c

**`#[repr("C")]` 布局与 FFI 安全类型边界** `[DONE]`

- 标注 `#[repr("C")]` 的 `struct` 严格按**字段声明顺序**以及目标平台 C ABI 的标量对齐与尾部填充规则排布（内部目标查询接口见 [`arch-sema-target`](architecture.md#arch-sema-target)）；0 字段的空 `#[repr("C")] struct Empty {}` 禁止直接用作 C ABI 按值参数或返回值（C 标准不支持空结构体 ABI，FFI 不透明句柄统一使用不透明类型配合 `?ptr[Opaque]`）。
- 标注 `#[repr("C")]` 的带体 `union` 严格按目标平台 C ABI `union` 规则排布（全部字段位于偏移 `0`，整体对齐取各字段对齐最大值，大小为最大字段尺寸向上对齐），且要求在满足 [`mem-union-pod`](03-memory-and-ownership.md#mem-union-pod) 底层 POD 字段准入的前提下全部字段为 FFI 安全类型，满足时整体属于 FFI 安全类型（未标注 `#[repr("C")]` 的普通 `union` 虽满足 `mem-union-pod`，但不保证 C ABI 布局，非 FFI 安全）。
- `#[repr("C")]` 结构体 / 联合体及 FFI 外部边界**禁止包含非 FFI 安全类型**，例如：
  - GC 托管 `class` 与 `string`（FFI 文本边界显式传递 `const_ptr[u8]` 与长度，或经静态字面量 / 显式 C 字符串指针传递）；
  - 运行期存在类型 `interface`（[`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)）；
  - `slice[T]` / `mut_slice[T]` 与匿名元组 `tuple[...]`（元组保留编译器布局自由）；
  - `Weak[T]` / `GcRoot[T]`、`GcCleanupToken` 与 `RuntimeTypeInfo`；
  - 默认 Ink ABI 的双槽胖函数指针 `func(...) -> R`（FFI 回调须使用带非 Ink `#[abi(...)]` 的单槽纯裸函数指针，宽度与对齐严格遵循目标 C ABI，见 [`layout-pointer-abi`](#layout-pointer-abi) 与 [`closure-fn-value`](04-calls-and-lifecycle.md#closure-fn-value)）。
- **FFI 安全类型清单**：
  - 全部内置定宽与指针等宽整型（`i8`–`u64`、`isize`、`usize`）、`f32`、`f64`、`bool`（对应 C `_Bool` 1 字节）、`char`（对应 C `uint32_t` 4 字节 Unicode 标量值）；其中 `bool`、`char` 与下述非空指针、枚举均属于具受限有效位型的 FFI 安全类型，须严格遵守 [`layout-ffi-validity`](#layout-ffi-validity) 有效位型契约；
  - 元素类型为 FFI 安全类型的非空定长数组 `array[T, N]`（`N > 0`，连续排布对应 C `T[N]`；仅限内存布局、指针目标与外部全局变量等位置，**禁止**直接用作 C ABI 按值形参、返回值或变参实参，见下方位置边界规则）；
  - `ptr[T]`、`const_ptr[T]`、`?ptr[T]`、`?const_ptr[T]`，当 `T` 为 FFI 安全类型（含 `array[U, N]`，对应 C `U (*)[N]`）或 FFI 不透明类型（例如 `#[linkImport] struct Opaque;` 配合 `?ptr[Opaque]`，见 [`type-void`](02-types-and-conversions.md#type-void)）；
  - 参数与返回类型均满足本节 **C ABI 签名边界**（返回类型允许为 `void`）的非 Ink `#[abi(...)]` 裸函数指针及其可空形态（见 [`layout-pointer-abi`](#layout-pointer-abi)）；
  - 全部字段为 FFI 安全类型的非空 `#[repr("C")]` `struct` / `union`（含 `#[repr("C"), packed]`），以及满足 [`layout-enum-tag`](#layout-enum-tag) 契约的非空（至少包含 1 个变体）`#[repr("C")]` / `#[tag(IntType)]` 枚举。
- **定长数组 `array[T, N]` 与 C ABI 签名位置边界**：
  - C 语言中数组不是可直接在函数签名按值传返的一等类型（C 函数形参中的 `T[N]` 会按语言规则退化为指针 `T*`，且 C 语法与各平台 C ABI 均禁止函数直接返回数组），而 Ink 明确**不执行** C 风格的数组→裸指针隐式退化；因此 `array[T, N]` 的 FFI 合法性须严格按使用位置区分。非 Ink `#[abi(...)]` 函数 / `FuncType` / `LambdaExpr` 的 **C ABI 签名边界**要求全部参数与返回类型在满足上述 FFI 安全类型的同时，额外排除裸定长数组 `array[T, N]` 与 0 字段空 `#[repr("C")]` 结构体（返回类型允许为 `void`）：

| 使用位置 | 规则 |
| :--- | :--- |
| `#[repr("C")]` `struct` / `union` 字段、含载荷 `#[repr("C")]` `enum` 载荷、多维数组元素 | **允许**非空定长数组 `array[T, N]`（`N > 0`，连续排布对应 C `T[N]`） |
| 指针目标类型（`ptr[array[T, N]]` / `const_ptr[array[T, N]]` 及其可空形态）与导入 / 导出全局变量 | **允许**（分别对应 C `T (*)[N]` 单槽数据指针与外部数组符号 `extern T sym[N]`） |
| 包含数组的非空 `#[repr("C")]` `struct` / `union` / 含载荷 `enum` | **允许**直接用作 C ABI 按值形参、返回值与变参实参，按目标平台 C 聚合体（aggregate）ABI 处理 |
| C ABI 直接按值形参（含 C 变参 `'...'` 实参） | **禁止**直接使用 `array[T, N]`（不执行隐式指针退化；传地址须显式写 `ptr[T]` / `const_ptr[T]` 或 `ptr[array[T, N]]`，按值传递须封装于 `#[repr("C")]` 结构体） |
| C ABI 直接返回值 | **禁止**直接返回 `array[T, N]`（C 语言与 C ABI 均不支持函数直接返回数组；按值返回须封装于 `#[repr("C")]` 结构体，或改用调用方传入的输出指针参数） |

```ink
#[repr("C")]
struct Int4 {
    var data: array[i32, 4];                             // OK: C 布局结构体字段允许定长数组
}

#[abi("C")] #[linkImport] unsafe func readPtr(a: const_ptr[i32]) -> i32;               // OK: 对应 C `int readPtr(const int a[4])`
#[abi("C")] #[linkImport] unsafe func readArrPtr(a: const_ptr[array[i32, 4]]) -> i32;  // OK: 对应 C `int readArrPtr(const int (*a)[4])`
#[abi("C")] #[linkImport] unsafe func readStruct(s: Int4) -> i32;                      // OK: 按目标 C 聚合体 ABI 传值
#[abi("C")] #[linkImport] unsafe func createStruct() -> Int4;                          // OK: 按目标 C 聚合体 ABI 返回
// #[abi("C")] #[linkImport] unsafe func badParam(a: array[i32, 4]) -> i32;            // Error: C ABI 按值形参禁止裸定长数组
// #[abi("C")] #[linkImport] unsafe func badReturn() -> array[i32, 4];                 // Error: C ABI 返回值禁止直接返回数组
```

### layout-packed

**`#[packed]` 布局与未对齐访存防护** `[DONE]`

- `#[packed]` 仅允许标注在 `struct` 与 `union` 上（禁止标注在 `class` / `enum` / `interface` 上），将字段对齐压至 1 字节；支持与 `#[repr("C")]` 正交组合（`#[repr("C"), packed]` 按声明序 1 字节紧密排布，满足字段 FFI 安全时整体为 FFI 安全类型）。
- **未对齐左值（Packed Place）的嵌套传播与解引用重置**：
  - **触发点**：对任意 `#[packed]` `struct` / `union` 左值访问其字段 `e.field`（含经 `ptr[P]` / `const_ptr[P]` 自动解引用访问字段）即进入**未对齐左值**状态（`#[packed]` 类型整体本身对齐为 1 字节，对其整体取 `&p`、绑定 `ref P` 或调用 `P` 自身的 `ref self` / `const ref self` 方法仍合法，限制仅自进入其字段起触发）；
  - **沿内联投影传播**：若基左值 `e` 已处于未对齐左值状态，则括号分组 `(e)` 以及所有**内联成员投影**——内嵌 `struct` / `union` 字段 `e.field`、元组元素 `e.0`、定长数组下标 `e[i]` 及编译期成员投影 `e.$(name)`——均**继承**未对齐左值状态（例如 `#[packed]` 结构以 `u8` 开头后接 `xs: array[i32, 2]` 或 `inner: Inner` 时，`p.xs`、`p.xs[0]`、`p.inner.a` 均属未对齐左值）；
  - **经独立指针 / 引用 / 切片跳转时重置**：读取字段值本身并跳转到独立目标存储的操作，按新目标重新判定对齐状态，**不再继承外层未对齐状态**：
    1. 显式解引用 `ptr[T]` / `const_ptr[T]`（`*e`）或单层自动解引用目标成员访问（`e.member` / `e.0`，及可空指针 `e?.method(...)`）：读取指针值本身由编译器生成未对齐加载，解引用后按目标类型 `T` 正常对齐重新判定（若 `T` 本身亦为 `#[packed]` 且继续访问其字段，则自该字段起重新进入未对齐状态）；
    2. 通过 `class` 引用字段访问实例成员（`e.member`）：加载对象引用后跳转至 GC 堆上的对齐对象，重置未对齐状态；
    3. 通过 `slice[T]` / `mut_slice[T]` 字段下标访问元素（`e[i]`）：加载切片 `{ptr, len}` 后跳转至独立底层缓冲区，重置未对齐状态；
    - 注意：对上述指针 / `class` / 切片字段**槽位本身**取址或引用借用（如 `&p.rawPtr`）仍属直接操作未对齐字段，严格禁止。
- 为防止硬件未对齐访存导致未定义行为，**禁止**对任意未对齐左值（`#[packed]` 类型字段及其内联嵌套成员）执行以下操作：
  1. 绑定至可写 `ref` 形参、直接取地址绑定至 `const ref` 形参、作为 `comptime for` 的 `ref` / `const ref` 别名源，或直接在其上调用 `ref self` / `const ref self` 实例方法（含可空 `#[packed]` 值经 `?.` 访问其内联字段再原地调用 `ref self` / `const ref self` 方法，如 `p.packedField.method()`、`p.xs[0].method()`、`optPacked?.inner.method()`，须先按值拷贝到对齐局部临时后再调用；见 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)、[`call-param-const-ref`](04-calls-and-lifecycle.md#call-param-const-ref)、[`op-optional-chain`](05-expressions-and-flow.md#op-optional-chain) 与 [`ct-for`](08-comptime-and-metaprog.md#ct-for)）；
  2. 通过 `&` 取 `ptr[T]` / `const_ptr[T]` 指针（如 `&p.xs`、`&p.xs[0]`、`&p.inner.a`；见 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)）；
  3. 将其数组成员隐式转换为 `slice[T]` / `mut_slice[T]` 或对其执行 `Range` 切片（如 `p.xs[0..2]`；见 [`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr) 与 [`op-indexing-slicing`](05-expressions-and-flow.md#op-indexing-slicing)）；
  4. 对其执行按引用闭包捕获 `[ref]` / `[const ref]`（如 `[ref x = p.xs[0]]`；见 [`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref)）。

```ink
struct Inner { var a: i32; }

#[packed]
struct Packed {
    var tag: u8;
    var xs: array[i32, 2];
    var inner: Inner;
    var raw: ptr[Inner];
}

func packedPlaceDemo(buf: ptr[Inner]) -> void {
    var p = Packed(tag = 0, xs = [1, 2], inner = Inner(a = 3), raw = buf);
    const pp: ptr[Packed] = unsafe(&p);            // OK: 局部 Packed 整体对齐为 1 字节
    const x: i32 = p.xs[0];                        // OK: 按值读取由编译器执行未对齐加载
    const ok: ptr[i32] = unsafe(&(*p.raw).a);      // OK: 解引用独立 ptr[Inner] 后重置对齐状态（等价于 unsafe(&p.raw.a)）
    // const bad1 = unsafe(&p.xs[0]);              // Error: layout-packed（沿数组下标传播未对齐状态）
    // const bad2 = unsafe(&p.inner.a);            // Error: layout-packed（沿内嵌 struct 字段传播未对齐状态）
    // const bad3 = unsafe(&p.raw);                // Error: layout-packed（取 raw 字段槽位自身地址仍未对齐）
    // const bad4 = unsafe(&(*pp).xs[0]);          // Error: layout-packed（解引用 ptr[Packed] 后进入其字段重新触发）
    _ = (pp, x, ok);
}
```

### layout-enum-tag

**`#[tag(IntType)]`、`enum` 布局与 `#[repr("C")]` 正交组合** `[DONE]`

`#[repr("C")]` 保持纯 C ABI 布局职责，枚举底层判别值的精确整数类型由独立内置属性 `#[tag(IntType)]`（硬保留的内置属性，见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved) 与 [`attr-model`](08-comptime-and-metaprog.md#attr-model)）表达，两者正交组合：

- **`#[tag(IntType)]` 声明约束**：
  - 仅允许标注在 `enum` 声明上（`target = MetaTarget.Enum`，`repeatable = false`；禁止标注在 `struct` / `class` / `union` 或其他声明上）；
  - 接受且仅接受 **1 个编译期 `type` 位置实参**，该类型必须为内置整数类型之一（`i8`、`i16`、`i32`、`i64`、`u8`、`u16`、`u32`、`u64`、`isize`、`usize`；非整型或非 `type` 实参直接报编译错误）；
  - 同时决定该枚举的判别值定型与范围校验类型（见 [`type-enum-discriminant`](02-types-and-conversions.md#type-enum-discriminant)）以及物理 tag 槽位的整数表示。
- **四种布局组合契约（统一保留物理 tag 槽位，禁止 niche 消除与判别值重映射）**：
  - 除不可构造的 0 变体空枚举外，全部 `enum`（无论是否标注 `#[tag]` 或 `#[repr("C")]`）均**统一保留独立的物理 tag 槽位**，并直接存储当前活跃变体的**已声明判别值**（**禁止**利用载荷无效位做 niche 消除，亦**禁止**将判别值重映射为其他内部序号），从而与 [`type-enum-discriminant`](02-types-and-conversions.md#type-enum-discriminant) 及 [`layout-ffi-validity`](#layout-ffi-validity) 的物理 tag 有效位型契约严格统一；
  1. **无 `#[tag]` 且无 `#[repr("C")]`**（默认）：保留独立物理 tag 槽位（仅允许编译器选取能容纳全部已声明判别值的最小内置整型作为物理 tag 宽度，禁止 niche 消除或判别值重映射）；含载荷 `enum` 允许编译器自由排布 tag 与载荷区域及重排各变体载荷字段以减少对齐填充，不属于 FFI 安全类型；
  2. **仅 `#[tag(IntType)]`**：
     - **非空纯无载荷 `enum`**（至少包含 1 个变体）：内存大小、对齐与 ABI 表示严格等同于 `IntType`，**属于 FFI 安全类型**；
     - **含载荷 `enum`**：固定物理 tag 槽位为 `IntType` 及其值域并直接存储声明判别值（禁止 niche 消除），仅 tag 与载荷区域排布及各载荷变体内部字段顺序保留编译器布局优化自由，不属于 FFI 安全类型；
  3. **仅 `#[repr("C")]`**：
     - 物理 tag 默认采用目标平台 C ABI 的 `enum` 默认整数表示（通过 [`arch-sema-target`](architecture.md#arch-sema-target) 查询，主流目标对应 C `int`；若判别值超出该类型范围则直接报编译错误，须配合 `#[tag(IntType)]` 显式扩宽）；
     - **非空纯无载荷 `enum`**（至少包含 1 个变体）：严格按 C ABI 枚举布局排布，**属于 FFI 安全类型**；
     - **非空含载荷 `enum`**（至少包含 1 个变体）：严格按 C ABI tagged-union `{ tag, union { Payload_0, Payload_1, ... } }` 排布（每个非空载荷变体内部字段按声明序遵循 C ABI 对齐与填充；0 字段的 0 元位置载荷变体 `case Invoke();` 不占 `union` 成员，若全部载荷变体均无字段则按单字段 C 结构体 `{ tag }` 排布），要求全部载荷字段类型均为 [`layout-repr-c`](#layout-repr-c) 允许的 FFI 安全类型，满足时整体**属于 FFI 安全类型**；
  4. **`#[repr("C"), tag(IntType)]`（正交组合）**：同时固定物理 tag 为 `IntType` 并采用上述 C ABI 布局规则（对非空纯无载荷与全部载荷均 FFI 安全的非空含载荷枚举均**属于 FFI 安全类型**）。
- **0 变体空枚举与封闭有效判别值边界**：
  - **0 变体空枚举（`enum Empty {}`）不属于 FFI 安全类型**：0 变体空枚举不含任何合法判别值（不可构造，见 [`type-enum-discriminant`](02-types-and-conversions.md#type-enum-discriminant)），即使标注 `#[tag(IntType)]` 或 `#[repr("C")]`（其中 `#[tag(IntType)]` 仍可固定 Ink 内部物理 tag 宽度），亦**禁止**用作 C ABI 函数签名、导入 / 导出全局变量、`#[repr("C")]` 复合类型字段 / 载荷或 FFI 指针目标；同理，若含载荷 `#[repr("C")]` 枚举的任意载荷字段非 FFI 安全（含直接或间接包含空枚举），整体亦不属于 FFI 安全类型；
  - **封闭有效判别值契约**：上述 FFI 安全 `enum` 仅保证物理布局与 ABI 表示一致，**不放宽** Ink 枚举的封闭值域与 [`match-exhaustiveness`](05-expressions-and-flow.md#match-exhaustiveness) 不变量；跨 FFI 或裸指针边界传入 / 读出未声明判别值或非法活跃载荷位模式一律遵循 [`layout-ffi-validity`](#layout-ffi-validity) 属外部违约导致的未定义行为（UB）。

```ink
#[tag(u8)]
enum Status { case Ok = 0, Err = 1; }                   // 1 字节 u8 布局，FFI 安全

#[repr("C"), tag(u16)]
enum CEvent {
    case Quit = 0;
    case Resize(w: u32, h: u32) = 1;                    // C ABI { u16 tag; union { struct { u32 w, h; }; }; }，FFI 安全
}
```

### layout-ffi-validity

**FFI 与裸指针边界的受限有效位型契约（Validity Invariants）** `[DONE]`

布局兼容（[`layout-repr-c`](#layout-repr-c)、[`layout-enum-tag`](#layout-enum-tag)）仅承诺二进制内存排布一致，**不放宽** Ink 类型系统的有效位型不变量（与 [`mem-union-pod`](03-memory-and-ownership.md#mem-union-pod) 及 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract) 共用同一套受限有效位型模型）：

- **受限有效位型清单**：
  1. **`bool`**：单字节位模式必须严格为 `0x00`（`false`）或 `0x01`（`true`）；
  2. **`char`**：32 位无符号码点必须为合法 Unicode 标量值（`0x0000..=0xD7FF` 或 `0xE000..=0x10FFFF`，排除代理项码点与 `> 0x10FFFF`）；
  3. **非空原生指针与非空非 Ink `#[abi(...)]` 裸函数指针**（`ptr[T]`、`const_ptr[T]`、`#[abi(...)] func(...) -> R`）：槽位值不得为零值空指针 `0`（单层可空形态 `?ptr[T]`、`?const_ptr[T]`、`?#[abi(...)] func(...) -> R` 允许 `0` 表示 `null`）；
  4. **封闭 `enum`（纯无载荷与含载荷）**：物理 tag 槽位的值必须严格等于该 `enum` 某一个**已声明变体的判别值**（语言**不允许** `enum` 携带未声明的“未知判别值”）；若为含载荷 `enum`（含 `#[repr("C")]` tagged-union），**当前活跃变体的载荷字段**须继续按下方规则递归满足各自类型的有效位型（非活跃变体区域与对齐填充字节不作要求）。
- **递归嵌套覆盖规则**：
  - 上述有效位型不变量对复合类型**按值递归生效**：
    - `#[repr("C")] struct`（含 `#[repr("C"), packed]`）的每个字段（Ink 内部经 `ptrCast` / 裸指针读取普通 `unmanaged` `struct` 或 `tuple` 时同适用其各字段 / 元素）；
    - 定长数组 `array[T, N]` 的每个元素（含多维数组与内嵌于结构体 / 载荷中的数组）；
    - 含载荷 `enum`（FFI 边界为 `#[repr("C")]` tagged-union）中**当前活跃变体**的每个载荷字段（含多层嵌套的 `enum`、`struct` 与数组；Ink 内部经 `ptrCast` 读取非裸指针 `?T` 时同要求可空标签有效且非空时内层值递归有效）。
  - **`union` 与指针目标的判定时机**：
    - `union`（FFI 边界为 `#[repr("C")] union`）无运行期判别位（且按 [`mem-union-pod`](03-memory-and-ownership.md#mem-union-pod) 禁止直接或间接包含 `enum`），按值跨边界传递时不要求全部重叠字段同时满足各自有效位型，但在运行期实际读取某一字段 `u.f` 时，偏移 `[0, sizeof(TypeOf(f)))` 处的底层字节必须满足 `TypeOf(f)` 的递归有效位型；
    - 传递 `ptr[T]` / `const_ptr[T]` / `?ptr[T]` / `?const_ptr[T]`（含结构体 / 数组中嵌套的指针字段）时，指针槽位本身仅校验上述指针非空规则（允许将指向未初始化缓冲区的 `ptr[T]` 作为输出参数传给外部写入）；当通过解引用 `*p` 或成员访问读取 `T` 的值时，目标存储中的字节必须满足 `T` 的递归有效位型。
- **适用边界与违约语义（外部违约属 UB）**：
  - 本契约统一覆盖全部外部数据与低层内存读入路径：`#[linkImport]` 外部函数返回值、外部代码经由输出指针写入后被 Ink 读取的内存、`#[linkExport]` 导出函数与非 Ink `#[abi(...)]` 回调被外部调用方传入的实参、`#[linkImport]` 或被外部修改的全局变量读取，以及 Ink 内部经 [`conv-explicit-cast`](02-types-and-conversions.md#conv-explicit-cast) 的 `ptrCast` / `fromAddr` 构造裸指针后解引用读取的存储；上述所有由 Ink 主动发起的跨 FFI / 裸指针读写入口均受 [`mem-unsafe-boundary`](03-memory-and-ownership.md#mem-unsafe-boundary) 隔离于显式 `unsafe` 上下文内；
  - 外部调用方或外部数据违反有效位型契约时，行为未定义。Ink 不在 FFI 边界为 `enum`、`bool`、`char` 或嵌套聚合插入隐式校验陷阱。
  - 运行期 `match` 已递归覆盖 `enum` 的全部可构造变体及其完整载荷值域时，无须增加默认分支。后端仍可根据[有效值域](05-expressions-and-flow.md#match-exhaustiveness)优化。
  - 后端或调试、校验模式可在读取或 `match` 时执行诊断性检查。语言不保证这类检查会触发可恢复的陷阱。
- **开放枚举 / 未校验外部值的推荐 FFI 写法**：
  - 当外部 C 接口可能传入、返回或经结构体字段传递未在 Ink 枚举中列举的判别值（如 C 可扩展错误码、协议版本号、位掩码 flags 或前向兼容 C `enum`）时，FFI 签名与 `#[repr("C")]` 结构体字段**不应直接声明为 `enum E`**，而应声明为对应底层整数类型（如 `u8`、`i32`、`u32`），并在 Ink 侧通过显式 `match` 或校验辅助函数转换为 `?E` / `E`。

```ink
#[tag(u8)]
enum Status { case Ok = 0, Err = 1; }

#[repr("C")]
struct Packet {
    var status: Status;       // 契约：外部传入 / 返回 Packet 时 status 必须为 0 或 1，否则属 UB
    var payload: u32;
}

// 仅当外部 C 侧严格保证返回值属于 {0, 1} 时可直接声明为 Status：
#[abi("C")] #[linkImport] unsafe func strictStatus() -> Status;

// 若外部 C 侧可能返回未知判别值（如 7），FFI 边界应接收底层整型并显式校验：
#[abi("C")] #[linkImport] unsafe func rawStatus() -> u8;

func parseStatus(raw: u8) -> ?Status {
    return match (raw) {
        0 => Status.Ok,
        1 => Status.Err,
        _ => null,
    };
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
     - 通过名称合法性检查后，对**活跃编译路径**上的所有 `#[abi(...)]` 声明、`FuncType` 与 `LambdaExpr`（阶段 0 `#if` 裁剪掉的分支与语义期 `comptime if` / `comptime match` 未命中分支不触发目标校验）按当前编译目标核验其调用约定及 C 变参支持性，对照下表判定；
     - 若活跃代码指定了当前编译目标不支持的调用约定或尚未支持的 C 变参，**必须报编译错误**，不得静默忽略、降级为告警或改写为默认调用约定；
     - 跨平台绑定 Windows 32/64 位外部符号时，通过 `#if` 或 `comptime if` 按目标平台显式分支选择调用约定（例如 Windows x86 选用 `#[abi("stdcall")]`，Windows x64 及其他平台选用 `#[abi("C")]`）。

| `#[abi(...)]` | 裸 `'...'` 变参 | 目标平台支持范围 |
| :--- | :---: | :--- |
| `"C"` | 允许（须目标支持 C 变参） | 所有支持 C FFI 的编译目标（绑定至该目标的标准默认 C ABI，如 Windows x64 的 Microsoft x64、Linux/macOS x64 的 SysV AMD64、AArch64 的 AAPCS64、x86-32 的 `cdecl` 及 InkVM 默认 C FFI 约定） |
| `"cdecl"` | 允许（须目标支持 `"cdecl"` 与 C 变参） | 仅 **x86-32** 目标（原生调用方清栈 `cdecl`）与 **Windows x86-64** 目标（遵循 Win64 标准 C 约定，在 Ink 类型系统中仍保持独立于 `"C"` 的 `FuncType` 规范身份）；非 Windows x86-64（SysV）、AArch64 / RISC-V 等非 x86 目标及 InkVM 均**不支持** |
| `"stdcall"` | **禁止**（所有目标报编译错误） | 仅 **x86-32** 目标（原生被调方清栈 `stdcall`）；Windows x86-64、Linux/macOS x86-64、AArch64 / RISC-V 及 InkVM 均**不支持** |
| `"fastcall"` | **禁止**（所有目标报编译错误） | 仅 **x86-32** 目标（原生寄存器 + 被调方清栈 `fastcall`）；Windows x86-64、Linux/macOS x86-64、AArch64 / RISC-V 及 InkVM 均**不支持** |
| `"vectorcall"` | **禁止**（所有目标报编译错误） | 仅 **Windows x86-32** 与 **Windows x86-64** 目标（原生向量寄存器传参约定）；非 Windows 目标、AArch64 / RISC-V 及 InkVM 均**不支持** |
- **禁止与 `comptime` 共存**：任何带 `#[abi(...)]` 的函数、方法或 `lambda` 均禁止同时标注 `comptime`。
- **允许声明与表达式上下文**（对应 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context)）：
  - **顶层函数**：允许（外部导入原型或本模块指定 ABI 定义 / 回调）；
  - **复合类型与 `extend`**：仅允许标注在 `static` 方法上，禁止用于实例方法与 `__init__`；
  - **`interface`**：禁止标注 `#[abi(...)]`；
  - **局部函数 / `LambdaExpr` / `FuncType`**：允许用于无捕获回调与裸函数指针类型（局部函数恒禁止捕获；带非 Ink `#[abi(...)]` 的 `LambdaExpr` 严格禁止任何外部变量捕获，见 [`closure-fn-value`](04-calls-and-lifecycle.md#closure-fn-value)）。
- **非 Ink `#[abi(...)]` 签名与 `unsafe` 调用边界**：所有带非 Ink `#[abi(...)]` 的函数声明、静态方法、局部函数、`LambdaExpr` 与 `FuncType`，其参数与返回类型均须满足 [`layout-repr-c`](#layout-repr-c) 的 **C ABI 签名边界**（返回类型允许为 `void`；禁止直接以定长数组 `array[T, N]` 或 0 字段空 `#[repr("C")]` 结构体作为按值形参或返回值），且**禁止使用 `ref` / `const ref` 参数修饰符**（Ink 的 `ref` / `const ref` 属栈上托管内部指针，C ABI 传址统一使用显式 `ptr[T]` / `const_ptr[T]`）；通过任何非 Ink `#[abi(...)]` 裸函数指针发起的调用一律须位于 `unsafe` 上下文（见 [`mem-unsafe-boundary`](03-memory-and-ownership.md#mem-unsafe-boundary)）。
- **`FuncType` 前置属性限制与类型等价判定**：
  - 前置 `Attribute*` 在内置属性中**仅允许 `#[abi(...)]`**，并允许目标包含 `MetaTarget.FuncType` 的自定义属性；**禁止** `#[inline]`、`#[cold]`（函数类型并无函数体，语义上仅适用于带体函数与 `LambdaExpr`，见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)）以及 `#[linkImport]`、`#[linkExport]`、`#[allow(...)]` 等声明级属性；
  - `FuncType` 的规范类型身份与类型等价判定（含 `type` 值 `==` 比较、赋值兼容性、重载决议与泛型单态化键）**仅由调用约定（`#[abi(...)]`，省略时为默认 Ink ABI）、安全边界修饰符（普通 `func` vs `unsafe func`，见 [`mem-unsafe-boundary`](03-memory-and-ownership.md#mem-unsafe-boundary) 与 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable)）、参数列表（各参数的 `ref` / `const ref` 修饰符与类型）、是否含 C ABI 变参 `'...'` 以及返回类型决定**；即使在 `"C"` 与 `"cdecl"` 底层落到同一目标机器调用约定的平台上（如 x86-32 与 Windows x86-64），两者在类型系统中仍保留各自独立的规范身份（`#[abi("C")] func(i32) -> i32 != #[abi("cdecl")] func(i32) -> i32`），且 `func(i32) -> i32 != unsafe func(i32) -> i32`；挂载在 `FuncType` 上的自定义 `MetaTarget.FuncType` 属性仅作为该类型出现处的静态校验与元信息附着，**不参与函数类型身份与等价判定**（例如 `#[CustomAttr] func(i32) -> void == func(i32) -> void` 恒为 `true`）。
- **`LambdaExpr` 前置属性限制**：
  - 前置 `Attribute*` 在内置属性中允许 **`#[abi(...)]`、`#[inline]`、`#[cold]`**，并允许目标包含 `MetaTarget.Lambda` 的自定义属性（见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)），禁止挂载 `#[linkImport]`、`#[linkExport]`、`#[allow(...)]` 等声明级属性。

#### ffi-c-variadic

**C ABI 裸 `'...'` 变参调用约定限制、FFI 安全边界与默认参数提升** `[DONE]`

- **允许的调用约定与声明边界**：
  - 裸 `'...'` 仅允许出现在模块**顶层函数声明**或 **`FuncType`** 的参数列表末尾，且其 `#[abi(...)]` 仅限支持变参的调用方清栈 C 调用约定——**`"C"` 与 `"cdecl"`**，同时须当前编译目标支持该调用约定与 C 变参（不支持时直接报编译错误，不得静默忽略）；
  - **`"stdcall"`、`"fastcall"` 与 `"vectorcall"` 在所有目标平台上均禁止携带裸 `'...'` 变参**：无论在 x86-32 还是 Windows x86-64 上一律报编译错误，不得降级为告警或改写为默认调用约定；
  - 默认 Ink ABI 函数、复合类型 / `extend` / `interface` 方法（含 `static` 方法）、`__init__`、局部函数（`LocalFuncDecl`）、`LambdaExpr` 与 `AttributeDecl` 均禁止使用裸 `'...'`；同一签名内禁止同时使用 C ABI 裸 `'...'` 与泛型形参包（`args: Ts...`）；
  - C ABI 变参函数的所有固定形参及返回类型均须满足 [`layout-repr-c`](#layout-repr-c) 的 C ABI 签名边界（返回类型允许为 `void`，禁止直接传/返 `array[T, N]` 与 0 字段空 `#[repr("C")]` 结构体）。
- **调用点实参约束（字面量、`null` 与 FFI 安全检查）**：
  - `'...'` 位置仅接受 **0 个或多个按值传递的位置实参**（禁止命名实参标签绑定 `'...'` 位；传入任何变参实参前须按常规规则完成全部固定形参绑定）；
  - 因 `'...'` 位置不存在期望形参类型：
    - 未定型整数表达式按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 默认定型为 **`i64`**（不按格式字符串猜测 C 32 位 `int`；若 C 端期望 32 位 `int`，须显式写作 `cast[i32](42)` 或传入 `i32` 值）；
    - 未定型浮点表达式按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 默认定型为 **`f64`**；
    - 裸 `null` 字面量无期望可空类型，**禁止**直接传入 `'...'`（须显式定型，例如 `cast[?ptr[u8]](null)`）；
    - 字符串字面量默认类型为 GC 托管 `string`（非 FFI 安全），**禁止**直接传入 `'...'`（须显式传递以 `'\0'` 结尾的 C 字符串裸指针 `const_ptr[u8]`）；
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
| 纯无载荷 FFI 安全 `enum`（`#[tag(IntType)]` / `#[repr("C")]`） | 按其底层判别整型套用上述整型提升规则 | 例如 `#[tag(u8)]` 零扩展至 `i32`，`#[tag(i16)]` 符号扩展至 `i32`，`#[tag(u32)]` / `#[tag(i64)]` 保持原类型 |
| 含载荷 `#[repr("C")]` `enum`、非空 `#[repr("C")]` `struct` / `union` | 保持原类型 | 不做标量提升，按目标平台 C ABI 变参聚合体规则按值传递 |
| `ptr[T]`、`const_ptr[T]`、`?ptr[T]`、`?const_ptr[T]`、非 Ink `#[abi(...)]` 单槽裸函数指针（含可空形态） | 保持原类型 | 不提升，按目标 C ABI 指针宽度传递 |

- **与常规类型系统的边界隔离**：上述默认参数提升**仅发生在 C ABI 变参调用点 `'...'` 的底层封送边界**（降低细节见 [`arch-sema-target`](architecture.md#arch-sema-target)），不适用于 C ABI 函数的固定形参，也不放宽普通 Ink 代码中 [`conv-numeric-explicit`](02-types-and-conversions.md#conv-numeric-explicit) 禁止隐式数值转换的约束。

```ink
#[abi("C")]
#[linkImport("printf")]
unsafe func cPrintf(fmt: const_ptr[u8], ...) -> i32;           // OK: 目标支持 C 变参时合法

#if (target.os == TargetOS.Windows && target.arch == TargetArch.X86)
#[abi("stdcall")]
#[linkImport("GetStdHandle")]
unsafe func getStdHandle(nStdHandle: u32) -> ?ptr[u8];         // OK: Windows x86 非变参 stdcall
#else
#[abi("C")]
#[linkImport("GetStdHandle")]
unsafe func getStdHandle(nStdHandle: u32) -> ?ptr[u8];         // OK: 非 x86-32 目标显式选用平台默认 C ABI
#endif

// #[abi("vectorcall")] #[linkImport] unsafe func bad1(x: i32, ...) -> i32; // Error: vectorcall 禁止变参
// #[abi("stdcall")]    #[linkImport] unsafe func bad2(x: i32, ...) -> i32; // Error: stdcall 禁止变参（所有目标均报错）
// #[abi("fastcall")]   #[linkImport] unsafe func bad3(x: i32, ...) -> i32; // Error: fastcall 禁止变参（所有目标均报错）
// #[abi("unknown")]    #[linkImport] unsafe func bad4(x: i32) -> i32;      // Error: 非法 ABI 名称

func callVarargDemo(fmt: const_ptr[u8], b: bool, small: i8, half: f32) -> void {
    // 调用 #[linkImport] unsafe func 须位于 unsafe 上下文（见 mem-unsafe-boundary）
    // b -> i32(zext), small -> i32(sext), half -> f64(fpext), cast[i32](42) -> i32, cast[?ptr[u8]](null) -> ?ptr[u8]
    unsafe {
        _ = cPrintf(fmt, b, small, half, cast[i32](42), cast[?ptr[u8]](null));
    }
    // unsafe(cPrintf(fmt, null));                      // Error: 裸 null 无期望可空类型，禁止直接传入 '...'
    // unsafe(cPrintf(fmt, "hello"));                   // Error: string 为 GC 托管类型，非 FFI 安全
}
```

### ffi-link-symbol

**`#[linkImport]` / `#[linkExport]` 外部链接、符号名与不透明类型** `[DONE]`

- **Linkage 映射**：`#[linkImport]` 对应 `Linkage = import`，`#[linkExport]` 对应 `Linkage = export`，缺省为 `Linkage = none`。
- **符号名规则**：
  - 省略字符串实参时（如 `#[linkImport]` / `#[linkExport]`），默认使用声明本身的**非修饰标识符**作为外部链接符号名；
  - 显式给出字符串实参时（如 `#[linkImport("GetStdHandle")]`），以该字符串字面量作为外部链接符号名。
- **`#[linkImport]` 上下文与约束**（对应 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context)）：
  - 仅允许标注在**模块顶层非泛型、非 `comptime` 声明**上，复合类型成员、`extend`、`interface` 与局部块内一律禁止；
  - **导入函数**：必须显式标注 `unsafe` 且配合无函数体原型 `unsafe func ...;`（模块顶层无体函数原型亦仅允许在带 `#[linkImport]` 时声明；省略 `unsafe` 写作 `#[linkImport] func ...;` 直接报编译错误）；配合非 Ink `#[abi(...)]` 时参数与返回类型须满足 [`layout-repr-c`](#layout-repr-c) 的 C ABI 签名边界（返回类型允许为 `void`）；
  - **导入全局变量**：`#[linkImport] var/const` 必须省略初始化器（且是模块顶层唯一允许无初始化器的 `var` / `const` 声明）；用于与 C 外部符号对接时支持包括非空定长数组 `array[T, N]` 在内的 [`layout-repr-c`](#layout-repr-c) FFI 安全类型（对应 C `extern T sym[N]`）；
  - **FFI 不透明类型**：无体类型声明 `struct Name;` / `union Name;`（`TypeBody ::= ';'`）仅允许出现在模块顶层且标注 `#[linkImport]` 或 `#[repr("C")]` 时，表示布局未知的 FFI 不完整不透明类型（普通空类型统一写作 `{ }`）：
    - 仅允许用作 `ptr[Name]`、`const_ptr[Name]`、`?ptr[Name]`、`?const_ptr[Name]` 的目标类型（允许在 `extend Name` 或 `extend ptr[Name]` 中封装辅助方法）；
    - **禁止**按值用作变量、形参、返回值、字段、数组/元组元素、解引用 `*p` 或直接构造实例。
- **`#[linkExport]` 上下文与约束**：
  - 仅允许标注在模块顶层**非泛型、非 `comptime`、带函数体的函数**以及模块顶层**非 `comptime` 运行期全局变量（`var` / `const`）**上；复合类型成员、`extend`、`interface`、局部块及泛型/`comptime` 声明一律禁止；
  - 同一链接单元内不同声明（含同名重载函数）产出相同导出符号名时直接报重复符号冲突错误（重载函数如需导出须显式指定不同字符串符号名，如 `#[linkExport("calc_i32")]`）；
  - 配合非 Ink `#[abi(...)]` 导出时，函数参数与返回类型须满足 [`layout-repr-c`](#layout-repr-c) 的 C ABI 签名边界（返回类型允许为 `void`）。
- **`#[linkImport]` 的 `unsafe` 声明、函数值与访问边界**：
  - **导入函数强制显式 `unsafe func`**：所有 `#[linkImport]` 导入函数声明必须显式标注 `unsafe`（`#[linkImport] unsafe func ...;`），在声明形式与类型系统中与普通 `unsafe func` 完全统一——直接调用须位于 [`unsafe` 上下文](03-memory-and-ownership.md#mem-unsafe-boundary)；作为一等函数值使用（无标注绑定推导、`typeof(...)`、泛型实参推导、编译期静态物化 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 以及 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable) / [`closure-fn-value`](04-calls-and-lifecycle.md#closure-fn-value) 转换）时，其静态类型恒为对应 ABI 的 `unsafe` 函数类型（默认 Ink ABI 为 `unsafe func(...) -> R`，非 Ink ABI 为 `#[abi(...)] unsafe func(...) -> R`），**仅允许**隐式转换或 `cast` 至签名与 ABI 兼容的 `unsafe` 函数类型及其单层可空形态，**严格禁止**隐式转换或 `cast` 至 Safe 函数类型（`func(...) -> R` 或 `#[abi(...)] func(...) -> R`）；
  - **导入全局变量**：`#[linkImport] var/const` 声明本身不带 `unsafe` 关键字（文法层 `unsafe` 仅修饰函数与方法），但对其任何读写均跨越外部未知实现边界，一律要求位于 [`unsafe` 上下文](03-memory-and-ownership.md#mem-unsafe-boundary)；
  - 受信任底层模块应在内部 `unsafe` 上下文中完成前置校验与资源封装后，向上层暴露普通 Safe 函数、安全回调或安全类型接口。
- **互斥约束**：`#[linkImport]` 与 `#[linkExport]` 严格互斥；`#[linkImport]` 禁止与 `#[init]` 共存（见 [`basic-init-hook`](01-basic-concepts.md#basic-init-hook)）。

```ink
#[linkImport("ext_ink_fn")]
unsafe func extInkFn(x: i32) -> i32;                                    // OK: 默认 Ink ABI 导入函数显式标注 unsafe

#[abi("C")]
#[linkImport("c_fn")]
unsafe func extCFn(x: i32) -> i32;                                      // OK: C ABI 导入函数显式标注 unsafe

// #[linkImport("bad_missing")] func badMissingUnsafe(x: i32) -> i32;   // Error: #[linkImport] 导入函数必须显式标注 unsafe

func linkImportFnValueDemo() -> i32 {
    const fInk: unsafe func(i32) -> i32 = extInkFn;                     // OK: 保留默认 Ink ABI 的 unsafe 函数类型
    const fC: #[abi("C")] unsafe func(i32) -> i32 = extCFn;             // OK: 保留 C ABI 的 unsafe 裸函数指针类型
    const fInferred = extInkFn;                                         // OK: 推导类型为 unsafe func(i32) -> i32
    // const badSafeInk: func(i32) -> i32 = extInkFn;                   // Error: unsafe func 禁止隐式转为 Safe func
    // const badSafeC: #[abi("C")] func(i32) -> i32 = extCFn;           // Error: unsafe func 禁止隐式转为 Safe #[abi("C")] func
    const safeWrap: func(i32) -> i32 = lambda(v) => unsafe(extInkFn(v)); // OK: 在安全封装内显式承担 unsafe 边界
    return safeWrap(1) + unsafe(fInk(2)) + unsafe(fC(3)) + unsafe(fInferred(4));
}
```

---

## 3. AOT 原生引擎层与 InkVM 解释执行层的统一 ABI 与穿层边界

### ffi-aot-vm-boundary

**AOT 与 InkVM 共享内存布局、零损耗穿层调用与宿主脚本安全边界** `[DONE]`

Ink 面向“底层引擎 AOT 原生编译 + 上层 Gameplay 逻辑 InkVM 解释执行与热重载”的一体化架构，确保同一套 Ink 类型与对象在 AOT 与 InkVM 之间无损互通，无需传统双语言架构（如 C++ + Lua/Python）的跨界封送、代理对象或双 GC 桥接：

- **同一套内存表示与零封送（Zero-Marshaling）数据共享**：
  - 在同一目标 ABI（[`layout-pointer-abi`](#layout-pointer-abi)）下，AOT 编译模块与 InkVM 解释执行模块对所有 Ink 类型采用**完全一致的二进制内存布局**：
    1. 所有值类型（内置标量、`struct`、`enum`、`union`、`array`、`tuple`、`?T`）；
    2. 所有 GC 托管对象的对象头、字段偏移与 `.rodata` 元数据布局（`class`、`string`、`Box[T]`、`RuntimeTypeInfo`）；
    3. 所有双槽胖指针与托管视图（`slice[T]` / `mut_slice[T]`、`interface` `{data_ptr, vtable_ptr}`、默认 Ink ABI `func(...) -> R` `{fn_ptr, env_ptr}`）；
  - 跨 AOT ↔ InkVM 边界传递上述值类型、GC 对象引用、切片视图、存在类型与闭包时，直接按原位内存布局传参或共享对象地址，**零序列化、零封送拷贝、零代理包装对象**。
- **单一共享非移动精确增量 GC 与 `GcCleanup` 运行时**：
  - AOT 模块与 InkVM 解释器共享同一进程内的**非移动精确增量 GC 堆**、统一的 TypeMap / StackMap 槽位描述、一致的增量写屏障协议、`Weak[T]` / `GcRoot[T]` 表以及主线程安全点清理队列 `GcCleanup`（[`mem-gc-cleanup`](03-memory-and-ownership.md#mem-gc-cleanup)）；
  - InkVM 中分配的 Gameplay `class` 实例可直接交由 AOT 引擎场景树或系统持有，AOT 引擎分配的场景节点、组件或资源对象亦可在 InkVM 中零拷贝访问字段与借用 `slice` / `mut_slice` 视图，生命周期由同一 GC 统一追踪，无跨堆循环引用孤岛。
- **跨层调用与动态多态边界**：
  - **具体非泛型签名直通**：直接跨越 AOT ↔ InkVM 动态加载 / 热重载边界导出的函数与接口方法须为具体非泛型签名（泛型模板在各自编译 / 加载期依据元数据 `.inkmeta` 单态化）；运行期开放动态多态通过 `class` 虚表、对象安全 `interface` 存在类型、显式 `std.core.Box[T]`（[`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)）以及默认 Ink ABI `func(...) -> R` 胖指针完成；
  - **统一调用适配桩与热重载安全**：存在类型 `vtable_ptr` 与默认 Ink ABI `func(...) -> R` 的 `fn_ptr` 槽位在底层通过轻量统一调用桩（trampoline，见 [`arch-sema-hir-hooks`](architecture.md#arch-sema-hir-hooks)）屏蔽 AOT 机器码与 InkVM 字节码的调用差异；InkVM 模块热重载于宿主安全点替换字节码函数入口表，既有非移动 GC 堆对象地址保持不变，已注册的 `GcCleanup` 句柄在帧边界经 `GcCleanup.drain()` 确定性清理。
- **宿主脚本 Safe-Only 沙箱策略**：
  - 宿主引擎加载解释执行的 Gameplay / Mod 脚本模块时，可按包或模块粒度启用 **Safe-Only 编译/加载策略**（如 `--forbid-unsafe`）：在该策略下，任何 `unsafe { ... }` 块、`unsafe(...)` 表达式、`unsafe func` / `unsafe lambda` 声明、`#[linkImport]` 声明以及对 `unsafe` 函数或 `unsafe` 指针操作的调用（包括经由 `quote` / `@decorator` 展开产生的 `unsafe` 构造，见 [`meta-quote-hygiene`](08-comptime-and-metaprog.md#meta-quote-hygiene)）均在语义检查期直接拒绝；
  - 由此，AOT 引擎核心可在受控 `unsafe` 边界内直接操作 C/C++/GPU 原生资源与自定义内存池，同时以零拷贝、零封送的安全 Ink API 暴露给受沙箱保护的 Gameplay 脚本层。
