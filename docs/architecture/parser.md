# 主语言解析器

解析器用 [`TokenCursor`](../../src/include/ink/frontend/parser/token_cursor.h) 在预处理后的 Token 流上检查[主文法](../Ink-grammar-Rules.bnf)。下列操作只查看 Token，不推进游标。

## 相邻性检查

[`TokenCursor::areAdjacent`](../../src/lib/frontend/parser/token_cursor.cpp) 先确认两个源码范围均有效，再比较 `Prev.Span.getEnd() == Curr.Span.getBegin()`。仅凭游标中两个 Token 前后相接，无法判断它们在原文中是否相邻。需要检查的位置见[词法接口契约](../Ink-Lexical-Rules.md#12-与预处理器及主文法的词法接口契约)。

## 循环头消歧

[`ParserImpl::parseForHeader`](../../src/lib/frontend/parser/parser_stmt.cpp) 通过 [`TokenCursor::hasTopLevelSemicolonBeforeRParen`](../../src/lib/frontend/parser/token_cursor.cpp) 选择 `ForHeader` 的分支。游标用 `peek(offset)` 向前查看，跳过已解析的拼接项，分别记录圆括号、方括号和花括号的嵌套深度。三个深度均为零时，遇到分号返回真，遇到右圆括号返回假。到达文件末尾也返回假。

[循环头测试](../../src/testcase/parser/stmt_pattern_test.cpp)覆盖了迭代表达式中嵌入 Lambda 的情况。Lambda 体内的分号不会导致解析器选择经典循环。
