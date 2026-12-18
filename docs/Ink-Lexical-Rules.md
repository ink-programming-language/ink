# Ink 词法规则（Ink Lexical Rules）

[词法分析](#1-源文本编码与全局校验)（Layer 0）把 UTF-8 源码转换成 Token 流。[预处理](Ink-Preprocessor-Rules.bnf)（Layer 1）裁剪条件分支，[主语言文法](Ink-grammar-Rules.bnf)（Layer 2）解析保留的 Token。[语义规范](semantic/README.md)规定名称绑定、类型与求值。

> **实现差异**　目标词表以[词法 EBNF](#141-词法形式定义ebnf) 为准。当前 [`token.def`](../src/include/ink/frontend/tokenizer/token.def) 与部分扫描器仍包含 `assoc`、`match`、`ref`、`unsafe`、`??`，尚未加入 `default`、`delete`、`elif`、`forward`、`new`、`orelse`、`switch`、`!in` 和 `!is`。

> **诊断实现差异**　当前 [`scanNumber()`](../src/lib/frontend/tokenizer/tokenizer.cpp) 对十六进制数的诊断与[数值错误规则](#53-禁止形态与不回退错误边界)仍有差异。例如 `0x1px` 实际报 `INK-T0009`，`0x1P+2` 和 `0x1.23` 的诊断范围分别止于 `P` 和小数点后的首位数字。

> **Unicode 版本与依赖约定**：当前实现采用 **Unicode 15.1.0**（`ink::frontend::tokenizer::UnicodeVersion = "15.1.0"`）：
> - `XID_Start` / `XID_Continue` 直接复用固定版本 Clang（22.1.8）的 `clang/lib/Lex/UnicodeCharSets.h`（`XID_Continue` 为 `XIDStartRanges` 与 `XIDContinueRanges` 的并集）；
> - 标识符 NFC 规范化使用 `utf8proc 2.9.0` 的 Unicode 15.1 实现；
> - 命名转义 `\N{name}` 复用 LLVM Unicode 正式字符名查询，并配合由 Unicode 15.1.0 [NameAliases.txt](https://www.unicode.org/Public/15.1.0/ucd/NameAliases.txt) 生成的完整别名表。
>
> 后续升级 Unicode 版本时须同步调整依赖与本规范。

---

## 1. 源文本编码与全局校验

`tokenizeSource()` 收到未在当前 `SourceManager` 中注册的 `SourceId` 时，报告内部编译错误 `INK-T0021`。扫描 Token 前，词法分析器校验整个输入缓冲区，包括注释、字符串和字符字面量中的所有字节。

1. 输入长度超过 `core::SourceLocation::MaxByteOffset`（`2^32 - 2`，即 `4,294,967,294` 字节）时，报告内部编译错误 `INK-T0022`。
2. 源码必须使用严格 UTF-8。非法起始字节、截断序列、非法连续字节、过长编码、UTF-16 代理码点（`U+D800` 至 `U+DFFF`）或超过 `U+10FFFF` 的编码均报 `INK-T0001`。
3. 字节偏移 `0` 处出现 UTF-8 BOM（`EF BB BF`，即 `U+FEFF`）报 `INK-T0002`。其他位置的 `U+FEFF` 可出现在字符串、字符字面量或注释内，在这些区域之外报 `INK-T0004`。
4. 源码中直接出现 NUL 字节（`0x00`）报 `INK-T0003`。普通字符串和字符字面量仍可通过[转义](#82-转义形式总表)产生 `U+0000`，如 `\0`、`\x00`、`\u0000`、`\U00000000`、`\N{NUL}`、`\N{NULL}`。

字符串、字符字面量和注释内部按各自的内容与定界规则处理，不额外限制控制字符或 Unicode 非字符（如 `U+0001`、`U+FFFF`、`U+10FFFF`）。其他位置的非法字符按[扫描分派规则](#102-扫描分派顺序与最长匹配规则)处理。

---

## 2. 空白与物理换行

在字符串、字符字面量和注释之外，只把 [`WHITESPACE`](#基础字符空白与注释) 匹配的字符作为空白跳过。它们分隔 Token，不产生换行或缩进 Token，Ink 语法不依赖换行。物理换行由同处的 `NEWLINE` 定义，CRLF 算一次换行。

以下字符在这些区域之外均报 [`INK-T0004`](#102-扫描分派顺序与最长匹配规则)。

- 其他 Unicode 空白，包括垂直制表符（`\v`，`U+000B`）、换页符（`\f`，`U+000C`）、NEXT LINE（`U+0085`）、NBSP（`U+00A0`）、OGHAM SPACE MARK（`U+1680`）、EN QUAD（`U+2000`）、LINE SEPARATOR（`U+2028`）、PARAGRAPH SEPARATOR（`U+2029`）和全角空格（`U+3000`）。
- 反斜杠 `\`，即使紧接物理换行也不能续行。

---

## 3. 注释

[`LINE_COMMENT` 和 `BLOCK_COMMENT`](#基础字符空白与注释) 仅在字符串和字符字面量之外识别。扫描器跳过注释，`TokenKind` 不定义注释类别。

- 行注释不能用反斜杠续行。例如 `// ignored\` 紧接物理换行后再写 `c`，`c` 仍是新行的首个 Token。
- 块注释未闭合（如 `/*`、`/*/`、`/* abc`、`/* /* */ /*`）报 `INK-T0019`，错误范围从未闭合的 `/*` 延伸到文件末尾。`/* outer /* inner */ name */` 在首个 `*/` 处结束，后续产生 `IDENTIFIER("name")`、`STAR`、`SLASH`。
- 注释分隔两侧的 Token。例如 `a/**/b` 产生两个 `IDENTIFIER`，`1/**/2` 产生两个 `INTEGER_LITERAL`，`+/**/+` 产生两个 `PLUS`。另见[指令边界](#9-预处理指令与--符号)和[字面量前缀边界示例](#字面量前缀边界示例)。

---

## 4. 标识符、关键字与预声明名称

### 4.1 标识符（`IDENTIFIER`）与 NFC 规范化

按 [`IDENT_RAW`](#标识符与关键字) 扫描完整的原始码点序列，再做 Unicode NFC 规范化。字符属性采用 Unicode 15.1.0，`XID_Continue` 包含全部 `XID_Start` 和额外的继续字符。标识符或[预处理指令名](#9-预处理指令与--符号)的 NFC 规范化失败时，报告内部编译错误 `INK-T0020`。

- NFC 结果相同的标识符视为同一名称。例如 `e` + `U+0301` 与 `é`（`U+00E9`）均规范化为 `é`，`K`（`U+212A`）与 `K` 均规范化为 `K`。
- 不执行 NFKC 兼容折叠。`ﬀ`（`U+FB00`）、全角 `Ａ`（`U+FF21`）不折叠为 `ff`、`A`。
- 严格区分大小写。例如 `K` ≠ `k`，`Self` ≠ `self`，`Public` ≠ `public`。

### 4.2 下划线与关键字分类

完整扫描并完成 NFC 规范化后，按以下顺序分类：

1. 恰好等于 `"_"` → 归为符号 token **`UNDERSCORE`**（`TokenKind::Underscore`）；`__`、`_1`、`_as` 等长度大于 1 的下划线开头名称归为 `IDENTIFIER`。
2. 匹配 [`keyword`](#标识符与关键字) 中的拼写，归为 `KW_` 后接该拼写的 ASCII 大写形式（如 `from` 对应 `KW_FROM`，`func_ptr` 对应 `KW_FUNC_PTR`）。`func_ptr2` 和 `Func_ptr` 仍为 `IDENTIFIER`。
3. 其余一律归为 **`IDENTIFIER`**。

### 4.3 非关键字的特殊与预声明标识符

以下名称在词法层均按普通 `IDENTIFIER` 识别，**不是**词法关键字：

- **内置类型、构造器、属性与原语名称**：如 `i32`、`string`、`slice`、`Code`、`init`、`cast`、`typeof`、`ptrAddr` 等；完整清单、模块归属与硬保留／软预声明规则统一以 [`basic-prelude-reserved`](semantic/01-basic-concepts.md#basic-prelude-reserved) 为准。
- **上下文类型绑定 `Self`** 见 [`basic-contextual-self`](semantic/01-basic-concepts.md#basic-contextual-self)。
- **协议名**（如 `__construct__`、`__init__`、`__add__`）的保留范围和声明位置见 [`basic-decl-context`](semantic/01-basic-concepts.md#basic-decl-context)。
- **独立拼写的 `endif`**：仅带 `#` 前缀的 `#endif` 为预处理指令 token；裸 `endif` 为普通 `IDENTIFIER`（`elif` 为正式控制流关键字 `KW_ELIF`，与预处理指令 `#elif`（`HASH_ELIF`）相互独立）。
- `assoc`、`match`、`ref`、`unsafe` 在目标词表中均为 `IDENTIFIER`。

---

## 5. 数值字面量（`INTEGER_LITERAL`、`FLOAT_LITERAL`）

### 5.1 合法形态

整数、浮点数和指数的拼写由 [`INTEGER_LITERAL`、`FLOAT_LITERAL` 和 `EXPONENT`](#数值字面量的形式) 定义。阿拉伯-印地数字 `U+0661`、全角数字 `U+FF14` 等非 ASCII 数字均不匹配其中的数字产生式。

- 十进制整数允许前导零，`0009` 仍按十进制解释。其他进制的例子有 `0b101`、`0B0`、`0o765`、`0O0`、`0xabcdef` 和 `0X0123456789ABCDEF`。
- `1e3`、`1.0`、`1.0e3`、`00.09`、`1E+2`、`0.0E-0001` 均为十进制浮点数。字面量前的一元 `+` / `-` 独立分词，指数内部的符号属于浮点数。例如 `-1e-3` 切分为 `MINUS` 和 `FLOAT_LITERAL("1e-3")`。
- 词法分析只验证书写形式并[记录进制](#11-文件结束源码位置与-token-载荷)，不转换为固定位宽的宿主数值，也不检查取值范围。10000 位的十进制或十六进制整数与 `1e99999` 均词法合法。预处理条件表达式的范围规则见 [`ct-preprocess-cond`](semantic/08-comptime-and-metaprog.md#ct-preprocess-cond)，主语言的定型和溢出规则见 [`type-literal-default`](semantic/02-types-and-conversions.md#type-literal-default)。

### 5.2 小数点与范围运算符边界

以下示例展示 [`FLOAT_LITERAL`](#数值字面量的形式) 与[符号最长匹配](#102-扫描分派顺序与最长匹配规则)的边界。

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

以下情形直接报词法错误，不能回退成多个合法 Token。

1. **进制数字越界（`INK-T0006`）**。二进制或八进制前缀后，首位（`0b2`、`0o8`）或已有有效数字后的下一位（`0O778`）是超出该进制的 ASCII 十进制数字。
2. **缺失进制数字（`INK-T0005`）**。进制前缀后缺少有效数字（如 `0b`、`0xG`），且不属于上述越界情形。
3. **十六进制浮点（`INK-T0009`）**。错误范围从 `0x` 或 `0X` 起，覆盖到该非法浮点尾部的最后一个 ASCII 字母、数字或紧邻的 `XID_Continue` 字符。
   - 合法十六进制整数后出现以下三种形态之一时，判定为非法十六进制浮点。
     1. 紧跟 `p` 或 `P`、可选的 `+` 或 `-` 和至少一位 ASCII 十进制数字（如 `0x1P+2`）。若没有合法指数数字（如 `0x1px`），则按下文的非法数值后缀处理。
     2. 紧跟 `.` 与 ASCII 十进制数字（如 `0x1.2`）。
     3. 紧跟 `.`、`[0-9a-fA-F]*`、`p` 或 `P`、显式符号 `+` 或 `-` 与 `[0-9]+`，且末尾不紧邻 `XID_Continue`（如 `0x1.fp+2`）。
   - 其余 `.` 后接标识符的情况按 `INTEGER_LITERAL`、`DOT`、`IDENTIFIER` 和后续 token 切分，包括普通方法 `0xFF.abs()`、名称匹配 `[0-9a-fA-F]*[pP][0-9]+` 的成员 `0x1.fp2` 和成员参与加法的 `0x1.fp+a`。
   - 二进制和八进制也不支持浮点字面量，但 `0b1.0` 这类输入切分为 `INTEGER_LITERAL`、`DOT`、`INTEGER_LITERAL`，由语法层报错。
4. **残缺指数（`INK-T0007`）**。`e`/`E` 及可选的 `+`/`-` 后没有紧跟 ASCII 十进制数字，如 `1e`、`1E+`、`1e+ 2` 或 `1e` 后接非 ASCII 数字 `U+0661`。
5. **非法数值后缀（`INK-T0008`）**。合法数值主体后紧邻任意 `XID_Continue` 字符时，错误范围覆盖数值及整个尾部。禁止下划线分隔符（`1_000`）、类型后缀（`1u32`）及紧邻的 Unicode 字母（`1α`）、组合音标（`U+0301`）或非 ASCII 数字（`U+0661`）。

---

## 6. 字符串字面量（`STRING_LITERAL`）

### 字符串与字符字面量的共用规则

- **前缀**。Token 须以引号或紧邻引号的 [`RAW_PREFIX`](#字符串与字符的形式) 开头。其他字母前缀以及被空白或注释隔开的前缀与普通字面量分开扫描，见[前缀边界示例](#字面量前缀边界示例)。
- **转义**。无前缀的普通字面量处理[转义与续行](#82-转义形式总表)。带前缀的原始字面量中，`\` 始终是普通字符，不转义引号，也不续行。
- **物理换行**。先按[换行归一化规则](#81-通用约束)处理。短字符串和字符字面量中，除合法续行外的物理换行均报 `INK-T0012`。多行字符串允许物理换行。
- **结束位置**。遇到首个未被转义的匹配定界符即结束。原始字符串内容的末尾可以有任意数量的 `\`。
- **内容**。不做 Unicode 规范化。例如 `"e\u0301"` 保留 `U+0065` 和 `U+0301` 两个标量值。

### 字符串模式与定界符

| 定界符 | 无前缀的 `StringMode` | 带原始前缀的 `StringMode` |
| --- | --- | --- |
| 短字符串 `"..."` | `EscapedSingleLine` | `RawSingleLine` |
| 多行字符串 `"""..."""` | `EscapedMultiline` | `RawMultiline` |

起始处三双引号优先于单个双引号。多行字符串内部未构成结束定界符的 `"` 或 `""` 作为内容保留。到文件末尾仍未闭合的字符串报 `INK-T0010`。例如 `"""""` 是未闭合的多行字符串，`""""""` 是空多行字符串。

词法阶段不合并相邻字符串。`"a" "b"`、`"a""b"` 和 `"a"/**/"b"` 均产生两个独立的 `STRING_LITERAL`，`"""x"""name` 产生 `STRING_LITERAL("x")` 与 `IDENTIFIER("name")`。

---

## 7. 字符字面量（`CHAR_LITERAL`）

单引号只开启字符字面量，按[共用规则](#字符串与字符字面量的共用规则)扫描。未闭合报 `INK-T0011`。不支持三单引号形式，`'''` 先扫描到空字符字面量 `''`。

处理物理换行和转义后，内容必须恰好为 **1 个 Unicode 标量值**（`U+0000`–`U+D7FF` 或 `U+E000`–`U+10FFFF`），否则报 `INK-T0013`。计数单位为标量值，不按 UTF-8 字节、UTF-16 码元或用户可见字形簇计数。

| 字符字面量示例 | 结果 |
| :--- | :--- |
| `'a'`、`'中'`、`'😀'`、`'\U0001F600'` | 合法，各自解码为对应的单个 Unicode 标量值。 |
| `r'\'` | 合法，内容为一个反斜杠（`U+005C`），`Raw = true`。 |
| `'\0'`、`'\xFF'`、`'\u0301'`、`'\''` | 合法，分别解码为 `U+0000`、`U+00FF`、`U+0301`、`U+0027`。 |
| `'\<物理换行>a'`、`'\<物理换行>'` | 前者解码为 `'a'`，后者解码后为空，报 `INK-T0013`。 |
| `''`、`r''`、`'''` | 词法错误（`INK-T0013`），解码后包含 0 个标量值。 |
| `r'\n'`、`'\x414'` | 词法错误（`INK-T0013`），解码后包含 2 个标量值。 |
| `'e\u0301'` | 词法错误（`INK-T0013`），内容不执行 NFC 规范化，包含 2 个标量值。 |
| `'🇨🇳'`（`U+1F1E8 U+1F1F3`） | 词法错误（`INK-T0013`），包含 2 个区域指示标量值（不按字形簇计数）。 |
| `'\uD83D\uDE00'` | 词法错误（`INK-T0016`），禁止代理码点转义，不将代理对合并为单个字符。 |

---

## 8. 转义序列与物理换行处理

转义形式参考 [Python 3.14 词法转义规范](https://docs.python.org/3.14/reference/lexical_analysis.html#escape-sequences)。字面量是否处理转义和允许换行见[共用规则](#字符串与字符字面量的共用规则)。

### 8.1 通用约束

1. **先归一化物理换行**。字符串和字符字面量中直接出现的[物理换行](#基础字符空白与注释)先统一为 LF（`U+000A`），再按字面量模式处理。原始多行字符串也适用。转义产生的字符不参与归一化。例如普通多行字符串中的物理 CRLF 后接转义 `\r`，结果为 `U+000A`、`U+000D`。
2. **匹配转义**。拼写和位数由 [`ESCAPE_SEQ`](#转义序列的形式) 定义，八进制和十六进制转义分别使用 [`OCT_DIGIT` 和 `HEX_DIGIT`](#数值字面量的形式)。引导字母严格区分大小写，十六进制数字不区分大小写。除[命名转义](#83-命名-unicode-转义-nname-细则)的专门诊断外，未知或不完整的转义直接报 `INK-T0014`，例如 `\X41`、`\A`、`\8`、`\9`、`\x４1`（含全角数字）、`\u{41}`。反斜杠与物理换行间插入空格（`"a\ <物理换行>"`）也按未知转义处理。
3. **检查取值**。八进制转义值超过 `0o377`（`0xFF`）报 `INK-T0015`。任何转义产生代理码点（`U+D800`–`U+DFFF`）或大于 `U+10FFFF` 的码点均报 `INK-T0016`，包括命名转义的防御性检查。
4. **数字转义的长度**。在产生式允许的范围内尽量多读数字，多余字符作为后续普通内容。例如 `"\1234"` 解码为 `"S4"`，`"\78"` 解码为 `U+0007` 与 `'8'`，`"\x414"`、`"\u00414"` 和 `"\U000000414"` 均解码为 `"A4"`。
5. **不递归解析**。解码结果不再作为源码处理。`"\x5Cn"` 产生反斜杠和字母 `n`，`"\x22"` 产生 `"` 且不结束字符串，`"\x2F\x2A"` 产生 `"/*"` 且不开启注释。

### 8.2 转义形式总表

| 转义形式 | 解码结果 |
| --- | --- |
| `\\` | 反斜杠，`U+005C` |
| `\'` | 单引号，`U+0027` |
| `\"` | 双引号，`U+0022` |
| `\a` | 响铃（BEL），`U+0007` |
| `\b` | 退格（BS），`U+0008` |
| `\f` | 换页（FF），`U+000C` |
| `\n` | 换行（LF），`U+000A` |
| `\r` | 回车（CR），`U+000D` |
| `\t` | 水平制表（TAB），`U+0009` |
| `\v` | 垂直制表（VT），`U+000B` |
| `OCTAL_ESCAPE` | 八进制数值对应的 Unicode 标量值。例如 `\0`、`\00`、`\000` 均产生 `U+0000`。 |
| `HEX_ESCAPE` | 十六进制数值对应的 `U+0000`–`U+00FF`。例如 `\xFF` 表示 `U+00FF`，在字符串中以 UTF-8 字节 `C3 BF` 保存。 |
| `UNICODE4_ESCAPE`、`UNICODE8_ESCAPE` | 十六进制数值对应的 Unicode 标量值。 |
| `NAMED_ESCAPE` | 按[名称匹配规则](#83-命名-unicode-转义-nname-细则)查得的单个 Unicode 标量值。 |
| `LINE_CONT` | 续行。删除反斜杠与紧随的物理换行，不产出字符。下一行的前导缩进仍作为字面量内容保留。 |

### 8.3 命名 Unicode 转义 `\N{name}` 细则

- **语法错误**。`\N` 后缺少紧邻的 `{`（`\NA`）、名称为空（`\N{}`），或在闭合的 `}` 前遇到 `"`、`'`、物理换行或文件末尾（如 `\N{NUL`），均报 `INK-T0017`。
- **名称匹配**。含非 ASCII 字符或未匹配下列命名源的名称报 `INK-T0018`。ASCII 字母不区分大小写（如 `sNoWmAn` 匹配 `U+2603`）。空格与连字符必须精确匹配，禁止多余前导、尾随、连续空格，也禁止将空格与连字符互换。
  1. Unicode 15.1.0 [NameAliases.txt](https://www.unicode.org/Public/15.1.0/ucd/NameAliases.txt) 的全部 5 类别名（`correction`、`control`、`alternate`、`figment`、`abbreviation`），例如 `NUL`、`NULL`、`LF`、`LINE FEED`、`BYTE ORDER MARK`、`BEL`（`U+0007`）。
  2. Unicode 15.1.0 正式字符名（如 `BELL` 对应 `U+1F514`）及算法命名。算法命名包括 Hangul 音节名（如 `HANGUL SYLLABLE GA`）和以 `CJK UNIFIED IDEOGRAPH-`、`CJK COMPATIBILITY IDEOGRAPH-`、`TANGUT IDEOGRAPH-`、`KHITAN SMALL SCRIPT CHARACTER-`、`NUSHU CHARACTER-` 开头的名称。后 5 类名称转换为 ASCII 大写后，十六进制后缀须符合规范码点拼写，不得有多余前导零。例如 `CJK UNIFIED IDEOGRAPH-4E00` 与 `CJK UNIFIED IDEOGRAPH-4e00` 均合法，`CJK UNIFIED IDEOGRAPH-04E00` 报 `INK-T0018`。
- 不支持多码点命名序列，例如 `KEYCAP DIGIT ONE` 报 `INK-T0018`。

---

## 9. 预处理指令与 `#` 符号

[`directive`](#预处理指令的拼写) 的四种指令属于独立的 `INK_DIRECTIVE` 类别，与关键字和符号互斥。

- `#` 后紧跟 [`IDENT_RAW`](#标识符与关键字) 时，读完整个序列，对 `#<word>` 做 [NFC 规范化](#41-标识符identifier与-nfc-规范化)。精确匹配 `directive` 时发射对应指令 Token，否则对整个片段报 `INK-T0024`，不拆成 `#` 和标识符或已知指令和尾缀。例如 `#IF`（大小写不同）、`#_`（下划线起始）、`#if2`（数字后缀）和 `#if` 后紧跟 `U+0301`（组合音标）均报此错。
- 其他情况下（包括文件末尾），`#` 产生 `HASH`，后续字符继续分词。`# if` 和 `#/**/if` 均产生 `HASH` 与 `KW_IF`。若 `U+0301` 直接跟在 `#` 后，先发射 `HASH`，再对音标报 `INK-T0004`。

[主文法](Ink-grammar-Rules.bnf)中的 `Attribute`（`#[attr]`）、`DynamicIdent`（`$#(name)`）和 `QuoteToken`（`$$#(name)`）都使用 `HASH`。

所有分支都要完成分词。条件裁剪的检查范围见 [`ct-preprocess-cond`](semantic/08-comptime-and-metaprog.md#ct-preprocess-cond)。

---

## 10. 标点、运算符与最长匹配规则

### 10.1 符号边界

固定拼写与名称见 [`symbol`](#标点与运算符的拼写)。`_` 与 `#` 的优先级见[扫描分派顺序](#102-扫描分派顺序与最长匹配规则)。

`++`、`--`、`::`、`??` 各产生两个 Token。例如 `??T` 的开头是两个 `QUESTION`，空合并写作 `orelse`。

### 10.2 扫描分派顺序与最长匹配规则

词法分析器在每个 Token 起点按以下顺序分派，在各规则内应用最长匹配（Maximal Munch）。

1. 跳过[空白与物理换行](#2-空白与物理换行)。
2. 跳过[注释](#3-注释)。
3. 按[字面量前缀规则](#字符串与字符字面量的共用规则)识别[字符串](#字符串模式与定界符)或[字符](#7-字符字面量char_literal)。
4. 以 [`DEC_DIGIT`](#数值字面量的形式) 开头时进入[数值扫描](#51-合法形态)。
5. 匹配 [`IDENT_RAW`](#标识符与关键字) 时，[规范化](#41-标识符identifier与-nfc-规范化)后[分类](#42-下划线与关键字分类)。
6. 遇到 `#` 时，判定[指令或 `HASH`](#9-预处理指令与--符号)。
7. 匹配 [`symbol`](#标点与运算符的拼写) 的最长有效前缀。仅当后一个字符不属于 `XID_Continue` 或已到文件末尾时，`!in` 和 `!is` 才能作为整体。例如 `!isEmpty`、`!in_set` 及 `!in` 后紧接组合音标 `U+0301` 均切成 `BANG` 与标识符。
8. 均不匹配时，对当前整个 Unicode 标量值的 UTF-8 字节范围报 `INK-T0004`。

[三双引号的优先级](#字符串模式与定界符)、[非法数值](#53-禁止形态与不回退错误边界)和[未知指令](#9-预处理指令与--符号)的错误处理优先于通用最长匹配。未闭合的字符串、字符字面量或块注释不得回退成其他 Token。

#### 字面量前缀边界示例

| 输入示例 | 分词结果 |
| :--- | :--- |
| `r"abc"`、`R'c'` | 原始 `STRING_LITERAL`、原始 `CHAR_LITERAL` |
| `r "abc"`、`R 'c'` | `IDENTIFIER` + 普通字面量 |
| `xr"abc"`、`f'c'` | `IDENTIFIER`（`xr` 或 `f`）+ 普通字面量。前缀本身不构成词法错误，合法性由语法分析判定 |
| `r/**/"abc"` | `IDENTIFIER("r")` + 普通 `STRING_LITERAL("abc")`（注释作为分隔符跳过） |

#### 重叠运算符最长匹配示例

| 输入示例 | 分词结果 |
| :--- | :--- |
| `<<=` / `<<` / `<` | `SHIFT_LEFT_ASSIGN` / `SHIFT_LEFT` / `LESS` |
| `>>>=` | `SHIFT_RIGHT`（`>>`）、`GREATER_EQUAL`（`>=`） |
| `....` / `.....` / `..=.` | `ELLIPSIS` + `DOT` / `ELLIPSIS` + `DOT_DOT` / `DOT_DOT_EQUAL` + `DOT` |
| `====` / `&&&` / `\|\|\|` | `EQUAL_EQUAL` + `EQUAL_EQUAL` / `AMP_AMP` + `AMP` / `PIPE_PIPE` + `PIPE` |
| `??` / `?.` / `?` | `QUESTION` + `QUESTION` / `QUESTION_DOT` / `QUESTION` |
| `!in` / `!is` / `!index` / `! in` | `BANG_IN` / `BANG_IS` / `BANG` + `IDENTIFIER("index")` / `BANG` + `KW_IN` |
| `=>` / `->` | `FAT_ARROW` / `ARROW` |

---

## 11. 文件结束、源码位置与 Token 载荷

- **文件结束（`END_OF_FILE`）**：正常扫描完成至文件末尾时，在输出 token 流末尾追加恰好一个 `END_OF_FILE`，其 `SourceRange` 为 `[Source.size(), Source.size())`（零长度有效区间）。空文件及仅含空白或注释的文件同样产生单个 `END_OF_FILE`；文件末尾不要求存在换行。
- **失败时的流状态**：词法分析遇到首个错误即停止扫描，`TokenizedBuffer::succeeded()` 返回 `false`，`tokens()` 仅保留出错前已完整产出的 token 前缀，**不追加** `END_OF_FILE` 或合成错误 token。
- **源码位置（`SourceRange`）**：
  - 每个 token 的源码范围使用原始 UTF-8 缓冲区中从 `0` 开始的字节偏移，以左闭右开区间 `[Begin, End)` 表示，原始字节长度为 `End - Begin`；
  - 字符串和字符字面量的 `SourceRange` 包含可选前缀、起始定界符、内容与结束定界符。
  - 标识符 NFC 规范化、字面量物理换行归一化与转义解码只影响载荷，不改变原始源码字节与 `SourceRange`。
  - 行号从 1 开始。`SourceBuffer::lineStarts()` 按原始文本的[物理换行](#2-空白与物理换行)计算行号。
- **Token 载荷（`TokenPayload`）**。防御性检查发现数值 Token 携带非法元数据时，报告内部编译错误 `INK-T0023`。

| Token 类别 | 载荷类型 | 说明 |
| :--- | :--- | :--- |
| `IDENTIFIER` | `IdentifierInfo` | `Name`：NFC 规范化后的 UTF-8 名称 |
| `INTEGER_LITERAL`、`FLOAT_LITERAL` | `NumericInfo` | `Base`：`Binary` / `Octal` / `Decimal` / `Hexadecimal`（浮点恒为 `Decimal`） |
| `STRING_LITERAL` | `StringInfo` | [`Mode`](#字符串模式与定界符) 与 `Decoded`（以 UTF-8 保存解码后的标量值序列，可含转义产生的 NUL） |
| `CHAR_LITERAL` | `CharInfo` | `Value`（`char32_t` Unicode 标量值）与 `Raw`（是否带原始前缀） |
| 关键字、符号、预处理指令、`END_OF_FILE` | `std::monostate` | 无额外载荷；固定拼写可通过 `tokenSpelling()` 查询 |

---

## 12. 与预处理器及主文法的词法接口契约

分词不依赖语法上下文。预处理器和主文法按以下规则使用 Token。

1. 后续各层不拆分 Token。预处理保留原始 `SourceRange`，具体的输入集合 `RAW_TOKEN` 与 `QUOTE_RAW_TOKEN` 分别由两份文法定义，不分配 `TokenKind`。
2. 主语言解析器用 `Prev.Span.getEnd() == Curr.Span.getBegin()` 检查以下相邻约束。空白、注释或已裁剪的源码都不能出现在要求相邻的 Token 之间。
   - `RelativePrefix` 内连续的点号 Token（`.`、`..`、`...`）须相邻。
   - `$(`、`$#(`、`${` 的各 Token 须相邻。`QuoteToken` 内多阶段形式（如 `$$(`、`$$#(`）的全部前缀 Token 也须相邻。`Attribute` 的 `#` 与 `[` 无此要求。

---

## 13. 词法诊断代码清单

下表按 [`diagnostic_user.def`](../src/include/ink/core/diagnostic/diagnostic_user.def) 和 [`diagnostic_ice.def`](../src/include/ink/core/diagnostic/diagnostic_ice.def) 中的注册项索引正文。触发条件及错误优先级见所链接的规则。

### 13.1 用户源码词法错误（User Error）

| 诊断码 | 枚举名 | 规则 |
| :--- | :--- | :--- |
| `INK-T0001` | `InvalidUtf8` | [UTF-8](#1-源文本编码与全局校验) |
| `INK-T0002` | `UnexpectedBom` | [BOM](#1-源文本编码与全局校验) |
| `INK-T0003` | `NullInSource` | [NUL](#1-源文本编码与全局校验) |
| `INK-T0004` | `InvalidCharacter` | [扫描分派](#102-扫描分派顺序与最长匹配规则) |
| `INK-T0005` | `MissingBaseDigits` | [缺失进制数字](#53-禁止形态与不回退错误边界) |
| `INK-T0006` | `DigitOutOfRange` | [进制数字越界](#53-禁止形态与不回退错误边界) |
| `INK-T0007` | `MissingExponentDigits` | [残缺指数](#53-禁止形态与不回退错误边界) |
| `INK-T0008` | `InvalidNumericSuffix` | [数值后缀](#53-禁止形态与不回退错误边界) |
| `INK-T0009` | `HexadecimalFloat` | [十六进制浮点](#53-禁止形态与不回退错误边界) |
| `INK-T0010` | `UnterminatedString` | [字符串定界符](#字符串模式与定界符) |
| `INK-T0011` | `UnterminatedCharacter` | [字符定界符](#7-字符字面量char_literal) |
| `INK-T0012` | `NewlineInLiteral` | [字面量换行](#字符串与字符字面量的共用规则) |
| `INK-T0013` | `InvalidCharacterLength` | [字符长度](#7-字符字面量char_literal) |
| `INK-T0014` | `InvalidEscape` | [转义匹配](#81-通用约束) |
| `INK-T0015` | `OctalEscapeOutOfRange` | [八进制转义](#81-通用约束) |
| `INK-T0016` | `InvalidUnicodeScalar` | [转义标量值](#81-通用约束) |
| `INK-T0017` | `InvalidNamedEscape` | [命名转义语法](#83-命名-unicode-转义-nname-细则) |
| `INK-T0018` | `UnknownUnicodeName` | [名称匹配](#83-命名-unicode-转义-nname-细则) |
| `INK-T0019` | `UnterminatedBlockComment` | [块注释](#3-注释) |
| `INK-T0024` | `UnknownDirective` | [指令识别](#9-预处理指令与--符号) |

### 13.2 内部编译错误（Internal Compiler Error）

| 诊断码 | 枚举名 | 规则 |
| :--- | :--- | :--- |
| `INK-T0020` | `NormalizationFailed` | [NFC 规范化](#41-标识符identifier与-nfc-规范化) |
| `INK-T0021` | `TokenizerSourceNotFound` | [源码注册](#1-源文本编码与全局校验) |
| `INK-T0022` | `SourceTooLarge` | [源码大小](#1-源文本编码与全局校验) |
| `INK-T0023` | `TokenizerInvalidNumericToken` | [数值载荷](#11-文件结束源码位置与-token-载荷) |

---

## 14. 形式词法 EBNF 与 Token 名称

### 14.1 词法形式定义（EBNF）

下列产生式定义通过[全局校验](#1-源文本编码与全局校验)后的合法拼写，分词边界和优先级见[扫描分派顺序](#102-扫描分派顺序与最长匹配规则)。`#xNN` 表示单个 Unicode 标量值，`"..."` 表示源码中的字面字符序列，不解释转义。

#### 基础字符、空白与注释

```ebnf
BSLASH         ::= #x5C ; (* \ *)
DQUOTE         ::= #x22 ; (* " *)
SQUOTE         ::= #x27 ; (* ' *)
NEWLINE        ::= #x0D #x0A | #x0A | #x0D ; (* CRLF、LF、CR *)
WHITESPACE     ::= #x20 | #x09 | NEWLINE ; (* ASCII 空格、水平制表符、物理换行 *)

LINE_COMMENT   ::= "//" ( UNICODE_SCALAR - (#x0D | #x0A) )* ;
BLOCK_COMMENT  ::= "/*" ( non-nesting characters up to first "*/" ) "*/" ;
```

#### 数值字面量的形式

数值后缀等非法形态见[数值错误规则](#53-禁止形态与不回退错误边界)。

```ebnf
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
```

#### 转义序列的形式

数值范围与失败诊断见[转义约束](#81-通用约束)，`UNICODE_15_1_NAME_OR_ALIAS` 的匹配见[命名转义](#83-命名-unicode-转义-nname-细则)。

```ebnf
SIMPLE_ESCAPE   ::= BSLASH ( BSLASH | SQUOTE | DQUOTE | "a" | "b" | "f" | "n" | "r" | "t" | "v" ) ;
OCTAL_ESCAPE    ::= BSLASH OCT_DIGIT ( OCT_DIGIT OCT_DIGIT? )? ;
HEX_ESCAPE      ::= BSLASH "x" HEX_DIGIT HEX_DIGIT ;
UNICODE4_ESCAPE ::= BSLASH "u" HEX_DIGIT HEX_DIGIT HEX_DIGIT HEX_DIGIT ;
UNICODE8_ESCAPE ::= BSLASH "U" HEX_DIGIT HEX_DIGIT HEX_DIGIT HEX_DIGIT
                               HEX_DIGIT HEX_DIGIT HEX_DIGIT HEX_DIGIT ;
NAMED_ESCAPE    ::= BSLASH "N{" UNICODE_15_1_NAME_OR_ALIAS "}" ;
LINE_CONT       ::= BSLASH NEWLINE ;

ESCAPE_SEQ      ::= SIMPLE_ESCAPE
                  | OCTAL_ESCAPE
                  | HEX_ESCAPE
                  | UNICODE4_ESCAPE
                  | UNICODE8_ESCAPE
                  | NAMED_ESCAPE
                  | LINE_CONT ;
```

#### 字符串与字符的形式

各 `*_ITEM` 的扫描边界由[共用规则](#字符串与字符字面量的共用规则)和[字符串定界符](#字符串模式与定界符)决定。`CHAR_ITEM` 的个数不能代替[解码后的字符长度检查](#7-字符字面量char_literal)。

```ebnf
RAW_PREFIX         ::= "r" | "R" ;

SHORT_STR_ITEM     ::= ESCAPE_SEQ | ( UNICODE_SCALAR - (DQUOTE | BSLASH | #x0D | #x0A) ) ;
RAW_SHORT_STR_ITEM ::= UNICODE_SCALAR - (DQUOTE | #x0D | #x0A) ;
MULTI_STR_ITEM     ::= ESCAPE_SEQ | NEWLINE | ( UNICODE_SCALAR - (BSLASH | #x0D | #x0A) ) ;
RAW_MULTI_STR_ITEM ::= NEWLINE | ( UNICODE_SCALAR - (#x0D | #x0A) ) ;

TRIPLE_DQUOTE      ::= DQUOTE DQUOTE DQUOTE ;
STRING_LITERAL     ::= TRIPLE_DQUOTE MULTI_STR_ITEM* TRIPLE_DQUOTE
                     | RAW_PREFIX TRIPLE_DQUOTE RAW_MULTI_STR_ITEM* TRIPLE_DQUOTE
                     | DQUOTE SHORT_STR_ITEM* DQUOTE
                     | RAW_PREFIX DQUOTE RAW_SHORT_STR_ITEM* DQUOTE ;

CHAR_ITEM          ::= ESCAPE_SEQ | ( UNICODE_SCALAR - (SQUOTE | BSLASH | #x0D | #x0A) ) ;
RAW_CHAR_ITEM      ::= UNICODE_SCALAR - (SQUOTE | #x0D | #x0A) ;

CHAR_LITERAL       ::= SQUOTE CHAR_ITEM+ SQUOTE
                     | RAW_PREFIX SQUOTE RAW_CHAR_ITEM SQUOTE ;
```

#### 标识符与关键字

`XID_START` 和 `XID_CONTINUE` 采用[标识符规则](#41-标识符identifier与-nfc-规范化)指定的字符属性。关键字的 Token 名按[分类规则](#42-下划线与关键字分类)推导。

```ebnf
IDENT_RAW       ::= ( XID_START | "_" ) XID_CONTINUE* ;
IDENTIFIER      ::= NFC(IDENT_RAW) - ( "_" | keyword ) ;

keyword ::= "as" | "from" | "import" | "attribute" | "class" | "comptime" | "const"
          | "decorator" | "enum" | "extend" | "forward" | "func" | "func_ptr" | "interface" | "lambda"
          | "private" | "public" | "quote" | "static" | "struct" | "template" | "union"
          | "using" | "var" | "where" | "break" | "case" | "continue" | "default"
          | "defer" | "do" | "elif" | "else" | "for" | "if" | "in"
          | "is" | "orelse" | "return" | "switch" | "try" | "while" | "yield"
          | "delete" | "false" | "new" | "null" | "self" | "super" | "true" ;
```

#### 标点与运算符的拼写

`!in` 和 `!is` 的右边界见[扫描分派规则](#102-扫描分派顺序与最长匹配规则)。

```ebnf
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
BANG_IN           ::= "!in" ;
BANG_IS           ::= "!is" ;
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
QUESTION_DOT      ::= "?." ;
ARROW             ::= "->" ;
FAT_ARROW         ::= "=>" ;

symbol ::= LPAREN | RPAREN | LBRACKET | RBRACKET | LBRACE | RBRACE
         | COMMA | SEMICOLON | COLON | HASH | DOLLAR | AT
         | DOT | DOT_DOT | DOT_DOT_EQUAL | ELLIPSIS | UNDERSCORE | PLUS
         | MINUS | STAR | SLASH | PERCENT | BANG | TILDE
         | AMP | PIPE | CARET | AMP_AMP | PIPE_PIPE | SHIFT_LEFT
         | SHIFT_RIGHT | LESS | LESS_EQUAL | GREATER | GREATER_EQUAL | EQUAL_EQUAL
         | BANG_EQUAL | BANG_IN | BANG_IS | ASSIGN | PLUS_ASSIGN | MINUS_ASSIGN
         | STAR_ASSIGN | SLASH_ASSIGN | PERCENT_ASSIGN | AMP_ASSIGN | PIPE_ASSIGN | CARET_ASSIGN
         | SHIFT_LEFT_ASSIGN | SHIFT_RIGHT_ASSIGN | QUESTION | QUESTION_DOT | ARROW | FAT_ARROW ;
```

#### 预处理指令的拼写

```ebnf
HASH_IF    ::= "#if" ;
HASH_ELIF  ::= "#elif" ;
HASH_ELSE  ::= "#else" ;
HASH_ENDIF ::= "#endif" ;

directive ::= HASH_IF | HASH_ELIF | HASH_ELSE | HASH_ENDIF ;
```

#### Token 集合

```ebnf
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

### 14.2 文法名与 C++ `TokenKind`

实现中的 C++ 枚举与拼写映射见 [`token.def`](../src/include/ink/frontend/tokenizer/token.def) 和 [`token.h`](../src/include/ink/frontend/tokenizer/token.h)。例如 `INTEGER_LITERAL` 对应 `IntegerLiteral`。下表列举易混淆的目标名称。

| 源码拼写 | 文法名 | C++ 枚举名 |
| :--- | :--- | :--- |
| `if` | `KW_IF` | `KwIf` |
| `#if` | `HASH_IF` | `HashIf` |
| `(`、`)` | `LPAREN`、`RPAREN` | `LParen`、`RParen` |
| `[`、`]` | `LBRACKET`、`RBRACKET` | `LBracket`、`RBracket` |
| `{`、`}` | `LBRACE`、`RBRACE` | `LBrace`、`RBrace` |
| `..`、`..=`、`...` | `DOT_DOT`、`DOT_DOT_EQUAL`、`ELLIPSIS` | `DotDot`、`DotDotEqual`、`Ellipsis` |
| `?.` | `QUESTION_DOT` | `QuestionDot` |
| `!in`、`!is` | `BANG_IN`、`BANG_IS` | `BangIn`、`BangIs` |
