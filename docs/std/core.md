# std.core 基础扩展

## 数组长度

```ink
template[T: type, N: usize]
extend array[T, N] {
    // 返回 N，零长数组返回 0。
    public func len(&const self) -> usize { /* ... */ }
}
```

长度实参见[数组类型](../semantic/02-types-and-conversions.md#type-builtin-compound)。

## 指针运算

以下扩展适用于[单槽指针](../semantic/02-types-and-conversions.md#type-builtin-compound)，包括指向不透明类型的指针。

```ink
template[T: type]
extend *T {
    // 按字节偏移。
    public func byteOffset(self, bytes: isize) -> Self { /* ... */ }

    // 向上对齐到 align 的整数倍。
    public func alignUp(self, align: usize) -> Self { /* ... */ }
}

template[T: type]
extend *const T {
    public func byteOffset(self, bytes: isize) -> Self { /* ... */ }
    public func alignUp(self, align: usize) -> Self { /* ... */ }
}
```

两种指针的同名方法语义相同。`byteOffset` 对地址加有符号字节数。`alignUp` 要求 `align` 为 2 的非负整数次幂，结果为不小于当前地址的最小对齐地址。两者均按 [`type-builtin-compound`](../semantic/02-types-and-conversions.md#type-builtin-compound) 的字节地址范围判定结果，不使用元素步幅。另见 [`ct-materialize`](../semantic/08-comptime-and-metaprog.md#ct-materialize) 的编译期操作限制。

下例在运行期分别按字节和按[元素](../semantic/02-types-and-conversions.md#type-builtin-compound)偏移。指针方法和[整数格式化方法](formatting.md#文本格式化)的接收者由[成员访问符](../semantic/05-expressions-and-flow.md#op-deref)确定。

```ink
func formatSecondByte() -> string {
    const bytes: array[u8, 2] = [7, 42];
    const p = &bytes[0];
    const second = p.byteOffset(1);  // 也可写 p.add(1)
    return second->toString();       // "42"
}
```

## 无检查借用

```ink
template[T: type, N: usize]
extend array[T, N] {
    public func getUnchecked(&self, i: usize) -> &T { /* ... */ }
    public func getUnchecked(&const self, i: usize) -> &const T { /* ... */ }
}

template[T: type]
extend slice[T] {
    public func getUnchecked(&const self, i: usize) -> &const T { /* ... */ }
}

template[T: type]
extend mut_slice[T] {
    // 只读借用视图也能取得可写元素引用。
    public func getUnchecked(&const self, i: usize) -> &T { /* ... */ }
}
```

`getUnchecked` 返回原元素的引用，不拷贝、移出或延长元素寿命。`i` 须小于当前数组或[切片](builtin.md#切片)的长度，元素须存活、已初始化且满足[引用对齐](../semantic/09-layout-and-ffi.md#layout-packed)要求。

运行期省略下标边界检查，越界借用属[未定义行为](../semantic/03-memory-and-ownership.md#escape-ub-contract)。[编译期求值](../semantic/08-comptime-and-metaprog.md#ct-materialize)实际执行调用时仍检查这些前提，违反时报编译错误。静态类型与引用绑定检查不变，见[接收者绑定](../semantic/04-calls-and-lifecycle.md#call-param-class-self)和[浅可变视图](../semantic/03-memory-and-ownership.md#place-const-ref-view)。

## 数组与切片迭代

```ink
template[T: type, N: usize]
extend array[T, N] {
    comptime if (isCopyConstructible(T)) ${
        public func __iter__(&const self) -> std.core.SliceIterator[T] { /* ... */ }
    }

    public func __iter_ref__(&const self) -> std.core.SliceRefIterator[T] { /* ... */ }
    public func __iter_mut__(&self) -> std.core.SliceMutIterator[T] { /* ... */ }

    comptime if (isCopyConstructible(T) && isMovable(T) && !typeInfo(T).isComptimeOnly) ${
        public func iter(&const self) -> std.core.Iter[T] { /* ... */ }
    }
    comptime if (!typeInfo(T).isComptimeOnly) ${
        public func iterRef(&const self) -> std.core.Iter[*const T] { /* ... */ }
        public func iterMut(&self) -> std.core.Iter[*T] { /* ... */ }
    }
}

template[T: type]
extend slice[T] {
    comptime if (isCopyConstructible(T)) ${
        public func __iter__(&const self) -> std.core.SliceIterator[T] { /* ... */ }
    }

    public func __iter_ref__(&const self) -> std.core.SliceRefIterator[T] { /* ... */ }

    comptime if (isCopyConstructible(T) && isMovable(T) && !typeInfo(T).isComptimeOnly) ${
        public func iter(&const self) -> std.core.Iter[T] { /* ... */ }
    }
    comptime if (!typeInfo(T).isComptimeOnly) ${
        public func iterRef(&const self) -> std.core.Iter[*const T] { /* ... */ }
    }
}

template[T: type]
extend mut_slice[T] {
    comptime if (isCopyConstructible(T)) ${
        public func __iter__(&const self) -> std.core.SliceIterator[T] { /* ... */ }
    }

    public func __iter_ref__(&const self) -> std.core.SliceRefIterator[T] { /* ... */ }
    public func __iter_mut__(&const self) -> std.core.SliceMutIterator[T] { /* ... */ }

    comptime if (isCopyConstructible(T) && isMovable(T) && !typeInfo(T).isComptimeOnly) ${
        public func iter(&const self) -> std.core.Iter[T] { /* ... */ }
    }
    comptime if (!typeInfo(T).isComptimeOnly) ${
        public func iterRef(&const self) -> std.core.Iter[*const T] { /* ... */ }
        public func iterMut(&const self) -> std.core.Iter[*T] { /* ... */ }
    }
}
```

三种迭代器都保存借用的序列视图和下一个元素的下标，不延长底层存储的[寿命](../semantic/03-memory-and-ownership.md#escape-lifetime)。下标从 `0` 开始，每取出一项递增 `1`。

```ink
template[T: type] where (isCopyConstructible(T))
public struct SliceIterator {
    // 拷贝当前元素。
    public func __next__(&self) -> optional[T] { /* ... */ }
}

template[T: type]
public struct SliceRefIterator {
    // 返回原元素的只读地址。
    public func __next__(&self) -> *const T { /* ... */ }
}

template[T: type]
public struct SliceMutIterator {
    // 返回原元素的可写地址。
    public func __next__(&self) -> *T { /* ... */ }
}
```

按值迭代的条件见[拷贝能力查询](../semantic/03-memory-and-ownership.md#mem-copy-protocol)与[拷贝构造](../semantic/03-memory-and-ownership.md#mem-struct-copy)。循环绑定和迭代结束条件见 [`iter-for-in`](../semantic/05-expressions-and-flow.md#iter-for-in)。`iter`、`iterRef` 与 `iterMut` 返回[惰性迭代流水线 `Iter`](#惰性迭代流水线-iter)，同样不延长底层存储寿命。

## 惰性迭代流水线 `Iter`

`std.core` 提供不可拷贝、独占步进闭包 `func() -> optional[T]` 的惰性函数式迭代器 `Iter[T]` 及其借用游标 `IterCursor[T]`，实现 `__iter__` 与 `__next__`，可直接用于 `for (x in iter)` 循环和链式组合。

```ink
template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
public struct IterCursor {
    public func __next__(&self) -> optional[T] { /* ... */ }
}

template[T: type] where (isMovable(T) && !typeInfo(T).isComptimeOnly)
#[noncopyable]
public struct Iter {
    public func __construct__(&self, stepFn: func() -> optional[T]) -> void { /* ... */ }
    public static func fromFn(stepFn: func() -> optional[T]) -> Self { /* ... */ }
    public static func empty() -> Self { /* ... */ }
    public static func once(value: T) -> Self { /* ... */ }
    public static func fromSlice(s: slice[T]) -> Self { /* ... */ }        // 当 isCopyConstructible(T)
    public static func repeat(value: T, count: usize) -> Self { /* ... */ } // 当 isCopyConstructible(T)

    public func next(&self) -> optional[T] { /* ... */ }
    public func __next__(&self) -> optional[T] { /* ... */ }
    public func __iter__(&const self) -> IterCursor[T] { /* ... */ }

    // 惰性适配器
    template[U: type] public func map(self, f: func(T) -> U) -> Iter[U] { /* ... */ }
    public func filter(self, pred: func(&const T) -> bool) -> Iter[T] { /* ... */ }
    template[U: type] public func filterMap(self, f: func(T) -> optional[U]) -> Iter[U] { /* ... */ }
    template[U: type] public func flatMap(self, f: func(T) -> Iter[U]) -> Iter[U] { /* ... */ }
    public func take(self, n: usize) -> Iter[T] { /* ... */ }
    public func skip(self, n: usize) -> Iter[T] { /* ... */ }
    public func takeWhile(self, pred: func(&const T) -> bool) -> Iter[T] { /* ... */ }
    public func skipWhile(self, pred: func(&const T) -> bool) -> Iter[T] { /* ... */ }
    public func stepBy(self, step: usize) -> Iter[T] { /* ... */ }
    template[Idx: type = usize] public func enumerate(self) -> Iter[tuple[Idx, T]] { /* ... */ }
    template[U: type] public func zip(self, other: Iter[U]) -> Iter[tuple[T, U]] { /* ... */ }
    public func chain(self, other: Iter[T]) -> Iter[T] { /* ... */ }
    public func inspect(self, f: func(&const T) -> void) -> Iter[T] { /* ... */ }

    // 终端消费与协议收集
    public func forEach(self, f: func(T) -> void) -> void { /* ... */ }
    template[Acc: type] public func fold(self, init: Acc, f: func(Acc, T) -> Acc) -> Acc { /* ... */ }
    public func reduce(self, f: func(T, T) -> T) -> optional[T] { /* ... */ }
    public func count(self) -> usize { /* ... */ }
    public func any(self, pred: func(&const T) -> bool) -> bool { /* ... */ }
    public func all(self, pred: func(&const T) -> bool) -> bool { /* ... */ }
    public func find(self, pred: func(&const T) -> bool) -> optional[T] { /* ... */ }
    template[U: type] public func findMap(self, f: func(T) -> optional[U]) -> optional[U] { /* ... */ }
    public func position(self, pred: func(&const T) -> bool) -> optional[usize] { /* ... */ }
    public func first(self) -> optional[T] { /* ... */ }
    public func single(self) -> optional[T] { /* ... */ }
    public func nth(self, n: usize) -> optional[T] { /* ... */ }
    public func last(self) -> optional[T] { /* ... */ }
    public func minBy(self, cmp: func(&const T, &const T) -> Ordering) -> optional[T] { /* ... */ }
    public func maxBy(self, cmp: func(&const T, &const T) -> Ordering) -> optional[T] { /* ... */ }
    public func min(self) -> optional[T] { /* ... */ }                      // 当 hasLt(T)
    public func max(self) -> optional[T] { /* ... */ }                      // 当 hasLt(T)
    public func sum(self) -> T { /* ... */ }                                // 数值类型
    public func product(self) -> T { /* ... */ }                            // 数值类型
    template[C: type] public func collect(self) -> C { /* ... */ }          // 目标须实现集合构造协议
}

template[It: type, T: type] where (isMovable(It) && isMovable(T) && !typeInfo(It).isComptimeOnly && !typeInfo(T).isComptimeOnly)
public func iterFrom(it: It) -> Iter[T] { /* ... */ }

template[It: type, T: type] where (isMovable(It) && !typeInfo(It).isComptimeOnly && !typeInfo(T).isComptimeOnly)
public func iterFromRef(it: It) -> Iter[*const T] { /* ... */ }

template[It: type, T: type] where (isMovable(It) && !typeInfo(It).isComptimeOnly && !typeInfo(T).isComptimeOnly)
public func iterFromMut(it: It) -> Iter[*T] { /* ... */ }

template[T: type] where (isCopyConstructible(T) && isMovable(T) && !typeInfo(T).isComptimeOnly)
public func iterSlice(s: slice[T]) -> Iter[T] { /* ... */ }

public func iterRange(start: i64, end: i64) -> Iter[i64] { /* ... */ }
public func iterRangeStep(start: i64, end: i64, step: i64) -> Iter[i64] { /* ... */ }
```

- `Iter.__iter__(&const self)` 返回借用 `self` 的 `IterCursor[T]`，源 `Iter[T]` 须在游标消费期间存活。
- `stepBy` 与 `iterRangeStep` 要求步长非零（为零触发运行期契约陷阱）；`iterRangeStep` 支持正负步长并在边界加法溢出时安全终止。
- `single` 仅当序列恰含一个元素时返回有值结果，空序列或元素不少于两个时均返回无值结果。
- `collect[C]` 按目标类型公开的静态[集合构造器协议](../semantic/05-expressions-and-flow.md#op-collection-literal)在编译期分派：优先使用 `__list_builder__` / `__list_push__` / `__list_finish__`，否则对 `Iter[tuple[K, V]]` 使用 `__map_builder__` / `__map_insert__` / `__map_finish__`；目标不满足协议或映射收集元素非二元组时在编译期报错。
- 依赖集合类型的高阶扩展方法（如 `collectList`、`collectSet`、`distinct`、`orderBy`、`orderByDesc`、`groupBy`）见 [`std.iter`](generator.md#惰性迭代流水线与集合扩展)。

## 成员包含

```ink
template[T: type, N: usize] where (hasEq(T))
extend array[T, N] {
    public func __contains__(&const self, item: &const T) -> bool { /* ... */ }
}

template[T: type] where (hasEq(T))
extend slice[T] {
    public func __contains__(&const self, item: &const T) -> bool { /* ... */ }
}

template[T: type] where (hasEq(T))
extend mut_slice[T] {
    public func __contains__(&const self, item: &const T) -> bool { /* ... */ }
}
```

数组和切片按下标递增顺序只读借用各元素，首次满足 `element == item` 时返回 `true`。未命中或序列为空时返回 `false`。零长数组也须满足[比较约束](../semantic/05-expressions-and-flow.md#op-comparison-query)。除[比较传参](../semantic/04-calls-and-lifecycle.md#call-overload-viable)外，查询不要求拷贝或移动元素。约束与方法体中的比较使用同一[扩展查找作用域](../semantic/06-oop-and-interfaces.md#extend-methods)。

标准库不为 `tuple`、原生指针或 [`optional[T]`](optional.md#可选值) 提供[成员包含方法](../semantic/05-expressions-and-flow.md#op-protocol-table)。其他重载见[字符串查询](string.md#字符串扩展)、[范围包含](range.md#范围包含)和[集合的成员查询](collections.md#成员查询)。

## 基础协议与结果类型

`std.core` 定义上层标准库复用的基础接口、布局与原始内存原语、错误结果容器与低层生命周期封装。

```ink
template[T: type] public comptime func sizeOf() -> usize { /* ... */ }
template[T: type] public comptime func alignOf() -> usize { /* ... */ }
template[T: type] public func copyNonOverlapping(dst: *T, src: *const T, count: usize) -> void { /* ... */ }
template[T: type] public func copyOverlapping(dst: *T, src: *const T, count: usize) -> void { /* ... */ }
public func writeBytes(dst: *u8, value: u8, count: usize) -> void { /* ... */ }
public func compareBytes(a: *const u8, b: *const u8, count: usize) -> i32 { /* ... */ }
template[T: type] where (isUnmanaged(T)) public func zeroed() -> T { /* ... */ }
template[T: type] where (isMovable(T)) public func replace(dst: &T, src: T) -> T { /* ... */ }
template[T: type] where (isMovable(T)) public func forget(value: T) -> void { /* ... */ }

public enum Ordering {
    case Less = -1, Equal = 0, Greater = 1;
    // extend Ordering: reverse() -> Ordering, isLt(), isEq(), isGt()
}

template[T: type] where (hasLt(T))
public func min(a: T, b: T) -> T { /* ... */ }
template[T: type] where (hasLt(T))
public func max(a: T, b: T) -> T { /* ... */ }
template[T: type] where (hasLt(T))
public func clamp(v: T, lo: T, hi: T) -> T { /* ... */ }

public interface Error {
    func message(&const self) -> string;
    func code(&const self) -> i32;
}

public struct SimpleError : Error, Display, Debug {
    public var msg: string;
    public var errCode: i32;
}

public struct Utf8Error : Error, Display, Debug {
    public const validUpTo: usize;
}

public interface Hasher {
    func write(&self, bytes: slice[u8]) -> void;
    func writeU64(&self, value: u64) -> void;
    func finish(&const self) -> u64;
}

public interface Hashable {
    func hash(&const self, hasher: &Hasher) -> void;
}

public interface TextSink {
    func writeBytes(&self, bytes: slice[u8]) -> void;
    func writeStr(&self, s: &const string) -> void;
}

public interface Display {
    func formatTo(&const self, out: &TextSink) -> void;
}

public interface Debug {
    func debugTo(&const self, out: &TextSink) -> void;
}

template[T: type]
#[noncopyable]
public struct MaybeUninit {
    public static func uninit() -> Self { /* ... */ }
    public static func newValue(value: T) -> Self { /* ... */ } // 当 isMovable(T)
    public func write(&self, value: T) -> &T { /* ... */ }      // 当 isMovable(T)
    template[Args: type...]
    public func emplace(&self, forward args: Args...) -> &T { /* ... */ }
    public func asPtr(&const self) -> *const T { /* ... */ }
    public func asMutPtr(&self) -> *T { /* ... */ }
    public func assumeInit(self) -> T { /* ... */ }             // 当 isMovable(T)
    public func assumeInitRef(&const self) -> &const T { /* ... */ }
    public func assumeInitMut(&self) -> &T { /* ... */ }
    public func assumeInitDrop(&self) -> void { /* ... */ }
}

template[T: type]
#[noncopyable]
public struct ManuallyDrop {
    public func __construct__(&self, value: T) -> void { /* ... */ } // 当 isMovable(T)
    public func intoInner(self) -> T { /* ... */ }                   // 当 isMovable(T)
    template[Args: type...]
    public static func emplace(forward args: Args...) -> Self { /* ... */ }
    public func asPtr(&const self) -> *const T { /* ... */ }
    public func asMutPtr(&self) -> *T { /* ... */ }
    public func get(&const self) -> &const T { /* ... */ }
    public func getMut(&self) -> &T { /* ... */ }
    public func drop(&self) -> void { /* ... */ }
}

template[T: type] where (isMovable(T))
#[noncopyable]
public struct Cell {
    public func __construct__(&self, value: T) -> void { /* ... */ }
    public func get(&const self) -> T { /* ... */ }                  // 当 isCopyConstructible(T)
    public func set(&const self, value: T) -> void { /* ... */ }
    public func replace(&const self, value: T) -> T { /* ... */ }
    public func swap(&const self, other: &const Self) -> void { /* ... */ }
    public func update(&const self, f: func(T) -> T) -> void { /* ... */ } // 当 isCopyConstructible(T)
    public func getMut(&self) -> &T { /* ... */ }
    public func asPtr(&const self) -> *T { /* ... */ }
    public func intoInner(self) -> T { /* ... */ }
}

template[T: type, E: type]
public struct Result {
    public static func ok(value: T) -> Self { /* ... */ }      // 当 isMovable(T)
    public static func err(error: E) -> Self { /* ... */ }     // 当 isMovable(E)
    public func isOk(&const self) -> bool { /* ... */ }
    public func isErr(&const self) -> bool { /* ... */ }
    public func asPtr(&const self) -> *const T { /* ... */ }
    public func asMutPtr(&self) -> *T { /* ... */ }
    public func asErrPtr(&const self) -> *const E { /* ... */ }
    public func asErrMutPtr(&self) -> *E { /* ... */ }
    public func value(&const self) -> &const T { /* ... */ }
    public func valueMut(&self) -> &T { /* ... */ }
    public func error(&const self) -> &const E { /* ... */ }
    public func errorMut(&self) -> &E { /* ... */ }
    public func take(&self) -> T { /* ... */ }                 // 当 isMovable(T)
    public func takeError(&self) -> E { /* ... */ }            // 当 isMovable(E)
    public func valueOr(self, fallback: T) -> T { /* ... */ }
    public func valueOrElse(self, f: func() -> T) -> T { /* ... */ }
    public func okOpt(self) -> optional[T] { /* ... */ }
    public func errOpt(self) -> optional[E] { /* ... */ }
    template[U: type]
    public func map(self, f: func(T) -> U) -> Result[U, E] { /* ... */ }
    template[F: type]
    public func mapErr(self, f: func(E) -> F) -> Result[T, F] { /* ... */ }
    template[U: type]
    public func andThen(self, f: func(T) -> Result[U, E]) -> Result[U, E] { /* ... */ }
    template[F: type]
    public func orElse(self, f: func(E) -> Result[T, F]) -> Result[T, F] { /* ... */ }
    // 当 hasEq(T) && hasEq(E) 时提供 __eq__。
}

public func fromUtf8(bytes: slice[u8]) -> Result[string, Utf8Error] { /* ... */ }
public func fromUtf8Lossy(bytes: slice[u8]) -> string { /* ... */ }
```

`zeroed[T]()` 要求 `T` 为允许全零位模式的有效类型（编译期拒绝含枚举、反射句柄或不可零初始化嵌套字段的类型）。`slice[T]` 与 `mut_slice[T]` 另提供常用边界安全辅助方法（`isEmpty`、`first`、`last`、`get`、`splitAt`、`startsWith`、`endsWith`、`find`；`mut_slice[T]` 另提供 `firstMut`、`lastMut`、`getMut`、`splitAtMut`、`swap`、`fill`、`copyFromSlice`）。对不处于对应活跃分支的 `Result[T, E]` 调用 `value()`、`valueMut()`、`take()`、`error()`、`errorMut()` 或 `takeError()` 时，按 [`checkCast`](../semantic/02-types-and-conversions.md#conv-checkcast) 失败语义触发运行期陷阱。`MaybeUninit[T]` 与 `ManuallyDrop[T]` 析构时不自动析构内部值，生命周期由调用者显式管理。
