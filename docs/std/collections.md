# 标准库集合

## 集合类型

[`List[T]`](#列表) 连续存储有序元素，[`Map[K, V]`](#映射) 按键保存值，[`Set[T]`](#元素集合) 按[成员查询](#成员查询)的匹配结果去重。三者各自独占存储，支持[移动](../semantic/03-memory-and-ownership.md#mem-raii-move)。拷贝限制见 [`#[noncopyable]`](../semantic/03-memory-and-ownership.md#mem-copy-protocol)。使用这些类型时按[模块导入规则](../semantic/01-basic-concepts.md#basic-module-path)引入。

## 通用接口

- `__construct__` 创建容量为零的空集合。`withCapacity` 创建至少能容纳 `capacity` 项的空集合。
- `len` 返回当前项数。映射的一个键值对计一项。`isEmpty` 等价于 `self.len() == 0`。
- `capacity` 返回无需扩容即可容纳的总项数。`reserve(additional)` 将容量增至至少 `self.len() + additional` 项，容量足够时不做操作。插入新项时按需自动扩容。容量超限或分配失败的处理同 [`allocBuffer`](../semantic/03-memory-and-ownership.md#mem-new-delete)。
- `clear` 销毁所有项并保留容量。`__deinit__` 销毁剩余项并释放存储。
- [移动赋值](../semantic/03-memory-and-ownership.md#mem-move-assign)先销毁目标的旧项并释放旧存储，再接管 `other` 的存储、容量、项数和迭代顺序。`other` 恢复为容量为零的空集合。此操作不逐项赋值。
- `clear`、`__deinit__` 与移动赋值清理旧目标时，按操作开始时的内容确定销毁顺序。`List` 从最大下标到零，`Map` 和 `Set` 按当前[迭代](#迭代)顺序的逆序。每个映射条目先销毁值再销毁键。已经移除并交付的值不再由集合清理。

重新分配存储、增删项或清空集合会使已有的元素借用、切片和迭代器失效。仅替换映射中的值时，指向旧值的借用失效。借用的有效期见 [`escape-lifetime`](../semantic/03-memory-and-ownership.md#escape-lifetime)。

## 列表

连续存储中的元素搬出见 [`mem-buffer-take`](../semantic/03-memory-and-ownership.md#mem-buffer-take)。

```ink
template[T: type] where (isMovable(T))
#[noncopyable]
public struct List {
    public func __construct__(&self) -> void { /* ... */ }
    public func __move_assign__(&self, other: &Self) -> void { /* ... */ }
    public static func withCapacity(capacity: usize) -> Self { /* ... */ }
    public func len(&const self) -> usize { /* ... */ }
    public func isEmpty(&const self) -> bool { /* ... */ }
    public func capacity(&const self) -> usize { /* ... */ }
    public func reserve(&self, additional: usize) -> void { /* ... */ }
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

    comptime if (!typeInfo(T).isComptimeOnly) ${
        comptime if (isCopyConstructible(T)) ${
            public func iter(&const self) -> std.core.Iter[T] { /* ... */ }
        }
        public func iterRef(&const self) -> std.core.Iter[*const T] { /* ... */ }
        public func iterMut(&self) -> std.core.Iter[*T] { /* ... */ }
        public func intoIter(self) -> std.core.Iter[T] { /* ... */ }
        public func stableSortBy(&self, cmp: func(&const T, &const T) -> Ordering) -> void { /* ... */ }
    }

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
    public func __move_assign__(&self, other: &Self) -> void { /* ... */ }
    public static func withCapacity(capacity: usize) -> Self { /* ... */ }
    public static func withHashKeys(k0: u64, k1: u64, capacity: usize = 0) -> Self { /* ... */ }
    public static func withRandomState(capacity: usize = 0) -> Self { /* ... */ }
    public func len(&const self) -> usize { /* ... */ }
    public func isEmpty(&const self) -> bool { /* ... */ }
    public func capacity(&const self) -> usize { /* ... */ }
    public func reserve(&self, additional: usize) -> void { /* ... */ }
    public func clear(&self) -> void { /* ... */ }
    public func __deinit__(&self) -> void { /* ... */ }

    // 两个方法都借用匹配键对应的值，未命中时返回 nullptr。
    public func get(&const self, key: &const K) -> *const V { /* ... */ }
    public func getMut(&self, key: &const K) -> *V { /* ... */ }

    // 未命中时移入键值对并返回无值。命中时保留原键，移出旧值作为返回载荷，再移入新值，无须对 V 赋值。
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
    public func __iter_ref__(&const self) -> MapRefIterator[K, V] { /* ... */ }
    public func __iter_mut__(&self) -> MapMutIterator[K, V] { /* ... */ }

    comptime if (!typeInfo(K).isComptimeOnly && !typeInfo(V).isComptimeOnly) ${
        comptime if (isCopyConstructible(K) && isCopyConstructible(V)) ${
            public func iter(&const self) -> std.core.Iter[tuple[K, V]] { /* ... */ }
        }
        public func iterRef(&const self) -> std.core.Iter[*const MapEntry[K, V]] { /* ... */ }
        public func iterMut(&self) -> std.core.Iter[*MapEntry[K, V]] { /* ... */ }
        comptime if (isCopyConstructible(K)) ${
            public func keysIter(&const self) -> std.core.Iter[K] { /* ... */ }
        }
        comptime if (isCopyConstructible(V)) ${
            public func valuesIter(&const self) -> std.core.Iter[V] { /* ... */ }
        }
        public func keysIterRef(&const self) -> std.core.Iter[*const K] { /* ... */ }
        public func valuesIterRef(&const self) -> std.core.Iter[*const V] { /* ... */ }
        public func intoIter(self) -> std.core.Iter[tuple[K, V]] { /* ... */ }
    }

    public static func __map_builder__(capacity: usize) -> Self { /* ... */ }
    public func __map_insert__(&self, key: K, value: V) -> void { /* ... */ }
    public func __map_finish__(&self) -> Self { /* ... */ }
}
```

若 `V` 为指针类型且键对应的值是 `nullptr`，`get` 仍返回存放该指针的槽位地址，`remove` 返回[含空指针的可选值](optional.md#可选值)。默认构造与 `withCapacity` 使用确定性 SipHash-1-3 密钥以便支持编译期求值；对不可信运行期输入可使用 `withRandomState`（基于 128 位 OS 熵）或 `withHashKeys` 启用随机化或自定义密钥。

## 元素集合

```ink
template[T: type] where (isMovable(T) && hasEq(T))
#[noncopyable]
public struct Set {
    public func __construct__(&self) -> void { /* ... */ }
    public func __move_assign__(&self, other: &Self) -> void { /* ... */ }
    public static func withCapacity(capacity: usize) -> Self { /* ... */ }
    public static func withHashKeys(k0: u64, k1: u64, capacity: usize = 0) -> Self { /* ... */ }
    public static func withRandomState(capacity: usize = 0) -> Self { /* ... */ }
    public func len(&const self) -> usize { /* ... */ }
    public func isEmpty(&const self) -> bool { /* ... */ }
    public func capacity(&const self) -> usize { /* ... */ }
    public func reserve(&self, additional: usize) -> void { /* ... */ }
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
    public func __iter_ref__(&const self) -> SetRefIterator[T] { /* ... */ }

    comptime if (!typeInfo(T).isComptimeOnly) ${
        comptime if (isCopyConstructible(T)) ${
            public func iter(&const self) -> std.core.Iter[T] { /* ... */ }
        }
        public func iterRef(&const self) -> std.core.Iter[*const T] { /* ... */ }
        public func intoIter(self) -> std.core.Iter[T] { /* ... */ }
    }

    public static func __list_builder__(capacity: usize) -> Self { /* ... */ }
    public func __list_push__(&self, value: T) -> void { /* ... */ }
    public func __list_finish__(&self) -> Self { /* ... */ }
}
```

## 成员查询

[`__contains__`](../semantic/05-expressions-and-flow.md#op-protocol-table) 返回是否命中。`List` 的查询等价于对[切片](core.md#成员包含)执行 `item in self.asSlice()`。`Map.containsValue` 按[迭代顺序](#迭代)查找首个满足 `stored == query` 的值。

查询 `Map` 的键或 `Set` 的元素时，结果以[迭代](#迭代)顺序中的首个等价项为准。对这两种键匹配，不保证实际比较次数或比较顺序。查找、插入和移除使用同一键等价关系。

- 键类型为 `f32` 或 `f64` 时，所有 `NaN` 归为同一等价类，无论符号或载荷。其余值按[浮点相等](../semantic/02-types-and-conversions.md#arith-float)匹配，包括正零和负零。归一只用于键匹配，不改写已存键的位模式。
- 其他键用 `stored == query` 匹配。自定义键须保证比较自反、对称、可传递，且键存放期间等价关系稳定。[`hasEq`](../semantic/05-expressions-and-flow.md#op-comparison-query) 只检查比较表达式是否合法。使用散列定位时，等价键须有相同散列值。

例如，`m: Map[i32, i32]` 只含 `[1: 2]` 时，`2 in m` 为 `false`，`m.containsValue(2)` 为 `true`。

下例假设已导入集合类型与[浮点扩展](numeric.md#浮点常量与位模式)，在运行期构造两个载荷不同的 `NaN`。

```ink
const x = f64.fromBits(0x7FF8000000000001);
const y = f64.fromBits(0x7FF8000000000002);
var s: Set[f64] = [];
_ = s.insert(x);              // true
_ = s.insert(x);              // false
_ = s.insert(y);              // false，仍只有一项
_ = f64.NAN in s;             // true
_ = s.remove(y);              // true，集合为空
_ = s.insert(0.0);            // true
_ = s.insert(-0.0);           // false

var m: Map[f64, i32] = [:];
_ = m.insert(x, 1);
const old = m.insert(y, 2);   // old.value() 为 1，保留键 x
const last = m.remove(x);     // last.value() 为 2，映射为空
const items: List[f64] = [x];
_ = x in items;               // false
```

## 迭代

`List` 的按值迭代和只读引用迭代借用 `asSlice()`，可写引用迭代借用 `asMutSlice()`。取项见[切片迭代器](core.md#数组与切片迭代)。

`Map` 和 `Set` 的迭代器借用源集合，记录当前位置，按首次插入顺序[按值迭代](../semantic/05-expressions-and-flow.md#iter-for-in)。替换值不改变位置，移除后重新插入的项排在末尾。取项所需的拷贝能力见 [`isCopyConstructible`](../semantic/03-memory-and-ownership.md#mem-copy-protocol)。各容器的 `iter`、`iterRef`、`iterMut`、`keysIter`/`valuesIter` 及 `intoIter` 返回 [`std.core.Iter`](core.md#惰性迭代流水线-iter)：借用型入口与对应迭代器遵守相同的失效契约，消费型 `intoIter(self)` 接管容器所有权并在迭代器提前销毁时自动析构剩余元素。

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
- `Map.__map_insert__` 调用 [`insert`](#映射)，丢弃返回值。例如 `const m: Map[i32, i32] = [1: 2, 1: 3];` 中键 `1` 的最终值为 `3`。

## 扩展集合

除上述三种核心容器外，`std.collections` 还为 `List`（`first`/`last`、`swapRemove`、`swapAt`、`reverse`、`sort`/`stableSort`/`sortBy`/`stableSortBy`/`dedup`、`extendFromSlice`、`extendFromIter`、`retain`、`clone`）、`Map`（`entry` 与 `MapEntryHandle[K, V]`、`getOrInsert`/`getOrInsertWith`、`keys`/`values`、`extendFromIter`、`retain`、`clone`）、`Set`（`contains`、`isSubsetOf`/`isSupersetOf`/`isDisjoint`/`unionWith`/`intersectionWith`/`differenceWith`/`symmetricDifferenceWith`、`extendFromIter`、`retain`、`clone`）补充了常用操作（各容器 `clone` 对支持拷贝或 `.clone()` 的元素执行深拷贝），并提供以下数据结构与适配器（`BitSet.clear()` 清零全部位而保留 `len()`）：

```ink
// 反转比较序适配器与最小堆别名
template[T: type] where (hasLt(T))
public struct Reverse {
    public var value: T;
    public func intoInner(self) -> T { /* ... */ }
}

template[T: type] where (isMovable(T) && hasLt(T)) #[noncopyable]
public struct MinHeap { /* withCapacity, len, isEmpty, capacity, reserve, shrinkToFit, clear, peek, push, pop */ }

// 双端环形队列
template[T: type] where (isMovable(T)) #[noncopyable]
public struct Deque {
    /* withCapacity, len, isEmpty, capacity, reserve, shrinkToFit, truncate, clear,
       pushFront, pushBack, popFront, popBack, get, getMut, front, back, __getitem__,
       __contains__, retain, extendFromIter, clone,
       __iter__, __iter_ref__, __iter_mut__, iter, iterRef, iterMut, intoIter,
       __list_builder__, __list_push__, __list_finish__ */
}

// 最大二叉堆优先队列
template[T: type] where (isMovable(T) && hasLt(T)) #[noncopyable]
public struct BinaryHeap {
    /* withCapacity, fromList, len, isEmpty, capacity, reserve, shrinkToFit, clear,
       peek, push, pop, intoSortedList, extendFromIter, clone,
       __iter__, __iter_ref__, iter, iterRef, intoIter,
       __list_builder__, __list_push__, __list_finish__ */
}

// 有序 B-Tree 映射条目、条目句柄与映射/集合
template[K: type, V: type]
public struct BTreeEntry {
    public func key(&const self) -> &const K { /* ... */ }
    public func value(&const self) -> &const V { /* ... */ }
    public func valueMut(&self) -> &V { /* ... */ }
}

template[K: type, V: type] where (isMovable(K) && isMovable(V) && hasLt(K)) #[noncopyable]
public struct BTreeMap {
    /* len, isEmpty, clear, get, getMut, insert, remove, contains, __contains__,
       getOrInsert, getOrInsertWith, entry -> BTreeEntryHandle[K, V],
       firstKey, lastKey, firstEntry, lastEntry, popFirst, popLast,
       lowerBound, upperBound, range, rangeRef, keys, values, retain, extendFromIter, clone,
       __iter__, __iter_ref__ (*const BTreeEntry[K, V]), __iter_mut__ (*BTreeEntry[K, V]),
       iter, iterRef, iterMut, keysIter, valuesIter, keysIterRef, valuesIterRef, intoIter,
       __map_builder__, __map_insert__, __map_finish__ */
}

template[T: type] where (isMovable(T) && hasLt(T)) #[noncopyable]
public struct BTreeSet {
    /* len, isEmpty, clear, insert, remove, contains, __contains__,
       first, last, popFirst, popLast, lowerBound, upperBound, range,
       isSubsetOf, isSupersetOf, isDisjoint, unionWith, intersectionWith, differenceWith, symmetricDifferenceWith,
       toSortedList, retain, extendFromIter, clone,
       __iter__, __iter_ref__, iter, iterRef, intoIter,
       __list_builder__, __list_push__, __list_finish__ */
}

// 动态紧凑位向量（实现 Display, Debug）
#[noncopyable]
public struct BitSet : Display, Debug {
    /* withBits, len, isEmpty, isAllZero, any, none, clear, shrinkToFit,
       set, clearBit, toggle, test, countOnes, firstSet, nextSet,
       unionAssign, intersectAssign, differenceAssign, xorAssign, clone,
       __iter__, iter */
}
```
