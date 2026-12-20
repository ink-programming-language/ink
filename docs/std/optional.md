# std.builtin.optional

## 可选值

以下接口摘自 [`src/std/builtin.ink`](../../src/std/builtin.ink)。`optional[T]` 的有值标志与载荷分开存储。无值与任何载荷都可区分，包括空指针和嵌套的无值对象。`T` 的取值范围见[联合体字段类型](../semantic/03-memory-and-ownership.md#mem-union-pod)，语言绑定见[可选值类型](../semantic/02-types-and-conversions.md#type-optional)。

```ink
template[T: type]
union OptionalStorage {
    var empty: u8 = 0;
    var item: T;
}

// 阻止 optional 在条件声明缺失时合成相应的逐字段拷贝或赋值。
#[noncopyable]
struct OptionalState {
    var engaged: bool;
}

template[T: type]
public struct optional {
    var storage: OptionalStorage[T];
    var state: OptionalState;

    // 构造无值对象。
    public func __construct__(&self) -> void { /* ... */ }

    comptime if (isMovable(T)) ${
        // 移入按值形参 item，构造有值对象。
        public func __construct__(&self, item: T) -> void { /* ... */ }

        // 移出完整载荷并转为无值，T 为可继承的类时也适用。
        public func take(&self) -> T { /* ... */ }
    } else ${
        comptime if (isCopyConstructible(T)) ${
            // 从 item 拷贝构造载荷。
            public func __construct__(&self, item: &const T) -> void { /* ... */ }
        }
    }

    // 返回当前是否有值。
    public func hasValue(&const self) -> bool { /* ... */ }

    // 返回载荷的只读或可写地址，无值时均返回 nullptr。
    public func asPtr(&const self) -> *const T { /* ... */ }
    public func asMutPtr(&self) -> *T { /* ... */ }

    // 只读借用载荷。
    public func value(&const self) -> &const T { /* ... */ }

    // 销毁已有载荷，转为无值。无值时不执行操作。
    public func reset(&self) -> void { /* ... */ }

    // 先调用 reset()，再就地构造新载荷，转为有值并返回其可写引用。
    template[Args: type...]
    public func emplace(&self, forward args: Args...) -> &T { /* ... */ }

    comptime if (isCopyConstructible(T)) ${
        // 保留有值或无值状态。有值时拷贝构造载荷。
        public func __copy__(&const self) -> Self { /* ... */ }
    }

    comptime if (isCopyConstructible(T) && isCopyAssignable(T)) ${
        // other 无值时调用 reset()。否则，目标有值时对载荷拷贝赋值，目标无值时拷贝构造载荷并转为有值。
        public func __assign__(&self, other: &const Self) -> void { /* ... */ }
    }

    // 析构时调用 reset()。
    func __deinit__(&self) -> void { /* ... */ }
}
```

- 无值时调用 `value()` 或 `take()` 按 [`checkCast` 的失败语义](../semantic/02-types-and-conversions.md#conv-checkcast)处理。循环如何读取可选结果见[按值迭代](../semantic/05-expressions-and-flow.md#iter-for-in)。
- 若 `emplace` 的[转发实参](../semantic/04-calls-and-lifecycle.md#call-param-forward)借用了旧载荷，[构造新载荷](../semantic/03-memory-and-ownership.md#mem-new-delete)时该借用已[失效](../semantic/03-memory-and-ownership.md#escape-lifetime)。
- 条件声明使用的查询见[移动能力](../semantic/03-memory-and-ownership.md#mem-raii-move)和[拷贝能力](../semantic/03-memory-and-ownership.md#mem-copy-protocol)。
