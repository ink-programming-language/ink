# 字符串

## 字节视图

`std.builtin` 中的字符串主定义如下。

```ink
public struct string {
    private var data: *const u8;
    private var taggedLen: usize;

    // 返回 UTF-8 字节数。
    public func len(&const self) -> usize { /* ... */ }

    // 只读借用 UTF-8 字节。
    public func bytes(&const self) -> slice[u8] { /* ... */ }
}
```

两个方法都不计入[静态串](../semantic/02-types-and-conversions.md#type-string)末尾的 `'\0'`。空串的 `bytes()` 返回[规范空切片](../semantic/09-layout-and-ffi.md#layout-pointer-abi)。用 [`asPtr()`](builtin.md#切片) 取首地址时不保证有终止字节。[C 接口](../semantic/09-layout-and-ffi.md#layout-repr-c)要求以零结尾时，使用 [`std.ffi.CString`](system.md#外部函数接口支持stdffi) 转换。

## 字符串扩展

```ink
extend string {
    // 按字节截取，等价于 self.bytes()[range]。
    public func subslice(&const self, range: Range[usize]) -> slice[u8] { /* ... */ }

    // 返回从字节偏移 0 开始的字符迭代器。
    public func chars(&const self) -> std.core.CharIterator { /* ... */ }

    // 返回从字节偏移 0 开始的（字节偏移，字符）迭代器。
    public func charIndices(&const self) -> std.core.CharIndicesIterator { /* ... */ }

    // 返回字符、带字节偏移字符或字节的惰性迭代流水线。
    public func charsIter(&const self) -> std.core.Iter[char] { /* ... */ }
    public func charIndicesIter(&const self) -> std.core.Iter[tuple[usize, char]] { /* ... */ }
    public func bytesIter(&const self) -> std.core.Iter[u8] { /* ... */ }

    // 查找单个 Unicode 标量值。
    public func __contains__(&const self, item: char) -> bool { /* ... */ }

    // 查找与 item.bytes() 完全相同的连续字节。空串总是命中。
    public func __contains__(&const self, item: &const string) -> bool { /* ... */ }

    // 返回原字符串的副本。
    public func toString(&const self) -> string { /* ... */ }

    // 常用查询、修剪、切分与 ASCII 辅助方法：
    // isEmpty, charCount, isCharBoundary, startsWith, endsWith, stripPrefix, stripSuffix,
    // find, rfind, findChar, trim, trimStart, trimEnd, repeat, isAscii, toAsciiLowercase, toAsciiUppercase
}
```

以上扩展由 `std.core` 提供。`subslice` 的边界处理见[范围下标](../semantic/05-expressions-and-flow.md#op-indexing-slicing)。视图和[迭代器](#字符迭代器)均不延长源串的[寿命](../semantic/03-memory-and-ownership.md#escape-lifetime)。

两种字符串查询都区分大小写，不做 Unicode 规范化。串内的 `'\0'` 与其他字符一样参与匹配。查询单个字节可对[字节视图](#字节视图)写 `b in s.bytes()`。

`toString()` 的拷贝行为见 [`string`](../semantic/02-types-and-conversions.md#type-string)。其他类型的实现见[文本格式化](formatting.md#文本格式化)。

### 字符迭代器

```ink
public struct CharIterator {
    // 借用的字节视图和下一个待解码字节的偏移。
    private var view: slice[u8];
    private var offset: usize;

    // 返回当前位置的副本。推进副本不改变原迭代器的位置。
    public func __iter__(&const self) -> std.core.CharIterator { /* ... */ }

    // 包装为惰性迭代流水线。
    public func iter(&const self) -> std.core.Iter[char] { /* ... */ }

    // 按 UTF-8 解码一个 Unicode 标量，按其字节数推进偏移，返回含该字符的可选值。
    public func __next__(&self) -> optional[char] { /* ... */ }
}

public struct CharIndicesIterator {
    public func __iter__(&const self) -> std.core.CharIndicesIterator { /* ... */ }
    public func iter(&const self) -> std.core.Iter[tuple[usize, char]] { /* ... */ }
    public func __next__(&self) -> optional[tuple[usize, char]] { /* ... */ }
}
```

到达末尾后，`__next__()` 每次都返回[无值结果](optional.md#可选值)。循环使用[按值迭代](../semantic/05-expressions-and-flow.md#iter-for-in)，链式惰性迭代见 [`std.core.Iter`](core.md#惰性迭代流水线-iter)。

`std.core.util` 另提供单标量 UTF-8 解码辅助函数 `public func decodeUtf8Scalar(bytes: slice[u8], offset: usize) -> optional[tuple[u32, usize]]`，按 RFC 3629 校验边界、过长编码、代理码点和超过 `U+10FFFF` 的序列，合法时返回 `(标量值, 消耗字节数)`，否则返回无值结果。
