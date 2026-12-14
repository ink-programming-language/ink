# 04. Ink-Sys 内存布局与 C FFI `[OPEN]`

本册属于 `Ink-Sys` 系统语言专属层（`sys/`），定义 `Ink-Sys` 的默认布局自由度、`#[repr("C")]`、`#[packed]`、`#[tag(IntType)]`、FFI 安全类型与有效位型契约，以及 `#[abi(...)]` 调用约定、C 变参与外部符号链接。

- **前置参考**：[01-types-and-pointers.md](01-types-and-pointers.md)、[02-memory-and-raii.md](02-memory-and-raii.md)、[03-oop-and-polymorphism.md](03-oop-and-polymorphism.md)

---

### sys-layout-default

**默认 `class` 与内置复合类型内存布局** `[OPEN]`

- 未标注 `#[repr("C")]` 或 `#[packed]` 的无虚表 `class` 保留编译器字段重排优化自由；所有指针与函数指针槽位宽度和对齐均由目标平台 ABI（`TargetContext`）决定，不得在规范中硬编码位宽。
- 待细化：多态 `class` 的 vptr 布局约定、空 `class` 尺寸规则与标准布局（Standard Layout）判定条件。

---

### sys-layout-repr-c-packed

**`#[repr("C")]`、`#[packed]` 与 FFI 安全类型边界** `[OPEN]`

- `#[repr("C")]` 与 `#[packed]` 仅允许标注于**无虚表、无基类**的 `class` 及 `union`（以及满足条件的 `enum`），并支持正交组合 `#[repr("C"), packed]`。
- 待细化：
  - FFI 安全类型白名单与定长数组 `array[T, N]` 的 C ABI 签名位置边界；
  - `#[packed]` 未对齐左值（Packed Place）的投影传播与禁止直接取 `&` 引用规则（允许取 `*T` 并执行未对齐访存语义界定）；
  - FFI 与裸指针边界的受限有效位型（`bool`、`char`、封闭 `enum` 判别值）UB 契约。

---

### sys-layout-enum-tag

**`#[tag(IntType)]` 与 `enum` 物理标签布局** `[OPEN]`

- 保留物理 tag 槽位与显式判别值规则，`#[tag(IntType)]` 与 `#[repr("C")]` 正交组合以精确对齐 C 枚举及 C ABI tagged-union 布局。
- 待细化：纯无载荷 `enum`、含载荷 `enum` 与 0 变体空 `enum` 的 FFI 合法性与布局规则。

---

### sys-ffi-abi-link

**`#[abi(...)]` 调用约定、C 变参 `'...'` 与 `#[linkImport]` / `#[linkExport]`** `[OPEN]`

- 保留 `"C"`、`"cdecl"`、`"stdcall"`、`"fastcall"`、`"vectorcall"` 五种 C 系调用约定及两阶段目标支持校验。
- 待细化：
  - C ABI 变参 `'...'` 的调用约定限制、实参定型与默认参数提升规则；
  - `#[linkImport]` / `#[linkExport]` 外部函数、全局变量与无体 FFI 不透明类声明（如 `#[linkImport] class FILE;` 配合 `*FILE`）；
  - 注意：`Ink-Sys` 无 `unsafe` 关键字，导入外部函数直接写作 `#[abi("C")] #[linkImport] func ...;`。
