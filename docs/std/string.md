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

两个方法都不计入[静态串](../semantic/02-types-and-conversions.md#type-string)末尾的 `'\0'`。空串的 `bytes()` 返回[规范空切片](../semantic/09-layout-and-ffi.md#layout-pointer-abi)。用 [`asPtr()`](builtin.md#切片) 取首地址传给 [C 接口](../semantic/09-layout-and-ffi.md#layout-repr-c)时，若对方要求以 `'\0'` 结尾，须另行保证终止字节。

## 字符串扩展

```ink
extend string {
    // 按字节截取，等价于 self.bytes()[range]。
    public func subslice(&const self, range: Range[usize]) -> slice[u8] { /* ... */ }

    // 返回从字节偏移 0 开始的字符迭代器。
    public func chars(&const self) -> std.core.CharIterator { /* ... */ }

    // 查找单个 Unicode 标量值。
    public func __contains__(&const self, item: char) -> bool { /* ... */ }

    // 查找与 item.bytes() 完全相同的连续字节。空串总是命中。
    public func __contains__(&const self, item: &const string) -> bool { /* ... */ }

    // 返回原字符串的副本。
    public func toString(&const self) -> string { /* ... */ }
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

    // 按 UTF-8 解码一个 Unicode 标量，按其字节数推进偏移，返回含该字符的可选值。
    public func __next__(&self) -> optional[char] { /* ... */ }
}
```

到达末尾后，`__next__()` 每次都返回[无值结果](optional.md#可选值)。循环使用[按值迭代](../semantic/05-expressions-and-flow.md#iter-for-in)。
