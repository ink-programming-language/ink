# 内存操作与内部可变性

`std.core` 的动态堆数组和槽位交换均可在运行期和编译期使用。

## 动态堆数组

```ink
// 每个元素独立默认构造一次，无须拷贝或移动元素。
template[T: type]
public func allocArray(len: usize) -> mut_slice[T] { /* ... */ }

// 从按值形参 initVal 向每个元素槽直接拷贝一次，不移出 initVal。
template[T: type]
public func allocArray(len: usize, initVal: T) -> mut_slice[T] { /* ... */ }

// 按下标逆序逐个析构元素，再释放数组存储。
template[T: type]
public func freeArray(s: mut_slice[T]) -> void { /* ... */ }
```

两个 `allocArray` 重载都返回含 `len` 个元素的[可写切片](builtin.md#切片)，按下标递增顺序初始化元素。容量检查、超限处理和零容量结果与 [`allocBuffer[T](len)`](../semantic/03-memory-and-ownership.md#mem-new-delete) 相同。`len == 0` 时不初始化元素。

单参重载要求 `T` 支持公开的[零参就地构造](../semantic/03-memory-and-ownership.md#mem-raii-move)。

- 数值取零，`bool` 取 `false`，`char` 取 `'\0'`，接受 [`nullptr`](../semantic/02-types-and-conversions.md#conv-nullptr) 的指针取 `nullptr`，`string` 取 `""`，两种切片取[规范空切片](../semantic/09-layout-and-ffi.md#layout-pointer-abi)。
- `struct` 和 `class` 调用公开的无参或全部形参都有默认值的 [`__construct__`](../semantic/04-calls-and-lifecycle.md#init-syntax-scope)。`union` 初始化唯一的默认字段。定长数组和元组按分量顺序递归默认构造。
- Ink ABI 双槽函数值、匿名闭包和枚举不支持此重载。

双参重载要求 `T` 可公开[拷贝构造](../semantic/03-memory-and-ownership.md#mem-struct-copy)。即使 `len == 0`，也按[实参求值顺序](../semantic/01-basic-concepts.md#basic-exec-order)求值并初始化 `initVal` 一次。

`freeArray` 沿用 [`freeBuffer` 的空切片处理和完整性要求](../semantic/03-memory-and-ownership.md#mem-new-delete)，配对的分配操作为 `allocArray`。因此空尾片不释放原数组，非空截断子切片不满足要求。元素析构见 [`drop-raii-aggregate`](../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate)，违约见[运行期未定义行为](../semantic/03-memory-and-ownership.md#escape-ub-contract)和[编译期检查](../semantic/08-comptime-and-metaprog.md#ct-materialize)。

## 槽位交换

```ink
// 交换两个已初始化的可变槽位持有的值和所有权。同一槽位不执行操作。
template[T: type]
public func swap(a: &T, b: &T) -> void { /* ... */ }
```

运行期按位交换。编译期按槽位身份判定是否为自交换，也支持没有运行期布局的 `T = type`。交换不调用 `__copy__`、`__assign__`、`__move_assign__` 或 `__deinit__`，也不参与普通构造器重载决议。构造钩子见 [`init-complete`](../semantic/04-calls-and-lifecycle.md#init-complete)。

不同槽交换时，两个完整对象及指向它们的有效接口视图保持存活。各自被替换的内联子对象结束寿命，即使两边类型及字段路径相同，原来借用这些子对象的视图也失效。联合体活跃字段改变时，旧字段的借用同样失效。交换本身不结束所转交的外部分配的寿命。自交换不改变任何寿命。失效后访问见 [`escape-ub-contract`](../semantic/03-memory-and-ownership.md#escape-ub-contract)。

两个槽位须满足[引用对齐要求](../semantic/09-layout-and-ffi.md#layout-packed)。`T` 不能是 [`IsNonMovable`](../semantic/03-memory-and-ownership.md#mem-raii-move) 类型、非 `#[final]` 的 `class` 或裸接口，也不能直接或递归含有引用成员或非引用 `const` 实例字段。

## 区域分配器

`Arena` 是上层标准库的区域分配器，独占一组缓冲区。[移动](../semantic/03-memory-and-ownership.md#mem-raii-move)时一并转移这些缓冲区的所有权。

```ink
#[noncopyable]
public struct Arena {
    // 创建空的分配器。
    public func __construct__(&self) -> void { /* ... */ }

    // 先对目标执行 reset()，再接管 other 的全部缓冲区，other 恢复为空。
    public func __move_assign__(&self, other: &Self) -> void { /* ... */ }

    // 借出 count 个连续的未初始化槽位。后续分配不移动已借出的槽位。
    template[T: type]
    public func alloc(&self, count: usize) -> mut_slice[T] { /* ... */ }

    // 释放全部缓冲区，使已有借用失效。分配器恢复为空，可继续分配。
    public func reset(&self) -> void { /* ... */ }

    // 执行 reset()。
    public func __deinit__(&self) -> void { /* ... */ }

    // 记录与回滚分配检查点，以及在区域中直接构造单对象。
    public func checkpoint(&const self) -> ArenaCheckpoint { /* ... */ }
    public func rewind(&self, cp: ArenaCheckpoint) -> void { /* ... */ }

    template[T: type, Args: type...]
    public func create(&self, forward args: Args...) -> *T { /* ... */ }
}
```

`alloc` 的元素类型、容量上限、超限处理和零长度结果同 [`allocBuffer`](../semantic/03-memory-and-ownership.md#mem-new-delete)。有目标 ABI 布局时按 `T` 对齐，纯编译期元素按[逻辑槽位](../semantic/08-comptime-and-metaprog.md#ct-slot-addressing)寻址。

调用者用[切片首地址](builtin.md#切片)定位槽位并[就地构造](../semantic/03-memory-and-ownership.md#mem-new-delete)对象，不单独释放分配器借出的存储。`reset()` 不逐个析构对象。调用者须在释放前完成 [`freeBuffer` 要求的对象清理](../semantic/03-memory-and-ownership.md#mem-new-delete)，包括[移动赋值](../semantic/03-memory-and-ownership.md#mem-move-assign)前对目标旧缓冲区的清理。接管缓冲区不移动其中的对象。

## 低层内存操作与智能指针

`std.memory` 除 `Arena` 外，还提供原始内存辅助函数、分配器抽象、固定块池分配器与所有权智能指针。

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

public struct Layout {
    public var size: usize;
    public var align: usize;
    template[T: type] public static func of() -> Self { /* ... */ }
    template[T: type] public static func array(count: usize) -> optional[Self] { /* ... */ }
}

public interface Allocator {
    func allocate(&self, layout: Layout) -> *u8;
    func deallocate(&self, ptr: *u8, layout: Layout) -> void;
}

public struct GlobalAllocator : Allocator { /* ... */ }

// 独占堆对象所有权（支持不可移动类型 T）
template[T: type] #[noncopyable]
public struct Box {
    template[Args: type...] public static func make(forward args: Args...) -> Self { /* ... */ }
    public static func fromValue(value: T) -> Self { /* ... */ } // 当 isMovable(T)
    public static func fromRaw(raw: *T) -> Self { /* ... */ }
    public func asPtr(&const self) -> *const T { /* ... */ }
    public func asMutPtr(&self) -> *T { /* ... */ }
    public func asRef(&const self) -> &const T { /* ... */ }
    public func asMut(&self) -> &T { /* ... */ }
    public func intoRaw(self) -> *T { /* ... */ }
    public func take(self) -> T { /* ... */ } // 当 isMovable(T)
}

// 单线程与多线程原子引用计数智能指针及弱引用
template[T: type] public struct Rc { /* make, fromValue, strongCount, weakCount, get, getMut, clone, downgrade */ }
template[T: type] public struct Weak { /* strongCount, upgrade, clone */ }
template[T: type] public struct Arc { /* make, fromValue, strongCount, weakCount, get, getMut, clone, downgrade */ }
template[T: type] public struct ArcWeak { /* strongCount, upgrade, clone */ }

// 固定块大小空闲链表池分配器
#[noncopyable]
public struct PoolAllocator {
    public func __construct__(&self, blockSize: usize, blockAlign: usize, blocksPerSlab: usize = 64) -> void { /* ... */ }
    public func allocBlock(&self) -> *u8 { /* ... */ }
    public func freeBlock(&self, ptr: *u8) -> void { /* ... */ }
}
```

## 内部可变性

`Mutex` 和 `Atomic[T]` 通过 `#[mutable]` 字段保存可变状态。字段访问与编译期只读限制见 [`place-const-value`](../semantic/03-memory-and-ownership.md#place-const-value)。

### 互斥锁

`Mutex` 是非递归互斥锁。加锁与解锁的同步关系见 [`basic-memory-model`](../semantic/01-basic-concepts.md#basic-memory-model)。加锁成功时创建 `MutexGuard`，它借用该锁并独占解锁责任。移动守卫时一并转移解锁责任。加锁和解锁只在运行期进行。

```ink
#[noncopyable, nonmovable]
public struct Mutex {
    // 创建未锁定的互斥锁。
    public func __construct__(&self) -> void { /* ... */ }

    // 等待取得锁并返回守卫。
    public func lock(&const self) -> MutexGuard { /* ... */ }

    // 立即尝试取得锁，成功时返回守卫。
    public func tryLock(&const self) -> optional[MutexGuard] { /* ... */ }

    // 销毁互斥锁。
    public func __deinit__(&self) -> void { /* ... */ }
}

#[noncopyable]
public struct MutexGuard {
    // 先释放目标原来持有的锁，再接管 other 的解锁责任。other 不再负责解锁。
    public func __move_assign__(&self, other: &Self) -> void { /* ... */ }

    // 仍负有解锁责任时释放锁。
    public func __deinit__(&self) -> void { /* ... */ }
}
```

锁已被持有时，`tryLock` 返回无值，包括持有线程自己尝试的情形。守卫的静态诊断见 [`drop-guard-checks`](../semantic/04-calls-and-lifecycle.md#drop-guard-checks)。通过静态检查后，持有线程再次调用 `lock`、在其他线程释放守卫持有的锁（含[移动赋值](../semantic/03-memory-and-ownership.md#mem-move-assign)和[析构](../semantic/04-calls-and-lifecycle.md#drop-order)中的释放）、销毁仍被持有或仍有等待者的锁，均触发运行期契约陷阱。销毁期间还须保证没有其他并发访问，见 [`basic-memory-model`](../semantic/01-basic-concepts.md#basic-memory-model)。

下例用[匿名声明](../semantic/03-memory-and-ownership.md#place-category)或[条件头绑定](../semantic/05-expressions-and-flow.md#flow-if-init)持有守卫。

```ink
func increment(mu: &const Mutex, value: &i32) -> void {
    const _ = mu.lock();
    value += 1;             // 若上一行写成 _ = mu.lock();，会告警，执行到这里时已解锁
}                           // 守卫析构，解锁

func tryIncrement(mu: &const Mutex, value: &i32) -> void {
    // if (mu.tryLock().hasValue()) { value += 1; }  // 告警，进入分支前已解锁
    if (const guard = mu.tryLock(); guard.hasValue()) {
        value += 1;         // 持锁
    }
}

func localLock() -> void {
    var mu = Mutex();
    var guard: MutexGuard;  // 若将声明移到 mu 之前，退出时 mu 先于持锁的 guard 析构，编译错误
    guard = mu.lock();
}
```

设 `a`、`b` 为两把不同的锁，当前线程均未持有。在 `var guard = a.lock(); guard = b.lock();` 中，先取得 `b`，再释放 `a`。离开作用域时 `guard` 释放 `b`。若不希望同时持有两把锁，可先对[含守卫的可选值](optional.md#可选值)调用 `reset()`，再尝试取得下一把锁。

### 内存序与线程栅栏

`MemoryOrder` 是普通枚举。原子访问和线程栅栏只在运行期执行，内存序可以是运行期值。各序的效果见 [`basic-atomic-order`](../semantic/01-basic-concepts.md#basic-atomic-order)。

```ink
public enum MemoryOrder {
    case Relaxed, Consume, Acquire, Release, AcqRel, SeqCst;
}

public func atomicThreadFence(order: MemoryOrder) -> void { /* ... */ }
```

`atomicThreadFence` 使用指定的序执行[线程栅栏](../semantic/01-basic-concepts.md#basic-atomic-fence)。下表是调用前置条件，违反时行为未定义。

| 操作或参数 | 允许的内存序 |
| --- | --- |
| `load` 的 `order`，以及 `compareExchange` 和 `compareExchangeObserved` 的 `failure` | `Relaxed`、`Consume`、`Acquire`、`SeqCst` |
| `store` | `Relaxed`、`Release`、`SeqCst` |
| `exchange`、`compareExchange` 和 `compareExchangeObserved` 的 `order` 或 `success`、`atomicThreadFence` | 全部 |

### 原子值

`Atomic[T]` 构造完成后可执行下列[原子操作](../semantic/01-basic-concepts.md#basic-atomic-order)。类型分类见 [`TypeKind`](../semantic/10-reflection.md#reflect-type-kind)。各参数的取值范围见[内存序与线程栅栏](#内存序与线程栅栏)。

```ink
template[T: type] where (T == bool || typeInfo(T).kind == TypeKind.Int || typeInfo(T).kind == TypeKind.UInt)
#[noncopyable, nonmovable]
public struct Atomic {
    // 以 value 初始化。
    public func __construct__(&self, value: T) -> void { /* ... */ }

    // 读取当前值。
    public func load(&const self, order: MemoryOrder = MemoryOrder.SeqCst) -> T { /* ... */ }

    // 写入新值。
    public func store(&const self, value: T, order: MemoryOrder = MemoryOrder.SeqCst) -> void { /* ... */ }

    // 读改写，写入新值并返回旧值。
    public func exchange(&const self, value: T, order: MemoryOrder = MemoryOrder.SeqCst) -> T { /* ... */ }

    public func compareExchange(&const self, expected: T, desired: T, order: MemoryOrder = MemoryOrder.SeqCst) -> bool { /* ... */ }
    public func compareExchange(&const self, expected: T, desired: T, success: MemoryOrder, failure: MemoryOrder) -> bool { /* ... */ }

    public func compareExchangeObserved(&const self, expected: T, desired: T, order: MemoryOrder = MemoryOrder.SeqCst) -> tuple[bool, T] { /* ... */ }
    public func compareExchangeObserved(&const self, expected: T, desired: T, success: MemoryOrder, failure: MemoryOrder) -> tuple[bool, T] { /* ... */ }
}
```

`compareExchange` 和 `compareExchangeObserved` 都执行一次强比较交换，按值接收 `expected`，不回写调用方的变量。`observed` 是这次比较交换读到的旧值，不另做一次 `load`。

| 比较结果 | 原子操作 | `compareExchange` | `compareExchangeObserved` |
| --- | --- | --- | --- |
| `observed == expected` | 以 `success` 执行一次读改写，写入 `desired` | `true` | `(true, expected)` |
| `observed != expected` | 只按 `failure` 读取 | `false` | `(false, observed)` |

两个方法的双序形式都分别检查两序的取值范围，不要求失败序弱于成功序。单序形式以 `order` 为成功序。失败序在 `Release` 时取 `Relaxed`，在 `AcqRel` 时取 `Acquire`，其余沿用 `order`。例如 `a.compareExchange(1, 2, MemoryOrder.AcqRel)` 与 `a.compareExchange(1, 2, MemoryOrder.AcqRel, MemoryOrder.Acquire)` 等效。

下例在失败后用本次读值更新期望值，再计算下一次要写入的值。`compareExchange` 重试时的静态诊断见 [`basic-cas-retry`](../semantic/01-basic-concepts.md#basic-cas-retry)。

```ink
func incrementAtomic(a: &const Atomic[i32]) -> void {
    var expected = a.load();
    while (true) {
        const (ok, observed) = a.compareExchangeObserved(expected, expected + 1);
        if (ok) { return; }
        expected = observed;
    }
}
```

对整数类型，`Atomic[T]` 另提供 `fetchAdd`、`fetchSub`、`fetchAnd`、`fetchOr`、`fetchXor` 原子读改写操作。

### 高级并发原语与线程

`std.concurrency` 在原始 `Mutex` 与 `Atomic[T]` 之上提供完整的同步原语、操作系统线程与同步通道：

```ink
// 原子指针
template[T: type] #[noncopyable, nonmovable]
public struct AtomicPtr { /* load, store, exchange, compareExchange */ }

// 封装数据所有权的互斥锁与读写锁
template[T: type] #[noncopyable, nonmovable]
public struct LockedMutex { /* lock -> LockedMutexGuard[T], tryLock, getMut */ }
template[T: type] #[noncopyable, nonmovable]
public struct RwLock { /* read -> RwLockReadGuard[T], tryRead, write -> RwLockWriteGuard[T], tryWrite */ }

// 条件变量、计数信号量、同步屏障与倒计时门闩
#[noncopyable, nonmovable] public struct Condvar { /* wait, waitTimeout, notifyOne, notifyAll */ }
#[noncopyable, nonmovable] public struct Semaphore { /* acquire, tryAcquire, release, available */ }
#[noncopyable, nonmovable] public struct Barrier { /* wait -> bool */ }
#[noncopyable, nonmovable] public struct Latch { /* countDown, wait, tryWait, count */ }

// 一次性与惰性初始化
#[noncopyable, nonmovable] public struct Once { /* callOnce, isCompleted */ }
template[T: type] #[noncopyable, nonmovable] public struct OnceCell { /* get, set, getOrInit */ }
template[T: type] #[noncopyable, nonmovable] public struct LazyLock { /* get */ }

// 操作系统线程与线程局部存储
template[T: type] #[noncopyable] public struct JoinHandle { /* join(self) -> T, detach(self) */ }
public struct Thread {
    template[T: type] public static func spawn(f: func() -> T) -> JoinHandle[T] { /* ... */ }
    public static func spawnVoid(f: func() -> void) -> JoinHandle[tuple[]] { /* ... */ }
    public static func currentId() -> u64 { /* ... */ }
    public static func yieldNow() -> void { /* ... */ }
}
template[T: type] #[noncopyable, nonmovable] public struct ThreadLocal { /* get, set */ }

// 多生产者多消费者有界/无界同步通道与一次性通道
template[T: type] where (isMovable(T))
public func channel(capacity: usize = 0) -> tuple[Sender[T], Receiver[T]] { /* ... */ }
template[T: type] where (isMovable(T))
public func oneshot() -> tuple[OneshotSender[T], OneshotReceiver[T]] { /* ... */ }
```
