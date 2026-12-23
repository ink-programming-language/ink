# `ink::frontend::tokenizer` 词法分析器

### arch-frontend-tokenizer

**Layer 0 词法缓冲、Token 载荷、诊断映射与实现差异** `[DONE]`

## 输入与结果

[`tokenize`](../../../src/include/ink/frontend/tokenizer/tokenizer.h) 在[源长度检查](#源长度的检查边界)通过后将内存文本注册到当前前端上下文的 `SourceManager`，再调用 `tokenizeSource`。已注册的输入可直接按 `SourceId` 调用后者。

返回的 `TokenizedBuffer` 持有源码缓冲区和解码结果。`tokens()` 提供 [Token 流](../../Ink-Lexical-Rules.md#11-文件结束与源码位置)，`raw(token)` 通过 `Token::Span` 取原文，`lineStarts()` 和 `lineNumber(offset)` 查询原文行位置。源码词法错误使 `succeeded()` 返回 `false`。内部编译错误由[诊断引擎](../../../src/lib/core/diagnostic/diagnostic_engine.cpp)终止进程，不向调用方返回失败缓冲区。

## Token 的表示

[`token.def`](../../../src/include/ink/frontend/tokenizer/token.def) 关联 C++ 枚举名、文法名和固定拼写，例如 `KwIf`、`KW_IF`、`if`。文法集合 `RAW_TOKEN` 与 `QUOTE_RAW_TOKEN` 无独立的 `TokenKind`。[`Token`](../../../src/include/ink/frontend/tokenizer/token.h) 用 `Kind` 标识类别，用 `core::SourceRange` 保存 `Span`，用 `TokenPayload` 保存下表中的数据。

| 类别 | 载荷 | 内容 |
| --- | --- | --- |
| 标识符 | `IdentifierInfo` | `Name` 保存[规范化](../../Ink-Lexical-Rules.md#41-标识符identifier与-nfc-规范化)后的 UTF-8 名称 |
| 整数、浮点数 | `NumericInfo` | `Base` 只记录[进制](../../Ink-Lexical-Rules.md#51-合法形态)，后续阶段从原文转换数值 |
| 字符串 | `StringInfo` | `Mode` 区分[字面量形式](../../Ink-Lexical-Rules.md#字符串与字符字面量的共用规则)，`Decoded` 保存 UTF-8 字节，可含转义产生的 NUL |
| 字符 | `CharInfo` | `Value` 保存 `char32_t` 标量值，`Raw` 记录是否带原始前缀 |
| 固定拼写与文件结束 | `std::monostate` | 固定拼写由 `tokenSpelling()` 查询 |

**面向语义分析的 Token 序号契约**

为支持[`ffi-type-key`](../../semantic/09-layout-and-ffi.md#ffi-type-key)与[`.inkmeta` 诊断起源](../inkmeta/schema.md#arch-inkmeta-fragments)，每个 Token 须保留其在**条件裁剪前**原始 `TokenizedBuffer::tokens()` 中的从 `0` 起算的 32 位序号 `PrePruneOrdinal`（无效哨兵统一定义为 `Token::InvalidPrePruneOrdinal = 0xFFFF'FFFFU`，`EndOfFile` 持末尾序号；`quote` 捕获与回放时的序号透传见 [游标回放](parser.md#arch-frontend-cursor)）。本节为 `PrePruneOrdinal` 编码与无效哨兵的唯一事实来源（SSOT）。

### arch-frontend-line-comments

**按请求记录行注释** `[DONE]`

`tokenizeSource` 可单独启用行注释收集。扫描器每次完整识别 [`LINE_COMMENT`](../../Ink-Lexical-Rules.md#基础字符空白与注释) 后，按源码顺序向本次请求的接收器交付 `SourceId` 与覆盖该匹配项的 `core::SourceRange`。接收器只记录原文范围，标记内容交给使用方解释。默认路径不建表。完整 Trivia 模式复用同一识别点。

请求[文档注释](../../Ink-Lexical-Rules.md#31-文档注释)时，调用方将范围表与同一份源文本、解析单元共同保存，供[正文提取器](../toolchain/quality/docgen.md#arch-quality-docgen)读取。扫描器不判定声明归属。与[诊断验证](../toolchain/quality/testing.md#arch-quality-verify)并用时共享一次收集，各自读取不可变范围表。

记录范围受[分词停止位置](../../Ink-Lexical-Rules.md#11-文件结束与源码位置)限制。全局校验失败时没有记录，扫描中途失败时仅交付已识别的前缀。回归时分别开关收集，对照 Token、`PrePruneOrdinal`、诊断和停止位置。另测 CRLF、末行无换行以及[字面量与块注释](../../Ink-Lexical-Rules.md#3-注释)内的 `//`。

## Unicode 数据

标识符字符查询与 NFC 规范化的依赖见[项目说明](../../../README.md)中的构建与测试。[命名转义查询](../../../src/lib/frontend/tokenizer/unicode.cpp)使用 LLVM 的字符名查询和[别名生成器](../../../cmake/generate_unicode_aliases.py)维护的[数据片段](../../../src/lib/frontend/tokenizer/unicode_name_aliases.inc)。升级时同步核对[词法采用的版本](../../Ink-Lexical-Rules.md#1-源文本编码与全局校验)、`UnicodeVersion`、依赖和别名数据。

## 诊断与词法规则的对应关系

[源码诊断](../../../src/include/ink/core/diagnostic/diagnostic_user.def)的错误类别和范围见对应规则。

| 诊断码 | 规则 |
| --- | --- |
| `INK-T0001` | [UTF-8](../../Ink-Lexical-Rules.md#1-源文本编码与全局校验) |
| `INK-T0002` | [BOM](../../Ink-Lexical-Rules.md#1-源文本编码与全局校验) |
| `INK-T0003` | [NUL](../../Ink-Lexical-Rules.md#1-源文本编码与全局校验) |
| `INK-T0004` | [非法字符](../../Ink-Lexical-Rules.md#102-匹配优先级与最长匹配) |
| `INK-T0005` | [缺失进制数字](../../Ink-Lexical-Rules.md#53-禁止形态与不回退错误边界) |
| `INK-T0006` | [进制数字越界](../../Ink-Lexical-Rules.md#53-禁止形态与不回退错误边界) |
| `INK-T0007` | [残缺指数](../../Ink-Lexical-Rules.md#53-禁止形态与不回退错误边界) |
| `INK-T0008` | [数值后缀](../../Ink-Lexical-Rules.md#53-禁止形态与不回退错误边界) |
| `INK-T0009` | [十六进制浮点](../../Ink-Lexical-Rules.md#53-禁止形态与不回退错误边界) |
| `INK-T0010` | [字符串定界符](../../Ink-Lexical-Rules.md#字符串定界符) |
| `INK-T0011` | [字符定界符](../../Ink-Lexical-Rules.md#7-字符字面量char_literal) |
| `INK-T0012` | [字面量换行](../../Ink-Lexical-Rules.md#字符串与字符字面量的共用规则) |
| `INK-T0013` | [字符长度](../../Ink-Lexical-Rules.md#7-字符字面量char_literal) |
| `INK-T0014` | [转义匹配](../../Ink-Lexical-Rules.md#81-通用约束) |
| `INK-T0015` | [八进制转义](../../Ink-Lexical-Rules.md#81-通用约束) |
| `INK-T0016` | [转义标量值](../../Ink-Lexical-Rules.md#81-通用约束) |
| `INK-T0017` | [命名转义格式](../../Ink-Lexical-Rules.md#83-命名-unicode-转义-nname-细则) |
| `INK-T0018` | [名称匹配](../../Ink-Lexical-Rules.md#83-命名-unicode-转义-nname-细则) |
| `INK-T0019` | [块注释](../../Ink-Lexical-Rules.md#3-注释) |
| `INK-T0024` | [指令识别](../../Ink-Lexical-Rules.md#9-预处理指令与--符号) |

### 源长度的检查边界

外部文件和内存文本在向 [`SourceManager`](../../../src/lib/core/source/source_manager.cpp) 注册之前，以未窄化的字节数检查 EOF 能否由 [`SourceLocation`](../../../src/include/ink/core/source/source_location.h) 表示。超限通过显式输入失败返回，不构造虚假的源码区间。驱动读取源码时使用 [`INK-D0006`](../toolchain/diagnostics.md#驱动与链接诊断码表-ink-d)。下表的长度不变量只适用于经过该入口的内部路径。

分别对内存和文件入口测试边界。用合成长度和记录注册调用的测试桩验证 `MaxByteOffset` 通过并注册一次，`MaxByteOffset + 1` 失败且注册次数为零。在注册前后对照 [`sourceCount()`](../../../src/include/ink/core/source/source_manager.h)，确认超限时计数不变。另以真实的正常输入复验计数增加一次。驱动超限用例核对诊断码和退出码，内部长度不变量的故障注入另在隔离进程中验证。

### 内部诊断

[内部编译错误](../../../src/include/ink/core/diagnostic/diagnostic_ice.def)单独登记。

| 诊断码 | 触发条件 |
| --- | --- |
| `INK-T0020` | 标识符或预处理指令名的 NFC 规范化失败 |
| `INK-T0021` | `tokenizeSource` 收到未在当前上下文注册的 `SourceId` |
| `INK-T0022` | 内部已验证输入仍超过 [`core::SourceLocation::MaxByteOffset`](../../../src/include/ink/core/source/source_location.h) |
| `INK-T0023` | 检测到数值 Token 的元数据非法（防御性 ICE，当前 `Scanner::scanNumber` 尚未发射） |

## 当前实现与目标规则的差异

- [`Tokenizer::tokenize`](../../../src/lib/frontend/tokenizer/tokenizer.cpp) 当前先注册内存文本，再由 `Scanner::validateSource` 检查长度，需按[源长度的检查边界](#源长度的检查边界)前移检查。
- [词表](../../../src/include/ink/frontend/tokenizer/token.def)仍将 `assoc`、`match`、`ref`、`unsafe` 识别为关键字，尚无 `async`、`await`、`default`、`delete`、`elif`、`generator`、`switch`、`!in` 和 `!is` 的独立条目。目标拼写见[词法 EBNF](../../Ink-Lexical-Rules.md#13-词法形式定义ebnf)；补齐 `!in` / `!is` 时，[`matchSymbolPrefix`](../../../src/lib/frontend/tokenizer/token.cpp) 须按[匹配优先级](../../Ink-Lexical-Rules.md#102-匹配优先级与最长匹配)校验后继字符不属于 Unicode `XID_Continue`，避免把 `!isEmpty`、`!in_set` 误切为 `!is`/`!in` 加标识符。
- [`scanNumber`](../../../src/lib/frontend/tokenizer/tokenizer.cpp) 的十六进制数诊断与[数值错误规则](../../Ink-Lexical-Rules.md#53-禁止形态与不回退错误边界)有差异：`0x1px` 与 `0x1p+` 实际均报 `INK-T0009`（按规范二者均应报 `INK-T0008`，错误范围分别覆盖完整 `0x1px` 与 `0x1p`），`0x1.fp+2` 与 `0x1.p+2` 仍被拒为 `INK-T0009`，应按点后标识符切分。`0x1P+2`、`0x1P+2f`、`0x1.23` 与 `0x1.2p+3` 的错误范围未覆盖完整十六进制浮点及紧邻 `XID_Continue` 尾部。
- 协程回归在普通源码与 `quote` 内分别扫描 `async await generator yield asyncJob await2 generator2`。前四项的目标枚举依次为 `KwAsync`、`KwAwait`、`KwGenerator`、`KwYield`，后三项均为 `Identifier`。配置键与动态名测试复用[完整标识符分类](../../Ink-Lexical-Rules.md#42-下划线与关键字分类)。
- `Token` 结构体尚未保存 `PrePruneOrdinal`。
- [扫描器](../../../src/lib/frontend/tokenizer/tokenizer.cpp)当前跳过行注释，尚未提供[可选的范围记录](#arch-frontend-line-comments)。
