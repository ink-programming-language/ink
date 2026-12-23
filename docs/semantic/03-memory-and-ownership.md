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
    public func __copy__(&const self) -> Self {
        var result = Animal();
        result.hp = self.hp;
        return result;
    }
    public func __assign__(&self, other: &const Self) -> void { self.hp = other.hp; }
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

`new` 和 `delete` 处理单个对象。运行期堆分配使用进程堆，对齐要求见 [`layout-align`](09-layout-and-ffi.md#layout-align)。动态数组见 [`allocArray` 和 `freeArray`](../std/memory.md#动态堆数组)。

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
  - 运行期目的范围须全部处在同一仍有效的可写存储内。对象槽只按该槽的完整具体类型重建，子对象按自身槽判定，不能用改变指针类型把对象槽改作任意字节区。明确按原始字节提供的存储则可在容量、对齐、活跃对象和只读限制允许的范围内构造其他类型。清理所构造的对象后按原存储的分配契约回收。编译期另见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。
  - 局部绑定的取址前提与绑定移出后的清理责任见 [`mem-raii-assign`](#mem-raii-assign)，手动移出后的恢复见 [`drop-rebuild`](04-calls-and-lifecycle.md#drop-rebuild)。构造期间经已有指针访问目标对象的限制见 [`init-complete`](04-calls-and-lifecycle.md#init-complete)。联合体字段槽的定位与激活见 [`mem-union-pod`](#mem-union-pod)。
  - 例如在编译期，若 `p` 指向 `allocBuffer[Code[CodeKind.Expr]]` 返回的缓冲区中的一个未初始化槽，`new[p] Code[CodeKind.Expr](fragment)` 可拷贝同类型的 `fragment`，传入 `Code[CodeKind.Stmt]` 则报类型错误。
- **单对象堆销毁 `delete expr -> void`（地点分类为 `Rvalue`）**：
  - `expr` 静态类型必须为可变单对象堆指针 `*T`（含 `*Interface`）。禁止 `*const T`、`*Opaque`、函数指针、切片、引用和非指针类型。
  - 指针值为 `nullptr` 时不执行操作。非空时按动态类型析构对象并释放原分配。编译期归还 [编译期堆](08-comptime-and-metaprog.md#ct-materialize)。运行期归还进程堆。通过 `*Base` 或 `*Interface` 删除时，销毁最派生对象并按其实际大小和对齐释放。接口视图的有效表和失效条件见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)。运行期使用自定义分配器或手动回收多态对象时，须在 `(*p).__deinit__()` 前用 `ptrData(p)`、`runtimeSizeOf(p)` 和 `runtimeAlignOf(p)` 取得所需的数据地址、尺寸和对齐。
  - 非空 `delete` 要求指向由配对的单对象 `new` 取得、尚未释放的分配中的完整存活对象，通过上述视图删除也须满足此条件。曾在原槽重建时，完整对象的具体类型必须与原分配相符。原始存储中的对象不能因此取得 `delete` 资格。违反分配和覆盖前提的后果见 [`escape-ub-contract`](#escape-ub-contract)。
- **原始缓冲区**。以下原语均支持运行期和 `comptime`。
  - **`std.builtin.allocBuffer[T](cap: usize) -> mut_slice[T]` / `std.builtin.freeBuffer[T](buf: mut_slice[T]) -> void`**：
    - `allocBuffer` 分配 `cap` 个未初始化槽位。`T` 的约束同单对象 `new`，包括编译期求值中的 `IsComptimeOnly` 类型。
    - `cap == 0` 时返回 [规范空切片](09-layout-and-ffi.md#layout-pointer-abi)，不分配堆内存。对于有目标 ABI 布局的元素，若 `cap * size(T)` 超过目标 `isize.MAX`，则在运行期触发进程级致命 OOM 错误，在 `comptime` 报编译错误。纯编译期元素的容量与寻址见 [`ct-slot-addressing`](08-comptime-and-metaprog.md#ct-slot-addressing)。
    - `freeBuffer` 按 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order) 求值并绑定实参后，若 `len == 0` 则直接返回，不检查来源、完整性或槽位状态，也不释放任何分配。非空时，实参须为 `allocBuffer` 返回的完整缓冲区。
    - 调用 `freeBuffer` 归还缓冲区前，须析构或[移出](#mem-raii-move)其中所有[非平凡可析构](04-calls-and-lifecycle.md#drop-trivial)的对象。
- **进程级全局分配器 `#[globalAllocator]`**：
  - 全程序至多指定一个全局分配器。允许标注的变量见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)。首次装载时确定所用的分配器，未指定时使用默认分配器。分配器须在正常退出的全局清理期间一直可用，直至最后一次释放完成。[`basic-runtime-loading`](01-basic-concepts.md#basic-runtime-loading) 的追加批次沿用该分配器，试图替换时报加载错误。
  - 分配器须为 `struct`、`enum` 或 `union`，在主定义中提供公开、非泛型、非 `comptime` 的实例方法 `alloc(&const self, size: usize, align: usize) -> *u8` 与 `free(&const self, ptr: *u8, size: usize, align: usize) -> void`，不能有额外形参。分配器的 `free` 必须在完成释放后正常返回，不能标注 [`#[noreturn]`](05-expressions-and-flow.md#flow-noreturn)。
  - 内部状态可用 [`#[mutable]`](#place-const-value)。分配器必须满足 [`basic-global-init`](01-basic-concepts.md#basic-global-init) 的静态初始化条件并在加载时就绪，接管进程堆的全部分配。编译期堆见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。
  - **分配请求**。运行时保证 `size > 0`，`align` 为 2 的非负整数次幂（含 `1`）。分配失败时 `alloc` 返回 `nullptr`，运行时触发进程级致命 OOM 错误。
  - **成功分配**。`alloc` 返回的非空地址须满足 `align` 对齐，从该地址起至少有 `size` 字节连续、可读写的原始存储，与其他存活分配的范围不重叠。在配对的 `free` 调用前，分配器须保持该范围的地址和有效性，不得提前回收或复用。即使实际分配更多，调用方也只能使用请求的范围，不能假定存储已清零或对象已初始化。
  - **释放**。调用方负责在释放前完成所需的[析构](04-calls-and-lifecycle.md#drop-raii-aggregate)。运行时调用 `free` 时须传入对应 `alloc` 返回的原始地址和请求时的 `size`、`align`。`free` 只归还存储。释放后该次分配失效，分配器可复用存储。
  - 违反上述分配或释放契约，或在 `alloc`、`free` 内重入全局堆分配（如 `new`、分配[字符串缓冲](02-types-and-conversions.md#type-string)或闭包堆擦除），运行期均属 UB。重复释放见 [`escape-ub-contract`](#escape-ub-contract)。调试模式可检查这些违约。
- 手动内存操作的运行期违约见 [`escape-ub-contract`](#escape-ub-contract)。编译期槽位检查与泄漏诊断见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。

下例用 [`#[noncopyable]`](#mem-copy-protocol) 禁止拷贝 `UniquePtr`，在[移动赋值](#mem-move-assign)中使用 [`swap`](../std/memory.md#槽位交换) 交换指针。调用方仍须保证同一个堆对象只交给一个持有者管理。`get()` 返回的裸指针只供借用，用它构造另一个持有者或自行 `delete` 仍可能导致[重复释放](#escape-ub-contract)。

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

    public func __move_assign__(&self, other: &Self) -> void {
        swap(self.ptr, other.ptr);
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
    // b.__move_assign__(a); // 编译错误，不能直接调用移动赋值入口
    var c = move(a);       // c 接管 Buddy
    // _ = a.get();        // 编译错误，a 已移出
    const owner = &b;
    b = move(c);           // c 已移出，交换指针后由右值临时对象在分号处释放 Max
    _ = owner->get();      // b 仍存活，得到 Buddy 的地址。退出作用域时由 b 释放 Buddy
}
```

### mem-buffer-take

**集合内部的完整缓冲区元素搬出** `[DONE]`

仅 [`std.collections`](../std/README.md#上层标准库) 的私有实现可绑定 `takeBufferElement[T](buffer: mut_slice[T], index: usize) -> T`。它不进入 Prelude 或公开接口，只允许在该实现中直接调用。不能将其取作函数值、函数指针或通过其他方式导出入口地址。该入口对 `buffer[index]` 执行[手动移出](#mem-raii-move)，以如下完整元素证明替代非终类限制。

- 来源必须能证明是仍由集合独占的完整 `allocBuffer[T]` 分配，起点、容量和分配元素类型均不变。要求 `index < buffer.len()`，对应槽已初始化为精确的完整 `T`。不能从基类视图、分配元素的字段投影、局部子切片或强制改型的指针恢复该证明。无法建立来源证明时拒绝降低。
- 动态索引与活性前提由库在操作前保证。实际违反前提按 [`escape-ub-contract`](#escape-ub-contract) 的非法取值处理，编译期按 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 检查。原分配仍由集合按完整容量回收。

### mem-copy-protocol

**拷贝构造、拷贝赋值与移动赋值的声明和合成** `[DONE]`

以下协议只能在 `struct` 和 `class` 的主定义中声明。每种协议至多声明一次，必须是有函数体、非静态、非泛型、未标注 `comptime` 的实例方法。`other` 是一个必选普通形参，名称可变。违反声明要求时在检查类型成员时报编译错误。

| 签名 | 用途 |
| --- | --- |
| `func __copy__(&const self) -> Self` | [拷贝构造](#mem-struct-copy)，以 `self` 为源创建新值 |
| `func __assign__(&self, other: &const Self) -> void` | [拷贝赋值](#mem-copy-assign)，以 `other` 为源更新已有的 `self` |
| `func __move_assign__(&self, other: &Self) -> void` | [移动赋值](#mem-move-assign)，以 `other` 提供的右值更新已有的 `self` |

- 标注 [`#[noncopyable]`](08-comptime-and-metaprog.md#attr-model) 的类型禁止拷贝构造和拷贝赋值。编译器不合成 `__copy__` 和 `__assign__`，声明其中任一方法即报编译错误。该属性不禁止移动赋值或[移动与就地构造](#mem-raii-move)，可与 `#[nonmovable]` 同时使用。
- **合成资格**。本级自定义了 [`__deinit__`](04-calls-and-lifecycle.md#drop-raii-aggregate) 或表中任一方法时，只提供显式声明的协议，不合成缺少的项。仅自定义 `__construct__` 或 `__init__` 不影响合成。对泛型实例按[展开后的声明](07-generics.md#gen-two-phase)判断。隐式虚析构和编译器合成的方法不算自定义。
- 其余类型分别按表中各操作的条件合成。合成方法随类型可见，按类型定义模块的权限访问直接基类和字段的协议。对裸指针或整数句柄逐字段复制只会复制地址或数值，独占资源的类型须自行管理释放责任。
- 使用协议时检查[可见性](01-basic-concepts.md#basic-vis-default)。所需操作不可用或不可访问时，在使用处报编译错误。右值更新的选择顺序见 [`mem-move-assign`](#mem-move-assign)。类方法的派发、限定调用和属性限制分别见 [`class-dispatch-static`](06-oop-and-interfaces.md#class-dispatch-static)、[`class-super-dispatch`](06-oop-and-interfaces.md#class-super-dispatch) 和 [`attr-model`](08-comptime-and-metaprog.md#attr-model)。

**编译期构造与赋值能力查询**。以下 [`std.builtin`](01-basic-concepts.md#basic-prelude-reserved) 谓词接受 `type` 值，展开透明别名，在查询处按普通访问权限、协议合成条件及对应操作的静态限制判定。它们不创建对象，也不调用用户代码。`void`、裸接口、引用和不透明类型均返回 `false`。

- `isCopyConstructible(T) -> bool` 判断能否从 `T` 的只读左值[拷贝构造](#mem-struct-copy)同型新对象，如 `const dst: T = src;`。
- `isCopyAssignable(T) -> bool` 判断能否将 `T` 的只读左值用[普通赋值](#mem-raii-assign)写入已有的可写 `T` 对象。
- `isMoveAssignable(T) -> bool` 判断能否将 `T` 的同型拥有右值写入已有的可写 `T` 对象，包含[回退到拷贝赋值](#mem-move-assign)的情况。它不保证资源一定转移，也不代替 [`isMovable(T)`](#mem-raii-move)。

两种赋值查询均使用独立的、满足对齐要求的完整目标，且不要求先从左值构造源或目标。

匿名闭包的两项能力见 [`closure-type-anon`](04-calls-and-lifecycle.md#closure-type-anon)。

操作不可用或不可访问时，相应查询返回 `false`。不能仅按显式方法列表判定，也不能在协议缺失时改用按位拷贝。

### mem-struct-copy

**拷贝构造与 `__copy__`** `[DONE]`

拷贝构造在未初始化的目标槽中创建新值。按目标类型选择[拷贝协议](#mem-copy-protocol)。自定义 `__copy__` 的 `self` 是源对象或其对应的基类子对象，直接以目标槽作为[返回值槽](04-calls-and-lifecycle.md#drop-order)。[`IsNonMovable`](#mem-raii-move) 本身不禁止自定义 `__copy__`。完整对象与基类子对象的就绪时机、虚表和 `__init__` 的调用见 [`init-complete`](04-calls-and-lifecycle.md#init-complete)。

**默认合成**

- [允许合成](#mem-copy-protocol)时，要求类型不属于 [`IsNonMovable`](#mem-raii-move)，且直接基类和非引用实例字段都可拷贝构造。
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

[内置原语](01-basic-concepts.md#basic-prelude-reserved) `std.builtin.move(expr)` 接受一个位置实参，只求值一次。设 `T = typeof(expr)`，左值和右值均须满足 `isMovable(T)`，否则报编译错误。纯右值直接透传。从已初始化的槽移出时，按位转移其值并产生 `T` 右值。原槽变为未初始化，不拷贝、不析构原对象，也不释放存储。构造钩子的调用见 [`init-complete`](04-calls-and-lifecycle.md#init-complete)。

**左值移出的判定**

按操作数的[地点](#place-category)和来源判定移出方式。设 `var x: i32 = 1; const p = &x;`，则 `move(x)` 属于绑定移出，`move(*p)` 属于手动移出。即使能证明两者指向同一槽位，判定也不变。

- **绑定移出**。直接移出当前函数、闭包或编译期帧内的整个局部拥有绑定，包括普通非引用 `var` / `const`、按值形参和按值 `self`、`OwnedRvalue` 转发形参。非引用 `comptime var` 还须有[原槽修改权限](08-comptime-and-metaprog.md#ct-var-scope)。活跃 `defer` 和 `defer` 体的限制见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)。
- **手动移出**。须显式写出 `move`。可移出持久左值的非引用实例字段、数组元素和非引用元组分量（`move(obj.field)`、`move(a[i])`、`move(pair[0])`），也可移出可写切片元素 `move(s[i])` 和原生指针指向的对象 `move(*p)`。绑定状态、清理责任和 `manual_move` 告警见 [`drop-rebuild`](04-calls-and-lifecycle.md#drop-rebuild)，重建前后的地址与借用见 [`escape-lifetime`](#escape-lifetime)。
  - 目标须满足[取可变地址](02-types-and-conversions.md#type-builtin-compound)的条件。若 `T` 是 `class`，还要求 [`typeInfo(T).isFinal`](10-reflection.md#meta-reflect-comptime)，以免按基类大小搬出派生对象。以上条件不满足时报编译错误。含引用成员的可移动结构体或元组仍可整体移出。
  - 执行时须定位到完整、存活且类型恰为 `T` 的对象槽，子对象按自身槽判定。原生指针须非空，下标沿用[索引检查](05-expressions-and-flow.md#op-indexing-slicing)。失效访问和运行期违约见 [`escape-ub-contract`](#escape-ub-contract)。编译期帧内也允许可移动的 `IsComptimeOnly` 值，求值检查见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。
- 其他左值不能直接移出，包括 `comptime const`、引用绑定、闭包捕获（含捕获包）、全局变量、静态字段，以及[返回引用的调用](#place-category)（含重载下标和 `__deref__`）。[运行期条件表达式](05-expressions-and-flow.md#branch-result-type)选出的左值也不能直接移出，例如 `move(if (c) x else y)`。可写成 `if (c) move(x) else move(y)`，后续使用按各路径检查。

**绑定移出与恢复**

1. `move(x)` 将 `x` 标记为已移出，禁止读取、借用、调用方法或再次移出。即使 `x` 平凡可拷贝也如此。
2. 绑定的重建见 [`mem-raii-assign`](#mem-raii-assign)，退出作用域时的条件析构见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)。
3. 循环外绑定和经典 `for` 初始化的单槽绑定移出后，若存在未重赋值就到达回边、步进或 `continue` 的路径，报编译错误。每轮重建的循环体局部值和 `for-in` 头绑定可在当轮移出。
4. 按 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order) 沿各求值路径依次检查读取、借用和移出。普通函数体的静态判定不随某次调用的求值阶段改变。对没有规定先后关系的兄弟表达式，禁止一边读取或借用同一绑定、一边移出它，也禁止重复移出。

**冗余移动诊断**。满足[共用条件](02-types-and-conversions.md#conv-redundant-cast)且能证明删除 `move` 不改变绑定与借用状态或清理行为时，才可提示 `redundant_move`。例如，若 `value()` 按值返回 `i32`，`const n: i32 = move(value());` 可提示直接使用 `value()`。仅凭类型平凡可拷贝不能作此建议。在 `var x: i32 = 1; const r: &const i32 = move(x); x = 2;` 中，`r` 仍读到延寿的临时值 `1`。删去 `move` 会使 `r` 直接借用 `x`，读到 `2`。

**调用中的直接借用**

按[重载决议](04-calls-and-lifecycle.md#call-overload-viable)选定的实际传递方式检查。若调用目标、接收者或实参直接借用局部拥有绑定或其内联子对象，从建立借用起到该次调用完成（[协程调用的交接点](11-coroutines-and-async.md#async-call)），后续求值不得移出该拥有绑定，包括在嵌套调用中移出。违反时报编译错误。

- 直接借用包括调用时只读借用的函数值、引用接收者、`&T` 或 `&const T` 的直接绑定，以及 [`forward`](04-calls-and-lifecycle.md#call-param-forward) 的 `MutRef` 和 `ConstRef`。按值拷贝或绑定到独立转换临时不保留对原槽的直接借用。[异步闭包调用](11-coroutines-and-async.md#async-closure-env)按实际取得环境的时点区分原槽与本次调用的拥有槽。经其他别名访问失效槽位见 [`escape-ub-contract`](#escape-ub-contract) 和 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。
- 例如 `x.m(move(x))` 在 `m` 借用接收者时报错。`x.isValid() && take(move(x))` 和 `[x.len(), consume(move(x))]` 中，对接收者的借用在移出前已结束。
- 直接借用 [`IfExpr` 选出的地点](05-expressions-and-flow.md#branch-result-type)或其内联子对象时，对每个可能选中的分支检查直接借用冲突。
- [内置字符串和聚合运算](05-expressions-and-flow.md#op-builtin-eq-string)持有的左侧借用也参加直接冲突检查。例如 `s + use(move(s))` 报编译错误。

```ink
func f(a: i32, b: i32) -> i32 { return a + b; }
func g(a: &const i32, b: i32) -> i32 { return a + b; }

func moveOrder(c: bool) -> void {
    var x: i32 = 10;
    var y: i32 = 20;
    // _ = g(if (c) x else y, move(x)); // 编译错误，首个实参可能直接借用 x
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

**临时宿主的部分移出**

按值取得临时对象的非引用字段、数组元素或元组分量时，普通成员访问、下标与[判空链](05-expressions-and-flow.md#op-optional-chain)的最终投影遵循同一规则（地点分类见 [`place-category`](#place-category)）。

- 仅当该值可移动、宿主是拥有该值的 `Rvalue`，且沿内联投影路径的每一级宿主均未定义用户 `__deinit__` 时，才可移出。移出后，宿主清理时跳过该项，其余项仍按 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate) 逆序析构。
- 若任一级宿主有用户析构器或子对象不可移动，只能按值拷贝或借用。按值读取时无法拷贝则报编译错误，显式 `move` 也不能绕过限制。借用不移出子对象。
- 例如 `makeOwner()` 按值返回含[Ink ABI 双槽函数值](04-calls-and-lifecycle.md#closure-fn-value)字段 `callback` 的 `Owner`。若 `Owner` 没有用户析构器，`var f = makeOwner().callback;` 只把 `callback` 交给 `f`。若 `Owner` 定义了 `__deinit__`，该语句因无法拷贝该字段而报错。

**不可移动类型与就地构造**

- 标注 `#[nonmovable]` 的类型（适用目标见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)）为 `IsNonMovable`。直接或递归包含 `IsNonMovable` 实例字段、基类、数组元素（含 `array[T, 0]`）、元组分量、联合体字段（含非活跃字段）或闭包按值捕获成员的类型也为 `IsNonMovable`，均满足 `isUnmanaged == false`。拷贝构造见 [`mem-struct-copy`](#mem-struct-copy)。
- **编译期谓词 `isMovable(T) -> bool`**：穿透透明 `using` 别名，`IsNonMovable`、`void`、裸 `Interface`、引用类型（`&U` / `&const U`）与不透明类型返回 `false`，其余具体类型返回 `true`；
- **不可移动类型的其他限制**。静态禁止对已初始化的整个对象赋值（含[拷贝赋值](#mem-copy-assign)和[移动赋值](#mem-move-assign)）、闭包按移动捕获、未实现 `__copy__` 时的闭包按值拷贝捕获或非就地拷贝。交换限制见 [`swap`](../std/memory.md#槽位交换)。已落位局部绑定的直接返回限制见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)。原地构造 `new[ptr]` 的槽位要求见 [`mem-new-delete`](#mem-new-delete)。
- **保证就地构造（零搬移直接构造于最终目标槽位）**：
  1. 下列位置可直接在最终槽中构造纯右值，不经过搬移。
     - 局部初始化、延迟声明的非引用 `var` / `const` 首次赋值、全局或静态字段的初始化。
     - 堆分配与原地构造（如 `new Mutex()`、`new[ptr] Mutex()`）、[同类型直接初始化](04-calls-and-lifecycle.md#init-syntax-scope)（如 `Mutex(makeMutex())`、`new Mutex(makeMutex())`、`new[ptr] Mutex(makeMutex())`）和单参 [`allocArray[T](len)`](../std/memory.md#动态堆数组) 的递归默认构造。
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
    // var copy = a;                  // 编译错误，自定义析构后未提供 __copy__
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

func replaceFile(i: usize) -> File {
    var files = [File.open("a.txt"), File.open("b.txt")];
    var old = move(files[i]);         // manual_move：数组仍须清理两个元素
    _ = new[&files[i]] File(File.open("c.txt"));
    return move(old);                 // 绑定移出。退出时只清理数组中现有的两个文件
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
    var n = makeNode();               // OK: 直接在 n 的最终槽位完成构造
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

[普通赋值](#mem-raii-assign)选择拷贝赋值时，直接使用源对象中对应的 `T`，不先拷贝构造 `T` 临时值，也不要求 `T` 自身可拷贝构造。源为派生类右值时，临时对象按其完整类型[清理](#escape-lifetime)。

[解构写回](#place-category)的右侧采集在此之前完成。

[协议资格](#mem-copy-protocol)、[目标寿命和子对象更新规则](#mem-raii-assign)及 [`IsNonMovable` 的写入限制](#mem-raii-move)同时适用于隐式赋值和显式调用。

- **自定义**。调用[赋值方法](#mem-copy-protocol) `lhs.__assign__(rhs)`，按 [`&self`](04-calls-and-lifecycle.md#call-param-class-self) 和 [`&const Self`](04-calls-and-lifecycle.md#call-param-const-ref) 绑定。编译器不额外赋值基类或字段。
  - 方法体可更新可写字段，仍须遵守[引用绑定](#place-const-ref-view)和[只读性](#place-const-value)。
  - `x = x;` 以及经不同别名进行的自赋值也调用该方法。实现须能处理源与目标为同一对象的情况。
- **默认合成**。满足[合成资格](#mem-copy-protocol)且能按[逐项更新规则](#mem-raii-assign)从相应的只读左值赋值时，合成拷贝赋值。

```ink
struct Record {
    public var value: i32;
    public var writes: i32 = 0;

    public func __copy__(&const self) -> Self {
        return Record(value = self.value);
    }

    public func __assign__(&self, other: &const Self) -> void {
        self.value = other.value;
        self.writes += 1;
    }
}

func assignmentDemo() -> void {
    var src = Record(value = 7);
    var dst: Record;
    dst = src;                      // 首次初始化，调用 __copy__，writes 为 0
    dst = src;                      // 调用 __assign__，writes 为 1
    dst = dst;                      // 自赋值也调用一次，writes 为 2
    var saved = move(dst);
    dst = src;                      // 重建已移出的槽，writes 为 0
    dst = move(saved);              // saved 已移出，回退到 __assign__，writes 为 1
}
```

### mem-move-assign

**移动赋值与 `__move_assign__`** `[DONE]`

对[普通赋值](#mem-raii-assign)选定的同型右值更新，依次使用以下规则。

1. 有[显式声明](#mem-copy-protocol)的 `__move_assign__` 时使用该方法。方法不可访问或选定后检查失败时，报编译错误，不改选其他操作。
2. 满足[合成资格](#mem-copy-protocol)且能从右值的对应子对象[逐项更新](#mem-raii-assign)时，使用合成移动赋值。
3. 未声明且不能合成移动赋值时，尝试从该右值的只读视图执行[拷贝赋值](#mem-copy-assign)。仍不可用时报编译错误。不能以销毁目标再构造代替缺失的赋值操作。

**右值的所有权**。在最外层取得独立的拥有右值。构造表达式可直接以这个右值槽作为目的槽。对 `dst = makeOwner().part;`，先按[临时宿主的部分移出规则](#mem-raii-move)取得 `part` 的值。若只能拷贝，则用该副本更新，不向赋值方法交出原字段的可写借用。若源是 `move(x)`，在[移出](#mem-raii-move)时 `x` 已经失效，即使随后走拷贝赋值也不恢复。右值的所有者负责在[临时对象清理边界](04-calls-and-lifecycle.md#drop-order)执行一次完整清理。若实现消除临时存储，必须保持原槽失效、地址观察、赋值与析构的可观察行为。

**自定义方法**。编译器把 `self` 绑定到存活的目标，把 `other` 绑定到上述右值或合成更新所借用的对应子对象。`other` 是本次调用期间的可写借用，不取得析构责任。不能直接 `move(other)`，其字段按[手动移出](#mem-raii-move)处理。可以[交换](../std/memory.md#槽位交换)可写资源字段，让右值接管旧资源，见 [`UniquePtr` 示例](#mem-new-delete)。编译器不为自定义实现额外更新基类或字段。

从 `other` 或其内联子对象取得的借用不得逃逸本次调用。交换指针字段的值不等于借用该指针槽。返回时双方仍须完整初始化且可安全析构，平凡可析构的字段也须遵守[槽位恢复要求](04-calls-and-lifecycle.md#drop-rebuild)。联合体的活跃状态见 [`mem-union-pod`](#mem-union-pod)。能静态确定违反上述约束时报编译错误。其余违约在运行期属 [UB](#escape-ub-contract)，[编译期求值](08-comptime-and-metaprog.md#ct-materialize)时报告错误。

目标的连续存活要求见 [`mem-raii-assign`](#mem-raii-assign)。对允许替换的子对象仍检查上述返回条件。

**入口访问**。用户代码不能提取 `__move_assign__`，也不能直接调用它（含类型限定、动态成员名和反射调用），以下透传除外。两者均须透传编译器为本次更新绑定的 `other`，不能另选左值。普通 [`&T` 实参](04-calls-and-lifecycle.md#call-param-ref)的绑定条件不变。

- 在派生类本级 `__move_assign__` 方法体内，允许 [`super.__move_assign__(other)`](06-oop-and-interfaces.md#class-super-dispatch)。实参须为本级源形参本身，按绑定身份判断，不接受别名。静态调用直接基类[显式声明或合成](#mem-copy-protocol)的可见移动赋值方法，按[合成体](#mem-raii-assign)的方式借用双方的基类子对象。上述方法体契约不变。此权限不传入嵌套闭包或局部函数。
- [装饰器包装](08-comptime-and-metaprog.md#meta-decorator-slots)可调用本次更新的匿名原实现。

```ink
class WriteCounter {
    public var writes: i32 = 0;
    public func __assign__(&self, other: &const Self) -> void {
        self.writes += 1;
    }
}

comptime const CanCopy: bool = isCopyConstructible(WriteCounter);  // false
comptime const CanUpdate: bool = isMoveAssignable(WriteCounter);   // true，可回退到拷贝赋值

func reset(c: &WriteCounter) -> void { c = WriteCounter(); }

func sameTarget() -> i32 {
    var c = WriteCounter();
    c = WriteCounter();
    reset(c);
    const p = &c;
    *p = WriteCounter();
    // var copy = c;                  // 编译错误，缺少 __copy__
    c = move(c);                      // 同一绑定移出后重建，writes 保持不变
    return c.writes;                  // 3，三次都回退到 __assign__
}
```

### mem-raii-assign

**局部首次初始化、赋值与重建** `[DONE]`

**局部首次初始化**

- 非引用局部 `var` 或 `const` 只能通过声明初值或对整个绑定的 `=` 赋值完成首次初始化。解构赋值中的每个独立绑定也可整体初始化。对延迟初始化的 [`const`](#place-const-value) 赋值时须能静态证明它必然尚未初始化。不可移动值的就地构造见 [`mem-raii-move`](#mem-raii-move)，局部引用的绑定时机见 [`place-const-ref-view`](#place-const-ref-view)。
- 读取、移出、借用或取址前，必须能静态证明该绑定在所有可达求值路径上均已完成首次初始化，否则报编译错误。借用包括绑定 `&T` 或 `&const T`、引用传参和引用捕获。`&x` 与 `std.builtin.addrOf(x)` 均受此限制，因此 `new[&x] T(...)` 不能用于首次初始化。
- [原始缓冲区的槽位构造](#mem-new-delete)和[显式析构或手动移出后的槽位恢复](04-calls-and-lifecycle.md#drop-rebuild)不属于局部绑定的首次初始化。

**绑定移出后的重建与原槽清理**

[绑定移出](#mem-raii-move)后，只有对原绑定 `x` 整体赋值（`=`）才能重建绑定，且 `x` 在写入点须为 [`MutablePlace`](#place-category)。例如，按值形参和按值 `self` 可以重建，只读的 `const` 和 [`OwnedRvalue` 转发形参](04-calls-and-lifecycle.md#call-param-forward)不能。`comptime var` 的原槽权限见 [`ct-var-scope`](08-comptime-and-metaprog.md#ct-var-scope)。

若用移出前取得的指针 `p` 在原槽中执行 [`new[p] T(...)`](#mem-new-delete)，新对象由调用方手动清理。经 `p` 构造或修改对象均不改变 `x` 的已移出状态。原指针定位槽位和访问对象的条件见 [`escape-lifetime`](#escape-lifetime)。

**赋值顺序与写入限制**

普通赋值 `lhs = rhs;` 和[复合赋值](05-expressions-and-flow.md#op-compound-assign) `lhs op= rhs;` 共用以下求值顺序。[元组解构赋值](#place-category)另有规定。

1. 从左到右定位左侧，基址、成员路径、解引用和下标实参各求值一次。定位内置数组或切片元素时立即做[越界检查](05-expressions-and-flow.md#op-indexing-slicing)。`mut_slice` 使用此时的起始地址和长度，右侧重绑切片不改变写回位置。
   - 直接以自定义下标为目标时，若[普通赋值](05-expressions-and-flow.md#op-index-protocol)或[复合赋值](05-expressions-and-flow.md#op-compound-assign)选中可写引用路径，在此步调用一次 `__getitem__`，保存它返回的地点，不预先读取所指对象的值。其余路径只保存接收者和下标实参。
   - 为继续定位所需的中间下标（如 `c[k].x` 中的 `c[k]`）也在此步完成读取。
2. 完整求值右侧一次。若左侧是 `x.field`、`x[i]` 或 `*uptr` 等投影，右侧禁止移出其基址绑定。直接对绑定 `x` 进行普通赋值时允许 `x = transform(move(x));`。
3. 对已定位的地点执行写入或[复合运算](05-expressions-and-flow.md#op-compound-assign)，不重新定位。只保存了接收者和下标实参的路径在此步调用所需方法，包括普通赋值的 `__setitem__`。右侧导致存储重分配等情形下，使用失效地点的后果见 [`escape-ub-contract`](#escape-ub-contract)。

例如，设 `a` 为可写数组，`i` 为运行期越界的 `usize` 下标，`f()` 返回可赋给元素的值。`a[i] = f();`、`a[i] += f();` 和 `(if (c) a[i] else a[i]) = f();` 都在调用 `f()` 前触发越界陷阱。自定义下标的两种调用顺序见 [`op-index-protocol` 的示例](05-expressions-and-flow.md#op-index-protocol)。

经可变引用赋值写入所指对象，不重绑引用。

对 [`IfExpr` 选出的可写地点](05-expressions-and-flow.md#branch-result-type)赋值时，在第 1 步定位选中分支的已有对象。右侧不得移出任一可能目标依赖的基址绑定。例如 `(if (c) x else y) = move(x);` 报编译错误。此种写入不能首次初始化或重建绑定。

联合体字段的活跃性要求见 [`mem-union-pod`](#mem-union-pod)。在 `__construct__` 中写入当前对象的字段，先按 [`init-definite`](04-calls-and-lifecycle.md#init-definite) 检查写入是否合法。对允许的写入，以右侧求值结束后的目标状态为准，按下表选择首个适用的操作。若不能静态确定应初始化目标还是更新已有值，两条路径都须合法，执行时按实际状态选择。

表中的源类型与[地点](#place-category)取自赋值所要求的最外层[隐式转换](02-types-and-conversions.md#conv-implicit)之前。右侧表达式内部仍按各自的规则下推期望类型。下表中的 `T` 为目标地点的静态类型。局部变量、引用目标、指针解引用和[条件地点](05-expressions-and-flow.md#branch-result-type)使用同一选择顺序。

| 条件 | 写入方式 |
| --- | --- |
| 首次初始化或按上述条件重建已移出的绑定 | 按[拷贝构造](#mem-struct-copy)、[移动或就地构造](#mem-raii-move)初始化目标，完成后将绑定标记为已初始化且未移出。重建绑定时按 [`mem-new-delete`](#mem-new-delete) 的时点和条件检查能否覆盖槽内手动构造的对象，不对该对象执行赋值协议或自动析构。例如 `x = move(x);` 在右侧移出后重建 `x`，不析构原槽 |
| 已初始化的用户 `struct` 或 `class`，源为同型左值或派生类对象（含右值） | 按 [`mem-copy-assign`](#mem-copy-assign) 从对应的 `T` 原地赋值 |
| 已初始化的用户 `struct` 或 `class`，源为同型拥有右值 | 按 [`mem-move-assign`](#mem-move-assign) 更新 |
| 已初始化的数组或元组 | 按下文逐项更新 |
| 已初始化的 `union` | 按 [`mem-union-pod`](#mem-union-pod) 的整值规则处理 |
| 已初始化的其余值 | 按下文的内置写入规则更新 |

除上表单列的派生类来源外，若赋值需要合法的值转换，先取得转换结果，再按其类别应用目标类型对应的行。不得为匹配右值更新而把同型左值先拷贝成右值。对 `Base` 目标 `b` 和 `Derived` 源 `d`，`b = move(d);` 先移出完整的 `d`，通过基类视图拷贝赋值，最后清理完整派生临时对象。`b = cast[Base](d);` 则以独立的 `Base` 右值更新。

**普通赋值的右值构造地址**

对整个局部拥有绑定 `x` 赋值时，若右侧直接构造同型纯右值，在实际求值路径上首次需要完整结果或其任一内联子对象的构造地址时选址。此前的实参等按[原顺序](01-basic-concepts.md#basic-exec-order)求值。若此时 `x` 尚未初始化或已移出，直接在 `x` 的槽内构造。若 `x` 仍存活，在[独立右值槽](#mem-move-assign)构造，保留原对象。[同型返回链](04-calls-and-lifecycle.md#drop-order)和各子对象共用选定的完整对象存储，构造途中不改址。

选址不改变绑定状态。写入时仍按上表处理。已在目标槽构造的结果只需完成初始化登记。下列两例都从已初始化且可移动的 `x` 开始。

- `x = transform(move(x));` 中，若 `transform` 按值返回同型结果，传入返回槽前已移出 `x`，可直接在原槽重建。
- `x = Pair(makePart(), consume(move(x)));` 中，若 `Pair` 使用[逐字段构造](04-calls-and-lifecycle.md#init-default-synth)，首字段在移出前就需要地址。整个 `Pair` 在独立槽完成构造，随后将该值[移入](#mem-raii-move)以重建 `x`。

**逐项更新**

- 合成赋值先处理直接基类子对象，再按声明顺序处理本级实例字段。数组和元组按下标递增逐项处理。每项先完成更新再进入下一项。所有项须有相应的写入能力，引用字段或分量、非引用 `const` 字段阻止本级逐项更新。此限制不妨碍自定义实现修改可写字段或更新视图本身。
- 从左值更新时，以源的对应只读左值应用上表。从拥有右值更新时，递归使用各项的右值更新路径。借用基类或字段时保留完整右值及其动态类型，不单独搬出基类或持久字段，不另行析构借用的项。调用用户方法时双方都须满足[对齐要求](09-layout-and-ffi.md#layout-packed)。

**内置写入**

标量、枚举、指针、切片等写入转换后的值。具有[内置表示](02-types-and-conversions.md#type-builtin-representation)或独立清理责任的值按自身能力先取得新值，再释放旧资源。左值来源要求允许[拷贝](#mem-struct-copy)。右值来源转移相应责任，不能让右值的清理再次释放已交出的资源。字符串、函数值和闭包分别见 [`type-string`](02-types-and-conversions.md#type-string)、[`closure-fn-value`](04-calls-and-lifecycle.md#closure-fn-value) 和 [`closure-type-anon`](04-calls-and-lifecycle.md#closure-type-anon)。

**写入限制**

- 对已初始化目标的整对象写入须满足 [`IsNonMovable` 限制](#mem-raii-move)。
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

对已有对象的拷贝赋值和移动赋值须全程连续保持目标完整对象及其各级基类子对象的寿命，指向它的引用、指针及[接口视图](06-oop-and-interfaces.md#iface-polymorphism)仍然有效。经基类视图写入时只对该基类子对象执行所选操作。自定义实现也须保持目标的动态类型和虚表。构造钩子见 [`init-complete`](04-calls-and-lifecycle.md#init-complete)。

检查 `__assign__` 和 `__move_assign__` 方法体时，能直接确定销毁、搬空或通过原地构造覆盖这些受保护对象的操作即报编译错误，随后同址同型重建也不能补救。间接违约在运行期属 [UB](#escape-ub-contract)，编译期按 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 报错。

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
    // _ = *p;                          // 编译错误，能确定 p 指向仍未重建的已移出槽
    x = old + 1;
    return *p;                          // rebuild(7) 返回 8
}
```

### mem-union-pod

**无标签 `union` 的字段与活跃成员寿命** `[DONE]`

带体 `union` 必须至少有一个实例字段。所有实例字段共享存储，运行期偏移均为 `0`，不附加判别位。实例字段必须为 `var`，类型为可按值存储的具体类型，不能是 `void`、裸接口、引用或[不透明类型](09-layout-and-ffi.md#ffi-link-symbol)。允许有析构责任的类型、不可移动类型和 `type` 等纯编译期类型。所有实例字段都参与 [`IsNonMovable`](#mem-raii-move)、[`HasInteriorMut`](#place-const-value) 和 [`IsComptimeOnly`](08-comptime-and-metaprog.md#ct-only-types) 的判定。

**活跃字段**。同一时刻至多有一个字段的对象存活，称为活跃字段。编译期求值时检查每个联合体的活跃字段。运行期代码无须静态证明哪个字段活跃，运行期也不检查活跃状态。使用者须自行跟踪，例如在外层结构体中另存一个标记。整值拷贝时由使用者维护该标记，函数传参和跨 [FFI](09-layout-and-ffi.md#layout-ffi-validity) 时由调用双方约定如何确定活跃字段。下列规则同时适用于运行期和编译期。

1. [字段构造 `U(f = expr)` 或默认构造 `U()`](04-calls-and-lifecycle.md#init-syntax-scope) 在最终槽位初始化指定字段或默认字段。各类字段初始化均以字段类型为期望类型，按[拷贝构造](#mem-struct-copy)、[移动或就地构造](#mem-raii-move)取得新值。字段对象[就绪](04-calls-and-lifecycle.md#init-complete)后才激活该字段。
2. `u.f = expr;` 按[普通赋值](#mem-raii-assign)更新活跃字段，与经指针或已绑定引用写入同一字段使用相同的赋值规则。定位目标和写回时均须访问同一存活对象。赋值不激活字段。
3. 在已有联合体中开始字段寿命或切换活跃字段，使用[原地构造](#mem-new-delete)。可直接以 `new[&u.f] T(args...)` 或 `new[std.builtin.addrOf(u.f)] T(args...)` 定位类型为 `T` 的字段槽。即使 `f` 尚未活跃，这两种直接写法也只定位存储，不借用其中的对象。仍须满足可写性、类型和[对齐](09-layout-and-ffi.md#layout-packed)要求。若 `&` 会构造引用类型值，使用 [`addrOf`](02-types-and-conversions.md#type-builtin-compound)。未对齐字段无法这样取址，若允许下文的整值赋值，可写 `u = U(f = expr);` 替换整个值。
4. 在字段槽原地构造时按 [`new[ptr]` 的覆盖条件与检查时点](#mem-new-delete)检查原活跃对象。开始写入时结束被覆盖对象的寿命，新字段[就绪](04-calls-and-lifecycle.md#init-complete)后激活。不得覆盖的对象须先[显式析构](04-calls-and-lifecycle.md#drop-raii-aggregate)或合法地[移出](#mem-raii-move)。
5. 活跃字段经显式析构或[手动移出](#mem-raii-move)后，联合体仍已初始化，暂时没有活跃字段。可在任一字段槽原地构造，无须恢复原字段。旧的字段借用按 [`escape-lifetime`](#escape-lifetime) 失效。

**访问边界**。除上述字段初始化与直接构造目标外，读取、取址、借用、移出、按已有对象修改或销毁字段均要求该字段活跃。先把地址存入变量再传给 `new` 同样须满足取址要求。只有[允许按位拷贝的联合体](#mem-union-plain)在运行期另有重叠访问规则。编译期不支持经联合体重解释位模式，可用 [`bitCast`](02-types-and-conversions.md#conv-bitcast) 或 [`toBits` / `fromBits`](../std/numeric.md#浮点常量与位模式)。跨期物化见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。

**整值操作与清理**。

- `u` 为左值时，`U(u)`、`new U(u)`、`new[p] U(u)` 和隐式拷贝均要求 `U` 为[允许按位拷贝的联合体](#mem-union-plain)。其他联合体即使当前字段可拷贝，也不能整值拷贝或从同型左值整体赋值。可由外层类型根据当前字段实现[拷贝协议](#mem-copy-protocol)。
- 联合体的[破坏性移动](#mem-raii-move)和[交换](../std/memory.md#槽位交换)同时转移活跃状态及相应对象的所有权，不调用字段的拷贝或析构方法。移出联合体本身会搬空整个联合体槽。
- 对已有联合体执行[整值赋值](#mem-raii-assign)时，目标不得为 [`IsNonMovable`](#mem-raii-move)，也不得直接或递归含引用成员或非引用 `const` 字段。左值来源须满足上述整值拷贝条件。同型拥有右值可直接转移活跃状态和存活字段的所有权，无须拷贝能力或字段赋值协议。上述静态限制参与[赋值能力查询](#mem-copy-protocol)。
- 联合体不自动析构字段。整值写入先取得新值，再结束旧活跃字段的寿命并写入新值。结束联合体寿命或覆盖旧值前，持有者须显式销毁或合法移出仍然活跃的[非平凡可析构](04-calls-and-lifecycle.md#drop-trivial)字段。外层类型可在 `__deinit__` 中按自行保存的状态执行清理。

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
    // slot.empty = 0;                           // 编译期求值错误，empty 已不活跃
    _ = new[&slot.empty] u8(0);
}

func useSlot(text: &const string) -> void {
    var slot = Slot[string](value = text);
    // const copy = slot;                        // 错误，不支持整值拷贝
    const p = &slot.value;
    slot.value = text;                           // 更新原字符串对象，p 仍有效
    _ = *p;
    slot.value.__deinit__();
    _ = new[&slot.empty] u8(0);
}
```

#### mem-union-plain

**可按位拷贝的联合体与运行期重叠访问**

仅当联合体的所有实例字段递归满足以下白名单时，才允许整值拷贝与运行期重叠访问。字段不得持有堆所有权或属于 [`IsComptimeOnly`](08-comptime-and-metaprog.md#ct-only-types)。

1. 内置整型（`i8`–`i64`、`u8`–`u64`、`isize`、`usize`）、`f32`、`f64`、`bool`、`char`。
2. 单槽原生数据指针（`*T`、`*const T`）和非 Ink ABI 单槽裸函数指针。空值表示见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)。
3. 定长数组 `array[T, N]`，元素类型 `T` 须递归满足本白名单。
4. 带体 `struct` 或 `union`，排除 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi) 所列的运行期反射句柄及 [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol) 所述的不透明类型。所有实例字段须递归满足本白名单。`struct` 须具有[合成拷贝构造](#mem-struct-copy)。类型须满足 `IsNonMovable == false` 和 [`HasInteriorMut == false`](#place-const-value)，不得有 `const` 实例字段。

满足白名单的联合体属于 [`unmanaged`](#mem-unmanaged-def)。但 `enum`、`tuple[i32]`、[双槽接口指针](09-layout-and-ffi.md#layout-pointer-abi) 和 `func_ptr() -> void` 即使属于 `unmanaged`，也不在字段白名单内。[C 布局联合体](09-layout-and-ffi.md#layout-repr-c)中的枚举字段可用对应的底层整型声明。

- **运行期写入**
  - **字段构造 `U(f = expr)` 与默认构造 `U()`**。先将整个存储槽清零，包括尾部与内部填充字节，再于偏移 `0` 写入指定字段或默认字段的值表示。
  - **整值拷贝**。按位复制源值的全部字节，包括尾部与填充字节。不重新清零或按字段重建。
  - **已有实例中的字段写入**。按 [`mem-union-pod`](#mem-union-pod) 更新活跃字段 `f` 或在字段槽中原地构造时，只改写 `[0, size(TypeOf(f)))` 内的字节，保留范围外的尾部字节。若写入范围包含 `struct` 的对齐填充或[空对象的填充](09-layout-and-ffi.md#layout-struct-default)，相应填充字节取未指明但已冻结的合法字节值，不产生毒化或 UB。
- **运行期跨字段重叠读取**
  - 字段 `a` 活跃时，可直接读取或只读借用另一重叠字段 `b`，不改变活跃字段。对 `b` 的只读借用随 `a` 的[对象寿命](#escape-lifetime)结束而失效。该例外不允许对 `b` 建立可写借用或把 `b` 当作存活对象写入。字段初始化和原地构造仍按 [`mem-union-pod`](#mem-union-pod) 处理。
  - 读取 `b` 时，按 `TypeOf(b)` 的内存表示重解释偏移 `[0, size(TypeOf(b)))` 处的字节。同一 `union` 的不同字段可以互为别名。借用须遵守 [`layout-packed`](09-layout-and-ffi.md#layout-packed)，读取时的有效位型及违约后果见 [`layout-ffi-validity`](09-layout-and-ffi.md#layout-ffi-validity)。
  - 对参与重叠读写的两个字段，沿实例字段和数组元素递归检查布局，不沿指针递归。若涉及的 `struct` 和 `union` 均标有 [`#[repr("C")]`](09-layout-and-ffi.md#layout-repr-c) 或 [`#[packed]`](09-layout-and-ffi.md#layout-packed)，字节排布由这些布局规则、目标平台字节序与 ABI 确定。否则还取决于相应类型的[默认布局](09-layout-and-ffi.md#layout-struct-default)。两种情况下，填充字节的取值均遵守上述写入规则。
- **编译期整值拷贝**。目标继承源的活跃状态。若有活跃字段，只复制该字段的值，嵌套联合体递归遵循此规则。此后切换任一方的活跃字段不影响另一方。
- **优化边界**。普通运行期操作即使可以常量折叠，也须保留上述可观察的字节。若按 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 物化会改变这些字节，就不能用物化结果替换运行期整值拷贝。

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
    const next = view + 1;           // f 仍活跃
    _ = new[&u.bits] u32(next);      // 切换到 bits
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
    _ = new[&a.low] u8(0);
    return Word(a);
}

func readWord() -> u32 {
    const b = copyWord();
    return b.wide;            // 运行期保留其余三个字节，小端目标上得到 0xFFFFFF00
}

func readMaterializedWord() -> u32 {
    const b = comptime(copyWord());
    return b.wide;            // 运行期读取已物化的值，得到 0x00000000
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
- 非不透明 `struct`、`array`、`tuple` 的全部实例字段或元素须为 `unmanaged`。`struct` 本身还须具有[合成拷贝构造](#mem-struct-copy)。空 `struct` 仍须满足类型自身的条件。`tuple[]` 满足 `unmanaged`，`array[T, 0]` 仍按 `T` 判定。

`std.builtin.isUnmanaged(T) -> bool` 是编译期特殊原语。它展开透明别名，对任意 `type` 返回布尔值，可用于 `where`、`comptime if`、`comptime const` 或运行期表达式。

- 上述清单之外的类型返回 `false`，包括 `void`、裸接口、不透明类型、切片、引用、`class`、`string`、Ink ABI 双槽 `func`、匿名闭包及任何 `IsComptimeOnly` 类型。
- 例如，`*TypeInfo` 返回 `false`，而 `*Opaque`、`*Mutex`、`*string` 和 `*Class` 均返回 `true`。
- 给定 `interface I {}` 和 `struct H { var p: *I; }`，`isUnmanaged(H)` 为 `true`。字段 `p` 中的 [`vtable_ptr`](06-oop-and-interfaces.md#iface-polymorphism) 属于接口视图。

### mem-quadrant

**对象持有形态总览（非规范性速查）** `[DONE]`

| 持有形态 | 责任契约与规范主出处 |
| :--- | :--- |
| **内联按值持有**（[`struct`](#mem-struct-value)、[`class`](#mem-class-raii)、[`array` 和 `tuple`](02-types-and-conversions.md#type-builtin-compound)） | 存储归宿主，字段与元素的清理次序见 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate) |
| **独占堆 RAII 句柄**（[动态 `string`](02-types-and-conversions.md#type-string)、[堆存储的 `func`](04-calls-and-lifecycle.md#closure-fn-value)、[`UniquePtr`](#mem-new-delete)） | [所有权转移](#mem-raii-move)与[离开作用域时的清理](04-calls-and-lifecycle.md#drop-order) |
| **手动堆管理与原生指针**（`new`/`delete`、[堆数组](../std/memory.md#动态堆数组)、`*T`/`*Interface`） | 不自动释放，由调用方配对管理（[`mem-new-delete`](#mem-new-delete)） |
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
| `await` | 见 [`async-await`](11-coroutines-and-async.md#async-await) |

运算符表达式按 [`op-protocol-table`](05-expressions-and-flow.md#op-protocol-table) 脱糖为方法调用时，地点分类与显式调用该方法相同。例如，若 `__add__` 返回 [`&T`](04-calls-and-lifecycle.md#call-param-ref)，则 `a + b` 是 `MutablePlace`，返回 `&const T` 时则是 `ConstPlace`。引用规则覆盖接口引用、字段、引用捕获、循环别名、调用或下标和 `__deref__` 的引用返回。即使宿主为右值，引用成员也由自身类型决定地点。手动移出与临时宿主的部分移出见 [`mem-raii-move`](#mem-raii-move)。

括号保持地点，`ComptimeIfExpr` 继承命中分支。`IfExpr` 的地点见 [`branch-result-type`](05-expressions-and-flow.md#branch-result-type)。转发形参和 `forward(x)` 见 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward)。未对齐状态及其操作限制见 [`layout-packed`](09-layout-and-ffi.md#layout-packed)。

**丢弃结果与匿名绑定**

- `SimpleStmt` 中的独立表达式 `expr;` 和 `_ = expr;` 都允许非 `void` 结果。表达式照常定型并求值一次。结果为左值时仍须满足读取该地点的条件，丢弃本身不拷贝或移出其值。表达式自身的拷贝、移动和临时对象清理不受影响，见 [`escape-lifetime`](#escape-lifetime) 和 [`drop-order`](04-calls-and-lifecycle.md#drop-order)。
- 表达式中的 `_` 只可用作普通赋值或元组解构赋值左侧的忽略位，禁止复合赋值、取址和引用绑定。解构赋值不为忽略位额外取值。
- `VarDecl` 中的 `var _`、`const _` 和解构声明中的 `_` 分量按值绑定时，各自按同类型具名绑定的[初始化规则](#mem-raii-assign)取得并持有值，清理见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)。显式标注为引用的 `const _` 按 [`place-const-ref-view`](#place-const-ref-view) 和 [`escape-lifetime`](#escape-lifetime) 绑定。解构中忽略引用分量见 [`basic-scope-shadow`](01-basic-concepts.md#basic-scope-shadow)。上述各形式的 `void` 限制见 [`type-void`](02-types-and-conversions.md#type-void)。

例如，若 `f` 是[双槽函数值](04-calls-and-lifecycle.md#closure-fn-value)按值形参，`f;` 和 `_ = f;` 后仍可调用 `f`。`var _ = f;` 和 `const _ = f;` 均因需要隐式拷贝而报编译错误。`var _ = move(f);` 则将 `f` 移入匿名局部绑定。

**下标与解构写回**

- 自定义下标的写入资格与操作选择见 [`op-index-protocol`](05-expressions-and-flow.md#op-index-protocol)。
- 元组解构赋值写入已有目标，不引入新绑定。只接受 `=`，左右须具有相同的嵌套元组结构，支持 `() = unit();`、`(a,) = single();`、`(a, b) = rhs;` 和 `(_, (b, c)) = rhs;`，禁止剩余项 `...`。
  1. 每个非 `_` 叶子须可赋值，包括自定义下标和延迟初始化的局部 `const`。逐项下推期望类型并允许 [`conv-implicit`](02-types-and-conversions.md#conv-implicit)。忽略位及同一下标对应多个可能写入类型的项先正向定型再决议。
  2. **定位全部目标**。从左到右对每个非忽略叶子执行[普通赋值的定位步骤](#mem-raii-assign)，包括当场进行的越界检查和可写引用路径的 `__getitem__` 调用。保存所得地点，走 `__setitem__` 路径时只保存接收者和下标实参。直接写整个绑定只确定目标槽，不读取旧值，不要求该槽已经初始化。后续定位及右侧求值不得移出已定位投影所依赖的基址绑定。
  3. **求值与采集**。全部定位完成后完整求值右侧一次，在任何写回前完成以下采集，即使右侧是元组左值也如此。引用分量仅保留绑定。
     - 对参与写入的非引用叶子从左到右各取得一次拥有快照。左值分量按 [`mem-struct-copy`](#mem-struct-copy) 拷贝构造，只有赋值能力不够。已取得的拥有右值沿用其独立槽或按 [`mem-raii-move`](#mem-raii-move) 转交，不再为快照额外拷贝。忽略叶和引用叶不建快照。
     - 对首次初始化的整绑定，能够保持定位时点、别名观察及初始化顺序时，直接用最终槽承接同型快照，到写入步骤才登记就绪。否则先用独立槽，再按目标的初始化能力转交，无法合法转交时报编译错误。未转交的快照按 [`drop-order`](04-calls-and-lifecycle.md#drop-order) 清理。
  4. **写回**。从左到右将非忽略叶子写入第 2 步保存的目标，不重新定位。按[普通赋值](#mem-raii-assign)在各项写入时判定初始化、重建或更新，走 `__setitem__` 路径时在此调用。非引用分量使用第 3 步取得的值，写入方式仍按原分量的类型和地点分类选择。若分量为引用，此时才按需读取所指对象的当前值。忽略项的临时值按 [`drop-order`](04-calls-and-lifecycle.md#drop-order) 在语句末清理。`(a, b) = (move(b), move(a));` 合法。

以下各例独立。前两例都从 `var a: i32 = 1, b: i32 = 2;` 开始。

- `const pair: tuple[&i32, &i32] = (b, a);` 后执行 `(a, b) = pair;`，先把 `b` 的值写入 `a`，第二项读到更新后的 `a`，赋值后 `(a, b)` 为 `(2, 2)`。
- `(a, b) = (b, a);` 在写入前已取得[元组字面量](01-basic-concepts.md#basic-exec-order)的两个值，赋值后 `(a, b)` 为 `(2, 1)`。
- `var t = (1, 2);` 后执行 `(t[1], t[0]) = t;`，先取得 `1` 和 `2`，再依次写入 `t[1]` 和 `t[0]`，最终 `t` 为 `(2, 1)`。
- `var i: usize = 0; var a: array[i32, 2] = [0, 0]; (i, a[i]) = (1, 7);` 在写入 `i` 前已定位 `a[0]`，最终 `i` 为 `1`，`a` 为 `[7, 0]`。若初始 `i` 为 `2`，定位时即触发越界陷阱，右侧不会求值。

### place-const-value

**拥有型对象的 `const` 深度不可变语义** `[DONE]`

`const` 对所有拥有存储的对象采用**深度不可变语义**，包括标量、`struct`、`class`、`enum`、`union`、`array`、`tuple` 与 `string`。只读限制的生效与解除分别见 [`init-syntax-scope`](04-calls-and-lifecycle.md#init-syntax-scope) 和 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)。引用、视图和指针字段遵循[浅绑定规则](#place-const-ref-view)，`#[mutable]` 字段适用下述例外。

- 禁止对绑定本身重新赋值或通过[绑定移出](#mem-raii-move)以外的方式修改槽位；
- 禁止修改其任意非 `#[mutable]` 内联嵌套字段或数组 / 元组元素；
- 禁止绑定到可写 `&T` 引用（[`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)）或调用 `&self` 方法；
- 禁止隐式转为 `mut_slice[T]`（[`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr)）或取可变 `*T`（[`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)）。
- 若写入目标已初始化且静态分类为 [`ConstPlace`](#place-category)，赋值报编译错误。经可写别名写入时仍须遵守实际目标的只读限制，违约后果见 [`escape-ub-contract`](#escape-ub-contract)。
- **`#[mutable]` 内部可变性字段与 `HasInteriorMut` 传染契约**：
  - 允许标注的字段见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)。即使宿主是 `ConstPlace`（如 `&const self` 或 `const` 绑定），访问该字段仍得到 `MutablePlace`，可赋值、调用 `&self` 方法、绑定 `&FieldTy` 或取可变指针 `*FieldTy`。这些操作仍须满足 [`layout-packed`](09-layout-and-ffi.md#layout-packed) 的对齐要求。
  - `#[mutable]` 可与 `#[repr("C")]` 共用，不改变类型大小、对齐或字段偏移。
  - **`HasInteriorMut` 传染与静态存储边界**：任何包含 `#[mutable]` 实例字段的 `struct` / `class`，以及递归包含此类实例字段、基类、数组元素（含 `array[T, 0]`）、元组分量、联合体字段（含非活跃字段）或闭包按值捕获成员的复合类型，自动标记 **`HasInteriorMut = true`**（同时满足 `isUnmanaged == false`）。外层类型无需重复标注。
  - **可写静态存储**。若运行期 `const` 全局变量或 `static const` 字段的类型具有内部可变性，该绑定必须有可写静态存储。运行期经 `&const self` 对 `#[mutable]` 字段的修改立即可见，不构成 UB。
  - **`comptime` 纯净边界**：
    - 在 `comptime` 求值上下文中，**禁止**经由 `ConstPlace`（`const` 绑定或 `&const` 引用）对 `#[mutable]` 字段执行赋值、绑定可变 `&T`、调用 `&self` 方法或取可变指针 `&self.mutField`，违者报编译错误。
    - 含内部可变性的编译期值能否跨期物化见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。标准库中的用法见[内部可变性](../std/memory.md#内部可变性)。

```ink
template[T: type]
struct LocalCell {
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
    comptime var cell = LocalCell[i32](0);
    // _ = cell.get(); // 编译错误，运行期接收者需要物化 cell 的快照
    var local = comptime(LocalCell[i32](cell.value));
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
- 省略类型标注的局部非解构绑定与无期望类型的元组字面量把引用衰减为目标值，如 `var v = getRef();` 取得 `T`。保留引用须显式写 `const r: &T = x;` 或 `const t: tuple[&T, i32] = (x, 1);`。元组解构的标注与引用分量见 [`basic-scope-shadow`](01-basic-concepts.md#basic-scope-shadow)。

---

## 4. 对象寿命与未定义行为

### escape-lifetime

**对象寿命与临时值延长** `[DONE]`

对象寿命结束时，对它的借用失效。协程内部和外部对象的区分见 [`async-frame`](11-coroutines-and-async.md#async-frame)。

构造期间基类拷贝结果向外层交接时的借用暂停见 [`init-complete`](04-calls-and-lifecycle.md#init-complete)，析构期间各级视图的截止点见 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)。

- **临时右值与局部只读引用**。临时右值默认在所在完整语句结束时析构。纯临时右值直接初始化局部只读引用 `const r: &const T = tempExpr;` 时，临时对象延长至 `r` 所属词法块结束，以 `r` 的声明位置参与块退出清理。两种情形的清理顺序见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)。
  - 括号、非引用字段或元素投影（如 `makeStruct().field`、`[1, 2, 3][0]`）、`ComptimeIfExpr` 命中分支和 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 产生的转换临时均适用。对 [`IfExpr`](05-expressions-and-flow.md#branch-result-type)，只有自身按值产生的结果可以延寿。直接借用它选出的左值不延长目标寿命。两种情况都不延长分支内部子表达式的临时对象。
  - 该规则不延长一般函数调用的实参寿命（如 `id(makeVal())` 中的 `makeVal()`），也不适用于字段初始化、元组解构或 `return`。分支头和经典循环头的初始化见 [`flow-if-init`](05-expressions-and-flow.md#flow-if-init)，迭代源和 `switch` 判别表达式分别见 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in) 与 [`flow-switch`](05-expressions-and-flow.md#flow-switch)。
- **切片与引用的直接借用检查**。取得切片不延长底层数组的寿命。局部只读引用直接绑定切片时，只有被绑定的临时值延寿。若底层数组按 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 合法物化为静态存储，按物化后的寿命判断。
  - 按值迭代转换所借用的当轮拥有槽及其边界见 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in)。
  - 将切片保存到具名局部、全局或静态绑定，或直接写入切片地点时，若切片可静态确定非空，且直接借用的临时数组在该语句结束时销毁，报编译错误。按值和按 `&const` 绑定均适用。首次初始化、移出后重建和更新已有值使用同一检查。分支头与经典循环头按各自的[初始化项清理边界](05-expressions-and-flow.md#flow-if-init)判断。
  - 返回 `&T`、`&const T` 或静态确定非空的切片时，若引用的对象或切片的元素存储直接来自本次[返回清理](04-calls-and-lifecycle.md#drop-order)会结束寿命的拥有槽，报编译错误。包括局部对象、按值形参（含按值 `self`）、临时对象及其内联子对象。语义检查须指出返回点与来源声明或临时对象产生处。
  - 槽内的非引用字段、基类子对象、非引用元组分量和定长数组元素属于内联投影。借用调用方对象及其投影或静态存储不触发上述返回诊断。按值返回切片时，局部切片描述符的寿命不决定底层存储的寿命。返回对该描述符本身的引用时，检查引用目标的寿命，即使切片为空。
  - 检查保存、直接写入和返回的直接来源时，遇到 [`IfExpr`](05-expressions-and-flow.md#branch-result-type) 就递归检查各非发散分支，保留作用在整体结果上的绑定、转换和内联投影。切片是否静态非空按分支判定。在各自的语句、初始化项或返回清理边界检查每一分支，任一分支触发对应诊断即报编译错误。例如将 `if (c) [1][..] else a[0..0]` 保存为切片时，即使 `a` 长期存活，也要拒绝借用临时数组的分支。
  - 检查时忽略括号，取 `ComptimeIfExpr` 的命中分支，不沿中间借用绑定、间接指针或返回借用的调用追溯来源。[数组转切片](02-types-and-conversions.md#conv-implicit-view-ptr)按数组长度判定，包括用 [`cast`](02-types-and-conversions.md#conv-cast) 显式执行该转换的情形。[范围下标](05-expressions-and-flow.md#op-indexing-slicing)仅在定型时已知范围且结果在界、长度大于零时触发此诊断，不依赖运行期常量折叠。借用失效后的访问见 [`escape-ub-contract`](#escape-ub-contract)。
  - 例如 `const r: &const slice[i32] = [1, 2];`、`const t = [1, 2][..];` 和 `if (const s: slice[i32] = [1], n = s[0]; n > 0) {}` 均在初始化切片时报编译错误。直接绑定 `const r: &const array[i32, 2] = [1, 2];` 仍延长数组寿命。

```ink
func inspect(xs: slice[i32]) -> void { _ = xs; }
func slices() -> slice[i32] {
    // var initial: slice[i32] = [1]; // 编译错误，初值借用语句末销毁的数组
    var s: slice[i32];
    // s = [1];                      // 编译错误，拆开声明和首次写入也一样
    const a: array[i32, 1] = [1];
    s = a;
    // s = [2];                      // 编译错误，更新已有切片
    // return [3];                   // 编译错误，返回的切片将悬垂
    // return a;                     // 编译错误，a 在本次返回时销毁
    // return a[..];                 // 编译错误，在界且非空
    // return if (false) a[..] else []; // 编译错误，首支的非空切片直接借用 a
    inspect(s);
    inspect([4]);                    // 调用期间数组仍存活
    for (x in [5][..]) { _ = x; }   // 源临时数组活到循环退出
    return [];                       // 空切片
}

func borrowCaller(a: &const array[i32, 1]) -> slice[i32] {
    const view: slice[i32] = a;
    return view;                     // 借用调用方的数组
}

func first(a: &const array[i32, 1]) -> &const i32 {
    // const local = a[0];
    // return local;                 // 编译错误，返回对局部对象的引用
    return a[0];                     // 借用调用方的数组元素
}

func selectRef(c: bool, a: &i32, b: &i32) -> &i32 {
    var x: i32 = 0;
    // return if (c) x else a;              // 编译错误，x 在返回时销毁
    // return if (false) x else a;          // 编译错误，普通条件不裁剪静态检查
    // return comptime if (false) x else a; // 合法，只检查 a
    return if (c) a else b;                 // 合法，两支均借用调用方对象
}
```

- **块内局部对象、缓冲区槽内对象与按值形参（含按值 `self`）**。在这些槽中直接构造或拷贝构造 `struct`、`class` 时，对象寿命从 [`init-complete`](04-calls-and-lifecycle.md#init-complete) 规定的完整对象就绪时刻开始。
  - 其余情形下，[待交付的拥有实参](04-calls-and-lifecycle.md#call-arg-syntax)从初始化完成时起存活。非协程函数或非协程 `lambda` 的按值形参从进入函数体时起持有交付的值。其他对象从初始化完成时开始其寿命。
  - 普通调用的按值形参存储保留到本次调用返回。协程声明的形参寿命和交接以 [`async-call`](11-coroutines-and-async.md#async-call) 为准。局部对象与按值形参正常退出时的清理顺序见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)，自动清理前的槽位恢复见 [`drop-rebuild`](04-calls-and-lifecycle.md#drop-rebuild)。
- **全局变量、运行期静态字段与已物化 `comptime const` 常量**。物化常量在所属静态存储有效期间存活。静态初始化的运行期对象从加载就绪时开始寿命，动态初始化的对象从初始化完成时开始寿命。寿命结束与清理见 [`basic-global-init`](01-basic-concepts.md#basic-global-init)，异常终止见 [`basic-program-entry`](01-basic-concepts.md#basic-program-entry)。
- **堆存储**。分配和释放决定存储的有效期。

**同槽重建与已有借用**

[移出](#mem-raii-move)或[显式析构](04-calls-and-lifecycle.md#drop-raii-aggregate)结束原对象的寿命。若原存储持续有效且各级宿主的寿命均未结束，可用原对象寿命结束前指向它的有效可变指针在 [`new[ptr]`](#mem-new-delete) 中定位待恢复的槽位，包括子对象槽。[联合体的非活跃字段](#mem-union-pod)另按其直接构造目标规则定位。定位槽位不访问原对象。

显式析构或[手动移出](#mem-raii-move)后，若根绑定已完成首次初始化且未标记为已移出，可为重建重新定位该绑定或其内联子对象的空槽，如 `&x`、`addrOf(obj.field)` 或 `&a[i]`。可先保存所得地址再构造。内联路径的所有外层宿主须仍存活，不能穿过已失效的引用、切片或指针去读取路径。取址仍须满足可写性、对齐和类型要求。非活跃的联合体字段仍限于[直接构造目标](#mem-union-pod)。未曾初始化的绑定、已移出的绑定及已结束寿命的宿主不因这项许可获得取址资格。

显式析构或手动移出后，旧借用与仅为定位空槽而取得的地址都不授予对新对象的访问权。使用 `new[p]` 返回的指针或在新对象就绪后重新借用。

[绑定移出](#mem-raii-move)后，只有原存储持续有效、同一完整对象槽按原具体类型重建且新对象已就绪，原先直接指向该槽的引用和指针才可再次访问槽内对象。搬空后到重新就绪前的访问后果见 [`escape-ub-contract`](#escape-ub-contract)、[`init-complete`](04-calls-and-lifecycle.md#init-complete) 和 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。已移出绑定本身的静态检查见 [`mem-raii-move`](#mem-raii-move)，绑定重建与手动清理见 [`mem-raii-assign`](#mem-raii-assign)。

重建不恢复对已销毁子对象（包括[联合体字段](#mem-union-pod)）的借用，也不恢复因[接口视图失效](06-oop-and-interfaces.md#iface-polymorphism)、容器重分配或存储释放而失效的借用。新对象的地址与旧地址相同也不例外。

交换引起的对象和借用变化见[槽位交换](../std/memory.md#槽位交换)。

### escape-ub-contract

**内存安全责任与未定义行为（UB）契约** `[DONE]`

**Ink 不保证内存安全**。开发者可直接使用原生指针、读取无标签 `union`、调用 FFI 或手动管理堆内存，须自行保证对象有效期和内存安全。

**移出后的别名检查**。同一函数内须跨基本块跟踪不可重绑的直接取址结果、引用及其可确定的内联子对象投影。在该范围内确定某次访问使用了[移出](#mem-raii-move)后仍失效的对象，报编译错误。仅凭可重绑指针的唯一到达定义、间接调用分析或动态下标推断才能额外证明的失效可发出增强告警，不据此扩大强制错误范围。检查包括右侧移出后经别名写回目标，以及在返回值取得后由 [`defer` 或待执行的析构](04-calls-and-lifecycle.md#drop-order)访问旧对象。诊断须指出借用来源、移出位置和失效访问。是否允许再次访问重建槽见 [`escape-lifetime`](#escape-lifetime)。无法静态确定的间接访问仍须遵守下列契约，编译期实际访问失效对象见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。

例如 `var x: i32 = 1; const r: &i32 = x; r = move(x);` 在写回时使用失效的引用，报编译错误。直接写整个绑定的 `x = move(x);` 见 [`mem-raii-assign`](#mem-raii-assign)。

- 普通赋值对借用的影响见 [`mem-raii-assign`](#mem-raii-assign)。经别名访问未就绪对象的后果见 [`init-complete`](04-calls-and-lifecycle.md#init-complete)，旧接口视图的有效性及失效后的访问后果见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)。
- **典型内存未定义行为（UB）清单**：
  1. **悬垂、未初始化或已搬空槽位访问**。经指针、引用、切片或引用捕获闭包在[借用有效期](#escape-lifetime)外访问对象，读取或按已有对象更新未初始化槽，在运行期全局或静态对象尚未完成[动态初始化](01-basic-concepts.md#basic-global-init)前或在退出逆序析构之后访问该对象，违反[联合体活跃字段的访问与清理要求](#mem-union-pod)，或违反[自动清理前的恢复要求](04-calls-and-lifecycle.md#drop-rebuild)。
  2. **非法取值、原地构造、析构或释放**。对未初始化槽位执行[手动移出](#mem-raii-move)或[析构](04-calls-and-lifecycle.md#drop-raii-aggregate)（含重复析构），对非配对来源地址执行 `delete`，或重复释放。违反 [`mem-new-delete`](#mem-new-delete) 的覆盖条件（含[重建绑定](#mem-raii-assign)时的覆盖）或 `new[ptr]`、`freeBuffer`、[`freeArray`](../std/memory.md#动态堆数组) 的其他执行要求也属 UB。
  3. **非法指针与越界访存**。解引用空指针（含[`->` 成员访问](05-expressions-and-flow.md#op-deref)）、伪造或未对齐的指针，或执行违反 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound) 的指针算术。
  4. **写入只读存储**。经可写别名写入只读静态存储或 [`const` 对象的只读部分](#place-const-value)，在运行期属 UB，在编译期求值时报编译错误。判定以写入时的实际目标为准，也适用于经 [`constCast`](02-types-and-conversions.md#conv-constcast) 去只读的指针。例如，`#[nonmovable]` 结构体在 `__init__` 中保存指向自身未标注 `#[mutable]` 的 `var` 字段的可写指针。[构造结果交付](04-calls-and-lifecycle.md#init-syntax-scope)给 `const` 绑定后，在[自动析构](04-calls-and-lifecycle.md#drop-raii-aggregate)开始前经该指针修改此字段就违反本条。
  5. **读出非法位型**。适用边界和判定条件见 [`layout-ffi-validity`](09-layout-and-ffi.md#layout-ffi-validity)。
  6. [跨线程数据竞争](01-basic-concepts.md#basic-memory-model)。

以下错误有确定性运行期陷阱。

- 整数除零见 [`arith-int-div-rem`](02-types-and-conversions.md#arith-int-div-rem)。
- 运行期负移位量见 [`arith-int-shift`](02-types-and-conversions.md#arith-int-shift)。
- 数组或切片越界见 [`op-indexing-slicing`](05-expressions-and-flow.md#op-indexing-slicing)。
- `fromRawParts(nullptr, len)` 且 `len > 0` 见 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)。
- `checkCast` 失败见 [`conv-checkcast`](02-types-and-conversions.md#conv-checkcast)。
- 普通调用通过空的单槽函数指针发起时，见 [`closure-fn-value`](04-calls-and-lifecycle.md#closure-fn-value)。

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
