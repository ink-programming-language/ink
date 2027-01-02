# std.core 范围

## 范围类型

```ink
template[T: type]
public struct Range {
    public var start: T;
    public var end: T;

    comptime if (typeInfo(T).kind == TypeKind.Int || typeInfo(T).kind == TypeKind.UInt || T == char) ${
        // 从 start 开始，迭代到 end 之前。
        public func __iter__(&const self) -> std.core.RangeIterator[T] { /* ... */ }
        public func iter(&const self) -> std.core.Iter[T] { /* ... */ }
    }
}

template[T: type]
public struct RangeInclusive {
    public var start: T;
    public var end: T;

    comptime if (typeInfo(T).kind == TypeKind.Int || typeInfo(T).kind == TypeKind.UInt || T == char) ${
        // 从 start 到 end，包括两端。
        public func __iter__(&const self) -> std.core.RangeIterator[T] { /* ... */ }
        public func iter(&const self) -> std.core.Iter[T] { /* ... */ }
    }
}

template[T: type]
public struct RangeFrom {
    public var start: T;

    comptime if (typeInfo(T).kind == TypeKind.Int || typeInfo(T).kind == TypeKind.UInt || T == char) ${
        // 从 start 到 T 的最大值，包括最大值。
        public func __iter__(&const self) -> std.core.RangeIterator[T] { /* ... */ }
        public func iter(&const self) -> std.core.Iter[T] { /* ... */ }
    }
}

template[T: type]
public struct RangeTo {
    public var end: T;
}

template[T: type]
public struct RangeToInclusive {
    public var end: T;
}

public struct RangeFull {
    // 没有端点，无须比较，始终返回 true。
    template[T: type]
    public func __contains__(&const self, _: &const T) -> bool { /* ... */ }
}
```

`start` 是下界，`end` 是上界。范围表达式的构造见 [`type-builtin-range`](../semantic/02-types-and-conversions.md#type-builtin-range)，逐字段构造器见 [`init-default-synth`](../semantic/04-calls-and-lifecycle.md#init-default-synth)。

## 范围包含

有端点的范围通过[泛型扩展](../semantic/06-oop-and-interfaces.md#extend-methods)提供[成员包含方法](../semantic/05-expressions-and-flow.md#op-protocol-table)。[比较约束](../semantic/05-expressions-and-flow.md#op-comparison-query)在[筛选扩展](../semantic/07-generics.md#gen-two-phase)时检查，与方法体中的比较使用同一查找作用域。

```ink
template[T: type] where (hasLe(T) && hasLt(T))
extend Range[T] {
    // 返回 self.start <= x && x < self.end。
    public func __contains__(&const self, x: &const T) -> bool { /* ... */ }
}

template[T: type] where (hasLe(T))
extend RangeInclusive[T] {
    // 返回 self.start <= x && x <= self.end。
    public func __contains__(&const self, x: &const T) -> bool { /* ... */ }
}

template[T: type] where (hasLe(T))
extend RangeFrom[T] {
    // 返回 self.start <= x。
    public func __contains__(&const self, x: &const T) -> bool { /* ... */ }
}

template[T: type] where (hasLt(T))
extend RangeTo[T] {
    // 返回 x < self.end。
    public func __contains__(&const self, x: &const T) -> bool { /* ... */ }
}

template[T: type] where (hasLe(T))
extend RangeToInclusive[T] {
    // 返回 x <= self.end。
    public func __contains__(&const self, x: &const T) -> bool { /* ... */ }
}
```

[`RangeFull` 的查询方法](#范围类型)也接受不可拷贝和 [`IsNonMovable`](../semantic/03-memory-and-ownership.md#mem-raii-move) 的值。

## 范围迭代

[各范围的迭代入口](#范围类型)按[端点类型](../semantic/10-reflection.md#reflect-type-kind)提供。迭代器在创建时复制范围的端点，之后修改原范围不影响本次遍历。

```ink
template[T: type] where (typeInfo(T).kind == TypeKind.Int || typeInfo(T).kind == TypeKind.UInt || T == char)
public struct RangeIterator {
    // 按递增顺序逐个返回范围内的值。
    public func __next__(&self) -> optional[T] { /* ... */ }
}
```

倒置范围（`start > end`）不产出任何值。`RangeInclusive[T]` 和 `RangeFrom[T]` 产出最大值后结束，不回绕。整数的最大值为 [`T.MAX`](numeric.md#整数上下界)。`char` 的最大值为 `U+10FFFF`，步进时跳过 UTF-16 代理区 `U+D800..=U+DFFF`。按值迭代见 [`iter-for-in`](../semantic/05-expressions-and-flow.md#iter-for-in)，链式惰性迭代见 [`std.core.Iter`](core.md#惰性迭代流水线-iter)。
