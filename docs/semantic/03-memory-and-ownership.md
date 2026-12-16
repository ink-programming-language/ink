# 03. 内存模型、RAII 析构、`new` / `delete`、破坏性移动与寿命契约 `[DONE]`

本册定义 Ink 的确定性 RAII 内存模型（值/内联 `class` 与 `struct`、单对象 `new` / `delete` 与 `std.core.allocArray` / `freeArray` 手动堆管理、破坏性移动 `move(expr)`、覆盖赋值析构与无标签 `union` POD）、`unmanaged` 类型、地点分类、可变性，以及对象寿命与未定义行为（UB）责任契约。

- **前置参考**：[02-types-and-conversions.md](02-types-and-conversions.md)（`slice`/`mut_slice`/`*T`/`*const T`/`*Interface`/`&T`/`&const T`/`string`/`RuntimeTypeInfo` 与隐式转换）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`NewExpr`、`UnaryExpr`、`SimpleStmt`、`VarDecl`、`UnionDeclCore`）
- **后续关联**：[04-calls-and-lifecycle.md](04-calls-and-lifecycle.md)（传参、构造、确定性析构 `__deinit__`、`defer` 与闭包捕获）

---

## 1. RAII 内存模型、`new` / `delete`、破坏性移动与覆盖赋值

### mem-class-raii

**`class` 的值/内联 RAII 与虚析构** `[DONE]`

