# 09. 内存布局、FFI 与跨单元身份 `[DONE]`

本册规定目标内存布局、C 互操作、外部符号链接、跨单元类型身份与共享定义。

- **前置参考**：[类型与转换](02-types-and-conversions.md)、[内存与所有权](03-memory-and-ownership.md)、[调用与析构](04-calls-and-lifecycle.md)、[对象与接口](06-oop-and-interfaces.md)
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`Attribute`、`TopLevelTypeDecl`、`StructDeclCore`、`UnionDeclCore`、`EnumDeclCore`、`EnumCaseDecl`、`TypeBody`、`TopLevelVarDecl`、`MemberVarDecl`、`FuncDecl`、`LocalFuncDecl`、`ParamList`、`FuncType`、`FuncTypeParamList`、`LambdaExpr`）、[Ink-Preprocessor-Rules.bnf](../Ink-Preprocessor-Rules.bnf)（`CondSection`）

---

## 1. 内存布局规则

本节的字节尺寸与对齐规则适用于有目标 ABI 布局的类型。纯编译期类型的存储与寻址见 [`ct-slot-addressing`](08-comptime-and-metaprog.md#ct-slot-addressing)。

### layout-pointer-abi

**指针与句柄布局** `[DONE]`

目标平台决定指针位宽、字节序和标量对齐。[`target.backend`](08-comptime-and-metaprog.md#ct-preprocess-cond) 不改变目标 ABI。槽位宽度与对齐取自目标 ABI，分别查询数据指针与函数指针的布局（见 [`arch-sema-target`](../architecture/sema/session.md#arch-sema-target)）。例如两个数据指针在常见 64 位目标上共占 16 字节，在 ILP32 目标上共占 8 字节。

**表 ABI 版本**。当前值为 `1`，对应首个正式布局。该版本覆盖类虚表和接口表的表头、分派槽及[静态反射记录](../architecture/codegen/abi.md#arch-codegen-reflection-records)的物理解释，独立于类型键、函数调用 ABI 和元数据容器版本。布局或字段含义发生不兼容变化时递增，即使表的总大小不变。消费者只可按当前版本解释这些表。清单写入、精确匹配与失配处理见[语义包准入](../architecture/inkmeta/schema.md#arch-inkmeta-reuse)。

| 类型 | 目标 ABI 布局 | 所有权与空值表示 |
| --- | --- | --- |
| `*T`、`*const T`（具体或不透明目标） | 一个数据指针槽 | 非拥有。[`nullptr`](02-types-and-conversions.md#conv-nullptr) 为零数据指针 |
| `*Interface`、`*const Interface` | 两个数据指针槽 `{data_ptr, vtable_ptr}` | 非拥有。`nullptr` 为 `{0, 0}`，非空时两槽均非零，表的选择见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism) |
| [`&T`、`&const T`](02-types-and-conversions.md#type-builtin-compound) | 具体类型和 `class` 使用一个数据指针槽，接口引用与接口指针布局相同 | 非拥有，无空值表示 |
| [`string`](02-types-and-conversions.md#type-string) | `{ptr, tagged_len}` | `ptr` 非空，所有权见下文 |
| 单槽裸函数指针（`func_ptr(...) -> R`、非 Ink ABI 的 `func(...) -> R`） | 一个函数指针槽 `fn_ptr` | 非拥有。`nullptr` 为零函数指针 |
| Ink ABI 的 `func(...) -> R` | `{storage, vtable_ptr}`，一个指针宽内联槽加一个数据指针槽 | `vtable_ptr` 非空，指向静态只读分派表。独占状态，无空值表示 |
| `slice[T]`、`mut_slice[T]` | `{ptr, len}`，一个数据指针槽加一个 `usize` 槽 | 非拥有，空切片为 `{nullptr, 0}` |
| [运行期反射组](01-basic-concepts.md#basic-prelude-reserved)的五种句柄 | 一个数据指针槽 `{meta_ptr}` | 非拥有，`meta_ptr` 非空，指向仍有效、已发布且与句柄种类相符的静态只读元数据，种类见 [`reflect-identity`](10-reflection.md#reflect-identity) |
| `Task[T]`、`Generator[T]`、`AsyncGenerator[T]` | 见 [`layout-task`](#layout-task) | [任务](../std/task.md#任务)、[生成器](../std/generator.md) |

[切片](../std/builtin.md#切片)和[字符串](../std/string.md#字节视图)的 `data` 均对应 `ptr`，切片的 `count` 对应 `len`，字符串的 `taggedLen` 对应 `tagged_len`。三种内置类型的槽位顺序以上表为准。

FFI 资格见 [`layout-repr-c`](#layout-repr-c)。[字符串](02-types-and-conversions.md#type-string)和[函数值](04-calls-and-lifecycle.md#closure-fn-value)各自规定存储的来源与释放方式，聚合析构见 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)。

- **字符串**的 `tagged_len` 最高位为 `1` 表示静态只读串，为 `0` 表示独占堆串。其余位存放 UTF-8 字节长度，上限为 `isize.MAX`。长度为零时，`ptr` 指向非空静态哨兵，即[静态串](02-types-and-conversions.md#type-string)的末尾终止字节。
- **双槽函数值**的 `storage` 槽尺寸与对齐分别取目标数据指针槽和函数指针槽中的较大者。`vtable_ptr` 指向静态只读分派表 `{invoker_fn, destroy_fn, take_invoker_fn}`，三项均为函数指针槽。`invoker_fn` 非空，首参接收指向 `storage` 槽的只读数据指针，随后按签名接收实参并返回结果。`destroy_fn` 可为 `nullptr`，非空时接收指向 `storage` 槽的可变数据指针执行清理。仅对[有捕获的异步闭包](11-coroutines-and-async.md#async-closure-env)，`take_invoker_fn` 为非空的环境接管入口，首参接收指向 `storage` 的可变指针，其余形参与返回方式同 `invoker_fn`。其他目标的该项为 `nullptr`。普通函数与 `func_ptr` 的入口不携带隐藏环境形参，[转换为 `func`](02-types-and-conversions.md#conv-implicit-callable) 时由 `invoker_fn` 转发。各来源对 `storage` 与 `destroy_fn` 的填写见 [`closure-fn-value`](04-calls-and-lifecycle.md#closure-fn-value)。此分派表随 [Ink 调用 ABI](../architecture/inkmeta/schema.md#arch-inkmeta-call-abi) 校验。
- **虚表布局**。静态接口表和类虚表的表头依次包含 `type_desc_ptr`、`rtti_ptr`、`iface_table_ptr`、`size`、`align`、`drop_in_place` 和 `delete_thunk`。类型描述符和接口索引见 [`layout-type-desc`](#layout-type-desc)，公开反射入口 `rtti_ptr` 见 [`reflect-runtime`](10-reflection.md#reflect-runtime)。
  - 方法区从槽 `0` 开始编号，每槽存放一个函数入口。表头的析构和释放入口不再占用方法槽。`#[reflect]` 不影响槽序。
  - **类虚表**在表头后保留直接基类的全部方法槽及其顺序。每槽填写当前类的[有效声明](06-oop-and-interfaces.md#class-inherit-vdispatch)对应的入口。本层新声明的虚方法按[展开后的声明顺序](08-comptime-and-metaprog.md#meta-expand-order)逐个追加，重载各占一槽。根类从空方法区开始。仅用于[兑现接口](06-oop-and-interfaces.md#iface-class-ref-self)的非虚实现不占类虚表槽。例如基类依次引入 `b`、`a`，派生类覆写 `b` 并引入 `c`，则派生类前三槽为 `Derived.b`、`Base.a`、`Derived.c`。
  - **接口表** `(T, I)` 在表头后按 `I` 的[直接父接口顺序](10-reflection.md#reflect-interfaces)排布 `parent_vtables...`，每项指向 `T` 对该父接口的表。随后按 `I` 的[编译期方法清单](10-reflection.md#meta-reflect-members)逐项设槽，槽号等于清单下标，入口取 `T` 对该项的[运行期实现](06-oop-and-interfaces.md#iface-class-ref-self)。实现者的声明顺序不参与编号。有效表的选择和旧视图的失效条件见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)。
  - 例如接口 `A`、`B`、`C`、`D` 分别只声明 `a`、`b`、`c`、`d`。`B`、`C` 都继承 `A`，`D` 依次继承 `B`、`C`。`(T, D)` 的父表指针依次指向 `(T, B)`、`(T, C)`，方法槽依次为 `d`、`b`、`c`、`a`。两条路径上的 `a` 共用槽 `3`。
- **数组和元组布局**
  - **`array[T, N]`** 按 `align(T)` 对齐。`N > 0` 时，元素连续排布，尺寸为 `N * size(T)`。`N == 0` 时没有元素，数组对象按[最小对象尺寸](#layout-struct-default)占用 `align(T)` 字节。例如 `align(u64) == 8` 时，`array[u64, 0]` 的尺寸和对齐均为 `8`。
  - **`tuple[T0, ...]`** 的分量顺序和空元组布局见 [`layout-struct-default`](#layout-struct-default)。
- **内联 `class`** 的首槽是指向只读类虚表的数据指针 `vptr`。
  - 每层的字段顺序见 [`layout-struct-default`](#layout-struct-default)。派生类字段从 `size(Base)` 之后开始排布，不复用基类尾部填充，基类引用和指针可直接访问完整前缀。
  - `vptr` 的安装见 [`init-complete`](04-calls-and-lifecycle.md#init-complete)，析构链及 `vptr` 的回退见 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)，条件清理标记见 [`arch-sema-hir-hooks`](../architecture/sema/check.md#arch-sema-hir-hooks)。

### layout-task

**任务与生成器句柄布局** `[DONE]`

[任务](11-coroutines-and-async.md#async-task)与[生成器](11-coroutines-and-async.md#async-generators)的两个表示字段按 [`layout-pointer-abi`](#layout-pointer-abi) 的数据指针宽度和对齐连续排列。`frame` 位于偏移 0，指向本次执行的帧，`dispatch` 位于第二槽，指向与帧及结果或元素类型匹配的静态只读[任务调度表](../architecture/codegen/abi.md#arch-codegen-task-abi)或[生成器调度表](../architecture/codegen/abi.md#arch-codegen-generator-abi)。两个槽均非空，没有空句柄表示。句柄不内嵌完成结果或产出元素，具体帧的字段和偏移不参与公开类型布局。

### layout-type-desc

**运行期类型描述符与接口索引** `[DONE]`

`TypeDesc` 是编译器生成的内部只读记录。模块只为运行期需要识别的类型及其依赖生成描述符，同一模块内每个类型共享一份。不同模块可为同一类型独立生成描述符，无需统一地址或注册全进程类型编号，判等见 [`ffi-type-key`](#ffi-type-key)。生成范围由[动态类型匹配](02-types-and-conversions.md#conv-dyncast)、接口索引、[反射记录与 Tag 查询](10-reflection.md#reflect-runtime-lookup)、[字段类型检查](10-reflection.md#reflect-runtime-field)等操作决定，不以类型是否标注 `#[reflect]` 为限。

类 `T` 的虚表和实现者 `T` 的每张静态接口表 `(T, I)` 中，`type_desc_ptr` 均为指向 `T` 的描述符的非空数据指针。描述符按下列顺序存储。

| 字段 | 表示与含义 |
| --- | --- |
| `kind` | [`TypeKind`](10-reflection.md#reflect-type-kind) 枚举值 |
| `base` | 直接基类的描述符指针，不按 `#[reflect]` 过滤。根类和非类类型为 `nullptr` |
| `hash64` | `u64`，用于快速筛选[规范类型键](#ffi-type-key) |
| `key` | 规范类型键的只读字节切片，按 [`slice[u8]`](#layout-pointer-abi) 布局 |

`iface_table_ptr` 指向实现者 `T` 的只读接口索引。索引记录项数，每项为一个具体接口 `I` 的描述符指针和对应的 `(T, I)` 表指针。索引覆盖 `T` [直接和间接实现](06-oop-and-interfaces.md#iface-polymorphism)的全部接口，按[精确类型身份](#ffi-type-key)去重，包含未标注 `#[reflect]` 的接口。

索引按接口描述符的 `hash64` 升序排列，同哈希的项按 `key` 的无符号字节字典序排列。查询按相同次序二分查找。公开的接口列表见 [`reflect-interfaces`](10-reflection.md#reflect-interfaces)。

### layout-struct-default

**字段顺序、默认布局与最小对象尺寸** `[DONE]`

- **布局顺序**。所有 `struct` 的实例字段和 `class` 每一继承层内的实例字段均按[展开后](08-comptime-and-metaprog.md#meta-expand-order)的声明顺序排列，`tuple` 分量按下标顺序排列。偏移严格递增，任何布局属性都不改变这一顺序。基类前缀见 [`layout-pointer-abi`](#layout-pointer-abi)，联合体字段的重叠布局见 [`mem-union-pod`](03-memory-and-ownership.md#mem-union-pod)。
- 前端依据[有效目标 ABI](../architecture/sema/session.md#arch-sema-target)计算字段偏移和填充，确定[枚举表示](#layout-enum-tag)、[指针布局和虚表槽序](#layout-pointer-abi)。后端不得自行重排。
- **默认布局**。未标注 [`#[repr("C")]`](#layout-repr-c) 或 [`#[packed]`](#layout-packed) 的 `struct` 和 `union` 在满足本节及 [`layout-align`](#layout-align) 的约束下，由实现决定对齐和填充。`union` 的尺寸和对齐分别至少为所有字段尺寸和对齐的最大值。[`optional[T]`](02-types-and-conversions.md#type-optional) 按普通结构体布局。
- 值类型实现接口时的布局与类型资格见 [`value-no-inherit`](06-oop-and-interfaces.md#value-no-inherit)。
- **最小对象尺寸**。有目标 ABI 布局的对象至少占 1 字节，`size(T)` 必须是 `align(T)` 的正整数倍。若按类型布局计算出的字节数为零，则补齐到 `align(T)` 字节。这些填充字节不表示字段或元素。
- 无实例字段的 `struct`、`tuple[]` 和无捕获匿名闭包的自然对齐和默认尺寸均为 1 字节。静态字段不计入实例布局。提高类型对齐时按 [`layout-align`](#layout-align) 计算尺寸。
- 空对象作为结构体字段、元组分量或数组元素时仍独占相应空间。例如声明 `struct E {}` 后，`array[E, 2]` 占 2 字节，两个元素的地址相差 1 字节。
- **不设原生位域语法**：压缩位字段与确定位序布局通过 `@decorator` 与 `comptime` 元编程在库层生成。

### layout-repr-c

**`#[repr("C")]` 布局与 FFI 安全类型边界** `[DONE]`

- `#[repr("C")] struct` 的字段顺序和空结构体布局见 [`layout-struct-default`](#layout-struct-default)。非空结构体使用目标 C ABI 的对齐和填充规则，标有 [`#[packed]`](#layout-packed) 或 [`#[align(N)]`](#layout-align) 时按相应属性调整。`static` 字段独立存储，不参与 FFI 资格检查。属性目标和参数见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)。布局固定不自动取得 FFI 安全资格。
- `#[repr("C")] union` 首先须满足 [`mem-union-plain`](03-memory-and-ownership.md#mem-union-plain) 的字段限制。整体自然对齐取各字段对齐的最大值，大小为最大字段尺寸向上圆整至整体对齐。字段与整体对齐的调整分别见 [`layout-packed`](#layout-packed) 与 [`layout-align`](#layout-align)。
- 未列入下方清单的类型不能跨 C ABI 边界，包括 `class`、`string`、引用、接口胖指针、切片、匿名元组、反射句柄、[任务和生成器句柄](#layout-task)、[`optional[T]`](02-types-and-conversions.md#type-optional) 以及 Ink ABI 的 `func` 和 `func_ptr`。文本可用 `*const u8` 和长度传递。接口要求零结尾时，可传 [`CString.asPtr()`](../std/string.md#c-字符串) 借出的地址。回调可用非 Ink ABI 裸函数指针。
- **FFI 安全类型清单**：
  - 定宽整数、`isize`、`usize`、`f32`、`f64`、`bool`（C `_Bool`，1 字节）和 `char`（C `uint32_t`，4 字节）。受限位型见 [`layout-ffi-validity`](#layout-ffi-validity)。
  - `array[T, N]` 要求 `N > 0` 且 `T` 为 FFI 安全类型，连续排布对应 C `T[N]`。
  - `*T`、`*const T` 要求 `T` 为 FFI 安全类型或 [`ffi-link-symbol`](#ffi-link-symbol) 所述不透明类型。
  - 非 Ink ABI 单槽裸函数指针，签名须满足下方按值边界。
  - 非空 `#[repr("C")] struct` 或 `#[repr("C")] union` 须声明合法、所有实例字段均为 FFI 安全类型，且自身无用户 `__deinit__` 和 `__copy__`。添加 `#[packed]` 或 `#[align(N)]` 不放宽这些条件。
  - `enum` 的 FFI 资格见 [`layout-enum-tag`](#layout-enum-tag)。
- **递归类型**。先按 [`basic-decl-order`](01-basic-concepts.md#basic-decl-order) 检查布局是否合法。经数据指针或裸函数指针形成 FFI 资格依赖环时，将相互可达的类型作为一组检查。再次遇到正在检查的类型时，只停止沿该边展开，继续检查其余字段、指针目标和函数签名。若其余条件全部满足，整组均为 FFI 安全类型，否则整组均不满足。
- **C ABI 按值签名边界（排除裸数组与 `IsNonMovable`）**：
  - C 系 ABI 的函数、`FuncType` 和 `LambdaExpr` 只接受 FFI 安全的按值参数与返回类型，另允许 `void` 返回。裸定长数组和 `IsNonMovable` 对象不能按值传递或返回。Ink 不将数组隐式退化为指针。

| 使用位置 | 规则 |
| :--- | :--- |
| `#[repr("C")] struct` 实例字段、多维数组元素 | 允许元素满足 FFI 要求的非空定长数组和 `IsNonMovable` 的 FFI 安全结构体，另须遵守 [`layout-packed`](#layout-packed) 的字段限制。包含后者的外层类型也为 `IsNonMovable` |
| 指针目标与 C 外部全局变量 | 允许 FFI 安全的非空数组（对应 C `T (*)[N]` 或 `extern T sym[N]`）和不可移动的 FFI 安全结构体 |
| 内嵌数组且可移动的 FFI 安全 `struct` 或 `union` | 允许按目标 C 聚合体 ABI 按值传参、返回或用作变参。若目标不支持按值传递过对齐聚合体，声明报错，须改传指针 |
| C ABI 固定形参、变参实参与返回值 | 遵循本节按值签名边界。数组可封装于满足条件的结构体中，或改用指针 |

```ink
#[repr("C")]
struct Node {
    var next: *Node;
    // var name: string;                                 // 加入此字段后，*Node 不再满足 FFI 要求，visit 声明报编译错误
}

#[abi("C")] #[linkImport] func visit(p: *Node) -> void;  // 合法，next 指回 Node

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

#[repr("C"), nonmovable]
struct Lock { var state: i32; }
#[repr("C")]
struct Guard { var lock: Lock; }                        // OK: 仅按址使用，不能按值跨 C ABI
// #[repr("C")] union Slot { var lock: Lock; }          // Error: 不满足 mem-union-plain
```

### layout-packed

**`#[packed]` 与未对齐访问** `[DONE]`

`#[packed]` 单独使用或与 `#[repr("C")]` 合用时，宿主类型及其实例字段在宿主内的对齐均为 1 字节。每个字段占用其类型的完整尺寸，保留内嵌类型自身的布局和目标平台字节序。

- 非空 `struct` 按 [`layout-struct-default`](#layout-struct-default) 的顺序从偏移 `0` 起连续排布，字段间和末尾均不添加填充。空结构体沿用该规则的最小对象尺寸。例如字段依次为 `u8`、`u32`、`u16` 时，偏移依次为 `0`、`1`、`5`，结构体大小为 `7` 字节。
- `union` 的字段按 [`mem-union-pod`](03-memory-and-ownership.md#mem-union-pod) 重叠，大小为最大实例字段尺寸。

适用目标及与 `#[align(N)]` 的互斥条件见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)，FFI 资格见 [`layout-repr-c`](#layout-repr-c)。

为避免把未对齐的内联对象传给构造、拷贝或析构入口，打包类型禁止直接或递归按值包含以下字段。这项字段类型限制独立于具体访问的对齐判定。

- `class` 或 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move) 规定的 `IsNonMovable` 类型。
- 自定义了 `__construct__`、`__init__` 或 `__copy__` 的类型，以及[非平凡可析构](04-calls-and-lifecycle.md#drop-trivial)的类型。

此限制不沿单槽指针递归。允许指向任意合法目标的 `*T` / `*const T`，也允许未命中上述限制且使用平凡合成构造器的纯值结构体。

**未对齐状态的传播与重置**

未对齐状态按静态类型和访问路径判定，独立于[地点分类](03-memory-and-ownership.md#place-category)。沿打包字段访问内联存储时，只保证 1 字节对齐。**当前访问的槽类型自身要求的对齐大于 1** 才标记为未对齐。要求为 1 的槽按普通地点规则操作，仍须检查初始化、可写性、引用槽和寿命。字段在宿主内的有效对齐或某次地址碰巧对齐，均不能降低槽类型自身的要求。

1. 从 `#[packed]` 结构体或联合体进入实例字段时应用上述判定。通过 [`->`](05-expressions-and-flow.md#op-deref) 访问或字段类型带有 `#[align(N)]` 时也适用。`#[packed]` 本身不限制对宿主整体取址、绑定引用或调用方法。
2. 内联字段、数组或元组下标和动态成员 `e.$#(name)` 沿路径逐级按投影所得槽类型判定。例如下方 `p.inner` 和 `p.inner.a` 均未对齐，若 `inner` 还有 `u8` 字段则该字节字段可正常借用。括号保留原判定，`ComptimeIfExpr` 继承[命中分支](08-comptime-and-metaprog.md#ct-eval-forms)的判定。
3. 通过指针（含接口指针）、引用或切片跳到独立存储时，若句柄所在槽未对齐，先对句柄执行未对齐加载。目标不继承句柄槽的未对齐状态，按目标类型和后续访问路径重新判定。原生指针的 `*e`、`e->m`、[判空调用](05-expressions-and-flow.md#op-optional-chain) `e?.method()`、切片下标 `e[i]` 和判空下标 `e?.[i]` 均适用。
4. [`IfExpr` 选择左值](05-expressions-and-flow.md#branch-result-type)时，只要一个非发散分支的地点未对齐，结果就带未对齐标记。按值形成独立结果时，各分支从原地点取值仍须遵守下文限制。

下例中，即使 `p: *Packet` 来自[指针运算](02-types-and-conversions.md#type-builtin-compound)，`p->id` 仍是未对齐的字段访问。若通过 [`ptrCast`](02-types-and-conversions.md#conv-ptrcast) 得到 `q: *u32`，则 `*q` 不带字段的未对齐状态。解引用时实际地址的对齐要求见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)。

**未对齐访问的操作限制**

按值读取未对齐字段或元素时，若不能从[临时宿主部分移出](03-memory-and-ownership.md#mem-raii-move)，须满足[拷贝构造](03-memory-and-ownership.md#mem-struct-copy)要求。两种情况均执行未对齐加载。手动移出的取址条件见 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move)。对未对齐的可写地点进行[复合赋值](05-expressions-and-flow.md#op-compound-assign)时，只能使用内置标量算术运算，不能调用自定义 `__iop__` 或 `__op__`。

对带有未对齐状态的表达式执行以下操作报编译错误。编译器不会为只读借用自动拷贝。需要借用时，可先按值取到对齐的局部变量中。

1. 绑定[可写引用](04-calls-and-lifecycle.md#call-param-ref)或[只读引用](04-calls-and-lifecycle.md#call-param-const-ref)，包括形参、局部变量、字段和引用返回。将槽位传给 [`std.core.swap`](../std/memory.md#槽位交换) 也属于引用绑定。
2. 直接传给 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward) 的转发形参，作为 [`ct-for`](08-comptime-and-metaprog.md#ct-for) 的引用别名源，或按 [`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref) 引用捕获。
3. 调用 `&self` / `&const self` 方法，包括运算符、用户定义的 [拷贝赋值](03-memory-and-ownership.md#mem-copy-assign)与[移动赋值](03-memory-and-ownership.md#mem-move-assign)、`toString`、`for-in` 脱糖和判空链内的调用，如指向打包结构体的 `p` 调用 `p?.inner.method()`。[显式析构](04-calls-and-lifecycle.md#drop-raii-aggregate)也受此限制，包括平凡类型。
4. 用 `&` 或 `std.builtin.addrOf` 取址，包括取指针或切片槽自身的地址，如 `&p.raw`。
5. 将数组转为切片，或通过范围下标切片，见 [`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr) 与 [`op-indexing-slicing`](05-expressions-and-flow.md#op-indexing-slicing)。

```ink
struct Inner { var a: i32; }

#[packed]
struct Packed {
    var tag: u8;
    var xs: array[i32, 2];
    var inner: Inner;
    var raw: *Inner;
}

template[T: type]
func accept(forward x: T) -> void {}

#[noncopyable]
struct Id { var value: u32; }

#[packed]
struct Packet { var kind: u8; var id: Id; }

func unpack(p: *Packet) -> u32 {
    const id = Packet(1, Id(42)).id;               // 从临时 Packet 移出
    // const copy = p->id;                         // 编译错误，按值读取持久字段需要拷贝，Id 不可拷贝
    // const taken = move(p->id);                  // 编译错误，未对齐字段不能取可写地址
    // const r: &Id = p->id;                       // 编译错误，字段未对齐
    // const s: &const Id = comptime if (true) p->id else id; // 编译错误，命中未对齐字段
    // accept(Packet(1, Id(42)).id);               // 编译错误，临时宿主的未对齐字段也不能直接转发
    return id.value;                               // 返回 42
}

func packedPlaceDemo(buf: *Inner) -> void {
    var p = Packed(tag = 0, xs = [1, 2], inner = Inner(a = 3), raw = buf);
    const pp: *Packed = &p;                        // OK: 局部 Packed 整体对齐为 1 字节
    const tag: *u8 = &p.tag;                       // u8 只要求 1 字节对齐，允许取址
    accept(p);                                     // OK: 以 MutRef 转发整个局部对象
    // accept(p.xs[0]);                             // Error: 未对齐的数组元素不能直接转发
    const x: i32 = p.xs[0];                        // OK: 按值读取由编译器执行未对齐加载
    p.xs[0] += 1;                                  // OK: 内置标量算术复合赋值
    const ok: *i32 = &p.raw->a;                    // OK: 解引用独立 *Inner 后重置对齐状态（等价于 &(*p.raw).a）
    // const bad1 = &p.xs[0];                      // Error: layout-packed（沿数组下标传播未对齐状态）
    // const bad2 = &p.inner.a;                    // Error: layout-packed（沿内嵌 struct 字段传播未对齐状态）
    // const bad3 = &p.raw;                        // Error: layout-packed（取 raw 字段槽位自身地址仍未对齐）
    // const bad4 = &(*pp).xs[0];                  // Error: layout-packed（解引用 *Packed 后进入其字段重新触发）
    // p.xs[0].__deinit__();                       // Error: 未对齐字段的元素不能显式析构
    _ = (pp, tag, x, ok);
}
```

### layout-align

**显式对齐 `#[align(N)]`** `[DONE]`

`#[align(N)]` 的有效对齐为 `max(NaturalAlign, N)`，因此 `#[align(1)]` 保持自然对齐。`N` 可使用模板值参数或编译期表达式。适用目标、数值范围及与 `#[packed]` 的互斥条件见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)。

| 标注位置 | 布局效果 |
| --- | --- |
| 类型 `T` | 类型尺寸向上圆整到有效对齐的整数倍，保证数组与切片步幅对齐。派生类的对齐不低于直接基类对齐、本级字段对齐和 `N` 三者的最大值 |
| 实例字段 | 字段偏移按 `max(align(FieldTy), N)` 对齐，宿主类型的对齐至少为该值。`union` 字段偏移见 [`mem-union-pod`](03-memory-and-ownership.md#mem-union-pod) |
| `static var/const` 字段或运行期全局变量 | 只提高该存储槽的符号对齐，不改变变量类型或宿主布局。对 `var buf: VarTy` 取址仍得到 `*VarTy`，可用于 `ptrCast` 与原地构造 `new[ptr]` |

- [`typeInfo(T).align.value()`、`typeInfo(T).size.value()`](10-reflection.md#meta-reflect-comptime) 和[运行期反射](10-reflection.md#reflect-runtime)的 `runtimeAlignOf(obj)`、`runtimeSizeOf(obj)` 返回调整后的类型对齐和尺寸。
- 顶层和成员 `TypedVarDecl` 均为单绑定，属性只作用于该绑定。局部栈槽需要更高对齐时，可用下例的 `SimdBuf` 包装。
- 内嵌字段的访问对齐要求见 [`layout-packed`](#layout-packed)。
- `#[repr("C"), align(N)]` 在 C ABI 标量对齐基础上应用上述规则。FFI 资格见 [`layout-repr-c`](#layout-repr-c)。
- 栈槽和 [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete) 中的堆分配及释放均遵守 `align(T)`，包括过对齐类型。

```ink
#[repr("C"), align(64)]
struct CacheLineCounter {
    public var value: u64;
}

template[T: type]
struct InlineStorage {
    #[align(typeInfo(T).align.value())]
    private var raw: array[u8, typeInfo(T).size.value()];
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

**枚举存储与 `#[tag(IntType)]`** `[DONE]`

判别值定型与范围检查见 [`type-enum-discriminant`](02-types-and-conversions.md#type-enum-discriminant)，存储类型的反射查询见 [`reflect-enum`](10-reflection.md#reflect-enum)。[纯编译期枚举](08-comptime-and-metaprog.md#ct-only-types)没有目标 ABI 存储类型。以下布局规则仅适用于运行期枚举。

非空 `enum` 直接存储当前变体声明的判别值，禁止重映射为内部序号。属性目标和参数见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)。

| 非空枚举的标注 | 存储与 ABI 表示 | FFI 安全 |
| --- | --- | --- |
| `#[tag]` 和 `#[repr("C")]` 均未标注 | 选择能容纳全部判别值的最小定宽整数类型。有负值时选有符号类型，否则选无符号类型 | 否 |
| `#[tag(IntType)]`，可同时标注 `#[repr("C")]` | 直接以 `IntType` 为存储类型，保留 `isize`、`usize` 的类型身份。尺寸、对齐和 ABI 表示均与 `IntType` 相同 | 是 |
| 仅 `#[repr("C")]` | 存储类型与判别值定型类型相同，按[目标 C ABI](../architecture/sema/session.md#arch-sema-target) 的有符号 `int` 布局。判别值超出范围时报编译错误，须用 `#[tag(IntType)]` 显式扩宽 | 是 |

空枚举无合法值。`#[tag(...)]` 和 `#[repr("C")]` 均未指定时没有判别值存储类型，按 [`layout-struct-default`](#layout-struct-default) 占 1 字节，对齐为 `1`。指定任一属性时沿用表中的存储类型和布局。无论如何标注，空枚举均不能用于 C ABI 签名、C 外部变量、`#[repr("C")]` 复合类型字段或 FFI 指针目标。

跨 FFI 或裸指针边界的判别值有效性见 [`layout-ffi-validity`](#layout-ffi-validity)。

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

**`union`、裸指针与 FFI 的有效位型** `[DONE]`

运行期跨字段读取、裸指针读取和 FFI 传值共用以下有效位型规则。即使满足 [`layout-repr-c`](#layout-repr-c) 或 [`layout-enum-tag`](#layout-enum-tag) 的布局要求，传入或读出非法位型仍属 UB。

**全位模式有效的类型**

全部内置整型、`f32`、`f64` 及仅由它们递归构成的 `array`、`struct`、`union` 接受任意位模式。按 [`mem-union-plain`](03-memory-and-ownership.md#mem-union-plain) 跨字段读取时，即使涉及未指明但已冻结的填充字节，这些类型仍得到合法值。

**受限有效位型**

| 类型 | 有效值 |
| --- | --- |
| `bool` | 单字节 `0x00`（`false`）或 `0x01`（`true`） |
| `char` | 32 位无符号 Unicode 标量值，范围为 `0x0000..=0xD7FF` 或 `0xE000..=0x10FFFF` |
| 原生指针和函数值 | 空表示和非空槽要求见 [`layout-pointer-abi`](#layout-pointer-abi) |
| 运行期反射句柄 | 按 [`layout-pointer-abi`](#layout-pointer-abi) 检查。例如，将有效的字段句柄按方法句柄读出不满足位型要求，按原类型按位复制仍保留有效位型 |
| 任务句柄 | 见 [`layout-task`](#layout-task) |
| 封闭 `enum` | 非空枚举的物理判别槽必须存放某个已声明变体的判别值。空枚举见 [`layout-enum-tag`](#layout-enum-tag) |

**递归范围与判定时机**

- 结构体逐字段、定长数组逐元素递归判定。适用于 FFI 中的 `#[repr("C")] struct`（含 `#[repr("C"), packed]`）、`union` 字段内嵌的结构体及数组、多维数组和结构体内的数组。Ink 内部经 `ptrCast` 或裸指针读取普通 `unmanaged` 的 `struct` 或 `tuple` 时，同样逐字段或逐分量判定。
- 按值跨 FFI 传递 `#[repr("C")] union` 时，无须全部重叠字段同时有效。运行期读取字段 `u.f` 须符合 [`mem-union-pod`](03-memory-and-ownership.md#mem-union-pod) 的访问规则，读出的字节须满足该字段类型的递归有效位型。
- 传递原生数据指针时，只检查指针槽本身，包括嵌套在结构体或数组中的指针。允许把指向未初始化缓冲区的 `*T` 作为输出参数。通过 `*p` 或成员访问读取 `T` 时，目标存储才须满足 `T` 的递归有效位型。

**外部数据与裸指针边界**

这些规则覆盖 `#[linkImport]` 函数的返回值和外部调用方传给 `#[linkExport]` 函数或非 Ink ABI 回调的实参。Ink 读取外部代码经输出指针写入的内存、读取导入或被外部修改的全局变量，以及经 `ptrCast` 或 `fromAddr` 构造裸指针后解引用读取时，也须遵守这些规则。两种指针操作分别见 [`conv-ptrcast`](02-types-and-conversions.md#conv-ptrcast) 和 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)。

Ink 不在 FFI 边界为 `enum`、`bool`、`char` 或嵌套聚合插入隐式校验陷阱。后端可根据前三者的有效值域优化分支。调试或校验模式可在读取边界执行诊断性检查，语言不保证此类检查触发可恢复陷阱。

若外部 C 接口可能传入或返回枚举未列举的值（如可扩展错误码、协议版本号或位掩码），建议在 FFI 签名和 `#[repr("C")]` 字段中使用对应的底层整数类型，在 Ink 侧显式校验后转换为 `optional[E]` 或 `E`。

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

func parseStatus(raw: u8) -> optional[Status] {
    if (raw == 0) {
        return optional[Status](Status.Ok);
    }
    if (raw == 1) {
        return optional[Status](Status.Err);
    }
    return optional[Status]();
}
```

---

## 2. 调用约定（`#[abi(...)]`）、外部链接与符号命名

`#[abi(...)]` 为函数选择调用约定，为外部全局变量选择链接 ABI。`#[repr("C")]` 控制类型布局，`#[linkImport]` 和 `#[linkExport]` 控制链接方向。

### ffi-abi

**函数类型身份、`#[abi(...)]` 名称与目标支持** `[DONE]`

省略 `#[abi(...)]` 时采用 Ink ABI。`func_ptr(...) -> R` 仅使用 Ink ABI，在该类型上指定 `#[abi(...)]` 时，语义检查报编译错误。其他属性目标与实参绑定见 [`attr-model`](08-comptime-and-metaprog.md#attr-model) 和 [`attr-meta-enums`](08-comptime-and-metaprog.md#attr-meta-enums)。显式指定 ABI 时，先按大小写精确匹配下表的五个名称。

再按目标和后端检查活跃路径上的声明、`FuncType` 和 `LambdaExpr`。Layer 1 的 `#if` 已裁剪分支和 `comptime if` 未命中分支不做目标校验。当前目标不支持指定约定或 C 变参时，必须报编译错误。跨平台代码可用 `#if` 根据 `target.os`、`target.arch` 和 `target.backend` 选择。

| `#[abi(...)]` | 裸 `'...'` 变参 | 目标平台支持范围 |
| :--- | :---: | :--- |
| `"C"` | 目标及后端支持时允许 | 所有支持 C FFI 的目标，使用目标默认 C ABI（如 Windows x64 的 Microsoft x64、Linux/macOS x64 的 SysV AMD64、AArch64 的 AAPCS64、x86-32 的 `cdecl`） |
| `"cdecl"` | 目标支持时允许 | 原生 x86-32（调用方清栈）及 Windows x86-64（Win64 标准 C 约定） |
| `"stdcall"` | 禁止 | 原生 x86-32（被调方清栈） |
| `"fastcall"` | 禁止 | 原生 x86-32（寄存器传参，被调方清栈） |
| `"vectorcall"` | 禁止 | 原生 Windows x86-32 和 x86-64（向量寄存器传参） |

- 非 Ink 函数签名须满足 [`layout-repr-c`](#layout-repr-c) 的按值边界。禁止 `forward` 和引用形参，传址使用 `*T` 或 `*const T`。闭包转换见 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable)。
- **C 系 ABI 的按值边界**。跨界传参或返回时，[就地构造保证](04-calls-and-lifecycle.md#drop-order)止于传出一侧的对象槽。接收一侧按平台约定取得该值，地址可以改变。即使两侧都是 Ink 定义，也不能依赖地址相同。例如，小型结构体的 `__init__` 若在字段中记录自身地址，经寄存器返回后，记录值仍是构造时的地址，未必等于调用方接收槽的地址。
- `FuncType` 的类型身份由 ABI、表示形式（`func` 或 `func_ptr`）、形参类型列表（含引用修饰）、是否有裸 `...` 及返回类型决定。类型判等、赋值、重载和单态化共用该判据。例如 `func_ptr(i32) -> i32` 与 `func(i32) -> i32` 的 ABI 相同，表示不同，是两种类型。即使目标机器约定相同，`"C"` 与 `"cdecl"` 仍是不同类型。运行期布局见 [`layout-pointer-abi`](#layout-pointer-abi)。
- 无论调用目标在编译期还是运行期确定，均不得将调用约定不兼容的地址直接解释为另一种入口。

#### ffi-c-variadic

**C 变参 `...` 与默认提升**

- 裸 `...` 只能出现在 `#[linkImport]` 顶层无体函数原型或 `FuncType` 末尾，前面至少有一个固定形参。例见 `func name(fixed: T, ...) -> R;` 和 `#[abi("C")] func(*const u8, ...) -> i32`。
- 仅限目标支持的 `"C"` / `"cdecl"`，因此 `func_ptr(i32, ...) -> void` 在语义检查时报编译错误。固定形参与返回值遵循 [`ffi-abi`](#ffi-abi)。任何带体函数（含导出函数）均不得定义 C 变参。Ink 不提供 `va_list` 消费原语。
- 普通方法、局部函数、接口、属性、装饰器和闭包由 `NormalParamList` 或 `LambdaParamList` 排除裸 `...`。同一签名或 `FuncType` 不得混用 C 变参和参数包，如 `func(Ts..., ...)`。
- 直接调用导入原型与经上述 ABI 的函数指针间接调用都先[展开实参包](07-generics.md#gen-packs-and-value-params)，再[绑定固定形参](04-calls-and-lifecycle.md#call-arg-syntax)。余下的 `...` 实参只能按位置传值，允许零项。逐项按展开后的表达式检查，须满足 [`layout-repr-c`](#layout-repr-c) 的按值边界。
  - 在对整项应用[默认定型](02-types-and-conversions.md#type-literal-default)之前，若该项仍是[未定型整数表达式](02-types-and-conversions.md#conv-implicit-literal)，则不能传入 `...`。检查时保留原表达式的未定型状态，不能用[候选筛选](04-calls-and-lifecycle.md#call-overload-context)试得的默认类型代替。直接调用时淘汰该候选，无可行候选或间接调用不符时报编译错误。需要 32 位 C `int` 时可写 `cast[i32](42)`。
  - 未定型浮点数仍按默认规则取 `f64`。已定型的实参按下表提升。不根据格式串推导或修正类型。
  - 裸 [`nullptr`](02-types-and-conversions.md#conv-nullptr) 无期望类型，须显式定型，如 `cast[*u8](nullptr)`。文本的传递方式见 [`layout-repr-c`](#layout-repr-c)。
- 变参按目标 C `int` 位宽提升。ILP32、LP64 和 LLP64 在此均使用 32 位 `i32`，目标查询见 [`arch-sema-target`](../architecture/sema/session.md#arch-sema-target)。

| 变参实参 | C ABI 传递类型 | 规则 |
| :--- | :--- | :--- |
| `f32` | `f64` | 无损提升 |
| `f64` | `f64` | 保持不变 |
| 窄于 C `int` 的有符号整数 | C `int` | 符号扩展，如 `i8`、`i16` 提升至 `i32` |
| `bool` 或窄于 C `int` 的无符号整数 | C `int`，不能容纳整个值域时用 C `unsigned int` | 零扩展，`false` 为 0，`true` 为 1 |
| 位宽不小于 C `int` 的整数及 `char` | 保持原类型 | `char` 对应 `u32` |
| FFI 安全 `enum` | 按其底层整数类型提升 | `#[tag(u8)]` 在 32 位 C `int` 目标上提升至 `i32` |
| 非空 `#[repr("C")]` `struct` / `union` | 保持原类型 | 不做标量提升，按目标平台 C ABI 变参聚合体规则按值传递 |
| `*T`、`*const T`、非 Ink `#[abi(...)]` 单槽裸函数指针 | 保持原类型 | 不提升，按目标 C ABI 指针宽度传递 |

以上提升只适用于 C 变参位置。固定形参与普通表达式仍遵循 [`conv-numeric-explicit`](02-types-and-conversions.md#conv-numeric-explicit)。

```ink
#[abi("C")]
#[linkImport("printf")]
func cPrintf(fmt: *const u8, ...) -> i32;           // OK: 目标支持 C 变参时合法

#if (target.backend == TargetBackend.AOT && target.os == TargetOS.Windows && target.arch == TargetArch.X86)
#[abi("stdcall")]
#[linkImport("GetStdHandle")]
func getStdHandle(nStdHandle: u32) -> *u8;          // OK: AOT Windows x86 非变参 stdcall
#else
#[abi("C")]
#[linkImport("GetStdHandle")]
func getStdHandle(nStdHandle: u32) -> *u8;          // OK: 其他目标显式选用平台默认 C ABI
#endif

// #[abi("vectorcall")] #[linkImport] func bad1(x: i32, ...) -> i32; // Error: vectorcall 禁止变参
// #[abi("stdcall")]    #[linkImport] func bad2(x: i32, ...) -> i32; // Error: stdcall 禁止变参（所有目标均报错）
// #[abi("fastcall")]   #[linkImport] func bad3(x: i32, ...) -> i32; // Error: fastcall 禁止变参（所有目标均报错）
// #[abi("unknown")]    #[linkImport] func bad4(x: i32) -> i32;      // Error: 非法 ABI 名称

func callVarargDemo(fmt: *const u8, b: bool, small: i8, half: f32) -> void {
    // b -> i32(zext), small -> i32(sext), half -> f64(fpext), cast[i32](42) -> i32, cast[*u8](nullptr) -> *u8
    _ = cPrintf(fmt, b, small, half, cast[i32](42), cast[*u8](nullptr));
    // _ = cPrintf(fmt, 42);                        // 编译错误，变参位置的整数未定型
    // _ = cPrintf(fmt, (40 + 2));                  // 编译错误，整项仍是未定型整数
    // _ = cPrintf(fmt, nullptr);                   // Error: 裸 nullptr 缺少目标类型，禁止直接传入 '...'
    // _ = cPrintf(fmt, "hello");                   // Error: string 为 RAII 拥有型非 FFI 安全类型
}

func callVarargPtr(send: #[abi("C")] func(i32, ...) -> void) -> void {
    send(1);                                      // 固定形参将 1 定型为 i32
    send(1, cast[i32](40 + 2), 1.5);             // 变参为 i32、f64
    // send(1, -1);                                // 编译错误，第二项是未定型整数
}
```

### ffi-link-symbol

**外部符号与不透明类型** `[DONE]`

导入、导出及链接 ABI 的适用目标和签名见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)。函数的调用约定和按值签名检查见 [`ffi-abi`](#ffi-abi)。

- **链接方向**。对函数与全局变量，`#[linkImport]` 对应 `Linkage = import`，`#[linkExport]` 对应 `Linkage = export`，缺省为 `Linkage = none`。通过模块 `import` 引入声明不改变其链接方向。
- **Ink 跨模块引用**。编译器可为已合法绑定的私有依赖生成[跨模块符号](../architecture/sema/emission.md#arch-sema-emission)，例如[默认实参](04-calls-and-lifecycle.md#call-overload-viable)引用的私有函数。机器层的链接属性不改变声明的[源码可见性](01-basic-concepts.md#basic-vis-default)或 FFI 链接方向。最终链接时找不到所需定义，报链接错误。若允许推迟解析，动态加载时仍找不到定义则报加载错误。
- **外部全局变量的 ABI**
  - 默认链接允许任意合法的运行期全局变量类型，直接使用基础符号名。
  - `#[abi("C")]` 选择目标平台的 C 数据符号修饰。变量类型必须满足 [`layout-repr-c`](#layout-repr-c) 的 FFI 安全条件，允许非空定长数组和不可移动的 FFI 安全结构体。
  - 符号名、变量类型和 `#[repr("C")]` 均不隐式选择 C 链接。若变量存储函数指针，类型上的 `#[abi(...)]` 只决定所指函数的调用约定。
- **函数和全局变量的外部符号名**
  - 省略实参时，以声明的非修饰标识符为基础符号名。指定字符串时，以编译期求值结果为基础符号名，允许在编译期拼接。
  - 导入和导出均在目标平台修饰前检查基础符号名的完整[字符串内容](02-types-and-conversions.md#type-string)。空串或任意位置含 `U+0000`（NUL）的名称均报编译错误，不得在 NUL 处截断。
  - **目标平台修饰**仅作用于 C 系 ABI。Mach-O 为 C 函数和变量加前导下划线，ELF 使用基础名称。Windows x86-32 的 C 变量及 `"C"` / `"cdecl"` 函数使用 `_name`，`"stdcall"` 用 `_name@N`，`"fastcall"` 用 `@name@N`。Windows x86-64 的 C 变量及 `"C"` / `"cdecl"` 函数保留基础名称。两个 Windows 目标的 `"vectorcall"` 均使用 `name@@N`。Ink ABI 始终使用基础名称。
- **导入函数与全局变量**
  - [模块顶层](01-basic-concepts.md#basic-decl-context)的无体函数原型 `func ...;` 必须标注 `#[linkImport]`。
  - 导入全局变量必须省略初始化器。其他顶层变量和常量的初值要求见 [`basic-global-init`](01-basic-concepts.md#basic-global-init) 与 [`ct-var-scope`](08-comptime-and-metaprog.md#ct-var-scope)。
- **FFI 不透明类型**。无体声明 `struct Name;` 或 `union Name;` 仅允许在模块顶层使用，禁止模板头。必须标注 `#[linkImport]`、`#[repr("C")]` 或两者。三种形式等价，均只声明类型身份，`Linkage = none`，不生成外部符号。
  - 不透明声明不能带 `BaseClause`，属性限制见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)。不同模块中的同名声明是不同名义类型，不能隐式互转。空结构体用 `{}`。
  - 允许作为可变或只读指针目标、透明别名目标及 `typeInfo`、`isUnmanaged`、`isMovable`、[`isCopyConstructible`、`isCopyAssignable`、`isMoveAssignable`](03-memory-and-ownership.md#mem-copy-protocol) 和[比较运算查询](05-expressions-and-flow.md#op-comparison-query)的实参。可传给仅在这些合法位置使用该类型的泛型。
  - 允许 `extend *Name` 和 `extend *const Name`。`extend Name` 只允许声明静态方法、`using` 与 `static comptime const`。
  - 禁止构造实例、按值使用或组成引用、数组、元组或切片。禁止解引用和类型化步进，也不能用于 `new`、原地构造、`allocBuffer` 或 `delete`，见 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound) 与 [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete)。
- **符号冲突**。同一链接单元按目标平台修饰后的最终符号名字节分组。[`basic-runtime-loading`](01-basic-concepts.md#basic-runtime-loading) 的受控追加在重定位前将本批与已装载的 Ink 符号一并分组核验。组内包括显式 Ink 导入和导出、实际参与外部链接的编译器生成定义，以及目标约定的[固定运行时入口](../architecture/codegen/emit.md#aot-运行时入口)。生成定义包括具有隐藏可见性的外链符号，排除本地链接。按精确名称检查，不保留整个名称前缀。
  - 同一符号重复导出或同时导入和导出均属冲突。导出重载函数须指定不同符号名，如 `#[linkExport("calc_i32")]`。
  - 同一符号允许重复导入。各声明的符号种类须一致。函数的[完整函数类型](#ffi-abi)须相同，全局变量的类型和只读性须分别相同。类型判等见 [`ffi-type-key`](#ffi-type-key)。这些检查不能验证任意外部原生实现的实际签名。
  - 除下项按固定入口核验的桥接外，生成定义的名称只供对应实体使用。不同实体同名，或显式外部声明占用该名称，均属冲突。已有声明的同一实体按其来源只计一次。相同身份的可合并副本还须满足 [`ffi-shared-definition`](#ffi-shared-definition)。
  - 固定运行时入口由配套运行时提供。唯一允许替换默认实现的是编译器为[全局分配器](03-memory-and-ownership.md#mem-new-delete)生成的成对分配与释放桥接。普通导出即使签名相同也不得提供这些入口。同名导入须满足入口的符号种类和目标 ABI 契约，不取得提供权。
  - 例如 ELF 目标上，`#[abi("C")] #[linkExport("__ink_heap_alloc")] func f() -> i32 { return 1; }` 在编译时与分配入口冲突。仅名称前缀相同的 `__ink_heap_alloc_stats` 不触发此项限制。
  - 在具备判定条件的最早阶段报告。同一编译包内的冲突一律报编译错误，包括不同模块中未使用的导入。跨包冲突报链接错误。仅在动态加载时才能发现的冲突报加载错误。
- **导入函数的函数值类型**。与对应 ABI 的普通函数采用同一套[函数值转换规则](02-types-and-conversions.md#conv-implicit-callable)。
- **互斥约束**。`#[linkImport]` 与 `#[linkExport]` 互斥。与 `#[init]` 的组合限制见 [`basic-init-hook`](01-basic-concepts.md#basic-init-hook)。

```ink
#[linkImport] struct Window;                           // 仅声明类型身份，不查找符号
// #[linkImport("NativeWindow")] struct Handle;        // 编译错误，不透明类型不能指定符号名

#[linkImport] var inkCounter: i32;                       // Windows x86-32 查找 inkCounter
#[abi("C")] #[linkImport] var cCounter: i32;            // Windows x86-32 查找 _cCounter
#[abi("C")] #[linkExport] var table: array[i32, 4] = [0; 4];
// #[abi("C")] var localOnly: i32 = 0;                  // Error: 缺少链接方向
// #[abi("C")] #[linkImport] var label: string;         // Error: string 非 FFI 安全
// #[abi("stdcall")] #[linkImport] var count: i32;      // Error: 全局变量不接受函数调用约定

#[linkImport("ext_ink_fn")]
func extInkFn(x: i32) -> i32;                                    // OK: 默认 Ink ABI 外部导入函数
// #[linkImport("abc\0def")] func readData() -> void;             // 编译错误，符号名中间含 NUL
// #[linkExport("count" + "\0")] var count: i32 = 0;             // 编译错误，拼接结果末尾含 NUL

#[abi("C")]
#[linkImport("c_fn")]
func extCFn(x: i32) -> i32;                                      // OK: C ABI 外部导入函数

func linkImportFnValueDemo() -> i32 {
    const fInk: func(i32) -> i32 = extInkFn;                     // OK: 默认 Ink ABI 双槽函数值
    const fC: #[abi("C")] func(i32) -> i32 = extCFn;             // OK: C ABI 单槽裸函数指针
    const fInferred = extInkFn;                                  // OK: 推导类型为 func(i32) -> i32
    return fInk(2) + fC(3) + fInferred(4);
}
```

同一链接单元的另一模块若按 `extCFn` 的声明导入 `c_fn`，只改本地函数名或形参名可以通过检查。若把 `x` 的类型改为 `f64`，两份声明在同一包内时报编译错误，分属两个独立编译的包时报链接错误。

### ffi-library-boundary

**动态库的外部接口与兼容范围** `[DONE]`

普通 `public` 只决定 [`basic-vis-default`](01-basic-concepts.md#basic-vis-default) 所述的源码可见性。供原生宿主跨版本使用的稳定接口以 [`ffi-link-symbol`](#ffi-link-symbol) 的显式 `#[linkExport]` 为基础。函数按 [`ffi-abi`](#ffi-abi) 选用目标支持的 C 系调用约定，数据选用 C 链接。库作者负责维持外部符号名、函数签名与调用约定、数据的类型与只读性以及跨边界类型的布局，见 [`layout-repr-c`](#layout-repr-c)。

Ink 内部符号与使用默认 Ink ABI 的外部接口仅供编译器和 ABI 版本兼容的产物互用。机器符号对动态链接器可见本身不提供跨版本兼容保证。装载范围见 [`basic-runtime-loading`](01-basic-concepts.md#basic-runtime-loading)。

---

## 3. 跨单元类型身份与共享定义

### ffi-type-key

**跨单元类型身份与精确判等** `[DONE]`

同一目标和 ABI 版本下，`TypeKey` 是规范类型身份的确定性字节编码。两个类型相同当且仅当完整的键相同。先展开[透明别名](02-types-and-conversions.md#type-alias-using)，按[基础模块绑定](02-types-and-conversions.md#type-builtin-representation)识别内置类型。声明和实例均使用定义方的身份，导入别名和请求实例化的模块不改变原模板实例的键。装饰器产物的归属见 [`meta-instantiation-output`](08-comptime-and-metaprog.md#meta-instantiation-output)。

**版本 3 的字节格式**

完整键为 `03 T`。首字节是格式版本，内部类型节点 `T` 不再写版本。下文的两位十六进制数各表示一个字节，字段按列出顺序紧接，无填充。编码固定用小端序，与目标内存字节序无关。

- `N` 表示非负计数或序号，用最短的无符号 LEB128 编码。每字节从低位起取 7 位，除最后一个字节外均置最高位。例如 0、127、128 依次编码为 `00`、`7F`、`80 01`。所有序号从 0 开始。
- `S` 先用 `N` 写 UTF-8 字节数，再写对应的字节，无终止符。`L(X)` 为用 `N` 编码的项数，后接各项 `X`。空串和空序列均只写 `00`。
- 整数值按其[规范类型位宽](02-types-and-conversions.md#type-builtin-scalar)编码，有符号数用补码。`usize` 和 `isize` 取目标位宽。

**类型节点共享**。把一个完整键内的类型编码为有向无环图。每个键从空表开始，按字段顺序深度优先遍历，包含声明路径、模板实参和值载荷中所有出现 `T` 的位置。

1. 首次遇到某个规范类型时，在写子项前分配下一个连续序号，按下表写出节点本体。序号从 0 开始，首次写入时省略。规范类型按下表的标记与全部字段结构判等，透明别名和底层存储是否共享不影响判等。
2. 再次遇到同一类型时，只写 `00 N`，其中 `N` 引用已写完的该节点，不分配新序号。`00` 仅在 `T` 位置表示回引。引用未完成或尚未出现的节点、重复写出相同节点本体均为非法编码。
3. 独立编码声明路径 `S L(D)` 时也从空表开始。所有用完整键或独立路径排序的规则均比较当前格式的规范字节，具体使用时机见[启动顺序](01-basic-concepts.md#basic-init-order)。

| 类型节点 `T` | 标记及后续字段 |
| --- | --- |
| `i8`、`i16`、`i32`、`i64` | 依次为 `01`、`02`、`03`、`04` |
| `u8`、`u16`、`u32`、`u64` | 依次为 `05`、`06`、`07`、`08` |
| `isize`、`usize`、`f32`、`f64` | 依次为 `09`、`0A`、`0B`、`0C` |
| `bool`、`char`、`void`、`string`、`type` | 依次为 `0D`、`0E`、`0F`、`10`、`11` |
| `*T`、`*const T`、`&T`、`&const T` | 依次为 `21`、`22`、`23`、`24`，后接 `T` |
| `slice[T]`、`mut_slice[T]` | `25 T`、`26 T` |
| `array[T, n]`、`tuple[Ts...]` | `27 T usize(n)`、`28 L(T)` |
| `Code[Kind]` | `29 S`，写 [`CodeKind`](08-comptime-and-metaprog.md#meta-quote-splice) 的变体名 |
| `func`、`func_ptr` | 分别以 `2A`、`2B` 开头，后接 `S L(T) B T`。按 [`ffi-abi`](#ffi-abi) 依次写 ABI 名（Ink 为空串）、固定形参类型、裸变参标志（无 `00`、有 `01`）、返回类型 |
| 名义类型、接口和[匿名闭包](04-calls-and-lifecycle.md#closure-type-anon) | `30 S L(D)`。写以 `.` 分隔的[规范模块路径](01-basic-concepts.md#basic-module-path)，再写从最外层宿主到当前声明或表达式的路径。其余 `std.builtin` 声明同样按此编码。到达名义类型只写路径及实参，不递归展开字段、方法或基类 |

**声明路径与展开位置**

每层 `D` 为 `K S L(P) L(A) L(M)`，依次写种类、名称、位置、模板实参和转发模式。沿词法路径只记录下列种类的宿主和目标。变量、字段、普通语句块等不另设一层。

- `K` 的 `01` 至 `06` 依次对应 `struct`、`class`、`union`、`enum`、`interface`、`attribute`。不透明类型保留声明种类，自定义属性记录使用属性声明。`07` 至 `0B` 依次对应 `func`（含方法和局部函数）、`extend`、`lambda`、`decorator`、`using`。名称取展开后的声明名，无名时用空串。
- 对[实例私有产物](08-comptime-and-metaprog.md#meta-instantiation-output)及其内部实体，在产物词法路径前插入一层 `K = 0C` 和宿主实例完整 `L(D)` 中的各层。`0C` 层的 `S` 写宿主定义模块路径，三个序列均为空。外层模块路径也取宿主定义模块。不同宿主实例由其完整实参区分，同一宿主的不同产物按下文的展开位置区分。
- `using` 仅在其右侧定义新实体时作为该实体的词法宿主。例如 `template[T: type] using F = typeof(lambda(x: T) -> T { return x; });` 中，闭包的路径含 `F` 及其实参。仅为已有类型取别名不增加路径层。
- 除上文单列的 `0C` 层外，对 `K` 为 `01` 至 `06` 的非局部声明，若没有下述展开点，`L(P)` 为空。其余各层先由外到内写出该层经历的所有展开点，再写本层声明或表达式的引入关键字位置，末项的产物序号为 0。这样能区分同名局部类型、仅凭约束共存的[重载](01-basic-concepts.md#basic-overload-dims)和因[卫生隔离](08-comptime-and-metaprog.md#meta-quote-hygiene)可同名的私有顶层辅助声明。成员能否共存见 [`basic-namespace-single`](01-basic-concepts.md#basic-namespace-single)。

每项 `P` 为 `S N N`，依次写原始 Token 所在的规范模块路径、该 Token 在模块[词法流](../Ink-Lexical-Rules.md#12-与预处理器及主文法的词法接口契约)中的序号（条件裁剪前）和产物序号。只有以下操作贡献展开点，条件选择和 `${ ... }` 分支本身不增加位置项。

| 操作 | 定位 Token 与产物序号 |
| --- | --- |
| [片段拼接](08-comptime-and-metaprog.md#meta-quote-splice) | `$`，按拼接后平铺的直接产物顺序编号。序列拼接的 `...` 不重复计入。产物内部的节点沿用该产物序号 |
| [装饰器生成](08-comptime-and-metaprog.md#meta-expand-order) | `@`，按各目标列表中的直接产物顺序编号。包装函数体不改变原声明的位置 |
| [包展开](07-generics.md#gen-packs-and-value-params) | `...`，取展开项下标 |
| [`comptime for`](08-comptime-and-metaprog.md#ct-for) | `for`，取迭代轮次 |

同一展开结果执行多次仍使用同一身份。不得写入本机文件路径、会话编号、地址、后端名、查询或加载顺序。

**实例与值**

按[规范单态化键](07-generics.md#gen-packs-and-value-params)编码各层。模块路径、外层宿主路径与本层的 `K S L(P)` 标识 `TemplateDeclId`。`L(A)` 和 `L(M)` 分别写本层的 `CanonicalArgs` 和 `ForwardModes`，非模板层两项均为空序列。

- 每个模板形参对应一个 `A`。类型实参为 `00 T`，值实参为 `01 T V`，其中 `T` 为值的规范类型，`V` 为下表的载荷。包为 `02 L(A)`，包内逐项按非包实参编码，空包也保留该项。
- 每个 `M` 占一字节。[`MutRef`、`ConstRef`、`OwnedRvalue`](04-calls-and-lifecycle.md#call-param-forward) 依次为 `00`、`01`、`02`。例如 `f[i32]` 中同一 `Local` 在前两种模式下的键不同。

| 值的类型 | 载荷 `V` |
| --- | --- |
| 整数、`bool`、`char` | 整数按上述整数格式，`false`、`true` 分别用 `00`、`01`，字符写 `u32` 标量值 |
| `string`、`type` | 分别写字符串内容 `S`、所指类型 `T` |
| 枚举 | 写[判别值定型类型](02-types-and-conversions.md#type-enum-discriminant)的 `T` 和该类型的整数值，纯编译期枚举同样适用 |
| 数组、元组、结构体 | `L(V)`。按下标或[实例字段声明顺序](#layout-struct-default)递归编码，各项类型由外层类型确定，不写内存填充 |

**类型键测试向量**

以下为完整键，目标 `usize` 为 64 位。设已导入模块 `m`，其中声明了 `public using I = i32;`、`public struct S {}`、`template[Ts: type...] public struct P {}` 和 `template[n: i16] public struct V {}`。

| 输入 | 十六进制字节 |
| --- | --- |
| `i32` 或 `m.I` | `03 03` |
| `usize`、`u64` | 分别为 `03 0A`、`03 08` |
| `array[i32, 2]` | `03 27 03 02 00 00 00 00 00 00 00` |
| `tuple[i32, bool]` | `03 28 02 03 0D` |
| `*const i32` | `03 22 03` |
| `func_ptr(i32) -> i32`（下称 `F`） | `03 2B 00 01 03 00 00 01` |
| `func_ptr(F) -> F` | `03 2B 00 01 2B 00 01 03 00 00 02 00 00 01` |
| `m.S` | `03 30 01 6D 01 01 01 53 00 00 00` |
| `m.P[]` | `03 30 01 6D 01 01 01 50 00 01 02 00 00` |
| `m.P[i32]` | `03 30 01 6D 01 01 01 50 00 01 02 01 00 03 00` |
| `m.P[m.I, i32]` | `03 30 01 6D 01 01 01 50 00 01 02 02 00 03 00 00 01 00` |
| `m.V[-2]` | `03 30 01 6D 01 01 01 56 00 01 01 02 FE FF 00` |

以 `F` 为例，最后两字节 `00 01` 引用形参 `i32`。改成 `03`、`00 00` 或 `00 02` 均非法。令 `T₀ = i32`、`Tₙ₊₁ = func_ptr(Tₙ) -> Tₙ`，`T₃₀` 的完整键为 182 字节，`T₁₂₈` 为 771 字节。按键排序时 `tuple[i32, i32]` 的第二个元素用 `00 01` 回引，故排在 `tuple[i32, i8]` 的 `01` 之前。

若模块 `p` 仅含 `func f() -> void { comptime for (i in 0..2) { struct X {} } }`，则 `func`、`for`、`struct` 的 Token 序号分别为 0、8、17。首轮局部类型 `X` 的完整键为 `03 30 01 70 02 07 01 66 01 01 70 00 00 00 00 01 01 58 02 01 70 08 00 01 70 11 00 00 00`。第二轮仅将 `08` 后的轮次字节改为 `01`。

**比较与兼容性**

- 链接和装载时须在重定位前核对[表头](#layout-pointer-abi)和类型键的格式版本。旧版键的产物必须重建，禁止混用或直接改写版本字节。
- [`TypeDesc.hash64`](#layout-type-desc) 对完整键计算 64 位 FNV-1a，算法随格式版本固定。有效描述符同址时可直接判等。异址时若哈希或键长不同则不等，否则逐字节比较完整键。不同键即使哈希相同也能共存。
- 类型缓存、符号生成、链接和装载不得因哈希相同而合并不同身份。涉及继承或接口实现的[动态匹配](02-types-and-conversions.md#conv-dyncast)和[编译期类型测试](05-expressions-and-flow.md#op-type-test-is)分别按各自的规则判定。

### ffi-shared-definition

**跨单元共享定义与取址** `[DONE]`

同一链接和装载环境内，各编译单元提供的共享定义按实体种类和完整身份逐一核对。声明路径和类型键按 [`ffi-type-key`](#ffi-type-key) 确定。

| 实体 | 跨单元身份 | 同一身份下须一致的内容 |
| --- | --- | --- |
| 具体类型 | `TypeKey` | 类型种类、基类与接口、按展开顺序的成员声明（含可见性、已定型签名和未定型模板的定义身份）、枚举判别值、目标布局和反射信息 |
| 函数或方法 | 定义模块与完整声明路径，包含各层宿主和函数自身的[单态化键](07-generics.md#gen-packs-and-value-params)（如有）。[包装](08-comptime-and-metaprog.md#meta-decorator-slots)后的各层沿用该声明和实例，以最终外层为第 0 层，每沿 `originalCall` 进入一层原实现，层号加一 | 具体签名、调用约定、展开并完成绑定的函数体，含隐式调用和编译期求值结果 |
| 运行期静态字段 | 直接声明该字段的宿主类型键与字段在[展开后](08-comptime-and-metaprog.md#meta-expand-order)的直接字段列表中的序号 | 类型、只读性、对齐、[初始化定义](01-basic-concepts.md#basic-global-init)，含重定位或动态初始化体 |
| [实例私有产物](08-comptime-and-metaprog.md#meta-instantiation-output)的顶层全局 | 宿主实例与该产物内的具体变量声明（含展开位置和绑定名） | 类型、只读性、对齐与初始化定义，含重定位或动态初始化体 |
| 类虚表、静态接口表 | 表种类与具体类型键，接口表还包含接口类型键 | [表头、父表、槽序及各槽对应的实现](#layout-pointer-abi) |

类型行依 [`gen-member-instantiation`](07-generics.md#gen-member-instantiation) 比较已形成的成员定义信息。各单元按需生成的方法实例集合不参与宿主类型比较。共享的具体方法体和各层包装体分别按函数行核对。

一致性检查以前端完成实例化后的语义结果和目标 ABI 为准，引用按目标实体身份和子偏移比较。后端指令编码和重定位后的地址不参与比较。链接冲突报链接错误，装载冲突报加载错误，均须在重定位前发现。

按 [`basic-runtime-loading`](01-basic-concepts.md#basic-runtime-loading) 追加装载时，将本批待加载定义与全部已加载定义一起比较。加载其他模块时，已有只读段、虚表和代码段的地址须保持稳定。

各单元取得[同一实例的静态字段](07-generics.md#gen-packs-and-value-params)或同一实例私有全局的地址时，结果必须一致。后续加载时核对原始初始化定义，复用已有存储并保留当前值。

各单元将同一函数实例[转换为同类型的单槽函数指针](02-types-and-conversions.md#conv-implicit-callable)时须取得同一入口，使[指针比较](05-expressions-and-flow.md#op-builtin-eq-string)结果不受实例化位置影响。直接调用仍可内联。类型描述符和反射句柄的判等分别见 [`ffi-type-key`](#ffi-type-key) 与 [`reflect-identity`](10-reflection.md#reflect-identity)。
