# 03. 内存模型、RAII 析构、`new` / `delete`、破坏性移动与寿命契约 `[DONE]`

本册定义 Ink 的无 GC 确定性 RAII 内存模型（C++ 风格值/内联 `class` 与 `struct`、`new` / `delete` 手动堆管理、破坏性移动 `move(expr)`、覆盖赋值析构与无标签 `union` POD）、`unmanaged` 类型、地点分类、可变性，以及对象寿命与**不保证内存安全**的未定义行为（UB）契约。

- **前置参考**：[02-types-and-conversions.md](02-types-and-conversions.md)（`slice`/`mut_slice`/`*T`/`*const T`/`*Interface`/`&T`/`&const T`/`string`/`RuntimeTypeInfo` 与隐式转换）
- **后续关联**：[04-calls-and-lifecycle.md](04-calls-and-lifecycle.md)（传参、构造、确定性析构 `__deinit__`、`defer` 与闭包捕获）

---

## 1. RAII 内存模型、`new` / `delete`、破坏性移动与覆盖赋值

### mem-class-raii

**`class` 的 C++ 风格值/内联 RAII 与虚析构** `[DONE]`

Ink 不引入垃圾回收（GC）、引用计数或非确定性 Finalizer，所有栈/内联对象与 RAII 资源的生命周期一律由 **C++ 风格确定性 RAII 与 `__deinit__`** 管理；动态堆对象由 **`new` / `delete`**（见 [`mem-new-delete`](#mem-new-delete)）或基于 `*T` + `__deinit__` 编写的标准库 / 用户自定义智能指针管理：

- **值/内联存储与虚分派**：
  - `class` 与 `struct` 一样默认采用**值/内联存储**（可直接分配于栈帧或按值内联嵌套在 `struct` / `class` / `array` / `tuple` 中），区别在于 `class` 支持单基类继承、虚表指针（`vptr`）、虚方法分派（[`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch)）与隐式虚析构（[`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)）；
  - `class` 实例离开作用域、被覆盖赋值或经 `delete` 销毁时，按确定性顺序自动执行 `__deinit__`、本级字段逆序析构与基类析构。
- **禁止按值对象切片（No Object Slicing）**：
  - 禁止将派生类 `Derived` 按值隐式或显式 `cast` 赋给或传给基类 `Base` 值槽位（[`conv-implicit-polymorphic`](02-types-and-conversions.md#conv-implicit-polymorphic)）；
  - 禁止通过非 `#[final]` 的多态基类引用（`&Base` / `&const Base`）或基类指针解引用（`*basePtr`）隐式按值拷贝或整体覆盖赋值（`b = rhs`），避免静默截断派生类字段或破坏动态虚表。
- **多态传递路径**：多态对象按所有权与使用需求分别经 `&const Base` / `&const Interface`（只读引用）、`&Base` / `&Interface`（可变引用）与 `*Base` / `*const Base` / `*Interface` / `*const Interface`（原生指针，含 `new` 分配的堆对象指针及由标准库 `struct` + `__deinit__` 封装的 RAII 智能指针）传递；原生资源释放统一由 `__deinit__`、`delete` 与 `defer` 确定性承载。

```ink
class Animal {
    public var hp: i32 = 100;
    public func speak(&const self) -> string { return "..."; }
    public func __deinit__(&self) -> void {}    // 隐式虚析构
}

class Dog : Animal {
    public var name: string;
    public func __init__(&self, name: string) -> void {
        super();
        self.name = move(name);
    }
    #[override]
    public func speak(&const self) -> string { return self.name; }
    public func __deinit__(&self) -> void {
        // 先执行 Dog.__deinit__，再逆序销毁 self.name，最后调用 Animal.__deinit__
    }
}

func greet(a: &const Animal) -> string {
    return a.speak();                           // 零堆分配动态虚分派
}

func classRaiiDemo() -> void {
    var localDog = Dog(name = "Rex");           // 栈上内联 RAII，离开块确定性析构
    const refAnimal: &const Animal = localDog;  // OK: C++ 风格局部多态只读引用
    _ = greet(refAnimal);                       // OK: 零拷贝传递 &const Animal

    const heapAnimal: *Animal = new Dog(name = "Max"); // OK: *Dog -> *Animal 堆多态指针
    defer delete heapAnimal;                    // OK: 离开作用域经虚析构释放 Dog
    _ = greet(*heapAnimal);                     // OK: 解引用绑定 &const Animal
    // var sliced: Animal = localDog;           // Error: 禁止按值对象切片
}
```

### mem-new-delete

**`new` 堆分配与 `delete` 确定性销毁（C++ 风格手动堆管理）** `[DONE]`

Ink 提供 `new` 与 `delete` 关键字用于显式手动堆内存管理与 Placement 就地构造（对应 BNF `NewExpr ::= 'new' ( '[' Expr ']' )? Type '(' ArgumentList? ')'` 与 `UnaryExpr` 中的 `'delete' UnaryExpr`）。堆内存与标准库 RAII 智能指针均统一分配自进程堆分配器（跨 AOT 与 InkVM 共享，严格尊重包含 [`layout-align`](09-layout-and-ffi.md#layout-align) `#[align(N)]` 过对齐类型在内的目标 `alignof(T)` 对齐要求，见 [`ffi-aot-vm-boundary`](09-layout-and-ffi.md#ffi-aot-vm-boundary)）：

- **常规堆分配 `new Type(args...) -> *T` / `mut_slice[T]`**：
  - **目标类型约束**：
    - 运行期上下文：`Type` 必须为具体定长运行期类型或动态数组 `mut_slice[Elem]`——**禁止** `void`、`IsComptimeOnly` 类型、裸 `Interface`（须分配具体实现类型再向上转型为 `*Interface`）、引用类型（`&U` / `&const U`）及无体 FFI 不透明类型（`struct Name;` / `union Name;`）；
    - 编译期 `comptime` 求值上下文（解释器堆 `ComptimeHeap`）：**额外允许 `IsComptimeOnly` 类型**（如 `Code[Kind]`、`type`、`FieldInfo`）及其 `mut_slice[Elem]` 在编译期配对分配与销毁（仍按 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 禁止将非空 `ComptimeHeap` 指针物化至运行期）。
  - **单对象堆分配与就地构造（返回非空可变原生指针 `*T`，地点分类为 `Rvalue`）**：
    1. **`struct` / `class`**：若传入 1 个同类型位置实参且未命中更匹配的 `__init__` 重载，允许按 [`mem-struct-copy`](#mem-struct-copy) 拷贝或经 `move(val)` 直接将已有值搬移至新堆槽（支持 `new File(move(f))` 及泛型 `new T(move(v))`）；否则按 [`init-syntax-scope`](04-calls-and-lifecycle.md#init-syntax-scope) 与 [`init-default-synth`](04-calls-and-lifecycle.md#init-default-synth) 决议并调用 `__init__` 或合成构造器（支持位置实参、命名实参与默认实参；泛型类型若模板实参可从调用实参唯一推导，允许省略外层 `[...]`，见 [`gen-deduction`](07-generics.md#gen-deduction)）；
    2. **`union`**：按单具名字段 `new U(field = expr)`、唯一默认字段无参 `new U()` 或同类型单值构造（构造前按 [`mem-union-pod`](#mem-union-pod) 对未覆盖字节清零）；
    3. **标量、`enum`、`string`、定长 `array[Elem, N]`、`tuple`、`?U`、指针、切片与函数类型**：接受 1 个与 `Type` 兼容的位置实参（允许触发 [`conv-implicit`](02-types-and-conversions.md#conv-implicit)）就地写入新分配堆槽（如 `new i32(42)`、`new ?*Node(null)`、`new array[i32, 3]([1, 2, 3])` 返回 `*array[i32, 3]`）。
  - **动态长度堆数组 `new mut_slice[Elem](len)` / `new mut_slice[Elem](len, initVal) -> mut_slice[Elem]`**：
    - `Elem` 须满足切片元素合法约束（允许编译期内的 `IsComptimeOnly`），`len` 为运行期或编译期 `usize`；
    - 区别于编译期定长值类型 `array[Elem, N]`（`new array[Elem, N]([...])` 恒返回 `*array[Elem, N]`），运行期动态长度堆数组统一使用 `new mut_slice[Elem](...)` 返回自带长度的 `mut_slice[Elem]`（`len == 0` 返回空切片 `{null, 0}`，零堆分配）；
    - 单参 `new mut_slice[Elem](len)` 要求 `Elem` 可无参构造（标量默认零值 / `struct` 或 `class` 具备可访问无参构造器），双参 `new mut_slice[Elem](len, initVal)` 要求 `Elem` 可按 [`mem-struct-copy`](#mem-struct-copy) 拷贝，按顺序初始化全部 `len` 个元素；配对使用 `delete sliceExpr;` 逆序析构全部元素并释放堆块（无需独立 `delete[]` 语法）。
  - **不自动释放与多态向上转型**：`new` 产出的 `*T` / `mut_slice[T]` 均为非拥有句柄，离开作用域不会自动释放；`*T` 可隐式向上转型为 `*Base` / `*const Base` 或运行期接口存在类型胖指针 `*Interface` / `*const Interface`（[`conv-implicit-polymorphic`](02-types-and-conversions.md#conv-implicit-polymorphic)），或交由标准库 / 用户自定义 RAII 智能指针 `struct`（如在 `__deinit__` 中执行 `delete` 的 `UniquePtr[T]`）托管。
- **Placement `new`（就地构造，不分配堆内存）：`new[ptr] Type(args...) -> *T`**：
  - `ptr` 必须求值为指向具体目标类型 `Type` 的可变非空原生指针 **`*T`**（与 `Type` 精确匹配；禁止 `mut_slice[T]`、裸 `Interface`、引用、不透明类型或 `*const T`）；
  - 不调用堆分配器，直接在 `ptr` 指向的未初始化存储槽位上按与常规单对象 `new Type(args...)` 完全相同的规则就地初始化对象（支持 `__init__`、合成构造器以及 `new[ptr] T(move(val))` 搬移已有值），并原样返回 `ptr`（`*T`，`Rvalue`）；
  - 与显式析构 `(*ptr).__deinit__()`（见 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)）以及未初始化容量缓冲原语 **`std.builtin.allocBuffer[T](cap: usize) -> mut_slice[T]` / `std.builtin.freeBuffer(buf: mut_slice[T]) -> void`**（运行期在统一进程堆分配 `cap` 个未初始化槽位、`comptime` 在解释器堆分配按槽位追踪 `Initialized / Uninitialized` 状态的类型化数组，支持 `IsComptimeOnly` 元素与类型化指针步进 `ptr.add(i)`）配合，共同支撑标准库与用户以纯 Ink 自举实现 `List[T]`、`Map[K, V]`、`Arena`、`SmallVec` 等任意 RAII 容器（运行期与 `comptime` 统一可用）。
- **`delete expr -> void`**：
  - **操作数类型约束**：`expr` 的静态类型必须为可变堆指针 **`*T`、`?*T`、`*Interface`、`?*Interface`** 或动态数组 **`mut_slice[T]`**（禁止对 `*const T` / `*const Interface`、`slice[T]`、引用 `&T`、非指针非切片类型或 FFI 不透明类型指针 `*Opaque` 直接 `delete`；若需删除只读指针须显式经 `constCast` 转为可变指针）；
  - **空指针 / 空切片无操作**：当 `expr` 为 `?*T` / `?*Interface` 且求值为 `null`，或为 `mut_slice[T]` 且 `len == 0` 时，`delete` 为安全无操作（No-op）；
  - **确定性析构与释放**：非空时按目标实际动态类型执行完整析构链（[`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)）并归还统一进程堆分配器（编译期归还 `ComptimeHeap`）：
    1. 具体非多态指针 `*T`：调用 `T` 的确定性析构链并释放内存；
    2. `class` 指针 `*Base`：经对象 `vptr` 动态派发至最派生类虚析构 `__deinit__` 并释放完整派生类对象；
    3. 接口存在类型指针 `*Interface`（`{data_ptr, vtable_ptr}`）：经 `.rodata` 接口虚表内嵌的释放槽（`delete_thunk`）销毁具体实现对象并释放堆块（当底层实现为非 `#[final] class` 时，释放槽经 `data_ptr->vptr` 虚分派至最派生类虚析构并按最派生类布局释放；若使用自定义分配器 / Arena 仅需销毁对象而不归还全局进程堆，则显式调用 `(*p).__deinit__()` 触发虚表 `drop_in_place` 槽并配合 `ptrData(p)` / `runtimeSizeOf(p)` / `runtimeAlignOf(p)` 回收内存）；
    4. 动态数组 `mut_slice[T]`（仅限 `new mut_slice[T](...)` 分配所得）：按元素下标逆序（`len - 1` 至 `0`）执行每个元素的确定性析构链并释放整块堆内存。
  - **表达式结果**：`delete expr` 静态类型为 `void`、地点分类为 `Rvalue`，可直接用于表达式语句 `delete p;`、`defer delete p;`、`return delete p;` 及箭头体 `lambda() => delete p` 等合法 `void` 上下文（见 [`type-void`](02-types-and-conversions.md#type-void)）。
  - **零大小类型（ZST）分配与释放规则**：对 [`layout-struct-default`](09-layout-and-ffi.md#layout-struct-default) 中的真零大小类型（`sizeof(T) == 0`），`new T(...)`、`new mut_slice[T](len, ...)` 与 `std.builtin.allocBuffer[T](cap)` **不触发实际堆分配**——`new T(...)` 在完成构造后返回对齐的非空哨兵指针（数值等于 `alignof(T)`），`new mut_slice[T](len, ...)` 与 `allocBuffer[T](cap)` 在 `len > 0` 时返回 `{sentinel_ptr, len}`（`len == 0` 仍为 `{null, 0}`）；配对的 `delete` 与 `freeBuffer` 仅按序执行确定性析构链（若存在）而不归还进程堆；`*T` / `*const T` 的 `ptr.add(i)` 字节步幅为 `0`（`comptime` 解释器仍按类型化槽位索引追踪越界与初始化态）。
- **进程级全局分配器挂钩 `#[globalAllocator]` 与自定义分配器分工（不设按类 `operator new` / `delete` 重载）**：
  - Ink **不提供** C++ 式的按类 `operator new` / `operator delete` 重载，以确保 `new` / `delete`（含 `*Base` 虚析构、`*Interface` `delete_thunk`、`mut_slice[T]` 与 [`ffi-aot-vm-boundary`](09-layout-and-ffi.md#ffi-aot-vm-boundary) AOT/InkVM 跨层释放）始终配对同一进程堆分配器；
  - 有状态的局部/区域自定义分配器（Arena、Slab、Pool、FrameAllocator 等）通过显式分配器对象（如标准库 `IAllocator` 协议与 `alloc.create[T](...)` / `alloc.destroy(p)`）配合 Placement `new[ptr]`、`(*p).__deinit__()` 与 `ptrData(p)` / `runtimeSizeOf(p)` / `runtimeAlignOf(p)` 在纯库层实现；
  - 需要替换全进程默认堆分配器（如接入 mimalloc / jemalloc 或全局内存追踪器）时，可在模块顶层运行期全局变量（非 `comptime`、非 `#[linkImport]` 的 `const` 或 `var`）上标注内置属性 **`#[globalAllocator]`**（见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)）：
    1. **全程序唯一**：整个链接程序至多允许声明 1 个 `#[globalAllocator]`（跨模块或跨包重复声明直接报编译 / 链接错误）；未声明时使用运行时默认进程堆分配器；
    2. **协议签名**：该全局变量的具体类型必须提供可访问的实例方法 `alloc(&const self, size: usize, align: usize) -> ?*u8` 与 `free(&const self, ptr: *u8, size: usize, align: usize) -> void`（统一要求 `&const self` 以便支持全局 `const` 分配器多线程并发调用，内部可变状态或锁通过 [`#[mutable]`](#place-const-value) 字段承载）；
    3. **接管范围与就绪时机**：因运行期全局变量按 [`basic-global-init`](01-basic-concepts.md#basic-global-init) 静态初始化并早于一切 `#[init]` 就绪，注册后全进程（含 AOT 与 InkVM）的运行期 `new`、`new mut_slice[T]`、`delete`、`allocBuffer` / `freeBuffer`、`string` 堆缓冲与堆擦除闭包均统一路由至该分配器（`comptime` 解释执行仍使用独立 `ComptimeHeap`；`alloc` 返回 `null` 触发进程级 OOM 致命错误处理，分配器实现内部须避免无保护重入 `new`）。
- **未定义行为边界**：对非 `new` 分配的地址（如栈变量 `&x`、全局变量地址、偏移后的子成员指针、`allocBuffer` 未初始化缓冲或 C `malloc` 分配的外部内存）执行 `delete`、对同一堆地址重复 `delete`（Double-Free）、在未先显式析构的已初始化槽位上盲目执行 Placement `new[ptr]` 导致资源泄漏，或在 `delete` / 显式 `__deinit__()` 后继续读写/解引用原指针或别名（Use-After-Free），在运行期均属未定义行为（UB，见 [`escape-ub-contract`](#escape-ub-contract)），在编译期 `ComptimeEvaluator` 中则作为确定性编译错误拦截。
- **`comptime` 边界**：编译期解释执行中允许配对执行 `new` / `new[ptr]` / `delete`、`(*ptr).__deinit__()` 与 `allocBuffer` / `freeBuffer`（分配于编译期解释器堆 `ComptimeHeap`，允许 `IsComptimeOnly` 类型并逐槽位校验初始化状态与越界），但任何指向 `ComptimeHeap` 对象的非空指针或非空切片均按 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 禁止跨期物化至运行期。

```ink
template[T: type]
struct UniquePtr {
    private var ptr: ?*T = null;

    public func __init__(&self, ptr: ?*T = null) -> void {
        self.ptr = ptr;
    }

    public func get(&const self) -> ?*T {
        return self.ptr;
    }

    public func reset(&self, next: ?*T = null) -> void {
        if (self.ptr != next) {
            delete self.ptr;
            self.ptr = next;
        }
    }

    public func __deinit__(&self) -> void {
        delete self.ptr;    // 离开作用域确定性析构并释放（null 时无操作；支持具体类型、*Base 与 *Interface）
    }
}

func newDeleteDemo() -> void {
    const p: *i32 = new i32(42);
    *p += 1;
    delete p;

    var owned = UniquePtr[Dog](new Dog(name = "Buddy"));
    _ = owned.get();
}
```

### mem-struct-value

**`struct` 的确定性值语义与 RAII 生命周期** `[DONE]`

- `struct` 采用 C++ 风格的确定性值语义（栈 / 内联连续存储，无隐藏 `vptr`，无堆分配开销），支持实例/静态方法、`__init__` 构造器、`__deinit__` 确定性析构器、`__copy__` 拷贝协议、运算符重载、`extend` 与 `interface` 实现。
- 定义了 `func __deinit__(&self) -> void` 或递归包含需析构字段的 `struct`，在离开词法块、被覆盖赋值、宿主对象销毁或被 `delete` 时按 [`drop-order`](04-calls-and-lifecycle.md#drop-order) 与 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate) 确定性执行析构；不含任何析构需求的值类型零析构开销。

### mem-struct-copy

**`struct` / `class` 拷贝协议与禁止隐式浅拷贝边界** `[DONE]`

- **平凡 / 隐式逐字段拷贝**：
  - 未定义 `__deinit__` 与 `__copy__`、非 `IsNonMovable`（非 [`#[nonmovable]`](#mem-raii-move)）、且全部实例字段（以及 `class` 的直接基类）均支持隐式拷贝的 `struct` / `class`（以及全部内置标量、`enum`、`union`、`*T` / `*const T`、`*Interface` / `*const Interface`、`slice` / `mut_slice`、非 Ink `#[abi(...)]` 裸函数指针、`RuntimeTypeInfo`，和元素均支持隐式拷贝的 `array` / `tuple` / `?T`），默认支持**隐式逐字段值拷贝**（`unmanaged` 类型直接按位拷贝；含 `&T` / `&const T` 引用字段且无 `__deinit__`、非 `IsNonMovable` 的 `struct` / `class` 允许拷贝构造至新绑定，即新实例的引用字段指向同一目标，但按 [`mem-raii-assign`](#mem-raii-assign) 禁止默认整体覆盖赋值）。
- **需析构或禁止移动类型默认禁止隐式拷贝（防误拷贝 RAII 句柄与自引用地址）**：
  - 定义了 `__deinit__`、标注了 `#[nonmovable]`（或递归包含 `IsNonMovable` 成员）、或递归包含不可隐式拷贝字段（如默认 Ink ABI `func(...) -> R`、未实现 `__copy__` 的 RAII `struct` / `class`）的类型，**默认禁止隐式拷贝**；试图按值拷贝此类对象直接报编译错误，仅允许通过 `&T` / `&const T` 借用传递、指针传递、保证就地构造（RVO / PRValue）或对可移动类型执行显式破坏性移动 [`mem-raii-move`](#mem-raii-move) 转移所有权。
- **显式拷贝协议 `func __copy__(&const self) -> Self`**：
  - 需析构或 `#[nonmovable]` 的 `struct` / `#[final] class`（以及具体非多态场景下的 `class`）若希望支持值拷贝，须在其主定义内显式实现 `func __copy__(&const self) -> Self`（非 `static`、非泛型、非 `comptime`、带函数体）；实现后在需要按值拷贝的位置自动调用 `__copy__` 直接于目标槽位构造独立副本（内置 `string` 实现 `__copy__`：`.rodata` 静态串 O(1) 复制句柄，动态堆串深拷贝缓冲区；默认 Ink ABI `func(...) -> R` 恒为独占移动语义，不实现 `__copy__`）。
  - **多态基类引用禁止隐式值拷贝**：即使非 `#[final]` 的基类 `Base` 本身可拷贝，**禁止**通过 `&Base`、`&const Base` 或解引用 `*Base` / `*const Base` 按值拷贝构造 `Base` 对象（防止静默切片派生类；多态克隆通过虚方法或 `Cloneable` 接口显式表达）。

### mem-raii-move

**破坏性移动原语 `move(expr)` 与合法地点边界** `[DONE]`

- **内建特殊原语（无移动构造器、无右值引用）**：
  - `move(expr)`（全限定 `std.builtin.move(expr)`，符号归属见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)）为编译器内建特殊原语（Special Form），**仅限直接调用形态 `move(expr)`**（严格 1 个位置实参，禁止作为独立函数值传递或取地址）；语言不引入 `__move__` 协议、移动构造器与一等右值引用类型 `&&`（泛型完美转发由仅限模板形参的 `forward` 传递模式与 `forward(expr)` 原语承载，并在 `OwnedRvalue` 实例下直接复用本规则的破坏性移出检查，见 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward)）。
- **破坏性按位搬移与已移出（Moved-From）静态跟踪**：
  - 执行 `move(x)` 时，将 `x` 的表示按位搬移至目标存储槽（零析构、零重新分配），并在控制流分析中将原局部绑定 `x` 静态标记为**已移出（Moved-From）**：
    1. 移出后禁止读取、借用、再次 `move` 或调用方法（编译期直接报错）；
    2. 若 `x` 为 `var` 绑定，在对其整体重新赋值（`x = newVal;`）后恢复为已初始化有效状态——若 `x` 处于**必然已移出**状态则跳过旧槽位 `__deinit__`；若 `x` 处于分支汇合后的**可能已移出（Maybe-Moved）**状态，则依据下方 `DropFlag` 在运行期条件析构旧槽位后再置 `DropFlag = true`（防止泄漏）；
    3. 离开词法块时跳过必然已移出槽位的 `__deinit__`；若局部拥有绑定仅在部分控制流分支中移出，或无初值声明仅在部分控制流分支中完成初始化，编译器自动在栈上维护布尔 `DropFlag` 决定离开作用域或再赋值时是否调用 `__deinit__`；
    4. 对平凡可拷贝类型调用 `move(x)` 同样合法（便于泛型模板统一编写 `move(v)`），在非泛型代码中可发出冗余提示。
- **合法地点边界**：
  - **允许**：对当前函数 / 闭包内的**局部拥有绑定**（非引用的局部 `var` / `const`、按值形参以及实例化为 `OwnedRvalue` 的模板 `forward` 形参——常规转发优先写作 `forward(x)`）整体执行 `move(x)`，或对纯右值 `Rvalue` 透传 `move(expr)`；
  - **禁止**：直接对任意引用绑定（`&T` / `&const T` 形参、实例化为 `MutRef` / `ConstRef` 的 `forward` 形参、局部引用变量、字段引用、`&self` / `&const self`、`[&]` / `[&const]` 闭包捕获、运行期 `for-in` 与 `comptime for` 的 `&` / `&const` 别名）、**按值 / 移动闭包捕获（`[x]` / `[x = expr]`，因其归属可重复调用闭包的实例环境槽位）**、`defer` 体内引用到的外层局部绑定、模块全局变量 / `static var`、`struct` / `class` 实例字段、`array` / `slice` / `mut_slice` 元素或 `*p` 解引用目标执行 `move`（防止在共享/嵌套/重复调用存储中留下未初始化空洞）；
  - 需要从可变地点（如 `&T` 引用、字段或 `mut_slice` 元素）换出独占所有权时，统一使用标准库 `std.core.swap(a, b)`（签名 `swap(a: &T, b: &T) -> void`，由编译器内建原语支撑以同时在运行期与 `comptime` 安全工作；**禁止**对 `IsNonMovable` 类型、非 `#[final] class`、裸 `Interface`、`#[packed]` 未对齐地点以及直接或递归包含引用成员的类型如含引用字段的 `struct` / `class` 或 `tuple[&T, ...]` 执行 `swap`；或对 `?T` 字段先换入 `null` 后移出）。
- **`#[nonmovable]` 禁止移动类型、`IsNonMovable` 传染、保证就地构造与 `isMovable(T)`**：
  - **声明与传染（`IsNonMovable`）**：内置属性 **`#[nonmovable]`**（见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)）可标注于带体 `struct` 或 `class` 声明上（禁止用于无体不透明类型、`union`、`enum` 或 `interface`），用于表达地址敏感对象（如自引用结构、侵入式链表节点、OS 同步原语 `Mutex` / `SRWLOCK` 或已注册自身地址的 FFI 对象）：一旦对象在某存储槽位完成构造，整个生命周期内禁止按位搬移。任何标注了 `#[nonmovable]` 的类型，以及直接或递归包含 `IsNonMovable` 实例字段、基类、数组元素、元组分量或 `?T` 内层的类型，自动标记为 **`IsNonMovable`**（自动满足 `isUnmanaged(T) == false` 并默认禁止隐式按位拷贝，见 [`mem-struct-copy`](#mem-struct-copy)）。
  - **编译期内置谓词 `isMovable(T) -> bool`（`std.builtin.isMovable`）**：与 `isUnmanaged(T)` 对称的软预声明编译期原语（见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)），接受 1 个编译期 `type` 实参并穿透透明 `using` 别名判定：`IsNonMovable` 类型、`void`、裸 `Interface` 与 FFI 不透明类型求值为 `false`，其余具体类型求值为 `true`（可用于 `where (isMovable(T))` 泛型约束与 `comptime if` 分支）。
  - **禁止操作**：对 `IsNonMovable` 类型，编译器静态禁止执行 `move(x)`、`std.core.swap(a, b)`、整体覆盖赋值 `lhs = rhs;`（见 [`mem-raii-assign`](#mem-raii-assign)）、闭包按值/移动捕获（见 [`closure-capture-value`](04-calls-and-lifecycle.md#closure-capture-value)）、按值传入非就地构造参数槽（除非类型显式实现了 `__copy__` 并执行拷贝），以及从函数返回已落位的局部绑定（如 `var m = Mutex(); return m;` 直接报错）。
  - **保证就地构造（Guaranteed In-Place Construction / PRValue 消除）与日常传递**：
    1. 局部绑定初始化 `var m = Mutex();` / `const m = Mutex();`、堆分配 `new Mutex()`、Placement `new[ptr] Mutex()`、结构体/类实例字段行内默认值、`__init__` 中对未初始化字段的首次赋值 `self.lock = Mutex();`（见 [`init-definite`](04-calls-and-lifecycle.md#init-definite)），以及直接返回构造表达式或另一就地构造调用的纯右值返回链（如 `func makeMutex() -> Mutex { return Mutex(); }` 接 `var m = makeMutex();`，经调用方隐式传入目标槽地址直接原地构造），均**保证零搬移直接于最终目标槽位就地构造**；
    2. 跨函数或跨容器传递 `IsNonMovable` 对象时，使用 `&T` / `&const T` 借用，或经 `new T(...)` 分配后以可自由移动的 `*T` / `UniquePtr[T]` 句柄传递（`*Mutex` 与 `UniquePtr[Mutex]` 自身均为 `isMovable == true`）。

```ink
struct File {
    private var fd: i32;
    public static func open(path: string) -> File { return File(fd = 3); }
    public func read(&const self) -> i32 { return self.fd; }
    public func __deinit__(&self) -> void {
        if (self.fd >= 0) {
            // 确定性关闭文件句柄
        }
    }
}

func moveDemo(cond: bool) -> void {
    var a = File.open("a.txt");
    // var copy = a;                  // Error: mem-struct-copy（File 定义了 __deinit__，禁止隐式拷贝）
    var b = move(a);                  // OK: a 标记为已移出，离开作用域仅析构 b
    // _ = a.read();                  // Error: mem-raii-move（禁止读取已移出绑定）
    if (cond) {
        var c = move(b);              // OK: 仅在部分分支移出，编译器为 b 自动维护 DropFlag
        _ = c.read();
    }
    a = File.open("c.txt");           // OK: var 绑定整体重新赋值后恢复有效（不析构已移出旧槽）
    _ = a.read();
}

#[nonmovable]
struct SelfNode {
    private var selfPtr: ?*SelfNode = null;
    public func __init__(&self) -> void { self.selfPtr = &self; }
}

func makeNode() -> SelfNode {
    return SelfNode();                // OK: 保证就地构造（直接构造至调用方目标槽位，零搬移）
}

func nonmovableDemo() -> void {
    var n = makeNode();               // OK: 直接在 n 的栈槽完成构造
    const p: *SelfNode = new SelfNode(); // OK: 堆上就地构造，*SelfNode 本身可自由移动
    defer delete p;
    // var n2 = move(n);              // Error: mem-raii-move（IsNonMovable 禁止 move）
    _ = &n;
}
```

### mem-raii-assign

**覆盖赋值顺序与自赋值安全** `[DONE]`

- 对已初始化的可变左值 `lhs` 执行普通赋值 `lhs = rhs;`（含 `lhs = move(src);`）时，确定性求值与析构顺序固定为：
  1. 完整求值右侧 `rhs` 并完成拷贝或搬移，得到新值 `newVal`；
  2. 若 `lhs` 为非平凡可析构类型且当前处于已初始化状态（必然已初始化时直接析构；处于分支汇合后的可能已移出 / 可能已初始化状态时按 `DropFlag` 运行期条件析构；必然已移出或尚未初始化时跳过），对 `lhs` 原存储值执行 `__deinit__`（[`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)）；
  3. 将 `newVal` 写入 `lhs` 并将其状态置为已初始化（对应 `DropFlag = true`）。
- 该顺序天然保证 `a = a;` 自赋值与 `a = transform(a);` 在析构旧值前已完成右侧拷贝，不会提前破坏原对象。
- **引用与多态覆盖赋值边界**：
  - 对可变引用 `r: &T` 执行 `r = rhs;` 语义为覆盖写入所指目标 `T`（不重绑定 `r`）；
  - **禁止通过非 `#[final]` 多态基类引用或指针解引用整体赋值**：若 `lhs` 为非 `#[final]` `class` 的 `&Base` 引用或 `*Base` 解引用目标，禁止整体覆盖赋值 `lhs = rhs;`（允许修改可见 `var` 字段或调用 `&self` 虚方法），防止对象切片；
  - **禁止对包含引用成员或 `IsNonMovable` 的类型执行默认整体覆盖赋值**：由于 `&T` / `&const T` 不可重绑定且 `IsNonMovable` 禁止搬移覆盖旧槽，任何直接或递归包含引用成员的类型——包括含引用字段的 `struct` / `class`、含引用元素的 `tuple[&T, ...]`，以及包装它们的 `?T` / `array[T, N]` / `mut_slice[T]` 元素——以及任意 `IsNonMovable` 类型，均禁止执行整体覆盖赋值 `a = b;`（允许构造新实例、无初值局部变量的首次就地初始化，或分别修改其可移动的可变字段及调用 `&self` 方法）。

### mem-union-pod

**无标签 `union` 的字段、重叠读写与编译期访问** `[DONE]`

无标签 `union` 用于 C FFI 互操作和重叠内存布局。全部实例字段位于偏移 `0`，没有运行期判别位。

- **底层 POD 字段准入白名单（严格窄于 `unmanaged`）**：
  - **允许作为 `union` 实例字段（及递归成员）的类型**仅限：
    1. 全部内置定宽与指针等宽整型（`i8`–`i64`、`u8`–`u64`、`isize`、`usize`）及浮点数（`f32`、`f64`）；
    2. `bool`、`char`；
    3. **单槽**原生数据指针（非 `*Interface` / `*const Interface`）与非 Ink `#[abi(...)]` 单槽裸函数指针及其**单层可空形态**：`*T`、`*const T`、`?*T`、`?*const T`、`#[abi(...)] func(...) -> R`、`?#[abi(...)] func(...) -> R`（按 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi) 均采用单槽零值空指针表示）；
    4. 元素类型递归满足本白名单的定长数组 `array[T, N]`；
    5. 全部实例字段递归满足本白名单、且**无用户 `__deinit__` 与 `__copy__`、非 `IsNonMovable`、无 [`#[mutable]`](#place-const-value) 内部可变字段（`HasInteriorMut == false`）**的非不透明 `struct` 与 `union`（不含无体 FFI 不透明类型，见 [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol)）。
  - **显式禁止进入 `union` 的类型（编译期直接报错）**：
    - 一切含析构函数（`__deinit__`）、拷贝协议（`__copy__`）、禁止移动（`IsNonMovable`）、内部可变性（`HasInteriorMut`）、虚表（`class`）、堆所有权或 `IsComptimeOnly` 的类型（`class`、`string`、默认 Ink ABI `func(...) -> R`、`&T` / `&const T`、`*Interface` / `*const Interface`、`slice[T]` / `mut_slice[T]`、匿名闭包、任意需析构 `struct` 等）；
    - **所有 `enum`**（含 0 变体空枚举 `Empty`），防止通过重叠写入伪造非法判别值或构造空类型的值（C FFI `union` 中的 C 枚举字段按底层整型如 `i32` 或 `u32` 声明）；
    - **`RuntimeTypeInfo`**：禁止放入 `union`，防止经重叠字节伪造反射元数据；
    - **`tuple[...]` 以及单层可空单槽裸指针 / 裸函数指针以外的一切 `?T`（含 `?bool`、`?i32`、`?Struct` 与多层 `??*T`）**：禁止穿透或伪造编译器内部判别位与 niche 压缩表示。
  - 满足上述准入的 `union` 恒属于 [`mem-unmanaged-def`](#mem-unmanaged-def) 的 `unmanaged` 子集，无 `__deinit__`，支持隐式按位拷贝。
- **构造清零与字段原地覆写语义**：
  - **构造表达式 `UnionName(f = expr)`（含单默认字段无参 `UnionName()`，见 [`init-syntax-scope`](04-calls-and-lifecycle.md#init-syntax-scope)）**：先将整个 `union` 存储槽的全部字节（含超出 `sizeof(TypeOf(f))` 的尾部字节与内部对齐填充字节）**确定性清零**，再于偏移 `0` 写入 `f` 的值表示（确保无未初始化脏字节泄漏且静态物化字节唯一确定）；
  - **已有实例字段赋值 `u.f = expr`（或经 `&` / `*` 原地修改 `u.f`）**：仅原地改写偏移 `[0, sizeof(TypeOf(f)))` 范围内的字段字节（不隐式整块清零），超出 `sizeof(TypeOf(f))` 的尾部字节保留覆写前原字节；写入含对齐填充字节的 `struct` 字段后，其填充字节位置的取值未指明（Unspecified）。
- **运行期跨字段重叠读取（Type Punning）与有效位型 UB 边界**：
  - **直接跨字段字节重解释**：运行期写入字段 `a` 后允许直接读取或借用另一重叠字段 `b`，语义为按 `TypeOf(b)` 的内存表示重解释偏移 `[0, sizeof(TypeOf(b)))` 处的底层字节（后端优化器不得假设同一 `union` 的不同字段互不别名）；
  - **布局确定性分界**：参与重叠读写的字段均为确定布局类型（基础标量、单槽指针 / 裸函数指针及其单层可空形态、定长数组，以及标注 `#[repr("C")]` 或 `#[packed]` 的 `struct` / `union`）且满足下方有效位型时，结果按目标平台字节序与 ABI 确定性定义；若涉及未标注 `#[repr("C")]` / `#[packed]` 的普通 `struct` / `union`（见 [`layout-struct-default`](09-layout-and-ffi.md#layout-struct-default)），底层字节排布属**实现定义（Implementation-Defined）**；
  - **类型有效位型不变量（Validity Invariants —— 违反即属 UB）**：
    - **全位模式有效（无位型 UB）**：全部内置整型、`f32` / `f64`，以及完全由它们递归构成的 `array`、`struct`、`union`，任意已初始化字节组合均为有效值（读取含未指明填充字节的位置产出目标类型的未指明合法位值）；
    - **受限有效位型（读出非法位模式即属未定义行为 UB，归入 [`escape-ub-contract`](#escape-ub-contract)，对嵌套 `struct` 字段与 `array` 元素递归生效）**：
      1. **`bool`**：单字节位值必须严格为 `0x00`（`false`）或 `0x01`（`true`），读出 `0x02..=0xFF` 属 UB；
      2. **`char`**：32 位无符号码点必须为合法 Unicode 标量值（`0x0000..=0xD7FF` 或 `0xE000..=0x10FFFF`），读出代理项码点或 `> 0x10FFFF` 属 UB；
      3. **非空 `*T`、`*const T` 与非空非 Ink `#[abi(...)]` 裸函数指针**：位模式不得为零值空指针 `0`（读出 `0` 属 UB；单层可空形态允许 `0` 为 `null`），伪造地址后解引用或调用同受 [`escape-ub-contract`](#escape-ub-contract) 约束；
      - （注：`enum` 已被上方白名单禁止进入 `union`，但在 FFI 与 `ptrCast` / 裸指针读取边界同样属于受限有效位型，其封闭判别值契约详见 [`layout-ffi-validity`](09-layout-and-ffi.md#layout-ffi-validity)。）
- **`comptime` 活跃字段追踪**
  - 在 `comptime` 求值器中，每个 `union` 值显式维护**当前活跃字段（Active Field）**：`U(f = v)`（或默认 `U()`）将活跃字段设为 `f`，对顶层字段整体赋值 `u.g = v` 将活跃字段切换为 `g`（原地修改当前活跃字段的子成员保持 `f` 活跃）；
  - **编译期禁止访问非活跃字段**：在 `comptime` 求值期间，读取非当前活跃字段、对非活跃字段绑定 `&T` / `&const T`、取 `&u.other` 解引用或直接修改非活跃字段的嵌套子成员（如活跃字段为 `a` 时执行 `u.b.x = 1`），**一律直接报编译错误**（保护编译期符号指针 Provenance 不被拆解为宿主机地址字节，并避免跨平台编译依赖宿主机字节序；编译期标量位模式互转统一使用 `std.core` 的 `toBits` / `fromBits` 等纯方法）；
  - **跨期物化**：按 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 物化至静态数据段时，按当前活跃字段编码值（含静态符号重定位），其余未覆盖尾部与填充字节确定性补零落盘。

```ink
#[repr("C")]
union FloatBits {
    public var f: f32;
    public var bits: u32;
}

// union BadEnumUnion { var raw: u8; var c: Color; }    // Error: mem-union-pod（禁止 enum 进入 union）
// union BadRaiiUnion { var raw: usize; var s: string; } // Error: mem-union-pod（禁止需析构类型进入 union）

func runtimePunDemo() -> u32 {
    const u = FloatBits(f = cast[f32](1.0));            // 构造时未覆盖字节清零，写入 f
    return u.bits;                                      // OK（运行期）：确定性读取 IEEE 754 位模式 0x3F800000
}
```

---

## 2. `unmanaged` 与对象持有契约

### mem-unmanaged-def

**`unmanaged` 类型与编译期谓词 `isUnmanaged(T)`** `[DONE]`

`unmanaged` 专用于界定**平凡可按位拷贝、可移动（非 `IsNonMovable`）、平凡可析构（无 `__deinit__` 与 `__copy__`）、无虚表指针（无 `class`）、非引用/切片视图且非 `IsComptimeOnly`** 的纯原生运行期值类型边界（适用于原始字节拷贝、容器缓冲 `memcpy` 扩容、网络/文件二进制缓冲与 GPU 顶点数据；注意 `unmanaged` 与 FFI 安全独立判定，例如 `RuntimeTypeInfo` 与双槽 `*Interface` 虽满足 `unmanaged`，但均非 FFI 安全，见 [`layout-repr-c`](09-layout-and-ffi.md#layout-repr-c)），涵盖：

- 全部运行期值标量类型：`i8`–`i64`、`u8`–`u64`、`isize`、`usize`、`f32`、`f64`、`bool`、`char`（不含 `void` 与纯编译期元类型 / 反射类型，见 [`type-builtin-scalar`](02-types-and-conversions.md#type-builtin-scalar)）；
- 全部纯标量 `enum`（含 0 变体空枚举，但空枚举按 [`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag) 不属 FFI 安全）；
- 全部原生指针及其可空形态：单槽具体/不透明原生指针 `*T`、`*const T`、`?*T`、`?*const T`，以及双槽运行期接口存在类型指针 `*Interface`、`*const Interface`、`?*Interface`、`?*const Interface`（双槽 `*Interface` 平凡可按位拷贝且无 `__deinit__`，故满足 `unmanaged` 以支撑 `List[*Interface]` 等容器的按位搬移快路径，但仍非 FFI 安全且禁止进入 `union`）；
- 非 Ink `#[abi(...)]` 单槽裸函数指针及其可空形态（见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)）；
- `RuntimeTypeInfo`（`.rodata` 静态只读反射元数据句柄，见 [`type-builtin-runtime`](02-types-and-conversions.md#type-builtin-runtime)）；
- 非不透明 `union`（由 [`mem-union-pod`](#mem-union-pod) 保证）；
- 未定义 `__deinit__` 与 `__copy__`、非 `IsNonMovable` 且全部字段 / 元素均为 `unmanaged` 的 `?T`、非不透明 `struct`、`array`、`tuple`（透明 `using` 类型别名按展开后的规范类型判定；0 字段空 `struct` 与 `tuple[]` 均满足；`array[T, 0]` 仍按元素类型 `T` 判定，故 `array[string, 0]` 非 `unmanaged`；实现 `interface` 的纯值 `struct` 无内部 `vptr`，依然满足 `unmanaged`）。

**编译期内置谓词 `isUnmanaged(T) -> bool`（`std.builtin.isUnmanaged`）**：

- **归属与签名**：归属 `std.builtin` 的软预声明编译期原语（被遮蔽时通过 `std.builtin.isUnmanaged(T)` 消歧，见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)），接受且仅接受 1 个编译期 `type` 实参，在编译期返回 `bool`；因形参 `T: type` 属 `IsComptimeOnly`，禁止将 `isUnmanaged` 作为运行期函数值传递或取地址。
- **求值边界（全 `type` 值域闭合，不报错）**：穿透透明 `using` 别名后严格按上述 `unmanaged` 定义求值；对 `void`、裸 `Interface`（无尺寸接口类型本身）、FFI 不透明类型（`#[linkImport] struct Name;` / `#[repr("C")] struct Name;`）、`IsComptimeOnly` 类型（如 `type`、`Code[Kind]`、`FieldInfo`）、`IsNonMovable` 类型、切片视图（`slice[T]`、`mut_slice[T]`）、引用类型（`&T` / `&const T`）、`class`（含虚表与虚析构）、`string`、默认 Ink ABI `func(...) -> R`、匿名闭包、定义了 `__deinit__` / `__copy__` 的 `struct`，以及递归包含上述任一成分的复合类型，均合法求值为 `false`（注意：FFI 不透明类型、`class`、`IsNonMovable` 与裸 `Interface` 本身均非 `unmanaged`，但指向它们的原生指针 `*T` / `*const T` 与 `*Interface` / `*const Interface` 均满足 `isUnmanaged == true`）。
- **使用位置**：可用于 `where (isUnmanaged(T))` 泛型编译期断言（见 [`gen-two-phase`](07-generics.md#gen-two-phase)）、`comptime if`、`comptime const`、`comptime func` 以及运行期表达式（编译期求值为常量 `bool` 并按 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 物化）。

### mem-quadrant

**内联值、RAII 拥有句柄、手动堆指针与非拥有借用的持有契约** `[DONE]`

| 持有形态 | 语义、析构与责任契约 |
| :--- | :--- |
| **内联按值持有（`struct` / `class` 字段、`array`、`tuple`）** | 宿主直接按值拥有成员存储；宿主离开作用域、被覆盖赋值或被 `delete` 时，按 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate) 逆序确定性调用各成员 `__deinit__`。含不可隐式拷贝成员时宿主自动禁止隐式拷贝（需显式 `move` 或实现 `__copy__`）。 |
| **独占堆 RAII 拥有（`string`、带捕获 `func(...) -> R` 与库智能指针）** | 在堆上分配资源并由单一所有者在离开作用域时通过 `__deinit__` 确定性释放（如 `string`、带捕获闭包，以及标准库/用户基于 `new`/`delete` + `__deinit__` 编写的 `UniquePtr[T]` 等）；通过 `move(x)` 零拷贝转移所有权。 |
| **手动堆管理与原生指针（`new`/`delete`、`*T`、`*const T`、`*Interface`、`*const Interface`）** | 可指向任意具体运行期类型、FFI 不透明类型或封闭运行期接口，支持多态向上转型 `*Derived -> *Base`、`*T -> *Interface`；不自动释放、不延长目标寿命；配对使用 `new` / `delete`（`delete` 自动触发虚析构与接口虚表 `delete_thunk`，自定义分配器可经 `(*p).__deinit__()` + `ptrData` / `runtimeSizeOf` / `runtimeAlignOf` 解耦释放）；悬垂解引用、Double-Free 与内存泄漏由开发者自行负责。 |
| **非拥有借用（`&T` / `&const T`、`&Interface` / `&const Interface`、`slice`、`mut_slice`、`[&]` 闭包）** | 零堆分配、不延长宿主寿命（局部 `const r: &const T = tempExpr;` 的块级临时延长除外）；支持形参、返回、局部变量与 `struct` / `class` 字段；语言不保证内存安全，目标销毁、覆写、`move` 或容器扩容后继续访问悬垂借用属 UB。 |

---

## 3. 可变性（`var` / `const`）与地点分类

### place-category

**表达式地点分类（Place Classification）** `[DONE]`

每个值表达式在静态语义上归属以下三类之一：

- **`MutablePlace`（可变左值）**：`var` 局部变量 / 全局变量 / 按值形参、任意可变引用 `&T`（形参、实例化为 `MutRef` 的模板 `forward` 形参及其 `forward(x)`、局部 `const r: &T`、字段 `obj.r`、捕获 `[&x]`、运行期 `for (&x in ...)` 与 `comptime for (&x in ...)` 别名以及返回 `&T` 的调用 / 下标 `__getitem__` / 解引用 `__deref__` 结果）、可变拥有对象（`struct` / `class` / `array` / `tuple`）的 `var` 字段或数组 / 元组下标元素（`arr[i]`、`t[0]`）、只读拥有对象（`ConstPlace`）上显式标注了 [`#[mutable]`](#place-const-value) 的实例字段、`mut_slice[T]` 下标元素、`*T` / `*Interface` 解引用目标。
- **`ConstPlace`（只读左值）**：非引用 `const` 绑定、已物化 `.rodata` 的 `comptime const` 常量、任意只读引用 `&const T`（形参、实例化为 `ConstRef` 的模板 `forward` 形参及其 `forward(x)`、局部 `const r: &const T`、字段 `obj.cr`、捕获 `[&const x]`、运行期 `for (&const x in ...)` 与 `comptime for (&const x in ...)` 别名以及返回 `&const T` 的调用 / 下标 `__getitem__` / 解引用 `__deref__` 结果）、实例化为 `OwnedRvalue` 的模板 `forward` 形参的**直接（裸）访问**、非引用 `const` 字段、只读拥有对象（含 `const` 绑定的 `struct` / `class` / `array` / `tuple`）的非引用且非 `#[mutable]` 字段或元素、`slice[T]` 下标元素、`*const T` / `*const Interface` 解引用目标。
- **`Rvalue`（临时右值）**：字面量、`new` 与 `delete` 表达式结果、函数按值返回值、`move(expr)` 移动结果、对 `OwnedRvalue` `forward` 形参执行 `forward(x)` 的移出结果、返回按值 `V` 的自定义下标读取 `c[k]`（`__getitem__ -> V`）、算术 / 构造表达式结果、临时对象的成员 / 元组元素 / 数组下标结果等无持久存储槽的临时值。
- **左值投影的静态对齐属性**：除上述可变性地点分类外，每个左值表达式在静态语义上沿左值投影链维护**未对齐状态（[`layout-packed`](09-layout-and-ffi.md#layout-packed)）**——沿括号分组与内联成员投影（`.field`、定长 `array[i]`、元组 `t[i]`、`.$#(name)`）向下继承，并在解引用独立指针 / 引用或下标切片跳转至新存储区域时按新目标重新判定。
- **自定义下标地点与可写回目标（`c[k]`）**：
  - 当自定义容器的 `__getitem__` 返回引用类型 **`&V`**（如 `func __getitem__(&self, k) -> &V`）时，`c[k]` 直接归属 **`MutablePlace`**（支持 `c[k] = v`、`c[k].field = x`、`c[k] += 1`、`&c[k]`、调用 `&self` 方法与链式嵌套下标 `m[i][j] = v`）；返回 **`&const V`**（如 `func __getitem__(&const self, k) -> &const V`）时，`c[k]` 直接归属 **`ConstPlace`**（零拷贝支持不可拷贝 RAII 元素）；
  - 当自定义容器的 `__getitem__` 按值返回 `V` 时，`c[k]` 在普通值位置（读取、`&` 取址、`&T` 绑定、`[&]` 捕获，以及作为外层成员 / 嵌套下标基址如 `c[k].x = 1`）**恒归属 `Rvalue`**（无持久存储槽）；仅当 `c[k]` 直接作为普通赋值 `=` 或复合赋值 `op=` 的**顶层左操作数**时，作为特殊的可写回目标按可选 `__setitem__(&self, k, v)` / [`op-compound-assign`](05-expressions-and-flow.md#op-compound-assign) 协议脱糖写回（要求容器 `c` 为 `MutablePlace`；若容器定义了 `__setitem__` 且存在顶层 `c[k] = v`，优先按 `__setitem__` 处理以支持代理写入或 `Map` 赋值即插入语义，否则在 `__getitem__ -> &V` 时直接对返回的 `MutablePlace` 执行常规赋值）。
- **匿名忽略位 `_` 与元组解构赋值**：
  - `_` 不属于可读取的值表达式，**仅允许**作为普通赋值 `=` 的左值（如 `_ = foo();`，立即丢弃并析构右侧临时值）或元组解构左值的忽略位（如 `(_, b) = pair();`）；禁止对 `_` 执行复合赋值（如 `_ += 1;`）、取地址、绑定 `&T` / `&const T` 或在其他表达式位置求值（对应 BNF `PrimaryExpr` 约束）；
  - **元组解构赋值**：`SimpleStmt` 左侧为元组字面量形态（如 `(a, b) = rhs;`、`(_, (b, c)) = rhs;`）且运算符为普通 `=` 时，要求 `rhs` 与左侧同构元组类型，且左侧每个非 `_` 叶子项均为 `MutablePlace`（禁止在解构赋值中使用复合赋值或剩余项 `...`）；求值顺序固定为**先完整求值右侧 `rhs`，再按从左到右顺序依次按 [`mem-raii-assign`](#mem-raii-assign) 析构旧值并写入各左值项**（保证 `(a, b) = (b, a);` 交换语义确定无覆盖；忽略位 `_` 对应的分量在右侧求值后按逆序析构丢弃）。

### place-const-value

**拥有型对象的 `const` 深度不可变语义** `[DONE]`

`const` 对所有拥有存储的对象——包括标量、`struct`、`class`、`enum`、`union`、`array`、`tuple`、`?T` 与 `string`——统一采用**深度不可变语义**（对象内部若包含下节所述的浅绑定引用、视图、指针字段，或显式标注了 `#[mutable]` 的内部可变实例字段，则对应成员的可写性分别由其句柄类型或 `#[mutable]` 契约决定）：

- 禁止对绑定本身重新赋值或通过 `move` 以外的方式修改槽位；
- 禁止修改其任意非 `#[mutable]` 内联嵌套字段或数组 / 元组元素；
- 禁止绑定到可写 `&T` 引用（[`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)）或调用 `&self` 方法；
- 禁止隐式转为 `mut_slice[T]`（[`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr)）或取可变 `*T`（[`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)）。
- **`#[mutable]` 内部可变性字段与 `HasInteriorMut` 传染契约**：
  - **允许目标**：内置属性 **`#[mutable]`**（见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)）仅允许标注在 `struct` 或 `class` 主定义体的 **`var` 实例字段**上（禁止标注于 `const` 字段、`static` 字段、`union` 字段、引用类型 `&T` / `&const T` 字段或 `comptime` 声明）；
  - **访问地点与零布局开销**：即使宿主对象处于 `ConstPlace`（如 `&const self` 实例方法、`const` 局部变量或全局 `const` 绑定），访问其 `#[mutable]` 实例字段仍直接产出 **`MutablePlace`**（允许赋值、调用 `&self` 方法、绑定 `&FieldTy` 或取可变 `*FieldTy`；若宿主属于 `#[packed]` 结构体，仍严格遵守 [`layout-packed`](09-layout-and-ffi.md#layout-packed) 未对齐左值禁令）；`#[mutable]` **不改变**任何类型大小、对齐或字段偏移，与 `#[repr("C")]` 完全兼容；
  - **`HasInteriorMut` 传染与 `.rodata` / 优化屏障**：任何包含 `#[mutable]` 字段的 `struct` / `class`，以及直接或递归包含此类字段、元素或基类的复合类型，自动标记 **`HasInteriorMut = true`**：
    1. **禁止放入硬件只读 `.rodata`**：声明为运行期 `const` 的全局变量 / `static const` 字段（如带内部锁的 [`#[globalAllocator]`](#mem-new-delete)）或 `const` 局部变量，只要 `HasInteriorMut == true`，均强制落入可写 `.data` 段或栈槽，绝不放入硬件只读页 `.rodata`；
    2. **后端优化屏障**：编译器后端对 `#[mutable]` 字段所占内存子区间禁止应用只读（`readonly` / `invariant`）或跨调用常量传播折叠优化，确保经 `&const self` 修改后的值立即可见、无 UB（经 `constCast` 改写**非** `#[mutable]` 的 `const` 字段依然属 UB）；
    3. **纯库组合与免重复标注**：标准库可直接在 `#[mutable]` 之上零开销构造 `UnsafeCell[T]`、`Cell[T]`、`Mutex`、`Atomic[T]`；只要内部类型提供 `&const self` 接口（如 `Mutex.lock(&const self)`），持有 `const lock: Mutex` 字段的外层业务 `struct` / `class` 无需重复标注 `#[mutable]` 即可在 `&const self` 方法中直接调用并自动继承 `HasInteriorMut = true`；
  - **`comptime` 纯净边界**：按 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 与 [`attr-runtime-tag`](08-comptime-and-metaprog.md#attr-runtime-tag)，`comptime const` 与 `.rodata` 运行期属性 Tag **禁止**物化 `HasInteriorMut == true` 的值（运行期模块顶层 `const` / `static const` 全局变量允许静态初始化并落入可写 `.data`）；在 `comptime` 编译期求值上下文中，**禁止**经由 `ConstPlace`（`const` 绑定或 `&const` 引用）写入 `#[mutable]` 字段（违者报编译错误，确保编译期常量求值纯洁确定）。

```ink
template[T: type]
public struct UnsafeCell {
    #[mutable]
    private var value: T;

    public func get(&const self) -> *T {
        return &self.value;                           // OK: #[mutable] 在 &const self 中产出 MutablePlace
    }
}

struct CachedText {
    public const text: string;
    #[mutable]
    private var cachedHash: u64 = 0;

    public func hash(&const self) -> u64 {
        if (self.cachedHash == 0) {
            self.cachedHash = computeHash(self.text); // OK: 合法内部可变性，无 UB
        }
        return self.cachedHash;
    }
}
```

> **注**：`string` 的字符内容始终不可变；`var s: string` 仅允许对变量本身重新赋值（触发旧串 `__deinit__`）或 `move(s)`。

### place-const-ref-view

**引用、非拥有视图与原生指针的浅绑定语义** `[DONE]`

- **引用类型（`&T`、`&const T`）、视图类型（`slice[T]`、`mut_slice[T]`）与指针类型（`*T`、`*const T`、`*Interface`、`*const Interface`）**采用**浅绑定语义**——变量或宿主结构体/类上的 `var` / `const` 仅作用于句柄槽位自身（引用槽位本身永远不可重绑定，局部与字段声明统一使用 `const`），所指目标是否可写完全由引用 / 视图 / 指针类型自身（只读 vs 可变）决定：
  - 通过 `&T` 引用、`mut_slice[T]` 下标或 `*T` / `*Interface` 解引用得到的地点为 **`MutablePlace`**（允许赋值改写目标、修改字段或调用 `&self` 方法；即使外层包含 `&T` 字段的 `struct` / `class` 本身绑定为 `const`，访问 `v.refField` 仍产出 `MutablePlace`，与 C++ 一致）；
  - 通过 `&const T` 引用、`slice[T]` 下标或 `*const T` / `*const Interface` 解引用得到的地点为 **`ConstPlace`**（目标对象深度只读）。
- **无类型标注变量的引用衰减（与 C++ `auto` 一致）**：省略 `: Type` 声明局部变量（如 `const v = refExpr;` 或 `var v = getRef();`）时，默认按值拷贝/移动目标值 `T`，不隐式推导为引用类型；需要建立局部引用别名时显式标注类型 `const r: &T = x;` 或 `const r: &const T = x;`。

---

## 4. 对象寿命边界与不保证内存安全契约

### escape-lifetime

**真实寿命边界** `[DONE]`

对象的寿命决定确定性 `__deinit__` 触发时机以及非拥有指针 / 引用 / 切片的有效期：

- **临时右值与局部 `&const T` 延长**：临时右值（含临时右值数组转只读切片）默认寿命止于所在完整语句结束（随后触发临时对象的 `__deinit__`）；**唯一 C++ 风格局部延长**：当纯临时右值直接用于初始化局部只读引用绑定（`const r: &const T = tempExpr;`）时，该临时对象的寿命延长至 `r` 所属词法块结束并按 `r` 的声明序参与 LIFO 析构（该延长仅适用于直接初始化局部 `&const T` 绑定，不适用于 `struct` / `class` 引用字段初始化或函数返回）。
- **块内局部变量（含 `for` / `while` 循环体内声明的 `struct` / `class` / `string` 变量）**：寿命自初始化完成起，止于**声明它的最内层词法块结束**（含单次循环迭代结束、`break` / `continue` / `return` 离开该块，即 `__deinit__` 执行或栈槽可复用点）；即使外层函数栈帧仍在运行，离开内层块后该变量及其拥有的堆缓冲寿命均已结束。
- **同块变量相对寿命**：按声明顺序进入作用域，退出时按 [`drop-order`](04-calls-and-lifecycle.md#drop-order) 与 `defer` 统一按 LIFO 逆序销毁，先声明变量在寿命上严格长于后声明变量。
- **按值形参（含按值 `self`）与调用帧**：按值形参的存储槽归属当前函数 / `lambda` 调用帧，寿命自进入函数 / 闭包体起止于本次调用返回（返回前执行形参 `__deinit__`）。
- **全局变量与已物化 `.rodata` `comptime const` 常量**：静态寿命，程序运行期全程有效。
- **`new` 分配的堆对象与手动分配的外部原生内存**：寿命自 `new`（或外部手动分配）起，止于配对的 `delete`（或外部释放函数）执行完毕。

### escape-ub-contract

**不保证内存安全与未定义行为（UB）责任契约** `[DONE]`

**Ink 不保证内存安全**（与 C++ 一致）：语言不引入借用检查器、`unsafe` 安全边界、`IsStackOnly` 限制或过程内静态逃逸分析，所有底层指针操作、无标签 `union` 读取、FFI 调用与手动堆管理（`new` / `delete`）均可直接使用，对象有效期与内存安全由开发者通过 RAII、智能指针、规范编码与工具链检查自行保障。

- **非拥有句柄不延长寿命**：切片（`slice[T]`、`mut_slice[T]`）、引用（`&T`、`&const T`，含 `&Interface` / `&const Interface`）、原生指针（`*T`、`*const T`、`*Interface`、`*const Interface`）和[引用捕获](04-calls-and-lifecycle.md#closure-capture-ref)（`[&y]`、`[&const y]`）均不延长目标对象的寿命（局部 `const r: &const T = tempExpr;` 直接延长该纯临时右值除外）。该规则同样适用于包含这些成员的复合类型以及擦除至堆上的 `func(...) -> R` 闭包。
- **典型内存未定义行为（UB）清单**：以下行为在编译期不保证被拦截，运行期发生即属未定义行为（UB）：
  1. **悬垂访问（Use-After-Free / Use-After-Scope）**：在目标对象[寿命](#escape-lifetime)结束后（包括局部栈槽与 RAII 对象析构、变量被 `move` 移出或覆盖赋值、容器扩容重新分配、`delete` 或手动释放堆内存后），继续解引用或读写指向该目标的指针、引用、切片或调用携带悬垂引用捕获的闭包；
  2. **非法释放与重复释放（Invalid Free / Double-Free）**：对非 `new` 分配的地址执行 `delete`，或对同一堆地址重复执行 `delete`；
  3. **非法指针与越界访存**：解引用 `null` / 伪造地址 / 未对齐指针、越界指针算术（`byteOffset`）或通过 `getUnchecked` 越界访问，以及经 `constCast` 写入只读内存（`.rodata` 或非 `#[mutable]` 的 `const` 存储）；
  4. **违反类型有效位型不变量**：经无标签 `union`、`ptrCast`、`fromAddr` 或 FFI 读出非法 `bool` / `char` / 非空指针 / 封闭 `enum` 位模式（见 [`mem-union-pod`](#mem-union-pod) 与 [`layout-ffi-validity`](09-layout-and-ffi.md#layout-ffi-validity)）。
- **确定性运行期陷阱（非 UB）**：算术整型除零（[`arith-int-div-rem`](02-types-and-conversions.md#arith-int-div-rem)）、内置数组与切片的常规下标/范围切片越界（[`op-indexing-slicing`](05-expressions-and-flow.md#op-indexing-slicing)）以及 `checkCast` 判空或动态转型失败（[`conv-explicit-cast`](02-types-and-conversions.md#conv-explicit-cast)）仍按规范触发确定性运行期陷阱。

```ink
struct NativeBuf {
    var data: array[u8, 16];
}

class Holder {
    public var header: array[u8, 64] = [0; 64];
    public var raw: *NativeBuf;

    public func __init__(&self, raw: *NativeBuf) -> void {
        self.raw = raw;
    }

    public func firstByte(&self) -> &u8 {
        return self.header[0];
    }
}

class Controller {
    public const holder: &Holder;                    // OK: C++ 风格引用字段

    public func __init__(&self, h: &Holder) -> void {
        self.holder = h;
    }
}

func lifetimeAndUnmanagedDemo(h: &const Holder, paramSlice: slice[u8], dst: *u8) -> slice[u8] {
    const p2: ?*const u8 = paramSlice.asPtr();
    if (p2 != null) {
        cMemcpy(dst, p2, paramSlice.len());          // OK: 直接使用指针与 FFI
    }
    const okTempRef: &const i32 = 42;                // OK: 直接初始化局部 &const 绑定，延长临时值至块结束
    _ = (&h, okTempRef);
    return paramSlice[1..];
}

comptime const UnmanagedChecks: tuple[bool, bool, bool, bool, bool, bool] = (
    isUnmanaged(i32),                                // true
    isUnmanaged(*Holder),                            // true（单槽原生指针本身为 unmanaged）
    isUnmanaged(&Holder),                            // false（引用类型非 unmanaged）
    isUnmanaged(string),                             // false（RAII 拥有型 string 带 __deinit__）
    isUnmanaged(Holder),                             // false（class 带虚表指针）
    std.builtin.isUnmanaged(type),                   // false
);

template[T: type]
where (isUnmanaged(T))
func inspectUnmanagedSlice(s: slice[T], sink: func(?*const T, usize) -> void) -> void {
    sink(s.asPtr(), s.len());
}
```
