# std.builtin 切片与字符串

## 基础类型

`std.builtin` 定义[两种切片](#切片)和[字符串](string.md#字节视图)。这三个结构体的主定义方法在[编译期](../semantic/08-comptime-and-metaprog.md#ct-materialize)与运行期使用同一份 Ink 函数体。内置类型身份、字段可见性与构造限制见[内置类型声明](../semantic/02-types-and-conversions.md#type-builtin-representation)，字段与槽位的对应关系见 [ABI 布局](../semantic/09-layout-and-ffi.md#layout-pointer-abi)。

## 切片

```ink
template[T: type]
public struct slice {
    private var data: *const T;
    private var count: usize;

    // 返回当前视图中的元素数。
    public func len(&const self) -> usize { /* ... */ }

    // 返回只读首地址。
    public func asPtr(self) -> *const T { /* ... */ }
}

template[T: type]
public struct mut_slice {
    private var data: *T;
    private var count: usize;

    public func len(&const self) -> usize { /* ... */ }
    public func asPtr(self) -> *const T { /* ... */ }

    // 返回可写首地址。
    public func asMutPtr(self) -> *T { /* ... */ }
}
```

两种切片的同名方法语义相同。`asPtr` 和 `asMutPtr` 都不读取元素，可用于 [`allocBuffer`](../semantic/03-memory-and-ownership.md#mem-new-delete) 返回的未初始化存储。对[空切片](../semantic/09-layout-and-ffi.md#layout-pointer-abi)，两者均返回 `nullptr`。内置静态方法 `fromRawParts` 和纯编译期元素的取址限制见[切片类型](../semantic/02-types-and-conversions.md#type-builtin-compound)。
