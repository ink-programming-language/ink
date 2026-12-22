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
}
```

`alloc` 的元素类型、容量上限、超限处理和零长度结果同 [`allocBuffer`](../semantic/03-memory-and-ownership.md#mem-new-delete)。有目标 ABI 布局时按 `T` 对齐，纯编译期元素按[逻辑槽位](../semantic/08-comptime-and-metaprog.md#ct-slot-addressing)寻址。

调用者用[切片首地址](builtin.md#切片)定位槽位并[就地构造](../semantic/03-memory-and-ownership.md#mem-new-delete)对象，不单独释放分配器借出的存储。`reset()` 不逐个析构对象。调用者须在释放前完成 [`freeBuffer` 要求的对象清理](../semantic/03-memory-and-ownership.md#mem-new-delete)，包括[移动赋值](../semantic/03-memory-and-ownership.md#mem-move-assign)前对目标旧缓冲区的清理。接管缓冲区不移动其中的对象。

## 内部可变性

`Mutex` 和 `Atomic[T]` 通过 `#[mutable]` 字段保存可变状态。字段访问与编译期只读限制见 [`place-const-value`](../semantic/03-memory-and-ownership.md#place-const-value)。

### 互斥锁

`Mutex` 是非递归互斥锁。加锁成功时创建 `MutexGuard`，它借用该锁并独占解锁责任。移动守卫时一并转移解锁责任。加锁和解锁只在运行期进行。

```ink
#[noncopyable, nonmovable]
public struct Mutex {
    // 创建未锁定的互斥锁。
    public func __construct__(&self) -> void { /* ... */ }

    // 等待取得锁并返回守卫。调用前，当前线程须未持有该锁。
    public func lock(&const self) -> MutexGuard { /* ... */ }

    // 立即尝试取得锁。成功时返回守卫，锁已被持有时返回无值。
    public func tryLock(&const self) -> optional[MutexGuard] { /* ... */ }

    // 销毁互斥锁。此时须已解锁，且没有线程等待或访问该锁。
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

守卫在[移动赋值](../semantic/03-memory-and-ownership.md#mem-move-assign)或[析构](../semantic/04-calls-and-lifecycle.md#drop-order)中释放锁时，必须在取得该锁的线程中执行。下例对比[匿名声明和丢弃结果](../semantic/03-memory-and-ownership.md#place-category)。

```ink
func increment(mu: &const Mutex, value: &i32) -> void {
    const _ = mu.lock();
    value += 1;             // 持锁。若上一行写成 _ = mu.lock();，执行到这里时已解锁
}                           // 守卫析构，解锁
```

设 `a`、`b` 为两把不同的锁，当前线程均未持有。在 `var guard = a.lock(); guard = b.lock();` 中，先取得 `b`，再释放 `a`。离开作用域时 `guard` 释放 `b`。若不希望同时持有两把锁，可先对[含守卫的可选值](optional.md#可选值)调用 `reset()`，再尝试取得下一把锁。

### 原子值

`Atomic[T]` 构造完成后，针对同一实例的每次读、写或读改写都是一次不可分割的运行期操作。类型分类见 [`TypeKind`](../semantic/10-reflection.md#reflect-type-kind)。

```ink
template[T: type] where (T == bool || typeInfo(T).kind == TypeKind.Int || typeInfo(T).kind == TypeKind.UInt)
#[noncopyable, nonmovable]
public struct Atomic {
    // 以 value 初始化。
    public func __construct__(&self, value: T) -> void { /* ... */ }

    // 读取当前值。
    public func load(&const self) -> T { /* ... */ }

    // 写入新值。
    public func store(&const self, value: T) -> void { /* ... */ }

    // 写入新值并返回旧值。
    public func exchange(&const self, value: T) -> T { /* ... */ }

    // 当前值等于 expected 时写入 desired 并返回 true，否则保持原值并返回 false。
    public func compareExchange(&const self, expected: T, desired: T) -> bool { /* ... */ }
}
```

互斥锁与原子操作对其他存储访问的排序和可见性见[并发内存模型](../semantic/01-basic-concepts.md#basic-exec-order)。
