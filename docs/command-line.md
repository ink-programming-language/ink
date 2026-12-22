# Ink 命令行接口

本文记录[原命令行工具](../README.md)的历史接口。目标完整工具链（`inkc`、`ink-link`、`ink`、`ink-meta`、`ink-lsp`、`ink-fmt` 等）的参数与实现架构见[工具链架构索引](architecture/toolchain/README.md)。

| 命令 | 输入 | 结果 |
| --- | --- | --- |
| `inkc -i FILE` | Ink 源文件，`-i` 也可写为 `--input` | 执行[词法检查](Ink-Lexical-Rules.md)，成功时标准输出为空 |
| `ink-tokenize [INPUT]` | Ink 源文件或标准输入 | 逐行输出 Token 种类、字节区间 `[begin, end)` 和转义后的原文 |

`ink-tokenize` 省略 `INPUT` 或传入 `-` 时读取标准输入。诊断写入标准错误流。

`inkc` 只调用词法分析器。即使检查成功，源码仍可能包含预处理、语法或语义错误。它不支持 `-S`。

## 帮助与版本

两条命令都支持 `-h` 或 `--help` 显示帮助，支持 `-V` 或 `--version` 输出工具名和 `development`。简写区分大小写。

## 退出码

| 退出码 | `inkc` | `ink-tokenize` |
| --- | --- | --- |
| `0` | 检查通过 | 分词成功 |
| `1` | 词法错误 | 词法错误 |
| `2` | 参数、文件读取或输出错误 | 参数或输入输出错误 |

成功显示帮助或版本时返回 `0`。`inkc` 与 `ink-tokenize` 遇到内部编译错误时均由诊断引擎直接触发 ICE / panic 终止进程。