所有栈/内联对象与 RAII 资源的生命周期由确定性 RAII 与 `__deinit__` 管理；堆上动态对象由单对象 `new` / `delete`（[`mem-new-delete`](#mem-new-delete)）、`std.core.allocArray` / `freeArray` 或标准库智能指针管理：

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

**单对象 `new` / `delete`、Placement `new` 与动态堆数组原语** `[DONE]`

`new` 与 `delete` 专职**单对象**手动堆分配、Placement 原地构造与销毁（对应 BNF `NewExpr` 与 `UnaryExpr`），统一使用 AOT 与 InkVM 共享的进程堆分配器并严格尊重目标对齐要求（含 [`layout-align`](09-layout-and-ffi.md#layout-align) `#[align(N)]`）。动态长度堆数组由 `std.core.allocArray` / `freeArray`（基于 `std.builtin.allocBuffer` / `freeBuffer` 纯 Ink 实现）承载，不与单对象 `new` / `delete` 语法混用。

- **单对象堆分配 `new Type(args...) -> *T`（结果地点分类为 `Rvalue`）**：
  - **目标类型约束**：`Type` 必须为具体类型（允许标量、`struct`、`class`、`enum`、`union`、`string`、`array`、`slice`、**`mut_slice[U]`**、`tuple`、`?U`、指针、函数类型）；**禁止** `void`、裸 `Interface`、引用类型（`&U`/`&const U`）与 FFI 不透明类型；`IsComptimeOnly` 类型仅允许在 `comptime` 求值帧内配对分配与销毁（且不可物化至运行期，见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)）。
  - **构造解析规则**：
    1. **`struct` / `class`**：若用户定义了 `__init__`，按正常重载决议匹配 `__init__`；当传入 1 个同类型位置实参（可拷贝左值、一般 `Rvalue` 或 `move(val)`）且不存在精确匹配该同类型实参的 `__init__` 重载（或未定义用户 `__init__` 且并非匹配单字段合成构造器）时，直接按 [`mem-struct-copy`](#mem-struct-copy) 拷贝或搬移至新堆槽（支持 `new File(File.open("a"))`、`new File(move(f))` 及泛型 `new T(move(v))`）；其余情形调用合成构造器（泛型类型实参可唯一推导时可省略 `[...]`）；
    2. **`union`**：单具名字段 `new U(field = expr)`、唯一默认字段 `new U()`（两者均先整块清零未覆盖字节），或同类型单值直接按位拷贝 `new U(existingU)`；
    3. **标量、`enum`、`string`、`array`、`tuple`、`?U`、指针、切片（含 `slice[U]` / `mut_slice[U]`）与函数类型**：接受 1 个与 `Type` 兼容的位置实参（允许 [`conv-implicit`](02-types-and-conversions.md#conv-implicit)）写入新堆槽。
  - **非拥有与向上转型**：产出的 `*T` 为非拥有句柄，可隐式向上转型为 `*Base` / `*const Base` 或 `*Interface` / `*const Interface`（[`conv-implicit-polymorphic`](02-types-and-conversions.md#conv-implicit-polymorphic)）。
- **Placement `new`（就地构造，不分配堆内存）：`new[ptr] Type(args...) -> *T`**：
  - `ptr` 必须求值为与 `Type` **精确匹配**的可变非空原生指针 `*T`（禁止 `*Derived -> *Base` 隐式向上转型；禁止裸 `Interface`、引用、不透明类型或 `*const T`；**允许 `mut_slice[U]`** 等任意单对象类型以支撑 `List[mut_slice[U]]` 等泛型容器；泛型 `Type` 省略 `[...]` 时可由调用实参或 `ptr` 唯一推导）；
  - 按与单对象 `new Type(args...)` 完全相同的规则在 `ptr` 指向的未初始化槽位原地构造对象，并原样返回 `ptr`（`*T`，`Rvalue`）。
- **单对象堆销毁 `delete expr -> void`（地点分类为 `Rvalue`）**：
  - `expr` 静态类型必须为可变单对象堆指针 **`*T`、`?*T`、`*Interface`、`?*Interface`**（禁止 `*const`、`slice`/`mut_slice`、引用、非指针类型或 `*Opaque`）；
  - `?*T` / `?*Interface` 为 `null` 时为空操作；非空时按动态类型执行析构链并归还进程堆分配器（`*Base` 走虚析构；`*Interface` 经虚表 `delete_thunk` 销毁最派生具体对象；自定义分配器回收多态对象使用 `(*p).__deinit__()` 配合 `ptrData(p)` / `runtimeSizeOf(p)` / `runtimeAlignOf(p)`）。
- **底层未初始化容量缓冲、槽位搬移读出与动态长度堆数组原语（运行期与 `comptime` 统一可用）**：
  - **`std.builtin.allocBuffer[T](cap: usize) -> mut_slice[T]` / `std.builtin.freeBuffer(buf: mut_slice[T]) -> void`**：
    - 分配 / 释放 `cap` 个未初始化槽位（`T` 约束同单对象 `new`，含 `comptime` 内 `IsComptimeOnly`），配合 `asMutPtr()`、`ptr.add(i)`、Placement `new[ptr]`、`std.builtin.ptrTake` 与 `(*ptr).__deinit__()` 自举 `List[T]`、`Map[K, V]`、`Arena` 等容器；
    - `cap == 0` 返回 `{null, 0}`（零堆分配），`freeBuffer` 对 `len == 0` 为空操作；`cap * size(T)` 溢出 `usize` 时在运行期触发 OOM 致命错误、在 `comptime` 报编译错误；
    - 在 `comptime` 中逐槽位追踪初始化态：对含未析构非平凡槽位的缓冲调用 `freeBuffer`、对非 `allocBuffer` 缓冲或截断子切片调用 `freeBuffer`，均直接报编译错误（运行期属 UB）。
  - **`std.builtin.ptrTake[T](src: *T) -> T`（破坏性槽位搬移读出原语）**：
    - **类型与防切片约束**：签名 `template[T: type] where (isMovable(T) && !(typeInfo(T).kind == TypeKind.Class && !typeInfo(T).isFinal)) public func ptrTake(src: *T) -> T`（要求可变非空 `*T`，禁止 `*const T`；静态排除 `IsNonMovable`、`void`、裸 `Interface`、不透明类型及非 `#[final]` 的多态 `class`，杜绝经 `*Base` 按基类尺寸截断搬移派生类造成对象切片——多态容器统一持有 `*Base` 或 `UniquePtr[Base]`；支持 `#[final] class`、任意可移动 `struct`、含引用成员的 `struct`/`tuple` 以及 `comptime` 求值帧内的 `IsComptimeOnly` 类型）；
    - **运行期与 `comptime` 双期语义**：从 `src` 所指的**已初始化**槽位按类型 `T` 破坏性搬移读出值并返回 `Rvalue` `T`（零拷贝、不调用 `*src` 的 `__deinit__`，与 Placement `new[dst] T(...)` 及 `(*src).__deinit__()` 构成完整的原始槽位生命周期三原语）；在 `comptime` 求值器中，校验 `src` 指向当前存活的 `ComptimeLocal` 或 `ComptimeHeap` 内已初始化的精确 `T` 槽位（指向静态符号、已释放内存、越界槽位或未初始化槽位直接报编译错误），读出值后立即将该槽位状态重置为**未初始化**（故容器扩容循环经 `new[dst] T(ptrTake(src))` 搬空旧缓冲后，旧缓冲全部槽位恢复为未初始化，可直接合法调用 `freeBuffer(oldBuf)`）。
  - **`std.core.allocArray[T](len: usize) -> mut_slice[T]`、`std.core.allocArray[T](len: usize, initVal: T) -> mut_slice[T]` 与 `std.core.freeArray(s: mut_slice[T]) -> void`**：
    - 以纯 Ink 源码基于 `allocBuffer` / `new[ptr]` / `(*ptr).__deinit__()` / `freeBuffer` 实现，同时支持运行期与 `comptime`；
    - `len == 0` 返回 `{null, 0}`（零堆分配；双参版仍求值 `initVal` 1 次，与 `[v; 0]` 一致）；`len * size(T)` 溢出按 OOM / 编译错误处理；
    - 单参 `allocArray[T](len)` 要求 `T` 为**零参可构造类型**：内置数值标量（`0`）、`bool`（`false`）、`char`（`'\0'`）、`?U`（`null`）、`string`（`""`）、`slice`/`mut_slice`（`{null, 0}`）、具备可访问无参或全默认形参构造器的 `struct`/`class`、具唯一默认字段的 `union`，以及元素递归满足此条件的 `array`/`tuple`（**明确排除**非空指针 `*U`/`*Interface`、非空 `func` 与 `enum`，防止零初始化破坏有效位型）；
    - 双参 `allocArray[T](len, initVal)` 要求 `T` 可按 [`mem-struct-copy`](#mem-struct-copy) 拷贝，按顺序初始化全部 `len` 个元素；
    - `freeArray(s)` 对 `len == 0` 为空操作，非空时按逆序（`len - 1` 至 `0`）调用 `(*slot).__deinit__()` 并归还堆块。
- **零大小类型（ZST）契约**：对 `size(T) == 0` 的 ZST，`new T(...)` 返回对齐的非空哨兵指针（地址值等于对齐值），`allocBuffer` / `allocArray` 在 `len > 0` 时返回 `{sentinel_ptr, len}`，均不触发实际堆分配；配对的 `delete` / `freeArray` / `freeBuffer` 仅按序执行析构（若有）而不归还进程堆。
- **进程级全局分配器 `#[globalAllocator]`**：
  - 可标注于模块顶层运行期全局变量（非 `comptime`、非 `#[linkImport]` 的 `const` 或 `var`），全程序至多 1 个；
  - 其具体类型须在主定义中提供 `public`、非泛型、非虚实例方法 `alloc(&const self, size: usize, align: usize) -> ?*u8` 与 `free(&const self, ptr: *u8, size: usize, align: usize) -> void`（无额外形参；内部可变状态通过 `#[mutable]` 承载）；
  - 运行时保证永远满足 `size > 0`、`align` 为 2 的正整数次幂，且 `free` 传入与对应 `alloc` 精确匹配的 `(ptr, size, align)`；`alloc` 返回 `null` 触发 OOM 致命错误；
  - 静态初始化早于一切 `#[init]` 就绪，统一接管 AOT 与 InkVM 的运行期 `new`、`delete`、`allocBuffer`/`freeBuffer`、`string` 与堆擦除闭包（若声明为 `var` 并在运行期重赋值，释放先前分配器分配的活对象属 UB）。
- **未定义行为与 `comptime` 拦截边界**：对非 `new` 地址（栈变量、全局地址、成员偏移指针、`allocBuffer` 缓冲或外部 C 内存）执行 `delete`、对截断子切片执行 `freeArray`/`freeBuffer`、重复释放（Double-Free）、在已初始化槽位盲目执行 `new[ptr]` 泄漏资源、对未初始化槽位调用 `ptrTake` 或经 `ptrTake` 搬空后未以 `new[ptr]` 重建即读取/重复析构，以及释放后继续访问（Use-After-Free），在运行期属 UB，在 `comptime` 中作为确定性编译错误拦截（`comptime` 堆分配在单次编译期求值结束前须全部释放，详见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)）。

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

- `struct` 采用栈/内联连续存储（无隐藏 `vptr`），支持方法、`__init__`、`__deinit__`、`__copy__`、运算符协议、`extend` 与封闭 `interface` 实现；定义 `__deinit__` 或含需析构字段时按 [`drop-order`](04-calls-and-lifecycle.md#drop-order) 与 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate) 确定性析构。

### mem-struct-copy

**`struct` / `class` 拷贝协议与禁止隐式浅拷贝边界** `[DONE]`

- **默认隐式逐字段拷贝**：
  - 未显式定义用户 `__deinit__` 与 `__copy__`、非 `IsNonMovable`、且全部实例字段（以及 `class` 直接基类）均支持隐式拷贝的 `struct` / `class`，默认支持**隐式逐字段值拷贝**（涵盖全部标量、`enum`、`union`、指针、切片、非 Ink 裸函数指针、`RuntimeTypeInfo`，以及元素均可拷贝的 `array` / `tuple` / `?T`；含 `&T` / `&const T` 引用成员且无用户 `__deinit__` 的 `struct` / `class` / `tuple` 允许浅拷贝构造至新绑定，但按 [`mem-raii-assign`](#mem-raii-assign) 禁止整体覆盖赋值）；
  - 含可拷贝 RAII 字段（如 `string`）但自身未自定义 `__deinit__` 的类型（如 `struct Person { var name: string; }`）同样默认支持逐字段拷贝（逐字段调用各成员的 `__copy__`）；
  - **派生 `class` 自动合成拷贝**：若 `Base` 定义了可访问的 `func __copy__(&const self) -> Base` 且 `Derived : Base` 未自定义 `__deinit__` / `__copy__`、非 `IsNonMovable`、且本级字段均可拷贝，则编译器对 `Derived` 合成的逐字段拷贝先调用 `Base.__copy__()` 初始化基类子对象并写入 `Derived` 虚表，再拷贝本级字段。
- **默认禁止隐式拷贝**：
  - 显式定义了用户 `__deinit__`、属于 `IsNonMovable`、或直接/递归包含不可隐式拷贝字段（如默认 Ink ABI `func(...) -> R` 或未实现 `__copy__` 的自定义 `__deinit__` 类型）的类型，**默认禁止隐式拷贝**；仅允许借用、指针传递、保证就地构造或（对可移动类型）显式 `move`。
- **显式拷贝协议 `func __copy__(&const self) -> Self`**：
  - 任意 `struct` / `class`（不论是否定义 `__deinit__` 或 `#[nonmovable]`）均可在主定义内显式实现 `func __copy__(&const self) -> Self`（非 `static`、非泛型、非 `comptime`、带函数体）；实现后在需要值拷贝处自动调用，亦允许外部在可见作用域内显式调用 `x.__copy__()` 或派生类内调用 `super.__copy__()`；
  - **可见性**：遵循 [`basic-vis-default`](01-basic-concepts.md#basic-vis-default) 模块级可见性——`private __copy__` 仅限同模块内隐式/显式拷贝，跨模块值拷贝须声明 `public func __copy__`；
  - **多态基类引用禁止隐式值拷贝**：即使非 `#[final]` 的 `Base` 本身可拷贝，禁止经 `&Base` / `&const Base` 或 `*Base` / `*const Base` 解引用按值拷贝构造 `Base`（防止对象切片）。

### mem-raii-move

**破坏性移动原语 `move(expr)` 与合法地点边界** `[DONE]`

- **内建特殊原语**：`move(expr)`（`std.builtin.move`，Special Form，仅限直接调用，严格 1 个位置实参）执行破坏性按位搬移，要求 `isMovable(typeof(expr)) == true`（无论 `expr` 是左值还是 `Rvalue`）。
- **破坏性按位搬移与已移出（Moved-From）静态跟踪**：
  - 对局部拥有绑定 `x` 执行 `move(x)` 时，将 `x` 按位搬移至目标槽（零析构），并在控制流分析中将 `x` 静态标记为**已移出**（对平凡可拷贝类型同样标记为已移出，非泛型处可发冗余提示）：
    1. 移出后禁止读取、借用、再次 `move` 或调用方法（编译期报错）；
    2. `var` 绑定经整体重赋值（`x = newVal;`）恢复有效（必然已移出时跳过旧值析构；部分分支移出汇合的可能已移出状态在运行期按条件析构旧值）；
    3. 离开词法块时跳过必然已移出槽位的 `__deinit__`，部分分支移出（含 `&&`/`||`/`?.`/`if` 短路与条件分支）或部分初始化的绑定按实际初始化态条件析构；
    4. **循环回边与兄弟子表达式**：循环体内 `move(x)` 后若存在未重赋值即到达回边或 `continue` 的路径，报 Use-After-Move 错误；同一复合表达式/函数调用的多个兄弟子表达式中同时读取/借用并 `move` 同一绑定（如 `f(x, move(x))`、`x.m(move(x))`）直接报编译错误。
- **合法地点边界**：
  - **允许**：对当前函数/闭包内的**局部拥有绑定**（非引用局部 `var`/`const`、按值形参、`OwnedRvalue` `forward` 形参）整体执行 `move(x)`，或对可移动纯右值 `Rvalue` 透传 `move(expr)`；
  - **禁止**：对任意引用绑定、`[x]`/`[x = expr]` 闭包捕获、`[xs...]` 闭包参数包捕获、`defer` 体内引用到的外层局部绑定、模块全局变量/`static var`、`struct`/`class` 字段、`array`/`slice`/`mut_slice`/`tuple` 元素或 `*p` 解引用目标执行 `move`；
  - 从可变地点换出独占所有权统一使用 `std.core.swap`（签名 `template[T: type] func swap(a: &T, b: &T) -> void`，以纯 Ink 源码基于 `std.builtin.ptrTake` 与 Placement `new[ptr]` 实现，同时支持运行期与 `comptime`，自交换 `swap(x, x)` 经 `&a == &b` 保证安全无操作；禁止用于 `IsNonMovable`、非 `#[final] class`、裸 `Interface`、`#[packed]` 未对齐地点及含引用成员的类型）。
- **`#[nonmovable]`、`IsNonMovable` 传染、保证就地构造与 `isMovable(T)`**：
  - **声明与传染**：`#[nonmovable]` 仅可标注带体 `struct` / `class`；任何标注 `#[nonmovable]` 或直接/递归包含 `IsNonMovable` 字段、基类、数组元素、元组分量、可空内层或闭包按值捕获成员的类型，自动标记为 **`IsNonMovable`**（`isUnmanaged == false`，默认禁止隐式拷贝）；
  - **编译期谓词 `isMovable(T) -> bool`**：穿透透明 `using` 别名，`IsNonMovable`、`void`、裸 `Interface` 与不透明类型返回 `false`，其余具体类型返回 `true`；
  - **禁止操作**：静态禁止 `move(x)`（含 `Rvalue`）、`ptrTake`、`swap`、整体覆盖赋值 `lhs = rhs;`、闭包按移动捕获、未实现 `__copy__` 时的闭包按值捕获或非就地拷贝，以及返回已落位局部绑定（`var m = Mutex(); return m;`）；
  - **保证就地构造（零搬移直接构造于最终目标槽位）**：
    1. 局部绑定初始化（`var m = Mutex();`）、单对象 `new Mutex()`、Placement `new[ptr] Mutex()`、字段行内默认值、`__init__` 首次字段赋值 `self.lock = Mutex();`、数组/元组/单层可空/`IfExpr` 纯右值构造（如 `[Mutex(), Mutex()]`、`(Mutex(), 1)`、`const opt: ?Mutex = Mutex();`）、函数按值形参直接传入构造右值（`take(Mutex())`）及纯右值返回链（`func makeMutex() -> Mutex { return Mutex(); }`）；
    2. 跨函数/容器传递已落位 `IsNonMovable` 对象时，使用 `&T`/`&const T` 借用或 `*T`/`UniquePtr[T]` 句柄（`*Mutex` 与 `UniquePtr[Mutex]` 自身满足 `isMovable == true`）。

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

- 对可变左值 `lhs`（或尚未初始化的延迟局部 `const` / `__init__` 内未初始化 `const` 或引用字段的首次初始化）执行普通赋值 `lhs = rhs;` 时，确定性顺序固定为：
  1. **定位左值子表达式并完整求值右侧 `rhs`**：从左到右定位 `lhs` 的基址、成员路径、指针解引用与下标表达式，并完整求值 `rhs`（完成拷贝或搬移）得到 `newVal`；
  2. **按第 1 步完成后的初始化状态条件析构旧槽**：若 `lhs` 为非平凡可析构类型且在**第 1 步求值 `rhs` 完成后**仍处于已初始化状态（必然已初始化时直接析构；可能已移出/可能已初始化时按运行期初始化态条件析构；必然未初始化或已在第 1 步中被 `move(lhs)` 移出时**跳过析构**），对 `lhs` 原存储值执行 `__deinit__`（[`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)）；
  3. **写入新值**：将 `newVal` 写入 `lhs` 并将其状态置为已初始化。
- 该顺序保证 `a = a;`、`a = move(a);`、`a = transform(move(a));` 与 `(a, b) = (move(b), move(a));` 既不提前破坏旧值，亦不因右侧移出左值而触发双重析构。
- **引用、多态与不可覆写类型边界**：
  - 对可变引用 `r: &T` 执行 `r = rhs;` 覆写所指目标 `T`（不重绑定 `r`）；
  - 禁止通过非 `#[final]` `&Base` 或 `*Base` 解引用整体覆盖赋值（防对象切片）；
  - **禁止默认整体覆盖赋值的类型**：直接或递归包含引用成员（`&T`/`&const T`）、非引用 `const` 实例字段或 `IsNonMovable` 的类型（及其 `?T`/`array`/`mut_slice` 元素）均禁止执行整体覆盖赋值 `a = b;`（允许构造新实例、无初值局部变量的首次就地初始化，或单独修改其可变字段与调用 `&self` 方法）。

### mem-union-pod

**无标签 `union` 的字段、重叠读写与编译期访问** `[DONE]`

无标签 `union` 用于 C FFI 互操作和重叠内存布局。全部实例字段位于偏移 `0`，没有运行期判别位。非不透明的带体 `union` **必须至少包含 1 个实例字段**（禁止 0 字段空 `union Empty {}`）。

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
  - **构造表达式 `UnionName(f = expr)`（含单默认字段无参 `UnionName()`，见 [`init-syntax-scope`](04-calls-and-lifecycle.md#init-syntax-scope)）**：先将整个 `union` 存储槽的全部字节（含超出 `size(TypeOf(f))` 的尾部字节与内部对齐填充字节）**确定性清零**，再于偏移 `0` 写入 `f` 的值表示（确保无未初始化脏字节泄漏且静态物化字节唯一确定）；
  - **已有实例字段赋值 `u.f = expr`（或经 `&` / `*` 原地修改 `u.f`）**：仅原地改写偏移 `[0, size(TypeOf(f)))` 范围内的字段字节（不隐式整块清零），超出 `size(TypeOf(f))` 的尾部字节保留覆写前原字节；写入含对齐填充字节的 `struct` 字段后，其填充字节位置的取值未指明（Unspecified）。
- **运行期跨字段重叠读取（Type Punning）与有效位型 UB 边界**：
  - **直接跨字段字节重解释**：运行期写入字段 `a` 后允许直接读取或借用另一重叠字段 `b`，语义为按 `TypeOf(b)` 的内存表示重解释偏移 `[0, size(TypeOf(b)))` 处的底层字节（后端优化器不得假设同一 `union` 的不同字段互不别名）；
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
  - **编译期禁止访问非活跃字段**：在 `comptime` 求值期间，读取非当前活跃字段、对非活跃字段绑定 `&T` / `&const T`、取址 `&u.other` 或直接修改非活跃字段的嵌套子成员，**一律直接报编译错误**（编译期标量位模式互转使用 `std.core` 的 `toBits` / `fromBits` 等纯方法）；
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

`unmanaged` 界定**平凡可按位拷贝、可移动（非 `IsNonMovable`）、无内部可变性（非 `HasInteriorMut`）、平凡可析构（无 `__deinit__` 与 `__copy__`）、无虚表指针（无 `class`）、非引用/切片视图且非 `IsComptimeOnly`** 的纯原生运行期值类型（与 FFI 安全独立判定：`RuntimeTypeInfo` 与 `*Interface` 满足 `unmanaged` 但非 FFI 安全）：

- 全部运行期标量：`i8`–`i64`、`u8`–`u64`、`isize`、`usize`、`f32`、`f64`、`bool`、`char`；
- 全部纯标量 `enum`、非不透明 `union`、`RuntimeTypeInfo`、非 Ink `#[abi(...)]` 裸函数指针及其可空形态；
- 全部原生指针及其可空形态：`*T`、`*const T`、`?*T`、`?*const T`、`*Interface`、`*const Interface`、`?*Interface`、`?*const Interface`；
- 未定义 `__deinit__` 与 `__copy__`、非 `IsNonMovable`、非 `HasInteriorMut`（无 `#[mutable]` 字段）且全部字段/元素均为 `unmanaged` 的 `?T`、非不透明 `struct`、`array`、`tuple`（0 字段空 `struct` 与 `tuple[]` 均满足；`array[T, 0]` 仍按 `T` 判定）。

**编译期内置谓词 `isUnmanaged(T) -> bool`（`std.builtin.isUnmanaged`，Special Form）**：

- 穿透透明 `using` 别名严格按上述定义在全 `type` 值域闭合求值（不报错）；对 `void`、裸 `Interface`、不透明类型、`IsComptimeOnly`、`IsNonMovable`、`HasInteriorMut`（含 `#[mutable]`）、切片视图、引用、`class`、`string`、默认 Ink ABI `func(...) -> R`、匿名闭包、定义了 `__deinit__`/`__copy__` 的 `struct` 及其递归复合类型均求值为 `false`（指向它们的原生指针仍为 `true`）。
- 可用于 `where (isUnmanaged(T))`、`comptime if`、`comptime const` 及运行期表达式。

### mem-quadrant

**对象持有形态总览（非规范性速查）** `[DONE]`

| 持有形态 | 责任契约与规范主出处 |
| :--- | :--- |
| **内联按值持有**（`struct`/`class`/`array`/`tuple`） | 宿主直接拥有存储并按 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate) 逆序析构 |
| **独占堆 RAII 句柄**（`string`、带捕获 `func`、`UniquePtr`） | 离开作用域确定性释放，按 [`mem-raii-move`](#mem-raii-move) 转移所有权 |
| **手动堆管理与原生指针**（`new`/`delete`、`allocArray`/`freeArray`、`*T`/`*Interface`） | 不自动释放，由调用方配对管理（[`mem-new-delete`](#mem-new-delete)） |
| **非拥有借用**（`&T`/`&const T`、`slice`/`mut_slice`、`[&]` 闭包） | 不延长目标寿命，超期访问属 UB（[`escape-ub-contract`](#escape-ub-contract)） |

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
  - 当 `__getitem__` 返回 `&V` 时，`c[k]` 归属 `MutablePlace`；返回 `&const V` 时归属 `ConstPlace`；按值返回 `V` 时在普通值位置恒归属 `Rvalue`；
  - 顶层普通赋值 `c[k] = v`：若容器 `c`（`MutablePlace`）定义了 `__setitem__(&self, k, v)`，优先按 `__setitem__` 脱糖（支持 `Map` 赋值即插入或代理写回），否则在 `__getitem__ -> &V` 时直接对返回的 `MutablePlace` 执行常规赋值；顶层复合赋值 `c[k] op= v` 按 [`op-compound-assign`](05-expressions-and-flow.md#op-compound-assign) 执行（有 `__getitem__ -> &V` 时原地修改，按值 `__getitem__ -> V` 时经 `__getitem__` + `__setitem__` 写回）。
- **匿名忽略位 `_` 与元组解构赋值**：
  - `_` 仅允许作为普通赋值 `=` 的左值（`_ = foo();`，包括 `void` 表达式；非 `void` 临时值在语句末析构）或元组解构左值忽略位（`(_, b) = pair();`）；禁止复合赋值、取址、引用绑定及其他表达式位置；
  - **元组解构赋值**：`SimpleStmt` 左侧为元组形态（含 `() = unit();`、`(a,) = single();`、`(a, b) = rhs;`、`(_, (b, c)) = rhs;`）且运算符为普通 `=` 时，要求 `rhs` 同构且每个非 `_` 叶子项为可赋值左值（含自定义 `c[k]` 写回项与延迟未初始化局部 `const` 首次赋值；禁止剩余项 `...`）；求值顺序固定为**先完整求值右侧 `rhs`，再按从左到右顺序依次按 [`mem-raii-assign`](#mem-raii-assign) 写入各非 `_` 目标左值，最后在语句末按逆序析构所有忽略位 `_` 对应的临时分量**。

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
  - **`HasInteriorMut` 传染与静态存储边界**：任何包含 `#[mutable]` 字段的 `struct` / `class`，以及递归包含此类成员或基类的复合类型，自动标记 **`HasInteriorMut = true`**（同时满足 `isUnmanaged == false`）：
    1. **禁止放入只读静态存储**：运行期 `const` 全局变量 / `static const` 字段若 `HasInteriorMut == true`，强制落入可写静态存储（具体段与优化屏障见 [`arch-sema-hir-hooks`](architecture.md#arch-sema-hir-hooks)），运行期经 `&const self` 修改后的值立即可见、无 UB（经 `constCast` 改写非 `#[mutable]` 的 `const` 存储依然属 UB）；
    2. **纯库组合与免重复标注**：标准库基于 `#[mutable]` 构造 `UnsafeCell[T]`、`Cell[T]`、`Mutex`、`Atomic[T]`，持有这些字段的外层类型无需重复标注即可自动继承 `HasInteriorMut = true`；
  - **`comptime` 纯净边界**：
    - `comptime const` 与运行期属性 Tag 禁止物化 `HasInteriorMut == true` 的值；运行期表达式中内联 `comptime(expr)` 求得 `HasInteriorMut == true` 的值时，物化为调用点可写临时/目标槽位副本（不放入只读静态存储）；
    - 在 `comptime` 求值上下文中，**禁止**经由 `ConstPlace`（`const` 绑定或 `&const` 引用）对 `#[mutable]` 字段执行赋值、绑定可变 `&T`、调用 `&self` 方法或取可变指针 `&self.mutField`（防止经 `UnsafeCell.get(&const self) -> *T` 绕过只读边界，违者报编译错误）。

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

- **临时右值与局部 `&const T` 延长**：
  - 临时右值默认寿命止于所在完整语句结束（随后触发临时对象 `__deinit__`）；
  - 当纯临时右值直接用于初始化局部只读引用绑定（`const r: &const T = tempExpr;`）时，该临时对象（穿透括号 `(temp)`、纯右值子成员/数组/元组投影如 `makeStruct().field`、`[1, 2, 3][0]`，以及单步隐式转换物化的临时如 `Derived()`、`Quad(...)`、`42 -> ?i32` 和 `const r: &const slice[i32] = [1, 2, 3];` 的底层临时数组）寿命延长至 `r` 所属词法块结束并按 `r` 声明序参与 LIFO 析构；该延长不穿透一般函数调用（如 `id(makeVal())`），亦不适用于结构体/类字段初始化或 `return`。
- **块内局部变量**：寿命自初始化完成起，止于声明它的最内层词法块结束（同块先声明变量严格长于后声明变量）。
- **按值形参（含按值 `self`）**：寿命自进入函数 / `lambda` 体起，止于本次调用返回。
- **全局变量与已物化 `comptime const` 常量**：静态寿命，程序运行期全程有效（全局 RAII 退出清理见 [`basic-program-entry`](01-basic-concepts.md#basic-program-entry)）。
- **`new` / `allocArray` / `allocBuffer` 堆对象与外部手动分配内存**：寿命自对应分配起，止于配对的 `delete` / `freeArray` / `freeBuffer` 或外部释放函数执行完毕。

### escape-ub-contract

**内存安全责任与未定义行为（UB）契约** `[DONE]`

**Ink 不保证内存安全**：所有原生指针、无标签 `union` 读取、FFI 调用与手动堆管理均可直接使用，对象有效期与内存安全由开发者通过 RAII、智能指针与规范编码自行保障。

- **非拥有句柄不延长寿命**：切片、引用、原生指针与引用捕获闭包均不延长目标寿命（上方局部 `const r: &const T = tempExpr;` 延长除外）。
- **典型内存未定义行为（UB）清单**：
  1. **悬垂或已搬空槽位访问**：目标寿命结束（离开作用域、被 `move` / 覆盖赋值、经 `ptrTake` 搬空后未以 `new[ptr]` 重建、容器扩容或堆释放）后继续经指针、引用、切片或引用捕获闭包访问，或令外层作用域对已搬空且未重建的槽位再次执行 `__deinit__`；
  2. **非法或重复释放**：对非配对来源地址或截断子切片执行 `delete` / `freeArray` / `freeBuffer`，对未初始化槽位执行 `ptrTake` / `(*p).__deinit__()`，或重复释放（Double-Free）；
  3. **非法指针与越界访存**：解引用 `null` / 伪造 / 未对齐指针、越界指针算术、经 `constCast` 写入只读静态存储或非 `#[mutable]` `const` 对象；
  4. **违反类型有效位型不变量**：经 `union`、`ptrCast`、`fromAddr` 或 FFI 读出非法 `bool` / `char` / 非空指针 / 封闭 `enum` 位模式（见 [`mem-union-pod`](#mem-union-pod) 与 [`layout-ffi-validity`](09-layout-and-ffi.md#layout-ffi-validity)）。
- **确定性运行期陷阱（非 UB）**：算术整型除零、内置数组/切片常规下标与范围切片越界、`fromRawParts(null, len > 0)` 以及 `checkCast` 失败均触发确定性运行期陷阱。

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
        cMemcpy(dst, checkCast[*const u8](p2), paramSlice.len()); // OK: 显式解包后直接使用指针与 FFI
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
