# 质量保障工具群架构（格式化、静态检查、测试与文档）

- **源码路径**：`src/include/ink/toolchain/{fmt,lint,testing,docgen}/`、`src/lib/toolchain/{fmt,lint,testing,docgen}/`、`src/tools/{ink-fmt,ink-lint,ink-test,ink-doc}/`
- **CMake 目标**：库 `ink::fmt`、`ink::lint`、`ink::testing`、`ink::docgen`；可执行文件 `ink-fmt`、`ink-lint`、`ink-test`、`ink-doc`
- **诊断域**：[`INK-L`](../diagnostics.md#质量文档ffi-与生态工具诊断码表-ink-l)（并透传前端/语义诊断）

| 文档 | 库目标 | 可执行文件 | 依赖边界 | 核心职责 |
| --- | --- | --- | --- | --- |
| [`fmt.md`](fmt.md) | `ink::fmt` | `ink-fmt` | 仅 `core` + `target` + `frontend` | 无损 Trivia / 轻量 CST 保真源码格式化 |
| [`lint.md`](lint.md) | `ink::lint` | `ink-lint` | `inkmeta` 及其下层（不含 `codegen`、`fmt`） | 扩展静态分析 Pass 与 `FixIt` 自动修复 |
| [`testing.md`](testing.md) | `ink::testing` | `ink-test` | 见[工具链依赖图](../README.md#工具链模块依赖-dag严格无环) | 单元/集成/文档/UI 诊断码测试调度与报告 |
| [`docgen.md`](docgen.md) | `ink::docgen` | `ink-doc` | `inkmeta` 及其下层（不含 `codegen`） | 跨包 API 文档构建、静态站点渲染与链接检查 |

---

### arch-quality-overview

**质量工具隔离原则与 `[OPEN]` 前置挂接点** `[PARTIAL]`

四类工具按[依赖图](../README.md#工具链模块依赖-dag严格无环)组织，复用 [`core::TextEdit`](../diagnostics.md#arch-toolchain-cli-common) 和[工作区包选择参数](../workspace/scheduler.md#arch-workspace-cli)。

- `ink::fmt` 仅工作在源码与词法/语法层，可被 `ink::ide` 直接复用；
- `ink::lint` 与 `ink::docgen` 消费定型语义与 `.inkmeta`，不链接 LLVM 代码生成后端；
- `ink::testing` 的[文档测试](testing.md#文档测试与进程验收)使用文档模型，运行期测试复用工作区调度和驱动编译链接能力。
- 本目录内涉及语言规范尚未定稿的钩子（测试标记、测试可执行入口、文档注释词法）统一在 [工具链前置未决议题](../README.md#arch-toolchain-prereqs) 登记并在对应分册标为 `[OPEN]`。
