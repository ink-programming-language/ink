# 生态互操作、调试支持与工具链分发架构

- **源码路径**：`src/include/ink/toolchain/{ffigen,manager}/`、`src/lib/toolchain/{ffigen,manager}/`、`src/tools/{ink-ffi,inkup}/`、`share/ink/debug/`
- **CMake 目标**：库 `ink::ffigen`、`ink::toolchain_mgr`；可执行文件 `ink-ffi`、`inkup`
- **诊断域**：[`INK-L`](../diagnostics.md#质量文档ffi-与生态工具诊断码表-ink-l)（FFI 绑定与工具链管理）

| 文档 | 内容与定位 |
| --- | --- |
| [`ffigen.md`](ffigen.md) | `ink-ffi` 双向 C/C++ 绑定工具：`CHeaderExporter`（Ink → `.h`）与复用内置 Clang 22.1.8 公开 API 的 `ClangHeaderImporter`（`.h` → Ink） |
| [`debug.md`](debug.md) | `codegen::DebugInfoEmitter`（DWARF/CodeView 前置规划）、LLDB/GDB/NatVis 调试器视图契约与 `inkup` 工具链/Sysroot 管理器 |

---

### arch-ecosystem-overview

**系统级互操作、调试与跨平台分发支撑** `[DONE]`

作为现代系统编程语言，Ink 除核心编译与工程管理外还需完备的外部生态接口：

1. **C/C++ 双向零偏差互操作（`ink::ffigen`）**：直接读取 `.inkmeta` 导出与编译器 ABI 判定逐字节一致的 C 头文件，并复用仓库已固定版本的 Clang 22.1.8 公开接口导入系统 C 头文件。
2. **原生调试器体验**：在 `ink::codegen` 中发射标准 DWARF / CodeView 调试信息，并随工具链分发面向 LLDB、GDB 与 Visual Studio NatVis 的 Ink ABI 类型视图脚本。
3. **多版本工具链与交叉 Sysroot（`ink::toolchain_mgr`）**：通过 `inkup` 统一管理编译器版本、组件与各目标三元组的预编译标准库及 `ink::runtime` Sysroot。
