# Ink 词法规则（Ink Lexical Rules）

[词法分析](#1-源文本编码与全局校验)（Layer 0）将源码划分为 [Token](#token-集合)。[预处理文法](Ink-Preprocessor-Rules.bnf)（Layer 1）和[主语言文法](Ink-grammar-Rules.bnf)（Layer 2）使用这些 Token。各阶段检查哪些分支，见 [`ct-preprocess-cond`](semantic/08-comptime-and-metaprog.md#ct-preprocess-cond)。

---

## 1. 源文本编码与全局校验

源码使用严格的 UTF-8 编码。字符属性、规范化和[命名转义](#83-命名-unicode-转义-nname-细则)采用 Unicode 15.1.0。分词前从字节偏移 `0` 起按码点从左到右单遍校验整个文件，包括注释、字符串和字符字面量中的所有字节，遇到首个错误即[停止分词](#11-文件结束与源码位置)。每个偏移按下列顺序检查：

1. 非法起始字节、截断序列、非法连续字节、过长编码、UTF-16 代理码点（`U+D800` 至 `U+DFFF`）或超过 `U+10FFFF` 的编码均报 UTF-8 编码错误。错误范围从该起始字节起，包含其后属于预期序列长度内的连续 UTF-8 续字节（`0x80`–`0xBF`）；孤立续字节或 `0xF8`–`0xFF` 的错误范围为单字节。
2. 字节偏移 `0` 处解码为 UTF-8 BOM（`EF BB BF`，即 `U+FEFF`）时报文件头 BOM 错误，错误范围为 `[0, 3)`。其他位置的 `U+FEFF` 可出现在字符串、字符字面量或注释内，在这些区域之外按[非法字符](#102-匹配优先级与最长匹配)处理。
3. 源码中直接出现 NUL 字节（`0x00`）报词法错误，错误范围为该单字节。普通字符串和字符字面量仍可通过[转义](#82-转义形式总表)产生 `U+0000`，如 `\0`、`\x00`、`\u0000`、`\U00000000`、`\N{NUL}`、`\N{NULL}`。

字符串、字符字面量和注释内部按各自的内容与定界规则处理，不额外限制控制字符或 Unicode 非字符（如 `U+0001`、`U+FFFF`、`U+10FFFF`）。

---

## 2. 空白与物理换行

在字符串、字符字面量和注释之外，只把 [`WHITESPACE`](#基础字符空白与注释) 匹配的字符作为空白跳过。它们分隔 Token，不产生换行或缩进 Token，Ink 语法不依赖换行。物理换行由同处的 `NEWLINE` 定义，CRLF 算一次换行。

以下字符在这些区域之外均按[非法字符](#102-匹配优先级与最长匹配)处理。

- 其他 Unicode 空白，包括垂直制表符（`\v`，`U+000B`）、换页符（`\f`，`U+000C`）、NEXT LINE（`U+0085`）、NBSP（`U+00A0`）、OGHAM SPACE MARK（`U+1680`）、EN QUAD（`U+2000`）、LINE SEPARATOR（`U+2028`）、PARAGRAPH SEPARATOR（`U+2029`）和全角空格（`U+3000`）。
- 反斜杠 `\`，即使紧接物理换行也不能续行。

---

## 3. 注释

[`LINE_COMMENT` 和 `BLOCK_COMMENT`](#基础字符空白与注释) 仅在字符串和字符字面量之外识别。注释不产生 Token。

- 行注释不能用反斜杠续行。例如 `// ignored\` 紧接物理换行后再写 `c`，`c` 仍是新行的首个 Token。
- 块注释未闭合（如 `/*`、`/*/`、`/* abc`、`/* /* */ /*`）报词法错误，错误范围从未闭合的 `/*` 延伸到文件末尾。`/* outer /* inner */ name */` 在首个 `*/` 处结束，后续产生 `IDENTIFIER("name")`、`STAR`、`SLASH`。
- 注释分隔两侧的 Token。例如 `a/**/b` 产生两个 `IDENTIFIER`，`1/**/2` 产生两个 `INTEGER_LITERAL`，`+/**/+` 产生两个 `PLUS`。另见[指令边界](#9-预处理指令与--符号)和[字面量前缀边界示例](#字面量前缀边界示例)。

### 3.1 文档注释

以 `///` 开头且第 4 个字符不是 `/`（即排除 `////` 及以上分隔线注释）的 `LINE_COMMENT` 是文档注释；`BLOCK_COMMENT`（含 `/** ... */`）均不属于文档注释。每行取 `///` 前缀后的原文作为附属文本。连续物理行上的文档注释按行合并，后续各行的注释前只允许缩进。单独一行 `///` 可在正文内留空行。

文档注释组附着于紧随的声明，允许中间出现该声明的前导装饰器或属性。空白行、普通注释、预处理指令或其他无关内容中断附着。按[原始源码位置](#11-文件结束与源码位置)判定，条件裁剪不会将注释移给其他声明。没有对应声明的注释组不产生正文。

例如，`/// 读取生命值` 下一行是 `#[inline]`，再下一行是 `public func hp() -> i32 { return 100; }`，正文属于 `hp`。在属性和函数之间插入空白行后，`hp` 不再有这段正文。

---

## 4. 标识符、关键字与预声明名称

### 4.1 标识符（`IDENTIFIER`）与 NFC 规范化

按 [`IDENT_RAW`](#标识符与关键字) 匹配完整的原始码点序列，再做 [Unicode](#1-源文本编码与全局校验) NFC 规范化。`XID_Continue` 包含全部 `XID_Start` 和额外的继续字符。

- NFC 结果相同的标识符视为同一名称。例如 `e` + `U+0301` 与 `é`（`U+00E9`）均规范化为 `é`，`K`（`U+212A`）与 `K` 均规范化为 `K`。
- 不执行 NFKC 兼容折叠。`ﬀ`（`U+FB00`）、全角 `Ａ`（`U+FF21`）不折叠为 `ff`、`A`。
- 严格区分大小写。例如 `K` ≠ `k`，`Self` ≠ `self`，`Public` ≠ `public`。

### 4.2 下划线与关键字分类

对 [NFC 规范化](#41-标识符identifier与-nfc-规范化)的结果按下列顺序分类。

1. 单独的 `_` 归为符号 `UNDERSCORE`。`__`、`_1`、`_as` 等长度大于 1 的下划线开头名称归为 `IDENTIFIER`。
2. 匹配 [`keyword`](#标识符与关键字) 中的拼写，归为 `KW_` 后接该拼写的 ASCII 大写形式（如 `from` 对应 `KW_FROM`，`func_ptr` 对应 `KW_FUNC_PTR`）。`func_ptr2` 和 `Func_ptr` 仍为 `IDENTIFIER`。
3. 其余一律归为 **`IDENTIFIER`**。

### 4.3 非关键字的特殊与预声明标识符

下列名称均按 `IDENTIFIER` 识别。

- [内置类型、构造器、属性与原语名称](semantic/01-basic-concepts.md#basic-prelude-reserved)，如 `i32`、`string`、`slice`、`Code`、`init` 和 `cast`。
- [上下文类型名 `Self`](semantic/01-basic-concepts.md#basic-contextual-self) 和[协议名](semantic/01-basic-concepts.md#basic-decl-context)，如 `__construct__` 和 `__add__`。
- `endif`。带 `#` 前缀的 `#endif` 是[预处理指令](#9-预处理指令与--符号)。`elif` 为关键字 `KW_ELIF`，`#elif` 为指令 `HASH_ELIF`。
- `assoc`、`match`、`ref`、`unsafe`。

---

## 5. 数值字面量（`INTEGER_LITERAL`、`FLOAT_LITERAL`）

### 5.1 合法形态

整数、浮点数和指数的拼写由 [`INTEGER_LITERAL`、`FLOAT_LITERAL` 和 `EXPONENT`](#数值字面量的形式) 定义。阿拉伯-印地数字 `U+0661`、全角数字 `U+FF14` 等非 ASCII 数字均不匹配其中的数字产生式。

- 十进制整数允许前导零，`0009` 仍按十进制解释。其他进制的例子有 `0b101`、`0B0`、`0o765`、`0O0`、`0xabcdef` 和 `0X0123456789ABCDEF`。
- `1e3`、`1.0`、`1.0e3`、`00.09`、`1E+2`、`0.0E-0001` 均为十进制浮点数。字面量前的一元 `+` / `-` 独立分词，指数内部的符号属于浮点数。例如 `-1e-3` 切分为 `MINUS` 和 `FLOAT_LITERAL("1e-3")`。
- 词法分析只检查拼写并确定进制，不限制数值范围。10000 位的十进制或十六进制整数与 `1e99999` 均词法合法。预处理条件表达式的范围规则见 [`ct-preprocess-cond`](semantic/08-comptime-and-metaprog.md#ct-preprocess-cond)，主语言的定型和溢出规则见 [`type-literal-default`](semantic/02-types-and-conversions.md#type-literal-default)。

### 5.2 小数点与范围运算符边界

以下示例展示 [`FLOAT_LITERAL`](#数值字面量的形式) 与[符号最长匹配](#102-匹配优先级与最长匹配)的边界。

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

按下列顺序判定数值错误；命中即报词法错误，不能回退成多个合法 Token。

1. **进制数字越界**。仅适用于二进制和八进制前缀。前缀后首位（`0b2`、`0o8`）或已有有效数字后的下一位（`0O778`）是超出该进制的 ASCII 十进制数字时报错；错误范围从进制前缀起，覆盖到紧邻的连续 `XID_Continue` 尾部末尾（如 `0b12a` 覆盖 `0b12a`）。
2. **缺失进制数字**。不满足第 1 项且进制前缀后缺少有效数字（如 `0b`、`0xG`、`0x.2`）时报错；错误范围从进制前缀起，覆盖到紧邻的连续 `XID_Continue` 尾部末尾（如 `0b` 覆盖 `0b`，`0xG12` 覆盖 `0xG12`）。
3. **十六进制浮点**。在合法十六进制整数后紧跟下列两种形态之一时，报十六进制浮点错误。错误范围从 `0x` 或 `0X` 起，覆盖所匹配的十六进制浮点形态及紧邻其后的连续 `XID_Continue` 字符。
   1. 紧跟 `p` 或 `P`、可选的 `+` 或 `-` 和至少一位 ASCII 十进制数字（如 `0x1P+2`、`0x1P+2f`）。若没有合法指数数字（如 `0x1px`、`0x1p+`），则不命中本项，按第 5 项非法数值后缀处理（例如 `0x1p+` 对 `0x1p` 报错）。
   2. 紧跟 `.` 与至少一位 ASCII 十进制数字，其后可选接连续的十六进制数字以及可选的十六进制指数 `[pP][+-]?[0-9]+`（如 `0x1.2`、`0x1.23`、`0x1.2p+3`、`0x1.2p3`）。例如 `0x1.2p+3` 的错误范围覆盖 `0x1.2p+3`，而 `0x1.23+4` 的 `+4` 不属指数形态，错误范围仅覆盖 `0x1.23`。
   - `.` 后以标识符开头时按 `INTEGER_LITERAL`、`DOT`、`IDENTIFIER` 和后续 Token 切分，不跨标识符识别指数。`0xFF.abs()`、`0x1.fp2`、`0x1.p+2` 和 `0x1.fp+a` 均适用。`0x1.fp+2` 与 `0x1.fp + 2` 的 Token 种类与拼写相同。`0x1.fp+2f` 只对 `2f` 报第 5 项错误。
   - 二进制和八进制也不支持浮点字面量。例如 `0b1.0` 切分为 `INTEGER_LITERAL`、`DOT`、`INTEGER_LITERAL`，在[主文法](Ink-grammar-Rules.bnf)的 `PostfixOp` 处报语法错误。
4. **残缺指数**。仅适用于尚未读取指数的十进制整数或小数主体（不适用于非十进制整数或已有完整指数的浮点数）。主体后紧跟 `e`/`E` 及可选的 `+`/`-`，但其后没有紧跟 ASCII 十进制数字（如 `1e`、`1E+`、`1e+ 2`、`1ea`、`1e+a` 或 `1e` 后接非 ASCII 数字 `U+0661`）时，优先于第 5 项报错；错误范围从数值起点起，覆盖 `e`/`E`、可选的 `+`/`-` 及紧邻其后的连续 `XID_Continue` 尾部（如 `1e+ 2` 覆盖 `1e+`，`1ea` 覆盖 `1ea`，`1e+a` 覆盖 `1e+a`）。
5. **非法数值后缀**。通过上述检查构成合法数值主体后，若紧邻任意 `XID_Continue` 字符，错误范围从数值起点起覆盖数值主体及整个连续 `XID_Continue` 尾部。禁止下划线分隔符（`1_000`）、类型后缀（`1u32`）、非十进制整数后紧跟 `e`/`E`（如 `0b1e+` 对 `0b1e` 报错）、已有完整指数后再接 `e`/`E`（如 `1e3e+` 对 `1e3e` 报错）及紧邻的 Unicode 字母（`1α`）、组合音标（`U+0301`）或非 ASCII 数字（`U+0661`）。

---

## 6. 字符串字面量（`STRING_LITERAL`）

### 字符串与字符字面量的共用规则

- **前缀**。Token 须以引号或紧邻引号的 [`RAW_PREFIX`](#字符串与字符的形式) 开头。其他字母前缀以及被空白或注释隔开的前缀与普通字面量分开识别，见[前缀边界示例](#字面量前缀边界示例)。
- **转义**。无前缀的普通字面量处理[转义与续行](#82-转义形式总表)。带前缀的原始字面量中，`\` 始终是普通字符，不转义引号，也不续行。
- **物理换行**。先按[换行归一化规则](#81-通用约束)处理。短字符串和字符字面量中，除合法续行外的物理换行均报词法错误，错误范围覆盖该物理换行本身（LF、CR 为 1 字节，CRLF 为 2 字节）。多行字符串允许物理换行。
- **结束位置**。遇到首个未被转义的匹配定界符即结束。原始字符串内容的末尾可以有任意数量的 `\`。
- **内容**。不做 Unicode 规范化。例如 `"e\u0301"` 保留 `U+0065` 和 `U+0301` 两个标量值。

### 字符串定界符

短字符串以 `"` 为定界符，多行字符串以 `"""` 为定界符。两者均可带[原始前缀](#字符串与字符字面量的共用规则)。

起始处三双引号优先于单个双引号。多行字符串内部未构成结束定界符的 `"` 或 `""` 作为内容保留。到文件末尾仍未闭合的字符串报词法错误，错误范围从起始前缀（若有）或起始定界符延伸到文件末尾。例如 `"""""` 是未闭合的多行字符串，`""""""` 是空多行字符串。

词法阶段不合并相邻字符串。`"a" "b"`、`"a""b"` 和 `"a"/**/"b"` 均产生两个独立的 `STRING_LITERAL`，`"""x"""name` 产生 `STRING_LITERAL("x")` 与 `IDENTIFIER("name")`。

---

## 7. 字符字面量（`CHAR_LITERAL`）

单引号只开启字符字面量，按[共用规则](#字符串与字符字面量的共用规则)识别。未闭合报词法错误，错误范围从起始前缀（若有）或起始单引号延伸到文件末尾。不支持三单引号形式，`'''` 起始的两个引号构成空字符字面量 `''`。

处理物理换行和转义后，内容必须恰好为 **1 个 Unicode 标量值**（`U+0000`–`U+D7FF` 或 `U+E000`–`U+10FFFF`），否则报字符长度错误，错误范围覆盖整个字符字面量（含前缀与起止单引号）。计数单位为标量值，不按 UTF-8 字节、UTF-16 码元或用户可见字形簇计数。

| 字符字面量示例 | 结果 |
| :--- | :--- |
| `'a'`、`'中'`、`'😀'`、`'\U0001F600'` | 合法，各自解码为对应的单个 Unicode 标量值。 |
| `r'\'` | 合法，内容为一个反斜杠（`U+005C`）。 |
| `'\0'`、`'\xFF'`、`'\u0301'`、`'\''` | 合法，分别解码为 `U+0000`、`U+00FF`、`U+0301`、`U+0027`。 |
| `'\<物理换行>a'`、`'\<物理换行>'` | 前者解码为 `'a'`，后者解码后为空，报字符长度错误。 |
| `''`、`r''`、`'''` | 词法错误，解码后包含 0 个标量值。 |
| `r'\n'`、`'\x414'` | 词法错误，解码后包含 2 个标量值。 |
| `'e\u0301'` | 词法错误，内容不执行 NFC 规范化，包含 2 个标量值。 |
| `'🇨🇳'`（`U+1F1E8 U+1F1F3`） | 词法错误，包含 2 个区域指示标量值（不按字形簇计数）。 |
| `'\uD83D\uDE00'` | 词法错误，首个转义产生[非法标量值](#81-通用约束)，代理对不会合并为单个字符。 |

---

## 8. 转义序列与物理换行处理

字面量是否处理转义和允许换行见[共用规则](#字符串与字符字面量的共用规则)。

### 8.1 通用约束

1. **先归一化物理换行**。字符串和字符字面量中直接出现的[物理换行](#基础字符空白与注释)先统一为 LF（`U+000A`），再按字面量模式处理。原始多行字符串也适用。转义产生的字符不参与归一化。例如普通多行字符串中的物理 CRLF 后接转义 `\r`，结果为 `U+000A`、`U+000D`。
2. **匹配转义**。普通字面量在遇到闭合定界符前按从左到右顺序扫描，遇到 `\` 即优先按转义处理；即使在文件末尾截断（如 `"\`、`"\x`、`"\u12`、`"\N`）也报相应的转义错误，而不报未闭合字面量错误。拼写和位数由 [`ESCAPE_SEQ`](#转义序列的形式) 定义，八进制和十六进制转义分别使用 [`OCT_DIGIT` 和 `HEX_DIGIT`](#数值字面量的形式)。引导字母严格区分大小写，十六进制数字不区分大小写。[命名转义](#83-命名-unicode-转义-nname-细则)有专门的错误分类。其他未知或不完整的转义均报非法转义错误，例如 `\X41`、`\A`、`\8`、`\9`、`\x４1`（含全角数字）、`\u{41}`；反斜杠与物理换行间插入空格（`"a\ <物理换行>"`）也按未知转义处理。未知转义的错误范围从 `\` 起覆盖其后的单个完整 Unicode 标量值（文件末尾的孤立 `\` 仅覆盖 `\`）；不完整的 `\x` / `\u` / `\U` 转义的错误范围从 `\` 起覆盖引导字母及此前已读入的合法十六进制数字（不含触发失败的后续字符，如 `"\x4G"` 覆盖 `\x4`）。
3. **检查取值**。八进制转义值超过 `0o377`（`0xFF`）报八进制转义越界错误，错误范围覆盖该八进制转义序列（如 `\400`）。任何转义（含命名转义）产生代理码点（`U+D800`–`U+DFFF`）或大于 `U+10FFFF` 的码点均报非法 Unicode 标量值错误，错误范围覆盖该转义序列（如 `\uD800`、`\U00110000`）。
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

- **格式**。`\N` 后缺少紧邻的 `{`（如 `\NA` 或位于文件末尾的 `\N`）、名称为空（`\N{}`），或在闭合的 `}` 前遇到 `"`、`'`、物理换行或文件末尾（如 `\N{NUL`），均在词法阶段报命名转义格式错误。缺少 `{` 时错误范围覆盖 `\N`；其余情形从 `\N{` 起延伸到终止扫描的字符之前（即 `\N{}` 覆盖 `\N{`，`"\N{A"` 覆盖 `\N{A`）。
- **名称匹配**。含非 ASCII 字符或未匹配下列 [Unicode](#1-源文本编码与全局校验) 命名源的名称报未知 Unicode 名称错误，错误范围覆盖完整的 `\N{...}`（含闭合的 `}`）。ASCII 字母不区分大小写（如 `sNoWmAn` 匹配 `U+2603`）。空格与连字符必须精确匹配，禁止多余前导、尾随、连续空格，也禁止将空格与连字符互换。
  1. [NameAliases.txt](https://www.unicode.org/Public/15.1.0/ucd/NameAliases.txt) 的全部 5 类别名（`correction`、`control`、`alternate`、`figment`、`abbreviation`），例如 `NUL`、`NULL`、`LF`、`LINE FEED`、`BYTE ORDER MARK`、`BEL`（`U+0007`）。
  2. 正式字符名（如 `BELL` 对应 `U+1F514`）及算法命名。算法命名包括 Hangul 音节名（如 `HANGUL SYLLABLE GA`）和以 `CJK UNIFIED IDEOGRAPH-`、`CJK COMPATIBILITY IDEOGRAPH-`、`TANGUT IDEOGRAPH-`、`KHITAN SMALL SCRIPT CHARACTER-`、`NUSHU CHARACTER-` 开头的名称。后 5 类名称转换为 ASCII 大写后，十六进制后缀须符合规范码点拼写，不得有多余前导零。例如 `CJK UNIFIED IDEOGRAPH-4E00` 与 `CJK UNIFIED IDEOGRAPH-4e00` 均合法，`CJK UNIFIED IDEOGRAPH-04E00` 报未知 Unicode 名称错误。
- 不支持多码点命名序列，例如 `KEYCAP DIGIT ONE` 报未知 Unicode 名称错误。

---

## 9. 预处理指令与 `#` 符号

[`directive`](#预处理指令的拼写) 中的指令单独成类，与关键字和符号互斥。

- `#` 后紧跟 [`IDENT_RAW`](#标识符与关键字) 时，读完整个序列，对 `#<word>` 做 [NFC 规范化](#41-标识符identifier与-nfc-规范化)。精确匹配 `directive` 时产生对应指令 Token，否则对整个片段报未知指令错误，不拆成 `#` 和标识符或已知指令和尾缀。例如 `#IF`（大小写不同）、`#_`（下划线起始）、`#if2`（数字后缀）和 `#if` 后紧跟 `U+0301`（组合音标）均报此错。
- 其他情况下（包括文件末尾），`#` 产生 `HASH`，后续字符继续分词。`# if` 和 `#/**/if` 均产生 `HASH` 与 `KW_IF`。若 `U+0301` 直接跟在 `#` 后，先产生 `HASH`，再对音标报非法字符错误。

[主文法](Ink-grammar-Rules.bnf)中的 `Attribute`（`#[attr]`）、`DynamicIdent`（`$#(name)`）和 `QuoteToken`（`$$#(name)`）都使用 `HASH`。

---

## 10. 标点、运算符与最长匹配规则

### 10.1 符号边界

固定拼写与名称见 [`symbol`](#标点与运算符的拼写)。`_` 与 `#` 的优先级见[匹配优先级](#102-匹配优先级与最长匹配)。

`++`、`--`、`::` 各产生两个 Token。`?` 仅在组成 `?.` 时是合法符号，单独出现时按[匹配优先级](#102-匹配优先级与最长匹配)处理。

### 10.2 匹配优先级与最长匹配

在每个 Token 起点按下列优先级匹配。同一规则内取最长匹配（Maximal Munch）。

1. 跳过[空白与物理换行](#2-空白与物理换行)。
2. 跳过[注释](#3-注释)。
3. 按[字面量前缀规则](#字符串与字符字面量的共用规则)识别[字符串](#字符串定界符)或[字符](#7-字符字面量char_literal)。
4. 以 [`DEC_DIGIT`](#数值字面量的形式) 开头时匹配[数值字面量](#51-合法形态)。
5. 匹配 [`IDENT_RAW`](#标识符与关键字) 时，[规范化](#41-标识符identifier与-nfc-规范化)后[分类](#42-下划线与关键字分类)。
6. 遇到 `#` 时，判定[指令或 `HASH`](#9-预处理指令与--符号)。
7. 匹配 [`symbol`](#标点与运算符的拼写) 的最长有效前缀。仅当后一个字符不属于 `XID_Continue` 或已到文件末尾时，`!in` 和 `!is` 才能作为整体。例如 `!isEmpty`、`!in_set` 及 `!in` 后紧接组合音标 `U+0301` 均切成 `BANG` 与标识符。
8. 均不匹配时，对当前整个 Unicode 标量值的 UTF-8 字节范围报非法字符错误。

[三双引号的优先级](#字符串定界符)、[非法数值](#53-禁止形态与不回退错误边界)和[未知指令](#9-预处理指令与--符号)的错误处理优先于通用最长匹配。未闭合的字符串、字符字面量或块注释不得回退成其他 Token。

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
| `?.` | `QUESTION_DOT` |
| `!in` / `!is` / `!index` / `! in` | `BANG_IN` / `BANG_IS` / `BANG` + `IDENTIFIER("index")` / `BANG` + `KW_IN` |
| `=>` / `->` | `FAT_ARROW` / `ARROW` |

---

## 11. 文件结束与源码位置

成功分词时，Token 流以唯一的 `END_OF_FILE` 结束。它的源码范围是 `[N, N)`，`N` 为文件字节数。空文件及仅含空白或注释的文件同样产生单个 `END_OF_FILE`。文件末尾不要求换行。

遇到首个词法错误即停止分词，仅保留此前已完整识别的 Token，不追加 `END_OF_FILE` 或错误 Token。[全局校验](#1-源文本编码与全局校验)阶段报错时不产出任何 Token。

每个 Token 的源码范围是原始 UTF-8 文本中从 0 起算的字节偏移区间 `[Begin, End)`。行号从 1 开始，按原文中的[物理换行](#2-空白与物理换行)计算。

字符串和字符字面量的范围包括前缀（若有）、起止定界符和内容。标识符 NFC 规范化、字面量物理换行归一化和转义解码均不改变源码范围。

---

## 12. 与预处理器及主文法的词法接口契约

分词不依赖语法上下文。预处理保留每个 Token 的[原始源码范围](#11-文件结束与源码位置)。后续各层不拆分 Token；例如 `&&` 固定切分为单个 `AMP_AMP`，不能在[主文法](Ink-grammar-Rules.bnf)的 `Type` 或 `UnaryExpr` 中拆成两个 `&`（嵌套引用或嵌套取址须分隔书写，如 `& &T`、`&const &T`、`& &x`）。`RAW_TOKEN` 与 `QUOTE_RAW_TOKEN` 分别由[预处理文法](Ink-Preprocessor-Rules.bnf)和[主语言文法](Ink-grammar-Rules.bnf)定义。

主文法要求相邻的两个 Token 在原始源码中必须首尾相接。两者之间不能出现空白、注释或已裁剪的源码。

- `RelativePrefix` 内连续的点号 Token（`.`、`..`、`...`）须相邻。
- `$(`、`$#(`、`${` 的各 Token 须相邻。`QuoteToken` 内多阶段形式 `'$' '$'+ '#'? '('`（如 `$$(`、`$$#(`）中的全部连续 Token 也须相邻。`Attribute` 的 `#` 与 `[` 无此要求。

---

## 13. 词法形式定义（EBNF）

下列产生式定义通过[全局校验](#1-源文本编码与全局校验)后的合法拼写，分词边界和优先级见[匹配优先级](#102-匹配优先级与最长匹配)。`#xNN` 表示单个 Unicode 标量值，`"..."` 表示源码中的字面字符序列，不解释转义。

### 基础字符、空白与注释

```ebnf
SOURCE_SCALAR  ::= #x01..#xD7FF | #xE000..#x10FFFF ; (* 通过全局校验的 Unicode 标量值，不含 NUL *)
BSLASH         ::= #x5C ; (* \ *)
DQUOTE         ::= #x22 ; (* " *)
SQUOTE         ::= #x27 ; (* ' *)
NEWLINE        ::= #x0D #x0A | #x0A | #x0D ; (* CRLF、LF、CR *)
WHITESPACE     ::= #x20 | #x09 | NEWLINE ; (* ASCII 空格、水平制表符、物理换行 *)

LINE_COMMENT   ::= "//" ( SOURCE_SCALAR - (#x0D | #x0A) )* ;
BLOCK_COMMENT  ::= "/*" ( SOURCE_SCALAR - "*" | "*"+ ( SOURCE_SCALAR - ("*" | "/") ) )* "*"* "*/" ;
```

### 数值字面量的形式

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

### 转义序列的形式

数值范围与错误分类见[转义约束](#81-通用约束)，`UNICODE_15_1_NAME_OR_ALIAS` 的匹配见[命名转义](#83-命名-unicode-转义-nname-细则)。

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

### 字符串与字符的形式

各 `*_ITEM` 的匹配边界由[共用规则](#字符串与字符字面量的共用规则)和[字符串定界符](#字符串定界符)决定。`CHAR_ITEM` 的个数不能代替[解码后的字符长度检查](#7-字符字面量char_literal)。

```ebnf
RAW_PREFIX         ::= "r" | "R" ;

SHORT_STR_ITEM     ::= ESCAPE_SEQ | ( SOURCE_SCALAR - (DQUOTE | BSLASH | #x0D | #x0A) ) ;
RAW_SHORT_STR_ITEM ::= SOURCE_SCALAR - (DQUOTE | #x0D | #x0A) ;
MULTI_STR_ITEM     ::= ESCAPE_SEQ | NEWLINE | ( SOURCE_SCALAR - (BSLASH | #x0D | #x0A) ) ;
RAW_MULTI_STR_ITEM ::= NEWLINE | ( SOURCE_SCALAR - (#x0D | #x0A) ) ;

TRIPLE_DQUOTE      ::= DQUOTE DQUOTE DQUOTE ;
STRING_LITERAL     ::= TRIPLE_DQUOTE MULTI_STR_ITEM* TRIPLE_DQUOTE
                     | RAW_PREFIX TRIPLE_DQUOTE RAW_MULTI_STR_ITEM* TRIPLE_DQUOTE
                     | DQUOTE SHORT_STR_ITEM* DQUOTE
                     | RAW_PREFIX DQUOTE RAW_SHORT_STR_ITEM* DQUOTE ;

CHAR_ITEM          ::= ESCAPE_SEQ | ( SOURCE_SCALAR - (SQUOTE | BSLASH | #x0D | #x0A) ) ;
RAW_CHAR_ITEM      ::= SOURCE_SCALAR - (SQUOTE | #x0D | #x0A) ;

CHAR_LITERAL       ::= SQUOTE CHAR_ITEM+ SQUOTE
                     | RAW_PREFIX SQUOTE RAW_CHAR_ITEM SQUOTE ;
```

### 标识符与关键字

`XID_START` 和 `XID_CONTINUE` 采用[标识符规则](#41-标识符identifier与-nfc-规范化)指定的字符属性。关键字的 Token 名按[分类规则](#42-下划线与关键字分类)推导。

```ebnf
IDENT_RAW       ::= ( XID_START | "_" ) XID_CONTINUE* ;
IDENTIFIER      ::= NFC(IDENT_RAW) - ( "_" | keyword ) ;

keyword ::= "as" | "async" | "await" | "from" | "import" | "attribute" | "class" | "comptime" | "const"
          | "decorator" | "enum" | "extend" | "forward" | "func" | "func_ptr" | "generator" | "interface" | "lambda"
          | "private" | "public" | "quote" | "static" | "struct" | "template" | "union"
          | "using" | "var" | "where" | "break" | "case" | "continue" | "default"
          | "defer" | "do" | "elif" | "else" | "for" | "if" | "in"
          | "is" | "orelse" | "return" | "switch" | "while" | "yield"
          | "delete" | "false" | "new" | "nullptr" | "self" | "super" | "true" ;
```

### 标点与运算符的拼写

`!in` 和 `!is` 的右边界见[匹配优先级](#102-匹配优先级与最长匹配)。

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
         | SHIFT_LEFT_ASSIGN | SHIFT_RIGHT_ASSIGN | QUESTION_DOT | ARROW | FAT_ARROW ;
```

### 预处理指令的拼写

```ebnf
HASH_IF    ::= "#if" ;
HASH_ELIF  ::= "#elif" ;
HASH_ELSE  ::= "#else" ;
HASH_ENDIF ::= "#endif" ;

directive ::= HASH_IF | HASH_ELIF | HASH_ELSE | HASH_ENDIF ;
```

### Token 集合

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
