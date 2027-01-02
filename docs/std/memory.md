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

    // 记录与回滚分配检查点、查询已分配统计，以及在区域中直接构造单对象。
    public func checkpoint(&const self) -> ArenaCheckpoint { /* ... */ }
    public func rewind(&self, cp: ArenaCheckpoint) -> void { /* ... */ }
    public func bytesAllocated(&const self) -> usize { /* ... */ }
    public func chunkCount(&const self) -> usize { /* ... */ }

    template[T: type, Args: type...]
    public func create(&self, forward args: Args...) -> *T { /* ... */ }
}
```

`alloc` 仅支持具备运行期布局的类型（对纯编译期类型在编译期报错），其容量上限、超限处理和零长度结果同 [`allocBuffer`](../semantic/03-memory-and-ownership.md#mem-new-delete)，按 `T` 的目标 ABI 对齐分配。

调用者用[切片首地址](builtin.md#切片)定位槽位并[就地构造](../semantic/03-memory-and-ownership.md#mem-new-delete)对象，不单独释放分配器借出的存储。`reset()` 不逐个析构对象。调用者须在释放前完成 [`freeBuffer` 要求的对象清理](../semantic/03-memory-and-ownership.md#mem-new-delete)，包括[移动赋值](../semantic/03-memory-and-ownership.md#mem-move-assign)前对目标旧缓冲区的清理。接管缓冲区不移动其中的对象。

## 低层内存操作与智能指针

`std.memory` 除 `Arena` 外，还提供分配器抽象、固定块池分配器与所有权智能指针，并重导出 [`std.core`](core.md#基础协议与结果类型) 中的 `sizeOf`、`alignOf`、`copyNonOverlapping`、`copyOverlapping`、`writeBytes`、`compareBytes`、`zeroed`、`replace` 与 `forget`。

```ink
public struct Layout {
    public func __construct__(&self, size: usize, align: usize) -> void { /* ... */ } // 要求 align 为 2 的幂
    public func size(&const self) -> usize { /* ... */ }
    public func align(&const self) -> usize { /* ... */ }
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
    public func __deref__(&const self) -> &const T { /* ... */ }
    public func __deref__(&self) -> &T { /* ... */ }
    public func intoRaw(self) -> *T { /* ... */ }
    public func take(self) -> T { /* ... */ } // 当 isMovable(T)
}

// 单线程与多线程原子引用计数智能指针及弱引用（基于统一引用计数控制块实现）
template[T: type] public struct Rc { /* make, fromValue, strongCount, weakCount, asPtr, get, getMut, __deref__, ptrEq, clone, downgrade */ }
template[T: type] public struct Weak { /* strongCount, weakCount, ptrEq, upgrade, clone */ }
template[T: type] public struct Arc { /* make, fromValue, strongCount, weakCount, asPtr, get, getMut, __deref__, ptrEq, clone, downgrade */ }
template[T: type] public struct ArcWeak { /* strongCount, weakCount, ptrEq, upgrade, clone */ }

// 固定块大小空闲链表池分配器
#[noncopyable]
public struct PoolAllocator {
    public func __construct__(&self, blockSize: usize, blockAlign: usize = 8, blocksPerChunk: usize = 64) -> void { /* ... */ }
    public func allocBlock(&self) -> *u8 { /* ... */ }
    public func freeBlock(&self, ptr: *u8) -> void { /* ... */ }
    public func allocatedBlocks(&const self) -> usize { /* ... */ }
    public func chunkCount(&const self) -> usize { /* ... */ }
}
```

调用方须遵守底层指针所有权契约：`Box.fromRaw` 只接受由配对 `new`/`intoRaw` 产生的有效独占指针；`PoolAllocator.freeBlock` 只接受来自同一池实例且当前已分配的块指针，不得重复释放或传入外部指针，违约属未定义行为。

## 内部可变性

单线程内部可变单元 [`Cell[T]`](core.md#基础协议与结果类型) 与并发原语 `RawMutex`、`Mutex[T]`、`Atomic[T]` 通过 `#[mutable]` 字段保存可变状态。字段访问与编译期只读限制见 [`place-const-value`](../semantic/03-memory-and-ownership.md#place-const-value)。

