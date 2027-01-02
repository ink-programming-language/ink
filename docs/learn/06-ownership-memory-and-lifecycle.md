# 第 06 章：内存模型、所有权、RAII 与生命周期

**学习目标**：
- 建立 Ink 的核心内存心智模型：值语义、确定性 RAII（无 GC）、三类地点与 `unmanaged` 分类。
- 彻底区分引用（`&T`/`&const T`）与原生指针（`*T`/`*const T`），熟练使用 `->`、`?.` 与 `orelse`。
- 掌握深度不可变 `const` 与 `#[mutable]` 内部可变性。
- 掌握破坏性 `move(x)`（绑定移出 vs 手动移出）、`#[nonmovable]` 与保证就地构造。
- 精通拷贝/赋值四件套协议（`__copy__`、`__assign__`、`__move_assign__`、`__deinit__`）与 `#[noncopyable]`。
- 精通两阶段构造（`__construct__` → `__init__`）、精确析构顺序与 `defer` 清理。
- 掌握堆内存管理（`new`、`new[ptr]`、`delete`、`allocArray`/`freeArray`、`std.memory` 智能指针、`#[globalAllocator]`）及静态检查与 UB 边界。

**前置知识**：[第 05 章：结构体、枚举、联合体与错误处理](05-structs-enums-unions-and-errors.md)。

---

## 6.1 核心心智模型：无 GC、确定性 RAII 与三类地点

Ink 的内存模型介于 C++ 与 Rust 之间，核心思想非常直白：

