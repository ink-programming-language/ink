# std.builtin.optional

## 可选值

`optional[T]` 的有值标志与载荷分开存储。无值与任何载荷都可区分，包括空指针和嵌套的无值对象。`T` 的取值范围见[联合体字段类型](../semantic/03-memory-and-ownership.md#mem-union-pod)，语言绑定见[可选值类型](../semantic/02-types-and-conversions.md#type-optional)，实现位于 [`src/std/builtin.ink`](../../src/std/builtin.ink)。

```ink
template[T: type]
union OptionalStorage {
    var empty: u8 = 0;
    var item: T;
}

template[T: type]
public struct optional {
    var storage: OptionalStorage[T];
    var engaged: bool;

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

    // 返回当前是否有值（isSome / isNone / isEmpty 为语义别名）。
    public func hasValue(&const self) -> bool { /* ... */ }
    public func isSome(&const self) -> bool { /* ... */ }
    public func isNone(&const self) -> bool { /* ... */ }
    public func isEmpty(&const self) -> bool { /* ... */ }

    // 返回载荷的只读或可写地址，无值时均返回 nullptr。
    public func asPtr(&const self) -> *const T { /* ... */ }
    public func asMutPtr(&self) -> *T { /* ... */ }

    // 只读或可写借用载荷。
    public func value(&const self) -> &const T { /* ... */ }
    public func valueMut(&self) -> &T { /* ... */ }

    comptime if (isMovable(T)) ${
        public func valueOr(self, fallback: T) -> T { /* ... */ }
        public func or(self, fallback: optional[T]) -> optional[T] { /* ... */ }
        public func replace(&self, value: T) -> optional[T] { /* ... */ }
        public func getOrInsert(&self, value: T) -> &T { /* ... */ }
        public func insert(&self, value: T) -> &T { /* ... */ }
    }

    comptime if (isCopyConstructible(T)) ${
        public func copiedOr(&const self, fallback: &const T) -> T { /* ... */ }
    }

    comptime if (hasEq(T)) ${
        public func contains(&const self, target: &const T) -> bool { /* ... */ }
        public func __eq__(&const self, other: &const Self) -> bool { /* ... */ }
    }

    // std.core 另经 `extend optional[T]` 提供 expect / expectMut 及函数式组合辅助：
    // valueOrElse, orElse, getOrInsertWith, inspect, okOr, okOrElse, zip,
    // map, mapOr, mapOrElse, mapOwned, andThen, andThenOwned, filter。

    public func reset(&self) -> void {
        if (self.engaged) {
            self.storage.item.__deinit__();
            _ = new[&self.storage.empty] u8(0);
            self.engaged = false;
        }
    }

    // 先调用 reset()，再就地构造新载荷，转为有值并返回其可写引用。
    template[Args: type...]
    public func emplace(&self, forward args: Args...) -> &T { /* ... */ }

    comptime if (isCopyConstructible(T)) ${
        // 保留有值或无值状态。有值时拷贝构造载荷。
        public func __copy__(&const self) -> Self { /* ... */ }
    }

    comptime if (isCopyConstructible(T) && isCopyAssignable(T)) ${
        public func __assign__(&self, other: &const Self) -> void {
            if (!other.hasValue()) {
                self.reset();
            } else {
                if (self.hasValue()) {
                    self.storage.item = other.storage.item;
                } else {
                    _ = new[std.builtin.addrOf(self.storage.item)] T(other.storage.item);
                    self.engaged = true;
                }
            }
        }
    }

    comptime if (isMovable(T) && isMoveAssignable(T)) ${
        public func __move_assign__(&self, other: &Self) -> void {
            if (!other.hasValue()) {
                self.reset();
            } else {
                if (self.hasValue()) {
                    self.storage.item = other.take();
                } else {
                    _ = new[std.builtin.addrOf(self.storage.item)] T(other.take());
                    self.engaged = true;
                }
            }
        }
    }

    // 析构时调用 reset()。
    public func __deinit__(&self) -> void { /* ... */ }
}
```

- 无值时调用 `value()` 或 `take()` 按 [`checkCast` 的失败语义](../semantic/02-types-and-conversions.md#conv-checkcast)处理。循环如何读取可选结果见[按值迭代](../semantic/05-expressions-and-flow.md#iter-for-in)。
- 若 `emplace` 的[转发实参](../semantic/04-calls-and-lifecycle.md#call-param-forward)借用了旧载荷，[构造新载荷](../semantic/03-memory-and-ownership.md#mem-new-delete)时该借用已[失效](../semantic/03-memory-and-ownership.md#escape-lifetime)。
- 条件声明使用的查询和本类型声明 `__deinit__` 后的合成资格见[移动能力](../semantic/03-memory-and-ownership.md#mem-raii-move)和[拷贝与赋值协议](../semantic/03-memory-and-ownership.md#mem-copy-protocol)。协议选择和回退见[普通赋值](../semantic/03-memory-and-ownership.md#mem-raii-assign)与[移动赋值](../semantic/03-memory-and-ownership.md#mem-move-assign)。
- `engaged` 记录 [`OptionalStorage` 的活跃字段](../semantic/03-memory-and-ownership.md#mem-union-pod)。两侧都有值时，[拷贝赋值](../semantic/03-memory-and-ownership.md#mem-copy-assign)和移动赋值保留目标载荷对象的寿命。

```ink
func updatePayload() -> i32 {
    var dst = optional[i32](1);
    const p = dst.asPtr();
    const src = optional[i32](2);
    dst = move(src);
    return *p;  // 2，原载荷仍存活
}
```
