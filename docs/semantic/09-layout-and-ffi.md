# 09. 内存布局与 FFI `[DONE]`

本册定义 `struct` / `enum` 默认布局自由度、`#[repr("C")]`、`#[packed]` 与 `#[tag(IntType)]` 的内存布局契约、FFI 安全类型边界、`#[abi(...)]` 调用约定与 C ABI 变参规则，以及 `#[LinkImport]` / `#[LinkExport]` 外部链接符号与不透明类型规则。

- **前置参考**：[02-types-and-conversions.md](02-types-and-conversions.md)（`void`、不透明对象指针与枚举判别值）、[03-memory-and-ownership.md](03-memory-and-ownership.md)（`unmanaged` 与 `union` POD）、[04-calls-and-lifecycle.md](04-calls-and-lifecycle.md)（非 Ink `#[abi(...)]` 单槽裸函数指针）、[06-oop-and-interfaces.md](06-oop-and-interfaces.md)（值类型无 vptr）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`Attribute`、`TopLevelTypeDecl`、`StructDeclCore`、`UnionDeclCore`、`EnumDeclCore`、`EnumCaseDecl`、`TypeBody`、`FuncDecl`、`ParamList`）

---

## 1. 内存布局规则

### layout-pointer-abi

**指针、函数值与存在类型的目标 ABI 槽位与 GC 追踪契约** `[DONE]`

