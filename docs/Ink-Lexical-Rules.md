# Ink 词法规则（Ink Lexical Rules）

本文件定义 Ink 语言前端 **Layer 0 词法分析（Tokenizer）** 的权威规范，覆盖源文本编码校验、空白与注释、标识符与关键字、数值／字符／字符串字面量与转义边界、预处理指令词法扫描、标点运算符、源码位置与词法诊断，以及与下游阶段的词法接口契约。

- **前端流水线**：`UTF-8 源码` → **Layer 0 词法分析（本文件）** → **Layer 1 预处理条件裁剪**（[Ink-Preprocessor-Rules.bnf](Ink-Preprocessor-Rules.bnf)）→ **Layer 2 主语言文法**（[Ink-grammar-Rules.bnf](Ink-grammar-Rules.bnf)）→ **静态语义规范**（[semantic/README.md](semantic/README.md)）
- **实现真源**：Token 种类定义见 [`src/include/ink/frontend/tokenizer/token.def`](../src/include/ink/frontend/tokenizer/token.def)，扫描器与 Unicode 支持实现见 `src/lib/frontend/tokenizer/`。

> **Unicode 版本与依赖约定**：当前实现采用 **Unicode 15.1.0**（`ink::frontend::tokenizer::UnicodeVersion = "15.1.0"`）：
> - `XID_Start` / `XID_Continue` 直接复用固定版本 Clang（22.1.8）的 `clang/lib/Lex/UnicodeCharSets.h`（`XID_Continue` 为 `XIDStartRanges` 与 `XIDContinueRanges` 的并集）；
> - 标识符 NFC 规范化使用 `utf8proc 2.9.0` 的 Unicode 15.1 实现；
> - 命名转义 `\N{name}` 复用 LLVM Unicode 正式字符名查询，并配合由 Unicode 15.1.0 [NameAliases.txt](https://www.unicode.org/Public/15.1.0/ucd/NameAliases.txt) 生成的完整别名表。
>
> 后续升级 Unicode 版本时须同步调整依赖与本规范。

---

## 1. 源文本编码与全局校验

在开始任何 token 扫描前，词法分析器先对整个输入字节缓冲区执行全局合法性校验（包含注释和原始字面量内部的所有字节）：

1. **源码大小上限**：输入字节长度不得超过 `core::SourceLocation::MaxByteOffset`（`2^32 - 2`，即 `4,294,967,294` 字节）；超限时报告内部编译错误 `INK-T0022`（`SourceTooLarge`）。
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
- 空白与物理换行不产生换行或缩进 token（Ink 全语言非换行敏感）。
- 垂直制表符（`\v`，`U+000B`）、换页符（`\f`，`U+000C`）以及 NEXT LINE（`U+0085`）、NBSP（`U+00A0`）、OGHAM SPACE MARK（`U+1680`）、EN QUAD（`U+2000`）、LINE SEPARATOR（`U+2028`）、PARAGRAPH SEPARATOR（`U+2029`）、全角空格（`U+3000`）等其他 Unicode 空白**不作为空白跳过**，在字面量与注释之外直接报 `INK-T0004`（`InvalidCharacter`）。
- 字符串、字符字面量和注释之外的反斜杠 `\` **没有续行作用**（包括 `\` 紧接换行），直接报 `INK-T0004`（`InvalidCharacter`）。

---

## 3. 注释

注释仅在字符串和字符字面量之外识别，作为 token 分隔符跳过，不产生任何 token（`TokenKind` 不定义 `LINE_COMMENT` 或 `BLOCK_COMMENT`）：

- **行注释（`//`）**：从 `//` 延续至下一个物理换行（`\n`、`\r\n` 或 `\r`）或文件结束；**不支持**反斜杠续行（例如 `// ignored\` 紧接物理换行后再写 `c` 时，`c` 作为新行首个 token 正常扫描）。
- **块注释（`/* ... */`）**：从 `/*` 延续至首次出现的 `*/`。
  - **不可嵌套**：`/* outer /* inner */ name */` 在首个 `*/` 处结束，后续产生 `IDENTIFIER("name")`、`STAR`、`SLASH`。
  - 未闭合的块注释（如 `/*`、`/*/`、`/* abc`、`/* /* */ /*`）报词法错误 `INK-T0019`（`UnterminatedBlockComment`），错误范围覆盖自 `/*` 起始至文件末尾。
- **不拼接两侧文本**：跳过注释永远不会将左右两侧文本合并为单个 token（例如 `a/**/b` 产生两个 `IDENTIFIER`，`1/**/2` 产生两个 `INTEGER_LITERAL`，`+/**/+` 产生两个 `PLUS`，`#/**/if` 产生 `HASH` 与 `KW_IF`，`r/**/"abc"` 产生 `IDENTIFIER("r")` 与普通 `STRING_LITERAL`）。
- 字符串和字符字面量内部的 `//`、`/*`、`*/` 仅作为普通字面量内容，不开启注释。

---

## 4. 标识符、关键字与预声明名称

### 4.1 标识符（`IDENTIFIER`）与 NFC 规范化

- 采用 **Unicode 15.1.0** 的标识符字符属性：
  - 首字符：`XID_Start` 或 ASCII 下划线 `_`（`U+005F`）；
  - 后续字符：零个或多个 `XID_Continue`（`XID_Start ∪ XID_Continue_Additional`）。
- **先按原始码点校验边界，再做 NFC 规范化**：
  - 扫描完整个合法字符序列后，对原始文本执行 Unicode **NFC（规范组合）** 规范化（不执行 NFKC 兼容折叠，也不改变大小写）；
  - 规范化结果相同的标识符视为同一名称（例如 `e` + `U+0301` 与 `é`（`U+00E9`）均规范化为 `é`，`K`（`U+212A` 开尔文符号）与 `K` 均规范化为 `K`）；
  - 兼容等价字符保持区分（例如 `ﬀ` `U+FB00`、全角 `Ａ` `U+FF21` 不折叠为 `ff`、`A`）；
  - 严格区分大小写（例如 `K` ≠ `k`，`Self` ≠ `self`，`Public` ≠ `public`）。
- 若内部 NFC 规范化失败，报告内部编译错误 `INK-T0020`（`NormalizationFailed`）。

### 4.2 下划线与关键字分类

完整扫描并完成 NFC 规范化后，按以下顺序分类：

1. 恰好等于 `"_"` → 归为符号 token **`UNDERSCORE`**（`TokenKind::Underscore`）；`__`、`_1`、`_as` 等长度大于 1 的下划线开头名称归为 `IDENTIFIER`。
2. 精确匹配以下 **45 个小写 ASCII 关键字**之一 → 归为对应 `KW_*` 关键字 token。
3. 其余一律归为 **`IDENTIFIER`**，其 `IdentifierInfo::Name` 保存 NFC 规范化后的 UTF-8 名称。

| 类别 | 关键字（共 45 个） |
| :--- | :--- |
| 模块与导入 | `as`、`from`、`import` |
| 声明与可见性 | `assoc`、`attribute`、`class`、`comptime`、`const`、`decorator`、`enum`、`extend`、`func`、`interface`、`lambda`、`private`、`public`、`quote`、`ref`、`static`、`struct`、`template`、`union`、`using`、`var`、`where` |
| 控制流与匹配 | `break`、`case`、`continue`、`defer`、`do`、`else`、`for`、`if`、`in`、`is`、`match`、`return`、`try`、`while`、`yield` |
| 值与接收者字面量 | `false`、`null`、`self`、`super`、`true` |

### 4.3 非关键字的特殊与预声明标识符

以下名称在词法层均按普通 `IDENTIFIER` 识别，**不是**词法关键字：

- **内置类型、构造器与原语名称**：`i8`–`i64`、`u8`–`u64`、`isize`、`usize`、`f32`、`f64`、`bool`、`char`、`void`、`string`、`type`、`array`、`tuple`、`slice`、`mut_slice`、`ptr`、`const_ptr`、`Code`、`cast`、`dynCast`、`checkCast`、`constCast`、`ptrCast`、`typeof`、`typeInfo`、`implOf` 等，其归属与硬保留／软预声明规则见 [`basic-prelude-reserved`](semantic/01-basic-concepts.md#basic-prelude-reserved)。
- **上下文类型绑定 `Self`**：词法层为普通 `IDENTIFIER`，语义规则见 [`basic-contextual-self`](semantic/01-basic-concepts.md#basic-contextual-self)。
- **双下划线协议标识符（`__*__`）**：如 `__init__`、`__add__` 等在词法层均为普通 `IDENTIFIER`，语义层全局保留给语言协议专用（见 [`basic-decl-context`](semantic/01-basic-concepts.md#basic-decl-context)）。
- **独立拼写的 `elif`、`endif`**：仅带 `#` 前缀的 `#elif`、`#endif` 为预处理指令 token；裸 `elif`、`endif` 为普通 `IDENTIFIER`。
- **非保留历史／其他语言拼写**：`default`、`export`、`extern`、`field`、`implements`、`init`、`deinit`、`inout`、`let`、`property`、`switch` 均为普通 `IDENTIFIER`。

---

## 5. 数值字面量（`INTEGER_LITERAL`、`FLOAT_LITERAL`）

### 5.1 合法形态

数值字面量仅接受 **ASCII 数字**（`0`–`9` 及十六进制的 `a`–`f` / `A`–`F`）；非 ASCII 数字（如阿拉伯-印地数字 `U+0661`、全角数字 `U+FF14`）不构成数值数字。

- **整数字面量（`INTEGER_LITERAL`）**：
  - **十进制**：一个或多个 ASCII 十进制数字 `[0-9]+`；允许前导零且**不因此转为八进制**（例如 `0`、`0009`、`1234567890` 均为十进制 `INTEGER_LITERAL`）。
  - **二进制**：`0b` 或 `0B` 后紧跟一个或多个 `[0-1]`（例如 `0b101`、`0B0`）。
  - **八进制**：`0o` 或 `0O` 后紧跟一个或多个 `[0-7]`（例如 `0o765`、`0O0`）。
  - **十六进制**：`0x` 或 `0X` 后紧跟一个或多个 `[0-9a-fA-F]`（例如 `0xabcdef`、`0X0123456789ABCDEF`）。
- **浮点字面量（`FLOAT_LITERAL`）**：仅支持十进制，由以下两种形式之一构成：
  - **小数形式**：`[0-9]+ "." [0-9]+ ( ("e" | "E") ("+" | "-")? [0-9]+ )?`；
  - **指数形式**：`[0-9]+ ("e" | "E") ("+" | "-")? [0-9]+`。
  - 各数字串均为非空的 ASCII 十进制数字序列；合法十进制数值只要包含小数点或指数即归为 `FLOAT_LITERAL`，否则归为 `INTEGER_LITERAL`（例如 `1e3`、`1.0`、`1.0e3`、`1e99999`、`00.09`、`1E+2`、`1e-2`、`0.0E-0001` 均为 `FLOAT_LITERAL`，`1`、`0009` 为 `INTEGER_LITERAL`）。
- **正负号归属**：字面量前的一元 `+` / `-` 独立分词为 `PLUS` / `MINUS`；浮点指数内部的 `+` / `-` 属于 `FLOAT_LITERAL` token 本身（例如 `-1e-3` 切分为 `MINUS` 与 `FLOAT_LITERAL("1e-3")`）。
- **词法阶段不检查数值范围**：词法分析仅验证书写形式并记录进制元数据（`NumericInfo::Base`），不将字面量解析为固定位宽的宿主整数或浮点，也不因数值超出某个固定类型范围而报词法错误（例如 10000 位十进制／十六进制整数与 `1e99999` 均词法合法）。具体类型推导与溢出检查由下游语义阶段（[`type-literal-default`](semantic/02-types-and-conversions.md#type-literal-default)）或预处理器完成。

### 5.2 小数点与范围运算符边界

小数点仅在两侧均紧邻 ASCII 十进制数字时构成十进制浮点字面量：

| 输入示例 | 分词结果 |
| :--- | :--- |
| `.5` | `DOT`、`INTEGER_LITERAL("5")` |
| `1.` | `INTEGER_LITERAL("1")`、`DOT` |
| `1..2` | `INTEGER_LITERAL("1")`、`DOT_DOT`、`INTEGER_LITERAL("2")` |
| `1..=2` | `INTEGER_LITERAL("1")`、`DOT_DOT_EQUAL`、`INTEGER_LITERAL("2")` |
| `1...2` | `INTEGER_LITERAL("1")`、`ELLIPSIS`、`INTEGER_LITERAL("2")` |
| `1.2.3` | `FLOAT_LITERAL("1.2")`、`DOT`、`INTEGER_LITERAL("3")` |
| `0xFF..0x100` | `INTEGER_LITERAL("0xFF")`、`DOT_DOT`、`INTEGER_LITERAL("0x100")` |
| `1.0..2.0` | `FLOAT_LITERAL("1.0")`、`DOT_DOT`、`FLOAT_LITERAL("2.0")` |

### 5.3 禁止形态与不回退错误边界

以下非法数值形态一律直接报词法错误，**绝不回退拆分**为多个合法 token：

1. **进制数字越界（`INK-T0006`，`DigitOutOfRange`）**：二进制或八进制前缀及有效数字后紧邻超出该进制的 ASCII 十进制数字（如 `0b2`、`0b102`、`0o8`、`0O778`）。
2. **缺失进制数字（`INK-T0005`，`MissingBaseDigits`）**：`0b`/`0B`、`0o`/`0O`、`0x`/`0X` 后未紧跟该进制的有效数字（且非上述越界 ASCII 十进制数字，如 `0b`、`0o`、`0x`、`0xG`）。
3. **禁止十六进制浮点（`INK-T0009`，`HexadecimalFloat`）**，同时避免误伤十六进制整数的成员／方法访问：
   - 合法十六进制整数后出现以下三种形态之一时，判定为非法十六进制浮点并报 `INK-T0009`：
     1. 紧跟 `p` 或 `P`（如 `0x1p2`、`0x1P+2`）；
     2. 紧跟 `.` 与 ASCII 十进制数字 `[0-9]`（如 `0x1.0p2`、`0x1.2`）；
     3. 紧跟 `.`、`[0-9a-fA-F]*`、`p`/`P`、显式符号 `+`/`-` 与 `[0-9]+`，且末尾不紧邻 `XID_Continue`（如 `0x1.fp+2`、`0x1.p-3`）。
   - 其他 `.` 后接标识符的情形（包括形如 `[0-9a-fA-F]*[pP][0-9]+` 的方法／成员名，如 `0xFF.abs()`、`0x10.bytes()`、`0xFF.deadbeef`、`0xFF.pow(2)`、`0x1.fp32`、`0x1.fp2`、`0x1.p2`、`0xFF.ap0`、`0x1.fp+a`）正常切分为 `INTEGER_LITERAL`、`DOT`、`IDENTIFIER`（及后续 token）。
4. **残缺指数（`INK-T0007`，`MissingExponentDigits`）**：`e`/`E` 及可选 `+`/`-` 后缺少至少一位 ASCII 十进制数字（如 `1e`、`1E+`、`1e-`、`1.0e`、`1.0E-foo`、`1e+ 2`，或 `1e` 后接非 ASCII 数字 `U+0661`）。
5. **禁止下划线分隔符、类型后缀及紧邻 `XID_Continue`（`INK-T0008`，`InvalidNumericSuffix`）**：合法数值主体结束后，若紧邻任意 Unicode 15.1.0 `XID_Continue` 字符（含 `_`、ASCII 字母、Unicode 字母、组合音标与非 ASCII 数字），将整个尾部连同数值整体报 `INK-T0008`（如 `1_000`、`1_`、`0xFF_u8`、`1f`、`1u32`、`1.0d`、`1e3abc`、`0o7z`、`0b1a`、`1r"x"`、`1α`、`1中`，以及 `1` 后紧接组合音标 `U+0301` 或非 ASCII 数字 `U+0661`）。

---

## 6. 字符串字面量（`STRING_LITERAL`）

- **定界符**：仅支持双引号短字符串（`"..."`）与三双引号多行字符串（`"""..."""`）；**不支持**单引号或三单引号字符串（单引号恒开启字符字面量）。
- **前缀**：仅支持无前缀及紧邻起始引号的 `r` / `R` 原始前缀（`r"..."`、`R"..."`、`r"""..."""`、`R"""..."""`）。前缀仅在 token 起始位置生效，前缀与起始引号之间不得有空白或注释；其他字母前缀（如 `f"abc"`、`xr"abc"`）按标识符加普通字符串分别分词（见第 10 节示例表）。
- **三双引号优先且不回退**：在字符串起始位置，连续三个 `"` 优先识别为三双引号定界符；一旦识别为三双引号字符串，后续未遇到匹配的闭合 `"""` 时直接报 `INK-T0010`（`UnterminatedString`），**绝不回退**为短字符串（例如 `"""`、`""""`、`"""""`、`r"""`、`R"""abc""` 均报未闭合；`""""""` 与 `r""""""` 为合法空多行字符串）。
- **四种模式（`StringMode`）**：

| 写法 | `StringMode` | 转义与续行 | 物理换行 | 结束定界规则 |
| :--- | :--- | :--- | :--- | :--- |
| `"..."` | `EscapedSingleLine` | 按第 8 节处理转义与 `\<换行>` 续行 | 禁止未转义物理换行（`INK-T0012`） | 首次遇到未被转义的 `"` |
| `r"..."` / `R"..."` | `RawSingleLine` | 无转义、无续行；`\` 始终为普通字符 | 禁止任何物理换行，含 `\<换行>`（`INK-T0012`） | 首次遇到 `"`（内容允许以任意数量 `\` 结尾） |
| `"""..."""` | `EscapedMultiline` | 按第 8 节处理转义与 `\<换行>` 续行 | 允许；物理换行归一化为 LF（`\n`） | 首次遇到未被转义的 `"""`；未构成闭合定界符的单个 `"` 或连续 `""` 作为内容保留 |
| `r"""..."""` / `R"""..."""` | `RawMultiline` | 无转义、无续行；`\` 始终为普通字符 | 允许；物理换行归一化为 LF（`\n`） | 首次遇到 `"""`；单个 `"` 或 `""` 及末尾任意数量 `\` 均作为内容保留 |

- **不进行 Unicode 规范化**：字符串字面量内容保持原码点序列，不执行 NFC 规范化（例如 `"e\u0301"` 保留 `U+0065` 与 `U+0301` 两个标量值）。
- **未闭合报错**：到达文件末尾前未遇到匹配结束定界符时，报 `INK-T0010`（`UnterminatedString`）。
- **不合并相邻字符串**：词法阶段绝不合并相邻字符串字面量；在遵守定界符优先级的前提下，`"a" "b"`、`"a""b"` 和 `"a"/**/"b"` 均产生两个独立的 `STRING_LITERAL`，`"""x"""name` 产生 `STRING_LITERAL("x")` 与 `IDENTIFIER("name")`。
- **解码结果**：`StringInfo::Decoded` 以 UTF-8 编码保存解码后的 Unicode 标量值序列（允许包含通过转义产生的 `U+0000`）。

---

## 7. 字符字面量（`CHAR_LITERAL`）

- **定界符与前缀**：使用一对单引号（`'...'`）作为定界符，**不支持**三单引号形式（`'''` 被扫描为空字符字面量 `''` 并直接报长度错误）；仅支持无前缀及紧邻起始单引号的 `r` / `R` 原始前缀（`r'...'`、`R'...'`）。
- **转义与物理换行规则**：
  - 普通字符字面量（`'...'`）与普通短字符串采用相同的转义和物理换行规则：禁止未转义物理换行（`INK-T0012`），允许 `\<物理换行>` 续行（例如 `'\<物理换行>a'` 解码为 `'a'`，而 `'\<物理换行>'` 解码为 0 个标量值并报长度错误），在首次遇到未被转义的 `'` 时结束。
  - 原始字符字面量（`r'...'` / `R'...'`）与原始短字符串采用相同规则：`\` 始终为普通字符、不转义单引号、不续行，禁止任何物理换行（`INK-T0012`），在首次遇到 `'` 时结束。
- **恰好一个 Unicode 标量值**：
  - 内容**不进行** Unicode NFC 规范化；
  - 完成物理换行处理与转义解码后，必须恰好包含 **1 个 Unicode 标量值**（`U+0000`–`U+D7FF` 或 `U+E000`–`U+10FFFF`），按标量值个数计数，**不按** UTF-8 字节数、UTF-16 码元数或用户可见字形簇（grapheme cluster）计数；
  - 0 个标量值或超过 1 个标量值报 `INK-T0013`（`InvalidCharacterLength`）；未闭合报 `INK-T0011`（`UnterminatedCharacter`）；解码结果保存在 `CharInfo{Value, Raw}` 中。

| 字符字面量示例 | 结果 |
| :--- | :--- |
| `'a'`、`'中'`、`'😀'`、`'\U0001F600'` | 合法，各自解码为对应的单个 Unicode 标量值。 |
| `r'\'` | 合法，内容为一个反斜杠（`U+005C`），`Raw = true`。 |
| `'\0'`、`'\xFF'`、`'\u0301'`、`'\''` | 合法，分别解码为 `U+0000`、`U+00FF`、`U+0301`、`U+0027`。 |
| `''`、`r''`、`'''` | 词法错误（`INK-T0013`），解码后包含 0 个标量值。 |
| `r'\n'`、`'\x414'` | 词法错误（`INK-T0013`），解码后包含 2 个标量值。 |
| `'e\u0301'` | 词法错误（`INK-T0013`），内容不执行 NFC 规范化，包含 2 个标量值。 |
| `'🇨🇳'`（`U+1F1E8 U+1F1F3`） | 词法错误（`INK-T0013`），包含 2 个区域指示标量值（不按字形簇计数）。 |
| `'\uD83D\uDE00'` | 词法错误（`INK-T0016`），禁止代理码点转义，不将代理对合并为单个字符。 |

---

## 8. 转义序列与物理换行处理

以下转义形式参考 [Python 3.14 词法转义规范](https://docs.python.org/3.14/reference/lexical_analysis.html#escape-sequences)，**仅适用于不带 `r`/`R` 前缀的字符串和字符字面量**。与 Python 不同，Ink 中**所有未知或不完整的转义一律直接报词法错误**（绝不原样保留反斜杠）。

### 8.1 通用约束

1. **大小写敏感性**：转义引导字母严格区分大小写（仅 `\a`、`\b`、`\f`、`\n`、`\r`、`\t`、`\v`、`\x`、`\u`、`\U`、`\N`；例如 `\X41`、`\A` 非法）；十六进制数字 `a`–`f` / `A`–`F` 不区分大小写。
2. **严格 ASCII 数字**：八进制与十六进制转义仅接受 ASCII 数字与十六进制字母；非 ASCII 数字（如全角 `４`）直接报 `INK-T0014`。
3. **标量值范围限制**：八进制转义值不得超过 `0o377`（`0xFF`），超限报 `INK-T0015`（`OctalEscapeOutOfRange`）；任何转义均不得产生代理码点（`U+D800`–`U+DFFF`）或超过 `U+10FFFF` 的码点，违者报 `INK-T0016`（`InvalidUnicodeScalar`）。
4. **定长消费与不递归重解析**：八进制转义最多读取 3 位八进制数字，定长转义恰好读取规定位数，多余字符作为后续普通内容（例如 `"\1234"` → `"S4"`，`"\78"` → `U+0007` 与 `'8'`，`"\x414"` → `"A4"`，`"\u00414"` → `"A4"`，`"\U000000414"` → `"A4"`，`'\x414'` 因含 2 个标量值报 `INK-T0013`）。转义结果绝不再次作为源码解析，也不递归转义（例如 `"\x5Cn"` 解码为反斜杠 `\` 与字母 `n` 两个字符而非换行符 LF，`"\x22"` 解码为 `"` 且不结束字符串，`"\x2F\x2A"` 解码为 `"/*"` 且不开启注释）。不支持 `\u{...}` 花括号十六进制转义（报 `INK-T0014`）。
5. **物理换行归一化优先于转义**：包括原始多行字符串在内，字面量中直接出现的物理换行（`\r\n`、`\r`、`\n`）先统一为 LF（`\n`，`U+000A`），再按对应字面量规则处理；通过转义生成的 `\r`（`U+000D`）不参与物理换行归一化（例如多行字符串中直接出现物理 CRLF 后接转义 `\r` 时，物理 CRLF 归一化为 `U+000A`，而转义 `\r` 保持为 `U+000D`）。

### 8.2 转义形式总表

| 转义形式 | 规则与解码结果 | 失败诊断 |
| :--- | :--- | :--- |
| `\\` | 反斜杠，`U+005C` | — |
| `\'` | 单引号，`U+0027` | — |
| `\"` | 双引号，`U+0022` | — |
| `\a` | 响铃（BEL），`U+0007` | — |
| `\b` | 退格（BS），`U+0008` | — |
| `\f` | 换页（FF），`U+000C` | — |
| `\n` | 换行（LF），`U+000A` | — |
| `\r` | 回车（CR），`U+000D` | — |
| `\t` | 水平制表（TAB），`U+0009` | — |
| `\v` | 垂直制表（VT），`U+000B` | — |
| `\ooo` | 连续读取 1 至 3 位 ASCII 八进制数字（`0`–`7`），解码为对应 Unicode 标量值（`\0`、`\00`、`\000` 均属此形式，产出 `U+0000`）；`\8`、`\9` 不属八进制转义，报 `INK-T0014` | 值 `> 0o377` 报 `INK-T0015` |
| `\xhh` | 恰好读取 2 位 ASCII 十六进制数字，解码为 Unicode 标量值 `U+0000`–`U+00FF`（注意：`\xFF` 表示标量值 `U+00FF` 而非原始字节 `0xFF`，在字符串中以 UTF-8 编码为 `C3 BF`） | 位数不足或非法数字报 `INK-T0014` |
| `\uhhhh` | 恰好读取 4 位 ASCII 十六进制数字，解码为对应 Unicode 标量值 | 位数不足报 `INK-T0014`；代理码点报 `INK-T0016` |
| `\Uhhhhhhhh` | 恰好读取 8 位 ASCII 十六进制数字，解码为对应 Unicode 标量值 | 位数不足报 `INK-T0014`；代理码点或 `> U+10FFFF` 报 `INK-T0016` |
| `\N{name}` | 按 Unicode 15.1.0 正式字符名或完整别名表解析为单个 Unicode 标量值（细则见 8.3） | 语法残缺／空名称报 `INK-T0017`；未知名称报 `INK-T0018`；非标量报 `INK-T0016` |
| `\<物理换行>` | 续行：反斜杠紧接 `\n`、`\r\n` 或 `\r` 时删除反斜杠与该换行，不产出字符；反斜杠与换行之间不得插入空格或其他字符；下一行的前导缩进仍作为字面量内容保留 | 反斜杠后接空格再物理换行（如 `"a\ <物理换行>"`）按未知转义报 `INK-T0014` |

### 8.3 命名 Unicode 转义 `\N{name}` 细则

- **语法结构**：`\N` 后必须紧跟 `{`、非空名称 `name` 与同行的闭合 `}`；在到达 `}` 前若遇到 `"`、`'`、物理换行或文件末尾，或名称为空（如 `\N`、`\NA`、`\N{}`、`\N{`、`\N{LATIN CAPITAL LETTER A`），均报 `INK-T0017`（`InvalidNamedEscape`）。
- **字符集与大小写匹配**：`name` 仅允许 ASCII 字符（含非 ASCII 字节报 `INK-T0018`）；ASCII 字母不区分大小写（如 `sNoWmAn` 匹配 `U+2603`），但空格与连字符必须**精确匹配**（禁止多余前导／尾随／连续空格，也禁止将空格与连字符互换）。
- **支持的命名源**：
  1. Unicode 15.1.0 [NameAliases.txt](https://www.unicode.org/Public/15.1.0/ucd/NameAliases.txt) 的全部 5 类别名（`correction`、`control`、`alternate`、`figment`、`abbreviation`），例如 `NUL`、`NULL`、`LF`、`LINE FEED`、`BYTE ORDER MARK`、`BEL`、`BELL`。
  2. Unicode 15.1.0 正式字符名及算法命名（Hangul Syllables 如 `HANGUL SYLLABLE GA`，以及 `CJK UNIFIED IDEOGRAPH-`、`CJK COMPATIBILITY IDEOGRAPH-`、`TANGUT IDEOGRAPH-`、`KHITAN SMALL SCRIPT CHARACTER-`、`NUSHU CHARACTER-`）；上述 5 类十六进制后缀算法名要求严格匹配规范的大写十六进制码点拼写，禁止多余前导零（例如 `CJK UNIFIED IDEOGRAPH-4E00` 合法，`CJK UNIFIED IDEOGRAPH-04E00` 报 `INK-T0018`）。
- **不支持命名字符序列**：多码点命名序列（如 `KEYCAP DIGIT ONE`）不予识别，报 `INK-T0018`（`UnknownUnicodeName`）。

---

## 9. 预处理指令与 `#` 符号

Layer 1 条件编译使用 4 个独立预处理指令 token（见 [Ink-Preprocessor-Rules.bnf](Ink-Preprocessor-Rules.bnf)），在 `token.def` 中通过独立的 `INK_DIRECTIVE` 宏声明，与关键字（`isKeyword()`）和符号（`isSymbol()`）两两互斥：

- `#if`（`HASH_IF`）
- `#elif`（`HASH_ELIF`）
- `#else`（`HASH_ELSE`）
- `#endif`（`HASH_ENDIF`）

扫描器遇到 `#` 时采用以下确定性规则：

1. **紧邻标识符起始字符**：若 `#` 后（中间无任何空白或注释）紧跟 `_` 或 Unicode 15.1.0 `XID_Start` 字符，则完整扫描后续所有 `XID_Continue` 字符，并对完整片段 `#<word>` 执行 NFC 规范化：
   - 精确匹配 `#if`、`#elif`、`#else`、`#endif` 之一 → 发射对应预处理指令 token；
   - 否则一律直接报词法错误 `INK-T0024`（`UnknownDirective`），错误范围覆盖整个 `#<word>`，**绝不拆分**为 `#` + `IDENTIFIER` 或 `#if` + 尾缀（例如 `#ifdef`、`#ifndef`、`#define`、`#if_`、`#if2`、`#IF`、`#If`、`#ELIF`、`#ELSE`、`#ENDIF`、`#_`、`#_if`、`#r"x"`、`#if` 接 `U+0301`、`#e` 接 `U+0301`、`#K`（`U+212A`）、`#中文` 均报 `INK-T0024`）。
2. **其他后续字符**：若 `#` 位于文件末尾，或后接非 `XID_Start` / 非 `_` 的字符（如 `#[attr]`、`# [attr]`、`# if`、`#/**/if`、`##`、`#1`），则发射普通符号 token **`HASH`**（`#`），供 Layer 2 `Attribute`（`#[...]`）使用。
   - 若 `#` 后紧跟非 `XID_Start` 的非法字符（如 `#` 后紧接独立组合音标 `U+0301`），则先发射 `HASH`，再于下一位置对 `U+0301` 报 `INK-T0004`（`InvalidCharacter`）。
3. **未命中分支的词法合法性**：由于词法分析早于 Layer 1 条件裁剪执行，`#if` / `#elif` / `#else` 未命中分支内部仍必须完全满足本规范的词法合法性（UTF-8、无 NUL、字面量与块注释闭合、无未知 `#ident` 指令等）。

---

## 10. 标点、运算符与最长匹配规则

### 10.1 标点与运算符（共 53 个）

所有 53 个符号均位于 `INK_SYMBOL` 分组（`isSymbol()` 返回 `true`）：

- **分隔与元编程标点（17 个）**：`(`、`)`、`[`、`]`、`{`、`}`、`,`、`;`、`:`、`#`、`$`、`@`、`.`、`..`、`..=`、`...`、`_`
- **算术、位与逻辑运算（12 个）**：`+`、`-`、`*`、`/`、`%`、`!`、`~`、`&`、`|`、`^`、`&&`、`||`
- **移位与比较运算（8 个）**：`<<`、`>>`、`<`、`<=`、`>`、`>=`、`==`、`!=`
- **赋值与复合赋值（11 个）**：`=`、`+=`、`-=`、`*=`、`/=`、`%=`、`&=`、`|=`、`^=`、`<<=`、`>>=`
- **可空与箭头（5 个）**：`?`、`??`、`?.`、`->`、`=>`

注：`++`、`--`、`::` **不是** Ink 符号（例如 `+++` 切分为三个 `PLUS`，`---` 切分为三个 `MINUS`，`::` 切分为两个 `COLON`）。

### 10.2 扫描分派顺序与最长匹配规则

词法分析器在每个 token 起始位置按以下固定优先级分派，并在各规则内应用最长匹配（Maximal Munch）：

1. 跳过受支持的空白与物理换行；
2. 跳过行注释 `//` 或块注释 `/* ... */`；
3. 识别字面量：仅当起始字符为 `"`、`'`，或为 `r`/`R` 且紧邻 `"`/`'` 时进入字面量扫描（三双引号 `"""` 优先于 `"`）；
4. 起始字符为 ASCII `0`–`9` 时进入数值扫描；
5. 起始标量值为 `_` 或 `XID_Start` 时完整扫描 `XID_Continue` 并 NFC 规范化，再依次判定 `_`、45 个关键字或 `IDENTIFIER`；
6. 起始字符为 `#` 时按第 9 节规则判定预处理指令或 `HASH`；
7. 按最长前缀匹配 53 个符号（`matchSymbolPrefix`）；
8. 均不匹配时，将当前整个 Unicode 标量值的 UTF-8 字节范围报 `INK-T0004`（`InvalidCharacter`）。

**优先于通用最长匹配的硬规则**：三双引号定界符优先级，以及未闭合字面量、未闭合块注释、非法数值和未知 `#ident` 指令一律不回退的规则，优先级高于通用最长匹配。

#### 字面量前缀边界示例

| 输入示例 | 分词结果 |
| :--- | :--- |
| `r"abc"`、`R'c'` | 原始 `STRING_LITERAL`、原始 `CHAR_LITERAL` |
| `r "abc"`、`R 'c'` | `IDENTIFIER` + 普通字面量 |
| `xr"abc"`、`f"abc"`、`rr'c'`、`f'c'` | `IDENTIFIER`（`xr`/`f`/`rr`）+ 普通字面量（不支持的前缀拼写本身不构成词法错误，合法性交由语法分析判定） |
| `r/**/"abc"` | `IDENTIFIER("r")` + 普通 `STRING_LITERAL("abc")`（注释作为分隔符跳过） |

#### 重叠运算符最长匹配示例

| 输入示例 | 分词结果 |
| :--- | :--- |
| `<<=` / `<<` / `<` | `SHIFT_LEFT_ASSIGN` / `SHIFT_LEFT` / `LESS` |
| `>>>=` | `SHIFT_RIGHT`（`>>`）、`GREATER_EQUAL`（`>=`） |
| `....` / `.....` / `..=.` | `ELLIPSIS` + `DOT` / `ELLIPSIS` + `DOT_DOT` / `DOT_DOT_EQUAL` + `DOT` |
| `====` / `&&&` / `\|\|\|` | `EQUAL_EQUAL` + `EQUAL_EQUAL` / `AMP_AMP` + `AMP` / `PIPE_PIPE` + `PIPE` |
| `??` / `?.` / `?` | `NULL_COALESCE` / `QUESTION_DOT` / `QUESTION` |
| `=>` / `->` | `FAT_ARROW` / `ARROW` |

---

## 11. 文件结束、源码位置与 Token 载荷

- **文件结束（`END_OF_FILE`）**：正常扫描完成至文件末尾时，在输出 token 流末尾追加恰好一个 `END_OF_FILE`，其 `SourceRange` 为 `[Source.size(), Source.size())`（零长度有效区间）。空文件及仅含空白或注释的文件同样产生单个 `END_OF_FILE`；文件末尾不要求存在换行。
- **失败时的流状态**：词法分析遇到首个错误即停止扫描，`TokenizedBuffer::succeeded()` 返回 `false`，`tokens()` 仅保留出错前已完整产出的 token 前缀，**不追加** `END_OF_FILE` 或合成错误 token。
- **源码位置（`SourceRange`）**：
  - 每个 token 的源码范围使用原始 UTF-8 缓冲区中从 `0` 开始的字节偏移，以左闭右开区间 `[Begin, End)` 表示，原始字节长度为 `End - Begin`；
  - 字面量的 `SourceRange` 包含其可选 `r`/`R` 前缀、起始定界符、内容与结束定界符；
  - 标识符 NFC 规范化、字面量物理换行归一化与转义解码仅影响 token 的解码载荷，**绝不改变**原始源码字节与 `SourceRange`；
  - 1-based 行号由 `SourceBuffer::lineStarts()` 依据原始文本中的 LF、CRLF、CR 边界计算（CRLF 计为一次换行）。
- **Token 载荷（`TokenPayload`）**：

| Token 类别 | 载荷类型 | 说明 |
| :--- | :--- | :--- |
| `IDENTIFIER` | `IdentifierInfo` | `Name`：NFC 规范化后的 UTF-8 名称 |
| `INTEGER_LITERAL`、`FLOAT_LITERAL` | `NumericInfo` | `Base`：`Binary` / `Octal` / `Decimal` / `Hexadecimal`（浮点恒为 `Decimal`） |
| `STRING_LITERAL` | `StringInfo` | `Mode`（4 种字符串模式）与 `Decoded`（UTF-8 解码标量值序列，含转义 NUL） |
| `CHAR_LITERAL` | `CharInfo` | `Value`（`char32_t` Unicode 标量值）与 `Raw`（是否带 `r`/`R` 前缀） |
| 关键字、符号、预处理指令、`END_OF_FILE` | `std::monostate` | 无额外载荷；固定拼写可通过 `tokenSpelling()` 查询 |

---

## 12. 与预处理器及主文法的词法接口契约

Ink 词法分析器严格保持**无状态**，不因语法上下文改变分词行为；下游阶段与词法层的全部接口边界明确收敛于以下 5 点：

1. **Layer 2 Parser 仅有的 2 处词法拆分点**（详见 [Ink-grammar-Rules.bnf](Ink-grammar-Rules.bnf) Step 10）：
   - **嵌套可空类型 `??T`**：词法器始终切分为单个 `NULL_COALESCE`（`??`）；Parser 在 `Type` 或 `UnaryExpr` 起始处（`RangeExpr` 的 `..` 后除外，`..=` 后允许拆分）按字节拆分为两个 `QUESTION`（`?`）。
   - **嵌套元组链式下标 `t.0.1` / `t?.0.1`**：词法器切分为 `DOT`/`QUESTION_DOT` 与 `FLOAT_LITERAL("0.1")`；Parser 在 `.` / `?.` 后遇到无指数纯十进制 `FLOAT_LITERAL` 时，按小数点拆分为连续两次十进制整数下标访问（并统一校验无前导零规则；引导符为 `?.` 时首段为可选下标 `?.0`，次段为普通下标 `.1`）。
2. **基于 `SourceRange` 的物理相邻约束（`Prev.Span.getEnd() == Curr.Span.getBegin()`）**：以下组合在词法层作为独立 token 发射，由下游阶段凭 `SourceRange` 校验中间不得夹杂空白或注释：
   - 否定比较／类型测试 `!in`（Layer 1 预处理器与 Layer 2 Parser 共用）与 `!is`（Layer 2 Parser）；
   - `from ...` 相对导入前缀 `RelativePrefix` 中的连续点号序列（`.` / `..` / `...`）；
   - 元编程拼接、平铺块与多阶段转义中的 `$(`、`${` 与 `$$+(`（`DOLLAR` 与紧随的 `LPAREN` / `LBRACE` / `DOLLAR`）。
3. **文法元类别与实际 `TokenKind` 的区分**：
   - [Ink-Preprocessor-Rules.bnf](Ink-Preprocessor-Rules.bnf) 中的 `RAW_TOKEN`（除 4 个预处理指令与 `END_OF_FILE` 外的任意 token）与 [Ink-grammar-Rules.bnf](Ink-grammar-Rules.bnf) 中的 `QUOTE_RAW_TOKEN`（除 `{`/`}`/`(`/`)`/`[`/`]`/`$`/`END_OF_FILE` 外的任意 token）均为文法元类别，**不是**独立的 `TokenKind`。
4. **布尔与空值字面量**：`true`、`false`、`null` 在词法层为关键字 token（`KW_TRUE`、`KW_FALSE`、`KW_NULL`），在 Layer 2 文法中归入 `Literal`（`true`/`false` 亦复用于 Layer 1 `CondLiteral`）。
5. **数值字面量下游解析**：Layer 1 预处理器仅接受 `INTEGER_LITERAL` 并按 64 位有符号整数校验范围；Layer 2 及语义阶段按 [`type-literal-default`](semantic/02-types-and-conversions.md#type-literal-default) 与上下文期望类型对整数／浮点字面量定型与检查溢出。

---

## 13. 词法诊断代码清单

所有词法诊断均在 [`src/include/ink/core/diagnostic/diagnostic_user.def`](../src/include/ink/core/diagnostic/diagnostic_user.def) 与 [`diagnostic_ice.def`](../src/include/ink/core/diagnostic/diagnostic_ice.def) 中注册：

### 13.1 用户源码词法错误（User Error）

| 诊断码 | 枚举名 | 触发条件 |
| :--- | :--- | :--- |
| `INK-T0001` | `InvalidUtf8` | 源文本存在非法 UTF-8 字节序列（截断、非法连续字节、过长编码、代理码点或超出 `U+10FFFF`） |
| `INK-T0002` | `UnexpectedBom` | 源文件开头（偏移 0）存在 UTF-8 BOM（`EF BB BF`） |
| `INK-T0003` | `NullInSource` | 源文本任意位置直接出现原始 NUL 字节（`U+0000`） |
| `INK-T0004` | `InvalidCharacter` | 字面量与注释之外出现不能开启合法 Ink token 的字符（含不支持的空白与裸 `\`） |
| `INK-T0005` | `MissingBaseDigits` | `0b`/`0B`、`0o`/`0O`、`0x`/`0X` 进制前缀后缺少该进制有效数字 |
| `INK-T0006` | `DigitOutOfRange` | 非十进制整数字面量中出现超出该进制的 ASCII 十进制数字（如 `0b2`、`0o8`） |
| `INK-T0007` | `MissingExponentDigits` | 浮点指数 `e`/`E`（及可选 `+`/`-`）后缺少 ASCII 十进制数字 |
| `INK-T0008` | `InvalidNumericSuffix` | 数值字面量后紧邻 `XID_Continue` 字符（禁止下划线分隔符与类型后缀） |
| `INK-T0009` | `HexadecimalFloat` | 出现不支持的十六进制浮点字面量形式 |
| `INK-T0010` | `UnterminatedString` | 字符串字面量（短字符串或三双引号字符串）未闭合 |
| `INK-T0011` | `UnterminatedCharacter` | 字符字面量未闭合 |
| `INK-T0012` | `NewlineInLiteral` | 普通短字面量中出现未转义物理换行，或原始短字面量中出现任何物理换行 |
| `INK-T0013` | `InvalidCharacterLength` | 字符字面量解码后不是恰好 1 个 Unicode 标量值 |
| `INK-T0014` | `InvalidEscape` | 未知或不完整的转义序列 |
| `INK-T0015` | `OctalEscapeOutOfRange` | 八进制转义值大于 `0o377`（`0xFF`） |
| `INK-T0016` | `InvalidUnicodeScalar` | 转义产生代理码点（`U+D800`–`U+DFFF`）或大于 `U+10FFFF` 的码点 |
| `INK-T0017` | `InvalidNamedEscape` | `\N{name}` 缺少 `{`、`}` 或名称为空 |
| `INK-T0018` | `UnknownUnicodeName` | `\N{name}` 中的名称不属于 Unicode 15.1.0 正式字符名或别名 |
| `INK-T0019` | `UnterminatedBlockComment` | 块注释 `/*` 未闭合 |
| `INK-T0024` | `UnknownDirective` | `#` 紧邻标识符起始字符构成未知的预处理指令名 |

### 13.2 内部编译错误（Internal Compiler Error）

| 诊断码 | 枚举名 | 触发条件 |
| :--- | :--- | :--- |
| `INK-T0020` | `NormalizationFailed` | 标识符或 `#<word>` 指令名执行 NFC 规范化失败 |
| `INK-T0021` | `TokenizerSourceNotFound` | `tokenizeSource()` 传入的 `SourceId` 未在当前 `SourceManager` 中注册 |
| `INK-T0022` | `SourceTooLarge` | 源文本字节长度超过 `SourceLocation::MaxByteOffset`（`2^32 - 2`） |
| `INK-T0023` | `TokenizerInvalidNumericToken` | 防御性不变式检查：数值 token 携带了非法元数据 |

---

## 14. 形式词法 EBNF 与完整 `TokenKind` 定义

### 14.1 词法形式定义（EBNF）

```ebnf
(* ---------------------------------------------------------------------------
 * 基础字符集、空白与注释（全局满足严格 UTF-8、无前导 BOM、无原始 U+0000）
 * 记法：#xNN 表示单个 Unicode 标量值；"..." 表示源码中的字面字符序列（不做转义解释）。
 * --------------------------------------------------------------------------- *)

BSLASH         ::= #x5C ; (* \ *)
DQUOTE         ::= #x22 ; (* " *)
SQUOTE         ::= #x27 ; (* ' *)
NEWLINE        ::= #x0D #x0A | #x0A | #x0D ;
WHITESPACE     ::= #x20 | #x09 | NEWLINE ;

LINE_COMMENT   ::= "//" ( UNICODE_SCALAR - (#x0D | #x0A) )* ;
BLOCK_COMMENT  ::= "/*" ( non-nesting characters up to first "*/" ) "*/" ;

(* ---------------------------------------------------------------------------
 * 数值字面量（尾部不得紧邻 Unicode 15.1.0 XID_Continue）
 * --------------------------------------------------------------------------- *)

DEC_DIGIT      ::= "0" | "1" | "2" | "3" | "4" | "5" | "6" | "7" | "8" | "9" ;
BIN_DIGIT      ::= "0" | "1" ;
OCT_DIGIT      ::= "0" | "1" | "2" | "3" | "4" | "5" | "6" | "7" ;
HEX_DIGIT      ::= DEC_DIGIT | "a" | "b" | "c" | "d" | "e" | "f"
                             | "A" | "B" | "C" | "D" | "E" | "F" ;

EXPONENT       ::= ( "e" | "E" ) ( "+" | "-" )? DEC_DIGIT+ ;

INTEGER_LITERAL ::= DEC_DIGIT+
                  | ( "0b" | "0B" ) BIN_DIGIT+
                  | ( "0o" | "0O" ) OCT_DIGIT+
                  | ( "0x" | "0X" ) HEX_DIGIT+ ;

FLOAT_LITERAL   ::= DEC_DIGIT+ "." DEC_DIGIT+ EXPONENT?
                  | DEC_DIGIT+ EXPONENT ;

(* ---------------------------------------------------------------------------
 * 转义序列、字符串与字符字面量
 * --------------------------------------------------------------------------- *)

SIMPLE_ESCAPE   ::= BSLASH ( BSLASH | SQUOTE | DQUOTE | "a" | "b" | "f" | "n" | "r" | "t" | "v" ) ;
OCTAL_ESCAPE    ::= BSLASH OCT_DIGIT ( OCT_DIGIT OCT_DIGIT? )? ; (* 值 <= 0o377 *)
HEX_ESCAPE      ::= BSLASH "x" HEX_DIGIT HEX_DIGIT ;
UNICODE4_ESCAPE ::= BSLASH "u" HEX_DIGIT HEX_DIGIT HEX_DIGIT HEX_DIGIT ; (* 必须为 Unicode 标量值 *)
UNICODE8_ESCAPE ::= BSLASH "U" HEX_DIGIT HEX_DIGIT HEX_DIGIT HEX_DIGIT
                               HEX_DIGIT HEX_DIGIT HEX_DIGIT HEX_DIGIT ; (* 必须为 Unicode 标量值 *)
NAMED_ESCAPE    ::= BSLASH "N{" UNICODE_15_1_NAME_OR_ALIAS "}" ;
LINE_CONT       ::= BSLASH NEWLINE ;

ESCAPE_SEQ      ::= SIMPLE_ESCAPE
                  | OCTAL_ESCAPE
                  | HEX_ESCAPE
                  | UNICODE4_ESCAPE
                  | UNICODE8_ESCAPE
                  | NAMED_ESCAPE
                  | LINE_CONT ;

SHORT_STR_ITEM     ::= ESCAPE_SEQ | ( UNICODE_SCALAR - (DQUOTE | BSLASH | #x0D | #x0A) ) ;
RAW_SHORT_STR_ITEM ::= UNICODE_SCALAR - (DQUOTE | #x0D | #x0A) ;
MULTI_STR_ITEM     ::= ESCAPE_SEQ | NEWLINE | ( UNICODE_SCALAR - (BSLASH | #x0D | #x0A) ) ; (* 不含未转义的结束 """ *)
RAW_MULTI_STR_ITEM ::= NEWLINE | ( UNICODE_SCALAR - (#x0D | #x0A) ) ; (* 不含结束 """ *)

TRIPLE_DQUOTE      ::= DQUOTE DQUOTE DQUOTE ;
STRING_LITERAL     ::= TRIPLE_DQUOTE MULTI_STR_ITEM* TRIPLE_DQUOTE
                     | ( "r" | "R" ) TRIPLE_DQUOTE RAW_MULTI_STR_ITEM* TRIPLE_DQUOTE
                     | DQUOTE SHORT_STR_ITEM* DQUOTE
                     | ( "r" | "R" ) DQUOTE RAW_SHORT_STR_ITEM* DQUOTE ;

CHAR_ITEM          ::= ESCAPE_SEQ | ( UNICODE_SCALAR - (SQUOTE | BSLASH | #x0D | #x0A) ) ;
RAW_CHAR_ITEM      ::= UNICODE_SCALAR - (SQUOTE | #x0D | #x0A) ;

(* 解码与换行处理后必须恰好包含 1 个 Unicode 标量值 *)
CHAR_LITERAL       ::= SQUOTE CHAR_ITEM+ SQUOTE
                     | ( "r" | "R" ) SQUOTE RAW_CHAR_ITEM SQUOTE ;

(* ---------------------------------------------------------------------------
 * 标识符（按原始字符匹配后执行 NFC；排除 "_" 与全部关键字）
 * --------------------------------------------------------------------------- *)

IDENT_RAW       ::= ( XID_START | "_" ) XID_CONTINUE* ;
IDENTIFIER      ::= NFC(IDENT_RAW) - ( "_" | keyword ) ;

(* ---------------------------------------------------------------------------
 * 关键字（45 个）
 * --------------------------------------------------------------------------- *)

KW_AS        ::= "as" ;
KW_ASSOC     ::= "assoc" ;
KW_ATTRIBUTE ::= "attribute" ;
KW_BREAK     ::= "break" ;
KW_CASE      ::= "case" ;
KW_CLASS     ::= "class" ;
KW_COMPTIME  ::= "comptime" ;
KW_CONST     ::= "const" ;
KW_CONTINUE  ::= "continue" ;
KW_DECORATOR ::= "decorator" ;
KW_DEFER     ::= "defer" ;
KW_DO        ::= "do" ;
KW_ELSE      ::= "else" ;
KW_ENUM      ::= "enum" ;
KW_EXTEND    ::= "extend" ;
KW_FALSE     ::= "false" ;
KW_FOR       ::= "for" ;
KW_FROM      ::= "from" ;
KW_FUNC      ::= "func" ;
KW_IF        ::= "if" ;
KW_IMPORT    ::= "import" ;
KW_IN        ::= "in" ;
KW_INTERFACE ::= "interface" ;
KW_IS        ::= "is" ;
KW_LAMBDA    ::= "lambda" ;
KW_MATCH     ::= "match" ;
KW_NULL      ::= "null" ;
KW_PRIVATE   ::= "private" ;
KW_PUBLIC    ::= "public" ;
KW_QUOTE     ::= "quote" ;
KW_REF       ::= "ref" ;
KW_RETURN    ::= "return" ;
KW_SELF      ::= "self" ;
KW_STATIC    ::= "static" ;
KW_STRUCT    ::= "struct" ;
KW_SUPER     ::= "super" ;
KW_TEMPLATE  ::= "template" ;
KW_TRUE      ::= "true" ;
KW_TRY       ::= "try" ;
KW_UNION     ::= "union" ;
KW_USING     ::= "using" ;
KW_VAR       ::= "var" ;
KW_WHERE     ::= "where" ;
KW_WHILE     ::= "while" ;
KW_YIELD     ::= "yield" ;

keyword ::= KW_AS
          | KW_ASSOC
          | KW_ATTRIBUTE
          | KW_BREAK
          | KW_CASE
          | KW_CLASS
          | KW_COMPTIME
          | KW_CONST
          | KW_CONTINUE
          | KW_DECORATOR
          | KW_DEFER
          | KW_DO
          | KW_ELSE
          | KW_ENUM
          | KW_EXTEND
          | KW_FALSE
          | KW_FOR
          | KW_FROM
          | KW_FUNC
          | KW_IF
          | KW_IMPORT
          | KW_IN
          | KW_INTERFACE
          | KW_IS
          | KW_LAMBDA
          | KW_MATCH
          | KW_NULL
          | KW_PRIVATE
          | KW_PUBLIC
          | KW_QUOTE
          | KW_REF
          | KW_RETURN
          | KW_SELF
          | KW_STATIC
          | KW_STRUCT
          | KW_SUPER
          | KW_TEMPLATE
          | KW_TRUE
          | KW_TRY
          | KW_UNION
          | KW_USING
          | KW_VAR
          | KW_WHERE
          | KW_WHILE
          | KW_YIELD ;

(* ---------------------------------------------------------------------------
 * 标点与运算符（53 个）
 * --------------------------------------------------------------------------- *)

LPAREN            ::= "(" ;
RPAREN            ::= ")" ;
LBRACKET          ::= "[" ;
RBRACKET          ::= "]" ;
LBRACE            ::= "{" ;
RBRACE            ::= "}" ;
COMMA             ::= "," ;
SEMICOLON         ::= ";" ;
COLON             ::= ":" ;
HASH              ::= "#" ;
DOLLAR            ::= "$" ;
AT                ::= "@" ;
DOT               ::= "." ;
DOT_DOT           ::= ".." ;
DOT_DOT_EQUAL     ::= "..=" ;
ELLIPSIS          ::= "..." ;
UNDERSCORE        ::= "_" ;
PLUS              ::= "+" ;
MINUS             ::= "-" ;
STAR              ::= "*" ;
SLASH             ::= "/" ;
PERCENT           ::= "%" ;
BANG              ::= "!" ;
TILDE             ::= "~" ;
AMP               ::= "&" ;
PIPE              ::= "|" ;
CARET             ::= "^" ;
AMP_AMP           ::= "&&" ;
PIPE_PIPE         ::= "||" ;
SHIFT_LEFT        ::= "<<" ;
SHIFT_RIGHT       ::= ">>" ;
LESS              ::= "<" ;
LESS_EQUAL        ::= "<=" ;
GREATER           ::= ">" ;
GREATER_EQUAL     ::= ">=" ;
EQUAL_EQUAL       ::= "==" ;
BANG_EQUAL        ::= "!=" ;
ASSIGN            ::= "=" ;
PLUS_ASSIGN       ::= "+=" ;
MINUS_ASSIGN      ::= "-=" ;
STAR_ASSIGN       ::= "*=" ;
SLASH_ASSIGN      ::= "/=" ;
PERCENT_ASSIGN    ::= "%=" ;
AMP_ASSIGN        ::= "&=" ;
PIPE_ASSIGN       ::= "|=" ;
CARET_ASSIGN      ::= "^=" ;
SHIFT_LEFT_ASSIGN ::= "<<=" ;
SHIFT_RIGHT_ASSIGN ::= ">>=" ;
QUESTION          ::= "?" ;
NULL_COALESCE     ::= "??" ;
QUESTION_DOT      ::= "?." ;
ARROW             ::= "->" ;
FAT_ARROW         ::= "=>" ;

symbol ::= LPAREN
         | RPAREN
         | LBRACKET
         | RBRACKET
         | LBRACE
         | RBRACE
         | COMMA
         | SEMICOLON
         | COLON
         | HASH
         | DOLLAR
         | AT
         | DOT
         | DOT_DOT
         | DOT_DOT_EQUAL
         | ELLIPSIS
         | UNDERSCORE
         | PLUS
         | MINUS
         | STAR
         | SLASH
         | PERCENT
         | BANG
         | TILDE
         | AMP
         | PIPE
         | CARET
         | AMP_AMP
         | PIPE_PIPE
         | SHIFT_LEFT
         | SHIFT_RIGHT
         | LESS
         | LESS_EQUAL
         | GREATER
         | GREATER_EQUAL
         | EQUAL_EQUAL
         | BANG_EQUAL
         | ASSIGN
         | PLUS_ASSIGN
         | MINUS_ASSIGN
         | STAR_ASSIGN
         | SLASH_ASSIGN
         | PERCENT_ASSIGN
         | AMP_ASSIGN
         | PIPE_ASSIGN
         | CARET_ASSIGN
         | SHIFT_LEFT_ASSIGN
         | SHIFT_RIGHT_ASSIGN
         | QUESTION
         | NULL_COALESCE
         | QUESTION_DOT
         | ARROW
         | FAT_ARROW ;

(* ---------------------------------------------------------------------------
 * 预处理指令（4 个，仅由 Layer 1 预处理器消费，不进入 Layer 2）
 * --------------------------------------------------------------------------- *)

HASH_IF    ::= "#if" ;
HASH_ELIF  ::= "#elif" ;
HASH_ELSE  ::= "#else" ;
HASH_ENDIF ::= "#endif" ;

directive ::= HASH_IF
            | HASH_ELIF
            | HASH_ELSE
            | HASH_ENDIF ;

(* ---------------------------------------------------------------------------
 * Token 总集合（共 108 种：6 词法类 + 45 关键字 + 53 符号 + 4 预处理指令）
 * --------------------------------------------------------------------------- *)

token ::= IDENTIFIER
        | INTEGER_LITERAL
        | FLOAT_LITERAL
        | CHAR_LITERAL
        | STRING_LITERAL
        | keyword
        | symbol
        | directive
        | END_OF_FILE ;
```

### 14.2 C++ `TokenKind` 与文法名对照（对齐 `token.def`）

`ink::frontend::tokenizer::TokenKind` 按 `INK_TOKEN`（6）→ `INK_KEYWORD`（45）→ `INK_SYMBOL`（53）→ `INK_DIRECTIVE`（4）顺序定义全部 **108** 个枚举项，使 `isKeyword()`、`isSymbol()` 与 `isDirective()` 可直接按枚举区间判定：

```cpp
enum class TokenKind
{
    // INK_TOKEN (6)
    EndOfFile,        // END_OF_FILE
    Identifier,       // IDENTIFIER
    IntegerLiteral,   // INTEGER_LITERAL
    FloatLiteral,     // FLOAT_LITERAL
    CharLiteral,      // CHAR_LITERAL
    StringLiteral,    // STRING_LITERAL

    // INK_KEYWORD (45)
    KwAs,             // KW_AS            "as"
    KwAssoc,          // KW_ASSOC         "assoc"
    KwAttribute,      // KW_ATTRIBUTE     "attribute"
    KwBreak,          // KW_BREAK         "break"
    KwCase,           // KW_CASE          "case"
    KwClass,          // KW_CLASS         "class"
    KwComptime,       // KW_COMPTIME      "comptime"
    KwConst,          // KW_CONST         "const"
    KwContinue,       // KW_CONTINUE      "continue"
    KwDecorator,      // KW_DECORATOR     "decorator"
    KwDefer,          // KW_DEFER         "defer"
    KwDo,             // KW_DO            "do"
    KwElse,           // KW_ELSE          "else"
    KwEnum,           // KW_ENUM          "enum"
    KwExtend,         // KW_EXTEND        "extend"
    KwFalse,          // KW_FALSE         "false"
    KwFor,            // KW_FOR           "for"
    KwFrom,           // KW_FROM          "from"
    KwFunc,           // KW_FUNC          "func"
    KwIf,             // KW_IF            "if"
    KwImport,         // KW_IMPORT        "import"
    KwIn,             // KW_IN            "in"
    KwInterface,      // KW_INTERFACE     "interface"
    KwIs,             // KW_IS            "is"
    KwLambda,         // KW_LAMBDA        "lambda"
    KwMatch,          // KW_MATCH         "match"
    KwNull,           // KW_NULL          "null"
    KwPrivate,        // KW_PRIVATE       "private"
    KwPublic,         // KW_PUBLIC        "public"
    KwQuote,          // KW_QUOTE         "quote"
    KwRef,            // KW_REF           "ref"
    KwReturn,         // KW_RETURN        "return"
    KwSelf,           // KW_SELF          "self"
    KwStatic,         // KW_STATIC        "static"
    KwStruct,         // KW_STRUCT        "struct"
    KwSuper,          // KW_SUPER         "super"
    KwTemplate,       // KW_TEMPLATE      "template"
    KwTrue,           // KW_TRUE          "true"
    KwTry,            // KW_TRY           "try"
    KwUnion,          // KW_UNION         "union"
    KwUsing,          // KW_USING         "using"
    KwVar,            // KW_VAR           "var"
    KwWhere,          // KW_WHERE         "where"
    KwWhile,          // KW_WHILE         "while"
    KwYield,          // KW_YIELD         "yield"

    // INK_SYMBOL (53)
    LParen,           // LPAREN             "("
    RParen,           // RPAREN             ")"
    LBracket,         // LBRACKET           "["
    RBracket,         // RBRACKET           "]"
    LBrace,           // LBRACE             "{"
    RBrace,           // RBRACE             "}"
    Comma,            // COMMA              ","
    Semicolon,        // SEMICOLON          ";"
    Colon,            // COLON              ":"
    Hash,             // HASH               "#"
    Dollar,           // DOLLAR             "$"
    At,               // AT                 "@"
    Dot,              // DOT                "."
    DotDot,           // DOT_DOT            ".."
    DotDotEqual,      // DOT_DOT_EQUAL      "..="
    Ellipsis,         // ELLIPSIS           "..."
    Underscore,       // UNDERSCORE         "_"
    Plus,             // PLUS               "+"
    Minus,            // MINUS              "-"
    Star,             // STAR               "*"
    Slash,            // SLASH              "/"
    Percent,          // PERCENT            "%"
    Bang,             // BANG               "!"
    Tilde,            // TILDE              "~"
    Amp,              // AMP                "&"
    Pipe,             // PIPE               "|"
    Caret,            // CARET              "^"
    AmpAmp,           // AMP_AMP            "&&"
    PipePipe,         // PIPE_PIPE          "||"
    ShiftLeft,        // SHIFT_LEFT         "<<"
    ShiftRight,       // SHIFT_RIGHT        ">>"
    Less,             // LESS               "<"
    LessEqual,        // LESS_EQUAL         "<="
    Greater,          // GREATER            ">"
    GreaterEqual,     // GREATER_EQUAL      ">="
    EqualEqual,       // EQUAL_EQUAL        "=="
    BangEqual,        // BANG_EQUAL         "!="
    Assign,           // ASSIGN             "="
    PlusAssign,       // PLUS_ASSIGN        "+="
    MinusAssign,      // MINUS_ASSIGN       "-="
    StarAssign,       // STAR_ASSIGN        "*="
    SlashAssign,      // SLASH_ASSIGN       "/="
    PercentAssign,    // PERCENT_ASSIGN     "%="
    AmpAssign,        // AMP_ASSIGN         "&="
    PipeAssign,       // PIPE_ASSIGN        "|="
    CaretAssign,      // CARET_ASSIGN       "^="
    ShiftLeftAssign,  // SHIFT_LEFT_ASSIGN  "<<="
    ShiftRightAssign, // SHIFT_RIGHT_ASSIGN ">>="
    Question,         // QUESTION           "?"
    NullCoalesce,     // NULL_COALESCE      "??"
    QuestionDot,      // QUESTION_DOT       "?."
    Arrow,            // ARROW              "->"
    FatArrow,         // FAT_ARROW          "=>"

    // INK_DIRECTIVE (4)
    HashIf,           // HASH_IF            "#if"
    HashElif,         // HASH_ELIF          "#elif"
    HashElse,         // HASH_ELSE          "#else"
    HashEndif,        // HASH_ENDIF         "#endif"
};
```
