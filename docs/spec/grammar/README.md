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
| [lexical-rules.md](lexical-rules.md) | Layer 0 共享词法规则：编码、Unicode 15.1 标识符、41 关键字、52 符号、字面量与诊断 | `[PARTIAL]` |
| [preprocessor-rules.bnf](preprocessor-rules.bnf) | Layer 1 共享条件预处理文法 | `[DONE]` |
| [common.bnf](common.bnf) | Layer 2 共享核心文法（模块重导出、类型与泛型实参、去 `var`/`const` + `auto` 声明、条件绑定、控制流属性、模式、表达式与声明式 `#[attribute]`） | `[PARTIAL]` |
| [sys.bnf](sys.bnf) | Layer 2 `Ink-Sys` 专属扩展文法（前缀 `*`/`&`、`template`/`where`/参数包、`comptime`、`quote`/`$(...)`/`@decorator`、`union` 与 C FFI） | `[PARTIAL]` |
| [script.bnf](script.bnf) | Layer 2 `Ink-Script` 专属闭合文法（纯引用无 `*`/`&`、仅消费泛型实参、无 `template`/`comptime`/`quote`/`@decorator`/`union`、支持末尾只读 `Span[T]` 变参 `T...`） | `[PARTIAL]` |

## 相对单语言历史方案的词法/文法顶层变更摘要

1. **关键字变更（共 41 个）**：
   - **移除**：`struct`（统一为 `class`）、`unsafe`（由双语言模式职责拆分替代）、`ref`（`Ink-Sys` 改用前缀 `&T`，`Ink-Script` 纯引用语义不设 `ref`）、`var` 与 `const`（双边取消变量/指针 `const` 修饰；`Ink-Sys` 编译期常量统一用 `comptime`，只读缓冲区由 `Span[T]`/`StringView` 等类型 API 封装）、`try`（暂不纳入文法，待后续错误处理方案定稿按需增补）。
   - **新增**：`auto`（用于局部声明、条件绑定、`for-in`、`match` 绑定的类型槽推导占位符，在 `Ink-Sys` 中可自然组合为 `&auto` / `*auto`）。
   - **内建原语**：`Ink-Sys` 破坏性移动使用内建特殊原语 `move(x)`，不占词法关键字。
2. **符号变更（共 52 个）**：
   - **移除**：独立符号 `?`（彻底取消 `?T` 内置可空类型前缀语法；不再需要 Parser 将 `??` 拆分为两个 `?` 的特殊词法接口）。
   - **保留**：`??`（空合并语法糖）与 `?.`（可选链语法糖）。
3. **双视图文法分叉与 `Ink-Script` 模式限制闭合**：
   - **`common.bnf`（两边共享）**：模块导入与重导出（`public import` / `public from`）、`GenericArgs`、严格分离的具体 `Type` 与推导占位 `AutoType`、统一 `name: Type` 声明、统一 `self` 接收者（`Ink-Sys` 类 C++ `this` 指针 / `Ink-Script` 托管引用或未装箱不可变纯值只读接收者）、`class`/`enum`/`interface`/`extend`（`extend` 文法层禁止新增实例字段与 `case`）、声明式 `#[attribute]`（含控制流语句 `Attribute*`）与 `AttributeDecl`、条件绑定（`if (v: auto = map.get(k))` / `while (...)`，按布尔值或类 `__bool__` 协议判定）、模式匹配、表达式与 `?.`/`??`；对外暴露 **41 个**扩展挂接点。
   - **`Ink-Sys`（[sys.bnf](sys.bnf)）**：扩展前缀 `*`/`&`（`&` 仅限最外层）、完整 `template[...]`/`where(...)`/参数包、完整 `comptime` 体系、`quote`/`$(...)` 代码拼接与 `@decorator`（声明与挂载）、`union`、不透明 FFI 声明、C ABI 变参裸 `...` 及 lambda 借用捕获 `[&x]`/`[&self]`。
   - **`Ink-Script`（[script.bnf](script.bnf)）**：采用极简脚本闭环，并按三层边界严格闭合语言模式限制：
     1. **Parser 直接拒绝的 `Ink-Sys` 专属语法**：词法共享保留字 `comptime`/`template`/`union`/`where`/`quote`/`decorator` 与符号 `$`/`@`、前缀 `*`/`&`、无体 FFI 声明、C ABI 裸 `...`、参数包下标 `...[i]`、`GenericArg`/`BaseType`/`EnumPayloadField`/`ParenOrTupleExpr` 的后缀 `...`，以及非末尾/多变参/带默认值/无类型变参形参；
     2. **Sema 语义层拒绝的属性与展开形式**：`#[abi]`/`#[repr]`/`#[packed]`/`#[linkImport]`/`#[linkExport]`/`#[tag]` 等系统属性、`AttributeDecl` 与 `#[attr(...)]` 中的变参/纯编译期类型、非变参槽位或非法类型的 `f(xs...)` 展开，以及跨界屏蔽的 `Ink-Sys` 符号；
     3. **无代码生成元编程保证**：`Ink-Script` 彻底移除 `quote`/`$(...)`/`comptime`/`@decorator`，仅保留声明式 `#[attribute]`、运行期 Tag 与 `#[reflect]`，不存在生成代码绕过语言模式检查的问题；
     4. **类型安全零分配变参**：函数/方法、Lambda 与 `FuncType` 均支持至多 1 个末尾变参 `T...`（函数体内绑定为只读作用域视图 `Span[T]`），调用点支持独占式显式展开转发 `f(xs...)`。
