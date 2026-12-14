# Ink 共享词法规则（Ink Lexical Rules） `[PARTIAL]`

本文件定义 Ink 双语言（`Ink-Sys` 与 `Ink-Script`）共享的 **Layer 0 词法分析（Tokenizer）**，包括源文本、分词与转义规则、源码位置、词法诊断，以及与预处理器和双视图主文法的接口。

- **前端流水线**：`UTF-8 源码` → **Layer 0 词法分析（本文件）** → **Layer 1 预处理条件裁剪**（[preprocessor-rules.bnf](preprocessor-rules.bnf)）→ **Layer 2 双视图主语言文法**（[README.md](README.md)）→ **静态语义规范**（[../README.md](../README.md)）
- **状态说明**：本文件基于 Ink 既有 Unicode 15.1.0 词法规则建立，并已按双语言文法同步更新关键字集合（移除 `struct` / `unsafe` / `ref` / `var` / `const` / `try`，新增 `auto`；破坏性移动改为 `Ink-Sys` 内建原语 `move(x)`，不占关键字）与符号集合（移除独立 `?`，保留 `?.` 与 `??`）；待全部语义分册定稿时冻结最终终结符清单。

> **Unicode 版本与依赖约定**：采用 **Unicode 15.1.0**：
> - `XID_Start` / `XID_Continue` 复用固定版本 Clang 的 `UnicodeCharSets.h`（`XID_Continue` 为 `XIDStartRanges` 与 `XIDContinueRanges` 的并集）；
> - 标识符 NFC 规范化使用 `utf8proc 2.9.0` 的 Unicode 15.1 实现；
> - 命名转义 `\N{name}` 复用 LLVM Unicode 正式字符名查询，并配合由 Unicode 15.1.0 [NameAliases.txt](https://www.unicode.org/Public/15.1.0/ucd/NameAliases.txt) 生成的完整别名表。

---

## 1. 源文本编码与全局校验

在开始任何 token 扫描前，词法分析器先对整个输入字节缓冲区执行全局合法性校验（包含注释和原始字面量内部的所有字节）：

1. **源码大小上限**：输入字节长度不得超过 `MaxByteOffset`（`2^32 - 2`，即 `4,294,967,294` 字节）；超限时报告内部编译错误 `INK-T0022`（`SourceTooLarge`）。
2. **严格 UTF-8 编码**：源文本必须是严格合法的 UTF-8 字节序列。任意位置的非法起始字节、截断序列、非法连续字节、过长编码、UTF-16 代理码点（`U+D800` 至 `U+DFFF`）编码以及超出 `U+10FFFF` 的编码，均直接报词法错误 `INK-T0001`（`InvalidUtf8`）——字符串字面量、字符字面量（含原始字面量）、行注释与块注释内部均不例外。
3. **禁止文件开头 UTF-8 BOM**：文件字节偏移 `0` 处禁止出现 UTF-8 BOM（`EF BB BF`，即 `U+FEFF`），否则报词法错误 `INK-T0002`（`UnexpectedBom`）。非文件开头的 `U+FEFF` 可作为字符串、字符字面量或注释的内容，但在这些区域之外报 `INK-T0004`（`InvalidCharacter`）。
4. **全局禁止原始 NUL 字节**：源文本中直接出现的 `U+0000`（字节 `0x00`）在任何位置均禁止（含字面量与注释内部），报词法错误 `INK-T0003`（`NullInSource`）。普通（非原始）字符串和字符字面量允许通过 `\0`、`\00`、`\000`、`\x00`、`\u0000`、`\U00000000`、`\N{NUL}`、`\N{NULL}` 等合法转义产生空字符。
5. **其他 Unicode 字符**：除上述全局限制外，字符串、字符字面量和注释内部不对控制字符或 Unicode 非字符（如 `U+0001`、`U+FFFF`、`U+10FFFF`）施加额外禁令，按各自的内容与定界规则处理；在这些区域之外，凡不能被当前词法规则接受的字符均直接报 `INK-T0004`（`InvalidCharacter`）。

---

## 2. 空白与物理换行

- 在字符串、字符字面量和注释之外，仅以下字符作为空白和 token 分隔符跳过：
  - ASCII 空格（`U+0020`）；
  - ASCII 水平制表符 Tab（`U+0009`，`\t`）；
  - 物理换行：仅支持 **LF**（`\n`，`U+000A`）、**CRLF**（`\r\n`，`U+000D U+000A`）和独立 **CR**（`\r`，`U+000D`）。
- 空白与物理换行不产生换行或缩进 token（`Ink-Sys` 与 `Ink-Script` 均非换行敏感）。
- 其他 Unicode 空白（如 `\v`、`\f`、NBSP `U+00A0`、全角空格 `U+3000` 等）**不作为空白跳过**，在字面量与注释之外直接报 `INK-T0004`（`InvalidCharacter`）。
- 字符串、字符字面量和注释之外的反斜杠 `\` **没有续行作用**（包括 `\` 紧接换行），直接报 `INK-T0004`（`InvalidCharacter`）。

---

## 3. 注释

注释仅在字符串和字符字面量之外识别，作为 token 分隔符跳过，不产生任何 token：

- **行注释（`//`）**：从 `//` 延续至下一个物理换行（`\n`、`\r\n` 或 `\r`）或文件结束；**不支持**反斜杠续行。
- **块注释（`/* ... */`）**：从 `/*` 延续至首次出现的 `*/`（**不可嵌套**）。未闭合的块注释报词法错误 `INK-T0019`（`UnterminatedBlockComment`），错误范围覆盖自 `/*` 起始至文件末尾。
- **不拼接两侧文本**：跳过注释永远不会将左右两侧文本合并为单个 token。
- 字符串和字符字面量内部的 `//`、`/*`、`*/` 仅作为普通字面量内容，不开启注释。

---

## 4. 标识符、关键字与预声明名称

### 4.1 标识符（`IDENTIFIER`）与 NFC 规范化

- 采用 **Unicode 15.1.0** 的标识符字符属性：
  - 首字符：`XID_Start` 或 ASCII 下划线 `_`（`U+005F`）；
  - 后续字符：零个或多个 `XID_Continue`（`XID_Start ∪ XID_Continue_Additional`）。
- **先按原始码点校验边界，再做 NFC 规范化**：扫描完整个合法字符序列后执行 Unicode NFC 规范化（不执行 NFKC 兼容折叠，严格区分大小写）。NFC 规范化失败报内部编译错误 `INK-T0020`（`NormalizationFailed`）。

### 4.2 下划线与关键字分类

完整扫描并完成 NFC 规范化后，按以下顺序分类：

1. 恰好等于 `"_"` → 归为符号 token **`UNDERSCORE`**；`__`、`_1`、`_as` 等长度大于 1 的下划线开头名称归为 `IDENTIFIER`。
2. 精确匹配以下 **41 个小写 ASCII 关键字**之一 → 归为对应 `KW_*` 关键字 token（两门语言共享同一词法关键字表，具体哪些关键字在哪个模式允许出现由 Layer 2 文法与语义层约束）。
3. 其余一律归为 **`IDENTIFIER`**。

| 类别 | 关键字（共 41 个） |
| :--- | :--- |
| 模块与导入 | `as`、`from`、`import` |
| 声明与可见性 | `assoc`、`attribute`、`auto`、`class`、`comptime`、`decorator`、`enum`、`extend`、`func`、`interface`、`lambda`、`private`、`public`、`quote`、`static`、`template`、`union`、`using`、`where` |
| 控制流与匹配 | `break`、`case`、`continue`、`defer`、`do`、`else`、`for`、`if`、`in`、`is`、`match`、`return`、`while`、`yield` |
| 值与接收者字面量 | `false`、`null`、`self`、`super`、`true` |

> **注**：`comptime`、`decorator`、`quote`、`template`、`union`、`where` 在词法层为双语言共享保留关键字（符号 `$`、`@` 同理），避免跨模式迁移时出现标识符冲突；在 `Ink-Script` 模式下出现时由 Parser 报明确模式错误。`struct`、`unsafe`、`ref`、`var`、`const`、`try` 已不再作为关键字保留；`Ink-Sys` 的破坏性移动使用内建特殊原语 `move(x)`（普通标识符，不占关键字，亦避免与 `Ink-Script` 中高频方法名 `entity.move(...)` 冲突）。

### 4.3 非关键字的特殊与预声明标识符

以下名称在词法层均按普通 `IDENTIFIER` 识别，**不是**词法关键字：

- **内置类型、构造器、属性与原语名称**：如 `i32`、`string`、`Optional`、`Span`、`Any`、`Code`、`cast`、`typeof`、`move`、`implOf` 等；完整清单与保留级别以 [`core-prelude-reserved`](../common/01-modules-and-scopes.md#core-prelude-reserved) 为准。
- **上下文类型绑定 `Self`**：词法层为普通 `IDENTIFIER`。
- **双下划线协议标识符（`__*__`）**：如 `__init__`、`__deinit__`、`__add__` 等在词法层均为普通 `IDENTIFIER`，语义层全局保留给语言协议专用（[`core-decl-context`](../common/01-modules-and-scopes.md#core-decl-context)）。
- **独立拼写的 `elif`、`endif`**：仅带 `#` 前缀的 `#elif`、`#endif` 为预处理指令 token；裸 `elif`、`endif` 为普通 `IDENTIFIER`。

---

## 5. 数值字面量（`INTEGER_LITERAL`、`FLOAT_LITERAL`）

### 5.1 合法形态

数值字面量仅接受 **ASCII 数字**（`0`–`9` 及十六进制的 `a`–`f` / `A`–`F`）：

- **整数字面量（`INTEGER_LITERAL`）**：
  - **十进制**：`[0-9]+`（允许前导零，不转为八进制）；
  - **二进制**：`0b`/`0B` + `[0-1]+`；
  - **八进制**：`0o`/`0O` + `[0-7]+`；
  - **十六进制**：`0x`/`0X` + `[0-9a-fA-F]+`。
- **浮点字面量（`FLOAT_LITERAL`）**：仅支持十进制，小数形式 `[0-9]+ "." [0-9]+ ( ("e" | "E") ("+" | "-")? [0-9]+ )?` 或指数形式 `[0-9]+ ("e" | "E") ("+" | "-")? [0-9]+`。
- **正负号归属**：字面量前的一元 `+` / `-` 独立分词为 `PLUS` / `MINUS`；浮点指数内部的 `+` / `-` 属于 `FLOAT_LITERAL` 本身。
- **词法阶段不检查数值范围**：具体类型定型与溢出检查由语义阶段（[`core-literal-default`](../common/02-primitives-and-arith.md#core-literal-default)）或预处理器完成。

### 5.2 小数点与范围运算符边界

小数点仅在两侧均紧邻 ASCII 十进制数字时构成十进制浮点字面量（如 `1..2` 切分为 `INTEGER_LITERAL("1")`、`DOT_DOT`、`INTEGER_LITERAL("2")`；`1.2.3` 切分为 `FLOAT_LITERAL("1.2")`、`DOT`、`INTEGER_LITERAL("3")`）。

### 5.3 禁止形态与不回退错误边界

以下非法数值形态一律直接报词法错误，**不回退拆分**：

1. **进制数字越界（`INK-T0006`，`DigitOutOfRange`）**：如 `0b2`、`0o8`。
2. **缺失进制数字（`INK-T0005`，`MissingBaseDigits`）**：如 `0b`、`0o`、`0x`、`0xG`。
3. **禁止十六进制浮点（`INK-T0009`，`HexadecimalFloat`）**：如 `0x1p2`、`0x1.0p2`、`0x1.fp+2`（同时保留 `0xFF.abs()`、`0x10.bytes()` 等常规成员访问）。
4. **残缺指数（`INK-T0007`，`MissingExponentDigits`）**：如 `1e`、`1E+`、`1.0e-foo`。
5. **禁止下划线分隔符、类型后缀及紧邻 `XID_Continue`（`INK-T0008`，`InvalidNumericSuffix`）**：如 `1_000`、`1f`、`1u32`、`1α`。

---

## 6. 字符串字面量（`STRING_LITERAL`）

- **定界符与前缀**：支持双引号短字符串（`"..."`）与三双引号多行字符串（`"""..."""`）；仅支持无前缀及紧邻起始引号的 `r` / `R` 原始前缀。三双引号优先识别且未闭合时不回退（报 `INK-T0010`）。
- **四种模式（`StringMode`）**：
  - `"..."`（`EscapedSingleLine`）：处理转义与 `\<换行>` 续行，禁止未转义物理换行（`INK-T0012`）；
  - `r"..."` / `R"..."`（`RawSingleLine`）：无转义、无续行，禁止任何物理换行（`INK-T0012`）；
  - `"""..."""`（`EscapedMultiline`）：处理转义与续行，物理换行归一化为 LF（`\n`）；
  - `r"""..."""` / `R"""..."""`（`RawMultiline`）：无转义、无续行，物理换行归一化为 LF（`\n`）。
- **不执行 NFC 规范化、不合并相邻字符串**；解码载荷以 UTF-8 保存。

---

## 7. 字符字面量（`CHAR_LITERAL`）

- 使用一对单引号（`'...'`）作为定界符，支持 `r` / `R` 原始前缀，不支持三单引号形式。
- 转义与物理换行规则与对应短字符串一致；内容不执行 NFC 规范化。
- 解码后必须恰好包含 **1 个 Unicode 标量值**（`U+0000`–`U+D7FF` 或 `U+E000`–`U+10FFFF`），否则报 `INK-T0013`（`InvalidCharacterLength`）；未闭合报 `INK-T0011`。

---

## 8. 转义序列与物理换行处理

仅适用于不带 `r`/`R` 前缀的字符串和字符字面量；所有未知或不完整转义一律报词法错误（`INK-T0014`–`INK-T0018`）：

- 简单转义：`\\`、`\'`、`\"`、`\a`、`\b`、`\f`、`\n`、`\r`、`\t`、`\v`；
- 八进制转义 `\ooo`（1–3 位 ASCII `0`–`7`，值 `<= 0o377`，超限报 `INK-T0015`）；
- 十六进制与 Unicode 转义：`\xhh`（2 位）、`\uhhhh`（4 位）、`\Uhhhhhhhh`（8 位；代理码点或 `> U+10FFFF` 报 `INK-T0016`）；
- 命名转义 `\N{name}`（按 Unicode 15.1.0 正式字符名、算法名或完整别名表匹配，残缺报 `INK-T0017`，未知名称报 `INK-T0018`）；
- 续行 `\<物理换行>`（删除反斜杠与紧邻的 `\n`/`\r\n`/`\r`）；
- 物理换行归一化优先于转义，转义结果不递归重解析。

---

## 9. 预处理指令与 `#` 符号

Layer 1 条件编译使用 4 个独立预处理指令 token（见 [preprocessor-rules.bnf](preprocessor-rules.bnf)）：`#if`（`HASH_IF`）、`#elif`（`HASH_ELIF`）、`#else`（`HASH_ELSE`）、`#endif`（`HASH_ENDIF`）。

1. `#` 后紧邻 `_` 或 `XID_Start` 时完整扫描 `#<word>` 并 NFC 规范化：匹配上述 4 个指令则发射对应指令 token，否则直接报 `INK-T0024`（`UnknownDirective`），不拆分。
2. 其他情形（如 `#[attr]`）发射普通符号 `HASH`（`#`）。
3. 未命中分支仍须满足完整词法合法性。

---

## 10. 标点、运算符与最长匹配规则

### 10.1 标点与运算符（共 52 个）

- **分隔与元编程标点（17 个）**：`(`、`)`、`[`、`]`、`{`、`}`、`,`、`;`、`:`、`#`、`$`、`@`、`.`、`..`、`..=`、`...`、`_`
- **算术、位与逻辑运算（12 个）**：`+`、`-`、`*`、`/`、`%`、`!`、`~`、`&`、`|`、`^`、`&&`、`||`
- **移位与比较运算（8 个）**：`<<`、`>>`、`<`、`<=`、`>`、`>=`、`==`、`!=`
- **赋值与复合赋值（11 个）**：`=`、`+=`、`-=`、`*=`、`/=`、`%=`、`&=`、`|=`、`^=`、`<<=`、`>>=`
- **可选糖与箭头（4 个）**：`??`、`?.`、`->`、`=>`

> **注**：独立符号 `?` 已随 `?T` 可空类型移除；`++`、`--`、`::` 不是 Ink 符号。

### 10.2 扫描分派顺序与最长匹配

按以下固定优先级分派并在规则内应用最长匹配（Maximal Munch）：
1. 空白与物理换行；
2. 行注释 `//` 或块注释 `/* ... */`；
3. 字符串/字符字面量（`"""` 优先于 `"`，含紧邻 `r`/`R` 前缀）；
4. ASCII 数字开启数值字面量；
5. `_` 或 `XID_Start` 开启标识符/关键字扫描并 NFC 规范化；
6. `#` 判定预处理指令或 `HASH`；
7. 按最长前缀匹配 52 个符号；
8. 均不匹配时报 `INK-T0004`（`InvalidCharacter`）。

---

## 11. 与预处理器及双视图主文法的词法接口契约

分词完全不依赖语法上下文或包模式（`Ink-Sys` / `Ink-Script` 共享同一套分词输出）：

1. **Token 拆分（仅保留元组链式下标 1 处）**：
   - 因已移除 `?T` 可空类型，**不再需要**将 `??` 拆分为两个 `?`；
   - **嵌套元组链式下标 `t.0.1` / `t?.0.1`**：词法器切分为 `DOT`/`QUESTION_DOT` 与 `FLOAT_LITERAL("0.1")`；Parser 在 `.` / `?.` 后遇无指数纯十进制 `FLOAT_LITERAL` 时按小数点拆分为连续两次十进制整数下标访问。
2. **基于 `SourceRange` 的物理相邻约束（`Prev.Span.getEnd() == Curr.Span.getBegin()`）**：
   - `!in`、`!is`；
   - 相对导入前缀 `RelativePrefix` 的连续点号（`.` / `..` / `...`）；
   - `Ink-Sys` 专属元编程 `$(`、`${` 与 `$$+(`。
3. **文法元类别**：[preprocessor-rules.bnf](preprocessor-rules.bnf) 中的 `RAW_TOKEN` 与 [sys.bnf](sys.bnf) 中的 `QUOTE_RAW_TOKEN` 均为文法元类别，不是独立 `TokenKind`。
4. **Token 总数**：6 个词法类 + 41 个关键字 + 52 个符号 + 4 个预处理指令 = **103 种 Token**。

---

## 12. 词法诊断代码清单

- **用户错误**：`INK-T0001`（`InvalidUtf8`）、`INK-T0002`（`UnexpectedBom`）、`INK-T0003`（`NullInSource`）、`INK-T0004`（`InvalidCharacter`）、`INK-T0005`（`MissingBaseDigits`）、`INK-T0006`（`DigitOutOfRange`）、`INK-T0007`（`MissingExponentDigits`）、`INK-T0008`（`InvalidNumericSuffix`）、`INK-T0009`（`HexadecimalFloat`）、`INK-T0010`（`UnterminatedString`）、`INK-T0011`（`UnterminatedCharacter`）、`INK-T0012`（`NewlineInLiteral`）、`INK-T0013`（`InvalidCharacterLength`）、`INK-T0014`（`InvalidEscape`）、`INK-T0015`（`OctalEscapeOutOfRange`）、`INK-T0016`（`InvalidUnicodeScalar`）、`INK-T0017`（`InvalidNamedEscape`）、`INK-T0018`（`UnknownUnicodeName`）、`INK-T0019`（`UnterminatedBlockComment`）、`INK-T0024`（`UnknownDirective`）。
- **内部编译错误**：`INK-T0020`（`NormalizationFailed`）、`INK-T0021`（`TokenizerSourceNotFound`）、`INK-T0022`（`SourceTooLarge`）、`INK-T0023`（`TokenizerInvalidNumericToken`）。
