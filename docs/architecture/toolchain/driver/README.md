# `ink::driver` 编译器驱动与程序链接架构

- **源码路径**：`src/include/ink/toolchain/driver/`、`src/lib/toolchain/driver/`、`src/tools/inkc/`、`src/tools/ink-std-build/`、`src/tools/ink-link/`、`src/tools/ink-lld-worker/`
- **CMake 目标**：库 `ink::driver_options`、`ink::driver`，可执行文件 `inkc`、`ink-link` 和内部[标准库发行构建器](inkc.md#arch-driver-std-builder)，内建链接配置另建[链接辅助程序](linker.md#arch-driver-lld-isolation)
- **诊断域**：[`INK-D`](../diagnostics.md#驱动与链接诊断码表-ink-d)（驱动与原生链接），并透传 `INK-T`/`INK-PP`/`INK-P`/`INK-S`/`INK-M`/`INK-G`

| 文档 | 内容与定位 |
| --- | --- |
| [`inkc.md`](inkc.md) | `TargetSpecResolver`、`SysrootLocator`、`inkc` 参数规范、请求级配置、`--emit` 管线与 `CompilerDriver` |
| [`linker.md`](linker.md) | `ink-link` 参数规范、`ProgramLinker`、代际租约锁定、启动桩合成串联与 `NativeLinkerInvoker` |

---

### arch-driver-overview

**编译驱动与底层 `PackageCompiler` / 链接器的职责边界** `[DONE]`

`ink::driver` 位于 [`ink::codegen`](../../codegen/README.md#arch-codegen) 与 [`ink::demangle`](../inspect/demangle.md#arch-inspect-demangle) 之上，按[依赖图](../README.md#工具链模块依赖-dag严格无环)使用独立配置库规范化输入，并驱动最终原生链接或归档。

| 职责边界 | 归属层 | 说明 |
| --- | --- | --- |
| 包内编译、依赖挂载与源码回退、`.inkmeta` 代际发布、AOT 目标文件发射 | [`codegen::PackageCompiler`](../../codegen/driver.md#arch-codegen-driver) | 驱动不重复实现编译管线第 1–5 步，直接组装 `PackageBuildOptions` 委托执行 |
| 跨包共享定义与外链核验 | [`inkmeta::ProgramLinkVerifier`](../../inkmeta/schema.md#arch-inkmeta-link) | 驱动在调用原生链接器前必须先执行并通过此核验 |
| 启动桩 `__ink_run_all_init_hooks` 目标文件合成 | [`codegen::AotProgramInitSynthesizer`](../../codegen/driver.md#arch-codegen-driver) | 驱动将其输出作为顶层目标文件直接传给原生链接器 |
| 目标规范化与 Sysroot 查找 | `ink::driver_options` | 供分析工具和完整编译共用 |
| [原生工具链定位](../ecosystem/debug.md#arch-ecosystem-native-inputs) | `ink::driver` | 供目标运行库构建与原生链接使用 |
| CLI 参数解析、多阶段 `--emit`、原生链接器调用与归档 | `ink::driver` | 由 `inkc`、`ink-link` 与 [`ink::workspace`](../workspace/README.md#arch-workspace-overview) 共同复用 |
| 受控装载的批次交接 | [`ink::loader`](linker.md#arch-driver-managed-loader) | 宿主使用[独立库](../README.md#工具链模块依赖-dag严格无环)，不经过普通最终链接的自动启动路径 |
| 进程 `spdlog` stdout/stderr 初始化与退出码返回 | `src/tools/inkc/`、`src/tools/ink-link/`、`src/tools/ink-std-build/` | 遵守 [公共 CLI 契约](../diagnostics.md#arch-toolchain-cli-common) |
