# std.iter

## 同步生成器

```ink
template[T: type]
#[noncopyable]
public struct Generator {
    private var frame: *u8;
    private var dispatch: *const u8;
    private func __construct__(&self, frame: *u8, dispatch: *const u8) -> void { /* ... */ }
    public func next(&self) -> optional[T] { /* ... */ }
    public func items(&self) -> GeneratorItems[T] { /* ... */ }
    public func __move_assign__(&self, other: &Self) -> void { /* ... */ }
    public func __deinit__(&self) -> void { /* ... */ }
}
```

两种[生成器](../semantic/11-coroutines-and-async.md#async-generators)均以可移动、不可拷贝的[句柄](../semantic/09-layout-and-ffi.md#layout-task)独占一个游标。移动延续原进度。销毁句柄按[生成器退出规则](../semantic/11-coroutines-and-async.md#async-yield)释放帧。`next()` 同步推进至取得一个有值的 [`optional[T]`](optional.md#可选值) 或耗尽。耗尽后每次取项均返回无值。重入正在取项的游标触发运行期陷阱。

## 同步迭代适配器

```ink
template[T: type]
public func consume(source: Generator[T]) -> OwnedItems[T] { /* ... */ }

template[T: type]
#[noncopyable]
public struct OwnedItems {
    #[mutable]
    private var source: Generator[T];
    public func __iter__(&const self) -> GeneratorIterator[T] { /* ... */ }
}

template[T: type]
public struct GeneratorItems {
    private const source: &Generator[T];
    public func __iter__(&const self) -> GeneratorIterator[T] { /* ... */ }
}

template[T: type]
public struct GeneratorIterator {
    private const source: &Generator[T];
    public func __next__(&self) -> optional[T] { /* ... */ }
}
```

`Generator[T]` 自身不提供 `__iter__`。按[普通按值迭代](../semantic/05-expressions-and-flow.md#iter-for-in)使用以下两种源。

- `consume` 接管生成器。`OwnedItems` 从[内部可变字段](../semantic/03-memory-and-ownership.md#place-const-value)取得可写借用，直接作循环源的临时适配器在退出循环时销毁生成器。
- `g.items()` 借用 `g`，提前退出只结束本轮遍历。再次取项继续原进度。两个适配器产生的迭代器都只借用源中的游标，`__next__` 在该游标上调用 [`next`](#同步生成器)。重复取得迭代器不复制或重置状态，源的[借用目标](../semantic/03-memory-and-ownership.md#escape-lifetime)须在访问时有效。

```ink
from std.iter import Generator, consume;

generator func pair() -> Generator[i32] {
    yield 4;
    yield 5;
}

func example() -> i32 {
    var g = pair();
    for (x in g.items()) { break; }  // 取走 4
    var last = g.next();
    for (x in consume(move(g))) {}   // 已耗尽，退出时释放
    return last.take();               // 5
}
```

## 异步生成器

```ink
from std.task import Task;

template[T: type]
#[noncopyable]
public struct AsyncGenerator {
    private var frame: *u8;
    private var dispatch: *const u8;
    private func __construct__(&self, frame: *u8, dispatch: *const u8) -> void { /* ... */ }
    public func next(&self) -> Task[optional[T]] { /* ... */ }
    public func __move_assign__(&self, other: &Self) -> void { /* ... */ }
    public func __deinit__(&self) -> void { /* ... */ }
}
```

`next()` 立即为[任务](task.md#任务)取得当前游标的独占取项权。任务首次受驱动才推进游标。取项成功时交付有值的可选项，耗尽时交付无值，包括重复请求。两次请求之间不预取。自动消费的循环见 [`async-for-await`](../semantic/11-coroutines-and-async.md#async-for-await)。

- 尚未启动的请求被销毁或取消，只归还取项权，进度不变。请求已启动后在等待中取消，按[生成器收尾](../semantic/11-coroutines-and-async.md#async-yield)处理，请求报告取消，后续请求见到耗尽。
- 请求终结即归还取项权。未归还时再次取项或销毁该游标触发运行期陷阱。取项权随生成器帧保留，移动句柄不产生第二个游标。

## 惰性迭代流水线与集合扩展

`std.iter` 重导出 [`std.core.Iter`](core.md#惰性迭代流水线-iter)、`IterCursor` 以及工厂函数 `iterFrom`、`iterFromRef`、`iterFromMut`、`iterSlice`、`iterRange`、`iterRangeStep`，提供生成器桥接 `iterGenerator` 与 `Generator.intoIter`，并通过 [`extend`](../semantic/06-oop-and-interfaces.md#extend-methods) 为 `Iter[T]` 补充依赖集合类型的高阶扩展方法。

```ink
template[T: type]
public using Iter = std.core.Iter[T];

template[T: type]
public using IterCursor = std.core.IterCursor[T];

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
public func iterGenerator(gen: Generator[T]) -> Iter[T] { /* ... */ }

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
extend Generator[T] {
    public func intoIter(self) -> Iter[T] { /* ... */ }
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
extend std.core.Iter[T] {
    public func collectList(self) -> List[T] { /* ... */ }
    public func collectDeque(self) -> Deque[T] { /* ... */ }
    public func collectSet(self) -> Set[T] { /* ... */ }                           // 当 hasEq(T)
    public func collectBTreeSet(self) -> BTreeSet[T] { /* ... */ }                 // 当 hasLt(T)
    public func distinct(self) -> Iter[T] { /* ... */ }                            // 当 isCopyConstructible(T) && hasEq(T)
    template[K: type] public func distinctBy(self, keySelector: func(&const T) -> K) -> Iter[T] { /* ... */ } // 当 isCopyConstructible(K) && isMovable(K) && hasEq(K)
    public func sorted(self) -> Iter[T] { /* ... */ }                              // 当 hasLt(T)
    public func sortedDesc(self) -> Iter[T] { /* ... */ }                          // 当 hasLt(T)
    public func chunked(self, size: usize) -> Iter[List[T]] { /* ... */ }          // size == 0 触发契约陷阱
    public func partitionList(self, pred: func(&const T) -> bool) -> tuple[List[T], List[T]] { /* ... */ }
    template[K: type] public func orderBy(self, keySelector: func(&const T) -> K) -> Iter[T] { /* ... */ }     // 当 isMovable(K) && hasLt(K)
    template[K: type] public func orderByDesc(self, keySelector: func(&const T) -> K) -> Iter[T] { /* ... */ } // 当 isMovable(K) && hasLt(K)
    template[K: type] public func groupBy(self, keySelector: func(&const T) -> K) -> Map[K, List[T]] { /* ... */ } // 当 isMovable(K) && hasEq(K)
}

// 异步惰性迭代器 AsyncIter[T] 与异步生成器桥接
template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly) #[noncopyable]
public struct AsyncIter {
    public static func fromFn(stepFn: func() -> Task[optional[T]]) -> Self { /* ... */ }
    public static func fromGenerator(gen: AsyncGenerator[T]) -> Self { /* ... */ }
    public func next(&self) -> Task[optional[T]] { /* ... */ }
    public async func collectList(self) -> Task[List[T]] { /* ... */ }
    public async func forEach(self, f: func(T) -> void) -> Task[void] { /* ... */ }
    public async func count(self) -> Task[usize] { /* ... */ }
    template[Acc: type] public async func fold(self, init: Acc, f: func(Acc, T) -> Acc) -> Task[Acc] { /* ... */ }
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
extend AsyncGenerator[T] {
    public func intoAsyncIter(self) -> AsyncIter[T] { /* ... */ }
}
```

- `iterGenerator` 与 `Generator.intoIter` 按值接管 `Generator[T]` 所有权，避免裸指针悬垂。
- `distinct` 惰性按首次出现顺序去重；`orderBy` 与 `orderByDesc` 每项求值一次 `keySelector` 并稳定排序；`groupBy` 按键分组为 `Map[K, List[T]]`。
- 上述 `extend` 方法须通过 `import std.iter;` 或 `from std.iter import *;` 激活，见 [`extend-methods`](../semantic/06-oop-and-interfaces.md#extend-methods)；无须激活扩展时也可直接调用 `Iter[T]` 主定义的 [`collect[C]`](core.md#惰性迭代流水线-iter)。