所有指针类与胖指针类内置表示的**槽位宽度与对齐均由编译目标 ABI 决定**（通过 [`arch-sema-target`](architecture.md#arch-sema-target) 查询目标数据指针与函数指针的大小和对齐，**不得**在语言规范或前端布局中硬编码 8 字节 / 16 字节；例如主流扁平 64 位目标及当前 InkVM 后端下数据指针与函数指针均为 8 字节、双槽胖指针为 16 字节，主流扁平 32 位目标如 ILP32 下为 4 字节、双槽胖指针为 8 字节）：

| 类型 | 槽位构成 | 宽度与对齐（目标 ABI） | GC 追踪槽 | FFI 安全 |
| :--- | :--- | :--- | :--- | :--- |
| `ptr[T]`、`const_ptr[T]`、`?ptr[T]`、`?const_ptr[T]` | 单槽 `{raw_ptr}`（1 个数据指针槽） | 目标 C ABI 数据指针大小与对齐（可空形态采用零值空指针表示） | 无（GC 忽略） | 当 `T` 为 FFI 安全类型或 FFI 不透明类型时是 |
| `class` 引用（含 `?MyClass`） | 单槽 `{obj_ptr}`（1 个数据指针槽） | 目标数据指针大小与对齐（可空形态采用零值空指针表示） | **`obj_ptr`**（强引用；移动式 GC 迁移时自动更新） | 否 |
| `string`（含 `?string`） | 单槽 `{obj_ptr}`（1 个数据指针槽；指向不可变 UTF-8 对象 `[Header \| len \| utf8_bytes... \| '\0']`，零内部指针） | 目标数据指针大小与对齐（可空形态采用零值空指针表示） | **`obj_ptr`**（强引用；堆字符串迁移时自动更新；`.rodata` 静态字面量与 `comptime` 物化串带静态只读对象头，GC 跳过搬迁与回收） | 否 |
| 非 Ink `#[abi(...)]` 函数类型（含可空形态 `?#[abi(...)] func(...) -> R`） | 单槽 `{fn_ptr}`（1 个函数指针槽） | 目标 C ABI 函数指针大小与对齐（可空形态采用零值空指针表示） | 无（非 GC 代码指针） | 当参数与返回类型均为 FFI 安全类型或 `void` 时是 |
| 默认 Ink ABI `func(...) -> R` | 双槽 `{fn_ptr, env_ptr}`（1 个函数指针槽 + 1 个数据指针槽） | 按目标 ABI 排布的双槽复合布局 | **仅 `env_ptr`**（可空 GC 闭包环境指针，无捕获 `lambda`、自由函数、`static` 方法与无捕获局部函数为 `null`）；`fn_ptr` 为非 GC 代码 / 适配桩指针，不追踪 | 否 |
| 运行期存在类型 `interface` | 双槽 `{data_ptr, vtable_ptr}`（2 个数据指针槽） | 按目标 ABI 排布的双槽复合布局 | **仅 `data_ptr`**（非空 GC 托管 `class` 对象引用）；`vtable_ptr` 指向 `.rodata` 静态虚表，不追踪 | 否 |
| `slice[T]`、`mut_slice[T]` | 双槽 `{ptr, len}`（1 个数据指针槽 + 1 个 `usize` 槽） | 按目标 ABI 排布的双槽复合布局 | 无（`IsStackOnly` 非拥有视图，见 [`mem-stack-only`](03-memory-and-ownership.md#mem-stack-only)；语句内借用 `class` 内部字段由 [`mem-quadrant`](03-memory-and-ownership.md#mem-quadrant) 与 [`escape-class-field-slice`](03-memory-and-ownership.md#escape-class-field-slice) 自动 Pin 保护） | 否 |

- **精确 GC 槽位契约**：编译器生成 StackMap / TypeMap 时，对双槽胖指针仅登记表中标明的 GC 追踪槽（`interface` 仅登记 `data_ptr`，默认 Ink ABI `func(...) -> R` 仅登记可空 `env_ptr`），严禁将 `vtable_ptr` 或 `fn_ptr` 误作 GC 堆指针扫描或改写。

### layout-struct-default

**默认 `struct` 内存布局** `[DONE]`

- 未标注 `#[repr("C")]` 或 `#[packed]` 的普通 `struct`，保留编译器布局优化自由（可按声明序排布或重排字段以减少对齐填充）。
- 所有 `struct` 均无隐藏虚表指针（无 vptr，见 [`value-no-inherit`](06-oop-and-interfaces.md#value-no-inherit)）。

### layout-repr-c

**`#[repr("C")]` 布局与 FFI 安全类型边界** `[DONE]`

- 标注 `#[repr("C")]` 的 `struct` 严格按**字段声明顺序**以及目标平台 C ABI 的标量对齐与尾部填充规则排布（内部目标查询接口见 [`arch-sema-target`](architecture.md#arch-sema-target)）。
- `#[repr("C")]` 结构体及 FFI 外部边界**禁止包含非 FFI 安全类型**，例如：
  - GC 托管 `class` 与 `string`（FFI 文本边界显式传递 `const_ptr[u8]` 与长度，或经静态字面量 / 显式 C 字符串指针传递）；
  - 运行期存在类型 `interface`（[`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)）；
  - `slice[T]` / `mut_slice[T]`；
  - `Weak[T]` / `GcRoot[T]`；
  - 默认 Ink ABI 的双槽胖函数指针 `func(...) -> R`（FFI 回调须使用带非 Ink `#[abi(...)]` 的单槽纯裸函数指针，宽度与对齐严格遵循目标 C ABI，见 [`layout-pointer-abi`](#layout-pointer-abi) 与 [`closure-fn-value`](04-calls-and-lifecycle.md#closure-fn-value)）。
- **FFI 安全指针、回调与枚举**：`ptr[T]`、`const_ptr[T]`、`?ptr[T]`、`?const_ptr[T]` 当 `T` 为 FFI 安全类型或 FFI 不透明类型（例如 `#[LinkImport] struct Opaque;` 配合 `?ptr[Opaque]`，见 [`type-void`](02-types-and-conversions.md#type-void)）时，参数与返回类型均为 FFI 安全类型或 `void` 的非 Ink `#[abi(...)]` 裸函数指针及其可空形态（见 [`layout-pointer-abi`](#layout-pointer-abi)），以及满足 [`layout-enum-tag`](#layout-enum-tag) 契约的 `#[repr("C")]` / `#[tag(IntType)]` 枚举，均属于 FFI 安全类型。

### layout-packed

**`#[packed]` 布局与未对齐访存防护** `[DONE]`

- `#[packed]` 将结构体字段对齐压至 1 字节。
- 为防止硬件未对齐访存导致未定义行为，**禁止**对 `#[packed]` 结构体的字段执行以下操作：
  1. 绑定至可写 `ref` 形参或直接取地址绑定至 `const ref` 形参（见 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref) 与 [`call-param-const-ref`](04-calls-and-lifecycle.md#call-param-const-ref)）；
  2. 通过 `&` 取 `ptr[T]` / `const_ptr[T]` 指针（见 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)）；
  3. 将其数组字段隐式转换为 `slice[T]` / `mut_slice[T]`（见 [`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr)）；
  4. 对其执行按引用闭包捕获 `[ref]` / `[const ref]`（见 [`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref)）。

### layout-enum-tag

**`#[tag(IntType)]`、`enum` 布局与 `#[repr("C")]` 正交组合** `[DONE]`

`#[repr("C")]` 保持纯 C ABI 布局职责，枚举底层判别值的精确整数类型由独立内置属性 `#[tag(IntType)]`（14 个硬保留内置属性之一，见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved) 与 [`attr-model`](08-comptime-and-metaprog.md#attr-model)）表达，两者正交组合：

- **`#[tag(IntType)]` 声明约束**：
  - 仅允许标注在 `enum` 声明上（`target = MetaTarget.Enum`，`repeatable = false`；禁止标注在 `struct` / `class` / `union` 或其他声明上）；
  - 接受且仅接受 **1 个编译期 `type` 位置实参**，该类型必须为内置整数类型之一（`i8`、`i16`、`i32`、`i64`、`u8`、`u16`、`u32`、`u64`、`isize`、`usize`；非整型或非 `type` 实参直接报编译错误）；
  - 同时决定该枚举的判别值定型与范围校验类型（见 [`type-enum-discriminant`](02-types-and-conversions.md#type-enum-discriminant)）以及物理 tag 槽位的整数表示。
- **四种布局组合契约**：
  1. **无 `#[tag]` 且无 `#[repr("C")]`**（默认）：编译器保留完整布局优化自由（可自由选取能容纳全部判别值的最小整型作为物理 tag、重排载荷字段或利用无效位做 niche 优化），不属于 FFI 安全类型；
  2. **仅 `#[tag(IntType)]`**：
     - **纯无载荷 `enum`**：内存大小、对齐与 ABI 表示严格等同于 `IntType`，**属于 FFI 安全类型**；
     - **含载荷 `enum`**：固定 tag 槽位为 `IntType` 及其值域，但整体变体与载荷排布仍保留编译器布局优化自由，不属于 FFI 安全类型；
  3. **仅 `#[repr("C")]`**：
     - 物理 tag 默认采用目标平台 C ABI 的 `enum` 默认整数表示（通过 [`arch-sema-target`](architecture.md#arch-sema-target) 查询，主流目标对应 C `int`；若判别值超出该类型范围则直接报编译错误，须配合 `#[tag(IntType)]` 显式扩宽）；
     - **纯无载荷 `enum`**：严格按 C ABI 枚举布局排布，**属于 FFI 安全类型**；
     - **含载荷 `enum`**：严格按 C ABI tagged-union `{ tag, union { Payload_0, Payload_1, ... } }` 排布（每个载荷变体内部字段按声明序遵循 C ABI 对齐与填充），要求全部载荷字段类型均为 [`layout-repr-c`](#layout-repr-c) 允许的 FFI 安全类型，满足时整体**属于 FFI 安全类型**；
  4. **`#[repr("C"), tag(IntType)]`（正交组合）**：同时固定物理 tag 为 `IntType` 并采用上述 C ABI 布局规则（对纯无载荷与全部载荷均 FFI 安全的含载荷枚举均**属于 FFI 安全类型**）。

```ink
#[tag(u8)]
enum Status { case Ok = 0, Err = 1; }                   // 1 字节 u8 布局，FFI 安全

#[repr("C"), tag(u16)]
enum CEvent {
    case Quit = 0;
    case Resize(w: u32, h: u32) = 1;                    // C ABI { u16 tag; union { struct { u32 w, h; }; }; }，FFI 安全
}
```

---

## 2. 调用约定（`#[abi(...)]`）、外部链接与符号命名

ABI、内存布局与外部链接（Linkage）三者正交，统一通过内置属性显式表达，语言不引入 `extern` 关键字。

### ffi-abi

**`#[abi(...)]` 合法调用约定清单、上下文边界与 C ABI 变参** `[DONE]`

- **合法 ABI 名称清单**：`#[abi(...)]` 的字符串实参仅允许以下 **5 个合法名称**（区分大小写，非法名称直接报编译错误）：
  - `"C"`、`"cdecl"`、`"stdcall"`、`"fastcall"`、`"vectorcall"`；
  - 省略 `#[abi(...)]` 时默认采用 **Ink ABI**（对应 IR 的 `ink default`）。
- **禁止与 `comptime` 共存**：任何带 `#[abi(...)]` 的函数、方法或 `lambda` 均禁止同时标注 `comptime`。
- **允许声明与表达式上下文**（对应 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context)）：
  - **顶层函数**：允许（外部导入原型或本模块指定 ABI 定义 / 回调）；
  - **复合类型与 `extend`**：仅允许标注在 `static` 方法上，禁止用于实例方法与 `__init__`；
  - **`interface`**：禁止标注 `#[abi(...)]`；
  - **局部函数 / `LambdaExpr` / `FuncType`**：允许用于无捕获回调与裸函数指针类型；带非 Ink `#[abi(...)]` 的 `LambdaExpr` 严格禁止任何外部变量捕获（见 [`closure-fn-value`](04-calls-and-lifecycle.md#closure-fn-value)）。
- **`FuncType` 与 `LambdaExpr` 前置属性限制**：前置 `Attribute*` 仅允许类型 / 调用级属性（如 `#[abi(...)]`），禁止挂载 `#[LinkImport]`、`#[LinkExport]`、`#[allow(...)]` 等声明级属性；`FuncType` 映射至 IR 的 `fn[<ABI Convention>](...) -> ReturnType`。
- **C ABI 裸 `'...'` 变参边界**：
  - 仅允许出现在带上述 5 个 C 系 `#[abi(...)]` 之一的**顶层函数声明**或 **`FuncType`** 参数列表末尾；
  - 普通 Ink ABI 函数、复合类型 / `extend` / `interface` 方法、`__init__`、`LambdaExpr` 与 `AttributeDecl` 均禁止使用裸 `'...'`。

### ffi-link-symbol

**`#[LinkImport]` / `#[LinkExport]` 外部链接、符号名与不透明类型** `[DONE]`

- **Linkage 映射**：`#[LinkImport]` 对应 `Linkage = import`，`#[LinkExport]` 对应 `Linkage = export`，缺省为 `Linkage = none`。
- **符号名规则**：
  - 省略字符串实参时（如 `#[LinkImport]` / `#[LinkExport]`），默认使用声明本身的**非修饰标识符**作为外部链接符号名；
  - 显式给出字符串实参时（如 `#[LinkImport("GetStdHandle")]`），以该字符串字面量作为外部链接符号名。
- **`#[LinkImport]` 上下文与无体 / 无初值约束**（对应 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context)）：
  - 仅允许标注在**模块顶层声明**上，复合类型成员、`extend`、`interface` 与局部块内一律禁止；
  - **导入函数**：必须配合无函数体原型 `func ...;`（模块顶层无体函数原型亦仅允许在带 `#[LinkImport]` 时声明）；
  - **导入全局变量**：`#[LinkImport] var/const` 必须省略初始化器（且是模块顶层唯一允许无初始化器的 `const` 声明）；
  - **FFI 不透明类型**：无体类型声明 `struct Name;` / `union Name;`（`TypeBody ::= ';'`）仅允许出现在模块顶层且标注 `#[LinkImport]` 或 `#[repr("C")]` 时，表示布局未知的 FFI 不透明类型（配合 `ptr[Name]` / `?ptr[Name]` 使用，见 [`type-void`](02-types-and-conversions.md#type-void) 与 [`layout-repr-c`](#layout-repr-c)）；普通空类型统一写作 `{ }`。
- **互斥约束**：`#[LinkImport]` 禁止与 `#[init]` 共存（见 [`basic-init-hook`](01-basic-concepts.md#basic-init-hook)）。
