# `ink::demangle` 与 `ink::inspect` 内省与符号还原架构

- **源码路径**：`src/include/ink/toolchain/{demangle,inspect}/`、`src/lib/toolchain/{demangle,inspect}/`、`src/tools/{ink-demangle,ink-meta}/`
- **CMake 目标**：库 `ink::demangle`、`ink::inspect`；可执行文件 `ink-demangle`、`ink-meta`
- **依赖边界**：`ink::demangle` 仅依赖 `ink::core`；`ink::inspect` 仅依赖 `ink::inkmeta` 与 `ink::demangle`，严禁依赖 `ink::codegen` 或链接 LLVM 代码生成后端

| 文档 | 内容与定位 |
| --- | --- |
| [`demangle.md`](demangle.md) | `SymbolDemangler`（与 [`sema::SymbolMangler`](../../sema/types.md#arch-sema-mangler) 对偶的符号反修饰）与 `ink-demangle` 参数 |
| [`meta.md`](meta.md) | `ink-meta` 子命令与参数、`InkMetaInspector`、`HirTextPrinter` 与 `AbiSurfaceDiffer`（`.inkmeta` 审计与跨版本 ABI Diff） |

---

### arch-inspect-overview

**零后端依赖的元数据内省与符号诊断支撑层** `[DONE]`

本目录提供不依赖代码生成后端的二进制元数据分析与符号还原能力：

1. **`ink::demangle`** 独立于 `ink::sema` 与 `ink::inkmeta`，可安全被 [`ink::driver`](../driver/README.md#arch-driver-overview)、`ink::inspect` 以及外部调试辅助复用，在原生链接报错、崩溃栈回溯与元数据转储中还原人类可读的 Ink 声明路径与泛型实参。
2. **`ink::inspect`** 直接消费 [`ink::inkmeta`](../../inkmeta/README.md#arch-inkmeta) 的容器读写器与 [`ProgramLinkVerifier`](../../inkmeta/schema.md#arch-inkmeta-link)，覆盖 `.inkmeta` 完整性核验、14 分区结构化转储、布局与虚表/接口表审计、HIR 函数体文本化以及多版本 ABI 兼容性比对。
