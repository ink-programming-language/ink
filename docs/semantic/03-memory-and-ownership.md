# 03. 内存、所有权与对象寿命 `[DONE]`

本册规定对象的存储与所有权、移动和赋值、可变性、寿命及访问失效对象的后果。

- **前置参考**：[02-types-and-conversions.md](02-types-and-conversions.md)（`slice`/`mut_slice`/`*T`/`*const T`/`*Interface`/`&T`/`&const T`/`string`/`RuntimeTypeInfo` 与隐式转换）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`NewExpr`、`UnaryExpr`、`SimpleStmt`、`VarDecl`、`UnionDeclCore`）
- **后续关联**：[04-calls-and-lifecycle.md](04-calls-and-lifecycle.md)（传参、构造、确定性析构 `__deinit__`、`defer` 与闭包捕获）

---

## 1. 对象存储、移动与赋值

### mem-struct-value

**`struct` 的值语义** `[DONE]`

`struct` 按值内联存储，可直接存入栈帧、对象字段、数组或元组。实现接口时的布局见 [`value-no-inherit`](06-oop-and-interfaces.md#value-no-inherit)，构造与析构分别见 [`init-syntax-scope`](04-calls-and-lifecycle.md#init-syntax-scope)、[`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)。

### mem-class-raii

**`class` 的值语义** `[DONE]`

`class` 与 [`struct`](#mem-struct-value) 采用相同的按值存储方式。`class` 另有单继承、虚表分派和隐式虚析构，见 [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch) 与 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)。

以下示例对照[基类绑定](02-types-and-conversions.md#conv-implicit-polymorphic)、[拷贝构造](#mem-struct-copy)和[拷贝赋值](#mem-copy-assign)。

```ink
class Animal {
    public var hp: i32 = 100;
    #[virtual]
    public func speak(&const self) -> string { return "..."; }
    public func __deinit__(&self) -> void {}    // 隐式虚析构
}

class Dog : Animal {
    public var name: string;
    public func __construct__(&self, name: string) -> void {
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
    return a.speak();                           // 按 a 所指对象的动态类型分派
}

func classRaiiDemo() -> void {
    var localDog = Dog(name = "Rex");           // 栈上内联 RAII，离开块确定性析构
    const refAnimal: &const Animal = localDog;  // OK: 只读基类引用直接绑定 localDog
    _ = greet(refAnimal);                       // 调用 Dog.speak()，返回 "Rex"

    const heapAnimal: *Animal = new Dog(name = "Max"); // OK: *Dog -> *Animal 堆多态指针
    defer delete heapAnimal;                    // OK: 离开作用域经虚析构释放 Dog
    _ = greet(*heapAnimal);                     // OK: 解引用绑定 &const Animal

    var sliced: Animal = localDog;             // 独立的 Animal
    _ = greet(sliced);                         // 返回 "..."
    var copied = refAnimal;                    // 从基类引用拷贝出 Animal
    copied.hp = 42;
    const target: &Animal = localDog;
    target = copied;                           // localDog.hp 变为 42，name 仍为 "Rex"
    *heapAnimal = localDog;                    // 只更新 Max 的 Animal 部分
    _ = greet(refAnimal);                      // 原引用仍分派到 Dog.speak()，返回 "Rex"
    _ = greet(*heapAnimal);                    // 返回 "Max"
}
```

### mem-new-delete

**单对象分配与原始缓冲区** `[DONE]`

`new` 和 `delete` 处理单个对象。AOT 与 InkVM 共用进程堆，遵循 [`layout-align`](09-layout-and-ffi.md#layout-align)。动态数组由 `std.core.allocArray` 和 `freeArray` 管理。

两种 `NewExpr` 按以下顺序执行。

1. 确定目标槽。`new T(args...)` 先分配存储，分配失败时不求值构造实参。`new[ptr] T(args...)` 只求值一次 `ptr`，保存所得地址。
2. 显式实参和省略的默认实参按 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order) 求值和绑定。需要[就地构造](#mem-raii-move)的实参直接使用最终目标槽，包括同型直接初始化和[合成构造器的字段初始化](04-calls-and-lifecycle.md#init-default-synth)。
3. 按下述规则完成初始化并返回指针。

- **堆分配 `new T(args...)`** 成功时返回非空、非拥有的 `*T` 右值，可按 [`conv-implicit-polymorphic`](02-types-and-conversions.md#conv-implicit-polymorphic) 向上转型。`T` 须是具体类型，排除 `void`、裸接口、引用与不透明类型。`IsComptimeOnly` 仅能在编译期求值帧内配对分配与销毁，禁止物化到运行期。
  1. `struct` / `class` 的构造器选择与直接初始化见 [`init-syntax-scope`](04-calls-and-lifecycle.md#init-syntax-scope)，对象就绪与 `__init__` 的调用见 [`init-complete`](04-calls-and-lifecycle.md#init-complete)。
  2. `union` 的三种构造形式见 [`init-syntax-scope`](04-calls-and-lifecycle.md#init-syntax-scope)，字段构造与整值拷贝见 [`mem-union-pod`](#mem-union-pod)。
  3. 其余满足上述约束的具体值类型只接受一个位置实参。以 `T` 为期望类型初始化目标槽，允许 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 规定的隐式转换，遵循 [`mem-struct-copy`](#mem-struct-copy) 和 [`mem-raii-move`](#mem-raii-move) 的拷贝、移动与就地构造规则。例如，若按值形参 `f: F` 的 `F` 推导为可移动的匿名闭包类型，则 `new F(move(f))` 保留该类型。编译期可用 `new type(i32)` 或 `new Code[CodeKind.Expr](quote[CodeKind.Expr] { 1 })`，均须配对 `delete`。
- **原地构造 `new[ptr] T(args...)`** 不分配堆内存，按上述规则在已有槽位构造。构造完成后返回指向新对象的 `*T` 右值，地址与第一步保存的地址相同。`ptr` 及其副本能否访问新对象见 [`escape-lifetime`](#escape-lifetime)。
  - `ptr` 必须是精确匹配的可变指针 `*T`，其值须非空，不接受 `*const T` 或隐式基类转换。泛型实参可从 `ptr` 或构造实参唯一推导。
  - 在目标槽中开始构造时判定能否写入。若实参就地初始化目标或其字段，以首次就地初始化开始时的槽位状态为准。未初始化的槽可直接构造，包括[显式析构](04-calls-and-lifecycle.md#drop-raii-aggregate)后的槽。若槽内仍有存活对象，仅当该对象[平凡可析构](04-calls-and-lifecycle.md#drop-trivial)且其类型不属于 [`IsNonMovable`](#mem-raii-move) 时才允许覆盖。运行期还要求 `ptr` 满足 `align(T)` 对齐。对能静态确定的运行期覆盖违约，编译器可发出告警。
  - 局部绑定的取址前提和移出后在原槽构造对象的清理责任见 [`mem-raii-assign`](#mem-raii-assign)。构造期间经已有指针访问目标对象的限制见 [`init-complete`](04-calls-and-lifecycle.md#init-complete)。联合体字段槽的定位与激活见 [`mem-union-pod`](#mem-union-pod)。
  - 例如在编译期，若 `p` 指向 `allocBuffer[Code[CodeKind.Expr]]` 返回的缓冲区中的一个未初始化槽，`new[p] Code[CodeKind.Expr](fragment)` 可拷贝同类型的 `fragment`，传入 `Code[CodeKind.Stmt]` 则报类型错误。
- **单对象堆销毁 `delete expr -> void`（地点分类为 `Rvalue`）**：
  - `expr` 静态类型必须为可变单对象堆指针 `*T`（含 `*Interface`）。禁止 `*const T`、`*Opaque`、函数指针、切片、引用和非指针类型。
  - 指针值为 `nullptr` 时不执行操作。非空时按动态类型析构对象并释放原分配。编译期归还 [`ComptimeHeap`](08-comptime-and-metaprog.md#ct-materialize)。运行期归还进程堆，`*Base` 与 `*Interface` 通过 `delete_thunk` 销毁最派生对象，按其实际大小、对齐释放。接口视图的有效表和失效条件见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)。运行期使用自定义分配器或手动回收多态对象时，须在 `(*p).__deinit__()` 前用 `ptrData(p)`、`runtimeSizeOf(p)` 和 `runtimeAlignOf(p)` 取得所需的数据地址、尺寸和对齐。
- **原始缓冲区与动态数组**。以下操作均支持运行期和 `comptime`。
  - **释放前提**。`freeBuffer` 和 `freeArray` 按 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order) 求值并绑定实参后，若 `len == 0` 则直接返回，不检查来源、完整性或槽位状态，也不释放任何分配。非空时，`freeBuffer` 和 `freeArray` 的实参须分别是配对的 `allocBuffer` 和 `allocArray` 返回的完整缓冲区。
  - **`std.builtin.allocBuffer[T](cap: usize) -> mut_slice[T]` / `std.builtin.freeBuffer[T](buf: mut_slice[T]) -> void`**：
    - `allocBuffer` 分配 `cap` 个未初始化槽位。`T` 的约束同单对象 `new`，包括编译期求值中的 `IsComptimeOnly` 类型。可配合 `asMutPtr()`、`ptr.add(i)`、`new[ptr]`、`ptrTake` 和 `(*ptr).__deinit__()` 实现 `List[T]`、`Map[K, V]` 和 `Arena`。
    - `cap == 0` 时返回 [规范空切片](09-layout-and-ffi.md#layout-pointer-abi)，不分配堆内存。对于有目标 ABI 布局的元素，若 `cap * size(T)` 超过目标 `isize.MAX`，则在运行期触发进程级致命 OOM 错误，在 `comptime` 报编译错误。纯编译期元素的容量与寻址见 [`ct-slot-addressing`](08-comptime-and-metaprog.md#ct-slot-addressing)。
    - 调用 `freeBuffer` 归还缓冲区前，须析构或移出其中所有[非平凡可析构](04-calls-and-lifecycle.md#drop-trivial)的对象。
  - **破坏性读出 `std.builtin.ptrTake[T](src: *T) -> T`**
    - 要求非空可变指针，约束为 `where (isMovable(T) && !(typeInfo(T).kind == TypeKind.Class && !typeInfo(T).isFinal))`。禁止按基类尺寸搬出派生对象。允许 `#[final] class`、含引用成员的可移动结构体或元组，以及编译期帧内的可移动 `IsComptimeOnly` 值。
    - 从已初始化的 `src` 槽移出 `T` 右值，原槽变为未初始化，不拷贝、不调用原槽析构。即使写成 `ptrTake(&x)`，也只搬空所指槽位。绑定状态和自动清理责任见 [`drop-rebuild`](04-calls-and-lifecycle.md#drop-rebuild)。运行期违约见 [`escape-ub-contract`](#escape-ub-contract)，编译期校验见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。
  - **`std.core.allocArray[T](len: usize) -> mut_slice[T]`、`std.core.allocArray[T](len: usize, initVal: T) -> mut_slice[T]` 与 `std.core.freeArray[T](s: mut_slice[T]) -> void`**：
    - `allocArray` 通过 `allocBuffer[T](len)` 取得未初始化的槽位，按下标从小到大逐个初始化。容量检查和超限处理与 `allocBuffer` 相同。核心包与编译器的分工见 [`arch-sema-core-items`](architecture.md#arch-sema-core-items)。
    - **单参版**要求 `T` 能公开零参构造。每个槽位独立执行一次[就地默认构造](#mem-raii-move)，不要求 `T` 可拷贝或可移动。
      - 数值取 `0`，`bool` 取 `false`，`char` 取 `'\0'`，接受 [`nullptr`](02-types-and-conversions.md#conv-nullptr) 的指针取 `nullptr`，`string` 取 `""`，两种切片取[规范空切片](09-layout-and-ffi.md#layout-pointer-abi)。Ink ABI 双槽函数值、匿名闭包和枚举不符合条件。
      - `struct` / `class` 需有公开无参或全默认形参的 [`__construct__`](04-calls-and-lifecycle.md#init-syntax-scope)，`union` 需有唯一默认字段。定长数组和元组按分量顺序递归应用上述规则。
    - **双参版**要求 `T` 满足 [`mem-struct-copy`](#mem-struct-copy) 的公开可拷贝条件。按[普通传参规则](01-basic-concepts.md#basic-exec-order)初始化按值形参 `initVal` 一次，再从该形参向每个目标槽直接拷贝一次。逐槽拷贝不移出 `initVal`，也不参与 `T(initVal)` 的构造器重载决议。
    - `len == 0` 时两版都返回 [规范空切片](09-layout-and-ffi.md#layout-pointer-abi)，不分配堆内存、不初始化元素。双参版仍求值实参并初始化 `initVal` 一次。
    - `freeArray` 对非空切片按下标从大到小逐槽调用 `(*slot).__deinit__()`，最后用 `freeBuffer` 归还缓冲区。
- **进程级全局分配器 `#[globalAllocator]`**：
  - 全程序至多指定一个全局分配器。允许标注的变量见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)。
  - 分配器须为 `struct`、`enum` 或 `union`，在主定义中提供公开、非泛型、非 `comptime` 的实例方法 `alloc(&const self, size: usize, align: usize) -> *u8` 与 `free(&const self, ptr: *u8, size: usize, align: usize) -> void`，不能有额外形参。
  - 内部状态可用 [`#[mutable]`](#place-const-value)。分配器按 [`basic-global-init`](01-basic-concepts.md#basic-global-init) 静态就绪，接管进程堆的全部分配。编译期堆见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。
  - **分配请求**。运行时保证 `size > 0`，`align` 为 2 的非负整数次幂（含 `1`）。分配失败时 `alloc` 返回 `nullptr`，运行时触发进程级致命 OOM 错误。
  - **成功分配**。`alloc` 返回的非空地址须满足 `align` 对齐，从该地址起至少有 `size` 字节连续、可读写的原始存储，与其他存活分配的范围不重叠。在配对的 `free` 调用前，分配器须保持该范围的地址和有效性，不得提前回收或复用。即使实际分配更多，调用方也只能使用请求的范围，不能假定存储已清零或对象已初始化。
  - **释放**。调用方负责在释放前完成所需的[析构](04-calls-and-lifecycle.md#drop-raii-aggregate)。运行时调用 `free` 时须传入对应 `alloc` 返回的原始地址和请求时的 `size`、`align`。`free` 只归还存储。释放后该次分配失效，分配器可复用存储。
  - 违反上述分配或释放契约，或在 `alloc`、`free` 内重入全局堆分配（如 `new`、分配[字符串缓冲](02-types-and-conversions.md#type-string)或闭包堆擦除），运行期均属 UB。重复释放见 [`escape-ub-contract`](#escape-ub-contract)。调试模式可检查这些违约。
- 手动内存操作的运行期违约见 [`escape-ub-contract`](#escape-ub-contract)。编译期槽位检查与泄漏诊断见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。

下例用 [`#[noncopyable]`](#mem-copy-protocol) 禁止拷贝 `UniquePtr`。调用方仍须保证同一个堆对象只交给一个持有者管理。`get()` 返回的裸指针只供借用，用它构造另一个持有者或自行 `delete` 仍可能导致[重复释放](#escape-ub-contract)。

```ink
template[T: type]
#[noncopyable]
struct UniquePtr {
    private var ptr: *T;

    public func __construct__(&self, ptr: *T = nullptr) -> void {
        self.ptr = ptr;
    }

    public func get(&const self) -> *T {
        return self.ptr;
    }

    public func reset(&self, next: *T = nullptr) -> void {
        if (self.ptr != next) {
            delete self.ptr;
            self.ptr = next;
        }
    }

    public func __deinit__(&self) -> void {
        delete self.ptr;
    }
}

func newDeleteDemo() -> void {
    const p: *i32 = new i32(42);
    *p += 1;
    delete p;

    var a = UniquePtr[Dog](new Dog(name = "Buddy"));
    var b = UniquePtr[Dog](new Dog(name = "Max"));
    // var copy = a;       // 编译错误，禁止拷贝构造
    // b = a;              // 编译错误，禁止拷贝赋值
    var c = move(a);       // c 接管 Buddy
    // _ = a.get();        // 编译错误，a 已移出
    const owner = &b;
    b = move(c);           // 整体替换 b 的旧值，释放 Max
    _ = (*owner).get();    // 通过赋值前取得的指针访问 b，得到 Buddy 的地址。退出作用域时由 b 释放 Buddy
}

public struct Number {
    public var value: i32;
    public func __construct__(&self, value: i32) -> void { self.value = value; }
    public func __construct__(&self, other: &const Number) -> void { self.value = other.value + 1; }
}

func arrayCopyDemo() -> bool {
    const seed = Number(10);
    const next = Number(seed);                 // 同型构造器将值加一
    const items = allocArray[Number](2, seed); // 合成拷贝逐字段复制，两个元素均为 10
    defer freeArray(items);
    freeArray(items[2..2]);                    // 空尾片不释放 items
    // freeArray(items[1..2]);                 // 运行期 UB，非空截断子切片
    return next.value == 11 && items[0].value == 10 && items[1].value == 10;
}
```

### mem-copy-protocol

**拷贝协议的声明与合成** `[DONE]`

以下协议只能在 `struct` 和 `class` 的主定义中声明。每种协议至多声明一次，必须是有函数体、非静态、非泛型、未标注 `comptime` 的实例方法。`other` 是一个必选普通形参，名称可变。

| 签名 | 用途 |
| --- | --- |
| `func __copy__(&const self) -> Self` | [拷贝构造](#mem-struct-copy)，以 `self` 为源创建新值 |
| `func __assign__(&self, other: &const Self) -> void` | [拷贝赋值](#mem-copy-assign)，以 `other` 为源更新已有的 `self` |

- 标注 [`#[noncopyable]`](08-comptime-and-metaprog.md#attr-model) 的类型禁止拷贝构造和拷贝赋值。编译器不合成 `__copy__` 和 `__assign__`，声明其中任一方法即报编译错误。该属性不影响[移动与就地构造](#mem-raii-move)或[整体替换](#mem-raii-assign)，可与 `#[nonmovable]` 同时使用。
- 类型未标注 `#[noncopyable]` 时，对每个未声明的协议方法分别检查合成条件。派生类和含不可拷贝字段的类型也按此规则处理。自定义 `__deinit__` 不阻止合成。自定义 `__copy__` 和 `__assign__` 中的一个也不阻止合成另一个。合成方法按类型定义模块的权限访问基类和字段的协议。
- 隐式使用和显式调用都检查[可见性](01-basic-concepts.md#basic-vis-default)。合成方法随类型可见。需要的操作不可用或不可访问时，在使用处报编译错误，不回退到其他协议。类方法的派发、限定调用和属性限制分别见 [`class-dispatch-static`](06-oop-and-interfaces.md#class-dispatch-static)、[`class-super-dispatch`](06-oop-and-interfaces.md#class-super-dispatch) 和 [`attr-model`](08-comptime-and-metaprog.md#attr-model)。
- 对裸指针字段，合成代码只复制地址。对整数句柄，只复制数值。若类型直接管理这些资源，作者须自行处理资源复制和释放，避免泄漏或重复释放。即使 `__copy__` 已实现深拷贝，合成赋值也不会自动调用它。

**编译期拷贝查询**。以下 [`std.builtin`](01-basic-concepts.md#basic-prelude-reserved) 谓词接受 `type` 值，展开透明别名，在查询处按普通访问权限、协议合成条件及对应操作的静态限制判定。它们不创建对象，也不调用用户代码。`void`、裸接口、引用和不透明类型均返回 `false`。

- `isCopyConstructible(T) -> bool` 判断能否从 `T` 的只读左值[拷贝构造](#mem-struct-copy)同型新对象。它检查 `const dst: T = src;` 的初始化，不参与 [`T(src)` 的构造器重载决议](04-calls-and-lifecycle.md#init-syntax-scope)。
- `isCopyAssignable(T) -> bool` 判断能否将 `T` 的只读左值用[普通赋值](#mem-raii-assign)写入已有的可写 `T` 对象。目标为独立的完整对象。该查询与拷贝构造分别判定。

操作不可用或不可访问时，相应查询返回 `false`。不能仅按显式方法列表判定，也不能在协议缺失时改用按位拷贝。

### mem-struct-copy

**拷贝构造与 `__copy__`** `[DONE]`

拷贝构造在未初始化的目标槽中创建新值。按目标类型选择[拷贝协议](#mem-copy-protocol)。自定义 `__copy__` 的 `self` 是源对象或其对应的基类子对象，直接以目标槽作为[返回值槽](04-calls-and-lifecycle.md#drop-order)。[`IsNonMovable`](#mem-raii-move) 本身不禁止自定义 `__copy__`。完整对象与基类子对象的就绪时机、虚表和 `__init__` 的调用见 [`init-complete`](04-calls-and-lifecycle.md#init-complete)。

**默认合成**

- 合成要求类型不属于 [`IsNonMovable`](#mem-raii-move)，且直接基类和非引用实例字段都可拷贝构造。
- 标量、枚举、[允许按位拷贝的联合体](#mem-union-plain)、原生指针、切片、[单槽裸函数指针](09-layout-and-ffi.md#layout-pointer-abi)、运行期反射句柄和编译期的 `type` 值均可拷贝。`Code[Kind]` 和匿名闭包的拷贝规则分别见 [`meta-quote-hygiene`](08-comptime-and-metaprog.md#meta-quote-hygiene) 和 [`closure-type-anon`](04-calls-and-lifecycle.md#closure-type-anon)。数组和元组分别按元素类型和非引用分量类型递归判定。可拷贝的 RAII 字段调用各自的拷贝协议，如 `struct Person { var name: string; }`。
- Ink ABI 双槽 `func` 的限制见 [`closure-fn-value`](04-calls-and-lifecycle.md#closure-fn-value)。

**逐项拷贝顺序**

- 合成拷贝构造先拷贝直接基类子对象（若有），再按声明顺序从源对象的对应字段初始化本级实例字段。字段的行内默认值不参与拷贝。
- 数组和元组按下标递增依次拷贝元素或分量。
- 匿名闭包按参数包展开后的捕获声明顺序拷贝已有的捕获槽，不重新求值捕获表达式。

每项按自身的拷贝协议完成初始化后才开始下一项。嵌套的逐项拷贝也遵循这一顺序。引用字段、引用分量和引用捕获只复制绑定，不要求所借用的对象可拷贝。

```ink
class InitCounter {
    public var count: i32 = 0;
    public func __init__(&self) -> void { self.count += 1; }
}

func copyCounter() -> i32 {
    const source = InitCounter(); // __init__ 将 count 从 0 改为 1
    const copy = source;          // 合成拷贝保留 1，不再执行 __init__
    return copy.count;            // 1
}
```

```ink
struct Stamp {
    var id: i32;
    var trace: *i32;
    func __copy__(&const self) -> Self {
        *self.trace = *self.trace * 10 + self.id;
        return Stamp(self.id, self.trace);
    }
}

func copyOrder() -> i32 {
    var n: i32 = 0;
    const f = lambda[pair = (Stamp(1, &n), Stamp(2, &n)), last = Stamp(3, &n)]() {};
    n = 0; // 只记录下一次拷贝
    const g = f;
    return n; // 123，先完成 pair 的两个分量，再拷贝 last
}
```

**类的按值切片**

通过[按值上转](02-types-and-conversions.md#conv-implicit-polymorphic)初始化 `Base`，或从基类引用（`&Base`、`&const Base`）及指针解引用（`*p`，其中 `p` 为 `*Base` 或 `*const Base`）拷贝出 `Base` 时，只要求 `Base` 可拷贝。结果是独立的完整 `Base` 对象。即使实际对象是不可拷贝的 `Derived`，也不影响这次构造。

源是派生类右值时也不单独移出基类子对象。`var b: Base = move(d);` 先按 [`mem-raii-move`](#mem-raii-move) 移出完整的 `d`，再从该右值拷贝构造 `b`。临时派生对象按[临时值寿命](#escape-lifetime)完整析构。

### mem-raii-move

**破坏性移动与就地构造** `[DONE]`

`std.builtin.move(expr)` 是仅可直接调用的特殊原语，接受一个位置实参。无论操作数是左值还是右值，都要求 `isMovable(typeof(expr))` 为真。移动、[`ptrTake`](#mem-new-delete) 和 `swap` 是否触发构造协议见 [`init-complete`](04-calls-and-lifecycle.md#init-complete)。

**移出与恢复**

1. `move(x)` 按位转移局部拥有值，原槽回到未初始化状态，不执行析构。即使 `x` 平凡可拷贝，也标记为已移出，禁止读取、借用、调用方法或再次移出。非泛型处可提示移动冗余。
2. 移出后的重建见 [`mem-raii-assign`](#mem-raii-assign)，退出作用域时的条件析构见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)。
3. 循环外绑定和经典 `for` 初始化的单槽绑定移出后，若存在未重赋值就到达回边、步进或 `continue` 的路径，报编译错误。每轮重建的循环体局部值和 `for-in` 头绑定可在当轮移出。
4. 按 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order) 沿各求值路径依次检查读取、借用和移出。普通函数体的静态判定不随某次调用的求值阶段改变。对没有规定先后关系的兄弟表达式，禁止一边读取或借用同一绑定、一边移出它，也禁止重复移出。

**调用中的直接借用**

按[重载决议](04-calls-and-lifecycle.md#call-overload-viable)选定的实际传递方式检查。若调用目标、接收者或实参直接借用局部拥有绑定或其内联子对象，从建立借用起到该次调用完成，后续求值不得移出该拥有绑定，包括在嵌套调用中移出。违反时报编译错误。

- 直接借用包括调用时只读借用的函数值、引用接收者、`&T` 或 `&const T` 的直接绑定，以及 [`forward`](04-calls-and-lifecycle.md#call-param-forward) 的 `MutRef` 和 `ConstRef`。按值拷贝或绑定到独立转换临时不保留对原槽的直接借用。经其他别名访问失效槽位见 [`escape-ub-contract`](#escape-ub-contract) 和 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。
- 例如 `x.m(move(x))` 在 `m` 借用接收者时报错。`x.isValid() && take(move(x))` 和 `[x.len(), consume(move(x))]` 中，对接收者的借用在移出前已结束。

```ink
func f(a: i32, b: i32) -> i32 { return a + b; }
func g(a: &const i32, b: i32) -> i32 { return a + b; }

func moveOrder() -> void {
    var x: i32 = 10;
    // _ = f(move(x), x);          // 编译错误，读取已移出的槽
    // _ = f(move(x), move(x));    // 编译错误，重复移出
    // _ = g(x, move(x));          // 编译错误，首个实参仍直接借用 x
    _ = f(x, move(x));             // 先拷贝后移出
    x = 10;
    _ = f(b = x, a = move(x));     // 先求值源码中靠前的 b
    x = 10;
    _ = f(g(x, 0), move(x));       // 内层调用已返回独立值
}
```

**可移动的地点**

- 当前函数、闭包或编译期帧内的局部拥有绑定可整体移动，包括普通非引用 `var` / `const`、按值形参和 `self`、`OwnedRvalue` 转发形参。非引用 `comptime var` 仅在 [`ct-var-scope`](08-comptime-and-metaprog.md#ct-var-scope) 允许修改原槽的使用点可移出。可移动的纯右值可直接透传。
- 禁止移动 `comptime const`、引用、闭包捕获（含捕获包）、全局变量、静态字段、持久左值的字段或数组和元组元素，以及经切片、引用或指针取得的目标。活跃 `defer` 引用的绑定及 `defer` 体对外层绑定的限制见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)。
- **临时宿主的部分移出**。按值取得临时对象的非引用字段、数组元素或元组分量时，普通成员访问、下标与[判空链](05-expressions-and-flow.md#op-optional-chain)的最终投影遵循同一规则（地点分类见 [`place-category`](#place-category)）。
  - 仅当该值可移动、宿主是拥有该值的 `Rvalue`，且沿内联投影路径的每一级宿主均未定义用户 `__deinit__` 时，才可移出。移出后，宿主清理时跳过该项，其余项仍按 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate) 逆序析构。
  - 若任一级宿主有用户析构器或子对象不可移动，只能按值拷贝或借用。按值读取时无法拷贝则报编译错误，显式 `move` 也不能绕过限制。借用不移出子对象。
  - 例如 `makeOwner()` 按值返回含[Ink ABI 双槽函数值](04-calls-and-lifecycle.md#closure-fn-value)字段 `callback` 的 `Owner`。若 `Owner` 没有用户析构器，`var f = makeOwner().callback;` 只把 `callback` 交给 `f`。若 `Owner` 定义了 `__deinit__`，该语句因无法拷贝该字段而报错。
- **交换已初始化的可变槽位**。运行期与编译期求值均可使用 `std.core.swap`，签名为 `template[T: type] func swap(a: &T, b: &T) -> void`。
  - 两个槽位互换所持的值和所有权，不调用 `__copy__`、`__assign__` 或 `__deinit__`。运行期按位交换。编译期按求值器中的值交换，包括没有运行期布局的 `T = type`。实现可使用编译器内建操作，不依赖普通构造器重载决议。
  - 自交换 `swap(x, x)` 不执行操作，编译期按槽位身份判定是否为同一槽位。
  - 禁止交换 `IsNonMovable`、非 `#[final] class`、裸 `Interface`，以及直接或递归含有引用成员或非引用 `const` 实例字段的类型。两个槽位的对齐要求见 [`layout-packed`](09-layout-and-ffi.md#layout-packed)。
- **`#[nonmovable]`、`IsNonMovable` 传染、保证就地构造与 `isMovable(T)`**：
  - 标注 `#[nonmovable]` 的类型（适用目标见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)）为 `IsNonMovable`。直接或递归包含 `IsNonMovable` 实例字段、基类、数组元素（含 `array[T, 0]`）、元组分量、联合体字段（含非活跃字段）或闭包按值捕获成员的类型也为 `IsNonMovable`，均满足 `isUnmanaged == false`。拷贝构造见 [`mem-struct-copy`](#mem-struct-copy)。
  - **编译期谓词 `isMovable(T) -> bool`**：穿透透明 `using` 别名，`IsNonMovable`、`void`、裸 `Interface`、引用类型（`&U` / `&const U`）与不透明类型返回 `false`，其余具体类型返回 `true`；
  - **禁止操作**。静态禁止 `move(x)`（含 `Rvalue`）、`ptrTake`、`swap`、对已初始化的整个对象赋值（含[拷贝赋值](#mem-copy-assign)和[整体替换](#mem-raii-assign)）、闭包按移动捕获、未实现 `__copy__` 时的闭包按值拷贝捕获或非就地拷贝。已落位局部绑定的直接返回限制见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)。原地构造 `new[ptr]` 的槽位要求见 [`mem-new-delete`](#mem-new-delete)。
  - **保证就地构造（零搬移直接构造于最终目标槽位）**：
    1. 下列位置可直接在最终槽中构造纯右值，不经过搬移。
       - 局部初始化、延迟声明的非引用 `var` / `const` 首次赋值、全局或静态字段的静态初始化。
       - 堆分配与原地构造（如 `new Mutex()`、`new[ptr] Mutex()`）、[同类型直接初始化](04-calls-and-lifecycle.md#init-syntax-scope)（如 `Mutex(makeMutex())`、`new Mutex(makeMutex())`、`new[ptr] Mutex(makeMutex())`）和单参 [`allocArray[T](len)`](#mem-new-delete) 的递归默认构造。
       - 字段行内默认值、[合成构造器的字段实参](04-calls-and-lifecycle.md#init-default-synth)、[`__construct__` 内字段首次赋值](04-calls-and-lifecycle.md#init-definite)，以及闭包初始化捕获 `lambda[m = Mutex()]()`。
       - [内置数组元素](05-expressions-and-flow.md#op-collection-literal)、元组、[联合体字段初始化](#mem-union-pod)、`IfExpr`、`ComptimeIfExpr`、[`orelse`](05-expressions-and-flow.md#op-nullable-ops) 的命中分支、`cast[TargetType](expr)`。例如 `[Mutex(), Mutex()]` 和 `(Mutex(), 1)`。
       - 按值实参 `take(Mutex())`。返回值槽的初始化另见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)。
    2. 跨函数/容器传递已落位 `IsNonMovable` 对象时，使用 `&T`/`&const T` 借用或 `*T`/`UniquePtr[T]` 句柄（`*Mutex` 与 `UniquePtr[Mutex]` 自身满足 `isMovable == true`）。

```ink
// 用固定的 fd 模拟打开文件，只演示对象的移动和析构。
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
    // var copy = a;                  // 可编译，但会复制同一个 fd，两个析构器都将尝试关闭它
    var b = move(a);                  // a 已移出，原文件由 b 持有
    // _ = a.read();                  // Error: mem-raii-move（禁止读取已移出绑定）
    if (cond) {
        var c = move(b);              // cond 为真时，在内层块末析构 c
        _ = c.read();
    }
    a = File.open("c.txt");           // 重建 a，不析构已移出的旧值
    _ = a.read();
    // 函数退出时，cond 为假则析构 b。两条路径都会析构重建后的 a
}

#[nonmovable]
public struct SelfNode {
    private var selfPtr: *SelfNode = nullptr;
    public func __construct__(&self) -> void {} // 公开零参构造，selfPtr 使用行内默认值
    public func __init__(&self) -> void { self.selfPtr = &self; } // 对象就绪后保存最终地址
}

func makeNode() -> SelfNode {
    return SelfNode();                // OK: 直接在调用方的目标槽位构造 SelfNode
}

func nonmovableDemo() -> void {
    var n = makeNode();               // OK: 直接在 n 的栈槽完成构造
    const p: *SelfNode = new SelfNode(); // OK: 堆上就地构造，*SelfNode 本身可自由移动
    defer delete p;
    const pairs = allocArray[array[SelfNode, 2]](3); // 在六个最终槽位分别构造 SelfNode
    defer freeArray(pairs);
    const pair = [SelfNode(), SelfNode()];          // 两次独立构造
    const single = [makeNode(); 1];                 // 直接在唯一的数组元素槽中构造
    // const repeated = [makeNode(); 2];            // 编译错误，SelfNode 不可拷贝
    // var n2 = move(n);              // Error: mem-raii-move（IsNonMovable 禁止 move）
    _ = &n;
}
```

### mem-copy-assign

**拷贝赋值与 `__assign__`** `[DONE]`

[普通赋值](#mem-raii-assign)选择拷贝赋值时，以目标地点的静态类型 `T` 决定操作。直接使用源对象中对应的 `T`，不先拷贝构造 `T` 临时值，也不要求 `T` 自身可拷贝构造。源为右值时，临时对象按其完整类型[清理](#escape-lifetime)。

[拷贝协议](#mem-copy-protocol)、[赋值目标的寿命规则](#mem-raii-assign)和 [`IsNonMovable` 的写入限制](#mem-raii-move)同时适用于隐式赋值和显式调用。`IsNonMovable` 目标不合成赋值方法。

- **自定义**。调用[赋值方法](#mem-copy-protocol) `lhs.__assign__(rhs)`，按 [`&self`](04-calls-and-lifecycle.md#call-param-class-self) 和 [`&const Self`](04-calls-and-lifecycle.md#call-param-const-ref) 绑定。编译器不额外赋值基类或字段。
  - 方法体可更新可写字段，仍须遵守[引用绑定](#place-const-ref-view)和[只读性](#place-const-value)。
  - `x = x;` 以及经不同别名进行的自赋值也调用该方法。实现须能处理源与目标为同一对象的情况。
- **默认合成**。直接基类和全部实例字段都须能从相应的只读左值赋值。引用字段和非引用 `const` 字段阻止本级合成。
  1. 先对直接基类子对象赋值，再按声明顺序依次对本级实例字段赋值。
  2. 合成方法对数组字段逐维按下标递增赋值，按元素判定可赋值性。对基类、非数组字段和数组元素使用各自的[写入规则](#mem-raii-assign)，包括调用它们的自定义赋值方法。调用用户方法时，源和目标须满足[对齐要求](09-layout-and-ffi.md#layout-packed)。
- **目标对象**。拷贝赋值不析构或重建目标。经基类视图赋值时，合成方法只更新该基类子对象。自定义实现须保持目标的动态类型和虚表。对已有借用的影响见 [`mem-raii-assign`](#mem-raii-assign)，与构造协议的关系见 [`init-complete`](04-calls-and-lifecycle.md#init-complete)。

```ink
struct Record {
    public var value: i32;
    public var writes: i32 = 0;

    public func __assign__(&self, other: &const Self) -> void {
        self.value = other.value;
        self.writes += 1;
    }
}

func assignmentDemo() -> void {
    var src = Record(value = 7);
    var dst: Record;
    dst = src;                      // 首次初始化，合成拷贝构造，writes 为 0
    dst = src;                      // 调用 __assign__，writes 为 1
    dst = dst;                      // 自赋值也调用一次，writes 为 2
    var saved = move(dst);
    dst = src;                      // 重建已移出的槽，writes 为 0
    dst = move(saved);              // 同型拥有右值整体替换，writes 为 2，saved 已移出
}
```

### mem-raii-assign

**局部首次初始化、赋值与重建** `[DONE]`

**局部首次初始化**

- 非引用局部 `var` 或 `const` 只能通过声明初值或对整个绑定的 `=` 赋值完成首次初始化。解构赋值中的每个独立绑定也可整体初始化。对延迟初始化的 [`const`](#place-const-value) 赋值时须能静态证明它必然尚未初始化。不可移动值的就地构造见 [`mem-raii-move`](#mem-raii-move)，局部引用的绑定时机见 [`place-const-ref-view`](#place-const-ref-view)。
- 读取、移出、借用或取址前，必须能静态证明该绑定在所有可达求值路径上均已完成首次初始化，否则报编译错误。借用包括绑定 `&T` 或 `&const T`、引用传参和引用捕获。`&x` 与 `std.builtin.addrOf(x)` 均受此限制，因此 `new[&x] T(...)` 不能用于首次初始化。
- [原始缓冲区的槽位构造](#mem-new-delete)和[显式析构或 `ptrTake` 后的槽位恢复](04-calls-and-lifecycle.md#drop-rebuild)不属于局部绑定的首次初始化。

**移出后的绑定与原槽**

[局部拥有绑定](#mem-raii-move) `x` 移出后，只有对 `x` 本身整体赋值（`=`）才能重建绑定，且 `x` 在写入点须为 [`MutablePlace`](#place-category)。例如，按值形参和按值 `self` 可以重建，只读的 `const` 和 [`OwnedRvalue` 转发形参](04-calls-and-lifecycle.md#call-param-forward)不能。`comptime var` 的原槽权限见 [`ct-var-scope`](08-comptime-and-metaprog.md#ct-var-scope)。

若用移出前取得的指针 `p` 在原槽中执行 [`new[p] T(...)`](#mem-new-delete)，新对象由调用方手动清理。经 `p` 构造或修改对象均不改变 `x` 的已移出状态。原指针定位槽位和访问对象的条件见 [`escape-lifetime`](#escape-lifetime)。

**赋值顺序与写入限制**

普通赋值 `lhs = rhs;` 和[复合赋值](05-expressions-and-flow.md#op-compound-assign) `lhs op= rhs;` 共用以下求值顺序。[元组解构赋值](#place-category)另有规定。

1. 从左到右定位左侧，基址、成员路径、解引用和下标实参各求值一次。若赋值目标本身是数组或切片的单元素下标，或是自定义下标（顶层下标），这一步只缓存该下标的基址与实参。`mut_slice` 缓存 `{ptr, len}`，右侧重绑切片不改变写回位置。中间下标在这一步完成定位，如 `c[k].x` 中的 `c[k]` 和 `a[i][j]` 中的 `a[i]`。后续重分配导致的悬垂访问见 [`escape-ub-contract`](#escape-ub-contract)。
2. 完整求值右侧一次。若左侧是 `x.field`、`x[i]` 或 `*uptr` 等投影，右侧禁止移出其基址绑定。直接对绑定 `x` 进行普通赋值时允许 `x = transform(move(x));`。
3. 对顶层下标，数组与切片此时才执行[越界检查](05-expressions-and-flow.md#op-indexing-slicing)，自定义下标此时才按[普通赋值](#place-category)或[复合赋值](05-expressions-and-flow.md#op-compound-assign)的读写路径调用下标方法，每个选中的方法只调用一次。

例如，设 `a` 为可写数组，`i` 为运行期越界的 `usize` 下标，`f()` 正常返回可赋给元素的值。`a[i] = f();` 先调用 `f()`，再触发越界陷阱。对自定义下标，`c[row(), col()] = f();` 先定位 `c`，再依次调用 `row()`、`col()`、`f()` 和选中的下标方法。

经可变引用赋值写入所指对象，不重绑引用。

直接写入联合体顶层字段见 [`mem-union-pod`](#mem-union-pod)。在 `__construct__` 中写入当前对象的字段，先按 [`init-definite`](04-calls-and-lifecycle.md#init-definite) 检查写入是否合法。对允许的写入，以右侧求值结束后的目标状态为准，按下表选择首个适用的操作。若不能静态确定应初始化目标还是更新已有值，两条路径都须合法，执行时按实际状态选择。

表中的源类型和[地点](#place-category)在赋值要求的最外层[隐式转换](02-types-and-conversions.md#conv-implicit)之前判定。右侧表达式内部仍按各自的规则下推期望类型。

| 条件 | 写入方式 |
| --- | --- |
| 首次初始化或按上述条件重建已移出的绑定 | 按[拷贝构造](#mem-struct-copy)、[移动或就地构造](#mem-raii-move)初始化目标，完成后将绑定标记为已初始化且未移出。重建绑定时按 [`mem-new-delete`](#mem-new-delete) 的时点和条件检查能否覆盖槽内手动构造的对象，不对该对象执行拷贝赋值或自动析构。例如 `x = move(x);` 在右侧移出后重建 `x`，不析构原槽 |
| 已初始化的用户 `struct` 或 `class`，源为同型左值或派生类对象 | 按 [`mem-copy-assign`](#mem-copy-assign) 原地赋值 |
| 目标本身是引用绑定或指针解引用得到的非 `#[final] class` 对象，源为同型右值 | 按 [`mem-copy-assign`](#mem-copy-assign) 原地赋值，避免替换可能的基类子对象 |
| 其余已初始化的槽，包括用同型拥有右值更新完整对象 | 整体替换旧值。先完成新值的拷贝或[移动](#mem-raii-move)，再对[非平凡可析构](04-calls-and-lifecycle.md#drop-trivial)的旧值执行[析构链](04-calls-and-lifecycle.md#drop-raii-aggregate)，最后将新值写入原槽。自赋值也须先取得新值 |

例如，设 `Derived` 继承 `Base`，`Base` 可拷贝构造、赋值和整体替换。`b` 和 `other` 是已初始化的 `Base` 局部变量，`d` 是 `Derived` 局部变量。`b = d;` 从基类子对象原地赋值。`b = cast[Base](d);` 先显式构造 `Base` 右值，再整体替换 `b`。`b = move(other);` 也整体替换 `b`，并移出 `other`。

[基础模块中的内置类型](02-types-and-conversions.md#type-builtin-representation)不按用户 `struct` 处理。例如 [`string`](02-types-and-conversions.md#type-string) 的赋值按其存储来源取得新值。

- 直接或递归含引用成员或非引用 `const` 实例字段的类型禁止整体替换。此限制也适用于数组元素、元组分量及 `mut_slice` 元素的整体替换，不限制重绑视图本身、修改可变字段或调用 `&self` 方法。`IsNonMovable` 的写入限制见 [`mem-raii-move`](#mem-raii-move)。
- 向局部拥有绑定的字段、数组元素、元组分量等投影赋值时，必须能在定位目标时静态证明该绑定已完整初始化且未移出，否则报编译错误。即使一次解构写入全部字段，也不能分片初始化或重建对象。

```ink
struct Point {
    var x: i32;
    var y: i32;
}

func initLocals() -> void {
    var p: Point;
    const n: i32;
    // const r: &Point = p;             // 编译错误，不能借用未初始化的 p
    // _ = new[&p] Point(x = 0, y = 0); // 编译错误，不能对未初始化的 p 取址
    // p.x = 0;                         // 编译错误，p 尚未初始化
    // (p.x, p.y) = (0, 0);             // 编译错误，解构不能逐字段初始化 p
    (p, n) = (Point(x = 0, y = 0), 1);  // 分别初始化 p 和 n
    var q = move(p);
    // p.x = n;                         // 编译错误，p 已移出
    p = move(q);                        // 整体重建 p
    p.x = n;                            // 可修改已初始化对象的可写字段
}
```

**赋值与对象寿命**

[拷贝赋值](#mem-copy-assign)和整体替换都不结束目标本身的寿命，指向目标本身的已有引用和指针仍然有效。整体替换期间使用旧接口视图还须遵守 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)。

赋值可能销毁子对象或释放资源。对已销毁子对象的借用及移出后重建的借用规则见 [`escape-lifetime`](#escape-lifetime)。

```ink
func update() -> i32 {
    var x: i32 = 0;
    const r: &i32 = x;
    r = 1;
    return r;                           // 返回 1
}

func rebuild(x: i32) -> i32 {
    const p = &x;
    x = move(x);
    const old = *p;                     // 同一条赋值内已完成重建
    _ = move(x);
    // _ = *p;                          // 槽已搬空，运行期属 UB，编译期求值时报错
    x = old + 1;
    return *p;                          // rebuild(7) 返回 8
}
```

### mem-union-pod

**无标签 `union` 的字段与活跃成员寿命** `[DONE]`

带体 `union` 必须至少有一个实例字段。所有实例字段共享存储，运行期偏移均为 `0`，不附加判别位。实例字段必须为 `var`，类型为可按值存储的具体类型，不能是 `void`、裸接口、引用或[不透明类型](09-layout-and-ffi.md#ffi-link-symbol)。允许有析构责任的类型、不可移动类型和 `type` 等纯编译期类型。所有实例字段都参与 [`IsNonMovable`](#mem-raii-move)、[`HasInteriorMut`](#place-const-value) 和 [`IsComptimeOnly`](08-comptime-and-metaprog.md#ct-only-types) 的判定。

**活跃字段**。同一时刻至多有一个字段的对象存活，称为活跃字段。编译期求值器逐个联合体记录该状态。对运行期代码，编译器无须静态证明哪个字段活跃，也不插入活跃状态检查。使用者须自行跟踪，例如在外层结构体中另存一个标记。整值拷贝时由使用者维护该标记，函数传参和跨 [FFI](09-layout-and-ffi.md#layout-ffi-validity) 时由调用双方约定如何确定活跃字段。下列规则同时适用于运行期和编译期。

1. [字段构造 `U(f = expr)` 或默认构造 `U()`](04-calls-and-lifecycle.md#init-syntax-scope) 在最终槽位初始化指定字段或默认字段。各类字段初始化均以字段类型为期望类型，按[拷贝构造](#mem-struct-copy)、[移动或就地构造](#mem-raii-move)取得新值。字段对象[就绪](04-calls-and-lifecycle.md#init-complete)后才激活该字段。
2. 对已初始化的可写联合体直接写 `u.f = expr;` 也是字段初始化。按[赋值求值顺序](#mem-raii-assign)定位目标、求值右侧。即使原先活跃的就是 `f`，也不读取旧值或调用旧值的 `__assign__`。经指针或已绑定的引用更新存活对象、更新其子成员仍按普通赋值处理。
3. [原地构造](#mem-new-delete)可直接以 `new[&u.f] T(args...)` 或 `new[std.builtin.addrOf(u.f)] T(args...)` 定位类型为 `T` 的字段槽。即使 `f` 尚未活跃，这两种直接写法也只定位存储，不借用其中的对象。仍须满足可写性、类型和[对齐](09-layout-and-ffi.md#layout-packed)要求。若 `&` 会构造引用类型值，使用 [`addrOf`](02-types-and-conversions.md#type-builtin-compound)。
4. 直接写字段和在字段槽原地构造均按 [`new[ptr]` 的覆盖条件与检查时点](#mem-new-delete)检查原活跃对象。开始写入时结束被覆盖对象的寿命。不得覆盖的对象须先[显式析构](04-calls-and-lifecycle.md#drop-raii-aggregate)或合法地[移出](#mem-new-delete)。
5. 活跃字段经显式析构或 `ptrTake` 后，联合体仍已初始化，暂时没有活跃字段。可重新初始化任一字段，无须恢复原字段。旧的字段借用按 [`escape-lifetime`](#escape-lifetime) 失效。

**访问边界**。除上述字段初始化与直接构造目标外，读取、取址、借用、按已有对象修改或销毁字段均要求该字段活跃。先把地址存入变量再传给 `new` 同样须满足取址要求。只有[允许按位拷贝的联合体](#mem-union-plain)在运行期另有重叠访问规则。编译期不支持经联合体重解释位模式，可用 [`bitCast`](02-types-and-conversions.md#conv-bitcast) 或 [`toBits` / `fromBits`](02-types-and-conversions.md#type-builtin-scalar)。跨期物化见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。

**整值操作与清理**。

- `U(u)`、`new U(u)`、`new[p] U(u)` 和隐式拷贝均要求 `U` 为[允许按位拷贝的联合体](#mem-union-plain)。其他联合体即使当前字段可拷贝，也不能整值拷贝或从同型左值整体赋值。可由外层类型根据当前字段实现[拷贝协议](#mem-copy-protocol)。
- 联合体的[破坏性移动和交换](#mem-raii-move)同时转移活跃状态及相应对象的所有权，不调用字段的拷贝或析构方法。对联合体本身执行 `ptrTake` 会搬空整个槽位。
- 联合体不自动析构字段。结束联合体寿命或整体替换旧值前，持有者须显式销毁或合法移出仍然活跃的[非平凡可析构](04-calls-and-lifecycle.md#drop-trivial)字段。外层类型可在 `__deinit__` 中按自行保存的状态执行清理。

违反以上动态前提的后果见 [`escape-ub-contract`](#escape-ub-contract) 与 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。

```ink
template[T: type]
union Slot {
    public var empty: u8 = 0;
    public var value: T;
}

comptime {
    var slot = Slot[type]();
    // const p = std.builtin.addrOf(slot.value);  // 错误，value 尚未活跃
    _ = new[std.builtin.addrOf(slot.value)] type(i32);
    const t = slot.value;                        // i32
    slot.value.__deinit__();
    slot.empty = 0;
}

func useSlot(text: &const string) -> void {
    var slot = Slot[string](value = text);
    // const copy = slot;                        // 错误，不支持整值拷贝
    slot.value.__deinit__();
    slot.empty = 0;
}
```

#### mem-union-plain

**可按位拷贝的联合体与运行期重叠访问**

仅当联合体的所有实例字段递归满足以下白名单时，才允许整值拷贝与运行期重叠访问。字段不得持有堆所有权或属于 [`IsComptimeOnly`](08-comptime-and-metaprog.md#ct-only-types)。

1. 内置整型（`i8`–`i64`、`u8`–`u64`、`isize`、`usize`）、`f32`、`f64`、`bool`、`char`。
2. 单槽原生数据指针（`*T`、`*const T`）和非 Ink ABI 单槽裸函数指针。空值表示见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)。
3. 定长数组 `array[T, N]`，元素类型 `T` 须递归满足本白名单。
4. 带体 `struct` 或 `union`，排除 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi) 所列的运行期反射句柄及 [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol) 所述的不透明类型。所有实例字段须递归满足本白名单。`struct` 不得标注 [`#[noncopyable]`](#mem-copy-protocol)。类型须满足 `IsNonMovable == false` 和 [`HasInteriorMut == false`](#place-const-value)，不得有 `const` 实例字段或用户定义的 `__deinit__`、`__copy__`。

满足白名单的联合体属于 [`unmanaged`](#mem-unmanaged-def)。但 `enum`、`tuple[i32]`、[双槽接口指针](09-layout-and-ffi.md#layout-pointer-abi) 和 `func_ptr() -> void` 即使属于 `unmanaged`，也不在字段白名单内。[C 布局联合体](09-layout-and-ffi.md#layout-repr-c)中的枚举字段可用对应的底层整型声明。

- **运行期写入**
  - **字段构造 `U(f = expr)` 与默认构造 `U()`**。先将整个存储槽清零，包括尾部与内部填充字节，再于偏移 `0` 写入指定字段或默认字段的值表示。
  - **整值拷贝**。按位复制源值的全部字节，包括尾部与填充字节。不重新清零或按字段重建。
  - **已有实例中的字段写入**。按 [`mem-union-pod`](#mem-union-pod) 写入字段 `f` 时，只改写 `[0, size(TypeOf(f)))` 内的字节，保留范围外的尾部字节。若写入范围包含 `struct` 的对齐填充或[空对象的填充](09-layout-and-ffi.md#layout-struct-default)，相应填充字节取未指明但已冻结的合法字节值，不产生毒化或 UB。
- **运行期跨字段重叠读取**
  - 字段 `a` 活跃时，可直接读取或只读借用另一重叠字段 `b`，不改变活跃字段。对 `b` 的只读借用随 `a` 的[对象寿命](#escape-lifetime)结束而失效。该例外不允许对 `b` 建立可写借用或把 `b` 当作存活对象写入。字段初始化和原地构造仍按 [`mem-union-pod`](#mem-union-pod) 处理。
  - 读取 `b` 时，按 `TypeOf(b)` 的内存表示重解释偏移 `[0, size(TypeOf(b)))` 处的字节。后端不得假设同一 `union` 的不同字段互不别名。借用须遵守 [`layout-packed`](09-layout-and-ffi.md#layout-packed)，读取时的有效位型及违约后果见 [`layout-ffi-validity`](09-layout-and-ffi.md#layout-ffi-validity)。
  - 对参与重叠读写的两个字段，沿实例字段和数组元素递归检查布局，不沿指针递归。若涉及的 `struct` 和 `union` 均标有 [`#[repr("C")]`](09-layout-and-ffi.md#layout-repr-c) 或 [`#[packed]`](09-layout-and-ffi.md#layout-packed)，字节排布由这些布局规则、目标平台字节序与 ABI 确定。否则还取决于相应类型的[默认布局](09-layout-and-ffi.md#layout-struct-default)。两种情况下，填充字节的取值均遵守上述写入规则。
- **编译期整值拷贝**。目标继承源的活跃状态。若有活跃字段，只复制该字段的值，嵌套联合体递归遵循此规则。此后切换任一方的活跃字段不影响另一方。

```ink
#[repr("C")]
union FloatBits {
    public var f: f32;
    public var bits: u32;
}

func switchField() -> u32 {
    var u = FloatBits(f = cast[f32](1.0));
    const view: &const u32 = u.bits; // 运行期只读借用，f 仍活跃。编译期求值到此处报错
    // const bad: &u32 = u.bits;     // 运行期 UB，bits 尚未活跃
    u.bits = view + 1;               // 先读 view，再切换到 bits
    // return view;                  // 运行期 UB，原借用已失效
    return u.bits;                   // 0x3F800001
}

func runtimePunDemo() -> u32 {
    const u = FloatBits(f = cast[f32](1.0));            // 构造时未覆盖字节清零，写入 f
    return u.bits;                                      // OK（运行期）：确定性读取 IEEE 754 位模式 0x3F800000
}

#[repr("C")]
union Word {
    var wide: u32;
    var low: u8;
}

func copyWord() -> Word {
    var a = Word(wide = 0xFFFFFFFF);
    a.low = 0;
    return Word(a);
}

func readWord() -> u32 {
    return copyWord().wide;   // 运行期保留其余三个字节，小端目标上得到 0xFFFFFF00
}

comptime {
    const b = copyWord();
    _ = b.low;                // 0，继承了 a 的活跃字段
    // _ = b.wide;            // 编译错误，wide 在编译期求值时不活跃
}
```

---

## 2. `unmanaged` 与对象持有契约

### mem-unmanaged-def

**`unmanaged` 类型与编译期谓词 `isUnmanaged(T)`** `[DONE]`

`unmanaged` 限于可平凡按位拷贝、[平凡可析构](04-calls-and-lifecycle.md#drop-trivial)且不含 [`class` 对象内嵌的 `vptr`](09-layout-and-ffi.md#layout-pointer-abi) 的运行期值类型，要求 [`IsNonMovable == false`](#mem-raii-move) 和 [`HasInteriorMut == false`](#place-const-value)。`unmanaged` 与 [FFI 安全性](09-layout-and-ffi.md#layout-repr-c)独立判定。例如 `RuntimeTypeInfo` 与 `*Interface` 满足 `unmanaged`，但均非 FFI 安全。

- 全部运行期标量：`i8`–`i64`、`u8`–`u64`、`isize`、`usize`、`f32`、`f64`、`bool`、`char`；
- 运行期标量 `enum`（含 [`TypeKind`](10-reflection.md#reflect-type-kind)）、[允许按位拷贝的联合体](#mem-union-plain)、[五种运行期反射句柄](02-types-and-conversions.md#type-builtin-runtime)、[单槽裸函数指针](09-layout-and-ffi.md#layout-pointer-abi)。
- 全部非 `IsComptimeOnly` 目标的原生指针（`*T`、`*const T`，含接口指针）。
- 非不透明 `struct`、`array`、`tuple` 的全部实例字段或元素须为 `unmanaged`。类型本身不得标注 [`#[noncopyable]`](#mem-copy-protocol)，且不得自定义 [`__copy__`](#mem-copy-protocol)。空 `struct` 仍须满足类型自身的条件。`tuple[]` 满足 `unmanaged`，`array[T, 0]` 仍按 `T` 判定。

`std.builtin.isUnmanaged(T) -> bool` 是编译期特殊原语。它展开透明别名，对任意 `type` 返回布尔值，可用于 `where`、`comptime if`、`comptime const` 或运行期表达式。

- 上述清单之外的类型返回 `false`，包括 `void`、裸接口、不透明类型、切片、引用、`class`、`string`、Ink ABI 双槽 `func`、匿名闭包及任何 `IsComptimeOnly` 类型。
- 例如，`*TypeInfo` 返回 `false`，而 `*Opaque`、`*Mutex`、`*UnsafeCell[T]`、`*string` 和 `*Class` 均返回 `true`。
- 给定 `interface I {}` 和 `struct H { var p: *I; }`，`isUnmanaged(H)` 为 `true`。字段 `p` 中的 [`vtable_ptr`](06-oop-and-interfaces.md#iface-polymorphism) 属于接口视图。

### mem-quadrant

**对象持有形态总览（非规范性速查）** `[DONE]`

| 持有形态 | 责任契约与规范主出处 |
| :--- | :--- |
| **内联按值持有**（[`struct`](#mem-struct-value)、[`class`](#mem-class-raii)、[`array` 和 `tuple`](02-types-and-conversions.md#type-builtin-compound)） | 存储归宿主，字段与元素的清理次序见 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate) |
| **独占堆 RAII 句柄**（[动态 `string`](02-types-and-conversions.md#type-string)、[带捕获 `func`](04-calls-and-lifecycle.md#closure-fn-value)、[`UniquePtr`](#mem-new-delete)） | [所有权转移](#mem-raii-move)与[离开作用域时的清理](04-calls-and-lifecycle.md#drop-order) |
| **手动堆管理与原生指针**（`new`/`delete`、`allocArray`/`freeArray`、`*T`/`*Interface`） | 不自动释放，由调用方配对管理（[`mem-new-delete`](#mem-new-delete)） |
| **非拥有借用**（`&T`/`&const T`、`slice`/`mut_slice`、引用捕获闭包） | 有效期和延长条件见 [`escape-lifetime`](#escape-lifetime)，悬垂访问见 [`escape-ub-contract`](#escape-ub-contract) |

---

## 3. 可变性（`var` / `const`）与地点分类

### place-category

**表达式地点分类（Place Classification）** `[DONE]`

每个值表达式在静态语义上归属以下三类之一：

| 来源 | 地点分类 |
| --- | --- |
| 普通非引用局部、全局、静态变量 | `var` 为 `MutablePlace`，`const` 为 `ConstPlace` |
| 非引用 `comptime var` | 按 [`ct-var-scope`](08-comptime-and-metaprog.md#ct-var-scope) 判定。允许修改原槽时为 `MutablePlace`，受限只读访问和运行期快照为 `ConstPlace` |
| 非引用 `comptime const`，含[模板值参数](07-generics.md#gen-packs-and-value-params)和 [`comptime for`](08-comptime-and-metaprog.md#ct-for) 中的此类绑定 | 物化前后均为 `ConstPlace` |
| 按值形参、按值 `self` | `MutablePlace` |
| 闭包按值或移动捕获 | `ConstPlace` |
| 引用、指针解引用、切片元素 | `&T`、`*T` 解引用及 `mut_slice` 元素为 `MutablePlace`，只读形式为 `ConstPlace` |
| 非引用字段、数组或元组元素 | 继承宿主地点，左值中的 `const` 字段只读。`#[mutable]` 例外见 [`place-const-value`](#place-const-value) |
| 字面量、构造、内建算术和位运算、`new`、`delete`、`move`、按值返回的调用或下标 | `Rvalue` |

运算符表达式按 [`op-protocol-table`](05-expressions-and-flow.md#op-protocol-table) 脱糖为方法调用时，地点分类与显式调用该方法相同。例如，若 `__add__` 返回 [`&T`](04-calls-and-lifecycle.md#call-param-ref)，则 `a + b` 是 `MutablePlace`，返回 `&const T` 时则是 `ConstPlace`。引用规则覆盖接口引用、字段、引用捕获、循环别名、调用或下标和 `__deref__` 的引用返回。即使宿主为右值，引用成员也由自身类型决定地点。临时值部分移出见 [`mem-raii-move`](#mem-raii-move)。

括号保持地点，`ComptimeIfExpr` 继承命中分支。转发形参和 `forward(x)` 见 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward)。未对齐状态及其操作限制见 [`layout-packed`](09-layout-and-ffi.md#layout-packed)。

**丢弃结果与匿名绑定**

- `SimpleStmt` 中的独立表达式 `expr;` 和 `_ = expr;` 都允许非 `void` 结果。表达式照常定型并求值一次。结果为左值时仍须满足读取该地点的条件，丢弃本身不拷贝或移出其值。表达式自身的拷贝、移动和临时对象清理不受影响，见 [`escape-lifetime`](#escape-lifetime) 和 [`drop-order`](04-calls-and-lifecycle.md#drop-order)。
- 表达式中的 `_` 只可用作普通赋值或元组解构赋值左侧的忽略位，禁止复合赋值、取址和引用绑定。解构赋值不为忽略位额外取值。
- `VarDecl` 中的非 `void` 匿名值绑定（含解构中的匿名值分量）按同类型具名绑定的[初始化规则](#mem-raii-assign)取得值，清理时机见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)。解构声明中的引用分量见 [`basic-scope-shadow`](01-basic-concepts.md#basic-scope-shadow)。上述各形式的 `void` 限制见 [`type-void`](02-types-and-conversions.md#type-void)。

例如，若 `f` 是[双槽函数值](04-calls-and-lifecycle.md#closure-fn-value)按值形参，`f;` 和 `_ = f;` 后仍可调用 `f`。`var _ = f;` 和 `const _ = f;` 均因需要隐式拷贝而报编译错误。`var _ = move(f);` 则移出 `f`，在声明末尾析构该值。

**下标与解构写回**

- 对自定义下标进行普通赋值 `c[args...] = v` 时，优先调用可变容器上可行的 [`__setitem__`](05-expressions-and-flow.md#op-index-protocol)，不调用 `__getitem__`。若无匹配写入方法，`__getitem__` 必须返回 `&V`，经该引用赋值。求值顺序见 [`mem-raii-assign`](#mem-raii-assign)，复合赋值的读写路径见 [`op-compound-assign`](05-expressions-and-flow.md#op-compound-assign)。
- 元组解构赋值写入已有目标，不引入新绑定。只接受 `=`，左右须具有相同的嵌套元组结构，支持 `() = unit();`、`(a,) = single();`、`(a, b) = rhs;` 和 `(_, (b, c)) = rhs;`，禁止剩余项 `...`。
  1. 每个非 `_` 叶子须可赋值，包括自定义下标和延迟初始化的局部 `const`。逐项下推期望类型并允许 [`conv-implicit`](02-types-and-conversions.md#conv-implicit)。忽略位及同键多值重载的写回项先正向定型再决议。
  2. 先完整求值右侧一次，禁止移出左值投影依赖的基址。右侧元组的引用分量保留绑定，不预先读取所指对象的值。
  3. 从左到右依次处理非忽略叶子。先定位目标，再以对应分量为源按 [`mem-raii-assign`](#mem-raii-assign) 写入。若分量为引用，此时才按需读取所指对象的当前值。忽略项的临时值按 [`drop-order`](04-calls-and-lifecycle.md#drop-order) 在语句末清理。`(a, b) = (move(b), move(a));` 合法。

例如，以下两种赋值都从 `var a: i32 = 1, b: i32 = 2;` 开始。

- `const pair: tuple[&i32, &i32] = (b, a);` 后执行 `(a, b) = pair;`，先把 `b` 的值写入 `a`，第二项读到更新后的 `a`，赋值后 `(a, b)` 为 `(2, 2)`。
- `(a, b) = (b, a);` 在写入前已取得[元组字面量](01-basic-concepts.md#basic-exec-order)的两个值，赋值后 `(a, b)` 为 `(2, 1)`。

### place-const-value

**拥有型对象的 `const` 深度不可变语义** `[DONE]`

`const` 对所有拥有存储的对象采用**深度不可变语义**，包括标量、`struct`、`class`、`enum`、`union`、`array`、`tuple` 与 `string`。引用、视图和指针字段遵循[浅绑定规则](#place-const-ref-view)，`#[mutable]` 字段适用下述例外。

- 禁止对绑定本身重新赋值或通过 `move` 以外的方式修改槽位；
- 禁止修改其任意非 `#[mutable]` 内联嵌套字段或数组 / 元组元素；
- 禁止绑定到可写 `&T` 引用（[`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)）或调用 `&self` 方法；
- 禁止隐式转为 `mut_slice[T]`（[`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr)）或取可变 `*T`（[`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)）。
- 若写入目标已初始化且静态分类为 [`ConstPlace`](#place-category)，赋值报编译错误。经可写别名写入时仍须遵守实际目标的只读限制，违约后果见 [`escape-ub-contract`](#escape-ub-contract)。
- **`#[mutable]` 内部可变性字段与 `HasInteriorMut` 传染契约**：
  - 允许标注的字段见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)。即使宿主是 `ConstPlace`（如 `&const self` 或 `const` 绑定），访问该字段仍得到 `MutablePlace`，可赋值、调用 `&self` 方法、绑定 `&FieldTy` 或取可变指针 `*FieldTy`。这些操作仍须满足 [`layout-packed`](09-layout-and-ffi.md#layout-packed) 的对齐要求。
  - `#[mutable]` 可与 `#[repr("C")]` 共用，不改变类型大小、对齐或字段偏移。
  - **`HasInteriorMut` 传染与静态存储边界**：任何包含 `#[mutable]` 实例字段的 `struct` / `class`，以及递归包含此类实例字段、基类、数组元素（含 `array[T, 0]`）、元组分量、联合体字段（含非活跃字段）或闭包按值捕获成员的复合类型，自动标记 **`HasInteriorMut = true`**（同时满足 `isUnmanaged == false`）：
    1. **禁止放入只读静态存储**：运行期 `const` 全局变量 / `static const` 字段若 `HasInteriorMut == true`，强制落入可写静态存储（具体段与优化屏障见 [`arch-sema-hir-hooks`](architecture.md#arch-sema-hir-hooks)），运行期经 `&const self` 修改后的值立即可见、无 UB；
    2. **纯库组合与免重复标注**：标准库基于 `#[mutable]` 构造 `UnsafeCell[T]`、`Cell[T]`、`Mutex`、`Atomic[T]`，持有这些字段的外层类型无需重复标注即可自动继承 `HasInteriorMut = true`；
  - **`comptime` 纯净边界**：
    - 类型满足 `HasInteriorMut == true` 时，禁止物化该类型的 `comptime const` 或 [`comptime var` 的运行期快照](08-comptime-and-metaprog.md#ct-var-scope)。在需要物化的使用点报编译错误，仅在编译期使用该绑定不受此限。
    - 运行期表达式中内联 `comptime(expr)` 求得此类值时，若满足其余[物化条件](08-comptime-and-metaprog.md#ct-materialize)，每次执行都将独立副本物化到调用点的可写临时槽或目标槽。运行期属性 Tag 另受 [`attr-runtime-tag`](08-comptime-and-metaprog.md#attr-runtime-tag) 限制。
    - 在 `comptime` 求值上下文中，**禁止**经由 `ConstPlace`（`const` 绑定或 `&const` 引用）对 `#[mutable]` 字段执行赋值、绑定可变 `&T`、调用 `&self` 方法或取可变指针 `&self.mutField`（防止经 `UnsafeCell.get(&const self) -> *T` 绕过只读边界，违者报编译错误）。

```ink
template[T: type]
public struct UnsafeCell {
    #[mutable]
    private var value: T;

    public func __construct__(&self, value: T) -> void {
        self.value = move(value);
    }

    public func get(&const self) -> *T {
        return &self.value;                           // OK: #[mutable] 在 &const self 中产出 MutablePlace
    }
}

func freshCell() -> i32 {
    comptime var cell = UnsafeCell[i32](0);
    // _ = cell.get(); // 编译错误，运行期接收者需要物化 cell 的快照
    var local = comptime(UnsafeCell[i32](cell.value));
    *local.get() += 1;
    return *local.get(); // 每次调用都返回 1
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

### place-const-ref-view

**引用、非拥有视图与原生指针的浅绑定语义** `[DONE]`

- `var` / `const` 限定句柄槽。可写指针变量可重新绑定，引用槽的声明与绑定限制见 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)。经引用、指针或切片访问时，按句柄类型判定[地点分类](#place-category)。例如，只读宿主的 `&T` 字段仍可用于修改它所指的独立可变对象。
- 局部 `VarBinding` 的类型经别名展开和模板实参代入后为 `&T` 或 `&const T` 时，必须在声明处用 `= Expr` 绑定目标。`const r: &i32;` 和 `const r: &const i32;` 即使未被使用也报编译错误。引用字段的初始化见 [`init-definite`](04-calls-and-lifecycle.md#init-definite)。
- 省略类型标注的局部绑定与无期望类型的元组字面量把引用衰减为目标值，如 `var v = getRef();` 取得 `T`。保留引用须显式写 `const r: &T = x;` 或 `const t: tuple[&T, i32] = (x, 1);`。解构已有元组时按 [`basic-scope-shadow`](01-basic-concepts.md#basic-scope-shadow) 保留引用分量。

---

## 4. 对象寿命与未定义行为

### escape-lifetime

**对象寿命与临时值延长** `[DONE]`

对象寿命结束时，对它的借用失效。

- **临时右值与局部只读引用**。临时右值默认在所在完整语句结束时析构。纯临时右值直接初始化局部只读引用 `const r: &const T = tempExpr;` 时，临时对象延长至 `r` 所属词法块结束，以 `r` 的声明位置参与块退出清理。两种情形的清理顺序见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)。
  - 括号、非引用字段或元素投影（如 `makeStruct().field`、`[1, 2, 3][0]`）、`ComptimeIfExpr` 命中分支和 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 产生的转换临时均适用。运行期 `IfExpr` 仅延长自身按值结果，不延长分支内部子表达式的临时对象。
  - 该规则不延长一般函数调用的实参寿命（如 `id(makeVal())` 中的 `makeVal()`），也不适用于字段初始化、元组解构或 `return`。分支头和经典循环头的初始化见 [`flow-if-init`](05-expressions-and-flow.md#flow-if-init)，迭代源和 `switch` 判别表达式分别见 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in) 与 [`flow-switch`](05-expressions-and-flow.md#flow-switch)。
- **临时数组与切片**。取得切片不延长底层数组的寿命。局部只读引用直接绑定切片时，只有被绑定的临时值延寿。切片物化见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。
  - 若具名局部 `VarBinding` 的初值是可静态确定非空的切片，且它直接借用的临时数组在声明结束时销毁，报编译错误。分支头和经典循环头以该绑定的初始化项结束时为准。按值和按 `&const` 绑定均适用。检查时忽略括号，取 `ComptimeIfExpr` 的命中分支，不沿其他绑定或返回切片的函数调用追溯来源。借用失效后的访问见 [`escape-ub-contract`](#escape-ub-contract)。
  - [数组转切片](02-types-and-conversions.md#conv-implicit-view-ptr)按数组长度判定，包括用 [`cast`](02-types-and-conversions.md#conv-cast) 显式执行该转换的情形。[范围下标](05-expressions-and-flow.md#op-indexing-slicing)仅在定型时已知范围且结果在界、长度大于零时触发此诊断，不依赖运行期常量折叠。
  - 例如 `const s: slice[i32] = [1, 2];`、`const r: &const slice[i32] = [1, 2];` 和 `const t = [1, 2][..];` 均报编译错误。`if (const s: slice[i32] = [1], n = s[0]; n > 0) {}` 在第一项就报编译错误。可先声明 `const a: array[i32, 2] = [1, 2];`，再写 `const s: slice[i32] = a;`。直接绑定 `const r: &const array[i32, 2] = [1, 2];` 仍按上条延长数组寿命。
- **块内局部对象、缓冲区槽内对象与按值形参（含按值 `self`）**。在这些槽中直接构造或拷贝构造 `struct`、`class` 时，对象寿命从 [`init-complete`](04-calls-and-lifecycle.md#init-complete) 规定的完整对象就绪时刻开始。
  - 其余情形下，按值形参的初始值从进入函数或 `lambda` 体时开始其寿命，其他对象从初始化完成时开始。
  - 按值形参的存储保留到本次调用返回。局部对象与按值形参正常退出时的清理顺序见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)，自动清理前的槽位恢复见 [`drop-rebuild`](04-calls-and-lifecycle.md#drop-rebuild)。
- **全局变量与已物化 `comptime const` 常量**：静态寿命，程序运行期全程有效（全局 RAII 退出清理见 [`basic-program-entry`](01-basic-concepts.md#basic-program-entry)）。
- **堆存储**。分配和释放决定存储的有效期。

**同槽重建与已有借用**

[移出](#mem-raii-move)、[`ptrTake`](#mem-new-delete) 或[显式析构](04-calls-and-lifecycle.md#drop-raii-aggregate)结束原对象的寿命。若原存储持续有效且各级宿主的寿命均未结束，可用原对象寿命结束前指向它的有效可变指针在 [`new[ptr]`](#mem-new-delete) 中定位待恢复的槽位，包括子对象槽。[联合体的非活跃字段](#mem-union-pod)另按其直接构造目标规则定位。定位槽位不访问原对象。

只有原存储持续有效、同一完整对象槽按原具体类型重建且新对象已就绪，原先直接指向该槽的引用和指针才可再次访问槽内对象。搬空后到重新就绪前的访问后果见 [`escape-ub-contract`](#escape-ub-contract)、[`init-complete`](04-calls-and-lifecycle.md#init-complete) 和 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。已移出绑定本身的静态检查见 [`mem-raii-move`](#mem-raii-move)，绑定重建与手动清理见 [`mem-raii-assign`](#mem-raii-assign)。

重建不恢复对已销毁子对象（包括[联合体字段](#mem-union-pod)）的借用，也不恢复因[接口视图失效](06-oop-and-interfaces.md#iface-polymorphism)、容器重分配或存储释放而失效的借用。新对象的地址与旧地址相同也不例外。

### escape-ub-contract

**内存安全责任与未定义行为（UB）契约** `[DONE]`

**Ink 不保证内存安全**。开发者可直接使用原生指针、读取无标签 `union`、调用 FFI 或手动管理堆内存，须自行保证对象有效期和内存安全。

- 普通赋值对借用的影响见 [`mem-raii-assign`](#mem-raii-assign)。经别名访问未就绪对象的后果见 [`init-complete`](04-calls-and-lifecycle.md#init-complete)，旧接口视图的有效性及失效后的访问后果见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)。
- **典型内存未定义行为（UB）清单**：
  1. **悬垂或已搬空槽位访问**。经指针、引用、切片或引用捕获闭包在[借用有效期](#escape-lifetime)外访问对象，读取或按已有对象更新未初始化槽，违反[联合体活跃字段的访问与清理要求](#mem-union-pod)，或违反[自动清理前的恢复要求](04-calls-and-lifecycle.md#drop-rebuild)。
  2. **非法取值、原地构造、析构或释放**。对未初始化槽位执行 `ptrTake` 或[析构](04-calls-and-lifecycle.md#drop-raii-aggregate)（含重复析构），对非配对来源地址执行 `delete`，或重复释放。违反 [`mem-new-delete`](#mem-new-delete) 的覆盖条件（含[重建绑定](#mem-raii-assign)时的覆盖）或 `new[ptr]`、`freeBuffer`、`freeArray` 的其他执行要求也属 UB。
  3. **非法指针与越界访存**。解引用空指针（含成员访问的隐式解引用）、伪造或未对齐的指针，调用值为 `nullptr` 的单槽函数指针或执行越界指针算术。
  4. **写入只读存储**。经可写别名写入只读静态存储或 [`const` 对象的只读部分](#place-const-value)，在运行期属 UB，在编译期求值时报编译错误。判定以写入时的实际目标为准，也适用于经 [`constCast`](02-types-and-conversions.md#conv-constcast) 去只读的指针。例如，`#[nonmovable]` 结构体在 `__init__` 中保存指向自身未标注 `#[mutable]` 的 `var` 字段的可写指针。[构造结果交付](04-calls-and-lifecycle.md#init-syntax-scope)给 `const` 绑定后，经该指针修改此字段就违反本条。
  5. **读出非法位型**。适用边界和判定条件见 [`layout-ffi-validity`](09-layout-and-ffi.md#layout-ffi-validity)。

以下错误有确定性运行期陷阱，底层映射见 [`arch-sema-target`](architecture.md#arch-sema-target)。

- 整数除零见 [`arith-int-div-rem`](02-types-and-conversions.md#arith-int-div-rem)。
- 数组或切片越界见 [`op-indexing-slicing`](05-expressions-and-flow.md#op-indexing-slicing)。
- `fromRawParts(nullptr, len)` 且 `len > 0` 见 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)。
- `checkCast` 失败见 [`conv-checkcast`](02-types-and-conversions.md#conv-checkcast)。

```ink
struct NativeBuf {
    var data: array[u8, 16];
}

class Holder {
    public var header: array[u8, 64] = [0; 64];
    public var raw: *NativeBuf;

    public func __construct__(&self, raw: *NativeBuf) -> void {
        self.raw = raw;
    }

    public func firstByte(&self) -> &u8 {
        return self.header[0];
    }
}

class Controller {
    public const holder: &Holder;                    // OK: 引用不可重绑，所指 Holder 可写

    public func __construct__(&self, h: &Holder) -> void {
        self.holder = h;
    }
}

func lifetimeAndUnmanagedDemo(h: &const Holder, paramSlice: slice[u8], dst: *u8) -> slice[u8] {
    const p2: *const u8 = paramSlice.asPtr();
    if (p2 == nullptr) { return []; }
    cMemcpy(dst, p2, paramSlice.len());

    const okTempRef: &const i32 = 42;                // OK: 直接初始化局部 &const 绑定，延长临时值至块结束
    _ = (&h, okTempRef);
    return paramSlice[1..];
}

comptime const UnmanagedChecks: tuple[bool, bool, bool, bool, bool, bool] = (
    isUnmanaged(i32),                                // true
    isUnmanaged(*Holder),                            // true（单槽原生指针本身为 unmanaged）
    isUnmanaged(&Holder),                            // false（引用类型非 unmanaged）
    isUnmanaged(string),                             // false（string 是内置拥有型字符串）
    isUnmanaged(Holder),                             // false（Holder 对象内嵌 vptr）
    std.builtin.isUnmanaged(type),                   // false
);

template[T: type]
where (isUnmanaged(T))
func inspectUnmanagedSlice(s: slice[T], sink: func(*const T, usize) -> void) -> void {
    sink(s.asPtr(), s.len());
}
```