1. **所有对象默认按值内联存储，离开作用域确定性析构**：无论是 `struct` 还是 `class`，都在栈帧、宿主字段或数组中直接存放，没有垃圾回收器（GC），资源释放的时机 100% 可预测（[`mem-struct-value`](../semantic/03-memory-and-ownership.md#mem-struct-value)、[`mem-class-raii`](../semantic/03-memory-and-ownership.md#mem-class-raii)）。
2. **每个表达式都有静态“地点分类”**（[`place-category`](../semantic/03-memory-and-ownership.md#place-category)）：
   - **`MutablePlace`**（可写左值）：`var` 变量、按值形参、`&T` 绑定、`*T` 解引用、`mut_slice` 元素、`#[mutable]` 字段。
   - **`ConstPlace`**（只读左值）：`const` 变量、`&const T` 绑定、`*const T` 解引用、`slice` 元素、闭包值捕获。
   - **`Rvalue`**（右值）：字面量、构造表达式、运算结果、按值函数返回值、`move(x)`。
3. **`unmanaged` 语义分类**（[`mem-unmanaged-def`](../semantic/03-memory-and-ownership.md#mem-unmanaged-def)）：并非关键字，而是由编译期原语 `isUnmanaged(T)` 查询的性质——表示运行期值类型平凡按位可拷贝、平凡可析构、无 `class` 虚指针、可移动且无内部可变性（如数值/`bool`/`char` 等运行期标量、非纯编译期目标的原生指针、纯值结构体；注意 `void`、`slice`、引用和纯编译期类型均不属于 `unmanaged`）。

---

## 6.2 引用、原生指针、判空链 `?.` 与 `orelse`

### 引用（`&T` / `&const T`）vs 原生指针（`*T` / `*const T`）

| 维度 | 引用 `&T` / `&const T` | 原生指针 `*T` / `*const T` |
| --- | --- | --- |
| 可否为空 | **不可为空**（无 `nullptr`） | **可为 `nullptr`** |
| 可否重绑 | 不可重绑（局部引用必须写 `const r: &T = x;`） | 可重绑（`var p: *T = &x; p = &y;`） |
| 成员访问 | 透明访问：`r.field` | 显式解引用：`p->field` 或 `(*p).field`（`p.method()` 调指针自身方法如 `p.add(1)`！） |
| 允许位置 | 形参、方法接收者、返回值、局部 `const`、`struct`/`class` 的 `const` 字段、元组元素、闭包引用捕获、`Task[&T]`、`for-in` / `comptime for` | 几乎所有值位置（含变量、数组、全局变量；单槽非接口指针可跨 FFI） |
| 指针算术 | 不支持 | 单槽指针支持 `p.add(delta)`、`p.byteOffset(bytes)`、`p.alignUp(align)`、`p.addr()`、`(*T).fromAddr(addr)` |

> [!WARNING]
> **引用衰减规则**（[`place-const-ref-view`](../semantic/03-memory-and-ownership.md#place-const-ref-view)）：如果一个函数返回 `&T`，而你写成 `var copy = getRef();`（省略了类型标注），`copy` 会自动衰减并**拷贝**成一个独立值 `T`！要保留引用本身，必须显式写 `const r: &T = getRef();`。

### 指针判空链 `?.` 与回退 `orelse`

针对可空的原生指针（含数据指针、接口指针和单槽函数指针 `func_ptr`），Ink 提供了极其简洁的判空链 [`?.`](../semantic/05-expressions-and-flow.md#op-optional-chain) 与空值回退 [`orelse`](../semantic/05-expressions-and-flow.md#op-nullable-ops)：

```ink
struct Node {
    public var value: i32 = 0;
    public var next: *Node = nullptr;
    public var onVisit: func_ptr(i32) -> void = nullptr;
}

func readSecondValue(head: *Node) -> i32 {
    // 若 head 或 onVisit 为空，整个调用与实参求值都会短路跳过
    head?.onVisit?.(head->value);

    // 末步为指针时，短路结果为 nullptr
    const second: *Node = head?.next;

    // 末步为非指针非 void 值时，必须搭配 orelse 提供回退值（或 #[noreturn] 发散）
    return second?.value orelse -1;
}
```

### 深度不可变 `const` 与 `#[mutable]` 内部可变性

- 拥有型 `const`（如 `const p = Point(1.0, 2.0);`）是**深度只读**的，无法修改内部任何普通字段。
- 指针/切片/引用的 `const` 是**浅绑定**：`const p: *i32 = &x;` 表示 `p` 不能改指向别处，但 `*p = 99;` 依然合法；若要禁止修改所指数据，应写 `*const i32`。
- 若逻辑上只读的对象（如缓存、引用计数或互斥锁 `Mutex`）需要修改某个内部状态字段，可在 `struct`/`class` 主定义的非 `comptime`、非引用 `var` 实例字段上标注 [`#[mutable]`](../semantic/03-memory-and-ownership.md#place-const-value)（或使用标准库 [`std.core.Cell[T]`](../std/core.md#基础协议与结果类型)）。注意：含 `#[mutable]` 字段的类型具有传染性（`HasInteriorMut`），在 `comptime` 中禁止经由 `ConstPlace` 修改。

---

## 6.3 破坏性 `move(x)`、`#[nonmovable]` 与就地构造

### 绑定移出 vs 手动移出

Ink 的移动不是 C++ 的“掏空源对象后再析构源对象”，而是**破坏性按位转移（Destructive Move）**（[`mem-raii-move`](../semantic/03-memory-and-ownership.md#mem-raii-move)）：

1. **绑定移出 `move(x)`**（针对局部拥有变量 `x`）：
   - 按位转移所有权为 `Rvalue`，源槽位立刻标记为**已移出**，离开作用域时**不再调用 `x.__deinit__()`**。
   - 后续再读、借用或再次移动 `x` 直接报**语义编译错误**（即使 `x` 是 `i32` 也会拦截！）。
   - 对于 `var x`，可以通过整值重新赋值 `x = NewVal();` 恢复初始化状态。
2. **手动移出 `move(obj.field)` / `move(*p)` / `move(s[i])`**：
   - 会触发 `manual_move` 编译告警，且**宿主仍保留自动析构责任**！
   - 你必须在宿主析构前用 placement new（`new[&obj.field] T(...)`）把该槽位原地重建（详见 [`drop-rebuild`](../semantic/04-calls-and-lifecycle.md#drop-rebuild)）；编译器会在同一函数内静态检查可判定的未恢复槽位并报错。

```ink
#[noncopyable]
struct Buffer {
    public var id: i32;
    public func __deinit__(&self) -> void { /* 释放资源 */ }
}

func demoMove() -> void {
    var a = Buffer(1);
    var b = move(a);         // 绑定移出：b 接管 Buffer(1)，a 标记为已移出
    // _ = a.id;             // 编译错误（语义）：使用已移出的绑定 a
    a = Buffer(2);           // 整值赋值重建 a，现在 a 再次存活
    _ = (move(a), move(b));
}
```

> [!TIP]
> 在普通函数末尾直接写 `return x;` 返回同类型局部拥有变量时：若 `x` **可移动**（非 `#[nonmovable]`）、非 `unmanaged` 且未被活跃 `defer` 直接引用，编译器会自动执行**隐式绑定移出**（等价于 `return move(x);`），无需手写 `move`（详见 [`drop-order`](../semantic/04-calls-and-lifecycle.md#drop-order)）。

### `#[nonmovable]` 与保证就地构造

有些底层对象（如 `Mutex`、自引用结构、`TaskGroup`）一旦落位在内存地址上就绝不能搬移。给类型标上 `#[nonmovable]` 后，编译器静态禁止任何 `move` 和整值赋值——但同时通过**保证就地构造**（Guaranteed In-Place Construction）让你依然可以自然地返回和创建它们：

```ink
from std.concurrency import Mutex;

func makeLockedCounter() -> Mutex[i32] {
    return Mutex[i32](0);      // 直接在调用方的最终目标槽位就地构造，零移动、零拷贝！
}
```

---

## 6.4 拷贝与赋值四件套协议

在 `struct` 或 `class` 主定义中，可以定制 4 个生命周期协议方法（详见 [`mem-copy-protocol`](../semantic/03-memory-and-ownership.md#mem-copy-protocol)–[`mem-move-assign`](../semantic/03-memory-and-ownership.md#mem-move-assign)）：

| 协议方法 | 触发时机 | 关键说明 |
| --- | --- | --- |
| `func __copy__(&const self) -> Self` | 拷贝构造（如 `var b = a;`） | 返回值直接就地构造到目标槽 |
| `func __assign__(&self, other: &const Self) -> void` | 左值拷贝赋值（`dst = src;`） | 必须安全处理自赋值 `x = x;` |
| `func __move_assign__(&self, other: &Self) -> void` | 同型右值赋值（`dst = move(src);`） | 禁止用户直接调用；通常用 `swap` 交换资源指针，返回前须保证 `self` 与 `other` 均处于可安全析构的状态 |
| `func __deinit__(&self) -> void` | 作用域结束 / 显式析构 | 详见下一节 |

**三条核心规则**：
1. **“四件套抑制原则”**：一旦你在当前类型声明了 `__deinit__`、`__copy__`、`__assign__` 或 `__move_assign__` 中的**任意一个**，编译器就会停止自动合成其余缺失的拷贝/赋值方法（防止浅拷贝导致重复释放！仅定义 `__construct__` 或 `__init__` 不会抑制合成）。
2. **`#[noncopyable]`**：显式禁止拷贝构造与拷贝赋值（不阻止 `move` 和 `__move_assign__`），非常适合文件句柄、容器（`List`/`Map`）、`Box[T]` 等独占资源类型。
3. **无 `__move_assign__` 时的回退**：对已初始化对象做右值赋值时，若未声明也无法合成 `__move_assign__`，会回退到 `__assign__`（绝不自动“析构再重建”，以保持对象地址与借用连续性，详见 [`mem-raii-assign`](../semantic/03-memory-and-ownership.md#mem-raii-assign)）。

---

## 6.5 两阶段构造、确定性析构与 `defer`

### 为什么构造分为两阶段：`__construct__` 与 `__init__`？

C++ 在构造函数里允许暴露未完全构造好的 `this` 指针，容易踩到未初始化字段或虚分派陷阱。Ink 把构造拆成了职责截然分开的两阶段（[`init-syntax-scope`](../semantic/04-calls-and-lifecycle.md#init-syntax-scope)–[`init-complete`](../semantic/04-calls-and-lifecycle.md#init-complete)）：

1. **阶段 1：`__construct__(&self, ...) -> void`**（字段落位期）：
   - 必须保证每个直接实例字段在每条正常返回路径上**恰好初始化一次**（重复写入或漏写都报编译错误；内联默认值算 1 次）。
   - **严格禁止暴露 `self`**：不得取 `&self`、不得调用任何实例方法（含 `super.m()`）、不得把 `self` 转成接口或传给其他函数。
   - 若要委托同类另一构造器，须在首条可执行语句调用 `self.__construct__(...)`；非委托的派生类构造器则可在首条可执行语句显式调用 `super(...)` 构造基类（二者互斥）。
2. **阶段 2：`__init__(&self) -> void`**（对象就绪后钩子，可选）：
   - 当最外层 `__construct__` 返回后，所有字段（含派生类字段）已全部就绪且虚表已安装完毕，随后自动从基类到派生类依次执行 `__init__`。
   - 此时可以安全取 `&self`、注册回调、建立自指向指针或调用虚方法！

```ink
#[nonmovable] // 自引用结构应标 #[nonmovable]，防止移动后 selfPtr 指向旧槽位
struct Tracked {
    public var tag: i32;
    public var selfPtr: *const Self;

    public func __construct__(&self, tag: i32) -> void {
        self.tag = tag;
        self.selfPtr = nullptr; // 阶段 1 禁止 &self，先置空
    }

    public func __init__(&self) -> void {
        self.selfPtr = &self;   // 阶段 2 对象已就绪，可安全取地址！
    }
}
```

### 析构顺序与 `defer` 语句

离开任何块作用域（包括正常落出、`return`、`break`、`continue`）时，清理严格按 **LIFO（后进先出）** 执行（[`drop-order`](../semantic/04-calls-and-lifecycle.md#drop-order)、[`drop-raii-aggregate`](../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate)）：

1. 语句级临时对象在语句结束时按构造逆序销毁。
2. 块内局部变量与已执行到的 `defer` 语句按声明/注册的严格逆序交错执行（先返回槽求值，再跑块内 `defer` 与局部 `__deinit__`，再按逆序销毁按值形参和按值 `self`）。
3. 结构体/类析构固定三步：执行本级 `__deinit__` → （派生类回退 `vptr` 到基类，随后）按声明逆序析构本级字段 → 递归析构基类。

```ink
from std.io import println;

func work(ok: bool) -> i32 {
    println("1. acquire");
    defer println("3. cleanup (always runs on exit)");

    if (!ok) {
        println("2. early exit");
        return -1; // 离开前仍会执行 defer！
    }
    println("2. normal work");
    return 0;
}
```

> [!NOTE]
> **`defer` 的两条边界**（[`drop-defer-control`](../semantic/04-calls-and-lifecycle.md#drop-defer-control)）：
> 1. 禁止用 `return` / `break` / `continue` 跳出 `defer` 块；`defer` 体是同步的，禁止出现 `await` 或 `yield`。
> 2. 在 `defer` 存活期间，被 `defer` 直接引用的外层局部变量禁止执行绑定移出 `move(x)`（防止清理时读到已移出的空槽）。

---

## 6.6 堆内存管理与智能指针

Ink 提供从底层手动堆分配到高层 RAII 智能指针的完整工具箱：

### 1. 语言内置堆原语（[`mem-new-delete`](../semantic/03-memory-and-ownership.md#mem-new-delete)）

```ink
// 单对象堆分配与释放（注意：Ink 没有 C++ 的 new T[n] 语法！）
const p: *Point = new Point(3.0, 4.0);
p->translate(1.0, 2.0);
delete p;                      // 触发动态析构并释放内存（delete nullptr 是安全空操作）

// 动态堆数组：使用 Prelude 中的 allocArray / freeArray
const arr: mut_slice[i32] = allocArray[i32](10);      // 默认构造（全 0）
arr[0] = 42;
freeArray(arr);                // 逆序析构元素并释放

// 原始未初始化缓冲区 + placement new（写自定义容器时使用）
const raw: mut_slice[Point] = allocBuffer[Point](1);
const slot = new[raw.asMutPtr()] Point(1.0, 2.0);     // 原地构造，不分配内存
slot->__deinit__();                                   // 显式析构对象
freeBuffer[Point](raw);                               // 释放未初始化缓冲区
```

### 2. 日常首选：`std.memory` 智能指针与分配器

实际业务代码很少需要手写 `new` / `delete`，推荐优先使用 [`std.memory`](../std/memory.md#低层内存操作与智能指针) 提供的 RAII 包装（在 `ink.toml` 中声明 `"std.memory" = { sysroot = true }`）：

- **`Box[T]`**：独占堆所有权（`#[noncopyable]`），支持不可移动类型，离开作用域自动析构释放。
- **`Rc[T]` / `Weak[T]`**：单线程引用计数共享指针与弱引用。
- **`Arc[T]` / `ArcWeak[T]`**：多线程原子引用计数共享指针与弱引用。
- **`Arena`** / **`PoolAllocator`**：批量区域分配器（适合编译器 AST、帧内临时对象）与固定块对象池。

```ink
from std.memory import Box, Rc;

func smartPtrDemo() -> i32 {
    var boxed = Box[i32].fromValue(100);
    *boxed += 23;                        // 支持 __deref__

    const shared1 = Rc[i32].fromValue(*boxed);
    const shared2 = shared1.clone();     // 强引用计数变为 2
    return *shared2;                     // 离开作用域自动递减计数并释放
}
```

### 3. 定制全局分配器：`#[globalAllocator]`

程序级最多可声明一个 `#[globalAllocator] const Alloc: MyAlloc = MyAlloc();`，只需提供 `alloc(&const self, size: usize, align: usize) -> *u8` 和 `free(&const self, ptr: *u8, size: usize, align: usize) -> void`（详见 [`mem-new-delete`](../semantic/03-memory-and-ownership.md#mem-new-delete)），即可接管所有 `new`/`delete`/`allocBuffer`/`string` 的堆分配。

---

## 6.7 生命周期检查与未定义行为（UB）契约

Ink **没有 Rust 式的跨函数借用检查器，也没有 `unsafe` 块**（详见 [`escape-lifetime`](../semantic/03-memory-and-ownership.md#escape-lifetime) 与 [`escape-ub-contract`](../semantic/03-memory-and-ownership.md#escape-ub-contract)）。编译器会在编译期拦截最常见的一批静态错误，其余契约由程序员保证：

### 编译器静态拦截（编译错误）
- 使用已移出的局部绑定（`move(x)` 之后读/借 `x`）。
- 同一函数内通过不可重绑的直接别名（`const r: &T = x;`、`const p = &x;`）在 `move(x)` 后访问失效槽位。
- 返回直接借用局部变量、按值形参或临时值的引用 `&T`/`&const T` 或非空切片（例如 `func bad() -> &i32 { var x: i32 = 1; return x; }`）。
- 把临时数组的切片存入局部变量（例如 `var s: slice[i32] = [1, 2];`——切片不延长临时数组寿命！但 `const r: &const array[i32, 2] = [1, 2];` 合法，因为局部只读引用延长临时数组寿命至块尾）。
- 手动移出后，沿同一函数正常路径可确定在自动清理前未用 `new[p]` 恢复槽位（显式 `__deinit__` 后未恢复同样违约，运行期属 UB、`comptime` 报错）。

### 程序员需遵守的运行期契约（违反属 UB）
- 解引用 `nullptr` 或越界指针；悬垂指针/悬垂引用/经中间变量间接逃逸的借用访问。
- 重复 `delete`、对非 `new` 分配的指针执行 `delete`，或对截断子切片调用 `freeArray` / `freeBuffer`。
- 访问联合体未激活字段（非平凡联合体）、跨线程数据竞争（第 16 章）。

---

## 6.8 常见陷阱速查

| 误区 | 阶段与原因 | 正确做法 |
| --- | --- | --- |
| 在 `__construct__` 中调用 `self.helper()` 或取 `&self` | 语义编译错误：阶段 1 禁止暴露未就绪的 `self` | 把依赖完整 `self` 的逻辑移入 `__init__(&self)` |
| 写了 `__deinit__` 后直接 `var b = a;` 拷贝对象 | 语义编译错误：定义 `__deinit__` 抑制了默认 `__copy__` 合成 | 按需显式实现 `__copy__`/`__assign__`，或改用 `move(a)` |
| `var s: slice[i32] = [1, 2, 3];` | 语义编译错误：临时数组在语句末销毁，切片会悬垂 | 先把数组存成局部变量 `const a: array[i32, 3] = [1, 2, 3]; const s: slice[i32] = a;` |
| `var r = getRef();` 误以为改写 `r` 会改原对象 | 语义行为：无类型标注会触发引用衰减并拷贝 | 显式标注 `const r: &T = getRef();` |
| 用 `new Point[10]` 申请堆数组 | 语法错误：Ink 没有 `new T[n]`，placement new 的 `[ptr]` 位于类型名之前且仍须后接 `(...)` | 使用 `allocArray[Point](10)` + `freeArray` 或 `List[Point]` |
| `p.__deinit__()` 误以为析构了 `*p` 所指对象 | 语义误用：`p.__deinit__()` 结束的是指针值 `p` 自身 | 析构所指对象应写 `p->__deinit__()` 或 `(*p).__deinit__()` |

---

## 6.9 动手练习

1. 编写一个 `#[noncopyable]` 结构体 `IntBuf`，内部用 `allocBuffer[i32]` 管理一段动态缓冲区，完整实现 `__construct__`、`__move_assign__` 和 `__deinit__`，并通过打印日志观察创建、移动赋值与作用域退出时的确定性清理顺序。
2. 写一个带 `defer` 与提前 `return` 的函数，验证多条 `defer` 与局部 RAII 对象之间的精确 LIFO 执行次序。
3. 构造一个简单链表节点 `Node`，演示通过 `head?.next?.value orelse 0` 安全遍历可能为空的节点链。

---

## 规范参考

- [地点分类 `place-category`](../semantic/03-memory-and-ownership.md#place-category)、[深度只读与 `#[mutable]`](../semantic/03-memory-and-ownership.md#place-const-value)、[浅绑定与引用衰减](../semantic/03-memory-and-ownership.md#place-const-ref-view)
- [拷贝与赋值协议 `mem-copy-protocol`](../semantic/03-memory-and-ownership.md#mem-copy-protocol)、[移动 `mem-raii-move`](../semantic/03-memory-and-ownership.md#mem-raii-move)、[赋值与重建 `mem-raii-assign`](../semantic/03-memory-and-ownership.md#mem-raii-assign)、[`unmanaged`](../semantic/03-memory-and-ownership.md#mem-unmanaged-def)
- [堆管理 `mem-new-delete`](../semantic/03-memory-and-ownership.md#mem-new-delete)、[寿命 `escape-lifetime`](../semantic/03-memory-and-ownership.md#escape-lifetime) 与 [UB 契约 `escape-ub-contract`](../semantic/03-memory-and-ownership.md#escape-ub-contract)
- [两阶段构造 `init-definite`](../semantic/04-calls-and-lifecycle.md#init-definite) / [`init-complete`](../semantic/04-calls-and-lifecycle.md#init-complete)、[析构顺序 `drop-order`](../semantic/04-calls-and-lifecycle.md#drop-order)、[`__deinit__`](../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate) 与 [槽位恢复 `drop-rebuild`](../semantic/04-calls-and-lifecycle.md#drop-rebuild)
- [指针判空链 `op-optional-chain`](../semantic/05-expressions-and-flow.md#op-optional-chain) 与 [`orelse`](../semantic/05-expressions-and-flow.md#op-nullable-ops)
- [`std.memory` 智能指针与分配器](../std/memory.md#低层内存操作与智能指针)

---

上一章：[第 05 章：结构体、枚举、联合体与错误处理](05-structs-enums-unions-and-errors.md) ｜ 下一章：[第 07 章：闭包（Lambda）与运算符重载协议](07-closures-and-operators.md)
