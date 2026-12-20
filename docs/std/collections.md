# 标准库集合

## 集合类型

[`List[T]`](#列表) 连续存储有序元素，[`Map[K, V]`](#映射) 按键保存值，[`Set[T]`](#元素集合) 按[成员查询](#成员查询)的匹配结果去重。三者各自独占存储，支持[移动](../semantic/03-memory-and-ownership.md#mem-raii-move)。拷贝限制见 [`#[noncopyable]`](../semantic/03-memory-and-ownership.md#mem-copy-protocol)。`Map` 的名称绑定见[预声明清单](../semantic/01-basic-concepts.md#basic-prelude-reserved)。

## 通用接口

- `__construct__` 创建容量为零的空集合。`withCapacity` 创建至少能容纳 `capacity` 项的空集合。
- `len` 返回当前项数。映射的一个键值对计一项。`isEmpty` 等价于 `self.len() == 0`。
- `capacity` 返回无需扩容即可容纳的总项数。`reserve` 将容量增至至少指定的项数，容量足够时不做操作。插入新项时按需自动扩容。容量超限或分配失败的处理同 [`allocBuffer`](../semantic/03-memory-and-ownership.md#mem-new-delete)。
- `clear` 销毁所有项并保留容量。`__deinit__` 销毁剩余项并释放存储。

重新分配存储、增删项或清空集合会使已有的元素借用、切片和迭代器失效。仅替换映射中的值时，指向旧值的借用失效。借用的有效期见 [`escape-lifetime`](../semantic/03-memory-and-ownership.md#escape-lifetime)。

## 列表

```ink
template[T: type] where (isMovable(T))
#[noncopyable]
public struct List {
    public func __construct__(&self) -> void { /* ... */ }
    public static func withCapacity(capacity: usize) -> Self { /* ... */ }
    public func len(&const self) -> usize { /* ... */ }
    public func isEmpty(&const self) -> bool { /* ... */ }
    public func capacity(&const self) -> usize { /* ... */ }
    public func reserve(&self, capacity: usize) -> void { /* ... */ }
    public func clear(&self) -> void { /* ... */ }
    public func __deinit__(&self) -> void { /* ... */ }

    // 借用整个列表。
    public func asSlice(&const self) -> slice[T] { /* ... */ }
    public func asMutSlice(&self) -> mut_slice[T] { /* ... */ }

    // 借用下标 i 处的元素。
    public func __getitem__(&const self, i: usize) -> &const T { /* ... */ }
    public func __getitem__(&self, i: usize) -> &T { /* ... */ }

    // 将 value 移入末尾。
    public func push(&self, value: T) -> void { /* ... */ }

    // 在下标 i 处插入 value，后续元素右移。
    public func insert(&self, i: usize, value: T) -> void { /* ... */ }

    // 移除并返回末项。列表为空时返回无值。
    public func pop(&self) -> optional[T] { /* ... */ }

    // 移除并返回下标 i 处的元素，后续元素左移。
    public func remove(&self, i: usize) -> T { /* ... */ }

    comptime if (hasEq(T)) ${
        public func __contains__(&const self, item: &const T) -> bool { /* ... */ }
    }

    comptime if (isCopyConstructible(T)) ${
        public func __iter__(&const self) -> std.core.SliceIterator[T] { /* ... */ }
    }
    public func __iter_ref__(&const self) -> std.core.SliceRefIterator[T] { /* ... */ }
    public func __iter_mut__(&self) -> std.core.SliceMutIterator[T] { /* ... */ }

    public static func __list_builder__(capacity: usize) -> Self { /* ... */ }
    public func __list_push__(&self, value: T) -> void { /* ... */ }
    public func __list_finish__(&self) -> Self { /* ... */ }
}
```

[下标访问](../semantic/05-expressions-and-flow.md#op-index-protocol)和 `remove` 要求 `i < self.len()`，`insert` 还接受 `i == self.len()`。越界处理同[切片单元素下标](../semantic/05-expressions-and-flow.md#op-indexing-slicing)。

## 映射

```ink
template[K: type, V: type] where (isMovable(K) && isMovable(V) && hasEq(K))
#[noncopyable]
public struct Map {
    public func __construct__(&self) -> void { /* ... */ }
    public static func withCapacity(capacity: usize) -> Self { /* ... */ }
    public func len(&const self) -> usize { /* ... */ }
    public func isEmpty(&const self) -> bool { /* ... */ }
    public func capacity(&const self) -> usize { /* ... */ }
    public func reserve(&self, capacity: usize) -> void { /* ... */ }
    public func clear(&self) -> void { /* ... */ }
    public func __deinit__(&self) -> void { /* ... */ }

    // 两个方法都借用匹配键对应的值，未命中时返回 nullptr。
    public func get(&const self, key: &const K) -> *const V { /* ... */ }
    public func getMut(&self, key: &const K) -> *V { /* ... */ }

    // 未命中时移入键值对并返回无值。命中时保留原键，替换值并返回旧值。
    public func insert(&self, key: K, value: V) -> optional[V] { /* ... */ }

    // 移除键值对，销毁键并返回原值。未命中时返回无值。
    public func remove(&self, key: &const K) -> optional[V] { /* ... */ }

    // 只查键，即使 K 和 V 是同一类型。
    public func __contains__(&const self, key: &const K) -> bool { /* ... */ }

    comptime if (hasEq(V)) ${
        // 查询是否存在匹配的值。
        public func containsValue(&const self, value: &const V) -> bool { /* ... */ }
    }

    comptime if (isCopyConstructible(K) && isCopyConstructible(V)) ${
        public func __iter__(&const self) -> MapIterator[K, V] { /* ... */ }
    }

    public static func __map_builder__(capacity: usize) -> Self { /* ... */ }
    public func __map_insert__(&self, key: K, value: V) -> void { /* ... */ }
    public func __map_finish__(&self) -> Self { /* ... */ }
}
```

若 `V` 为指针类型且键对应的值是 `nullptr`，`get` 仍返回存放该指针的槽位地址，`remove` 返回[含空指针的可选值](optional.md#可选值)。

## 元素集合

```ink
template[T: type] where (isMovable(T) && hasEq(T))
#[noncopyable]
public struct Set {
    public func __construct__(&self) -> void { /* ... */ }
    public static func withCapacity(capacity: usize) -> Self { /* ... */ }
    public func len(&const self) -> usize { /* ... */ }
    public func isEmpty(&const self) -> bool { /* ... */ }
    public func capacity(&const self) -> usize { /* ... */ }
    public func reserve(&self, capacity: usize) -> void { /* ... */ }
    public func clear(&self) -> void { /* ... */ }
    public func __deinit__(&self) -> void { /* ... */ }

    // 移入新元素并返回 true。已有匹配元素时保留原元素，返回 false。
    public func insert(&self, item: T) -> bool { /* ... */ }

    // 移除并销毁匹配元素，返回是否移除了元素。
    public func remove(&self, item: &const T) -> bool { /* ... */ }

    public func __contains__(&const self, item: &const T) -> bool { /* ... */ }

    comptime if (isCopyConstructible(T)) ${
        public func __iter__(&const self) -> SetIterator[T] { /* ... */ }
    }

    public static func __list_builder__(capacity: usize) -> Self { /* ... */ }
    public func __list_push__(&self, value: T) -> void { /* ... */ }
    public func __list_finish__(&self) -> Self { /* ... */ }
}
```

## 成员查询

[`__contains__`](../semantic/05-expressions-and-flow.md#op-protocol-table) 返回是否命中。`List` 的查询等价于对[切片](core.md#成员包含)执行 `item in self.asSlice()`。`Map` 和 `Set` 按[迭代顺序](#迭代)取首个满足 `stored == query` 的项。查找、插入和移除使用同一匹配方式。比较能力见 [`hasEq`](../semantic/05-expressions-and-flow.md#op-comparison-query)。

例如，`m: Map[i32, i32]` 只含 `[1: 2]` 时，`2 in m` 为 `false`，`m.containsValue(2)` 为 `true`。

## 迭代

`List` 的按值迭代和只读引用迭代借用 `asSlice()`，可写引用迭代借用 `asMutSlice()`。取项见[切片迭代器](core.md#数组与切片迭代)。

`Map` 和 `Set` 的迭代器借用源集合，记录当前位置，按首次插入顺序[按值迭代](../semantic/05-expressions-and-flow.md#iter-for-in)。替换值不改变位置，移除后重新插入的项排在末尾。取项所需的拷贝能力见 [`isCopyConstructible`](../semantic/03-memory-and-ownership.md#mem-copy-protocol)。

```ink
template[K: type, V: type] where (isCopyConstructible(K) && isCopyConstructible(V))
public struct MapIterator {
    // 拷贝当前键和值，按此顺序组成二元组。
    public func __next__(&self) -> optional[tuple[K, V]] { /* ... */ }
}

template[T: type] where (isCopyConstructible(T))
public struct SetIterator {
    // 拷贝当前元素。
    public func __next__(&self) -> optional[T] { /* ... */ }
}
```

## 字面量构造

三种集合均以自身作为[集合字面量协议](../semantic/05-expressions-and-flow.md#op-collection-literal)的构造器。构造入口等价于 `Self.withCapacity(capacity)`。完成方法移交结果，将构造器恢复为空集合。

- `List.__list_push__` 调用 [`push`](#列表)。
- `Set.__list_push__` 调用 [`insert`](#元素集合)，丢弃返回值。
- `Map.__map_insert__` 调用 [`insert`](#映射)，丢弃返回值。例如 `[1: 2, 1: 3]` 中键 `1` 的最终值为 `3`。
