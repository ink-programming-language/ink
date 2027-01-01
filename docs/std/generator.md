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

## 惰性迭代流水线 `Iter`

`std.iter` 提供不可拷贝、基于引用计数步进闭包的惰性函数式迭代器 `Iter[T]`，实现 `__iter__` 与 `__next__`，可直接用于 `for (x in iter)` 循环及链式组合。

```ink
template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
#[noncopyable]
public struct Iter {
    public static func fromFn(stepFn: func() -> optional[T]) -> Self { /* ... */ }
    public static func empty() -> Self { /* ... */ }
    public static func once(value: T) -> Self { /* ... */ }
    public static func fromSlice(s: slice[T]) -> Self { /* ... */ }        // 当 isCopyConstructible(T)
    public static func repeat(value: T, count: usize) -> Self { /* ... */ } // 当 isCopyConstructible(T)

    public func next(&self) -> optional[T] { /* ... */ }
    public func __next__(&self) -> optional[T] { /* ... */ }
    public func __iter__(&const self) -> Self { /* ... */ }

    // 惰性适配器
    template[U: type] public func map(self, f: func(T) -> U) -> Iter[U] { /* ... */ }
    public func filter(self, pred: func(&const T) -> bool) -> Iter[T] { /* ... */ }
    template[U: type] public func flatMap(self, f: func(T) -> Iter[U]) -> Iter[U] { /* ... */ }
    public func take(self, n: usize) -> Iter[T] { /* ... */ }
    public func skip(self, n: usize) -> Iter[T] { /* ... */ }
    public func enumerate(self) -> Iter[tuple[usize, T]] { /* ... */ }
    template[U: type] public func zip(self, other: Iter[U]) -> Iter[tuple[T, U]] { /* ... */ }
    public func chain(self, other: Iter[T]) -> Iter[T] { /* ... */ }

    // 终端消费与收集
    template[Acc: type] public func fold(self, init: Acc, f: func(Acc, T) -> Acc) -> Acc { /* ... */ }
    public func reduce(self, f: func(T, T) -> T) -> optional[T] { /* ... */ }
    public func sum(self) -> T { /* ... */ }     // 数值类型
    public func product(self) -> T { /* ... */ } // 数值类型
    public func count(self) -> usize { /* ... */ }
    public func any(self, pred: func(&const T) -> bool) -> bool { /* ... */ }
    public func all(self, pred: func(&const T) -> bool) -> bool { /* ... */ }
    public func find(self, pred: func(&const T) -> bool) -> optional[T] { /* ... */ }
    public func collectList(self) -> List[T] { /* ... */ }
    public func collectSet(self) -> Set[T] { /* ... */ } // 当 hasEq(T)
}

template[T: type] where (isCopyConstructible(T) && !typeInfo(T).isComptimeOnly)
public func iterSlice(s: slice[T]) -> Iter[T] { /* ... */ }

public func iterRange(start: i64, end: i64) -> Iter[i64] { /* ... */ }
public func iterRangeStep(start: i64, end: i64, step: i64) -> Iter[i64] { /* ... */ }

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
public func iterGenerator(gen: Generator[T]) -> Iter[T] { /* ... */ }
```

`iterRangeStep` 要求 `step != 0`（为零触发契约陷阱），支持正负步长并在边界加法溢出时安全终止；`iterGenerator` 按值接管 `Generator[T]` 所有权，避免裸指针悬垂。
