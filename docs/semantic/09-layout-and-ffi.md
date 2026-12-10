# 09. 内存布局与 FFI `[DONE]`

本册定义 `struct` 默认布局自由度、`#[repr("C")]` 与 `#[packed]` 的内存布局契约、FFI 安全类型边界、`#[abi(...)]` 调用约定与 C ABI 变参规则，以及 `#[LinkImport]` / `#[LinkExport]` 外部链接符号与不透明类型规则。

- **前置参考**：[02-types-and-conversions.md](02-types-and-conversions.md)（`void` 与不透明对象指针）、[03-memory-and-ownership.md](03-memory-and-ownership.md)（`unmanaged` 与 `union` POD）、[04-calls-and-lifecycle.md](04-calls-and-lifecycle.md)（非 Ink `#[abi(...)]` 8 字节裸函数指针）、[06-oop-and-interfaces.md](06-oop-and-interfaces.md)（值类型无 vptr）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`Attribute`、`TopLevelTypeDecl`、`StructDeclCore`、`UnionDeclCore`、`TypeBody`、`FuncDecl`、`ParamList`）

---

## 1. 内存布局规则

### layout-struct-default

**默认 `struct` 内存布局** `[DONE]`

- 未标注 `#[repr("C")]` 或 `#[packed]` 的普通 `struct`，保留编译器布局优化自由（可按声明序排布或重排字段以减少对齐填充）。
- 所有 `struct` 均无隐藏虚表指针（无 vptr，见 [`value-no-inherit`](06-oop-and-interfaces.md#value-no-inherit)）。

### layout-repr-c

**`#[repr("C")]` 布局与 FFI 安全类型边界** `[DONE]`

- 标注 `#[repr("C")]` 的 `struct` 严格按**字段声明顺序**以及目标平台 C ABI 的标量对齐与尾部填充规则排布（内部目标查询接口见 [`arch-sema-target`](architecture.md#arch-sema-target)）。
- `#[repr("C")]` 结构体及 FFI 外部边界**禁止包含非 FFI 安全类型**，例如：
  - GC 托管 `class`；
  - 运行期存在类型 `interface`（[`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)）；
  - `slice[T]` / `mut_slice[T]`；
  - `Weak[T]` / `GcRoot[T]`；
  - 默认 Ink ABI 的 16 字节胖函数指针 `func(...) -> R`（FFI 回调须使用带非 Ink `#[abi(...)]` 的 8 字节纯裸函数指针，见 [`closure-fn-value`](04-calls-and-lifecycle.md#closure-fn-value)）。
- **FFI 安全指针**：`ptr[T]`、`const_ptr[T]`、`?ptr[T]`、`?const_ptr[T]` 当 `T` 为 FFI 安全类型或 FFI 不透明类型（例如 `#[LinkImport] struct Opaque;` 配合 `?ptr[Opaque]`，见 [`type-void`](02-types-and-conversions.md#type-void)）时，均属于 FFI 安全类型。

### layout-packed

**`#[packed]` 布局与未对齐访存防护** `[DONE]`

- `#[packed]` 将结构体字段对齐压至 1 字节。
- 为防止硬件未对齐访存导致未定义行为，**禁止**对 `#[packed]` 结构体的字段执行以下操作：
  1. 绑定至可写 `ref` 形参或直接取地址绑定至 `const ref` 形参（见 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref) 与 [`call-param-const-ref`](04-calls-and-lifecycle.md#call-param-const-ref)）；
  2. 通过 `&` 取 `ptr[T]` / `const_ptr[T]` 指针（见 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)）；
  3. 将其数组字段隐式转换为 `slice[T]` / `mut_slice[T]`（见 [`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr)）；
  4. 对其执行按引用闭包捕获 `[ref]` / `[const ref]`（见 [`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref)）。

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
