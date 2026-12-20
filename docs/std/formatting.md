# std.core 的 `toString()`

## 文本格式化

`std.core` 仅为下列标量和[字符串](string.md#字符串扩展)提供 `toString()`。运行期和编译期的结果相同，不受区域设置影响。显式调用与字符串拼接的关系见 [`op-builtin-eq-string`](../semantic/05-expressions-and-flow.md#op-builtin-eq-string)。

```ink
comptime for (T in (i8, i16, i32, i64, isize, u8, u16, u32, u64, usize)) ${
    extend T {
        // 十进制 ASCII。负数以 - 开头，无正号、前导零或分隔符。零写作 "0"。
        public func toString(&const self) -> string { /* ... */ }
    }
}

extend bool {
    // 返回 "true" 或 "false"。
    public func toString(&const self) -> string { /* ... */ }
}

extend char {
    // 返回单个 Unicode 标量的 UTF-8 编码。
    public func toString(&const self) -> string { /* ... */ }
}
```

整数扩展按[编译期循环](../semantic/08-comptime-and-metaprog.md#ct-for)逐个类型展开。

### 浮点数格式

```ink
extend f32 {
    public func toString(&const self) -> string { /* ... */ }
}

extend f64 {
    public func toString(&const self) -> string { /* ... */ }
}
```

`NaN` 输出 `"NaN"`。正负无穷分别输出 `"inf"`、`"-inf"`，正负零分别输出 `"0.0"`、`"-0.0"`。

非零有限值 `x` 保留符号，输出能无损往返的最短十进制表示。候选的绝对值写成 `m × 10^e`，其中 `m` 是末位非零的正整数，`e` 是整数。带符号的候选从十进制[直接舍入](../semantic/02-types-and-conversions.md#conv-implicit-literal)到 `x` 的原类型后须恢复相同位模式。

先选 `m` 的十进制位数最少的候选。若有多个，选与 `x` 的精确数学值距离最近的一个。若仍有两个等距候选，取 `m` 为偶数的一个。

记法由原值决定，只补记法所需的零，补的零不计入有效位数。

- `1e-4 <= |x| < 1e16` 时用定点表示，整数值保留一位小数，如 `"1.0"`。
- 其余非零有限值用科学记数法，小数点放在首位有效数字之后，只有一位有效数字时省略小数点。指数以小写 `e` 引出，无正号和前导零，如 `"1e-5"`、`"1.5e20"`。
