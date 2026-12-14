# Ink 双语言词法与文法规范总览 `[PARTIAL]`

本目录承载 Ink 双语言体系的 **Layer 0 词法规则**、**Layer 1 条件预处理文法** 以及 **Layer 2 双视图主语言文法**。

## 前端分层流水线

```text
UTF-8 源码
  → Layer 0 词法分析：lexical-rules.md（Ink-Sys 与 Ink-Script 共享同一套 Token 集合）
  → Layer 1 条件预处理：preprocessor-rules.bnf（共享 #if / #elif / #else / #endif 裁剪）
  → Layer 2 主语言文法（按包模式选择视图）：
      - Ink-Sys 视图    = common.bnf + sys.bnf
      - Ink-Script 视图 = common.bnf + script.bnf
  → 静态语义分析与跨界元数据解析（../common/、../sys/、../script/、../interop/）
```

## 文件清单

| 文件 | 作用 | 状态 |
| :--- | :--- | :--- |
| [lexical-rules.md](lexical-rules.md) | Layer 0 共享词法规则：编码、Unicode 15.1 标识符、44 关键字、52 符号、字面量与诊断 | `[PARTIAL]` |
| [preprocessor-rules.bnf](preprocessor-rules.bnf) | Layer 1 共享条件预处理文法 | `[DONE]` |
| [common.bnf](common.bnf) | Layer 2 共享核心文法骨架（模块、表达式、控制流、模式、模板、元编程） | `[OPEN]` |
| [sys.bnf](sys.bnf) | Layer 2 `Ink-Sys` 专属扩展文法骨架（前缀 `*`/`&`、`move`、`__deinit__`、`union`） | `[OPEN]` |
| [script.bnf](script.bnf) | Layer 2 `Ink-Script` 专属扩展文法骨架（纯引用类型位置、宽松推导与脚本特性） | `[OPEN]` |

## 相对单语言历史方案的词法/文法顶层变更摘要

1. **关键字变更（共 44 个）**：
   - **移除**：`struct`（统一为 `class`）、`unsafe`（由双语言模式职责拆分替代）、`ref`（`Ink-Sys` 改用前缀 `&T`/`&const T`，`Ink-Script` 纯引用语义不设 `ref` 参数）。
   - **新增**：`move`（用于 `Ink-Sys` 显式破坏性移动表达式）。
2. **符号变更（共 52 个）**：
   - **移除**：独立符号 `?`（彻底取消 `?T` 内置可空类型前缀语法；不再需要 Parser 将 `??` 拆分为两个 `?` 的特殊词法接口）。
   - **保留**：`??`（空合并语法糖）与 `?.`（可选链语法糖）。
3. **类型文法分叉**：
   - `Ink-Sys`（[sys.bnf](sys.bnf)）在 `Type` 规则与类型表达式位支持前缀指针/引用修饰 `*T`、`*const T`、`&T`、`&const T`。
   - `Ink-Script`（[script.bnf](script.bnf)）不提供 `*`/`&` 类型修饰符，不允许 `union` 声明。
