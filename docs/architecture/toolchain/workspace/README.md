# `ink::workspace` 工程、包管理与统一总控架构

- **源码路径**：`src/include/ink/toolchain/workspace/`、`src/lib/toolchain/workspace/`、`src/tools/ink/`
- **CMake 目标**见[工程模型、只检查与调度的依赖划分](../README.md#工具链模块依赖-dag严格无环)。可执行文件为 `ink`。
- **诊断域**：[`INK-W`](../diagnostics.md#工程与工作区诊断码表-ink-w)（清单、锁文件、包图、缓存与子工具分发）

| 文档 | 内容与定位 |
| --- | --- |
| [`manifest.md`](manifest.md) | `ink.toml` 清单模式、`ink.lock` 锁文件、`ManifestLoader`、`LockfileManager`、`PackageSourceResolver` 与 NFC 确定性源码发现 |
| [`scheduler.md`](scheduler.md) | `WorkspaceGraph`、`ArtifactCacheStore`、`ParallelBuildScheduler` 与 `ink` 构建/运行/包管理/清理命令参数 |

---

### arch-workspace-overview

**统一前端入口 `ink`、标准工程布局与子命令路由** `[DONE]`

`ink` 是面向开发者的统一工具链入口：内置执行工作区级生命周期命令（`new`/`init`/`build`/`check`/`run`/`pkg`/`clean`），并将独立工具子命令转发至同工具链目录的专用可执行文件或内嵌库入口（查找失败报 [`INK-W0010`](../diagnostics.md#工程与工作区诊断码表-ink-w)）。

## 标准包与工作区目录约定

以下展示[包根映射](../driver/inkc.md#arch-driver-package-roots)的默认工程布局。[测试文件归属](manifest.md#arch-workspace-test-roots)由工程图统一确定。工程图和构建调度的归属见[模块依赖图](../README.md#工具链模块依赖-dag严格无环)。

```text
<workspace_root>/
├── ink.toml                 # 工程或工作区清单（SSOT 见 manifest.md）
├── ink.lock                 # 确定性依赖锁文件
├── src/
│   ├── mod.ink              # 包根模块（对应 import <pkg>;，见 basic-module-path）
│   └── <submod>.ink         # 子模块或 <submod>/mod.ink
├── tests/                   # 包外集成测试源码
├── ui/                      # 独立诊断验证用例
└── target/                  # 默认构建缓存根目录（可由 INK_TARGET_DIR 或 --target-dir 覆盖）
```

## `ink` 子命令路由表

| 子命令 | 处理归属 | 参数与实现文档 |
| --- | --- | --- |
| `ink new` / `ink init` | 内置（`ink::workspace`） | [`scheduler.md#arch-workspace-cli`](scheduler.md#arch-workspace-cli) |
| `ink build` / `ink check` / `ink run` / `ink clean` | 内置（`ink::workspace` → `ink::driver`） | [`scheduler.md#arch-workspace-cli`](scheduler.md#arch-workspace-cli) |
| `ink pkg <add\|remove\|update\|tree\|vendor\|publish>` | 内置（`ink::workspace`） | [`scheduler.md#arch-workspace-cli`](scheduler.md#arch-workspace-cli) |
| `ink test` | 分发至 `ink-test`（`ink::testing`） | [`quality/testing.md`](../quality/testing.md#arch-quality-testing) |
| `ink fmt` | 分发至 `ink-fmt`（`ink::fmt`） | [`quality/fmt.md`](../quality/fmt.md#arch-quality-fmt) |
| `ink lint` | 分发至 `ink-lint`（`ink::lint`） | [`quality/lint.md`](../quality/lint.md#arch-quality-lint) |
| `ink doc` | 分发至 `ink-doc`（`ink::docgen`） | [`quality/docgen.md`](../quality/docgen.md#arch-quality-docgen) |
| `ink meta` | 分发至 `ink-meta`（`ink::inspect`） | [`inspect/meta.md`](../inspect/meta.md#arch-inspect-meta) |
| `ink ffi` | 分发至 `ink-ffi`（`ink::ffigen`） | [`ecosystem/ffigen.md`](../ecosystem/ffigen.md#arch-ecosystem-ffigen) |
| `ink demangle` | 分发至 `ink-demangle`（`ink::demangle`，`--with-meta` 由 `ink::inspect` 适配） | [`inspect/demangle.md`](../inspect/demangle.md#arch-inspect-demangle) |
| `ink lsp` | 分发至 `ink-lsp`（`ink::lsp`） | [`ide/lsp.md`](../ide/lsp.md#arch-ide-lsp) |
| `ink link` | 分发至 `ink-link`（`ink::linker`） | [`driver/linker.md`](../driver/linker.md#arch-driver-linker) |
