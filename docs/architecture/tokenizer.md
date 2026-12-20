# 词法分析器

## 输入与结果

[`tokenize`](../../src/include/ink/frontend/tokenizer/tokenizer.h) 将内存文本注册到当前前端上下文的 `SourceManager`，再调用 `tokenizeSource`。已注册的输入可直接按 `SourceId` 调用后者。

返回的 `TokenizedBuffer` 持有源码缓冲区和解码结果。`tokens()` 提供 [Token 流](../Ink-Lexical-Rules.md#11-文件结束与源码位置)，`raw(token)` 通过 `Token::Span` 取原文，`lineStarts()` 和 `lineNumber(offset)` 查询原文行位置。源码词法错误使 `succeeded()` 返回 `false`。内部编译错误由[诊断引擎](../../src/lib/core/diagnostic/diagnostic_engine.cpp)终止进程，不向调用方返回失败缓冲区。

## Token 的表示

[`token.def`](../../src/include/ink/frontend/tokenizer/token.def) 关联 C++ 枚举名、文法名和固定拼写，例如 `KwIf`、`KW_IF`、`if`。文法集合 `RAW_TOKEN` 与 `QUOTE_RAW_TOKEN` 无独立的 `TokenKind`。[`Token`](../../src/include/ink/frontend/tokenizer/token.h) 用 `Kind` 标识类别，用 `core::SourceRange` 保存 `Span`，用 `TokenPayload` 保存下表中的数据。

| 类别 | 载荷 | 内容 |
| --- | --- | --- |
| 标识符 | `IdentifierInfo` | `Name` 保存[规范化](../Ink-Lexical-Rules.md#41-标识符identifier与-nfc-规范化)后的 UTF-8 名称 |
| 整数、浮点数 | `NumericInfo` | `Base` 只记录[进制](../Ink-Lexical-Rules.md#51-合法形态)，后续阶段从原文转换数值 |
| 字符串 | `StringInfo` | `Mode` 区分[字面量形式](../Ink-Lexical-Rules.md#字符串与字符字面量的共用规则)，`Decoded` 保存 UTF-8 字节，可含转义产生的 NUL |
| 字符 | `CharInfo` | `Value` 保存 `char32_t` 标量值，`Raw` 记录是否带原始前缀 |
| 固定拼写与文件结束 | `std::monostate` | 固定拼写由 `tokenSpelling()` 查询 |

## Unicode 数据

标识符字符查询与 NFC 规范化的依赖见[项目说明](../../README.md)中的构建与测试。[命名转义查询](../../src/lib/frontend/tokenizer/unicode.cpp)使用 LLVM 的字符名查询和[别名生成器](../../cmake/generate_unicode_aliases.py)维护的[数据片段](../../src/lib/frontend/tokenizer/unicode_name_aliases.inc)。升级时同步核对[词法采用的版本](../Ink-Lexical-Rules.md#1-源文本编码与全局校验)、`UnicodeVersion`、依赖和别名数据。

## 诊断与词法规则的对应关系

[源码诊断](../../src/include/ink/core/diagnostic/diagnostic_user.def)的错误类别和范围见对应规则。

| 诊断码 | 规则 |
| --- | --- |
| `INK-T0001` | [UTF-8](../Ink-Lexical-Rules.md#1-源文本编码与全局校验) |
| `INK-T0002` | [BOM](../Ink-Lexical-Rules.md#1-源文本编码与全局校验) |
| `INK-T0003` | [NUL](../Ink-Lexical-Rules.md#1-源文本编码与全局校验) |
| `INK-T0004` | [非法字符](../Ink-Lexical-Rules.md#102-匹配优先级与最长匹配) |
| `INK-T0005` | [缺失进制数字](../Ink-Lexical-Rules.md#53-禁止形态与不回退错误边界) |
| `INK-T0006` | [进制数字越界](../Ink-Lexical-Rules.md#53-禁止形态与不回退错误边界) |
| `INK-T0007` | [残缺指数](../Ink-Lexical-Rules.md#53-禁止形态与不回退错误边界) |
| `INK-T0008` | [数值后缀](../Ink-Lexical-Rules.md#53-禁止形态与不回退错误边界) |
| `INK-T0009` | [十六进制浮点](../Ink-Lexical-Rules.md#53-禁止形态与不回退错误边界) |
| `INK-T0010` | [字符串定界符](../Ink-Lexical-Rules.md#字符串定界符) |
| `INK-T0011` | [字符定界符](../Ink-Lexical-Rules.md#7-字符字面量char_literal) |
| `INK-T0012` | [字面量换行](../Ink-Lexical-Rules.md#字符串与字符字面量的共用规则) |
| `INK-T0013` | [字符长度](../Ink-Lexical-Rules.md#7-字符字面量char_literal) |
| `INK-T0014` | [转义匹配](../Ink-Lexical-Rules.md#81-通用约束) |
| `INK-T0015` | [八进制转义](../Ink-Lexical-Rules.md#81-通用约束) |
| `INK-T0016` | [转义标量值](../Ink-Lexical-Rules.md#81-通用约束) |
| `INK-T0017` | [命名转义格式](../Ink-Lexical-Rules.md#83-命名-unicode-转义-nname-细则) |
| `INK-T0018` | [名称匹配](../Ink-Lexical-Rules.md#83-命名-unicode-转义-nname-细则) |
| `INK-T0019` | [块注释](../Ink-Lexical-Rules.md#3-注释) |
| `INK-T0024` | [指令识别](../Ink-Lexical-Rules.md#9-预处理指令与--符号) |

[内部编译错误](../../src/include/ink/core/diagnostic/diagnostic_ice.def)单独登记。

| 诊断码 | 触发条件 |
| --- | --- |
| `INK-T0020` | 标识符或预处理指令名的 NFC 规范化失败 |
| `INK-T0021` | `tokenizeSource` 收到未在当前上下文注册的 `SourceId` |
| `INK-T0022` | 输入长度超过 [`core::SourceLocation::MaxByteOffset`](../../src/include/ink/core/source/source_location.h) |
| `INK-T0023` | 检测到数值 Token 的元数据非法 |

## 当前实现与目标规则的差异

- [词表](../../src/include/ink/frontend/tokenizer/token.def)仍将 `assoc`、`match`、`ref`、`unsafe` 识别为关键字，尚无 `default`、`delete`、`elif`、`switch`、`!in` 和 `!is` 的独立条目。目标拼写见[词法 EBNF](../Ink-Lexical-Rules.md#13-词法形式定义ebnf)。
- [`scanNumber`](../../src/lib/frontend/tokenizer/tokenizer.cpp) 的十六进制数诊断与[数值错误规则](../Ink-Lexical-Rules.md#53-禁止形态与不回退错误边界)有差异。`0x1px` 实际报 `INK-T0009`，`0x1P+2` 和 `0x1.23` 的错误范围分别止于 `P` 和小数点后的首位数字。