### 互斥锁

`std.concurrency` 提供底层非递归互斥锁 `RawMutex`（返回 `RawMutexGuard`）以及封装受保护数据所有权的泛型 `Mutex[T]`（返回 `MutexGuard[T]`）。加锁与解锁的同步关系见 [`basic-memory-model`](../semantic/01-basic-concepts.md#basic-memory-model)。加锁成功时创建对应守卫，它借用该锁并独占解锁责任。移动守卫时一并转移解锁责任。加锁和解锁只在运行期进行。

```ink
#[noncopyable, nonmovable]
public struct RawMutex {
    // 创建未锁定的互斥锁。
    public func __construct__(&self) -> void { /* ... */ }

    // 等待取得锁并返回守卫。
    public func lock(&const self) -> RawMutexGuard { /* ... */ }

    // 立即尝试取得锁，成功时返回守卫。
    public func tryLock(&const self) -> optional[RawMutexGuard] { /* ... */ }

    // 销毁互斥锁。
    public func __deinit__(&self) -> void { /* ... */ }
}

#[noncopyable]
public struct RawMutexGuard {
    // 先释放目标原来持有的锁，再接管 other 的解锁责任。other 不再负责解锁。
    public func __move_assign__(&self, other: &Self) -> void { /* ... */ }

    // 仍负有解锁责任时释放锁。
    public func __deinit__(&self) -> void { /* ... */ }
}

template[T: type]
#[noncopyable, nonmovable]
public struct Mutex {
    public func __construct__(&self, value: T) -> void { /* ... */ } // 当 isMovable(T)
    public func lock(&const self) -> MutexGuard[T] { /* ... */ }
    public func tryLock(&const self) -> optional[MutexGuard[T]] { /* ... */ }
    public func getMut(&self) -> &T { /* ... */ }
}

template[T: type]
#[noncopyable]
public struct MutexGuard {
    public func get(&const self) -> &const T { /* ... */ }
    public func getMut(&self) -> &T { /* ... */ }
    public func __deref__(&const self) -> &const T { /* ... */ }
    public func __deref__(&self) -> &T { /* ... */ }
    public func __move_assign__(&self, other: &Self) -> void { /* ... */ }
}
```

锁已被持有时，`tryLock` 返回无值，包括持有线程自己尝试的情形。守卫的静态诊断见 [`drop-guard-checks`](../semantic/04-calls-and-lifecycle.md#drop-guard-checks)（同时覆盖 `RawMutexGuard`、`MutexGuard[T]`、`RwLockReadGuard[T]`、`RwLockWriteGuard[T]` 与 `AsyncMutexGuard[T]`）。`MutexGuard[T]` 不对外暴露底层可写 `RawMutexGuard`，可直接传入 `Condvar.wait`/`waitTimeout`/`waitWhile`。通过静态检查后，持有线程再次调用 `lock`、在其他线程释放守卫持有的锁（含[移动赋值](../semantic/03-memory-and-ownership.md#mem-move-assign)和[析构](../semantic/04-calls-and-lifecycle.md#drop-order)中的释放）、销毁仍被持有或仍有等待者的锁，均触发运行期契约陷阱。销毁期间还须保证没有其他并发访问，见 [`basic-memory-model`](../semantic/01-basic-concepts.md#basic-memory-model)。`RawMutex`/`Mutex[T]`、`Barrier`、`Latch` 与 `Semaphore` 的释放/通知路径满足交接后销毁（handoff-destruction）安全。

下例用[匿名声明](../semantic/03-memory-and-ownership.md#place-category)或[条件头绑定](../semantic/05-expressions-and-flow.md#flow-if-init)持有守卫，并演示通过 `Mutex[i32]` 直接访问受保护数据。

```ink
func increment(mu: &const RawMutex, value: &i32) -> void {
    const _ = mu.lock();
    value += 1;             // 若上一行写成 _ = mu.lock();，会告警，执行到这里时已解锁
}                           // 守卫析构，解锁

func incrementOwned(mu: &const Mutex[i32]) -> void {
    var guard = mu.lock();
    guard.getMut() += 1;
}

func tryIncrement(mu: &const RawMutex, value: &i32) -> void {
    // if (mu.tryLock().hasValue()) { value += 1; }  // 告警，进入分支前已解锁
    if (const guard = mu.tryLock(); guard.hasValue()) {
        value += 1;         // 持锁
    }
}

func localLock() -> void {
    var mu = RawMutex();
    var guard: RawMutexGuard;  // 若将声明移到 mu 之前，退出时 mu 先于持锁的 guard 析构，编译错误
    guard = mu.lock();
}
```

设 `a`、`b` 为两把不同的锁，当前线程均未持有。在 `var guard = a.lock(); guard = b.lock();` 中，先取得 `b`，再释放 `a`。离开作用域时 `guard` 释放 `b`。若不希望同时持有两把锁，可先对[含守卫的可选值](optional.md#可选值)调用 `reset()`，再尝试取得下一把锁。

### 内存序与线程栅栏

`MemoryOrder`、`atomicThreadFence`、`Atomic[T]` 与 `AtomicPtr[T]` 定义在 `std.atomic` 中，并由 `std.concurrency` 重导出。`MemoryOrder` 是普通枚举。原子访问和线程栅栏只在运行期执行，内存序可以是运行期值。各序的效果见 [`basic-atomic-order`](../semantic/01-basic-concepts.md#basic-atomic-order)。

```ink
public enum MemoryOrder {
    case Relaxed, Consume, Acquire, Release, AcqRel, SeqCst;
}

public func atomicThreadFence(order: MemoryOrder) -> void { /* ... */ }
public func spinLoopHint() -> void { /* ... */ }
```

`atomicThreadFence` 使用指定的序执行[线程栅栏](../semantic/01-basic-concepts.md#basic-atomic-fence)；`spinLoopHint` 向运行时/CPU 提示当前处于自旋等待循环。下表是调用前置条件，违反时行为未定义。

| 操作或参数 | 允许的内存序 |
| --- | --- |
| `load` 的 `order`，以及 `compareExchange*` 的 `failure` | `Relaxed`、`Consume`、`Acquire`、`SeqCst` |
| `store` | `Relaxed`、`Release`、`SeqCst` |
| `exchange`、`compareExchange*` 的 `order` 或 `success`、`atomicThreadFence` | 全部 |

### 原子值

`std.atomic.Atomic[T]` 构造完成后可执行下列[原子操作](../semantic/01-basic-concepts.md#basic-atomic-order)。类型分类见 [`TypeKind`](../semantic/10-reflection.md#reflect-type-kind)。各参数的取值范围见[内存序与线程栅栏](#内存序与线程栅栏)。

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

    public func compareExchangeWeak(&const self, expected: T, desired: T, order: MemoryOrder = MemoryOrder.SeqCst) -> bool { /* ... */ }
    public func compareExchangeWeak(&const self, expected: T, desired: T, success: MemoryOrder, failure: MemoryOrder) -> bool { /* ... */ }

    public func compareExchangeWeakObserved(&const self, expected: T, desired: T, order: MemoryOrder = MemoryOrder.SeqCst) -> tuple[bool, T] { /* ... */ }
    public func compareExchangeWeakObserved(&const self, expected: T, desired: T, success: MemoryOrder, failure: MemoryOrder) -> tuple[bool, T] { /* ... */ }

    // 以 CAS 循环尝试按 f 更新当前值，返回旧值或无值。
    public func fetchUpdate(&const self, setOrder: MemoryOrder, fetchOrder: MemoryOrder, f: func(T) -> optional[T]) -> optional[T] { /* ... */ }
}

template[T: type]
#[noncopyable, nonmovable]
public struct AtomicPtr {
    public func __construct__(&self, ptr: *T = nullptr) -> void { /* ... */ }
    public func load(&const self, order: MemoryOrder = MemoryOrder.SeqCst) -> *T { /* ... */ }
    public func store(&const self, ptr: *T, order: MemoryOrder = MemoryOrder.SeqCst) -> void { /* ... */ }
    public func exchange(&const self, ptr: *T, order: MemoryOrder = MemoryOrder.SeqCst) -> *T { /* ... */ }
    public func compareExchange(&const self, expected: *T, desired: *T, order: MemoryOrder = MemoryOrder.SeqCst) -> bool { /* ... */ }
    public func compareExchange(&const self, expected: *T, desired: *T, success: MemoryOrder, failure: MemoryOrder) -> bool { /* ... */ }
    public func compareExchangeObserved(&const self, expected: *T, desired: *T, order: MemoryOrder = MemoryOrder.SeqCst) -> tuple[bool, *T] { /* ... */ }
    public func compareExchangeObserved(&const self, expected: *T, desired: *T, success: MemoryOrder, failure: MemoryOrder) -> tuple[bool, *T] { /* ... */ }
    public func compareExchangeWeak(&const self, expected: *T, desired: *T, order: MemoryOrder = MemoryOrder.SeqCst) -> bool { /* ... */ }
    public func compareExchangeWeak(&const self, expected: *T, desired: *T, success: MemoryOrder, failure: MemoryOrder) -> bool { /* ... */ }
    public func compareExchangeWeakObserved(&const self, expected: *T, desired: *T, order: MemoryOrder = MemoryOrder.SeqCst) -> tuple[bool, *T] { /* ... */ }
    public func compareExchangeWeakObserved(&const self, expected: *T, desired: *T, success: MemoryOrder, failure: MemoryOrder) -> tuple[bool, *T] { /* ... */ }
    public func fetchUpdate(&const self, setOrder: MemoryOrder, fetchOrder: MemoryOrder, f: func(*T) -> optional[*T]) -> optional[*T] { /* ... */ }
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

对 `bool` 类型，`Atomic[bool]` 提供 `fetchAnd`、`fetchOr`、`fetchXor`、`fetchNand`；对整数类型，`Atomic[T]` 提供 `fetchAdd`、`fetchSub`、`fetchAnd`、`fetchOr`、`fetchXor`、`fetchMax`、`fetchMin` 原子读改写操作。`std.concurrency` 另提供 `AtomicBool`、`AtomicI8`/`U8`、`AtomicI16`/`U16`、`AtomicI32`/`U32`、`AtomicI64`/`U64`、`AtomicIsize`/`Usize` 常用别名及 `spinLoopHint` 重导出。

### 高级并发原语与线程

`std.concurrency` 在 `RawMutex`、`Mutex[T]` 与重导出的 `std.atomic` 原语之上，提供读写锁、条件变量、同步原语、操作系统线程与同步通道：

```ink
// 底层与封装数据所有权的读写锁
#[noncopyable, nonmovable]
public struct RawRwLock { /* readLock, tryReadLock, readUnlock, writeLock, tryWriteLock, writeUnlock */ }
template[T: type] #[noncopyable, nonmovable]
public struct RwLock { /* read -> RwLockReadGuard[T], tryRead, write -> RwLockWriteGuard[T], tryWrite, getMut */ }

// 条件变量（支持 &RawMutexGuard 与 &MutexGuard[T]）、计数信号量、同步屏障与倒计时门闩
#[noncopyable, nonmovable] public struct Condvar { /* wait, waitTimeout, waitWhile, notifyOne, notifyAll */ }
#[noncopyable, nonmovable] public struct Semaphore { /* acquire, tryAcquire, release, available */ }
#[noncopyable, nonmovable] public struct Barrier { /* wait -> bool */ }
#[noncopyable, nonmovable] public struct Latch { /* countDown, wait, remaining */ }

// 一次性与惰性初始化
#[noncopyable, nonmovable] public struct Once { /* callOnce, isCompleted */ }
template[T: type] #[noncopyable, nonmovable] public struct OnceCell { /* isInitialized, get, getMut, take, set, getOrInit, getOrTryInit */ }
template[T: type] #[noncopyable, nonmovable] public struct LazyLock { /* isInitialized, get, __deref__ */ }

// 操作系统线程与线程局部原始指针槽位
template[T: type] #[noncopyable] public struct ThreadJoinHandle { /* isJoinable, join(self) -> T, detach(self) */ }
public using VoidThreadHandle = ThreadJoinHandle[void];

public struct Thread {
    template[T: type] public static func trySpawn(f: func() -> T) -> Result[ThreadJoinHandle[T], IoError] { /* ... */ }
    template[T: type] public static func spawn(f: func() -> T) -> ThreadJoinHandle[T] { /* ... */ }
    public static func trySpawnVoid(f: func() -> void) -> Result[VoidThreadHandle, IoError] { /* ... */ }
    public static func spawnVoid(f: func() -> void) -> VoidThreadHandle { /* ... */ }
    public static func currentId() -> u64 { /* ... */ }
    public static func yieldNow() -> void { /* ... */ }
    public static func sleep(duration: Duration) -> void { /* ... */ }
}

#[noncopyable] public struct ThreadLocalPtr { /* withDestructor(NativeTlsDestructor), get -> *u8, set(*u8) */ }

// 多生产者多消费者有界/无界同步通道与一次性单次消费通道
public enum TryRecvError { case Empty, Disconnected; }
public enum TrySendErrorKind { case Full, Disconnected; }
template[T: type] where (isMovable(T)) public struct SendError { public var value: T; public func intoValue(self) -> T { /* ... */ } }
template[T: type] where (isMovable(T)) public struct TrySendError { public var kind: TrySendErrorKind; public var value: T; /* isFull, isDisconnected, intoValue */ }

// Sender: send, sendResult, trySend, trySendResult, sendTimeout, close, isClosed, clone
// Receiver: recv, tryRecv, tryRecvResult, recvTimeout, recvTimeoutResult, len, isClosed, __iter__, clone
template[T: type] where (isMovable(T))
public func channel(capacity: usize = 0) -> tuple[Sender[T], Receiver[T]] { /* ... */ }
template[T: type] where (isMovable(T))
public func unboundedChannel() -> tuple[Sender[T], Receiver[T]] { /* ... */ }
template[T: type] where (isMovable(T))
public func boundedChannel(capacity: usize) -> tuple[Sender[T], Receiver[T]] { /* ... */ } // capacity == 0 触发契约陷阱
template[T: type] where (isMovable(T))
public func oneshot() -> tuple[OneshotSender[T], OneshotReceiver[T]] { /* ... */ }
```

`OneshotSender[T]` 与 `OneshotReceiver[T]` 均不可拷贝：`send(self, value: T) -> bool` 与 `recv(self) -> optional[T]` 按值消费句柄以强制单次发送/接收语义，`tryRecv(&self) -> optional[T]` 用于非阻塞轮询。`Thread.sleep(duration)` 阻塞当前操作系统线程指定时长（协程异步休眠见 [`std.task.sleep`](task.md#让出与定时等待)）。Ink 不在类型系统中自动推导 `Send`/`Sync` 约束；调用方通过 `Thread.spawn`、`Arc[T]` 或通道跨线程共享或转移数据时，须自行保证无非同步数据竞争（例如避免在多线程间无保护共享 `Arc[Cell[T]]` 或借用已过期栈变量）。
