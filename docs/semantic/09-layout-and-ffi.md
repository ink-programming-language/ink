# 09. 内存布局与 FFI `[DONE]`

本册定义 `struct` 默认布局自由度、`#[repr("C")]` 与 `#[packed]` 的内存布局契约、FFI 安全类型边界，以及 `#[LinkImport]` / `#[LinkExport]` 外部链接符号规则。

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

## 2. 外部链接与符号命名

### ffi-link-symbol

**`#[LinkImport]` / `#[LinkExport]` 符号名规则** `[DONE]`

- 省略字符串实参时（如 `#[LinkImport]` / `#[LinkExport]`），默认使用声明本身的**非修饰标识符**作为外部链接符号名。
- 显式给出字符串实参时（如 `#[LinkImport("GetStdHandle")]`），以该字符串字面量作为外部链接符号名。
- `#[LinkImport]` 禁止与 `#[init]` 共存（见 [`basic-init-hook`](01-basic-concepts.md#basic-init-hook)）。
