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

两个方法都不计入[静态串](../semantic/02-types-and-conversions.md#type-string)末尾的 `'\0'`。空串的 `bytes()` 返回[规范空切片](../semantic/09-layout-and-ffi.md#layout-pointer-abi)。用 [`asPtr()`](builtin.md#切片) 取首地址时不保证有终止字节。[C 接口](../semantic/09-layout-and-ffi.md#layout-repr-c)要求以零结尾时，可用 [`tryCString`](#c-字符串) 转换。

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

`std.core.util` 另提供单标量 UTF-8 解码辅助函数 `public func decodeUtf8Scalar(bytes: slice[u8], offset: usize) -> optional[tuple[u32, usize]]`，按 RFC 3629 校验边界、过长编码、代理码点和超过 `U+10FFFF` 的序列，合法时返回 `(标量值, 消耗字节数)`，否则返回无值结果。

## C 字符串

`std.core` 提供以下公开接口。短名通过[显式导入](../semantic/01-basic-concepts.md#basic-prelude-reserved)取得。

```ink
#[noncopyable]
public struct CString {
    private var buffer: mut_slice[u8];

    public func asPtr(&const self) -> *const u8 { /* ... */ }
    public func __move_assign__(&self, other: &Self) -> void { /* ... */ }
    public func __deinit__(&self) -> void { /* ... */ }
}

public func tryCString(s: &const string) -> optional[CString] { /* ... */ }
```

`tryCString` 检查 `s.bytes()`。若其中含有零字节，或加上一个终止字节后超过 [`allocBuffer[u8]` 的容量上限](../semantic/03-memory-and-ownership.md#mem-new-delete)，在分配前返回[无值](optional.md#可选值)。通过检查后的分配失败遵循该分配器的契约。

成功时，返回的 `CString` 独占一份只读缓冲区，内容为原串的 UTF-8 字节及末尾一个零字节，寿命独立于原串。空串也转换成功，缓冲区仅含一个零字节。例如 `tryCString("").hasValue()` 为 `true`，`tryCString("a\0b").hasValue()` 为 `false`。

`asPtr()` 借出非空首地址。调用方和 C 接口均不得改写或释放缓冲区。拥有者被[移出](../semantic/03-memory-and-ownership.md#mem-raii-move)、改写或销毁时，旧借用失效。移动后须从新拥有者重新取址。[移动赋值](../semantic/03-memory-and-ownership.md#mem-move-assign)交换双方持有的缓冲区，析构释放所持缓冲区。跨语言传参见 [`layout-repr-c`](../semantic/09-layout-and-ffi.md#layout-repr-c)。

下例假设 `cRead` 在返回前结束对缓冲区的访问。

```ink
from std.core import tryCString;

#[abi("C"), linkImport]
func cRead(p: *const u8) -> void;

func passText(s: &const string) -> bool {
    const text = tryCString(s);
    if (!text.hasValue()) { return false; }
    cRead(text.value().asPtr());
    return true;
}
```
