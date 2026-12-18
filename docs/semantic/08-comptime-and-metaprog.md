# 08. `comptime` 求值、反射、`quote`、`@decorator` 与统一 `Attribute` `[DONE]`

本册规定哪些值仅能用于编译期、哪些值可物化到运行期，以及条件裁剪、模板展开、装饰器、属性和反射的检查与求值时机。

相关语法见[主文法](../Ink-grammar-Rules.bnf)和[预处理文法](../Ink-Preprocessor-Rules.bnf)。属性处理、资源配置与展开缓存见[架构契约](architecture.md)。

---

## 1. 纯编译期类型与跨期物化边界

### ct-only-types

**纯编译期类型清单与 `IsComptimeOnly` 传染** `[DONE]`

- **纯编译期类型封闭清单**：
  - `std.builtin` 提供的 `type`、`Code[Kind]`、编译期元枚举族与编译期反射/装饰器骨架及输出结构体族（完整清单见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)）；
  - **`comptime lambda` 匿名编译期闭包类型**（见 [`closure-type-anon`](04-calls-and-lifecycle.md#closure-type-anon)）；
  - **`retention = AttrRetention.Comptime`（默认）的 `AttributeDecl` 自动生成的元数据记录类型**；
  - 未定型编译期数字（编译器内部不可拼写类型 `comptime_int`、`comptime_float`，不进入 Prelude 命名空间）。
- **传染规则与编译期上下文边界**：
  - `struct` / `class` 的实例字段可以使用纯编译期类型，宿主随之成为 `IsComptimeOnly`。例如 `struct Meta { const t: type; }` 合法，`Meta` 只能在编译期使用。`static comptime const` 不影响宿主类型。
  - 该属性递归传播到依赖纯编译期类型的派生类、指针、引用、切片、数组（含零长数组）、元组、可空类型，以及参数或返回类型含纯编译期类型的 `FuncType`。
  - 纯编译期类型不得出现在运行期存储或运行期函数签名中。接口声明和实现的限制分别见 [`iface-class-ref-self`](06-oop-and-interfaces.md#iface-class-ref-self) 和 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)。
  - 满足以下任一条件的函数或闭包只在编译期可用，不生成运行期代码与链接符号。
    - 泛型函数或方法实例的签名（含接收者）涉及纯编译期类型，如 `slice[FieldInfo].len()`。
    - 非泛型方法定义在纯编译期类型的主定义内，包括静态方法、构造、拷贝构造、拷贝赋值与析构方法。
    - 在 `comptime func`、`decorator` 或 `comptime { ... }` 帧内构造的普通 `lambda` 的捕获或签名涉及纯编译期类型。
  - 如 `typeName[FieldInfo]() -> string` 的签名仅含运行期类型，且函数体仅在编译期子上下文使用该模板参数，仍可在运行期调用。

| 位置 | 持有纯编译期值的方式 |
| --- | --- |
| 模块顶层、静态字段 | 分别使用 `comptime const`、`static comptime const` |
| 普通运行期函数，包括 `comptime if / for` 展开产物 | 局部声明使用 `comptime const` 或 `comptime var`，循环头见 [`ct-for`](#ct-for) |
| `comptime func`、`decorator`、`comptime lambda`、仅编译期可用的函数实例及 `comptime { ... }` 的解释帧 | 普通局部 `var` / `const` 和普通循环均可使用 |

`retention = AttrRetention.Runtime` 生成的普通记录类型见 [`attr-runtime-tag`](#attr-runtime-tag)。

### ct-materialize

**跨期物化边界与 `comptime` 确定性求值约束** `[DONE]`

**编译期执行限制**

普通函数或方法（含泛型实例、构造、拷贝构造、拷贝赋值与析构方法）若在当前编译单元可见或已通过 `.inkmeta` 导出可求值的函数体，且没有 `#[linkImport]` 或外部 ABI，可参与编译期求值。读取运行期全局变量或静态字段的限制见 [`basic-global-init`](01-basic-concepts.md#basic-global-init)。以下限制只检查实际执行路径，适用于所有编译期求值，包括运行期全局静态初始化器。执行下列操作时报编译错误。

- 调用 `p.addr()`、`ptrAddr`、`ptrData`、`p.byteOffset`、`p.alignUp`、`(*T).fromAddr`、`ptrCast` 或 `constCast`。
- 对来自不同分配的指针做有序比较。来源包括局部槽位、堆分配和静态符号。
- 对 `comptime const` 提升出的只读副本指针做 `==` / `!=` 比较。`#[linkImport]` 符号也不能与另一个 `#[linkImport]` 符号或 `#[linkExport]` 符号判等。
- 解引用静态符号指针、读取或借用 `union` 非活跃字段、经 `ConstPlace` 修改 `#[mutable]` 字段。见 [`mem-union-pod`](03-memory-and-ownership.md#mem-union-pod) 和 [`place-const-value`](03-memory-and-ownership.md#place-const-value)。
- 调用 `#[linkImport]` 函数或读写 `#[linkImport]` 全局变量。

同一个有目标布局的静态对象可比较 `&g == &g`。两个不同的静态对象均有目标布局、由 Ink 定义且未标注 [`#[linkImport]`](09-layout-and-ffi.md#ffi-link-symbol) 时，可以比较 `&g1 != &g2`。

**局部与堆槽位**

解释器管理 `ComptimeHeap`，不调用用户的 `#[globalAllocator]`。允许创建、移动和析构 RAII 对象，使用配对的 `new` / `delete`、`std.builtin.allocBuffer` / `freeBuffer` 和 `std.core.allocArray` / `freeArray`。堆中可存放纯编译期类型。分配接口见 [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete)。

同帧局部指针和编译期堆指针允许类型化步进 `ptr.add(i)`、同源比较和合法解引用。纯编译期类型的寻址见 [`ct-slot-addressing`](#ct-slot-addressing)。解释器按槽位追踪 `ComptimeLocal` 和 `ComptimeHeap` 的初始化状态。直接访问和经指针或引用访问同一槽位时共用同一个初始化位。访问对象须存活、在界且类型匹配。越界、悬垂、读或搬移未初始化槽和重复释放均报编译错误。

| 操作 | 检查及状态变化 |
| --- | --- |
| `allocBuffer[T](cap)` | 分配 `cap` 个未初始化槽 |
| `new[ptr] T(...)` | 要求精确类型 `T`，构造后标记已初始化。只允许覆盖已初始化的平凡可析构对象 |
| [普通赋值](03-memory-and-ownership.md#mem-raii-assign)写入已初始化的目标 | 保留目标槽的初始化位。经基类视图[拷贝赋值](03-memory-and-ownership.md#mem-copy-assign)时，解释器在原槽内定位基类子对象 |
| `place.__deinit__()` | 按 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate) 确定析构对象，支持经 `*Base` / `*Interface` 多态析构。槽位未初始化时（含重复析构）报编译错误。析构完成后清除该槽的初始化位，平凡类型也一样 |
| `ptrTake(ptr)` | 要求精确类型 `T` 且已初始化。搬移后清除初始化位，平凡类型也一样 |
| `freeBuffer` | 空切片无操作。非空时要求完整的 `allocBuffer` 分配且没有仍需析构的已初始化槽，成功后标记已释放 |

静态符号不能用于 `ptrTake` 或 `freeBuffer`。处理[局部自动清理](04-calls-and-lifecycle.md#drop-order)时，若局部对象显式析构后一直未重建，报编译错误。

下例中 `x` 和 `*p` 表示同一槽位。单独启用任一注释行，或删去重建语句，都会在编译期求值时报错。

```ink
comptime {
    var x: i32 = 1;
    const p = &x;
    x.__deinit__();
    // _ = *p;              // 读取未初始化槽
    // (*p).__deinit__();   // 重复析构
    _ = new[&x] i32(2);     // 重建后可正常离开作用域
}
```

**基础模块方法的编译期执行**

执行[切片与字符串的 Ink 方法](02-types-and-conversions.md#type-builtin-representation)时，读取视图字段不访问其元素。切片保留原存储的来源、起点与当前长度，纯编译期元素按 [`ct-slot-addressing`](#ct-slot-addressing) 定位。借用元素时仍须检查实际槽位，见 [`op-index-unchecked`](05-expressions-and-flow.md#op-index-unchecked)。

字面量和编译期求得的字符串具有已知的只读字节序列。解释器可在其有效期内通过 `bytes()` 读取这些字节。这不允许解引用仅代表运行期地址的静态符号。物化时分别使用下文的字符串与切片规则，不将表示字段作为普通结构体成员递归物化。

```ink
comptime {
    const text = "界";
    const view = text.bytes();
    if (view.len() != 3 || view[0] != 0xE7) { compileError("unexpected UTF-8 view"); }
    if ("".bytes().asPtr() != null) { compileError("expected an empty slice"); }
}
```

**物化时机与泄漏检查**

编译期值仅在需要运行期表示时物化，包括运行期读取或取址、全局变量或静态字段初始化、运行期位置的 `comptime(expr)` 和运行期 Tag。每次独立求值（单个 `comptime const`、`comptime(expr)`、`comptime { ... }`、全局静态初始化器、装饰器或属性）按以下顺序完成。

1. 求出顶层表达式，按 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime) 保持语句级临时对象存活。
2. 如需物化，先检查静态类型，再按目标布局递归读取存活的内存，包括提升只读切片。
3. 按 [`drop-order`](04-calls-and-lifecycle.md#drop-order) 逆序析构其余未移出的临时对象。此次求值经 `new` 或 `allocBuffer` 分配的对象与缓冲区须已全部释放，否则报编译错误。跨语句的局部 `comptime var` 见 [`ct-var-scope`](#ct-var-scope)。

**结果槽与临时对象**。成功物化为运行期初值的顶层右值及其随结果一同物化的拥有子对象不参加第 3 步的编译期析构。每次实际初始化得到的运行期对象按[自身寿命](03-memory-and-ownership.md#escape-lifetime)清理，全局和静态字段的退出清理见 [`basic-program-entry`](01-basic-concepts.md#basic-program-entry)。物化不移出已有编译期绑定，也不取消临时宿主或切片底层容器的清理。

下例用编译期禁止执行的 `ptrAddr` 区分析构时机。

```ink
struct Guard {
    var id: i32;
    func __deinit__(&self) -> void { _ = ptrAddr(&self.id); }
}

func materializeGuard() -> void {
    var g = comptime(Guard(id = 1));       // 整个 Guard 是结果，运行期离开作用域时析构
    // var n = comptime(Guard(id = 1).id); // 仅 i32 是结果，编译期析构临时 Guard 时调用 ptrAddr，报编译错误
}
```

**类型与实际值**

纯编译期类型（见 [`ct-only-types`](#ct-only-types)）、引用（含接口引用）及递归包含引用的复合或可空类型一律禁止物化，即使值为空。`comptime const` 与内联 `comptime(expr)` 的内部可变性限制见 [`place-const-value`](03-memory-and-ownership.md#place-const-value)。通过类型检查后按实际值判断。

| 类型 | 物化条件与结果 |
| --- | --- |
| 运行期基础标量 | 直接物化 |
| `string` | 按 [`type-string`](02-types-and-conversions.md#type-string) 的物化串规则处理，设置 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi) 规定的只读标志 |
| `func`、`func_ptr` | 目标须满足[函数值转换](02-types-and-conversions.md#conv-implicit-callable)条件、有运行期入口且无捕获。将[函数指针槽](09-layout-and-ffi.md#layout-pointer-abi)重定位到相应入口，双槽 `func` 的环境槽写入 `null` |
| `RuntimeTypeInfo` | [`runtimeTypeInfo(T)`](#reflect-runtime) 返回的不可变句柄可存入静态表，判等见 [`reflect-identity`](#reflect-identity) |
| 原生指针、切片 | 按下文的来源与提升规则判断 |
| `?T` | 外层 `null` 直接生成静态空表示，无需检查 `T` 的非空值。非空则递归检查内层值 |
| `enum` | 按 [`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag) 物化判别值 |
| `array`、`tuple`、`struct`、`class`、`union` | 递归检查所有元素与实例字段，`union` 只检查活跃字段。`class` 的 `vptr` 重定位到对应静态虚表 |

具体表示见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)。按值读取物化的 `comptime const` 遵循 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy)。

- 复合值递归包含不可隐式拷贝成员时，禁止整体按值读取。仍可只读借用、读取可拷贝字段或调用 `&const self` 方法。
- 直接读取已物化 `comptime const` 的无捕获双槽 `func` 时，每次生成新的 `{sym_addr, null}` 副本。此例外包括单独读取其中的函数成员，不赋予宿主或外层复合类型拷贝能力，也不适用于普通运行期 `const`。
- 可拷贝成员的用户 `__copy__` 在运行期执行。物化至只读静态存储的 `comptime const` 实例在进程退出时不执行 `__deinit__`。

**原生指针的静态重定位**

非空原生指针只能引用静态符号。指向编译期堆、解释帧局部绑定或临时对象的指针禁止物化。以下规则也适用于向上转型后的接口指针。

- 运行期全局 `const`、`static const`、`#[linkImport] const` 和可物化的 `comptime const` / `static comptime const` 仅能生成 `*const T` 或 `*const Interface`。
- 运行期全局 `var`、`static var` 和 `#[linkImport] var` 还可生成 `*T` 或 `*Interface`。

允许实例字段或常量下标的数组、元组元素产生静态子偏移，但须遵守 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound) 和 [`layout-packed`](09-layout-and-ffi.md#layout-packed)。出处标记和重定位见 [`arch-sema-comptime`](architecture.md#arch-sema-comptime)。

**切片提升**

空切片按[规范表示](09-layout-and-ffi.md#layout-pointer-abi)物化。`mut_slice[T]` 仅允许空值，例如空的全局 `List[i32]` 可以含有空缓冲区。非空 `slice[T]` 按来源处理。

| 底层存储 | 处理方式 |
| --- | --- |
| 字面量、`readFileBytes`、已提升的只读常量，或由 Ink 定义、未标注 `#[linkImport]` 且无内部可变性及用户析构的运行期 `const` / `static const` 数组 | 复用只读符号和子偏移 |
| 运行期 `var` / `static var` 或 `#[linkImport]` 全局符号 | 禁止提升 |
| 当前求值帧的局部内存或编译期堆 | 必须存活、在界且全部 `len` 个槽均已初始化。顶层物化时自动提升，也可在容器析构前显式调用 `std.builtin.promoteSlice[T](s: slice[T]) -> slice[T]` 深拷贝 |

- 运行期元素类型不得含引用、内部可变性或直接或间接的用户 `__deinit__`。每个元素须可物化，结果进入静态只读存储。内置 `string` 与无捕获 Ink 函数值均可提升。
- 对不含引用和用户 `__deinit__` 的纯编译期元素，`promoteSlice` 将副本放入编译器托管的编译期只读区。该区不占局部 `ComptimeHeap`，无需手动释放，结果不能物化到运行期。这允许从局部 `List[Code[...]]` 返回 `slice[Code[...]]`。
- 切片提升须支持共享子切片和有环的切片图。例如对 `struct State { var edges: slice[State]; }`，一个节点可以出现在自己的 `edges` 中。去重与符号预留见 [`arch-sema-comptime`](architecture.md#arch-sema-comptime)。

以下示例假定已导入提供 `push` 和 `asSlice` 的 `List`，`onHome` 与 `onHealth` 均为 `func() -> void`。`RuntimeRoutes` 先以空列表物化为零值，可在 [`#[init]`](01-basic-concepts.md#basic-init-hook) 中填充。`StaticRoutes` 在临时列表析构前自动提升，静态数据的发射见 [`arch-sema-hir-hooks`](architecture.md#arch-sema-hir-hooks)。

```ink
struct Route {
    public const path: string;
    public const handler: func() -> void;
}

func buildRoutes() -> List[Route] {
    var list = List[Route]();
    list.push(Route(path = "/home", handler = onHome));
    list.push(Route(path = "/health", handler = onHealth));
    return move(list);
}

var RuntimeRoutes: List[Route] = List[Route]();
const StaticRoutes: slice[Route] = comptime(buildRoutes().asSlice());
comptime const Home: Route = Route(path = "/home", handler = onHome);
```

| 普通函数体中的独立语句 | 结果 |
| --- | --- |
| `var f = Home.handler;` | 可单独重读无捕获函数成员 |
| `var r = Home;` | 编译错误，`Route` 不可整体拷贝 |
| `var routes = StaticRoutes;` | 只拷贝切片 |
| `StaticRoutes[0].handler();` | 可借用函数值调用 |
| `var h = StaticRoutes[0].handler;` | 编译错误，普通运行期切片元素不适用重读例外 |

下例在返回前分别提升两个切片。局部列表随函数返回而析构，`const GlobalLexer: LexerTables = buildLexer();` 仍可物化。

```ink
struct LexerTables {
    public const states: slice[u32];
    public const transitions: slice[u32];
}

comptime func buildLexer() -> LexerTables {
    var states = List[u32]();
    var trans = List[u32]();
    states.push(0);
    trans.push(1);
    return LexerTables(states = promoteSlice(states.asSlice()), transitions = promoteSlice(trans.asSlice()));
}
```

#### ct-slot-addressing

**纯编译期类型的槽位寻址**

[`ct-only-types`](#ct-only-types) 中的纯编译期类型没有目标 ABI 布局，其尺寸和对齐在 [`meta-reflect-comptime`](#meta-reflect-comptime) 中均为 `null`。有目标布局的元素即使在编译期求值也沿用 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound) 的字节寻址规则。

以下规则在编译期求值时检查，只检查实际执行的路径。违反任一要求均报编译错误。

- **位置**。按分配来源、子对象路径和元素下标确定逻辑槽位。数组、缓冲区和提升后的只读序列各有自己的下标范围，单个对象按长度为 1 的序列处理。字段和嵌套数组通过路径区分。非空切片保留底层序列和起始下标。
- **容量**。`allocBuffer[T](cap)` 和 `fromRawParts(ptr, len)` 分别按槽数检查 `cap` 和 `len`，不得超过目标 `isize.MAX`。不检查字节对齐。编译期堆的总量限制见 [`ct-limits-io`](#ct-limits-io)。
- **步进与比较**。设指针当前下标为 `i`，底层序列长度为 `n`。`p.add(delta)` 保留来源和路径，按数学整数计算 `i + delta`，结果须在 `[0, n]` 内。下标 `n` 可用于比较和反向步进，禁止解引用或原地构造。在 [`ct-materialize`](#ct-materialize) 允许比较的前提下，指针按位置判等，顺序比较仅限同一序列，按下标排序。
- **初始化**。`asMutPtr()` 和 `add` 可定位未初始化槽。`fromRawParts` 从下标 `i` 构造非空切片时，要求元素类型匹配、`len <= n - i` 且区间 `[i, i + len)` 内的槽均已初始化，`n` 为该存活序列的长度。其余操作按 [`ct-materialize`](#ct-materialize) 检查。

下例只构造并移出第二个槽中的值。单独启用任一注释行都会在编译期求值时报错。

```ink
comptime {
    const buf = allocBuffer[type](2);
    const p = buf.asMutPtr() orelse compileError("missing buffer");
    const end = p.add(2);
    const last = end.add(-1);
    _ = new[last] type(i32);
    // _ = *p;                                // 首槽未初始化
    // _ = slice[type].fromRawParts(p, 2);    // 区间含未初始化槽
    // _ = new[end] type(u8);                 // 错误：尾后位置没有槽
    // _ = p.add(3);                          // 错误：步进越界
    if (ptrTake(p.add(1)) != i32) {
        compileError("unexpected type");
    }
    freeBuffer(buf);
}
```

### ct-var-scope

**编译期绑定的作用域、初始化与跨期可变性** `[DONE]`

模块顶层的 `comptime const` 以及类型定义体和 `extend` 中的 `static comptime const` 必须在声明处显式提供初始化器。缺少初始化器时，在[声明上下文检查](01-basic-concepts.md#basic-decl-context)期间报编译错误，无须等到引用该常量。[两阶段检查](07-generics.md#gen-two-phase)将初始化器是否存在视为非依赖项，即使初值的求值依赖模板参数。

例如，`template[T: type] struct S { static comptime const N: T; }` 在模板定义点报错。若改为 `template[B: bool] struct S { comptime if (B) ${ static comptime const N: i32; } }`，则 `S[false]` 合法，实例化 `S[true]` 时才报缺少初始化器。

`comptime var` 仅限函数或块的局部作用域，以及 [`ct-for`](#ct-for) 的编译期循环头。每个独立求值帧单独持有状态。模块顶层的 `comptime var` 以及类型定义体和 `extend` 中的 `static comptime var` 均在声明位置检查时报编译错误。

- 非引用局部 `comptime var` / `comptime const` 可延迟初始化，在直接展开流中按 [`mem-raii-assign`](03-memory-and-ownership.md#mem-raii-assign) 检查。`comptime const` 至多初始化一次。局部引用见 [`place-const-ref-view`](03-memory-and-ownership.md#place-const-ref-view)。
- **原槽访问**。只有在声明所在的直接展开流中执行的操作才能修改非引用 `comptime var` 的原槽，包括嵌套的 `comptime if / for` 和同层 [`comptime { ... }`](#ct-eval-forms) 中的展开期操作。对原槽的赋值在展开期执行，右侧须能在展开期求值。修改包括写入、[移出或交换](03-memory-and-ownership.md#mem-raii-move)。取可变地址、绑定 `&T` 和调用 `&self` 方法也须有修改权限。
- **普通控制流边界**。在普通条件、`switch`、普通循环、`defer` 和闭包中，对可见的外层 `comptime var` 仅允许只读访问。该限制同样适用于编译期解释帧。嵌套 `comptime { ... }` 不恢复修改权限。违反权限在语义检查时报编译错误。解释执行时随普通控制流修改的状态应使用普通 `var`。
- **运行期读取**。按 [`ct-materialize`](#ct-materialize) 物化为只读常量。`comptime var` 取当前语句展开时的快照，之后的修改不影响此前语句。快照不提供原槽的修改权限。所属词法块展开结束并完成析构后检查堆泄漏。

先按 [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin) 确定使用点可见的绑定（含局部函数的查找边界），再按上述权限和 [`place-category`](03-memory-and-ownership.md#place-category) 确定地点分类并参与[重载决议](04-calls-and-lifecycle.md#call-overload-viable)。

```ink
func snapshot(cond: bool) -> i32 {
    comptime var x: i32 = 10;
    var a = x;                         // 运行期取得 10
    // var b = move(x);                // 编译错误，不能移出运行期快照
    if (cond) {
        comptime {
            const y = x;               // 展开时可读取外层 x
            // var z = move(x);        // 编译错误，跨越普通 if 移出外层 x
        }
    }
    comptime { x = 20; }
    var b = x;                         // 运行期取得 20
    comptime { var last = move(x); }   // 同层可以移出原槽，不影响 a 和 b
    return a + b;
}
```

---

## 2. 编译期特殊原语（Special Forms）

符号归属与消歧见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)。

### ct-typeof

**`typeof(expr)` 编译器特殊原语边界与不求值语义** `[DONE]`

`typeof(expr)` 只允许直接调用且必须传入一个位置实参，禁止命名实参和包展开。被遮蔽时使用 `std.builtin.typeof(expr)`。该原语不能赋值、传递、取地址或间接调用。

**值位置只做静态检查**。可以使用运行期变量和调用。`typeof` 本身不改变[调用点的阶段](#ct-eval-forms)，嵌套的 `comptime(e)` 仍按编译期上下文检查 `e`。运算数、指针解引用、下标访问、`forward(x)`、`forward(args)...` 和值位置的 `comptime(e)` 均不执行。因此不会移动 `OwnedRvalue`、触发 IO 或产生执行期的越界和除零错误。`typeof(comptime(typeInfo(T)))` 得到 `TypeInfo`，不执行外层 `comptime(...)`。

`SubscriptOrGenericArgs` 的含义由名称绑定和类型解析确定。[数组和切片下标](05-expressions-and-flow.md#op-indexing-slicing)以及[自定义下标](05-expressions-and-flow.md#op-index-protocol)的实参处于值位置。

为确定类型或展开 AST，仍须对下列部分求值。依赖模板参数的部分按 [`gen-two-phase`](07-generics.md#gen-two-phase) 推迟至实例化。求值不得修改外层 `comptime var`，见 [`ct-var-scope`](#ct-var-scope)。

| 位置 | 必须求值或展开的部分 |
| --- | --- |
| `ComptimeIfExpr` | 求值条件，检查命中分支但不求其值，跳过未命中分支 |
| `ParenType`、解析为泛型实参的 `GenericArgs`、[采用的默认模板实参](07-generics.md#gen-deduction)与候选 `where` | 计算类型、实参与约束 |
| `[v; N]`、[元组下标](05-expressions-and-flow.md#op-indexing-slicing) `t[idx]` / `t?.[idx]`、[参数包下标](07-generics.md#gen-packs-and-value-params) `args...[i]` / `Ts...[i]` | 计算长度和下标 |
| `quote[KindExpr]` | 仅求值 `KindExpr`，跳过模板体中的值位插值 |
| `LambdaExpr` | 展开确定返回类型所需的 `comptime if / for` |
| `$#(name)`、`obj.$#(name)`、表达式位 `$(codeExpr)` | 求值动态名称或代码片段 |

**结果为编译期的 `type` 值**。在类型位置按 `ParenType` 写成 `(typeof(expr))`。

- 左值（包括引用绑定、字段、形参）去除地点和引用外壳，得到静态值类型 `T`。
- 纯未定型数字按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型为 `i64` / `f64`。纯 `comptime_int` 需计算精确值，超出 `i64` 范围或整除零报错。
- 类型名和类型表达式得到 `type`。静态类型为 `void` 时得到 `void`，用途见 [`type-void`](02-types-and-conversions.md#type-void)。
- 无唯一静态类型时报错，包括未消歧重载、未实例化泛型函数、无运行期函数值的 `comptime func` 名和孤立的 `null`。

下表假定普通函数的形参为 `a: array[i32, 4]`、`t: tuple[i32, bool]` 和 `i: usize`，另有 `template[N: usize] struct F {}`。

| 写法 | 检查结果 |
| --- | --- |
| `typeof(a[i])` | 得到 `i32`。检查 `i` 的类型，无须读取它的值或访问数组 |
| `typeof(a[-1])` | 编译错误，`-1` 无法定型为 `usize` |
| `typeof(t[i])` | 编译错误，选择元组分量需要 `i` 的编译期值。`typeof(t[0])` 得到 `i32` |
| `typeof(F[i])` | 编译错误，绑定模板值参数 `N` 需要 `i` 的编译期值。`typeof(F[0])` 得到 `type` |

**返回类型中的形参可见性**

函数、方法（含 `extend`）、局部函数、`comptime func` 和 Lambda 在返回类型的 `(typeof(expr))` 中，可引用同签名内类型已知的形参（含 `self`）。形参类型可由显式标注或期望 `FuncType` 提供，未定型的 Lambda 形参不可引用。

这些形参仅可用于不求值的位置或内层 `typeof(param)`。签名检查时不得读取本次调用的形参值。接口方法还须遵守 [`Self` 的作用域](01-basic-concepts.md#basic-contextual-self)与[返回类型对接收者的依赖限制](06-oop-and-interfaces.md#iface-class-ref-self)。

假设 `a: T` 和 `b: U` 是泛型函数的形参。若 `a + b` 合法，返回类型可写作 `(typeof(a + b))`。写作 `(typeof(comptime if (typeof(a) == i32) a else b))` 时，条件只查静态类型，选中的分支不求值。换成 `(typeof(comptime if (x > 0) x else 0))`，其中 `x: i32` 是普通函数或 `comptime func` 的形参，签名检查会因条件读取了 `x` 的值而报错。

下表假定 `sideEffect()` 是返回 `i32` 的普通函数，`p: *i32` 是形参，且已声明 `comptime const UseInt: bool = true;`。

| 写法 | 检查结果 |
| --- | --- |
| `var x: (typeof(sideEffect())) = 0;`、`var y: (typeof(*p)) = 0;` | 均为 `i32`，不调用函数或解引用指针 |
| `var z: (typeof(comptime if (UseInt) sideEffect() else missing())) = 0;` | 求值 `UseInt`，跳过 `missing()`，不执行 `sideEffect()` |
| `var w: (typeof([sideEffect(); 2 + 3])) = [0; 5];` | 求得数组长度 `5`，不执行 `sideEffect()` |
| `var c: (typeof(comptime(readFile("a.txt")))) = null;` | `c` 的类型为 `?string`，不执行 [`readFile`](#ct-limits-io) |
| `const f = typeof;`、`const fp = &typeof;` | 编译错误，分别试图将特殊原语用作函数值和取地址 |

---

## 3. 编译期控制流

### ct-expansion-constant

**展开期常量的判定** `[DONE]`

展开期常量只依赖当前展开点可用的值。按表达式的取值依赖判定资格，实际求值遵循 [`ct-materialize`](#ct-materialize)。在要求展开期常量的位置使用不满足条件的表达式，报编译错误。

- 字面量、`enum` 变体、模板实参、`comptime const`、[当前展开帧的 `comptime var`](#ct-var-scope)、[外层 `comptime for` 路径 A 的绑定](#ct-for)、`comptime(expr)` 和[编译期查询](01-basic-concepts.md#basic-prelude-reserved)结果（如 `typeInfo(T).fields`）均可提供展开期值。
- 对内置运算、投影、数组、元组和范围，递归检查取值所需的操作数、分量、端点及展开项。只查询类型和跳过的分支分别按 [`ct-typeof`](#ct-typeof) 和 [`ct-eval-forms`](#ct-eval-forms) 处理。
- 执行期包括运行期和编译期解释执行。展开期常量不能读取外围执行帧的形参值或普通局部值，即使外围是 `comptime func` 或 `decorator`。也不能读取[运行期全局变量与静态字段](01-basic-concepts.md#basic-global-init)的值。`const` 修饰和[常量折叠](02-types-and-conversions.md#arith-comptime-vs-fold)都不改变这些限制。
- 调用须满足[所在位置的求值权限](#ct-eval-forms)，接收者和实参的取值只能依赖展开期值。被调函数可在本次求值创建的解释帧中使用自己的形参和普通局部值。

### ct-eval-forms

**调用的求值阶段、`comptime(expr)`、`comptime { ... }` 与 `comptime if`** `[DONE]`

**调用点的阶段**。`comptime func` 和 [`ct-only-types`](#ct-only-types) 中仅编译期可用的函数实例、方法与闭包只能在已有的编译期求值上下文中调用。此限制也适用于构造器和协议脱糖后的调用。即使实参都是常量且结果可物化，运行期位置也不会隐式插入 `comptime(...)`。

- `comptime const` 初始化器、`comptime if` 条件和[全局及静态字段的初值](01-basic-concepts.md#basic-global-init)等位置可直接调用，沿用各自的求值权限。循环源的判定见 [`ct-for`](#ct-for)。`comptime if` 命中分支和 `comptime for` 展开的循环体沿用外围的求值阶段。
- 在[编译期解释帧](#ct-only-types)中直接调用时，实参可读取本次调用的形参和普通局部值。可生成运行期代码的普通函数即使参与[编译期求值](#ct-materialize)，其函数体内各调用点的阶段也不随调用者改变。
- `typeof` 值位置的静态检查和不求值规则见 [`ct-typeof`](#ct-typeof)。[特殊原语](01-basic-concepts.md#basic-prelude-reserved)按各自的规则检查调用位置，如 [`compileError` 和 `compileWarning`](#ct-limits-io)。

**显式编译期求值与展开**

- **`comptime(expr)`（`ComptimeExpr`）**：
  - 在展开期独立求值 `expr`，取值依赖须满足 [`ct-expansion-constant`](#ct-expansion-constant)，允许其静态类型为 `void`。仅当自身位于活跃分支时求值，未命中的 `comptime if` 分支和 [`typeof(...)` 值位置](#ct-typeof)不触发求值。
  - **双向期望类型下推**：将外层上下文期望类型下推至 `expr`（若处于纯未定型数字运算上下文，保留 `comptime_int` / `comptime_float` 至外层定型边界）；表达式结果地点分类恒为 **`Rvalue`**；
  - 若出现在运行期位置，求值结果须满足 [`ct-materialize`](#ct-materialize) 物化条件。
- **语句级 `comptime { ... }`（`ComptimeBlock`）**每次展开到该语句时先检查块体，检查通过后立即在编译期执行一次。例如一个模板实例中的 [`comptime for`](#ct-for) 实际展开三轮，每轮都展开到该块，则执行三次。模板定义点的检查见 [`gen-two-phase`](07-generics.md#gen-two-phase)。未命中的 `comptime if` 分支及展开期跳转跳过的部分不执行。
  - 外层普通 `if`（含 `if (false)`）、`switch` 和普通循环不裁剪展开。块的执行与外围函数的调用次数、执行期分支选择和循环次数无关，包括外围函数由编译期解释器调用的情形。读取外层值须满足 [`ct-expansion-constant`](#ct-expansion-constant)，访问外层 `comptime var` 的权限见 [`ct-var-scope`](#ct-var-scope)。
  - 块内普通语句按解释器实际执行的路径求值。禁止用 `return` 离开外层函数。执行 `compileError(...)` 的效果见 [`ct-limits-io`](#ct-limits-io)，静态发散判定见 [`flow-noreturn`](05-expressions-and-flow.md#flow-noreturn)。
- **声明级 `comptime { ... }`**（模块顶层、复合类型体、`extend` 块、接口体）不向作用域产出新声明，按 [`meta-expand-order`](#meta-expand-order) 在静态校验期执行，用于跨字段静态断言（如 `comptime { if (typeInfo(Self).size != 8) { compileError("bad layout"); } }`）。
- **`comptime if (cond) ... elif (cond2) ... else ...`**：
  - 条件表达式 `cond` 必须是 `bool` 类型的[展开期常量](#ct-expansion-constant)。
  - **顺序短路**。按顺序求值条件，首次命中后跳过剩余条件和分支体的语义检查与代码生成。模板定义点已执行的检查见 [`gen-two-phase`](07-generics.md#gen-two-phase)。
  - **`ComptimeIfExpr`**。外层期望类型可下推至唯一命中分支。结果保留该分支的地点分类，见 [`place-category`](03-memory-and-ownership.md#place-category)。命中分支为可变左值时，结果可作赋值目标或绑定 `&T`。例如，若 `a`、`b` 均为 `i32` 类型的局部 `var`，则 `(comptime if (true) a else b) = 1;` 将 `1` 写入 `a`，`&(comptime if (true) a else b)` 取得 `a` 的地址。

```ink
comptime func inc(x: i32) -> i32 { return x + 1; }

comptime func addTwo(x: i32) -> i32 {
    // return comptime(inc(inc(x)));  // 编译错误，展开时不能读取 x 的值
    return inc(inc(x));               // 解释执行时可读取 x
}

func answer() -> i32 {
    // return addTwo(40);             // 编译错误，运行期位置没有可行候选
    return comptime(addTwo(40));      // 42
}
```

下例在展开函数体时只触发第一处 [`compileWarning`](#ct-limits-io)。

```ink
func checkExpansion() -> void {
    if (false) { comptime { compileWarning("outer"); } }           // 外层普通条件不跳过块的展开
    comptime { if (false) { compileWarning("inner"); } }           // 执行块，解释器跳过调用
    comptime if (false) { comptime { compileWarning("skipped"); } } // 未命中，整个块不参与展开
}
```

### ct-for

**`comptime for` 编译期循环展开、步进顺序与控制流边界** `[DONE]`

`comptime for` 在展开期确定轮数、检查各轮类型并生成代码。初始化、条件判定、取项、当轮展开和步进均计入 [`ct-limits-io`](#ct-limits-io) 的步数限制。

| 位置 | 文法入口 | 允许的循环体 |
| --- | --- | --- |
| 语句 | `ComptimeForStmt`，可经 `LabeledStmt` 带标签 | 普通 `Block` 或平铺体 |
| 顶层、类型或 `extend` 成员、接口成员 | `ComptimeTopLevelFor`、`ComptimeMemberFor`、`ComptimeInterfaceFor`，均可带标签 | 仅平铺体 |

**`ForInHeader` 按迭代源选择展开方式**

1. 显式按值标注对内置透明字面量源按 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in) 下推期望元素类型，例如 `comptime for (i: i32 in 0..4)` 推出 `Range[i32]`。
2. 根据源的静态依赖选择路径。类型包、模板值包和[展开期常量](#ct-expansion-constant)走 A。其余源仅在满足 B 的条件时走 B，否则报编译错误。绑定修饰符不参与选路，选定后求值、取项或绑定失败均报编译错误，不回退。
   - 路径 A 的迭代源可直接调用 `comptime func`。选路时，普通函数调用的结果须显式写成 `comptime(fn())` 才能作为展开期值，不试执行普通函数来选路。
   - 路径 B 的调用按[外围执行阶段](#ct-eval-forms)检查。显式要求展开期求值的表达式若依赖执行期值，直接报错，不能改走 B。
3. 两条路径的引用绑定都只允许单个 `BindingName`，禁止 `var` 和解构。只读形式为 `&const x`、`x: &const T` 或 `const x: &const T`，按 [`call-param-const-ref`](04-calls-and-lifecycle.md#call-param-const-ref) 直接绑定，显式目标类型须精确匹配或允许向上绑定。按值加载和引用绑定的对齐要求见 [`layout-packed`](09-layout-and-ffi.md#layout-packed)。

**路径 A 在展开期取值，适用于全部位置。**

类型包 `Ts` 和模板值包 `Ns` 按包顺序取项。其他源在编译期求值一次，源临时对象存活至循环展开结束。元组按分量顺序取项。定长数组、编译期 `slice[T]` 和其他按值可迭代对象按下表选取迭代器，构造一次，逐轮调用 `__next__()` 直到返回 `null` 或提前终止展开。

| 绑定 | 取项与当轮语义 |
| --- | --- |
| 按值，含元组解构 | 需要迭代器时调用 `__iter__()`，按 [`mem-nullable-extract`](03-memory-and-ownership.md#mem-nullable-extract) 从 `__next__()` 的非空返回值取项。各轮独立快照，省略修饰符或写 `const` 得到 `comptime const`。写 `var` 得到当轮局部 `comptime var`，修改限于[直接展开流](#ct-var-scope) |
| 只读引用 | 直接借用包元素或元组分量。数组和切片通过 `__iter_ref__()` 借用元素，不要求元素可拷贝。其他按值迭代器仍用 `__iter__()`，借用本轮解包后的结果槽，保留到当轮展开结束 |
| 可写引用（含 `&x` 和 `x: &T`） | 编译错误，源为 `comptime var` 或循环为零轮也一样 |

只读引用绑定不拷贝或移出元素。直接借用源元素时，`x` 每次从原槽读取当前值。赋值对借用的影响见 [`mem-raii-assign`](03-memory-and-ownership.md#mem-raii-assign)。可在当轮用 `x` 的值求解 `comptime if` 或[值泛型实参](07-generics.md#gen-packs-and-value-params)。离开当轮（含展开期跳转）时借用结束，按 [`drop-order`](04-calls-and-lifecycle.md#drop-order) 清理当轮临时结果。

按值读取借用的元素仍须满足 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy)。生成运行期代码时，按各语句展开时读取的值执行 [`ct-materialize`](#ct-materialize)，不能保留该编译期引用或临时槽地址。

**路径 B 按位置展开，仅用于语句。**

源的长度与各元素类型在展开期已知，但值未知。仅接受函数、方法、Lambda 的值形参包、闭包捕获值包、元组和定长数组。其他非展开期常量源（如切片和自定义容器）应使用普通 `for-in`。函数内的 `comptime { ... }` 不得借此遍历外层函数形参包或非展开期局部对象。

生成各轮代码前，先对整个源检查引用绑定，即使数组长度 `N == 0` 也要检查。

| 源 | 准备和取项 | 引用限制 |
| --- | --- | --- |
| 值形参包或捕获包 | 不整体求值或拷贝。共 `packLen(pack)` 轮，第 `i` 轮访问 `pack...[i]` | 见下方包约束 |
| `array[T, N]` | 按下标取项 | 可变引用要求源为 `MutablePlace` |
| 元组 | 按分量取项 | 值分量同数组。引用分量按自身 `&U` / `&const U` 判定，见 [`place-const-ref-view`](03-memory-and-ownership.md#place-const-ref-view) |

数组和元组均求值一次，即使为空也保留求值的副作用。左值保留原槽位和地点分类。右值物化到临时槽，整组轮次及其块清理结束后析构。元组中的 `&U` 分量即使经只读或右值元组访问，也可绑定 `&x`。

包的可变引用要求**每个元素都可写**。值形参可为按值、可变引用或全部实例化为 `MutRef` 的 `forward` 包。捕获只允许可变引用包。只读引用形参包和不可变捕获包即使为空也不允许可变引用。逐项保留 `forward` 模式时使用经典计数循环与 `forward(args...[i])`，见 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward)。

| 绑定 | 当轮语义 |
| --- | --- |
| `x`、`const x`、`var x`，含元组解构 | 按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 拷贝到独立局部槽，只有 `var` 可写。允许按标注做隐式转换，见 [`conv-implicit`](02-types-and-conversions.md#conv-implicit)。修改副本不回写源 |
| 只读引用 | 直接借用执行期元素，保留其槽位 |
| `&x`、`x: &T`、`const x: &T` | 可变别名，按 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref) 检查，修改直接写入源 |

每轮独立执行重载决议和模板实例化，可查询 `typeof(x)`，不能把 `x` 的值用于 `comptime if` 或值泛型实参。`comptime func` 也遵守这一边界，其解释帧可用普通 `if` 读取 `x`，并可持有纯编译期类型，见 [`ct-only-types`](#ct-only-types)。

**`ForClassicHeader` 的展开次序**

1. 建立循环头作用域。`ForClassicInit` 只执行一次。`VarDecl` 的 `var` / `const` 隐式为编译期绑定，禁止引用标注。`SimpleStmtList` 由左至右求值，空初始化不执行操作。
2. 每轮前求值 `bool` 条件，省略时视为 `true`。为假时结束，不执行当轮体或步进。
3. 将头部声明的各变量拷贝为当轮只读 `comptime const` 快照，供编译期表达式、声明拼接、运行期代码和闭包使用。头部 `var` 须可隐式拷贝，循环体不能经快照改写计数器。
4. 检查并展开当轮体。按 [`gen-two-phase`](07-generics.md#gen-two-phase) 仅检查实际展开的轮次，零轮时跳过循环体语义检查。
5. 正常完成或收到本循环的 `comptime continue` 后，回到头部作用域，由左至右执行步进，再转到第 2 步。省略步进时直接判定条件。

**作用域与控制流**

- 普通 `Block` 每轮独立，离开时按 [`drop-order`](04-calls-and-lifecycle.md#drop-order) 处理 `defer` 和局部析构。循环头绑定只在当轮可见。路径 B 的按值绑定在[平铺体](#meta-quote-splice)中每轮占用独立匿名槽，寿命归外层词法块。
- 普通跳转的目标按 [`flow-switch`](05-expressions-and-flow.md#flow-switch) 解析。无标签的 `comptime break` / `comptime continue` 选择最近的循环，跳过 `switch`。无目标或目标是普通循环时报错。
- 两类跳转都不得跨越 `ComptimeBlock`、`defer`、局部函数或 Lambda，见 [`drop-defer-control`](04-calls-and-lifecycle.md#drop-defer-control)。

| 跳转 | 可到达的目标 | 效果 |
| --- | --- | --- |
| `comptime continue` | 任一封闭的 `comptime for`，含声明位、平铺体及带标签目标 | 停止检查和展开本轮余下部分，执行目标循环步进或取下一项 |
| `comptime break` | 同上 | 停止本轮及后续轮次展开，跳过步进。指向外层时同时终止沿途内层循环 |
| `continue` 指向 `comptime for` | 仅普通 `Block` 体的语句级循环 | 跳到下一个已展开块。没有下一块时离开整组 |
| `break` 指向 `comptime for` | 同上 | 跳到整组已展开块之后 |

展开期跳转只能经过普通块、平铺体、展开片段和嵌套的 `comptime if / for`。经过普通分支、`switch` 或普通循环即报错。跳转前已生成的语句或声明保留，打开的内层块正常闭合。声明位仅接受展开期跳转，包括拼接的声明或成员片段。

执行期跳转允许经过普通条件和循环，也可从平铺体按标签跳向外层普通循环或采用 `Block` 的 `comptime for`。它不影响展开期检查，即使在 `comptime func` 中，`if (x == 0) { break; } missing();` 仍须解析 `missing`。跳出时按 [`drop-order`](04-calls-and-lifecycle.md#drop-order) 清理沿途各块和目标当轮块，跳过被跳出的内层循环步进。

**示例　两种跳转**

下面的声明循环生成 `ITEM_0` 和 `ITEM_2`，名称拼接见 [`op-builtin-eq-string`](05-expressions-and-flow.md#op-builtin-eq-string)。函数展开出 `i = 0, 2, 3` 三个块。`stopAtTwo` 为假时返回 `305`，为真时在第二个块中执行 `defer` 后跳出，返回 `200`。

```ink
outer: comptime for (var i: i32 = 0; i < 4; i += 1) ${
    comptime if (i == 1) ${ comptime continue outer; }
    comptime if (i == 3) ${ comptime break outer; }
    const $#("ITEM_" + i): i32 = i;
}

func comptimeForOrderDemo(stopAtTwo: bool) -> i32 {
    var acc: i32 = 0;
    loop: comptime for (var i: i32 = 0; i < 4; i += 1) {
        comptime if (i == 1) { comptime continue loop; }
        defer acc += 100;
        if (stopAtTwo && i == 2) { break loop; }
        acc += i;
    }
    return acc;
}
```

下例中 `sumBeforeZero(1, 0, 3)` 得到 `1`，`sumBeforeZero(1, 2, 3)` 得到 `6`。`breakFromInnerWhileDemo(true)` 返回 `0`，传入 `false` 返回 `3`。把两个 `break` 分别换成 `comptime break` 和 `comptime break outer`，展开时都会报编译错误，前者经过普通 `if`，后者经过普通 `while`。

```ink
template[Ts: type...]
comptime func sumBeforeZero(args: Ts...) -> i64 {
    var acc: i64 = 0;
    comptime for (x in args) {
        if (x == 0) { break; }
        acc += x;
    }
    return acc;
}

func breakFromInnerWhileDemo(flag: bool) -> i32 {
    var acc: i32 = 0;
    outer: comptime for (var i: i32 = 0; i < 3; i += 1) {
        while (flag) { break outer; }
        acc += i;
    }
    return acc;
}
```

**示例　常量源、执行期源与参数包**

各行独立。`n` 为普通 `i32` 形参，`Ts` 为类型包。求和示例的累加器 `acc` 从零开始，模板值包示例用 `usize`，只读引用包示例用 `i32`。

| 前提 | 循环 | 结果 |
| --- | --- | --- |
| 数组或元组字面量 | `comptime for (&const x in [1, 2]) { comptime if (x == 2) { _ = x; } }` | A。换成 `(1, 2)` 也可直接借用分量 |
| 数组字面量 | `comptime for (&x in [1, 2]) {}` | 编译错误，A 禁止可写引用，不回退到 B |
| 含普通形参 | `comptime for (&const x in [1, n]) { if (x == 2) { _ = x; } }` | B。两轮都不能改用 `comptime if (x == 2)`，否则展开时报错 |
| `template[Ns: usize...]` | `comptime for (x in Ns) { comptime if (x % 2 == 1) { acc += x; } }` | A。累加模板值包中的奇数 |
| `args: &const Ts...` | `comptime for (&const x in args) { comptime if (typeof(x) == i32) { acc += x; } }` | B。只读借用各项，按类型筛选并累加 `i32` 项。即使只有一项且类型为 `i32`，改用 `comptime if (x > 0)` 也会在展开时报错 |
| `args: &Ts...`，各项可赋零 | `comptime for (&x in args) { x = 0; }` | B。逐项回写原槽 |
| `args: Ts...`，实际展开到的项可拷贝，首个字符串前的元素均可传给 `process` | `comptime for (x in args) { comptime if (typeof(x) == string) { comptime break; } else { process(x); } }` | B。遇到字符串立即停展，后续轮次不再检查 |

**示例　按值拷贝与借用**

下例的两次循环均按路径 B 展开一轮。第一次按值拷贝 `AliasCell`，第二次用 `rx` 借用原对象，再用 `item` 直接借用它的可空字段。将 `cells[0].item` [赋值](03-memory-and-ownership.md#mem-raii-assign)为 `null` 后，`rx.item` 和 `item` 都读到 `null`，副本 `x` 和快照 `snap` 各自保留原值。

```ink
struct AliasCell {
    public var item: ?i32;
}

func comptimeForAliasDemo(value: i32) -> bool {
    var cells = [AliasCell(item = value)];
    var copyKeptValue = false;
    comptime for (x in cells) {
        cells[0].item = null;
        copyKeptValue = x.item == value;          // 副本保留原值
    }

    cells[0].item = value;
    var aliasSawChange = false;
    comptime for (&const rx in cells) {
        const item: &const ?i32 = rx.item;
        const snap: ?i32 = rx.item;
        cells[0].item = null;
        aliasSawChange = rx.item == null && item == null && snap == value;
    }
    return copyKeptValue && aliasSawChange;       // 对任意 i32 输入都应返回 true
}

comptime {
    if (!comptimeForAliasDemo(7)) {
        compileError("unexpected comptime for copy or alias result");
    }
}
```

---

## 4. 预处理条件与环境符号

### ct-preprocess-cond

**Layer 1 预处理条件（`#if` / `#elif` / `#else` / `#endif`）** `[DONE]`

条件表达式的语法见 [Ink-Preprocessor-Rules.bnf](../Ink-Preprocessor-Rules.bnf) 的 `CondExpr`。

- `#if` / `#elif` 的根表达式、`!` 的操作数及 `&&` / `||` 求值到的操作数必须为 `bool`。`&&` 与 `||` 从左到右短路。
- Layer 1 先裁剪分支，再由 Layer 2 解析主语言，`quote` 体也遵循该顺序。`comptime if` 的所有分支都进入 Layer 2，检查边界见 [`gen-two-phase`](07-generics.md#gen-two-phase)。

  | 检查项目 | 未选中的分支 | 说明 |
  | :--- | :--- | :--- |
  | 词法检查 | 执行 | 须满足词法规范（UTF-8、字面量与块注释闭合、无未知 `#ident` 指令等） |
  | 条件指令语法检查 | 执行 | 须满足 `#if` / `#elif` / `#else` / `#endif` 嵌套配对及全部 `#if` / `#elif` 条件表达式语法（如未命中的 `#elif (1 == )` 仍报语法错误） |
  | 条件语义求值 | 跳过不需要求值的条件 | 跳过后续未进入的 `#elif`、未选中分支内嵌套 `#if` / `#elif` 以及短路右侧的符号查找与类型求值 |
  | 普通分支体的主语言语法分析 | 跳过 | Layer 1 直接裁剪普通分支体 Token，不进入 Layer 2 主语言语法分析与语义检查 |

- **预置只读环境符号**
  - 仅允许访问解析源码前由编译器或构建系统注入的只读环境路径、预置枚举值及只读查询函数，不得引用源码声明或模板参数；
  - 命名规范：预置枚举类型与变体统一采用 `UpperCamelCase`（含缩写大小写 `TargetOS`、`MacOS`、`X86_64`、`AArch64`、`TargetBackend`、`AOT`、`InkVM`），字段路径与查询函数统一采用 `lowerCamelCase`（内部目标查询映射见 [`arch-sema-target`](architecture.md#arch-sema-target)）；
  - **编译器预置枚举清单**：
    - `TargetOS`：`TargetOS.Unknown`、`TargetOS.Windows`、`TargetOS.Linux`、`TargetOS.MacOS`、`TargetOS.None`；
    - `TargetArch`（仅描述目标 CPU 架构与数据布局 ABI，与执行后端正交）：`TargetArch.Unknown`、`TargetArch.X86`、`TargetArch.X86_64`、`TargetArch.AArch64`、`TargetArch.RiscV32`、`TargetArch.RiscV64`；
    - `TargetBackend`（执行/代码生成后端，与目标 OS / CPU 架构解耦）：`TargetBackend.AOT`、`TargetBackend.InkVM`；
    - `ByteOrder`：`ByteOrder.LittleEndian`、`ByteOrder.BigEndian`；
    - `BuildMode`：`BuildMode.Debug`、`BuildMode.Release`。
  - **编译器预置只读路径清单**：
    | 路径 | 预处理类型 | 语义来源与取值说明 |
    | --- | --- | --- |
    | `target.os` | `TargetOS` | 当前编译目标操作系统（同一目标下 AOT 与 InkVM 保持一致） |
    | `target.arch` | `TargetArch` | 当前编译目标 CPU 架构（同一目标下 AOT 与 InkVM 保持一致） |
    | `target.backend` | `TargetBackend` | 当前执行/代码生成后端（`TargetBackend.AOT` 或 `TargetBackend.InkVM`） |
    | `target.pointerWidth` | `int` | 当前编译目标指针位宽（`32` 或 `64`） |
    | `target.byteOrder` | `ByteOrder` | 当前编译目标字节序 |
    | `build.mode` | `BuildMode` | 当前构建模式（默认 `BuildMode.Debug`） |
    | `ink.version` | `Version` | 编译器或构建系统注入当前预处理环境的 Ink 版本值（`Major.Minor.Patch`）。版本比较和分量读取均以此值为准 |
    | `ink.version.major` | `int` | `ink.version` 主版本号（非负整数） |
    | `ink.version.minor` | `int` | `ink.version` 次版本号（非负整数） |
    | `ink.version.patch` | `int` | `ink.version` 修订版本号（非负整数） |
  - **编译器预置只读查询函数清单**：
    - `version(major: int, minor: int, patch: int) -> Version`：构造 `Version` 值；恰好接受 3 个位于 `[0, 4294967295]`（`uint32_t` 范围）的整数实参，实参个数、类型或范围非法直接报编译错误；
    - `target.hasFeature(name: string) -> bool`：查询当前目标是否启用指定目标特性（如 `"avx2"`、`"sse4"`）；恰好接受 1 个 `string` 实参，未启用或未登记的特性名返回 `false`（不报错）。
  - **构建系统注入命名空间**：
    - `feature.<name>`：`bool`（由构建配置或编译选项注入的命名特性开关）；
    - `config.<path>`：`bool`、`int` 或 `string`（支持点分多层配置键路径 `CondDottedName`，如 `config.render.backend`，由构建配置或编译选项注入）；
    - 活跃条件中引用任何未注入的环境键、未知枚举变体或未知函数一律直接报编译错误。
- **标量与成员运算**：
  - 预处理整数为有符号 64 位。仅支持整数字面量、一元 `+` / `-` 和比较，不支持二元算术。`+` 保持原值。`-` 直接作用于值为 `2^63` 的字面量（如 `-9223372036854775808`、`-0x8000000000000000`）得到 `i64.MIN`。其余超出 `[-2^63, 2^63 - 1]` 的字面量或运算结果均报错，包括 `-(9223372036854775808)`、`-+9223372036854775808` 和 `-(-9223372036854775808)`。
  - 相等比较 `==` / `!=` 要求两侧同类型（枚举须同枚举类型）；有序比较 `<` / `<=` / `>` / `>=` 仅适用于预处理整数与 `Version`（`Version` 按 `(major, minor, patch)` 三元组字典序比较，两侧须同类型）；
  - `CondList` 的元素表达式不得产生列表值，非空列表中各元素的结果类型须相同。`true in [1 in [1]]` 的内层 `in` 产生 `bool`，整个条件为 `true`。`[([1])] == []` 在求值时报类型错误，`true || ([([1])] == [])` 则因短路得到 `true`。
  - 列表的 `==` / `!=` 按长度和对应位置的元素逐项比较，元素类型必须相同，空列表可与任意合法列表比较。`[] == []` 为 `true`，`[1] == []`、`[1, 2] == [2, 1]` 为 `false`。
  - `in` / `!in` 先检查左侧的名称和类型，左侧须为标量、枚举或 `Version`。右侧表达式须求得列表，非空时元素与左侧同类型。分组括号不影响这一判定，`1 in ([1])` 为 `true`。右侧为空时 `in` 为 `false`，`!in` 为 `true`。`unknown in []` 仍报未定义符号，`[1] in []` 仍报类型错误。

---

## 5. `comptime` 资源上限与外部 IO 依赖追踪

### ct-limits-io

**解释器资源上限、自定义诊断原语与外部 IO / 增量缓存边界** `[DONE]`

- 编译期解释器限制最大执行步数、最大调用深度和 `ComptimeHeap` 用量。超过任一上限即报编译错误（计划配置项见 [`arch-sema-comptime`](architecture.md#arch-sema-comptime)）。
  - 同时存活的堆分配分两类独立累计。有目标 ABI 布局的元素按分配字节数计，纯编译期元素按 [`ct-slot-addressing`](#ct-slot-addressing) 的逻辑槽数计。单对象 `new` 计一个元素，`allocBuffer` 计全部容量，含未初始化槽。`allocArray` 只计其底层缓冲区一次。
  - 分配前检查累计用量，计算不得回绕。原地构造、析构和 `ptrTake` 不改变所在分配的用量，配对释放时扣除该分配的全部用量。
- **编译期自定义诊断原语**（`std.builtin` 编译器特殊原语 Special Forms，不可脱离调用作为一等函数值，见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)）：
  - `#[noreturn] compileError(msg: string) -> void`：`msg` 须为编译期可求值 `string`；立即发出带源码定位的编译错误并终止当前求值/展开；不仅允许在 `comptime func` / `decorator` / `comptime { ... }` 等求值帧内调用，亦允许直接出现在普通运行期函数内的活跃 `comptime if` / `comptime for` 分支或表达式位中（在展开与类型检查期触发编译错误，且按 [`flow-noreturn`](05-expressions-and-flow.md#flow-noreturn) 属于静态发散表达式，在具期望类型上下文中统一采纳期望类型 `E`）；
  - `compileWarning(msg: string) -> void`：`msg` 须为编译期可求值 `string`；立即发出带源码定位的编译告警并继续求值，用于替代 `static_assert` 与静态弃用提示（同样允许直接写在普通运行期函数内的活跃 `comptime if` / `comptime for` 分支体中）。
- **只读文件 IO 内建原语与增量缓存边界**：
  - `std.builtin` 提供以下 2 个只读编译期文件 IO 软预声明 `comptime func`：
    - `comptime func readFile(path: string) -> ?string`：按 UTF-8 读取目标文件内容；沙箱内文件不存在、无权限或包含非法 UTF-8 字节序列时返回 `null`；
    - `comptime func readFileBytes(path: string) -> ?slice[u8]`：读取目标文件原始字节序列（底层存储由编译器直接置于只读静态区，不归属局部编译期堆、无需释放，可直接按 [`ct-materialize`](#ct-materialize) 物化至运行期）；沙箱内文件不存在或无权限时返回 `null`；
  - **路径基准**。`readFile` 和 `readFileBytes` 的相对路径以调用记号所在源文件的目录为基准。跨模块展开 `quote` 时使用原 `quote` 所在文件。
  - **沙箱**。解析 `..` 和符号链接后检查目标是否在当前包根目录内。默认禁止绝对路径和越界路径，违规直接报编译错误，不能以 `null` 表示。
  - **外部 I/O**。使用绝对路径、访问包外文件或执行有副作用的 I/O 须显式开启相应选项，如 `--allow-comptime-io`。发生越界访问或副作用 I/O 的模块默认不能直接复用纯编译缓存。
  - **依赖追踪（含负依赖）**：无论 `readFile` / `readFileBytes` 读取成功还是因文件缺失返回 `null`，编译器均自动将该规范路径登记到所属模块的外部文件依赖表（包含负依赖记录），供增量编译缓存追踪文件创建、内容变更或删除并触发重编（缓存细节见 [`arch-sema-comptime`](architecture.md#arch-sema-comptime)）。

---

## 6. 同作用域展开顺序、词法卫生与编译期反射

### meta-expand-order

**同作用域展开顺序、装饰器叠放与骨架查询** `[DONE]`

装饰器可追加声明或包装函数体。原声明的身份、对外签名与固有属性保持不变。模块、复合类型、接口和 `extend` 的展开分为以下阶段。

1. **语法解析**遵循 `MetaPrefix`、`MetaPath` 和 `DecoratorDecl`。路径语法的检查时机见 [`gen-two-phase`](07-generics.md#gen-two-phase)，名称绑定见 [`attr-model`](#attr-model)。例如 `comptime if (false) ${ #[A[T][U]] struct S {} }` 在解析分支时就因重复的泛型实参列表报语法错误。
2. **名称预登记**只登记当前作用域的直接静态声明名，跳过尚未展开的 `comptime if / for` 和 [`SpliceDecl`](#meta-quote-splice)。后续展开只追加符号。
3. **结构展开**先求值原声明的非依赖属性，再按依赖关系展开 `comptime if / for`、`SpliceDecl`、动态 `DeclName` 与展开期装饰器，直至没有新增项。
   - 装饰器读取 `*DeclInfo` / `WrapFuncInfo` 骨架及已求值的属性，不触发目标布局计算或方法体类型检查。
   - 泛型模板自身的展开期装饰器只在模板定义点执行一次。此时须能确定装饰器的模板实参并校验约束，按 [`attr-model`](#attr-model) 完成实参绑定与求值（含用到的默认值）。若任一步需要尚未确定的模板实参，在挂载处报编译错误。此要求优先于 [`gen-two-phase`](07-generics.md#gen-two-phase) 对依赖表达式的延迟检查。
   - 例如，设 `@addIf` 是接收 `TypeDeclInfo` 和 `bool` 的 `Member` 装饰器。`template[B: bool] @addIf(B) struct S {}` 在定义点报错，因为此时无法求出 `B` 的值。若将第二个形参改为 `Code[CodeKind.Expr]`，则可写 `@addIf(quote[CodeKind.Expr] { B })`。装饰器在定义点取得[代码片段](#meta-quote-hygiene)，将它拼入生成的 `comptime if` 条件，留到实例化时求值。
   - 先展开**当前可确定的成员**，再调用外层类型装饰器。非泛型类型的成员级条件、循环、拼接和成员装饰器在此时已展开。泛型模板的定义点骨架包含当时已确定的直接成员及已生成的成员。依赖模板实参的动态声明和拼接推迟到实例化。定义点骨架不含这些产物，也不含按 [`gen-two-phase`](07-generics.md#gen-two-phase) 推迟展开的分支体和循环体产物。已知成员的类型若仍依赖模板参数，保留其语法片段。
   - 例如 `template[B: bool] @inspect struct S { comptime if (B) ${ var x: i32; } }` 中，展开期装饰器 `@inspect` 读到的 `fields` 为空。要观察最终字段，可在生成的方法体中读取 `typeInfo(Self).fields`。`S[true]` 有 `x`，`S[false]` 没有。
   - 跨类型查询 **`declShape(T) -> TypeDeclInfo`** 按需展开其他已定义复合类型或接口的骨架。接口（含已实例化的泛型接口）的方法按 [`iface-disambig`](06-oop-and-interfaces.md#iface-disambig) 合并。对其他内置类型或无体 FFI 不透明类型调用报错。按需展开形成环，或反向查询正在展开的成员表（含 `typeInfo(Self)`）时报循环展开错误，见 [`arch-sema-session`](architecture.md#arch-sema-session)。
4. **语义检查与布局计算**按 [`gen-two-phase`](07-generics.md#gen-two-phase) 实例化模板，处理推迟的结构展开，检查原函数体、注入成员体和包装体，解码内置属性并计算目标 ABI 布局。
5. **静态校验**在语义与布局就绪后，按展开后的声明顺序执行静态校验型装饰器和声明级 `ComptimeBlock`。泛型声明按具体单态化实例执行，可读取最终的字段偏移、尺寸与对齐。

单个声明上，同一阶段的装饰器由内向外（自底向上）执行。
  - `Member` / `Augment` 注入的成员和基类或接口立即对外层可见。假设 `@dirtyFlag` 追加一个隐藏字段。只有当它在内层时，`@deriveEq` 收到的 `TypeDeclInfo.fields` 才包含该字段。[下方示例](#meta-decorator-slots)在生成的 `__eq__` 方法体中读取 `typeInfo(Self).fields`，因此两种顺序都会比较该字段。
  - 多层 [`Wrap`](#meta-decorator-slots) 依次包装。例如 `@retry(3) @logResult func f() -> ?i32 { ... }` 中，`@logResult` 调用原始体，`@retry` 调用 `@logResult` 生成的包装体。
  - **静态校验型**仅检查最终形态。

**展开后的声明顺序**

模块顶层声明、各定义体的成员和 `BaseClause` 中的项分别按下列规则排列。以下遍历只定义结果顺序，不改变上述求值时机和骨架可见性。按需查询、并行求值和缓存复用均不得改变结果顺序。

1. 保留手写项的相对顺序。[`comptime if`](#ct-eval-forms) 的命中分支、[`comptime for`](#ct-for) 按迭代顺序产生的各轮结果和[拼接片段](#meta-quote-splice)均在原位展开。`BaseClause` 中的 [`ComptimeBaseIf`](06-oop-and-interfaces.md#iface-polymorphism) 和[参数包](07-generics.md#gen-packs-and-value-params)也在原位展开。推迟到实例化的项仍按原位置排列。
2. 按挂载声明在列表中的先后顺序访问装饰器。遇到类型、接口或 `extend` 时，先遍历其成员，再访问宿主声明上的装饰器。同一声明沿用上文的装饰器叠放顺序。
3. 按访问顺序将各装饰器生成的声明和基列表项追加到[各自的目标列表](#meta-decorator-slots)末尾，保留片段内部顺序。遍历到新增项时递归应用本规则。若宿主装饰器向自身定义体追加成员，处理完该宿主的装饰器后继续访问这些新成员，再返回外层列表。

例如，同一模块依次声明 `@makeA struct A {}` 和 `@makeB struct B {}`，两个装饰器分别生成同优先级的 [`#[init]` 钩子](01-basic-concepts.md#basic-init-order) `initA` 和 `initB`。即使 `@makeA` 查询 `declShape(B)` 使 `@makeB` 先完成，仍先执行 `initA`，再执行 `initB`。

在 `struct S { @addFlag var x: i32; var y: i32; }` 中，若 `@addFlag` 为宿主生成实例字段 `flag`，则[布局](09-layout-and-ffi.md#layout-struct-default)顺序为 `x`、`y`、`flag`。

### meta-decorator-slots

**`@decorator` 显式首参、角色契约、`Wrap` 下沉机制与两层元信息 API** `[DONE]`

按 `DecoratorDecl` 在顶层定义装饰器，必须有函数体。允许前置属性，禁止前置装饰器。包括带 `TemplateHeader` 的声明在内，`forward` 形参限制见 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward)。元选项与目标通配见 [`attr-meta-enums`](#attr-meta-enums)，求值时机见 [`meta-expand-order`](#meta-expand-order)。

第一个形参绑定目标，允许匿名 `_`，禁止默认值和形参包。`@deco(args...)` 从第二个形参起绑定实参，没有其他必填形参时可省略空括号。

**角色决定目标与返回类型**

| `DecoratorRole` | 允许的 `MetaTarget` | 返回类型 |
| --- | --- | --- |
| 省略（静态校验） | 除 `FuncBody` 外的合法装饰器目标 | `void` |
| `Member` | `Struct`、`Class`、`Union`、`Enum`、`Extend`、`TypeMember` 及其中可装饰的成员。本行的 `TypeMember` 和 `MemberType` 均排除嵌套接口 | `Code[CodeKind.TypeMember]` |
| `Member` | `Interface`、`InterfaceMember`、`InterfaceFunc` | `Code[CodeKind.InterfaceMember]` |
| `Augment` | `Struct`、`Class`、`Union`、`Enum` | `TypeAugment` |
| `Augment` | `Interface` | `InterfaceAugment` |
| `TopLevel` | 模块顶层声明和模块级类型的成员，排除局部声明及局部类型的所有成员 | `Code[CodeKind.Decl]` |
| `Wrap` | `FuncBody`、`AnyFunc` 及其成员，仅限带体函数，排除 `__init__` 和 `__deinit__` | `Code[CodeKind.Stmt]` 或 `FuncWrap` |

`Member` 与 `Augment` 分别按表中一行选择目标，不得混排接口侧与复合类型侧，也不得用于无体 FFI 不透明类型。

**首参按声明的目标集合检查**

`Wrap` 必须接收 `WrapFuncInfo`。其余角色均可接收 `DeclInfo`。若全部目标均属下表同一类别，还可使用对应专用类型。混合类别和未列出的目标（如类型别名）只能用 `DeclInfo`。

| 目标类别 | 静态校验 | `Member` / `Augment` / `TopLevel`（仍须符合角色限制） |
| --- | --- | --- |
| 复合类型或接口 | `TypeInfo` | `TypeDeclInfo` |
| `Extend` | 仅 `DeclInfo` | `TypeDeclInfo`（可与类型合用） |
| 函数或方法 | `FuncInfo` | `FuncDeclInfo` |
| `Field` | `FieldInfo` | `FieldDeclInfo` |
| `TopLevelVar` | 仅 `DeclInfo` | `VarDeclInfo` |

**写入目标**。各目标列表中的排列顺序见 [`meta-expand-order`](#meta-expand-order)。

- `Member` 修饰类型、接口或扩展时写入其自身的定义体，包括嵌套类型和嵌套接口。修饰字段、方法和成员别名时写入直接宿主的定义体。
  - 挂载时按实际写入的定义体检查返回类型。若返回片段的语法入口（见 [`meta-quote-splice`](#meta-quote-splice)）与该定义体的成员列表不匹配，在执行装饰器前报编译错误。
  - 例如，设 `@add` 是仅有首参、目标为 `MetaTarget.MemberType` 的 `Member` 装饰器。`struct Outer { @add struct Inner {} }` 将成员写入 `Inner`，`struct Outer { @add interface Inner {} }` 则在挂载处报错。仅修饰嵌套接口时可指定 `target = MetaTarget.Interface, scope = DeclScope.Member`，返回 `Code[CodeKind.InterfaceMember]`。
- `Augment` 的 `bases` 写入 `BaseClause`，`members` 写入定义体。`TopLevel` 产物及 `Augment` / `FuncWrap` 的 `topLevel` 写入当前模块顶层。
- 编译器沿目标的词法宿主链检查局部限制。局部类型中的嵌套类型及其成员也在限制内，即使 [`scope`](#attr-meta-enums) 为 `Member`。不符合 `TopLevel` 角色要求时在挂载处报编译错误。局部类型上的 `Augment`、局部函数及局部类型方法上的 `Wrap` 必须返回空的 `topLevel` 片段。

**`Wrap` 的调用方式**

原函数体下沉为同作用域、同签名的匿名私有实现，不进入虚表。保留 `self` / `super` 上下文、模板头、`where`、`comptime`、传递模式、返回类型及 `#[noreturn]`。外层 ABI 不变，`#[init]`、`#[linkExport]`、`#[virtual]`、`#[override]` 和 `#[final]` 只留在外层。

- `wrap.original` 自动绑定实例方法的 `self`。仅可直接调用，如 `$(wrap.original)(args...)`。禁止赋值、传递或取地址。
- `wrap.argExprs` 按位置提供形参包之前的固定实参，排除 `self`。普通形参引用原名，匿名 `_` 使用编译器生成的卫生名，转发形参自动包裹 `forward(...)`。改参示例见下方 `@addOneFirst`。
- `wrap.originalCall` 是只读的完整调用表达式，透传所有非 `self` 形参，包括 `args...`、`forward(args)...` 和包后命名实参。可用 `comptime if (typeof($(wrap.originalCall)) == void)` 区分返回类型。
- [检查包装体](#meta-expand-order)时，对生成的调用执行 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable) 的后置校验。透传普通按值形参时，原实现的形参须从包装层已落位的对象初始化。若该对象既不能[拷贝构造](03-memory-and-ownership.md#mem-struct-copy)也不能移出，在生成的调用处报编译错误。对可移动但不可拷贝的 RAII 对象，调用会移出该值。
- 转发形参按 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward) 处理。移出限制和循环中的重复消费检查见 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move)。

例如，同一模块中有 `#[nonmovable] struct M {}` 和 `func take(x: M) -> void {}`。直接调用 `take(M())` 可在 `x` 中就地构造 `M`。若 `@pass` 只生成 `$(wrap.originalCall);`，则 `@pass func take(x: M) -> void {}` 在检查包装体时报错，因为已落位的 `x` 无法拷贝或移动。改为生成 `$(wrap.original)(M());` 则可直接构造一个新的 `M`。

装饰器的输出与声明骨架见 [`meta-decorator-views`](#meta-decorator-views)，静态校验用的 [`TypeInfo`](#meta-reflect-comptime)、[`FieldInfo`](#meta-reflect-members) 及 [`FuncInfo`](#meta-reflect-signature) 分别描述类型、字段和函数实例。

**各角色示例**

| 装饰器与目标 | 实现要点与结果 |
| --- | --- |
| `@addMarker(iface)`，`struct` 或 `class` 的 `Augment` | 首参为 `_: TypeDeclInfo`，`iface: type`。取 `shape = declShape(iface)`，若非接口或 `shape.methods.len() != 0` 则在展开时报编译错误。否则返回 `TypeAugment(bases = quote[CodeKind.Base] { $(iface) })`，追加标记接口 |
| `@retry`，带可空返回值且实参可重复传递的函数体，`Wrap` | 首参为 `wrap: WrapFuncInfo`，`times: usize = 3`。返回的 `Code[CodeKind.Stmt]` 至多执行 `$(times)` 次 `const res = $(wrap.originalCall);`，遇到非空结果即 `return move(res);`，重试结束仍无非空结果时返回 `null` |
| `@assertSize(expected)`，`struct` 或 `class` 的静态校验 | 形参为 `ty: TypeInfo` 和 `expected: usize`。逐实例检查 `if (ty.size != expected) { compileError("type size mismatch"); }`，成功时返回 `void` |

`@deriveEq` 要求各实例字段均可访问且支持 `!=`。双 `$` 将[成员插值](#meta-quote-hygiene)推迟到生成的 `__eq__` 方法内。

```ink
public decorator[target = [MetaTarget.Struct, MetaTarget.Class], role = DecoratorRole.Member]
deriveEq(_: TypeDeclInfo) -> Code[CodeKind.TypeMember] {
    return quote[CodeKind.TypeMember] {
        public func __eq__(&const self, other: &const Self) -> bool {
            comptime for (f in typeInfo(Self).fields) {
                comptime if (!f.isStatic) {
                    if (self.$$#(f) != other.$$#(f)) { return false; }
                }
            }
            return true;
        }
    };
}
```

`@addOneFirst` 将首个普通 `i32` 值形参的值加 1，透传其余固定形参。没有形参、含形参包或首参不合要求时，装饰器在展开时报错。

```ink
public decorator[target = MetaTarget.FuncBody, role = DecoratorRole.Wrap]
addOneFirst(wrap: WrapFuncInfo) -> Code[CodeKind.Stmt] {
    if (wrap.argExprs.len() == 0 || wrap.argExprs.len() != wrap.funcDecl.params.len()) {
        compileError("@addOneFirst requires at least one parameter and does not support packs");
    }
    const param = wrap.funcDecl.params[0];
    if (param.isForward || param.resolvedType != i32) {
        compileError("@addOneFirst requires an i32 value as its first parameter");
    }
    const first = wrap.argExprs[0];
    const rest = wrap.argExprs[1..];
    return quote[CodeKind.Stmt] {
        return $(wrap.original)($(first) + 1, $(rest)...);
    };
}
```

`@gmCmd` 为顶层函数或非泛型类型的静态方法生成模块注册钩子。为支持[跨模块展开](#meta-quote-hygiene)，假定装饰器定义模块提供 `public` 运行期函数 `registerGmCommand`。其首参接收命令名，第二个形参的类型能按 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable) 唯一确定目标函数值。

```ink
public decorator[target = [MetaTarget.TopLevelFunc, MetaTarget.MemberFunc], role = DecoratorRole.TopLevel]
gmCmd(fn: FuncDeclInfo, cmdName: string) -> Code[CodeKind.Decl] {
    if (fn.kind == MetaTarget.MemberFunc && (!fn.isStatic || fn.ownerType == null)) {
        compileError("@gmCmd on member requires a static func on a non-generic type");
    }
    const targetExpr = if (fn.ownerType != null)
        quote[CodeKind.Expr] { $(checkCast[type](fn.ownerType)).$#(fn.name) }
    else
        quote[CodeKind.Expr] { $#(fn.name) };
    return quote[CodeKind.Decl] {
        #[init]
        private func __reg_gm() -> void {
            registerGmCommand($(cmdName), $(targetExpr));
        }
    };
}
```

#### meta-decorator-views

**装饰器的输出、声明骨架与静态校验视图**

装饰器的输出、骨架与语义视图均由 [`std.builtin`](01-basic-concepts.md#basic-prelude-reserved) 软预声明，仅限编译期使用。`Augment` 与 `Wrap` 返回结构的默认初值和命名实参按 [`init-default-synth`](04-calls-and-lifecycle.md#init-default-synth) 处理。例如，`TypeAugment()` 使用全部默认值，`FuncWrap(body = quote[CodeKind.Stmt] {})` 省略了 `topLevel`。

```ink-signature
public enum DecoratorRole {
    case Member, Augment, TopLevel, Wrap;
}

public enum DeclScope {
    case TopLevel, Member, Local;
}

public struct TypeAugment {
    public var bases: Code[CodeKind.Base] = quote[CodeKind.Base] {};
    public var members: Code[CodeKind.TypeMember] = quote[CodeKind.TypeMember] {};
    public var topLevel: Code[CodeKind.Decl] = quote[CodeKind.Decl] {};
}

public struct InterfaceAugment {
    public var bases: Code[CodeKind.Base] = quote[CodeKind.Base] {};
    public var members: Code[CodeKind.InterfaceMember] = quote[CodeKind.InterfaceMember] {};
    public var topLevel: Code[CodeKind.Decl] = quote[CodeKind.Decl] {};
}

public struct FuncWrap {
    public var body: Code[CodeKind.Stmt];
    public var topLevel: Code[CodeKind.Decl] = quote[CodeKind.Decl] {};
}
```

[结构展开](#meta-expand-order)期间，`DeclInfo` 的 `typeDecl`、`funcDecl`、`fieldDecl` 与 `varDecl` 中，和目标种类对应的骨架非空，其余为 `null`。`targetType`、`typeInfo`、`funcInfo`、`fieldInfo`、`varType` 在这一阶段均为 `null`，静态校验时按需填充。`typeInfo`、`funcInfo`、`fieldInfo` 提供完整的类型与布局、函数签名、字段与偏移信息。`targetType` 表示具体类型、别名展开目标、属性生成的记录类型或 `extend` 目标，`varType` 表示顶层变量的语义类型。

| 字段 | 含义 |
| --- | --- |
| `kind`、`scope`、`name` | 种类与层级见 [`attr-meta-enums`](#attr-meta-enums)。`name` 为声明标识符名，匿名 `extend` 为 `""` |
| `isPublic` | 见 [`basic-vis-default`](01-basic-concepts.md#basic-vis-default)、[接口成员与枚举变体](01-basic-concepts.md#basic-vis-inherited)和[采纳的默认方法](06-oop-and-interfaces.md#iface-class-ref-self)。`extend` 自身及直接位于局部块内的声明为 `false`，扩展或局部类型的成员按自身规则处理 |
| `DeclInfo.isConst` | 仅 `const` 顶层变量或字段为 `true` |
| `TypeDeclInfo` | `hasBody` 对无体 FFI 不透明 `struct` / `union` 为 `false`。`targetTypeCode` 保存 `extend` 的目标类型语法片段，其他声明为 `null`。`resolvedType` 对非泛型具名类型或 `extend` 的具体目标返回相应类型，对泛型模板为 `null` |
| `bases`、`fields`、`methods`、`variants` | [当前可见](#meta-expand-order)的基类和接口项（含内层装饰器追加项）、字段、方法及枚举变体骨架 |
| `FuncDeclInfo` | `kind` 对应 [`AnyFunc` 的各具体种类](#attr-meta-enums)。`paramsCode` 保留不含 `self` 的完整形参列表，可用于[包装签名拼接](#meta-quote-splice)。`retTypeCode` 保留返回类型语法。即使返回类型依赖泛型参数，语法片段也非空。`resolvedRetType` 仅对非依赖返回类型有值 |
| `FuncDeclInfo`、`FieldDeclInfo` 的宿主 | `ownerTypeName` 是直接宿主类型名（含接口），非成员为 `null`。`ownerType` 返回非泛型宿主类型，其他情况为 `null` |
| `FieldDeclInfo`、`ParamDeclInfo` | `typeCode` 保留类型语法，包括泛型依赖和引用修饰，`resolvedType` 仅对非依赖类型有值。`defaultExpr` 无默认值时为 `null`。匿名形参的 `name` 为 `"_"`，`isAnonymous` 为 `true` |
| `VariantDeclInfo.discriminantExpr`、`VarDeclInfo.initExpr` | 分别为显式判别值和初始化表达式。隐式递增或 `#[linkImport]` 无初值时，对应字段为 `null` |

类型标记见 [`meta-reflect-comptime`](#meta-reflect-comptime)，接收者、函数标记及模板参数见 [`meta-reflect-signature`](#meta-reflect-signature)，`attrs` 中的记录与求值状态分别见 [`meta-reflect-attribute`](#meta-reflect-attribute) 与 [`attr-model`](#attr-model)。

```ink-signature
public struct TypeDeclInfo {
    public const kind: MetaTarget;
    public const scope: DeclScope;
    public const name: string;
    public const isPublic: bool;
    public const isGeneric: bool;
    public const isFinal: bool;
    public const isPacked: bool;
    public const hasBody: bool;
    public const templateParams: slice[TemplateParamInfo];
    public const whereClause: slice[Code[CodeKind.Expr]];
    public const targetTypeCode: ?Code[CodeKind.Type];
    public const bases: slice[Code[CodeKind.Base]];
    public const fields: slice[FieldDeclInfo];
    public const methods: slice[FuncDeclInfo];
    public const variants: slice[VariantDeclInfo];
    public const attrs: slice[AttrInfo];
    public const resolvedType: ?type;
}

public struct FuncDeclInfo {
    public const kind: MetaTarget;
    public const scope: DeclScope;
    public const name: string;
    public const selfParam: ?ParamDeclInfo;
    public const params: slice[ParamDeclInfo];
    public const paramsCode: Code[CodeKind.Param];
    public const retTypeCode: Code[CodeKind.Type];
    public const resolvedRetType: ?type;
    public const isPublic: bool;
    public const isStatic: bool;
    public const isComptime: bool;
    public const isGeneric: bool;
    public const isAbstract: bool;
    public const isVirtual: bool;
    public const isOverride: bool;
    public const isFinal: bool;
    public const isNoreturn: bool;
    public const hasBody: bool;
    public const abi: ?string;
    public const isCVariadic: bool;
    public const ownerTypeName: ?string;
    public const ownerType: ?type;
    public const templateParams: slice[TemplateParamInfo];
    public const whereClause: slice[Code[CodeKind.Expr]];
    public const attrs: slice[AttrInfo];
}

public struct WrapFuncInfo {
    public const funcDecl: FuncDeclInfo;
    public const original: Code[CodeKind.Expr];
    public const argExprs: slice[Code[CodeKind.Expr]];
    public const originalCall: Code[CodeKind.Expr];
}

public struct FieldDeclInfo {
    public const name: string;
    public const typeCode: Code[CodeKind.Type];
    public const resolvedType: ?type;
    public const defaultExpr: ?Code[CodeKind.Expr];
    public const isPublic: bool;
    public const isConst: bool;
    public const isStatic: bool;
    public const isComptime: bool;
    public const isMutable: bool;
    public const ownerTypeName: ?string;
    public const ownerType: ?type;
    public const attrs: slice[AttrInfo];
}

public struct ParamDeclInfo {
    public const name: string;
    public const isAnonymous: bool;
    public const typeCode: Code[CodeKind.Type];
    public const resolvedType: ?type;
    public const defaultExpr: ?Code[CodeKind.Expr];
    public const isPack: bool;
    public const isForward: bool;
}

public struct VariantDeclInfo {
    public const name: string;
    public const discriminantExpr: ?Code[CodeKind.Expr];
    public const attrs: slice[AttrInfo];
}

public struct VarDeclInfo {
    public const name: string;
    public const typeCode: Code[CodeKind.Type];
    public const resolvedType: ?type;
    public const initExpr: ?Code[CodeKind.Expr];
    public const isPublic: bool;
    public const isConst: bool;
    public const isComptime: bool;
    public const attrs: slice[AttrInfo];
}

public struct DeclInfo {
    public const kind: MetaTarget;
    public const scope: DeclScope;
    public const name: string;
    public const isPublic: bool;
    public const isStatic: bool;
    public const isComptime: bool;
    public const isGeneric: bool;
    public const isConst: bool;
    public const attrs: slice[AttrInfo];
    public const templateParams: slice[TemplateParamInfo];
    public const typeDecl: ?TypeDeclInfo;
    public const funcDecl: ?FuncDeclInfo;
    public const fieldDecl: ?FieldDeclInfo;
    public const varDecl: ?VarDeclInfo;
    public const targetType: ?type;
    public const typeInfo: ?TypeInfo;
    public const funcInfo: ?FuncInfo;
    public const fieldInfo: ?FieldInfo;
    public const varType: ?type;
}
```

### meta-quote-hygiene

**`quote` 跨模块分阶段求值与默认词法卫生规则** `[DONE]`

**插值在何处求值**

- 构造 `quote` 时，当前层的 `$(x)`、`$(xs)...` 和 `$#(name)` 在构造点的词法作用域与求值帧内求值，可读取生成器或装饰器的形参、局部编译期变量及定义模块符号。`quote` 外的插值在展开点求值。
- `$$(...)`、`$$#(...)` 及更多 `$` 的转义每经过一层 `quote` 剥离一个 `$`，到只剩一个时再在对应层求值。转义内部的当前层插值仍立即求值，如 `$$($(x))` 的 `$(x)`。

**按载荷类型嵌入**

| 载荷 | 允许位置与绑定 |
| --- | --- |
| 代码片段及其序列 | 按 [`meta-quote-splice`](#meta-quote-splice) 嵌入原 AST，保留各节点的起源和卫生标记 |
| `type` 值 | `TypeHeadSegment` 与表达式位置直接使用已解析的类型实体。类型序列的展开位置见 [`meta-quote-splice`](#meta-quote-splice) |
| 可物化常量，见 [`ct-materialize`](#ct-materialize) | 可在编译期或运行期表达式位置嵌入常量值，按目标位置的类型和求值要求检查。`string` 始终是字符串字面量，`var x: $(s)` 在 `s` 为字符串时非法 |
| 其他纯编译期值 | 仅在 `quote` 展开后的[编译期求值上下文](#ct-eval-forms)嵌入，如 `comptime const` 初始化器、`comptime if` 条件或 `comptime(f($(x)))` 中的实参 |

下例中，`makeByteReader(4)` 将 `4` 嵌入两处。第一处给出编译期确定的[数组长度](02-types-and-conversions.md#type-builtin-compound)，第二处生成运行期比较 `i < 4`。若直接写 `n`，片段中保留的是待解析的标识符 `n`。

```ink
comptime func makeByteReader(n: usize) -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] {
        public func byteAt(buf: &const array[u8, $(n)], i: usize) -> ?u8 {
            return if (i < $(n)) buf[i] else null;
        }
    };
}

$(makeByteReader(4));
```

**`$#(Expr)` 按名称或成员身份绑定**

- `DynamicIdent` 可用于 `DeclName`、`BindingName`、命名实参及泛型实参标签、循环与 `switch` 标签及跳转、类型路径、成员和表达式位置。声明、捕获与模板参数均遵循同一规则。
- 字符串须满足[标识符与 NFC 规则](../Ink-Lexical-Rules.md#41-标识符identifier与-nfc-规范化)，拒绝保留字和 `_`。生成的 `CallSite` 标识符在展开点按名查找，如 `$#("myVar")` 或 `Box[$#("Player")]`。成员和限定路径段在目标中查找可见成员。
- `obj.$#(info)`、`obj?.$#(info)` 和 `super.$#(info)` 还接受 `FieldInfo`、`MethodInfo`、`VariantInfo`、`FieldDeclInfo`、`FuncDeclInfo` 和 `VariantDeclInfo`，按符号身份绑定。这样 `@deriveEq` 可访问同模块内卫生隔离的隐藏字段，仍受模块可见性约束。
- 需要一等标识符代码片段时，使用 `quote[CodeKind.Expr] { $#(name) }`。

**裸标识符的查找顺序**

`Code[Kind]` 是不可变的编译期句柄，允许隐式拷贝，不支持 `==` / `!=`，不捕获运行期栈存储。模块、函数、词法块和同块遮蔽声明段各有唯一 `ScopeMark`。普通源码携带词法标记链，每次展开只向模板自有节点追加本次的 `ExpansionMark`。内部表示见 [`arch-sema-quote-hygiene`](architecture.md#arch-sema-quote-hygiene)。

1. 按 [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin) 确定可查找的局部作用域和绑定。在其中选取满足 `Binding.Marks ⊆ Ref.Marks` 且标记集最具体的声明。同一模板内部遵循[通常遮蔽规则](01-basic-concepts.md#basic-scope-shadow)。
2. 未命中时，`DefinitionSite` 引用先查同次展开生成的兄弟 `CallSite` 声明，再查引用的起源模块（含导入与 Prelude）。因此同一模板生成的私有函数可引用它一同生成的 `public struct Helper`。跨模块引用起源模块的运行期符号要求该符号为 `public`。
3. 均未命中时报未定义符号。跨模块的裸标识符无法误捕展开点的手写局部变量。例如，设 `x` 是运行期局部变量。在原函数中构造的 `quote { x }` 经包装后展开回原词法块或其内层，仍能命中原来的 `x`。若展开至其他函数，原局部 `x` 已不在活跃栈上。

例如，设 `ModC` 定义了返回 `i32` 的 `public` 运行期函数 `helper()`。`ModB` 将 `ModC` 构造的片段 `c`（`quote[CodeKind.Expr] { helper() }`）嵌入 `quote[CodeKind.Expr] { $(c) + 1 }`。最终在 `ModA` 展开时，`helper` 仍绑定到 `ModC` 的函数。

**新声明的作用域与可见性**

声明进入展开后 AST 的直接作用域。`Decl` 进入目标模块，`TypeMember` / `InterfaceMember` 进入目标类型、扩展或接口，`Base` 并入 `BaseClause`，`Stmt` 平铺至当前词法块或包装函数体。生成的嵌套块和函数内部声明仅在内部可见。

- 静态命名的局部声明、循环或 `switch` 标签及默认或显式 `private` 的辅助声明按 `ExpansionMark` 隔离，不捕获插入的外部 `Code`。除 [`basic-namespace-single`](01-basic-concepts.md#basic-namespace-single) 规定的字段重名检查外，不与展开点同名符号冲突。例如，设 `m` 为 `quote[CodeKind.TypeMember] { private const x: i32 = 0; }`，`struct S { $(m); $(m); }` 展开后因字段 `x` 重名而报编译错误。
- 动态声明名、动态标签及显式 `public` 声明采用 `CallSite` 可见性，含生成的 `extend` 和嵌套公开类型内的公开声明。声明体内的静态局部名称仍隔离。
- 接口方法、枚举变体、类型主定义中兑现接口的方法和语言协议方法也采用 `CallSite`。动态声明同样遵循 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context) 的保留名规则。

**上下文符号与权限**

- `TypeMember` 和 `Wrap` 中的 `Self`、`super`、`self` 取自目标类型和方法上下文。`InterfaceMember` 的 `self` 绑定接口接收者。[`Self`](01-basic-concepts.md#basic-contextual-self) 和 [`super`](06-oop-and-interfaces.md#class-super-dispatch) 仍受接口上下文限制。
- `Wrap` 的裸标识符与原函数形参隔离。使用 `wrap.original`、`wrap.originalCall`、`wrap.argExprs` 或 `$#(p.name)` 显式接入。
- 成员访问按展开归属模块的权限检查，见 [`basic-vis-default`](01-basic-concepts.md#basic-vis-default)。`@ModB.derive[Json]` 用在 `ModA.User` 上时，生成的方法可访问 `ModA` 的 `private` 成员，不能访问第三模块的私有成员。

### meta-quote-splice

**代码片段的插入、序列展开与槽位校验** `[DONE]`

`Code[Kind]` 与 `quote[Kind]` 共用内置枚举 [`CodeKind`](01-basic-concepts.md#basic-prelude-reserved)。所有种类的代码片段在 `quote` 内外都按以下规则拼接。求值时机、词法起源和普通值的插值见 [`meta-quote-hygiene`](#meta-quote-hygiene)。

- **`$(x)` 插入一个 `Code[Kind]` 片段。** 一个片段可以包含多项。例如 `func f($(fn.paramsCode)) -> void {}` 一次插入 [`fn.paramsCode`](#meta-decorator-views) 中的全部形参。
- **`$(xs)...` 展开一个编译期序列。** 按 `slice`、`array` 或参数包的元素顺序逐个插入片段，保留每个片段内部的顺序。`...` 只展开一层。
- 片段种类必须匹配目标位置。把片段序列写成 `$(xs)`、把单个片段写成 `$(x)...` 或在单项位置展开序列，均报编译错误。判定依据是载荷类型，序列长度为零或一也不例外。
- 空片段和空序列贡献零项。拼接按 AST 节点进行，移除多余的分隔符，再按目标位置检查完整结果。表达式保留原有分组。自定义分隔符或二元运算符折叠用 `comptime for` 构造。

**片段种类与目标位置**

`quote[Kind]` 按下表选择[主文法](../Ink-grammar-Rules.bnf)的解析入口。表中按声明顺序列出 `CodeKind` 的变体。省略 `[Kind]` 时，必须能从变量标注、返回类型或实参期望类型唯一确定 `Code[Kind]`。例如 `const c = quote { a + b };` 缺少期望类型，报编译错误。

| `CodeKind` | 片段解析入口 | 插入位置 |
| --- | --- | --- |
| `Expr` | `Expr` | 单个表达式。序列可并入位置实参（含 `GenericArgs`）、元组、集合和 `WhereClause` |
| `Stmt` | `Stmt*` | 语句列表中的独立拼接或整个 `ComptimeStmtBranch` |
| `Decl` | `TopLevelDecl*` | 模块顶层声明，不含导入 |
| `TypeMember` | `TypeMember*` | 复合类型或 `extend` 的成员 |
| `InterfaceMember` | `InterfaceMember*` | 接口成员 |
| `Param` | `ParamList?` | `Param` 或 `LambdaParam`，拼入 Lambda 的形参须带显式类型 |
| `TemplateParam` | `TemplateParamList?` | 模板形参列表 |
| `Type` | `Type` | 类型首段（如 `$(field.typeCode)`）或泛型类型实参。序列可并入 `GenericArgs`、`FuncTypeParamList` 和基列表 |
| `Base` | `( BaseItem ( ',' BaseItem )* ','? )?` | `BaseClause` 中的完整项，也用于构造 `TypeAugment.bases` 和 `InterfaceAugment.bases` |

**列表拼接**

- 序列拼接须占据一个完整的展开项，如 `foo($(exprs)..., 99)`。若单个表达式片段 `e` 中含有目标代码的参数包，写作 `foo(($(e))...)`，外层括号将整个表达式作为[包展开模式](07-generics.md#gen-packs-and-value-params)。包下标 `...[i]` 按 `PostfixOp` 或 `TypeSegmentSuffix` 解析。
- `type` 值的编译期序列与 `Code[CodeKind.Type]` 序列可在相同位置展开，如 `tuple[$(Ts)...]`、`func($(Ts)...) -> R` 和 `struct S: $(Ts)... {}`。基列表还可直接插入 `Base` 片段。展开后的空基列表、接口去重和宿主限制见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)。
- `where ($(fn.whereClause)...)` 依次拼入断言。声明骨架中的 `whereClause` 保留各 `WhereItem` 的参数包展开标记，拼回约束列表时恢复该标记。空合取和短路检查见 [`gen-two-phase`](07-generics.md#gen-two-phase)。
- `Param` 和 `TemplateParam` 保留形参名、类型、参数包标记与默认值，`Param` 还保留 `forward`。拼入 `ParamList`、`NormalParamList` 或 `LambdaParamList` 后，按目标位置复查 [C 变参](09-layout-and-ffi.md#ffi-c-variadic)、[转发](04-calls-and-lifecycle.md#call-param-forward)、[接口](06-oop-and-interfaces.md#iface-class-ref-self)、[属性](#attr-model) 和 [Lambda](04-calls-and-lifecycle.md#closure-type-anon) 的限制。空模板形参片段可单独构造，模板声明的最终列表按 [`gen-two-phase`](07-generics.md#gen-two-phase) 检查。

```ink
interface IA {}
interface IB {}

comptime const both: Code[CodeKind.Base] = quote[CodeKind.Base] { IA, IB };
comptime const parts: array[Code[CodeKind.Base], 2] = [quote[CodeKind.Base] { IA }, quote[CodeKind.Base] { IB }];

struct A: $(both) {}       // 一个片段，插入 IA、IB
struct B: $(parts)... {}   // 两个片段，依次插入 IA、IB
// struct C: $(both)... {} // 编译错误，both 是单个片段
// struct D: $(parts) {}   // 编译错误，parts 是片段序列
```

**独立拼接**

独立拼接写作 `$(x);` 或 `$(xs)...;`，分号结束整个拼接。

- 在模块顶层、类型或扩展成员、接口成员位置（含各自的声明级 `comptime if / for` 分支），`SpliceDecl` 按上表插入对应的声明或成员。展开后检查 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context)。
- 在 `Stmt*` 中，`$(x);` 按 `SimpleStmt ';'` 解析，`$(xs)...;` 是独立的 `Stmt` 分支。作为整个 `ComptimeStmtBranch` 时，两种写法均按 `SpliceDecl` 解析。两处都可以就地平铺 `Stmt` 片段。分支中的 `${ Stmt* }` 同样向外层平铺，普通 `Block` 引入新作用域。
- 在上述两个语句位置，单个 `Expr` 片段或允许在此嵌入的普通值按一条表达式语句检查，如 `$(wrap.originalCall);`。禁止把 `Expr` 片段序列直接展开为语句。
- `$(fn)();` 中的 `$(fn)` 仅占据表达式位置。`defer SimpleStmt;`、`InitExprHeader` 和 `ForClassicHeader` 均不允许直接拼入语句片段。延迟执行单个语句片段用 `defer { $(body); }`，延迟执行片段序列用 `defer { $(bodies)...; }`。

### meta-reflect-comptime

**编译期反射 `typeInfo(T)` 完整 API 与跨模块可见性** `[DONE]`

`typeInfo(T)` 返回完整的编译期结构元数据，包括普通声明中可按 [`isPublic`](#meta-decorator-views) 过滤的私有成员。动态成员访问和跨模块权限见 [`meta-quote-hygiene`](#meta-quote-hygiene)。下列 `std.builtin` API 省略内建方法体。用户声明仍须满足 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context)。

| `TypeInfo` 字段 | 取值 |
| --- | --- |
| `selfType`、`name` | 目标类型自身与规范类型名 |
| `size`、`align` | 目标 ABI 字节尺寸与对齐。`Opaque`、`Interface`、`IsComptimeOnly` 类型和 `void` 均为 `null` |
| `isFinal`、`isPacked` | 与 [`TypeDeclInfo`](#meta-decorator-views) 共用。前者表示 `class` 标注了 `#[final]`，其余类型为 `false`。后者表示 `struct` 或 `union` 标注了 `#[packed]` |
| `hasInteriorMut` | 按 [`place-const-value`](03-memory-and-ownership.md#place-const-value) 判定直接及递归的内部可变性 |
| `baseType` | `class` 的直接基类，其余为 `null` |
| `elemType`、`arrayLen`、`tupleElems` | `array`、`slice`、`mut_slice`、`*T`、`*const T`、`&T`、`&const T` 和 `?T` 的单层内层类型，`array[T, N]` 的长度 `N`，以及元组的分量类型列表 |
| `directInterfaces`、`allInterfaces` | [`reflect-interfaces`](#reflect-interfaces) |
| `fields`、`methods` | [`meta-reflect-members`](#meta-reflect-members) |
| `tagType`、`tagStorageType`、`variants` | [`reflect-enum`](#reflect-enum)，`variants` 列出全部枚举变体 |
| `funcParams`、`funcRet`、`funcAbi`、`isFuncPtr`、`isCVariadic` | [`meta-reflect-signature`](#meta-reflect-signature) |
| `codeKind`、`attrs` | `Code[Kind]` 的语法槽位种类、类型主定义上的[属性清单](#meta-reflect-attribute) |

```ink-signature
public enum TypeKind {
    case Int, UInt, Float, Bool, Char, String;
    case Struct, Class, Union, Enum, Interface;
    case Array, Slice, MutSlice, Tuple, Nullable;
    case Ptr, ConstPtr, Ref, ConstRef;
    case Func, Closure, Opaque, Void;
    case MetaType, Code;
}

public struct TypeInfo {
    public const selfType: type;
    public const kind: TypeKind;
    public const name: string;
    public const size: ?usize;
    public const align: ?usize;
    public const isComptimeOnly: bool;
    public const isUnmanaged: bool;
    public const isMovable: bool;
    public const isFinal: bool;
    public const isPacked: bool;
    public const hasInteriorMut: bool;
    public const baseType: ?type;
    public const elemType: ?type;
    public const arrayLen: ?usize;
    public const directInterfaces: slice[type];
    public const allInterfaces: slice[type];
    public const fields: slice[FieldInfo];
    public const methods: slice[MethodInfo];
    public const tupleElems: slice[type];
    public const tagType: ?type;
    public const tagStorageType: ?type;
    public const variants: slice[VariantInfo];
    public const funcParams: slice[type];
    public const funcRet: ?type;
    public const funcAbi: ?string;
    public const isFuncPtr: bool;
    public const isCVariadic: bool;
    public const codeKind: ?CodeKind;
    public const attrs: slice[AttrInfo];
}

public struct VariantInfo {
    public const name: string;
    public const discriminant: DiscriminantValue;
    public const attrs: slice[AttrInfo];
}

public struct DiscriminantValue {
    public const isSigned: bool;
    public const signedVal: i64;
    public const unsignedVal: u64;
}
```

**`TypeKind` 与编译期可用性**。`TypeInfo.kind` 表示类型的结构种类，`isComptimeOnly` 独立按 [`ct-only-types`](#ct-only-types) 判定。内置类型的分组见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)。

- `MetaType` 仅对应 `type`，`Code[Kind]` 为 `Code`。内部未定型数字没有公开的 `TypeKind`，通过 [`typeof`](#ct-typeof) 查询时按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型。
- `Func` 覆盖 `func` 和 `func_ptr` 的全部[合法形式](09-layout-and-ffi.md#ffi-abi)，`Closure` 覆盖匿名 Lambda 类型。
- [基础模块用 `struct` 声明的三个内置类型](02-types-and-conversions.md#type-builtin-representation)分别返回 `Slice`、`MutSlice`、`String`。对它们调用 [`declShape`](#meta-expand-order) 仍报编译错误。
- “编译期枚举”组按 `Enum` 反射。“编译期反射与装饰器”组按 `Struct` 反射，`fields` 和 `methods` 包含声明的字段和方法。
- “运行期反射”组的 `RuntimeTypeKind` 为 `Enum`，五种只读句柄均为 `Struct`。
- 用户定义的纯编译期复合类型保留其结构种类。两种[自定义属性记录](#attr-runtime-tag)均为 `Struct`。

下列两个内置类型的 `isComptimeOnly` 均为 `true`，`size` 和 `align` 均为 `null`。

| 查询示例 | `kind` | 结果 |
| --- | --- | --- |
| `typeInfo(MetaTarget)` | `TypeKind.Enum` | `variants.len()` 为 `29`，包括[通配目标](#attr-meta-enums)。`tagType` 为 `i64`，`tagStorageType` 为 `null` |
| `typeInfo(TypeAugment)` | `TypeKind.Struct` | `fields.len()` 为 `3`。[装饰器输出结构](#meta-decorator-views)的 `bases`、`members`、`topLevel` 三个字段的 `offset` 均为 `null` |

#### meta-reflect-members

**字段与方法清单**

- `TypeInfo.fields` 列出 `struct`、`class`、`union` 的静态与实例字段，`enum` 只列静态字段。派生类按基类到派生类的布局顺序包含全部继承实例字段。
- `TypeInfo.methods` 列出主定义与继承链上的方法。`class` 将[覆写](06-oop-and-interfaces.md#class-inherit-vdispatch)合并至最派生入口，并包含继承的接口默认方法。`interface` 列出沿父接口链[合并](06-oop-and-interfaces.md#iface-disambig)后的全部接口方法。不列入隐式合成的默认 `__init__`、`__copy__`、`__assign__`、`__deinit__` 以及导入级 `extend` 方法。方法条目见 [`meta-reflect-signature`](#meta-reflect-signature)。
- [`slice`、`mut_slice`、`string`](02-types-and-conversions.md#type-builtin-representation) 的 `fields` 为空，`methods` 只列出主定义显式声明的 Ink 方法。例如 `typeInfo(slice[i32]).methods` 包含 `len` 和 `asPtr`，不含编译器提供的 `fromRawParts` 或核心包扩展 `getUnchecked`。

`FieldInfo.ownerType` 为实际声明字段的类型，继承字段指向对应基类。`offset` 是实例字段的字节偏移，[`union` 的偏移](03-memory-and-ownership.md#mem-union-pod)按其存储规则确定。静态字段或宿主无目标 ABI 布局时为 `null`。`isComptime` 对 `static comptime const` 字段为 `true`。`isMutable` 和 `RuntimeFieldInfo.isMutable()` 表示实例字段标有 [`#[mutable]`](03-memory-and-ownership.md#place-const-value)。

```ink-signature
public struct FieldInfo {
    public const name: string;
    public const fieldType: type;
    public const ownerType: type;
    public const offset: ?usize;
    public const isPublic: bool;
    public const isConst: bool;
    public const isStatic: bool;
    public const isComptime: bool;
    public const isMutable: bool;
    public const hasDefault: bool;
    public const attrs: slice[AttrInfo];
}
```

#### meta-reflect-attribute

**属性实参与已求值记录的借用**

`AttrInfo.name` 为属性名，如 `"repr"`、`"MyTag"`。`attrType` 为自定义属性生成的[记录类型](#attr-runtime-tag)，内置属性为 `null`。`isEvaluated` 表示是否已完成编译期求值，依赖模板参数的属性按 [`attr-model`](#attr-model) 处理。

`rawArgs` 为内置属性的标准化实参文本。裸标识符取规范名，字符串取内容文本，数值和类型取规范拼写。例如 `#[allow(unused)]` 和 `#[abi("C")]` 的首项分别为 `"unused"` 和 `"C"`。自定义属性的 `rawArgs` 为空切片。

```ink-signature
public struct AttrInfo {
    public const name: string;
    public const attrType: ?type;
    public const retention: AttrRetention;
    public const isEvaluated: bool;
    public const rawArgs: slice[string];

    template[T: type]
    public comptime func asRecord(&const self) -> ?*const T;
}
```

`AttrInfo.asRecord[T]()` 要求 `T` 是[合法指针目标](02-types-and-conversions.md#type-builtin-compound)。自定义属性已完成求值且记录类型与 `T` 精确相同时，返回指向本次挂载记录的只读指针，记录已补齐默认值。内置属性、未求值的属性或类型不匹配时返回 `null`。查询不触发求值，不拷贝或移出记录，对记录及其字段没有额外的拷贝或移动要求。

记录由编译器随该份元数据持有。指针在访问该元数据的编译期求值期间有效，可在调用方解引用，临时 `AttrInfo` 销毁不影响记录。借用不延长字段所指对象的寿命。即使属性保留到运行期，记录及其子对象的编译期地址也不能物化。读取出的值仍按 [`ct-materialize`](#ct-materialize) 检查，运行期查询见 [`reflect-runtime`](#reflect-runtime)。

```ink
attribute[target = MetaTarget.Struct] Table(name: string, version: i32 = 1);
#[Table("players")]
struct Player {}

comptime {
    const p = typeInfo(Player).attrs[0].asRecord[Table]() orelse compileError("missing Table");
    if (p.name != "players" || p.version != 1) { compileError("unexpected Table"); }
}
```

#### meta-reflect-signature

**函数与方法的签名反射**

`TypeInfo.funcParams` 和 `funcRet` 分别为 `Func` 或 `Closure` 的参数类型列表和返回类型。

- `TypeInfo.funcAbi`、`FuncDeclInfo.abi`、`FuncInfo.abi` 和 `MethodInfo.abi` 记录非 Ink [`#[abi(...)]`](#attr-model) 名称（方法仅限静态方法）。采用 Ink ABI 时均为 `null`，包括 `func_ptr` 的 `funcAbi`。非函数类型的 `funcAbi` 也为 `null`。
- `TypeInfo.isFuncPtr` 对 `func_ptr` 和非 Ink ABI 的 `func` 为 `true`，其余为 `false`。该字段按[函数类型身份](09-layout-and-ffi.md#ffi-abi)判定，与能否物化无关。例如 `func_ptr(type) -> type` 和 `#[abi("C")] func() -> void` 为 `true`，`func() -> void`、`?func_ptr() -> void` 和无捕获匿名闭包均为 `false`。
- `isCVariadic` 表示带 [C ABI 尾部 `...`](09-layout-and-ffi.md#ffi-c-variadic) 的函数，对 `TypeInfo` 只适用于 `Func`。

`TemplateParamInfo.isTypeParam` 对 `T: type` 为 `true`，对值参数为 `false`。`valueType` 仅对类型非依赖的值参数返回其声明类型，否则为 `null`。`isPack` 标识参数包。

```ink-signature
public struct TemplateParamInfo {
    public const name: string;
    public const isTypeParam: bool;
    public const valueType: ?type;
    public const isPack: bool;
    public const hasDefault: bool;
}

public struct ParamInfo {
    public const name: string;
    public const paramType: ?type;
    public const isPack: bool;
    public const isForward: bool;
    public const hasDefault: bool;
}

public struct FuncInfo {
    public const name: string;
    public const selfParam: ?ParamInfo;
    public const params: slice[ParamInfo];
    public const retType: type;
    public const isPublic: bool;
    public const isStatic: bool;
    public const isComptime: bool;
    public const isGeneric: bool;
    public const isAbstract: bool;
    public const isVirtual: bool;
    public const isOverride: bool;
    public const isFinal: bool;
    public const isNoreturn: bool;
    public const hasBody: bool;
    public const abi: ?string;
    public const isCVariadic: bool;
    public const templateParams: slice[TemplateParamInfo];
    public const attrs: slice[AttrInfo];
}

public struct MethodInfo {
    public const name: string;
    public const selfParam: ?ParamInfo;
    public const params: slice[ParamInfo];
    public const retType: ?type;
    public const isPublic: bool;
    public const isStatic: bool;
    public const isComptime: bool;
    public const isGeneric: bool;
    public const isAbstract: bool;
    public const hasBody: bool;
    public const isVirtual: bool;
    public const isOverride: bool;
    public const isFinal: bool;
    public const isNoreturn: bool;
    public const abi: ?string;
    public const templateParams: slice[TemplateParamInfo];
    public const attrs: slice[AttrInfo];
}
```

[`FuncDeclInfo`](#meta-decorator-views)、`FuncInfo`、`MethodInfo` 的 `params` 均不含接收者。`selfParam` 单列实例方法接收者，无接收者时为 `null`。`__init__` 的 `retType` 为 `void`。

`FuncInfo` 与 `MethodInfo` 共用 `ParamInfo`。接收者类型可以是 `T`、`&T`、`&const T`、`&I` 或 `&const I`。`paramType` 保留声明中的 `&T` 或 `&const T`。对 [`forward`](04-calls-and-lifecycle.md#call-param-forward) 形参，记录代入后的非引用类型 `P`，不把调用点选定的物理传递模式写入类型。

- `FuncInfo` 在[静态校验](#meta-expand-order)时描述具体函数实例。`retType` 已解析，`params` 中每一项的 `paramType` 均非 `null`。若有接收者，`selfParam` 中的 `paramType` 也非 `null`。
- `MethodInfo` 描述已代入宿主实参的方法。查询宿主类型不会实例化方法自身的泛型模板。`paramType` 和 `retType` 仅在所表示的类型仍依赖未代入的方法模板实参或尚未确定的 `forward` 传递模式时为 `null`，见 [`gen-two-phase`](07-generics.md#gen-two-phase)。

`FuncInfo.params` 和 `MethodInfo.params` 中长度已知的[形参包](07-generics.md#gen-packs-and-value-params)在原位置按包序展开，空包不占项，包后形参保留。展开项沿用原形参名和 `isForward`，`isPack` 为 `true`，`hasDefault` 为 `false`。长度尚未确定的包保留一个 `isPack = true`、`paramType = null` 的条目。普通形参的 `isPack` 为 `false`。[C 变参](09-layout-and-ffi.md#ffi-c-variadic)的裸 `...` 不占形参项。

例如 `template[Ts: type...] func f(args: Ts..., flag: bool = false) -> void {}` 在 `Ts` 为 `i32, bool` 时，`FuncInfo.params` 依次为 `args`、`args`、`flag`，类型分别为 `i32`、`bool`、`bool`。空包时只剩 `flag`。

`FuncDeclInfo`、`FuncInfo` 和 `MethodInfo` 用 `isAbstract` 标识接口抽象方法，用 `hasBody` 标识是否有函数体，`isOverride` 表示该声明是否标注 [`#[override]`](06-oop-and-interfaces.md#class-inherit-vdispatch)。`MethodInfo` 按[接口方法合并](06-oop-and-interfaces.md#iface-disambig)和类继承后的有效方法判断。

| 情形 | `isAbstract` | `hasBody` |
| --- | --- | --- |
| 普通带体函数或方法、提供或继承了默认体的接口方法 | `false` | `true` |
| 接口抽象方法，含重新抽象的方法 | `true` | `false` |
| 顶层无体导入函数（仅 `FuncDeclInfo`、`FuncInfo`） | `false` | `false` |

- 结构展开期的 `FuncDeclInfo.isVirtual` 只看当前声明。接口方法、`class` 的 `__deinit__` 和标注 `#[virtual]` 的方法为 `true`，其余为 `false`。仅有 `#[override]` 时，需在语义检查后区分覆写基类虚方法与替换接口默认体。
- 语义检查后的 `FuncInfo.isVirtual`、`MethodInfo.isVirtual` 及运行期的 `RuntimeMethodInfo.isVirtual()` 按实际分派方式判断。接口方法、[类虚方法及其覆写](06-oop-and-interfaces.md#class-inherit-vdispatch)、[类虚析构](04-calls-and-lifecycle.md#drop-raii-aggregate)为 `true`。仅用于兑现接口的非虚实现为 `false`。

---

## 7. `Attribute` 统一机制与按需运行时反射

### attr-model

**内置属性与自定义属性统一契约** `[DONE]`

编译器内置属性与通过 `AttributeDecl` 定义的属性共用语法、解析与求值规则。内部处理流程见 [`arch-sema-attr-pipeline`](architecture.md#arch-sema-attr-pipeline)。

内置属性的目标、签名和重复性以本表为准。未标明可重复的属性均为 `repeatable = false`。除另列的内部目标外，允许目标均按 [`attr-meta-enums`](#attr-meta-enums) 中的 `MetaTarget` 解释。属性名的顶层保留规则见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)。

| 内置属性 | 允许目标 | 签名与实参限制 | 效果与附加约束 |
| --- | --- | --- | --- |
| `#[abi(...)]` | `TopLevelFunc`、`MemberFunc`（仅静态方法，含 `extend`）、`LocalFunc`、`Lambda`（仅无捕获）均须为非 `comptime`。另允许可指定调用约定的 `FuncType` 和带 `#[linkImport]` 或 `#[linkExport]` 的运行期 `TopLevelVar` | `(name: string)`，全局变量仅接受 `"C"` | [`ffi-abi`](09-layout-and-ffi.md#ffi-abi)、[`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol)、[`ffi-c-variadic`](09-layout-and-ffi.md#ffi-c-variadic) |
| `#[repr(...)]` | `Struct`、`Union`、`Enum` | `(kind: string)`，仅接受 `"C"` | [`layout-repr-c`](09-layout-and-ffi.md#layout-repr-c)、[`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag) |
| `#[packed]` | 带体 `Struct`、`Union` | 无参 | [`layout-packed`](09-layout-and-ffi.md#layout-packed) |
| `#[align(...)]` | `Class`、未标 `#[packed]` 的带体 `Struct` 或 `Union`、非导入的运行期 `TopLevelVar`、非 `comptime` 的 `Field`（`#[packed]` 类型仅允许静态字段） | `(alignment: usize)`，须为 2 的幂（含 1），且不超过 [`TargetContext::maxAlignment()`](architecture.md#arch-sema-target)，否则报编译错误 | [`layout-align`](09-layout-and-ffi.md#layout-align) |
| `#[tag(...)]` | `Enum` | `(intType: type)`，仅接受一个位置实参，须为[内置整数类型](02-types-and-conversions.md#type-builtin-scalar)（含 `isize`、`usize`），否则报编译错误 | [`type-enum-discriminant`](02-types-and-conversions.md#type-enum-discriminant)、[`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag) |
| `#[linkImport]` | 无体 `TopLevelFunc`、`TopLevelVar`、无体 `Struct` 或 `Union`。均须为模块顶层、非泛型、非 `comptime` 声明 | `(symbol: ?string = null)`，无体 `Struct` 或 `Union` 的 `symbol` 经默认值补全和编译期求值后必须为 `null` | [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol) |
| `#[linkExport]` | 带体 `TopLevelFunc` 或 `TopLevelVar`，均须为非泛型、非 `comptime` 声明 | `(symbol: ?string = null)` | [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol) |
| `#[virtual]` | `MemberFunc`（仅 `class` 主定义中显式 `public` 的非泛型运行期实例方法，排除 `__init__`、`__copy__`、`__assign__`、`__deinit__`） | 无参。接收者须为 `&self` 或 `&const self`。转发形参限制见 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward) | [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch) |
| `#[override]` | `MemberFunc`（主定义中覆写基类虚方法或替换接口默认体的实例方法，排除 `__deinit__`）、带体 `InterfaceFunc` | 无参 | [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch) |
| `#[final]` | `Class`、`MemberFunc`（仅 `class` 虚方法，排除 `__deinit__`） | 无参 | [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch) |
| `#[reflect]` | `Struct`、`Class`、`Union`、`Enum`、`Interface`、`Attribute`（仅 `retention = AttrRetention.Runtime`）。排除无体不透明类型和 `IsComptimeOnly` 类型 | 无参 | [`reflect-runtime`](#reflect-runtime) |
| `#[inline]` | 非 `comptime` 的带体 `MetaTarget.AnyFunc` 或 `Lambda` | `(mode: string = "hint")`，仅允许 `"hint"`、`"always"`、`"never"`，其他值报错 | 提示优化器是否内联。`#[inline("always")]` 与 `#[cold]` 互斥 |
| `#[cold]` | 非 `comptime` 的带体 `MetaTarget.AnyFunc` 或 `Lambda` | 无参 | 标记低频执行路径，供优化器调整代码布局 |
| `#[noreturn]` | `MetaTarget.AnyFunc`（含 `comptime func` 和导入原型）、`Lambda`。排除 `__init__`、`__deinit__`、`__copy__`、`__assign__`、`__cast__`、`__cast_from__` 和 `#[init]` 钩子 | 无参 | [`flow-noreturn`](05-expressions-and-flow.md#flow-noreturn) |
| `#[deprecated]` | `MetaTarget.TopLevelDecl`、`MetaTarget.TypeMember`、`MetaTarget.InterfaceMember` 中的具名声明 | `(message: string = "")` | 模块内外引用该实体时均发出静态废弃告警 |
| `#[allow(...)]` | `MetaTarget.TopLevelDecl`、`MetaTarget.Import`、`MetaTarget.TypeMember`、`MetaTarget.InterfaceMember`、`MetaTarget.LocalDecl`、`MetaTarget.Lambda`。另通过该属性专属的[内部目标掩码](architecture.md#arch-sema-attr-pipeline)允许声明级 `comptime if/for`、声明级或语句级 `ComptimeBlock` 和 `AttrSpliceDecl` | 一个或多个裸 Lint 标识符，可重复（`repeatable = true`） | 在该作用域及其展开产物中抑制指定告警。Lint 名称单独解析，不进入词法命名空间。未知名称只发出告警 |
| `#[init]` | `TopLevelFunc`（非泛型、非 `comptime` 的带体 `func() -> void`，不允许有任何形参，包括带默认值的形参） | `(priority: i64 = 0)` | [`basic-init-hook`](01-basic-concepts.md#basic-init-hook)、[`basic-init-order`](01-basic-concepts.md#basic-init-order) |
| `#[globalAllocator]` | `TopLevelVar`（仅未标 `#[linkImport]` 的运行期 `const`） | 无参 | [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete) |
| `#[noncopyable]` | 带体 `Struct` 或 `Class` | 无参 | [`mem-copy-protocol`](03-memory-and-ownership.md#mem-copy-protocol) |
| `#[nonmovable]` | 带体 `Struct` 或 `Class` | 无参 | [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move) |
| `#[mutable]` | `Field`（仅 `struct` 或 `class` 主定义中的非 `comptime`、非引用类型的 `var` 实例字段） | 无参 | [`place-const-value`](03-memory-and-ownership.md#place-const-value) |

**声明、绑定与求值**

- `AttributeDecl` 只能在[模块顶层](01-basic-concepts.md#basic-decl-context)声明，不能前置 `comptime`。每个形参都须具名以生成同名记录字段，禁止匿名 `_`、引用类型（`&T`、`&const T`）和形参包 `...`。转发形参限制见 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward)。
- `AttrItem` 和 `Decorator` 的 `MetaPath` 前缀仅用于模块限定。末段在属性位置须绑定到内置属性或 `AttributeDecl`，在装饰器位置须绑定到 `DecoratorDecl`。模块和声明均可使用 [`basic-module-path`](01-basic-concepts.md#basic-module-path) 规定的导入别名。`using` 类型别名不能用作挂载名称，即使它指向属性生成的[记录类型](#attr-runtime-tag)。
- 泛型 `AttributeDecl` 和 `DecoratorDecl` 的模板实参可在挂载处用 `GenericArgs` 指定，或按 [`gen-deduction`](07-generics.md#gen-deduction) 推导。
- 解析路径后检查 `target`、`scope` 和 `repeatable`，再按签名限制绑定位置实参和命名实参，补全默认值。无形参或所有形参均有默认值时可省略括号，写作 `#[Name]`。
- 非依赖实参在编译期求值。挂载在泛型模板上的属性若实参依赖外层模板参数，定义期标记 `isEvaluated = false`，推迟到各单态化实例化点求值和校验。属性的求值顺序及装饰器的执行时机与实参要求见 [`meta-expand-order`](#meta-expand-order)。
- 多变体 `EnumCaseDecl` 的属性附着到每个变体。例如 `#[myAttr] case A, B;` 同时标注 `A` 和 `B`。
- 挂在 `LambdaHeader` 上的 `#[allow(...)]` 只对该 Lambda 的形参、函数体和其中的展开产物生效，不影响外层作用域。[捕获初始化表达式](04-calls-and-lifecycle.md#closure-type-anon)仍使用外层的告警设置。

### attr-meta-enums

**`AttributeDecl` / `DecoratorDecl` 元选项与内置枚举** `[DONE]`

`MetaOption` 拒绝重复键、未知键和空列表。枚举值写作 `Enum.Variant`，归属与消歧见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)。

| 键 | 适用声明 | 取值与默认行为 |
| --- | --- | --- |
| `target` | 属性、装饰器均必填 | 一个 `MetaTarget` 或非空列表 |
| `scope` | 属性、装饰器 | `DeclScope.TopLevel`、`Member`、`Local` 或其列表，默认不限层级 |
| `role` | 仅生成代码的装饰器必填 | `DecoratorRole.Member`、`Augment`、`TopLevel` 或 `Wrap`。静态校验型装饰器禁止指定 |
| `retention` | 仅属性 | 按声明顺序为 `AttrRetention.Comptime`（默认）、`AttrRetention.Runtime` |
| `repeatable` | 仅属性 | 编译期 `bool`，默认 `false`。装饰器允许重复挂载 |

`scope` 与目标层级无交集时报错，例如 `target = MetaTarget.Field, scope = DeclScope.TopLevel`。

**`MetaTarget` 的取值与通配**

`std.builtin.MetaTarget` 的完整声明如下，判别值按 [`type-enum-discriminant`](02-types-and-conversions.md#type-enum-discriminant) 依声明顺序确定。

```ink-signature
public enum MetaTarget {
    case Struct, Class, Union, Enum, Interface, TypeAlias, Extend, Attribute, Decorator;
    case TopLevelVar, TopLevelFunc, Field, MemberFunc, InterfaceFunc, LocalFunc, EnumCase;
    case MemberType, MemberTypeAlias, LocalType, LocalTypeAlias;
    case Import, FuncType, Lambda, FuncBody;
    case TopLevelDecl, TypeMember, InterfaceMember, AnyFunc, LocalDecl;
}
```

- 声明视图的 `kind` 返回具体声明种类。类型和别名按种类匹配所有合法层级，`MemberType`、`MemberTypeAlias`、`LocalType`、`LocalTypeAlias` 仅用于筛选位置。例如顶层、成员和局部 `using` 的 `kind` 均为 `TypeAlias`，嵌套接口为 `Interface`。
- `scope` 按展开后的直接声明位置取值。模块顶层为 `TopLevel`，类型、接口或 `extend` 定义体内为 `Member`，局部块内为 `Local`。例如局部结构体自身为 `Struct` / `Local`，其中的方法为 `MemberFunc` / `Member`。装饰器生成顶层声明时另按 [`meta-decorator-slots`](#meta-decorator-slots) 检查宿主链。

下表的五个通配目标只用于筛选，不作为 `kind` 返回。匹配范围以本表为准，与[主文法](../Ink-grammar-Rules.bnf)中的同名产生式相互独立。表中每个成员也可单独指定。

| 通配目标 | 匹配成员 |
| --- | --- |
| `TopLevelDecl` | 仅模块顶层的 `TopLevelVar`、`TopLevelFunc` 和枚举中从 `Struct` 到 `Decorator` 的九种声明，不含 `Import` |
| `TypeMember` | `Field`（实例与静态字段）、`MemberFunc`、`EnumCase`、`MemberType`、`MemberTypeAlias` |
| `InterfaceMember` | `InterfaceFunc` |
| `AnyFunc` | `TopLevelFunc`、`MemberFunc`、`InterfaceFunc`、`LocalFunc` |
| `LocalDecl` | `LocalFunc`、`LocalType`、`LocalTypeAlias`。局部变量不接受属性或装饰器 |

- 仅属性可指定 `Import`、`EnumCase`、`Lambda` 或 `Decorator`。
- `MetaTarget.FuncType` 仅供[内置属性](#attr-model) `#[abi(...)]` 使用。`AttributeDecl` 或 `DecoratorDecl` 的 `target` 单独指定该值或在列表中包含该值时，语义检查在声明处报编译错误。自定义属性直接挂在 `FuncType` 上时，语义检查在挂载处报编译错误。
- `FuncBody` 仅供 `DecoratorRole.Wrap` 使用。装饰器的通配目标自动排除仅限属性的位置，其他限制按 [`meta-decorator-slots`](#meta-decorator-slots) 检查。

```ink
// 假定目标支持 C ABI
attribute[target = MetaTarget.Field] Callback;
// attribute[target = MetaTarget.FuncType] Tag;  // 编译错误，声明指定了内置属性专用目标
struct Hooks {
    #[Callback] var onTick: #[abi("C")] func(i32) -> void; // Callback 标注字段，abi 指定函数类型的调用约定
    // var onStop: #[Callback] func(i32) -> void;          // 编译错误，自定义属性挂在函数类型上
}
```

### attr-runtime-tag

**`retention = AttrRetention.Runtime` 运行期 Tag 值类型** `[DONE]`

每个 `AttributeDecl` 生成同名 `struct`，继承声明的可见性和泛型参数，形参成为 `public const` 字段。模板类型参数不占运行期字段，模板值参数以编译期值参与实例化。

- 默认 `AttrRetention.Comptime` 生成[`ct-only-types`](#ct-only-types) 规定的纯编译期类型，允许 `type`、`Code[Kind]` 等形参，合成全形参 `comptime __init__`，不进入运行期二进制。
- `AttrRetention.Runtime` 生成普通只读值类型。构造器保留全部形参及默认值，包括通常会被 [`init-default-synth`](04-calls-and-lifecycle.md#init-default-synth) 排除的带默认值 `const` 字段。运行期可按可见性用位置或命名实参构造，可拷贝、传参、返回或用 `orelse` 提供默认值。

**运行期 Tag 在声明时检查每个形参类型**，泛型属性在具体实例化时检查。即使实际值为 `null` 或空切片，所有按值嵌套的元素和字段也必须符合下表。

| 类别 | 规则 |
| --- | --- |
| 允许的基本类型 | 运行期基础标量、`string`、纯标量 `enum`、非 Ink ABI 单槽裸函数指针和 `RuntimeTypeInfo` |
| 只读指针 | `*const T` / `*const Interface`，被指目标须为无内部可变性的运行期类型，允许指向静态只读 `class` 对象或接口 |
| 递归检查 | 静态只读 `slice[T]`、`?T`、`array`、`tuple`、`struct` 和 `union`。`union` 另须满足 [`mem-union-pod`](03-memory-and-ownership.md#mem-union-pod) |
| 禁止按值使用 | 纯编译期、不可移动、有内部可变性或用户析构的类型，以及 `class`、Ink ABI 的 `func` 和 `func_ptr`、引用、`mut_slice[T]`、可变指针（含接口指针） |

**挂载时检查实际值**。非空裸函数指针必须指向无捕获的静态函数，非空只读指针必须满足 [`ct-materialize`](#ct-materialize) 的只读静态符号重定位条件。接口指针指向的具体对象也不得含内部可变性。检查通过后，属性值可物化为只读静态常量。

### reflect-runtime

**`#[reflect]` 运行期反射与只读查询 API** `[DONE]`

`#[reflect]` 的合法目标见 [`attr-model`](#attr-model)。用于运行期属性时，反射对象是同名 Tag 记录类型。泛型声明为每个运行期实例分别生成静态 `RuntimeTypeInfo`，跳过纯编译期实例。

未标注且未被用户物化引用的普通类型，以及默认保留在编译期的属性，不生成字段、方法和 Tag 反射表。动态分派、类型测试、转型与析构所需的虚表头和接口表仍保留。运行期 Tag 可由装饰器或编译期代码独立收集并物化到用户静态表，无需 `#[reflect]`。

**反射查询原语**的归属见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)。

- `runtimeTypeInfo(T) -> RuntimeTypeInfo` 要求具体类型或已实例化接口 `T` 标注 `#[reflect]`，否则编译错误。它返回静态只读元数据句柄。编译期只允许传递、判等或物化该句柄，查询结构使用 `typeInfo(T)`。
- `runtimeTypeOf(obj) -> ?RuntimeTypeInfo`、`runtimeSizeOf(obj) -> usize`、`runtimeAlignOf(obj) -> usize` 仅限运行期，接受非空多态 `class` 值、引用、指针或非空接口存在类型（含只读形态）。可空指针须先解包。
- 三项动态查询对 `class` 对象读取当前 `vptr` 指向的虚表，对接口视图按 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism) 选择有效表。
- `runtimeTypeOf` 读取表头 `rtti_ptr`，动态类型未标注 `#[reflect]` 时返回 `null`。尺寸与对齐分别读取 `size` / `align`，无需该属性。多态对象回收前取得尺寸、对齐和数据地址的时机见 [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete)。

以下是 `std.builtin` 运行期内建 API 摘要，省略内建方法体。反射句柄为只读的运行期类型，无堆分配，只能通过上述原语与查询方法获取，禁止直接构造。

| 判定 | 规则 |
| --- | --- |
| 成员清单、同名查找、Tag 查询 | [`reflect-runtime-lookup`](#reflect-runtime-lookup) |
| 字段偏移、指针访问与可写性 | [`reflect-runtime-field`](#reflect-runtime-field) |
| 句柄判等、枚举判别值、接口列表 | [`reflect-identity`](#reflect-identity)、[`reflect-enum`](#reflect-enum)、[`reflect-interfaces`](#reflect-interfaces) |

```ink-signature
public enum RuntimeTypeKind {
    case Struct, Class, Union, Enum, Interface;
}

public struct RuntimeTypeInfo {
    public func name(&const self) -> string;
    public func kind(&const self) -> RuntimeTypeKind;
    public func size(&const self) -> usize;
    public func align(&const self) -> usize;
    public func baseType(&const self) -> ?RuntimeTypeInfo;
    public func directInterfaces(&const self) -> slice[RuntimeTypeInfo];
    public func allInterfaces(&const self) -> slice[RuntimeTypeInfo];
    public func fields(&const self) -> slice[RuntimeFieldInfo];
    public func methods(&const self) -> slice[RuntimeMethodInfo];
    public func tagStorageIsSigned(&const self) -> ?bool;
    public func variants(&const self) -> slice[RuntimeVariantInfo];
    public func tags(&const self) -> slice[RuntimeTagInfo];

    public func findField(&const self, name: string) -> ?RuntimeFieldInfo;
    public func findMethod(&const self, name: string) -> ?RuntimeMethodInfo;
    template[T: type]
    public func findTag(&const self) -> ?*const T;
}

public struct RuntimeFieldInfo {
    public func name(&const self) -> string;
    public func offset(&const self) -> usize;
    public func size(&const self) -> usize;
    public func align(&const self) -> usize;
    public func fieldType(&const self) -> ?RuntimeTypeInfo;
    public func isPublic(&const self) -> bool;
    public func isConst(&const self) -> bool;
    public func isMutable(&const self) -> bool;
    public func isPacked(&const self) -> bool;
    public func isRef(&const self) -> bool;
    public func tags(&const self) -> slice[RuntimeTagInfo];

    template[T: type]
    public func findTag(&const self) -> ?*const T;

    template[T: type]
    public func getPtr(&const self, obj: *const u8) -> ?*const T;
    template[T: type]
    public func getMutPtr(&const self, obj: *u8) -> ?*T;

    public func rawPtrConst(&const self, obj: *const u8) -> *const u8;
    public func rawPtrMut(&const self, obj: *u8) -> ?*u8;
}

public struct RuntimeMethodInfo {
    public func name(&const self) -> string;
    public func isPublic(&const self) -> bool;
    public func isStatic(&const self) -> bool;
    public func isVirtual(&const self) -> bool;
    public func paramCount(&const self) -> usize;
    public func tags(&const self) -> slice[RuntimeTagInfo];

    template[T: type]
    public func findTag(&const self) -> ?*const T;
}

public struct RuntimeVariantInfo {
    public func name(&const self) -> string;
    public func isSigned(&const self) -> bool;
    public func signedVal(&const self) -> i64;
    public func unsignedVal(&const self) -> u64;
    public func tags(&const self) -> slice[RuntimeTagInfo];

    template[T: type]
    public func findTag(&const self) -> ?*const T;
}

public struct RuntimeTagInfo {
    public func name(&const self) -> string;
    public func tagType(&const self) -> ?RuntimeTypeInfo;
    public func rawData(&const self) -> *const u8;

    template[T: type]
    public func asPtr(&const self) -> ?*const T;
}
```

#### reflect-runtime-lookup

**类型、成员和 Tag 查询**

`RuntimeTypeInfo` 对接口的 `size()` 与 `align()` 均返回 `0`。`baseType()` 和 `RuntimeFieldInfo.fieldType()` 分别在基类和字段类型标有 `#[reflect]` 时返回相应句柄，否则返回 `null`。

| 查询 | 返回内容 | 查找时的选择 |
| --- | --- | --- |
| `RuntimeTypeInfo.fields()` | 只列实例字段，`enum` 返回空切片。派生类按布局偏移顺序包含全部继承实例字段，即使基类未标 `#[reflect]` | `findField(name)` 遇到派生类与跨模块基类私有字段同名时，优先返回最派生类字段 |
| `RuntimeTypeInfo.methods()` | 在 [`TypeInfo.methods`](#meta-reflect-members) 的清单中只保留非泛型运行期方法，排除所有 `extend` 方法 | `findMethod(name)` 返回声明序首个同名方法。遍历同名重载用 `methods()` |
| `RuntimeTypeInfo.tags()` | 挂载在类型上的 [Runtime Tag](#attr-runtime-tag) 清单 | `findTag[T]()` 按声明顺序返回首个类型匹配的 Tag 的静态只读指针。遍历重复挂载项用 `tags()` |

- `RuntimeMethodInfo.paramCount()` 等于对应的 [`MethodInfo.params.len()`](#meta-reflect-signature)。`isVirtual()` 见同一规则。
- `RuntimeTagInfo.tagType()` 在 Tag 记录类型标有 `#[reflect]` 时返回非空句柄。`asPtr[T]()` 核对记录的 [`type_id`](09-layout-and-ffi.md#ffi-aot-vm-boundary)，与 `T` 精确匹配时返回静态只读指针，否则返回 `null`。

#### reflect-runtime-field

**`RuntimeFieldInfo` 的字段地址与类型检查**

`offset()` 给出目标 ABI 下的字段字节偏移。`isPacked()` 对 [`#[packed]` 宿主](09-layout-and-ffi.md#layout-packed)的实例字段为 `true`。`isRef()` 标识引用字段，包括 `&T`、`&const T`、`&Interface` 和 `&const Interface`。内部可变性见 [`meta-reflect-members`](#meta-reflect-members)。

调用 `getPtr[T]` 或 `getMutPtr[T]` 时，调用方须保证 `obj` 指向合法宿主实例。两者核对字段的 [`type_id`](09-layout-and-ffi.md#ffi-aot-vm-boundary)。若类型与 `T` 不匹配、`isPacked()` 或 `isRef()` 为 `true`，均返回 `null`，避免未对齐访问或越过引用槽。

| 方法 | 其余情况 |
| --- | --- |
| `getPtr[T](obj)` | 返回指向该字段的只读指针 |
| `getMutPtr[T](obj)` | `const` 字段返回 `null`，`var` 字段（含 `#[mutable]`）返回可写指针 |

`rawPtrConst(obj)` 和 `rawPtrMut(obj)` 直接按偏移返回字节指针，不检查字段类型。前者返回只读指针。后者对 `const` 字段返回 `null`，对 `var` 字段（含 `#[mutable]`）返回非空可写指针。

#### reflect-identity

**运行期反射句柄的身份**

两个同种句柄相等，当且仅当表中对应行的各项身份信息都相同。查询宿主是执行成员查询的 `RuntimeTypeInfo` 所表示的类型，可能与成员的声明类型不同。类型身份使用 [`ffi-aot-vm-boundary`](09-layout-and-ffi.md#ffi-aot-vm-boundary) 的 `type_id`，包括具体泛型实参。

| 句柄 | 身份信息 |
| --- | --- |
| `RuntimeTypeInfo` | 所表示的类型身份 |
| `RuntimeFieldInfo` | 查询宿主身份、实际声明字段的类型身份、字段名 |
| `RuntimeMethodInfo` | 查询宿主身份、覆写和接口方法合并后的方法条目身份 |
| `RuntimeVariantInfo` | 枚举类型身份和[变体判别值](02-types-and-conversions.md#type-enum-discriminant) |
| `RuntimeTagInfo` | 挂载目标的句柄种类和完整身份、具体属性记录类型身份、在该目标上同类型属性按展开后声明顺序的挂载序号 |

方法声明由声明类型身份、方法名和 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 的重载维度区分。按 [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch) 合并覆写时取最派生的声明。按 [`iface-disambig`](06-oop-and-interfaces.md#iface-disambig) 将多个接口声明合为一项时，以合并后的签名和来源声明身份集合标识该项。不同继承路径不会产生额外身份。

- 在同一宿主上，`findField`、`findMethod` 的非空结果与对应列表中命中的条目相等。同名重载对应不同的方法条目。
- 若 `Base` 和 `Derived` 都标有 `#[reflect]`，`Derived` 继承了 `Base.x`，从两者分别查得的 `x` 句柄不相等。同一 `union` 的不同字段即使偏移相同也不相等。
- `tagType()` 返回 `null` 时，属性记录类型仍有内部身份。同一目标重复挂载两次完全相同的可重复属性，两个 Tag 句柄也不相等。

### reflect-enum

**枚举判别值与存储类型的反射** `[DONE]`

对 `TypeKind.Enum`，`TypeInfo.tagType` 返回 [`type-enum-discriminant`](02-types-and-conversions.md#type-enum-discriminant) 的定型类型，`TypeInfo.tagStorageType` 返回 [`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag) 的存储类型。没有存储类型时后者为 `null`。其他种类的两个字段均为 `null`。

`RuntimeTypeInfo.tagStorageIsSigned()` 在有判别值存储类型时返回其是否有符号，否则返回 `null`。`size()` 始终给出枚举对象的字节数，包括没有判别值存储类型的[空枚举](09-layout-and-ffi.md#layout-enum-tag)。

`DiscriminantValue` 的字段和 `RuntimeVariantInfo` 的同名方法都描述变体的定型判别值。`isSigned` 取决于 `tagType` 的符号性。`signedVal` 和 `unsignedVal` 分别返回该值按 [`conv-cast`](02-types-and-conversions.md#conv-cast) 转换为 `i64` 和 `u64` 的结果，两者均可读取。例如判别值为 `-1` 时，`unsignedVal` 为 `u64.MAX`。

下表假设每个枚举都标有 `#[reflect]`。最后一列查询变体 `A`，空枚举没有可查询的变体。

| 声明 | `tagType` | `tagStorageType` | `tagStorageIsSigned()` | `isSigned()` |
| --- | --- | --- | --- | --- |
| `enum E { case A = 255; }` | `i64` | `u8` | `false` | `true` |
| `#[tag(usize)] enum U { case A; }` | `usize` | `usize` | `false` | `false` |
| `enum Empty {}` | `i64` | `null` | `null` | — |
| `#[tag(i16)] enum Reserved {}` | `i16` | `i16` | `true` | — |

`E.A` 的存储字节为 `0xFF`。`cast[i64](E.A)`、`signedVal()` 和 `unsignedVal()` 的数值均为 `255`。

### reflect-interfaces

**直接接口与全部接口** `[DONE]`

`TypeInfo` 的接口字段和 `RuntimeTypeInfo` 的同名方法共用以下规则，运行期另按 `#[reflect]` 过滤。先按 [`meta-expand-order`](#meta-expand-order) 展开主定义，再按 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism) 检查接口列表。

- `directInterfaces` 按[展开后的声明顺序](#meta-expand-order)列出当前类型直接实现的接口。对 `interface` 列出直接父接口。显式列出的接口即使已从基类继承也保留，只有间接路径的接口不列入。
- `allInterfaces` 还包括从各级基类继承的接口以及所有传递父接口。结果不含查询类型自身。

两表均按规范类型身份去重，同一泛型接口的不同具体实例分别保留。直接接口保留首次出现的位置。全部接口按子接口在父接口之前的拓扑顺序排列，按以下方式确定并列项的顺序。

1. 先将当前类型的直接接口按顺序加入队列。若有基类，再沿基类链由近到远追加各级基类的直接接口。按入队顺序遍历队列，将每个接口的直接父接口依次追加到队尾。每个接口只入队一次。
2. 每次从尚未输出且所有子接口均已输出的接口中，选取最早入队的一项。只考虑队列内的继承关系。

运行期分别从排好序的两张表中保留标有 `#[reflect]` 的接口，按原顺序返回其句柄。未标注的接口或基类不截断遍历。查询返回静态只读切片。

例如 `IB` 和 `IC` 都继承 `IA`，`ID` 按顺序继承 `IB`、`IC`。只有 `ID` 和 `IA` 标有 `#[reflect]`。`Base` 直接实现 `IB`，`Derived` 继承 `Base` 并直接实现 `IC`。另有 `class D : Base, IA {}` 和 `struct S : IA, IB {}`。下表用接口名表示类型或句柄。

| 查询对象 | `directInterfaces` | `allInterfaces` |
| --- | --- | --- |
| `typeInfo(ID)` | `[IB, IC]` | `[IB, IC, IA]` |
| `runtimeTypeInfo(ID)` | `[]` | `[IA]` |
| `typeInfo(Derived)` | `[IC]` | `[IC, IB, IA]` |
| `typeInfo(D)` | `[IA]` | `[IB, IA]` |
| `typeInfo(S)` | `[IA, IB]` | `[IB, IA]` |
