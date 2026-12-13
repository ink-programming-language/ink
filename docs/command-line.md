# Ink 命令行接口

| 命令 | 输入 | 结果 |
| --- | --- | --- |
| `inkc -i FILE` | Ink 源文件，`-i` 也可写为 `--input` | 执行[词法检查](Ink-Lexical-Rules.md)，成功时标准输出为空 |
| `ink-tokenize [INPUT]` | Ink 源文件或标准输入 | 逐行输出 Token 种类、字节区间 `[begin, end)` 和转义后的原文 |
| `ink-interpreter [INPUT]` | [VM 汇编文本](VM-Text-Format.md)文件或标准输入 | 生成并加载可执行镜像，从 `main` 开始执行 |

后两条命令省略 `INPUT` 或传入 `-` 时读取标准输入。诊断写入标准错误流。

`inkc` 当前只调用词法分析器。即使检查成功，源码仍可能包含预处理、语法或语义错误。它不支持 `-S`，也不会生成可供 `ink-interpreter` 执行的模块。

## 帮助与版本

三条命令都支持 `-h` / `--help` 和 `--version`。版本选项的简写区分大小写。

| 工具 | 简写 | 版本来源 |
| --- | --- | --- |
| `inkc`、`ink-tokenize` | `-V` | 当前输出工具名和 `development` |
| `ink-interpreter` | `-v` | Core 配置项 `InkVersion` |

## 退出码

| 退出码 | `inkc` | `ink-tokenize` | `ink-interpreter` |
| --- | --- | --- | --- |
| `0` | 检查通过 | 分词成功 | 执行成功 |
| `1` | 词法错误 | 词法错误 | 执行失败 |
| `2` | 参数、文件读取或输出错误 | 参数或输入输出错误 | 参数、输入、模块准备或加载错误 |
| `3` | — | 分词结果包含内部编译错误诊断 | — |

成功显示帮助或版本时返回 `0`。`inkc` 的内部编译错误沿用 ICE / panic 机制。
