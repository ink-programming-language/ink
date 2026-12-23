# 08. 编译期求值、元编程与属性声明 `[DONE]`

本册规定哪些值仅能用于编译期、哪些值可物化到运行期，以及条件裁剪、模板展开、装饰器和属性的检查与求值时机。[编译期反射](10-reflection.md#meta-reflect-comptime)和[运行期反射](10-reflection.md#reflect-runtime)分别规定两个阶段的查询 API。

相关语法见[主文法](../Ink-grammar-Rules.bnf)和[预处理文法](../Ink-Preprocessor-Rules.bnf)。

---

## 1. 纯编译期类型与跨期物化边界

### ct-only-types

**纯编译期类型清单与 `IsComptimeOnly` 传染** `[DONE]`

- **纯编译期类型封闭清单**：
  - `std.builtin` 的 `type`、`Code[Kind]` 以及 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved) 中“编译期枚举”和“编译期反射与装饰器”两组的全部类型。
  - 显式声明为 `comptime lambda` 的[匿名闭包类型](04-calls-and-lifecycle.md#closure-type-anon)。
  - [`retention`](#attr-meta-enums) 为 `AttrRetention.Comptime` 的 `AttributeDecl` 生成的元数据记录类型。
  - 未定型编译期数字的类型 `comptime_int` 和 `comptime_float` 不可在源码中拼写，也不进入 Prelude。
- **传染规则与编译期上下文边界**：
  - `struct`、`class` 和 [`union`](03-memory-and-ownership.md#mem-union-pod) 的任一实例字段为纯编译期类型时，宿主也为 `IsComptimeOnly`。判定与当前活跃字段无关。例如 `struct Meta { const t: type; }` 合法，`Meta` 只能在编译期使用。`static comptime const` 不影响宿主类型。
  - 该属性递归传播到依赖纯编译期类型的派生类、指针、引用、切片、数组（含零长数组）、元组，以及参数或返回类型含纯编译期类型的 `FuncType`。
  - 普通 `lambda` 在模板代入、包展开和[签名推导](04-calls-and-lifecycle.md#closure-type-inference)后检查[实际捕获槽](04-calls-and-lifecycle.md#closure-type-anon)（含引用捕获）、形参和返回类型。其中任一类型为 `IsComptimeOnly`，匿名闭包类型即为 `IsComptimeOnly`，否则为运行期类型。构造闭包时的求值阶段不影响判定。能否将闭包值带到运行期另按 [`ct-materialize`](#ct-materialize) 检查。
  - 纯编译期类型不得出现在运行期存储或运行期函数签名中。接口声明和实现的限制分别见 [`iface-class-ref-self`](06-oop-and-interfaces.md#iface-class-ref-self) 和 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)。
  - 满足以下任一条件的函数、方法或闭包只在编译期可用，没有运行期入口，不生成运行期代码与链接符号。
    - 显式声明为 `comptime func`。
    - 匿名闭包类型为 `IsComptimeOnly`。这种闭包也只能在[编译期求值上下文](#ct-eval-forms)中构造。
    - 泛型函数或方法实例的签名（含接收者）涉及纯编译期类型，如 `slice[FieldInfo].len()`。
    - 非泛型方法定义在纯编译期类型的主定义内，包括静态方法、构造器、初始化钩子、拷贝构造、赋值协议与析构方法。
  - 如 `typeName[FieldInfo]() -> string` 的签名仅含运行期类型，且函数体仅在编译期子上下文使用该模板参数，仍可在运行期调用。异步声明、生成器及其实例的运行期资格见 [`async-declaration`](11-coroutines-and-async.md#async-declaration) 和 [`async-generators`](11-coroutines-and-async.md#async-generators)。

| 位置 | 持有纯编译期值的方式 |
| --- | --- |
| 模块顶层、静态字段 | 分别使用 `comptime const`、`static comptime const` |
| 普通运行期函数，包括 `comptime if / for` 展开产物 | 局部声明使用 `comptime const` 或 `comptime var`，循环头见 [`ct-for`](#ct-for) |
| 仅编译期可用的函数、方法或闭包，以及 `decorator` 和 `comptime { ... }` 的求值帧 | 普通局部 `var` / `const` 和普通循环均可使用 |

在 `comptime { ... }` 中分别声明 `const f = lambda[t = i32]() => t == i32;` 和 `const g = lambda(x: type) => x;`，前者捕获 `type` 值，后者无捕获。[反射](10-reflection.md#meta-reflect-comptime)查询 `typeInfo(typeof(f)).isComptimeOnly` 和 `typeInfo(typeof(g)).isComptimeOnly` 均得到 `true`。

沿用 [`Slot[T]`](03-memory-and-ownership.md#mem-union-pod)。即使 `Slot[type]` 的活跃字段是 `empty`，包含它的结构体也只能在编译期使用。

```ink
struct Selection { var slot: Slot[type]; }
func inspectSelection() -> void {
    // var bad = Selection(slot = Slot[type]());  // 编译错误，普通运行期局部变量不能保存该类型
    comptime {
        const selected = Selection(slot = Slot[type]());
        if (!typeInfo(typeof(selected)).isComptimeOnly) { compileError("expected a compile-time type"); }
    }
}
```

`retention = AttrRetention.Runtime` 生成的普通记录类型见 [`attr-runtime-tag`](#attr-runtime-tag)。

### ct-materialize

**跨期物化边界与 `comptime` 确定性求值约束** `[DONE]`

**编译期执行限制**

普通函数或方法（含泛型实例和各生命周期协议方法）若在当前编译单元可见或其定义模块已导出可供编译期求值的函数体，且没有 `#[linkImport]` 或外部 ABI，可参与编译期求值。以下限制只检查实际执行路径，适用于所有编译期求值（含 [`basic-global-init`](01-basic-concepts.md#basic-global-init) 中的静态初始化与显式 `comptime(...)`）。执行下列操作时报编译错误。

- 创建[协程帧](11-coroutines-and-async.md#async-call)、[驱动任务执行](11-coroutines-and-async.md#async-execution)或推进[生成器](11-coroutines-and-async.md#async-generators)，包括通过函数值或函数指针间接触发这些操作。仅用 [`typeof`](#ct-typeof) 查询调用结果不会创建帧。
- 调用 `p.addr()`、`ptrAddr`、`ptrData`、[`p.byteOffset`、`p.alignUp`](../std/core.md#指针运算)、`(*T).fromAddr`、`ptrCast` 或 `constCast`。
- 对不属于同一分配的指针做有序比较。来源包括局部槽位、堆分配和静态符号，空指针没有分配来源。
- 将指向 `comptime const` 物化所得只读副本的指针与非空指针做 `==` / `!=` 比较。`#[linkImport]` 符号也不能与另一个 `#[linkImport]` 符号或 `#[linkExport]` 符号判等。
- 解引用空指针或静态符号指针，或经 `ConstPlace` 修改 [`#[mutable]` 字段](03-memory-and-ownership.md#place-const-value)。
- 调用 `#[linkImport]` 函数，或读取任何[运行期全局变量或非 `comptime` 静态字段](01-basic-concepts.md#basic-global-init)的值（含 `#[linkImport]` 与由 Ink 定义的运行期 `const` / `var`）。
- 写入运行期静态存储，包括全局变量、非 `comptime` 静态字段及其子对象。直接写入、经别名写入和被调函数中的写入均按实际目标判定。在本次求值的结果槽中构造初值、将结果物化到静态存储或取得静态符号地址，均不算此类写入。

[单槽函数指针调用](04-calls-and-lifecycle.md#closure-fn-value)和[转为双槽函数值](02-types-and-conversions.md#conv-implicit-callable)各自规定判空时机。

[判空](05-expressions-and-flow.md#op-builtin-eq-string)无须比较两个非空地址。同一个有目标布局的静态对象可比较 `&g == &g`。两个不同的静态对象均有目标布局、由 Ink 定义且未标注 [`#[linkImport]`](09-layout-and-ffi.md#ffi-link-symbol) 时，可以比较 `&g1 != &g2`。

**局部与堆槽位**

编译期堆可存放纯编译期类型，分配时不调用用户的 [`#[globalAllocator]`](03-memory-and-ownership.md#mem-new-delete)。编译期允许创建、移动和析构 RAII 对象，可使用配对的 [`new` / `delete`、`allocBuffer` / `freeBuffer`](03-memory-and-ownership.md#mem-new-delete) 和 [`allocArray` / `freeArray`](../std/memory.md#动态堆数组)。

同帧局部指针和编译期堆指针允许类型化步进 `ptr.add(i)`、同源比较和合法解引用。纯编译期类型的寻址见 [`ct-slot-addressing`](#ct-slot-addressing)。

对局部存储和编译期堆，直接访问和经指针或引用访问同一槽位时，观察到的初始化状态相同。槽位的初始化状态与[绑定移出](03-memory-and-ownership.md#mem-raii-move)及[绑定重建](03-memory-and-ownership.md#mem-raii-assign)分别判定。经别名访问还须按 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime) 检查借用是否有效。写入时还须检查[实际目标的只读限制](03-memory-and-ownership.md#escape-ub-contract)。对 `union` 按 [`mem-union-pod`](03-memory-and-ownership.md#mem-union-pod) 检查成员访问、构造定位和清理责任，违反要求报编译错误。构造 `struct` 和 `class` 时，按 [`init-definite`](04-calls-and-lifecycle.md#init-definite) 检查字段访问，按 [`init-complete`](04-calls-and-lifecycle.md#init-complete) 确定完整对象槽的就绪时机。

访问的对象须存活、在界且类型匹配。不得读取或搬移未初始化槽中的值，也不得将这种槽位当作已有对象更新。禁止重复释放。覆盖、原地构造与释放须遵守 [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete)，释放动态数组还须满足 [`freeArray` 的要求](../std/memory.md#动态堆数组)。违反上述要求或以下任一规则时报编译错误。

- [原地构造 `new[ptr] T(...)`](03-memory-and-ownership.md#mem-new-delete) 要求槽位的实际类型与 `T` 完全相同。[手动移出](03-memory-and-ownership.md#mem-raii-move)时按实际槽位核对类型，禁止从静态符号手动移出。[标准库缓冲元素搬出](03-memory-and-ownership.md#mem-buffer-take)另按其专用入口检查。
- [普通赋值](03-memory-and-ownership.md#mem-raii-assign)按写入方式检查槽位。首次初始化或重建成功后登记为已初始化。更新已有对象时全程执行[目标寿命约束](03-memory-and-ownership.md#mem-raii-assign)，包括经别名操作的情形。经基类视图写入时访问原槽内的基类子对象。右值槽与已经移出的原槽分别记录寿命及清理责任。
- 对未初始化槽执行析构（包括重复析构）报编译错误，平凡类型也不例外。这一限制也适用于[绑定移出、手动移出](03-memory-and-ownership.md#mem-raii-move)或[显式析构](04-calls-and-lifecycle.md#drop-raii-aggregate)后尚未恢复的槽位。
- 执行[局部自动清理](04-calls-and-lifecycle.md#drop-order)时须满足[槽位恢复要求](04-calls-and-lifecycle.md#drop-rebuild)。

下例中 `x` 和 `*p` 表示同一槽位。单独启用任一注释行，或删去重建语句，都会在编译期求值时报错。

```ink
#[nonmovable] struct Pin { var n: i32; }

comptime {
    var x = Pin(n = 1);
    const p = &x;
    // _ = new[p] Pin(n = 2); // x 仍存活，不可覆盖
    x.__deinit__();
    // _ = (*p).n + 1;        // 读取未初始化槽
    // (*p).__deinit__();     // 重复析构
    const addr = &x;         // 仅定位可恢复的存储
    const fresh = new[addr] Pin(n = 2);
    _ = (*fresh).n + 1;     // 3，使用重建返回的指针
    // _ = (*p).n + 1;       // 编译错误，显式析构前的旧借用已失效
}
```

**编译期访问切片与字符串**

调用[切片方法](../std/builtin.md#切片)和[字符串方法](../std/string.md#字节视图)时，读取视图字段本身不要求访问元素。切片保留原存储的来源、起点与当前长度，纯编译期元素按 [`ct-slot-addressing`](#ct-slot-addressing) 定位。借用元素时仍须检查实际槽位。无检查下标的编译期限制见 [`getUnchecked`](../std/core.md#无检查借用)。

字面量和编译期求得的字符串具有已知的只读字节序列。在其有效期内可通过 [`bytes()`](../std/string.md#字节视图) 读取这些字节。这不允许解引用仅代表运行期地址的静态符号。物化时分别使用下文的字符串与切片规则。

**只读串封存**。编译期结果作为只读常量保存时（含局部 `comptime const` 完成初始化时），递归封存其中的 `string` 值，包括聚合的活跃成员、泛型值实参、属性记录和保存为常量的捕获。此后在该串上调用 `bytes()` 借用[静态字符串](02-types-and-conversions.md#type-string)的只读字节，无须先把串本身用于运行期。仅计算出内容、按内容去重或借用视图都不封存原串。

封存不改变已取得的指针或切片的来源。封存前对动态串建立且仍有效的编译期借用保留原分配身份，按[原借用寿命](03-memory-and-ownership.md#escape-lifetime)检查，不能据此跨期物化。例如 `comptime const S = "a" + "b";` 之后，运行期位置的 `comptime(S.bytes())` 合法。换作 `comptime(("a" + "b").bytes())`，即使先查询过 `S`，非空视图仍因来自临时动态串而报编译错误。

```ink
comptime {
    const text = "界";
    const view = text.bytes();
    if (view.len() != 3 || view[0] != 0xE7) { compileError("unexpected UTF-8 view"); }
    if ("".bytes().asPtr() != nullptr) { compileError("expected an empty slice"); }
}
```

**物化时机、快照提取与泄漏检查**

编译期值仅在需要运行期表示时物化，按目标落位分为两类。

- **只读共享物化**：编译期绑定（`comptime const`、`static comptime const`、[`comptime var` 的运行期快照](#ct-var-scope)、[`comptime for` 路径 A 借用元素](#ct-for)）在运行期读取或取址、运行期表达式位置的 [`quote` 常量插值](#meta-quote-hygiene)，以及 [`AttrRetention.Runtime` 属性记录](#attr-runtime-tag)。结果生成立即数或只读静态存储实例，进程退出时不执行 `__deinit__`。
- **独立目标槽物化**：满足[静态初始化](01-basic-concepts.md#basic-global-init)条件的运行期全局变量与非 `comptime` 静态字段初值，以及运行期位置静态类型非 `void` 的内联 [`comptime(expr)`](#ct-eval-forms)。结果按目标布局就地初始化对应的静态存储槽或调用点运行期槽。

每次独立求值（单个 `comptime const`、`comptime(expr)`、`comptime { ... }`、全局静态初始化器、装饰器或属性）按以下顺序完成。

1. 在原地点分类下取得所需结果，按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 和[初始化规则](03-memory-and-ownership.md#mem-raii-assign)检查按值取得的能力。已有左值须能执行所需的拷贝，右值可以直接构造进结果槽。`comptime(expr)` 的外层地点分类不改变 `expr` 的取值要求。只读共享存储本身的建立、取址和借用不要求整体按值读取。按 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime) 保持语句级临时对象存活。
2. 如需物化，先按所属物化类别检查目标静态类型，再按目标布局和下文各类型的规则从存活结果中递归提取与求值帧脱钩的静态值快照，对齐填充字节全部补零。物化已求得的对象时不重复执行[构造器和初始化钩子](04-calls-and-lifecycle.md#init-complete)，不触发移动或拷贝协议，也不移出已有编译期绑定。
3. 按 [`drop-order`](04-calls-and-lifecycle.md#drop-order) 清理本次求值期满的局部对象与临时对象，不向运行期移交编译期析构责任。清理后检查本次求值留下的未释放堆块，除[跨语句局部绑定](#ct-var-scope)保留者外均报编译错误。模块常量与 `static comptime const` 本身不能保留堆块。

例如，沿用 [`Counter`](04-calls-and-lifecycle.md#init-definite)，`var c = comptime(Counter());` 在编译期执行 `__init__` 后得到 `n = 2`，运行期的 `c.n` 初值仍为 `2`。下例对比结果快照提取与临时对象的编译期析构。

```ink
struct TempScope {
    var step: i32;
    func __deinit__(&self) -> void { self.step = 0; }
}

struct BadGuard {
    var id: i32;
    func __deinit__(&self) -> void { _ = ptrAddr(&self.id); }
}

func materializeDemo() -> i32 {
    // var g = comptime(TempScope(step = 1));   // 编译错误，含用户 __deinit__ 的类型禁止物化
    // var bad = comptime(BadGuard(id = 1).id); // 编译期析构临时 BadGuard 时调用 ptrAddr，报编译错误
    return comptime(TempScope(step = 42).step); // 提取 i32 快照 42，随后在编译期析构临时 TempScope
}
```

**可物化类型与实际值**

目标静态类型及其按值嵌套的所有数组元素（含 `array[T, 0]`）、元组分量、`struct` 实例字段和 `union` 的全部声明字段（即使当前不活跃）均须满足以下类型准入条件，违反任一条件报编译错误。[内置类型](02-types-and-conversions.md#type-builtin-representation)按内置身份判定，不拆解其私有表示字段。

- 不属于 [`ct-only-types`](#ct-only-types) 中的纯编译期类型。
- 不为引用（含接口引用）、`class`、[匿名闭包类型](04-calls-and-lifecycle.md#closure-type-anon)或 Ink ABI 双槽 [`func`](04-calls-and-lifecycle.md#closure-fn-value)。
- 未声明用户定义的 [`__deinit__`](04-calls-and-lifecycle.md#drop-raii-aggregate)、[`__copy__`、`__assign__` 或 `__move_assign__`](03-memory-and-ownership.md#mem-copy-protocol)。允许标注 [`#[noncopyable]`](03-memory-and-ownership.md#mem-copy-protocol) 或 [`#[nonmovable]`](03-memory-and-ownership.md#mem-raii-move)，也允许因含 `string` 字段而自动合成拷贝与析构。
- 只读共享物化要求 [`HasInteriorMut == false`](03-memory-and-ownership.md#place-const-value)；独立目标槽物化允许 `HasInteriorMut == true`，其中内联 `comptime(expr)` 每次执行都在调用点初始化独立的可写槽。

原生指针（`*T`、`*const T`、`*Interface`、`*const Interface`）和 `mut_slice[T]` 仅要求目标或元素类型不属于 `IsComptimeOnly`，不要求其自身满足上述按值物化限制。

先排除[按值布局环](01-basic-concepts.md#basic-decl-order)。从目标类型及其物化类别出发，按值嵌套沿用当前类别，遇到 `slice[T]` 时按只读共享类别检查元素类型 `T`。所有可达的类型与类别组合都满足各自条件时，类型准入通过。重复到达同一组合无需再展开。类型准入后，另按实际值逐项校验。

例如，`struct Graph { var edges: slice[Graph]; }` 可作为[运行期属性](#attr-runtime-tag)的形参类型。经 `edges` 再次到达只读共享的 `Graph` 不妨碍准入。若给 `Graph` 增加用户定义的 `__deinit__`，即使切片为空也不通过。挂载时非空切片仍须满足下文的静态来源和范围要求。

| 类型 | 实际值条件与物化结果 |
| --- | --- |
| 运行期基础标量 | 直接物化，浮点 `NaN` 规范化见 [`arith-float`](02-types-and-conversions.md#arith-float) |
| 运行期 `enum` | 按 [`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag) 物化判别值。例如 `comptime(typeInfo(i32).kind)` 可物化为 [`TypeKind`](10-reflection.md#reflect-type-kind) 的值，整个 `TypeInfo` 不能物化 |
| `string` | 按 [`type-string`](02-types-and-conversions.md#type-string) 的物化串规则处理，设置 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi) 规定的只读标志 |
| 单槽函数指针（`func_ptr` 及非 Ink ABI 的 `#[abi(...)] func`） | 空指针按[指针布局](09-layout-and-ffi.md#layout-pointer-abi)直接物化；非空值须按 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable) 指向具有运行期入口的无捕获静态函数（含由无捕获匿名闭包转换所得入口） |
| [`RuntimeTypeInfo` 族](02-types-and-conversions.md#type-builtin-runtime) | [`runtimeTypeInfo(T)`](10-reflection.md#reflect-runtime) 返回的不可变句柄引用对应类型的静态反射记录，判等见 [`reflect-identity`](10-reflection.md#reflect-identity) |
| 原生指针、切片 | 见下文各自的物化条件 |
| `array`、`tuple`、`struct` | 按目标布局递归物化所有元素与实例字段 |
| `union` | 须有[活跃字段](03-memory-and-ownership.md#mem-union-pod)。只递归物化该字段，保留其中对静态符号的引用，未覆盖的尾部字节全部补零 |

例如，`const f: func_ptr(i64) -> i64 = comptime(lambda(x: i64) => x + 1);` 经函数值转换物化为单槽函数指针，运行期 `f(6)` 返回 `7`；若省略目标类型或标注为 `func(i64) -> i64`，则分别因匿名闭包类型与双槽 `func` 不满足类型准入而报编译错误。

具体表示见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)。按值读取已物化的只读编译期绑定及其字段遵循 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy)，函数值与函数指针的所有权见 [`closure-fn-value`](04-calls-and-lifecycle.md#closure-fn-value)。

- 可隐式拷贝的物化值按值读取时直接复制值表示，无需运行期堆分配或用户拷贝调用。
- 复合值不可隐式拷贝（如标注了 `#[noncopyable]`）时，禁止整体按值读取，仍可取只读地址、只读借用、读取可拷贝字段或调用 `&const self` 方法。

**原生指针的物化**

空指针按 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi) 物化。以下规则也适用于向上转型后的接口指针。

- 可变指针（`*T`、`*Interface`）禁止非空物化，实际值须为 `nullptr`。
- 非空只读指针（`*const T`、`*const Interface`）只能引用静态符号，包括运行期全局或静态 `const` / `var`、`#[linkImport]` 全局符号、可物化的 `comptime const` / `static comptime const`、[静态字符串](02-types-and-conversions.md#type-string)字节及 [`readFileBytes`](#ct-limits-io) 返回的只读存储。指向编译期堆、编译期求值帧中的局部绑定或临时对象的指针禁止物化。

允许实例字段或常量下标的数组、元组元素产生静态子偏移，但须遵守 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound) 和 [`layout-packed`](09-layout-and-ffi.md#layout-packed)。

**切片的物化**

空切片（含空 `mut_slice[T]`）按[规范表示](09-layout-and-ffi.md#layout-pointer-abi)物化。非空 `mut_slice[T]` 禁止物化。物化非空 `slice[T]` 时，首地址只能指向已有的静态只读存储，保留原有偏移和长度，不复制或隐式提升底层元素。

- 允许的来源为[静态字符串](02-types-and-conversions.md#type-string)的字节、[`readFileBytes`](#ct-limits-io) 成功返回的切片、物化为只读常量的数组，以及由 Ink 定义、无内部可变性、采用[静态初始化](01-basic-concepts.md#basic-global-init)且未标注 `#[linkImport]` 的全局 `const` 或 `static const` 数组。视图须在界。
- 其他来源在需要物化时均报编译错误，包括编译期求值帧中的局部存储、临时数组、编译期堆、运行期 `var` 或 `static var` 的存储、动态初始化的全局存储、含内部可变性的静态存储和 `#[linkImport]` 符号。例如，设普通函数 `consume` 的形参为 `slice[i64]`。`consume([1, 2][..])` 可在本语句内借用[临时数组](05-expressions-and-flow.md#op-collection-literal)，`consume(comptime([1, 2][..]))` 则在物化切片时因来源不满足条件而报编译错误。[普通切片的寿命检查](03-memory-and-ownership.md#escape-lifetime)另行适用。

仅在编译期借用时遵守[对象寿命](03-memory-and-ownership.md#escape-lifetime)和本节的访问限制。例如从局部 `List[Code[Kind]]` 借用的片段序列可在列表存活且借用有效时用于[拼接](#meta-quote-splice)。列表析构后通过该切片读取片段会报编译错误。

下例中 `onHome` 和 `onHealth` 是签名为 `func() -> void` 的普通函数。`RouteStorage` 按值保存数组，`StaticRoutes` 借用该数组，`PinnedHome` 不可隐式拷贝。

```ink
struct Route {
    public const path: string;
    public const handler: func_ptr() -> void;
}

#[noncopyable]
struct PinnedRoute {
    public const route: Route;
}

comptime func buildRoutes() -> array[Route, 2] {
    return [Route(path = "/home", handler = onHome), Route(path = "/health", handler = onHealth)];
}

const RouteStorage: array[Route, 2] = comptime(buildRoutes());
const StaticRoutes: slice[Route] = RouteStorage;
// const Bad: slice[Route] = comptime(buildRoutes()[..]); // 编译错误，临时数组不满足切片的静态来源要求
// const BadFn: func() -> void = comptime(onHome);    // 编译错误，运行期全局初值要求物化双槽 func
comptime const Home: Route = Route(path = "/home", handler = onHome);
comptime const PinnedHome: PinnedRoute = PinnedRoute(route = Home);
comptime const HomeEntry: func_ptr() -> void = onHome;
```

| 普通函数体中的独立语句 | 结果 |
| --- | --- |
| `Home.handler();` 或 `StaticRoutes[0].handler();` | 调用单槽函数指针 |
| `var r = Home;` | 按值复制 `Route`（静态 `string` 与 `func_ptr` 均直接复制表示） |
| `var bad = PinnedHome;` | 编译错误，`PinnedRoute` 标注了 `#[noncopyable]`，不可整体拷贝 |
| `var bad = comptime(PinnedHome);` | 编译错误，独立目标槽仍须从不可拷贝的左值取得结果 |
| `var ok = comptime(PinnedRoute(route = Home));` | 在结果槽中直接构造右值，编码时不再拷贝 |
| `var r2 = PinnedHome.route;` | 读取可拷贝字段 `route` |
| `var routes = StaticRoutes;` | 只拷贝切片视图 |
| `var f: func() -> void = HomeEntry;` | 由函数指针[转换](02-types-and-conversions.md#conv-implicit-callable)得到新的双槽函数值 |

下例已导入标准库的 [`List`](../std/collections.md#列表)。同一次编译期求值中可返回拥有缓冲区的列表，在其析构前读取长度。`List` 含用户 `__deinit__` 不可跨期物化（因此 `comptime(...)` 不能返回 `List`），但可直接作为运行期全局变量经[`basic-global-init`](01-basic-concepts.md#basic-global-init)动态初始化并在正常退出时逆序析构。

```ink
func buildList(n: usize) -> List[usize] {
    var list = List[usize]();
    for (i in 0..n) { list.push(i); }
    return move(list);
}

const Count: usize = comptime(buildList(3).asSlice().len());       // 3，随后清理编译期临时列表
// const BadSlice: slice[usize] = comptime(buildList(3).asSlice()); // 编译错误，缓冲区在编译期堆中
// var BadMat: List[usize] = comptime(List[usize]());               // 编译错误，List 含用户 __deinit__，禁止跨期物化
var RuntimeList: List[usize] = buildList(3);                        // OK: 运行期动态初始化并在退出时自动析构
```

#### ct-slot-addressing

**纯编译期类型的槽位寻址**

[`ct-only-types`](#ct-only-types) 中的纯编译期类型没有目标 ABI 布局，尺寸与对齐的查询结果见 [`meta-reflect-comptime`](10-reflection.md#meta-reflect-comptime)。有目标布局的分配仍按 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound) 的字节寻址规则。逻辑槽位的下述规则适用于无布局部分。

**从逻辑槽位进入有布局子对象**。沿内联路径从外向内，首个具有目标布局的子对象确定连续的字节寻址范围。用分配来源和到该子对象为止的完整逻辑路径（含各层下标）标识此范围。其内部按[字节寻址规则](02-types-and-conversions.md#type-builtin-compound)计算相对偏移与步幅，禁止拼接兄弟范围或推算无布局宿主的偏移。取指针和步进均保留该范围，包括尾后位置。允许比较时按范围和偏移判等，有序比较要求同一范围。访问时仍检查实际路径和[联合体活跃字段](03-memory-and-ownership.md#mem-union-pod)。

例如 `struct Meta { var t: type; var a: i32; var b: i32; var xs: array[i32, 2]; }` 的实例 `m` 中，`(&m.a).add(1)` 是 `a` 的尾后地址，与 `&m.b` 不等，不能与后者比较大小或用来访问 `b`。`(&m.xs[0]).add(1)` 则与 `&m.xs[1]` 相等。

以下规则在编译期求值时检查，只检查实际执行的路径。违反任一要求均报编译错误。

- **位置**。按分配来源、子对象路径和元素下标确定逻辑槽位。数组、缓冲区和反射等操作返回的只读序列各有自己的下标范围，单个对象按长度为 1 的序列处理。字段和嵌套数组通过路径区分。非空切片保留底层序列和起始下标。
- **容量**。`allocBuffer[T](cap)` 和 `fromRawParts(ptr, len)` 分别按槽数检查 `cap` 和 `len`，不得超过目标 `isize.MAX`。不检查字节对齐。编译期堆的总量限制见 [`ct-limits-io`](#ct-limits-io)。
- **步进与比较**。设指针当前下标为 `i`，底层序列长度为 `n`。`p.add(delta)` 保留来源和路径，按数学整数计算 `i + delta`，结果须在 `[0, n]` 内。下标 `n` 可用于比较和反向步进，禁止解引用或原地构造。在 [`ct-materialize`](#ct-materialize) 允许比较的前提下，指针按位置判等，顺序比较仅限同一序列，按下标排序。
- **初始化**。[可写切片](02-types-and-conversions.md#type-builtin-compound)的 `asMutPtr()` 和指针的 `add` 可定位未初始化槽。`fromRawParts` 从下标 `i` 构造非空切片时，要求元素类型匹配、`len <= n - i` 且区间 `[i, i + len)` 内的槽均已初始化，`n` 为该存活序列的长度。其余操作按 [`ct-materialize`](#ct-materialize) 检查。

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
    if (move(*p.add(1)) != i32) {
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
- **跨语句持有**。持久的局部 `comptime const` 与 `comptime var` 自实际初始化成功起共同适用。每次[求值收尾](#ct-materialize)时，以所有尚存活的局部拥有绑定为根，沿当前值及其仍持有的分配递归检查。能从这些根到达的堆块留至所属词法块，不要求为此物化绑定。块末先完成析构，再以仍存活的外层根复核未释放块，其余报泄漏。仅有已失效的别名不能保留分配，保存地址也不替代释放。

  例如函数内 `comptime const xs = buildList(3);` 之后可以用 `comptime(xs.asSlice().len())` 取得 `3`（`buildList` 见 [`ct-materialize`](#ct-materialize)）。延迟初始化结果相同。若改由局部指针保存 `new` 的结果且直到块末未释放，仍报编译错误。
- **原槽访问**。只有在声明所在的直接展开流中执行的操作才能修改非引用 `comptime var` 的原槽，包括嵌套的 `comptime if / for` 和同层 [`comptime { ... }`](#ct-eval-forms) 中的展开期操作。对原槽的赋值在展开期执行，右侧须能在展开期求值。修改包括写入、[移出](03-memory-and-ownership.md#mem-raii-move)或[交换](../std/memory.md#槽位交换)。取可变地址、绑定 `&T` 和调用 `&self` 方法也须有修改权限。
- **普通控制流边界**。在普通条件、`switch`、普通循环、`defer` 和闭包中，对可见的外层 `comptime var` 仅允许只读访问。该限制同样适用于编译期求值帧。嵌套 `comptime { ... }` 不恢复修改权限。权限按原槽及其内联子对象判定。已取得的可写别名不能绕过该边界，被调函数访问这些槽时仍受调用点的限制。直接可见的违例在语义检查时报编译错误。经别名访问时，编译期求值按 [`ct-materialize`](#ct-materialize) 核对实际来源，写入、[手动移出](03-memory-and-ownership.md#mem-raii-move)、交换或取得可写借用时同样检查，违例报编译错误。编译期执行时随普通控制流修改的状态应使用普通 `var`。
- **运行期读取**。每处 `comptime var` 的运行期使用在展开到该处时单独取得只读快照，按 [`ct-materialize`](#ct-materialize) 检查。后续写入不回改已有快照，快照不提供原槽修改权限。
- **同一表达式内的先后**。对选定的表达式按源码展开顺序逐处处理，调用的接收者、显式实参、包和所用默认值依 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order) 排列。在每处提交获准的编译期写入一次，然后继续展开。推导和[候选试探](07-generics.md#gen-two-phase)不能额外提交写入或提前冻结读值，[已触发的诊断](#ct-limits-io)仍按原规则处理。执行期短路不裁剪应展开的右侧。编译期实际执行的短路求值、[`typeof`](#ct-typeof) 和[未命中的展开分支](#ct-eval-forms)各自遵循其跳过规则。

例如 `comptime func next(n: &i32) -> i32 { n += 1; return n; }`，在直接展开流声明 `comptime var x: i32 = 0;` 后，`var t = (x, comptime(next(x)), x);` 得到 `(0, 1, 1)`。若把这条语句移入普通 `if` 的分支，修改外层原槽会报编译错误。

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

为确定类型或展开代码片段，仍须对下列部分求值。依赖模板参数的部分按 [`gen-two-phase`](07-generics.md#gen-two-phase) 推迟至实例化。求值不得修改外层 `comptime var`，见 [`ct-var-scope`](#ct-var-scope)。

| 位置 | 必须求值或展开的部分 |
| --- | --- |
| `ComptimeIfExpr` | 求值条件，检查命中分支但不求其值，跳过未命中分支 |
| `ParenType`、解析为泛型实参的 `GenericArgs`、[采用的默认模板实参](07-generics.md#gen-deduction)与候选 `where` | 计算类型、实参与约束 |
| `[v; N]`、[元组下标](05-expressions-and-flow.md#op-indexing-slicing) `t[idx]` / `t?.[idx]`、[参数包下标](07-generics.md#gen-packs-and-value-params) `args...[i]` / `Ts...[i]` | 计算长度和下标 |
| `quote[KindExpr]` | 仅求值 `KindExpr`，跳过模板体中的值位插值 |
| `LambdaExpr` | 展开确定返回类型所需的 `comptime if / for` |
| [动态名称](#meta-quote-hygiene)（含 `p->$#(name)`）、表达式位 `$(codeExpr)` | 求值动态名称或代码片段 |

**结果为编译期的 `type` 值**。在类型位置按 `ParenType` 写成 `(typeof(expr))`。

- 左值（包括引用绑定、字段、形参）去除地点和引用外壳，得到静态值类型 `T`。
- 纯未定型数字按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型为 `i64` / `f64`。纯 `comptime_int` 需计算精确值，超出 `i64` 范围或整除零报错。
- 类型名和类型表达式得到 `type`。静态类型为 `void` 时得到 `void`，用途见 [`type-void`](02-types-and-conversions.md#type-void)。
- 函数名和匿名闭包按 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable) 的无期望类型规则检查。没有唯一静态类型时报编译错误，如未消歧的重载、未实例化的泛型函数或缺少目标类型的 [`nullptr`](02-types-and-conversions.md#conv-nullptr)。

下表假定普通函数的形参为 `a: array[i32, 4]`、`t: tuple[i32, bool]` 和 `i: usize`，另有 `template[N: usize] struct F {}`。

| 写法 | 检查结果 |
| --- | --- |
| `typeof(a[i])` | 得到 `i32`。检查 `i` 的类型，无须读取它的值或访问数组 |
| `typeof(a[-1])` | 编译错误，`-1` 无法定型为 `usize` |
| `typeof(t[i])` | 编译错误，选择元组分量需要 `i` 的编译期值。`typeof(t[0])` 得到 `i32` |
| `typeof(F[i])` | 编译错误，绑定模板值参数 `N` 需要 `i` 的编译期值。`typeof(F[0])` 得到 `type` |

**返回类型中的形参可见性**

函数、方法（含 `extend`）、局部函数、`comptime func` 和 Lambda 在返回类型的 `(typeof(expr))` 中，可引用同签名内类型已知的形参（含 `self`）。形参类型可由显式标注或期望 `FuncType` 提供，未定型的 Lambda 形参不可引用。

这些形参仅可用于不求值的位置或内层 `typeof(param)`。签名检查时不得读取本次调用的形参值。接口方法还须遵守 [`Self` 的作用域](01-basic-concepts.md#basic-contextual-self)与[静态接口视图的限制](06-oop-and-interfaces.md#iface-class-ref-self)。

```ink
struct S {
    var n: i32;
    func get(&const self) -> (typeof(self.n)) { return self.n; } // 返回类型为 i32
}
```

假设 `a: T` 和 `b: U` 是泛型函数的形参。若 `a + b` 合法，返回类型可写作 `(typeof(a + b))`。写作 `(typeof(comptime if (typeof(a) == i32) a else b))` 时，条件只查静态类型，选中的分支不求值。换成 `(typeof(comptime if (x > 0) x else 0))`，其中 `x: i32` 是普通函数或 `comptime func` 的形参，签名检查会因条件读取了 `x` 的值而报错。

下表假定 `sideEffect()` 是返回 `i32` 的普通函数，`p: *i32` 是形参，且已声明 `comptime const UseInt: bool = true;`。

| 写法 | 检查结果 |
| --- | --- |
| `var x: (typeof(sideEffect())) = 0;`、`var y: (typeof(*p)) = 0;` | 均为 `i32`，不调用函数或解引用指针 |
| `var z: (typeof(comptime if (UseInt) sideEffect() else missing())) = 0;` | 求值 `UseInt`，跳过 `missing()`，不执行 `sideEffect()` |
| `var w: (typeof([sideEffect(); 2 + 3])) = [0; 5];` | 求得数组长度 `5`，不执行 `sideEffect()` |
| `var c: (typeof(comptime(readFile("a.txt")))) = optional[string]();` | `c` 的类型为 `optional[string]`，不执行 [`readFile`](#ct-limits-io) |
| `const f = typeof;`、`const fp = &typeof;` | 编译错误，分别试图将特殊原语用作函数值和取地址 |

---

## 3. 编译期控制流

### ct-expansion-constant

**展开期常量的判定** `[DONE]`

展开期常量只依赖当前展开点可用的值。按表达式的取值依赖判定资格，实际求值遵循 [`ct-materialize`](#ct-materialize)。在要求展开期常量的位置使用不满足条件的表达式，报编译错误。模板定义点的静态检查见 [`gen-two-phase`](07-generics.md#gen-two-phase)。

- 字面量、`enum` 变体、模板实参、`comptime const`、[当前展开帧的 `comptime var`](#ct-var-scope)、[外层 `comptime for` 路径 A 的绑定](#ct-for)、`comptime(expr)` 和[编译期查询](01-basic-concepts.md#basic-prelude-reserved)结果（如 `typeInfo(T).fields`）均可提供展开期值。
- 对内置运算、投影、数组、元组和范围，递归检查取值所需的操作数、分量、端点及展开项。只查询类型和跳过的分支分别按 [`ct-typeof`](#ct-typeof) 和 [`ct-eval-forms`](#ct-eval-forms) 处理。
- 执行期涵盖运行期执行和编译期执行。展开期常量不能读取外围执行帧的形参值或普通局部值，即使外围是 `comptime func` 或 `decorator`。也不能读取[运行期全局变量与静态字段](01-basic-concepts.md#basic-global-init)的值。`const` 修饰和[常量折叠](02-types-and-conversions.md#arith-comptime-vs-fold)都不改变这些限制。
- 调用须满足[所在位置的求值权限](#ct-eval-forms)，接收者和实参的取值只能依赖展开期值。被调函数可在当前调用中使用自己的形参和普通局部值。

### ct-eval-forms

**调用的求值阶段、`comptime(expr)`、`comptime { ... }` 与 `comptime if`** `[DONE]`

**调用点的阶段**。[仅编译期可用的函数、方法与闭包](#ct-only-types)只能在已有的编译期求值上下文中调用。此限制也适用于[构造器](04-calls-and-lifecycle.md#init-syntax-scope)、[自动执行的初始化钩子](04-calls-and-lifecycle.md#init-complete)和协议脱糖后的调用。即使实参都是常量且结果可物化，运行期位置也不会隐式插入 `comptime(...)`。

- `comptime const` 初始化器、`comptime if` 条件和显式 `comptime(...)` 等编译期位置可直接调用，沿用各自的求值权限。运行期全局变量与非 `comptime` 静态字段的初始化器默认按运行期阶段检查，须显式写 `comptime(...)` 才能调用仅编译期函数（[`basic-global-init`](01-basic-concepts.md#basic-global-init)）。循环源的判定见 [`ct-for`](#ct-for)。`comptime if` 命中分支和 `comptime for` 展开的循环体沿用外围的求值阶段。
- 在[编译期求值帧](#ct-only-types)中直接调用时，实参可读取本次调用的形参和普通局部值。可生成运行期代码的普通函数即使参与[编译期求值](#ct-materialize)，其函数体内各调用点的阶段也不随调用者改变。
- `typeof` 值位置的静态检查和不求值规则见 [`ct-typeof`](#ct-typeof)。[特殊原语](01-basic-concepts.md#basic-prelude-reserved)按各自的规则检查调用位置，如 [`compileError` 和 `compileWarning`](#ct-limits-io)。

**显式编译期求值与展开**

- **`comptime(expr)`（`ComptimeExpr`）**：
  - 在展开期独立求值 `expr`，取值依赖须满足 [`ct-expansion-constant`](#ct-expansion-constant)，允许其静态类型为 `void`。仅当自身位于活跃分支时求值，未命中的 `comptime if` 分支和 [`typeof(...)` 值位置](#ct-typeof)不触发求值。
  - **双向期望类型下推**：将外层上下文期望类型下推至 `expr`（若处于纯未定型数字运算上下文，保留 `comptime_int` / `comptime_float` 至外层定型边界）。按 [`ct-materialize`](#ct-materialize) 取得 `expr` 的值后，外层表达式结果地点分类为 **`Rvalue`**。
  - 若出现在运行期位置且静态类型非 `void`，求值结果须满足 [`ct-materialize`](#ct-materialize) 的独立目标槽物化条件。
- **语句级 `comptime { ... }`（`ComptimeBlock`）**每次展开到该语句时先检查块体，检查通过后立即在编译期执行一次。例如一个模板实例中的 [`comptime for`](#ct-for) 实际展开三轮，每轮都展开到该块，则执行三次。模板定义点的检查见 [`gen-two-phase`](07-generics.md#gen-two-phase)。未命中的 `comptime if` 分支及展开期跳转跳过的部分不执行。
  - 外层普通 `if`（含 `if (false)`）、`switch` 和普通循环不裁剪展开。块的执行与外围函数的调用次数、执行期分支选择和循环次数无关，包括外围函数在编译期执行的情形。读取外层值须满足 [`ct-expansion-constant`](#ct-expansion-constant)，访问外层 `comptime var` 的权限见 [`ct-var-scope`](#ct-var-scope)。
  - 块内普通语句按实际执行的路径求值。禁止用 `return` 离开外层函数。执行 `compileError(...)` 的效果见 [`ct-limits-io`](#ct-limits-io)，静态发散判定见 [`flow-noreturn`](05-expressions-and-flow.md#flow-noreturn)。
- **声明级 `comptime { ... }`**（模块顶层、复合类型体、`extend` 块、接口体）不向作用域产出新声明，按 [`meta-expand-order`](#meta-expand-order) 在静态校验期执行，用于跨字段静态断言（如 `comptime { if (typeInfo(Self).size.value() != 8) { compileError("bad layout"); } }`，假定 `Self` 有目标布局）。
- **`comptime if (cond) ... elif (cond2) ... else ...`**：
  - 条件表达式 `cond` 必须是 `bool` 类型的[展开期常量](#ct-expansion-constant)。
  - **顺序短路**。展开时按顺序求值条件，首次命中后停止。跳过后续条件的查找、检查和求值，也不检查或展开未命中的分支体。模板定义点已完成的[静态检查](07-generics.md#gen-two-phase)仍然有效。
  - **`ComptimeIfExpr`**。外层期望类型可下推至唯一命中分支。将结果用作[赋值目标](03-memory-and-ownership.md#mem-raii-assign)或[绑定 `&T`](04-calls-and-lifecycle.md#call-param-ref)时，地点分类和对齐要求分别见 [`place-category`](03-memory-and-ownership.md#place-category) 和 [`layout-packed`](09-layout-and-ffi.md#layout-packed)。例如，若 `a`、`b` 均为 `i32` 类型的局部 `var`，则 `(comptime if (true) a else b) = 1;` 将 `1` 写入 `a`，`&(comptime if (true) a else b)` 取得 `a` 的地址。

```ink
comptime func inc(x: i32) -> i32 { return x + 1; }

comptime func addTwo(x: i32) -> i32 {
    // return comptime(inc(inc(x)));  // 编译错误，展开时不能读取 x 的值
    return inc(inc(x));               // 编译期执行时可读取 x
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
    comptime { if (false) { compileWarning("inner"); } }           // 执行块，跳过调用
    comptime if (false) { comptime { compileWarning("skipped"); } } // 未命中，整个块不参与展开
}
```

### ct-for

**`comptime for` 编译期循环展开、步进顺序与控制流边界** `[DONE]`

`comptime for` 在展开期确定轮数、检查各轮类型并生成代码。计步见 [`ct-limits-io`](#ct-limits-io)。

| 位置 | 文法入口 | 允许的循环体 |
| --- | --- | --- |
| 语句 | `ComptimeForStmt`，可经 `LabeledStmt` 带标签 | 普通 `Block` 或平铺体 |
| 顶层、类型或 `extend` 成员、接口成员 | `ComptimeTopLevelFor`、`ComptimeMemberFor`、`ComptimeInterfaceFor`，均可带标签 | 仅平铺体 |

**`ForInHeader` 按迭代源选择展开方式**

1. 显式按值标注对内置透明字面量源按 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in) 下推期望元素类型，例如 `comptime for (i: i32 in 0..4)` 推出 `Range[i32]`。
2. 根据源的静态依赖选择路径。类型包、模板值包和[展开期常量](#ct-expansion-constant)走 A。其余源仅在满足 B 的条件时走 B，否则报编译错误。绑定修饰符不参与选路，选定后求值、取项或绑定失败均报编译错误，不回退。
   - 路径 A 的迭代源可直接调用 `comptime func`。选路时，普通函数调用的结果须显式写成 `comptime(fn())` 才能作为展开期值，不试执行普通函数来选路。
   - 路径 B 的调用按[外围执行阶段](#ct-eval-forms)检查。显式要求展开期求值的表达式若依赖执行期值，直接报错，不能改走 B。
3. 两条路径都对各自取出的项应用 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in) 的引用绑定形式和直接绑定条件。按值加载和引用绑定的对齐要求见 [`layout-packed`](09-layout-and-ffi.md#layout-packed)。

**路径 A 在展开期取值，适用于全部位置。**

类型包 `Ts` 和模板值包 `Ns` 按包顺序取项。其他源在编译期求值一次，源临时对象存活至循环展开结束。元组按分量顺序取项。定长数组、编译期 `slice[T]` 和其他按值可迭代对象按下表选取迭代器，构造一次。除下表另列的借用方式外，逐轮取项及迭代结束的判定遵循 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in)，展开也可提前终止。

| 绑定 | 取项与当轮语义 |
| --- | --- |
| 按值，含元组解构 | 需要迭代器时选择按值协议。各轮独立快照，省略修饰符或写 `const` 得到 `comptime const`。写 `var` 得到当轮局部 `comptime var`，修改限于[直接展开流](#ct-var-scope) |
| 只读引用 | 直接借用包元素或元组分量。数组和切片通过 [`__iter_ref__()`](../std/core.md#数组与切片迭代) 借用元素，不要求元素可拷贝。其他按值迭代器仍用 `__iter__()`，通过 [`value()`](../std/optional.md#可选值) 直接借用本轮元素，将返回对象保留到当轮展开结束 |
| 可写引用 | 编译错误，源为 `comptime var` 或循环为零轮也一样 |

直接借用源元素时，`x` 每次从原槽读取当前值。赋值对借用的影响见 [`mem-raii-assign`](03-memory-and-ownership.md#mem-raii-assign)。可在当轮用 `x` 的值求解 `comptime if` 或[值泛型实参](07-generics.md#gen-packs-and-value-params)。离开当轮（含展开期跳转）时借用结束，按 [`drop-order`](04-calls-and-lifecycle.md#drop-order) 清理当轮临时结果。

按值读取借用的元素仍须满足 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy)。生成运行期代码时，按[每个使用点](#ct-var-scope)读取的值执行 [`ct-materialize`](#ct-materialize)，不能保留该编译期引用或临时槽地址。

**路径 B 按位置展开，仅用于语句。**

源的长度与各元素类型在展开期已知，但值未知。仅接受函数、方法、Lambda 的值形参包、闭包捕获值包、元组和定长数组。其他非展开期常量源（如切片和自定义容器）应使用普通 `for-in`。函数内的 `comptime { ... }` 不得借此遍历外层函数形参包或非展开期局部对象。

生成各轮代码前，先对整个源检查引用绑定，即使数组长度 `N == 0` 也要检查。

| 源 | 准备和取项 | 引用限制 |
| --- | --- | --- |
| 值形参包或捕获包 | 不整体求值或拷贝。共 `packLen(pack)` 轮，第 `i` 轮访问 `pack...[i]` | 见下方包约束 |
| `array[T, N]` | 按下标取项 | 可变引用要求源为 `MutablePlace` |
| 元组 | 按分量取项 | 值分量同数组。引用分量按自身 `&U` / `&const U` 判定，见 [`place-const-ref-view`](03-memory-and-ownership.md#place-const-ref-view) |

数组和元组均求值一次，即使为空也保留求值的副作用。左值保留原槽位和地点分类。右值源物化到临时槽。采用普通 `Block` 时，右值源及迭代借用所需的临时宿主在整组轮次及其块清理结束后析构。采用平铺体时，将右值源和维持借用所需的临时宿主按实际创建顺序登记到外层词法块，按 [`drop-order`](04-calls-and-lifecycle.md#drop-order) 处理正常退出、返回和跳转。按值取项同样适用，包括转换后形成借用时所需的宿主。元组中的 `&U` 分量即使经只读或右值元组访问，也可绑定 `&x`。左值源的原有存储寿命不变。

例如，设 `n: i32` 是普通形参，`use` 接受只读借用。在 `comptime for (&const x in [n]) ${ defer use(x); }` 中，外层块清理先调用 `use`，再销毁源数组。

包的可变引用要求**每个元素都可写**。值形参可为按值、可变引用或全部实例化为 `MutRef` 的 `forward` 包。捕获只允许可变引用包。只读引用形参包和不可变捕获包即使为空也不允许可变引用。逐项保留 `forward` 模式时使用经典计数循环与 `forward(args...[i])`，见 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward)。

| 绑定 | 当轮语义 |
| --- | --- |
| `x`、`const x`、`var x`，含元组解构 | 按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 拷贝到独立局部槽，只有 `var` 可写。允许按标注做隐式转换，见 [`conv-implicit`](02-types-and-conversions.md#conv-implicit)。借用取出项的转换使用 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in) 的隐式拥有槽，平铺体按本节的借用宿主规则登记。修改副本不回写源 |
| 只读引用 | 直接借用执行期元素，保留其槽位 |
| 可写引用 | 可变别名，修改直接写入源 |

每轮独立执行重载决议和模板实例化，可查询 `typeof(x)`，不能把 `x` 的值用于 `comptime if` 或值泛型实参。`comptime func` 也遵守这一边界，其求值帧可用普通 `if` 读取 `x`，并可持有纯编译期类型，见 [`ct-only-types`](#ct-only-types)。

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
    const $#("ITEM_" + i.toString()): i32 = i;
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

下例的两次循环均按路径 B 展开一轮。第一次按值拷贝 `AliasCell`，第二次用 `rx` 借用原对象，再用 `item` 直接借用字段。调用 [`reset()`](../std/optional.md#可选值) 后，`rx.item` 和 `item` 都能观察到清空，副本 `x` 和快照 `snap` 各自保留原值。

```ink
struct AliasCell {
    public var item: optional[i32];
}

func comptimeForAliasDemo(value: i32) -> bool {
    var cells = [AliasCell(item = optional[i32](value))];
    var copyKeptValue = false;
    comptime for (x in cells) {
        cells[0].item.reset();
        copyKeptValue = x.item.value() == value;  // 副本保留原值
    }

    _ = cells[0].item.emplace(value);
    var aliasSawChange = false;
    comptime for (&const rx in cells) {
        const item: &const optional[i32] = rx.item;
        const snap: optional[i32] = rx.item;
        cells[0].item.reset();
        aliasSawChange = !rx.item.hasValue() && !item.hasValue() && snap.value() == value;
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
  - 命名规范：预置枚举类型与变体统一采用 `UpperCamelCase`（含缩写大小写 `TargetOS`、`MacOS`、`X86_64`、`AArch64`、`TargetBackend`、`AOT`），字段路径与查询函数统一采用 `lowerCamelCase`；
  - **编译器预置枚举清单**：
    - `TargetOS`：`TargetOS.Unknown`、`TargetOS.Windows`、`TargetOS.Linux`、`TargetOS.MacOS`、`TargetOS.None`；
    - `TargetArch`（仅描述目标 CPU 架构与数据布局 ABI，与执行后端正交）：`TargetArch.Unknown`、`TargetArch.X86`、`TargetArch.X86_64`、`TargetArch.AArch64`、`TargetArch.RiscV32`、`TargetArch.RiscV64`；
    - `TargetBackend`（执行/代码生成后端，与目标 OS / CPU 架构解耦）：`TargetBackend.AOT`；
    - `ByteOrder`：`ByteOrder.LittleEndian`、`ByteOrder.BigEndian`；
    - `BuildMode`：`BuildMode.Debug`、`BuildMode.Release`。
  - **编译器预置只读路径清单**：
    | 路径 | 预处理类型 | 语义来源与取值说明 |
    | --- | --- | --- |
    | `target.os` | `TargetOS` | 当前编译目标操作系统 |
    | `target.arch` | `TargetArch` | 当前编译目标 CPU 架构 |
    | `target.backend` | `TargetBackend` | 当前执行/代码生成后端 |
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
    - 注入前检查外部键。`<name>` 是单个 `IDENTIFIER`，`<path>` 由一个或多个这样的段用 `.` 连接。每段完整应用[标识符规范化](../Ink-Lexical-Rules.md#41-标识符identifier与-nfc-规范化)与[词法分类](../Ink-Lexical-Rules.md#42-下划线与关键字分类)。空段、`_`、关键字或其他非法拼写均为配置错误，即使源码未读取也拒绝。
    - 在同一输入层和同一命名空间内，规范键相同且值的类型和内容均相同的绑定合并，冲突时报配置错误。各层之间仍按构建配置确定覆盖关系。例如特性名 `e` 加 `U+0301` 可由 `feature.é` 读取，`feature.class` 与 `config.render..backend` 不能注入。
    - 活跃条件中引用任何未注入的环境键、未知枚举变体或未知函数一律直接报编译错误。
- **标量与成员运算**：
  - 预处理整数为有符号 64 位。仅支持整数字面量、一元 `+` / `-` 和比较，不支持二元算术。`+` 保持原值。`-` 直接作用于值为 `2^63` 的字面量（如 `-9223372036854775808`、`-0x8000000000000000`）得到 `i64.MIN`。其余超出 `[-2^63, 2^63 - 1]` 的字面量或运算结果均报错，包括 `-(9223372036854775808)`、`-+9223372036854775808` 和 `-(-9223372036854775808)`。
  - 相等比较 `==` / `!=` 要求两侧同类型（枚举须同枚举类型）；有序比较 `<` / `<=` / `>` / `>=` 仅适用于预处理整数与 `Version`（`Version` 按 `(major, minor, patch)` 三元组字典序比较，两侧须同类型）；
  - `CondList` 的元素表达式不得产生列表值，非空列表中各元素的结果类型须相同。`true in [1 in [1]]` 的内层 `in` 产生 `bool`，整个条件为 `true`。`[([1])] == []` 在求值时报类型错误，`true || ([([1])] == [])` 则因短路得到 `true`。
  - 列表的 `==` / `!=` 按长度和对应位置的元素逐项比较，元素类型必须相同，空列表可与任意合法列表比较。`[] == []` 为 `true`，`[1] == []`、`[1, 2] == [2, 1]` 为 `false`。
  - `in` / `!in` 先检查左侧的名称和类型，左侧须为标量、枚举或 `Version`。右侧表达式须求得列表，非空时元素与左侧同类型。分组括号不影响这一判定，`1 in ([1])` 为 `true`。右侧为空时 `in` 为 `false`，`!in` 为 `true`。`unknown in []` 仍报未定义符号，`[1] in []` 仍报类型错误。

---

## 5. 编译期资源、诊断与文件访问

### ct-limits-io

**编译期资源上限、诊断原语与文件访问** `[DONE]`

- **资源上限**。编译期求值受最大执行步数、最大调用深度和编译期堆用量限制，超过任一上限即报编译错误。
  - **执行步数**。实际执行一次普通语句、求值一次表达式、执行一次清理动作或处理一次展开事件各计一步。按语义操作计数，计入实际执行的子语句、子表达式和调用体，跳过的路径不计。合成的中转槽、标志维护和重试调度本身不计步。清理动作进入用户函数时另计函数体，不能为同一次调用再计一条合成表达式。
  - **批量操作**。一次批量原语除自身一步外，按实际处理的逻辑元素每项加一步。已由逐项子表达式或逐项清理计入的同一操作不重复加步。数组按元素、字节序列按字节，提前停止只计处理过的前缀。重复初始化 `[v; N]` 的源按求值次数计，批量写入按实际初始化的元素计，紧凑或逐项表示结果相同。
  - **展开事件**。按实际发生次数分别计 [`comptime for`](#ct-for) 的循环头初始化、条件判定、取项、当轮展开和步进，以及每次条件展开的判定、装饰器应用和片段拼接。事件内实际求值的表达式另计，不能把事件自身再计作一条普通语句。撤销未完成的展开段时恢复其入口计数，重算只计最终执行，已保留的前缀不重计。
  - 同时存活的堆分配分两类独立累计。有目标 ABI 布局的元素按分配字节数计，纯编译期元素按 [`ct-slot-addressing`](#ct-slot-addressing) 的逻辑槽数计。单对象 `new` 计一个元素，`allocBuffer` 计全部容量，含未初始化槽。[`allocArray`](../std/memory.md#动态堆数组) 只计其底层缓冲区一次。
  - 分配前检查累计用量，计算不得回绕。原地构造、析构和[手动移出](03-memory-and-ownership.md#mem-raii-move)不改变所在分配的用量，配对释放时扣除该分配的全部用量。
- **编译期自定义诊断原语**。两者都要求 `msg` 为编译期可求值的 `string`，调用时立即发出带源码定位的诊断。可在 `comptime func`、`decorator`、`comptime { ... }` 等求值帧内调用。特殊原语的使用限制见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)。
  - `#[noreturn] compileError(msg: string) -> void` 发出编译错误并终止当前求值或展开。也可直接出现在普通运行期函数内的活跃 `comptime if` / `comptime for` 分支或表达式位置中，在展开与类型检查期报错。静态发散与期望类型规则见 [`flow-noreturn`](05-expressions-and-flow.md#flow-noreturn)。
  - `compileWarning(msg: string) -> void` 每实际执行一次就产生一条编译告警，并继续求值。也可直接写在普通运行期函数内的活跃 `comptime if` / `comptime for` 分支体中。
    - 告警属于编译期求值的副作用，[候选筛选](07-generics.md#gen-two-phase)不得延迟或撤销告警。即使本层或外层候选被淘汰、决议无解或歧义，已产生的告警仍然有效。显式抑制见 [`attr-model`](#attr-model)。
    - 例如，在默认告警设置下，`where (probe(T))` 中的 `probe` 执行一次 `compileWarning("probe")` 后返回 `false`，即使最终选中其他重载，仍会报告一次 `probe`。若前一项断言已为 `false` 而跳过 `probe(T)`，则没有这条告警。
- **编译期文件读取**。下列两个[内建函数](01-basic-concepts.md#basic-prelude-reserved)只读访问文件。两者读取成功时均返回有值结果，包括读取空文件的情形。
  - `comptime func readFile(path: string) -> optional[string]` 按 UTF-8 读取目标文件内容。
  - `comptime func readFileBytes(path: string) -> optional[slice[u8]]` 读取目标文件原始字节序列。返回的切片借用只读静态存储，不占用编译期堆，无需释放。切片物化见 [`ct-materialize`](#ct-materialize)。
  - **读取失败**。通过下述沙箱检查后，文件不存在、无读取权限或文件字节数超过目标 `isize.MAX` 时，两个函数均返回[无值结果](../std/optional.md#可选值)。`readFile` 先检查字节数，再解码 UTF-8，解码失败也返回无值结果。
  - **路径基准**。`readFile` 和 `readFileBytes` 的相对路径以调用记号所在源文件的目录为基准。跨模块展开 `quote` 时使用原 `quote` 所在文件。
  - **沙箱与权限**。按调用记号的来源包根目录判定包外路径，解析 `..` 和符号链接后再检查。绝对路径与包外访问分别需要对应的[有效许可](../architecture/toolchain/workspace/manifest.md#arch-workspace-comptime-access)，两项同时适用时须全部满足。跨包执行（含模板和 `quote`）时，每项所需许可必须由来源包和本次执行求值的包同时取得。未经许可直接报编译错误，不能以无值结果表示。执行有副作用的 I/O 仍须另行显式开启相应选项。
  - **文件变化**。实际执行的读取须反映本次编译时的文件状态，包括曾经读取失败的文件。例如，`comptime const text = readFile("a.txt");` 首次读取失败时，即使调用方使用了备用文本，文件恢复可读或修复非法 UTF-8 后也须重新读取。

---

## 6. 同作用域展开顺序、装饰器与代码片段

### meta-expand-order

**同作用域展开顺序、装饰器叠放与骨架查询** `[DONE]`

装饰器可追加声明或包装函数体。原声明的身份、对外签名与固有属性保持不变。模块、复合类型、接口和 `extend` 的展开分为以下阶段。

1. **语法解析**遵循 `MetaPrefix`、`MetaPath` 和 `DecoratorDecl`。路径语法的检查时机见 [`gen-two-phase`](07-generics.md#gen-two-phase)，名称绑定见 [`attr-model`](#attr-model)。例如 `comptime if (false) ${ #[A[T][U]] struct S {} }` 在解析分支时就因重复的泛型实参列表报语法错误。
2. **名称预登记**只登记经[单元测试选择](#attr-test)后当前作用域的直接静态声明名，跳过尚未展开的 `comptime if / for` 和 [`SpliceDecl`](#meta-quote-splice)。后续展开只追加符号。
3. **结构展开**先求值原声明的非依赖属性，再按依赖关系展开 `comptime if / for`、`SpliceDecl`、动态 `DeclName` 与展开期装饰器，直至没有新增项。
   - 生成声明所需的名称仍允许[前向引用](01-basic-concepts.md#basic-decl-order)。按展开后的可见声明核对每个使用点的绑定和[重载决议](04-calls-and-lifecycle.md#call-overload-viable)。直接或间接依赖自身产物才能确定绑定，或自身产物使原选择改变或产生歧义时，报循环展开错误。仅有同名可能，或增加候选后决议不变，均不构成环。
   - 例如 [`$(makeByteReader(4));`](#meta-quote-hygiene) 产生的 `byteAt` 不影响 `makeByteReader` 的选择。另设 `$(gen(4));` 原本选中 `template[T: type] comptime func gen(x: T) -> Code[CodeKind.Decl]`。若它生成同名非泛型 `public comptime func gen(x: i64) -> Code[CodeKind.Decl]`，使[决胜规则](04-calls-and-lifecycle.md#call-overload-tiebreak)改选新声明，则报循环展开错误。
   - 装饰器读取 `*DeclInfo` / `WrapFuncInfo` 骨架及其[属性清单](10-reflection.md#meta-reflect-attribute)，不触发目标布局计算或方法体类型检查。
   - 泛型模板自身的展开期装饰器只在模板定义点执行一次。此时须能确定装饰器的模板实参并校验约束，按 [`attr-model`](#attr-model) 完成实参绑定与求值（含用到的默认值）。若任一步需要尚未确定的模板实参，在挂载处报编译错误。此要求优先于 [`gen-two-phase`](07-generics.md#gen-two-phase) 对依赖表达式的延迟检查。
   - 例如，设 `@addIf` 是接收 `TypeDeclInfo` 和 `bool` 的 `Member` 装饰器。`template[B: bool] @addIf(B) struct S {}` 在定义点报错，因为此时无法求出 `B` 的值。若将第二个形参改为 `Code[CodeKind.Expr]`，则可写 `@addIf(quote[CodeKind.Expr] { B })`。装饰器在定义点取得[代码片段](#meta-quote-hygiene)，将它拼入生成的 `comptime if` 条件，留到实例化时求值。
   - 先展开**当前可确定的成员**，再调用外层类型装饰器。非泛型类型的成员级条件、循环、拼接和成员装饰器在此时已展开。泛型模板的定义点骨架包含当时已确定的直接成员及已生成的成员。依赖模板实参的动态声明和拼接推迟到实例化，模板形参列表须先满足[模板头限制](07-generics.md#gen-two-phase)。定义点骨架不含这些产物，也不含按 [`gen-two-phase`](07-generics.md#gen-two-phase) 推迟展开的分支体和循环体产物。已知成员的类型若仍依赖模板参数，保留其语法片段。
   - 例如 `template[B: bool] @inspect struct S { comptime if (B) ${ var x: i32; } }` 中，展开期装饰器 `@inspect` 读到的 `fields` 为空。要观察最终字段，可在生成的方法体中读取 `typeInfo(Self).fields`。`S[true]` 有 `x`，`S[false]` 没有。
   - 跨类型查询 **`declShape(T) -> TypeDeclInfo`** 按需展开其他已定义复合类型或接口的骨架。接口（含已实例化的泛型接口）的方法按 [`iface-disambig`](06-oop-and-interfaces.md#iface-disambig) 区分来源。对其他内置类型（含[以源码声明的 `slice`、`mut_slice` 和 `string`](02-types-and-conversions.md#type-builtin-representation)）或无体 FFI 不透明类型调用报错。按需展开形成环，或反向查询正在展开的成员表（含 `typeInfo(Self)`）时报循环展开错误。
4. **语义检查与布局计算**按 [`gen-two-phase`](07-generics.md#gen-two-phase) 实例化模板，处理推迟的结构展开，解码内置属性并计算目标 ABI 布局。原函数体、注入成员体和包装体都遵守[泛型成员的检查时机](07-generics.md#gen-member-instantiation)。
5. **静态校验**在语义与布局就绪后，按展开后的声明顺序执行静态校验型装饰器和声明级 `ComptimeBlock`。泛型声明按具体单态化实例执行，可读取最终的字段偏移、尺寸与对齐。

单个声明上，同一阶段的装饰器由内向外（自底向上）执行。
  - `Member` / `Augment` 注入的成员和基类或接口立即对外层可见。假设 `@dirtyFlag` 追加一个隐藏字段。只有当它在内层时，`@deriveEq` 收到的 `TypeDeclInfo.fields` 才包含该字段。[下方示例](#meta-decorator-slots)在生成的 `__eq__` 方法体中读取 `typeInfo(Self).fields`，因此两种顺序都会比较该字段。
  - 多层 [`Wrap`](#meta-decorator-slots) 依次包装。例如 `@retry(3) @logResult func f() -> optional[i32] { ... }` 中，`@logResult` 调用原始体，`@retry` 调用 `@logResult` 生成的包装体。
  - **静态校验型**仅检查最终形态。

**展开后的声明顺序**

模块顶层声明、各定义体的成员和 `BaseClause` 中的项分别按下列规则排列。以下遍历只定义结果顺序，不改变上述求值时机和骨架可见性。结果顺序与实际求值顺序无关。

1. 保留手写项的相对顺序。[`comptime if`](#ct-eval-forms) 的命中分支、[`comptime for`](#ct-for) 按迭代顺序产生的各轮结果和[拼接片段](#meta-quote-splice)均在原位展开。`BaseClause` 中的 [`ComptimeBaseIf`](06-oop-and-interfaces.md#iface-polymorphism) 和[参数包](07-generics.md#gen-packs-and-value-params)也在原位展开。推迟到实例化的项仍按原位置排列。
2. 按挂载声明在列表中的先后顺序访问装饰器。遇到类型、接口或 `extend` 时，先遍历其成员，再访问宿主声明上的装饰器。同一声明沿用上文的装饰器叠放顺序。
3. 按访问顺序将各装饰器生成的声明和基列表项追加到[各自的目标列表](#meta-decorator-slots)末尾，保留片段内部顺序。遍历到新增项时递归应用本规则。若宿主装饰器向自身定义体追加成员，处理完该宿主的装饰器后继续访问这些新成员，再返回外层列表。实例化时才生成的顶层片段归属见 [`meta-instantiation-output`](#meta-instantiation-output)。

例如，同一模块依次声明 `@makeA struct A {}` 和 `@makeB struct B {}`，两个装饰器分别生成同优先级的 [`#[init]` 钩子](01-basic-concepts.md#basic-init-order) `initA` 和 `initB`。即使 `@makeA` 查询 `declShape(B)` 使 `@makeB` 先完成，仍先执行 `initA`，再执行 `initB`。

在 `struct S { @addFlag var x: i32; var y: i32; }` 中，若 `@addFlag` 为宿主生成实例字段 `flag`，则[布局](09-layout-and-ffi.md#layout-struct-default)顺序为 `x`、`y`、`flag`。

#### meta-instantiation-output

**装饰器顶层片段的归属与实例共享**

`TopLevel` 产物及 [`Augment` 和 `FuncWrap` 的 `topLevel` 片段](#meta-decorator-views)在挂载目标的定义点生成时，归入目标的定义模块。因[推迟展开](07-generics.md#gen-two-phase)到实例化时才生成的片段，归入宿主实例的私有辅助作用域。

- **触发与身份**。仅读取类型身份不触发生成。候选试探中的请求仅随最终选中的候选生效。全程序按宿主的[规范单态化键](07-generics.md#gen-packs-and-value-params)、装饰器的[展开路径和产物序号](09-layout-and-ffi.md#ffi-type-key)共享同一份产物。请求来自哪个模块、是否复用已有实例均不改变身份。
- **名称与权限**。沿用顶层声明的语法和上下文检查，只允许按[词法卫生](#meta-quote-hygiene)隔离的私有辅助声明和私有 [`#[init]` 钩子](01-basic-concepts.md#basic-init-hook)。以宿主定义模块为展开归属模块，按[名称冲突规则](01-basic-concepts.md#basic-namespace-single)检查辅助作用域，外部符号冲突见 [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol)。辅助声明不进入模块的普通名称查找。顶层项具有 `CallSite` 可见性或为 `extend` 时即报编译错误。命中分支、拼接和嵌套装饰器间接生成的顶层项也须检查。宿主实例的成员仍按原有规则查找。
- **顺序与初始化**。同一宿主实例的所有顶层片段共用一个目标列表，按[展开后的声明顺序](#meta-expand-order)排列，包括后续追加的产物。各片段内部的产物序号只用于区分身份。需要启动时执行的项按此列表及其中各类型的成员顺序进入共享初始化计划。不同宿主及不同优先级之间的次序见 [`basic-init-order`](01-basic-concepts.md#basic-init-order)。

例如，设 `@register` 为每个目标生成一个私有 `#[init]` 钩子。模块 `m` 定义 `template[N: usize] public struct S { comptime if (N > 0) ${ @register static func f() -> void {} } }`。模块 `a` 和 `b` 均导入 `m`。`a` 两次请求 `m.S[1]`，`b` 分别请求 `m.S[1]` 和 `m.S[0]`。全程序只执行一次 `m.S[1]` 的钩子，`m.S[0]` 不产生钩子。若改为生成 `public func helper() -> void {}`、动态命名的 `private func $#("helper")() -> void {}` 或顶层 `extend`，则请求 `m.S[1]` 时即报错，无需调用 `f` 或引用 `helper`。

若把上述 `@register` 换成 `@outer @inner`，内层生成同优先级钩子 `i1`、`i2`，外层生成同组钩子 `o1`，则 `m.S[1]` 的执行顺序为 `i1`、`i2`、`o1`。`i1` 和 `o1` 各自在所属片段中排第一，二者在实例列表中的位置不同。

### meta-decorator-slots

**`@decorator` 显式首参、角色契约、`Wrap` 下沉机制与两层元信息 API** `[DONE]`

按 [`DecoratorDecl`](../Ink-grammar-Rules.bnf) 在顶层定义装饰器，必须有函数体。包括带 `TemplateHeader` 的声明在内，`forward` 形参限制见 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward)。元选项与目标通配见 [`attr-meta-enums`](#attr-meta-enums)，求值时机见 [`meta-expand-order`](#meta-expand-order)。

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
| `Wrap` | `FuncBody`、`AnyFunc` 及其成员，仅限带体函数，排除 `__construct__`、`__init__` 和 `__deinit__` | `Code[CodeKind.Stmt]` 或 `FuncWrap` |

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
- `Augment` 的 `bases` 写入 `BaseClause`，`members` 写入定义体。顶层声明的写入目标见 [`meta-instantiation-output`](#meta-instantiation-output)。
- 局部限制按目标各层词法宿主判定。局部类型中的嵌套类型及其成员也在限制内，即使 [`scope`](#attr-meta-enums) 为 `Member`。不符合 `TopLevel` 角色要求时在挂载处报编译错误。局部类型上的 `Augment`、局部函数及局部类型方法上的 `Wrap` 必须返回空的 `topLevel` 片段。

**`Wrap` 的调用方式**

原函数体作为同作用域、同签名的匿名私有实现供包装体直接调用，不参与虚分派。保留 `self` / `super` 上下文、模板头、`where`、`comptime`、传递模式、返回类型及 `#[noreturn]`。外层 ABI 不变，`#[test]`、`#[init]`、`#[linkExport]`、`#[virtual]`、`#[override]` 和 `#[final]` 只留在外层。

返回任务的异步声明按 [`async-declaration`](11-coroutines-and-async.md#async-declaration) 检查各层包装体。对[同步或异步生成器](11-coroutines-and-async.md#async-generators)，仅最内层原实现保留 `generator` 及原有的 `async`。各层替换体都是普通同步函数体，调用时立即执行，按声明的句柄类型检查返回值。例如，`return $(wrap.originalCall);` 直接转交内层返回的句柄，包装本身不隐式逐项取值。

- `wrap.original` 仅可直接调用，如 `$(wrap.original)(args...)`。禁止赋值、传递或取地址。显式提供的实参按 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable) 绑定。包装移动赋值时，原实现的实参来源限制见 [`mem-move-assign`](03-memory-and-ownership.md#mem-move-assign)。
- `wrap.argExprs` 按位置提供形参包之前的固定实参，排除 `self`。普通形参引用原名，匿名 `_` 使用自动生成的卫生名，转发形参自动包裹 `forward(...)`。改参示例见下方 `@addOneFirst`。
- `wrap.originalCall` 是只读的完整调用表达式，从包装层已绑定的形参槽透传所有非 `self` 形参，包括 `args...`、`forward(args)...` 和包后命名实参。包后的匿名形参 `_` 按对应槽位传递。透传不再次求值默认表达式。可用 `comptime if (typeof($(wrap.originalCall)) == void)` 区分返回类型，求值边界见 [`ct-typeof`](#ct-typeof)。
- `wrap.original` 和 `wrap.originalCall` 都自动绑定实例方法的接收者。`&self` 和 `&const self` 按 [`call-param-class-self`](04-calls-and-lifecycle.md#call-param-class-self) 借用。按值 `self` 与 `wrap.originalCall` 透传的普通按值形参采用相同的初始化规则。
- [检查包装体](#meta-expand-order)时，对生成的调用执行 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable) 的后置校验。按值透传时，从包装层已落位的对象初始化原实现的对应形参。能[隐式拷贝](03-memory-and-ownership.md#mem-struct-copy)时拷贝，否则尝试[绑定移出](03-memory-and-ownership.md#mem-raii-move)。两者都不允许时，在生成的调用处报编译错误。
- 转发形参按 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward) 处理。移出限制和循环中的重复消费检查见 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move)。

例如，同一模块中有 `#[nonmovable] struct M {}` 和 `func take(x: M) -> void {}`。直接调用 `take(M())` 可在 `x` 中就地构造 `M`。若 `@pass` 只生成 `$(wrap.originalCall);`，则 `@pass func take(x: M) -> void {}` 在检查包装体时报错，因为已落位的 `x` 无法拷贝或移动。改为生成 `$(wrap.original)(M());` 则可直接构造一个新的 `M`。

若有 `#[noncopyable] struct S { @pass func eat(self) -> void {} }`，则 `S().eat()` 在包装体中移出 `self`。若改为依次生成两次 `$(wrap.originalCall);`，第二次调用因使用已移出的 `self` 报编译错误。

装饰器的输出与声明骨架见 [`meta-decorator-views`](#meta-decorator-views)，静态校验用的 [`TypeInfo`](10-reflection.md#meta-reflect-comptime)、[`FieldInfo`](10-reflection.md#meta-reflect-members) 及 [`FuncInfo`](10-reflection.md#meta-reflect-signature) 分别描述类型、字段和函数实例。

**各角色示例**

| 装饰器与目标 | 实现要点与结果 |
| --- | --- |
| `@addMarker(iface)`，`struct` 或 `class` 的 `Augment` | 首参为 `_: TypeDeclInfo`，`iface: type`。取 `shape = declShape(iface)`，若非接口或 `shape.methods.len() != 0` 则在展开时报编译错误。否则返回 `TypeAugment(bases = quote[CodeKind.Base] { $(iface) })`，追加标记接口 |
| `@retry`，返回 `optional[T]` 且结果可移动、实参可重复传递的函数体，`Wrap` | 首参为 `wrap: WrapFuncInfo`，`times: usize = 3`。返回的 `Code[CodeKind.Stmt]` 至多执行 `$(times)` 次 `const res = $(wrap.originalCall);`，`res.hasValue()` 为真即 `return move(res);`，重试结束仍未成功时返回同型的无值结果 |
| `@assertSize(expected)`，`struct` 或 `class` 的静态校验 | 形参为 `ty: TypeInfo` 和 `expected: usize`。逐实例检查 `if (!ty.size.hasValue() \|\| ty.size.value() != expected) { compileError("type size mismatch"); }`，成功时返回 `void` |

`@deriveEq` 要求 [`TypeInfo.fields`](10-reflection.md#meta-reflect-members) 中的各实例字段均可访问且支持 `!=`。双 `$` 将[成员插值](#meta-quote-hygiene)推迟到生成的 `__eq__` 方法内。

```ink
public decorator[target = [MetaTarget.Struct, MetaTarget.Class], role = DecoratorRole.Member]
deriveEq(_: TypeDeclInfo) -> Code[CodeKind.TypeMember] {
    return quote[CodeKind.TypeMember] {
        public func __eq__(&const self, other: &const Self) -> bool {
            comptime for (f in typeInfo(Self).fields) {
                if (self.$$#(f) != other.$$#(f)) { return false; }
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
    if (param.isForward || !param.resolvedType.hasValue() || param.resolvedType.value() != i32) {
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
    if (fn.kind == MetaTarget.MemberFunc && (!fn.isStatic || !fn.ownerType.hasValue())) {
        compileError("@gmCmd on member requires a static func on a non-generic type");
    }
    const targetExpr = if (fn.ownerType.hasValue())
        quote[CodeKind.Expr] { $(fn.ownerType.value()).$#(fn.name) }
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

装饰器的输出、骨架与语义视图均由 [`std.builtin`](01-basic-concepts.md#basic-prelude-reserved) 软预声明，仅限编译期使用。其中携带声明身份的记录见 [`meta-reflect-decl-identity`](10-reflection.md#meta-reflect-decl-identity)。`Augment` 与 `Wrap` 返回结构的默认初值和命名实参按 [`init-default-synth`](04-calls-and-lifecycle.md#init-default-synth) 处理。例如，`TypeAugment()` 使用全部默认值，`FuncWrap(body = quote[CodeKind.Stmt] {})` 省略了 `topLevel`。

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

[结构展开](#meta-expand-order)期间，`DeclInfo` 的 `typeDecl`、`funcDecl`、`fieldDecl` 与 `varDecl` 中，仅与目标种类对应的骨架[有值](../std/optional.md#可选值)。`targetType`、`typeInfo`、`funcInfo`、`fieldInfo`、`varType` 在这一阶段均无值，静态校验时按需填充。`typeInfo`、`funcInfo`、`fieldInfo` 提供完整的类型与布局、函数签名、字段与偏移信息。`targetType` 表示具体类型、别名展开目标、属性生成的记录类型或 `extend` 目标，`varType` 表示顶层变量的语义类型。

| 字段 | 含义 |
| --- | --- |
| `kind`、`scope`、`name` | 种类与层级见 [`attr-meta-enums`](#attr-meta-enums)。`name` 为声明标识符名，匿名 `extend` 为 `""`。`DeclInfo.name` 和 `FuncDeclInfo.name` 对限定的 `InstanceMethodName` 按 [`meta-reflect-signature`](10-reflection.md#meta-reflect-signature) 取名 |
| `isPublic` | 见 [`basic-vis-default`](01-basic-concepts.md#basic-vis-default)、[接口成员与枚举变体](01-basic-concepts.md#basic-vis-inherited)和[接口实现与采纳的默认方法](06-oop-and-interfaces.md#iface-class-ref-self)。`extend` 自身及直接位于局部块内的声明为 `false`，扩展或局部类型的成员按自身规则处理 |
| `DeclInfo.isConst` | 仅 `const` 顶层变量或字段为 `true` |
| `TypeDeclInfo` | `hasBody` 对无体 FFI 不透明 `struct` / `union` 为 `false`。`targetTypeCode` 保存 `extend` 的目标类型语法片段，其他声明无值。`resolvedType` 对非泛型具名类型或 `extend` 的具体目标返回相应类型，对泛型模板无值 |
| `bases`、`fields`、`methods`、`variants` | [当前可见](#meta-expand-order)的基类和接口项（含内层装饰器追加项）、字段、方法及枚举变体骨架。`TypeDeclInfo.fields` 包含实例和静态字段的声明骨架，最终字段清单见 [`meta-reflect-members`](10-reflection.md#meta-reflect-members) |
| `FuncDeclInfo` | `kind` 对应 [`AnyFunc` 的各具体种类](#attr-meta-enums)。`paramsCode` 保留不含 `self` 的完整形参列表，可用于[包装签名拼接](#meta-quote-splice)。`retTypeCode` 保留返回类型语法（含别名）。即使返回类型依赖泛型参数，语法片段也非空。`resolvedRetType` 仅对非依赖返回类型有值。异步声明和生成器的解析结果见[签名反射](10-reflection.md#meta-reflect-signature) |
| `FuncDeclInfo`、`FieldDeclInfo` 的宿主 | `ownerTypeName` 是直接宿主类型名（含接口），非成员无值。`ownerType` 返回非泛型宿主类型，其他情况无值 |
| `FieldDeclInfo`、`ParamDeclInfo` | `typeCode` 保留类型语法，包括泛型依赖和引用修饰，`resolvedType` 仅对非依赖类型有值。`defaultExpr` 仅在提供默认值时有值。匿名形参的 `name` 为 `"_"`，`isAnonymous` 为 `true` |
| `VariantDeclInfo.discriminantExpr`、`VarDeclInfo.initExpr` | 分别为显式判别值和初始化表达式。隐式递增或 `#[linkImport]` 无初值时，对应字段无值 |

类型标记见 [`meta-reflect-comptime`](10-reflection.md#meta-reflect-comptime)，接收者、函数标记及模板参数见 [`meta-reflect-signature`](10-reflection.md#meta-reflect-signature)，`attrs` 中的记录与求值状态见 [`meta-reflect-attribute`](10-reflection.md#meta-reflect-attribute)。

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
    public const targetTypeCode: optional[Code[CodeKind.Type]];
    public const bases: slice[Code[CodeKind.Base]];
    public const fields: slice[FieldDeclInfo];
    public const methods: slice[FuncDeclInfo];
    public const variants: slice[VariantDeclInfo];
    public const attrs: slice[AttrInfo];
    public const resolvedType: optional[type];
}

public struct FuncDeclInfo {
    public const kind: MetaTarget;
    public const scope: DeclScope;
    public const name: string;
    public const selfParam: optional[ParamDeclInfo];
    public const params: slice[ParamDeclInfo];
    public const paramsCode: Code[CodeKind.Param];
    public const retTypeCode: Code[CodeKind.Type];
    public const resolvedRetType: optional[type];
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
    public const abi: optional[string];
    public const isCVariadic: bool;
    public const ownerTypeName: optional[string];
    public const ownerType: optional[type];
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
    public const resolvedType: optional[type];
    public const defaultExpr: optional[Code[CodeKind.Expr]];
    public const isPublic: bool;
    public const isConst: bool;
    public const isStatic: bool;
    public const isComptime: bool;
    public const isMutable: bool;
    public const ownerTypeName: optional[string];
    public const ownerType: optional[type];
    public const attrs: slice[AttrInfo];
}

public struct ParamDeclInfo {
    public const name: string;
    public const isAnonymous: bool;
    public const typeCode: Code[CodeKind.Type];
    public const resolvedType: optional[type];
    public const defaultExpr: optional[Code[CodeKind.Expr]];
    public const isPack: bool;
    public const isForward: bool;
}

public struct VariantDeclInfo {
    public const name: string;
    public const discriminantExpr: optional[Code[CodeKind.Expr]];
    public const attrs: slice[AttrInfo];
}

public struct VarDeclInfo {
    public const name: string;
    public const typeCode: Code[CodeKind.Type];
    public const resolvedType: optional[type];
    public const initExpr: optional[Code[CodeKind.Expr]];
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
    public const typeDecl: optional[TypeDeclInfo];
    public const funcDecl: optional[FuncDeclInfo];
    public const fieldDecl: optional[FieldDeclInfo];
    public const varDecl: optional[VarDeclInfo];
    public const targetType: optional[type];
    public const typeInfo: optional[TypeInfo];
    public const funcInfo: optional[FuncInfo];
    public const fieldInfo: optional[FieldInfo];
    public const varType: optional[type];
}
```

### meta-quote-hygiene

**`quote` 跨模块分阶段求值与默认词法卫生规则** `[DONE]`

**插值在何处求值**

- 构造 `quote` 时，当前层的 `$(x)`、`$(xs)...` 和 `$#(name)` 在构造点的词法作用域与求值帧内求值，可读取生成器或装饰器的形参、局部编译期变量及定义模块符号。三种插值共用同一求值顺序，按源码从左到右深度优先遍历，每处求值一次。`quote` 外的插值在展开点求值。
- 每处插值都在下一处求值前完成捕获。对[序列展开](#meta-quote-splice) `$(xs)...`，此时读出并保存各元素，之后改写原序列不影响已捕获的元素。普通值插值 `$(s)` 中的切片仍是原存储的视图，借用须满足 [`ct-materialize`](#ct-materialize)。按值捕获在取得处遵守同一规则的原地点取值要求，不能借常量插值跳过拷贝检查。
- `$$(...)`、`$$#(...)` 及更多 `$` 的转义每经过一层 `quote` 剥离一个 `$`，到只剩一个时再在对应层求值。转义内部的当前层插值仍立即求值，如 `$$($(x))` 的 `$(x)`。

例如，设有 `comptime func next(n: &i32) -> i32 { n += 1; return n; }`。在编译期函数体中声明 `var n: i32 = 0;` 后，`quote[CodeKind.Expr] { $(next(n)) - $(next(n)) }` 生成表达式 `1 - 2`。

下例中，`xs` 借用 `a`。第二处插值修改 `a[0]` 时，第一处已保存 `i32`，因此 `gen()` 生成 `tuple[i32, bool]`。

```ink
comptime func change(a: &array[type, 1]) -> type {
    a[0] = u8;
    return bool;
}

comptime func gen() -> Code[CodeKind.Type] {
    var a: array[type, 1] = [i32];
    const xs: slice[type] = a;
    return quote[CodeKind.Type] { tuple[$(xs)..., $(change(a))] };
}
```

**按载荷类型嵌入**

| 载荷 | 允许位置与绑定 |
| --- | --- |
| 代码片段及其序列 | 按 [`meta-quote-splice`](#meta-quote-splice) 嵌入原语法结构，保留各项的词法起源与卫生隔离 |
| `type` 值 | `TypeHeadSegment` 与表达式位置直接使用已解析的类型实体。类型序列的展开位置见 [`meta-quote-splice`](#meta-quote-splice) |
| 满足 [`ct-materialize`](#ct-materialize) 只读共享物化条件的常量 | 可在编译期或运行期表达式位置嵌入常量值，按目标位置的类型和求值要求检查。`string` 始终是字符串字面量，`var x: $(s)` 在 `s` 为字符串时非法 |
| 其他纯编译期值 | 仅在 `quote` 展开后的[编译期求值上下文](#ct-eval-forms)嵌入，如 `comptime const` 初始化器、`comptime if` 条件或 `comptime(f($(x)))` 中的实参 |

下例中，`makeByteReader(4)` 将 `4` 嵌入两处。第一处给出编译期确定的[数组长度](02-types-and-conversions.md#type-builtin-compound)，第二处生成运行期比较 `i < 4`。若直接写 `n`，片段中保留的是待解析的标识符 `n`。

```ink
comptime func makeByteReader(n: usize) -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] {
        public func byteAt(buf: &const array[u8, $(n)], i: usize) -> optional[u8] {
            return if (i < $(n)) optional[u8](buf[i]) else optional[u8]();
        }
    };
}

$(makeByteReader(4));
```

**`$#(Expr)` 按名称或成员身份绑定**

- `DynamicIdent` 可用于 `DeclName`、`BindingName`、命名实参及泛型实参标签、循环与 `switch` 标签及跳转、类型路径、成员和表达式位置。声明、捕获与模板参数均遵循同一规则。
- 字符串须满足[标识符与 NFC 规则](../Ink-Lexical-Rules.md#41-标识符identifier与-nfc-规范化)，拒绝保留字和 `_`。生成的 `CallSite` 标识符在展开点按名查找，如 `$#("myVar")` 或 `Box[$#("Player")]`。成员和限定路径段在目标中查找可见成员。
- [`obj.$#(info)`、`p->$#(info)`](05-expressions-and-flow.md#op-deref)、[`p?.$#(info)`](05-expressions-and-flow.md#op-optional-chain) 和 [`super.$#(info)`](06-oop-and-interfaces.md#class-super-dispatch) 还接受[带声明身份的记录](10-reflection.md#meta-reflect-decl-identity)。按记录所指声明绑定。访问符选定的接收者须与记录绑定的宿主实例匹配，也可通过派生类访问该基类实例的成员。非成员函数和宿主实例错配均报编译错误，不退回按名查找。需要按名查找时显式写 `obj.$#(info.name)`。
- 成员身份允许 `@deriveEq` 访问同模块内卫生隔离的隐藏字段。绑定后仍须检查[模块可见性](01-basic-concepts.md#basic-vis-default)、[显式接口实现的调用限制](06-oop-and-interfaces.md#iface-class-ref-self)及[生命周期方法的调用限制](04-calls-and-lifecycle.md#init-syntax-scope)。
- 需要一等标识符代码片段时，使用 `quote[CodeKind.Expr] { $#(name) }`。

**裸标识符的查找顺序**

`Code[Kind]` 是不可变的编译期句柄，允许隐式拷贝，不支持 `==` / `!=`，不捕获运行期栈存储。每个模块、函数、词法块及同块遮蔽声明段各有独立的词法身份。每次展开只为模板自有的标识符增加本次展开的身份。标识符所属的词法身份和展开身份共同构成其上下文。

1. 按 [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin) 确定可查找的局部作用域和绑定。仅当声明上下文中的每项身份都出现在引用的上下文中时，该声明才参与查找。从中选择上下文最具体的声明。查找[实例化产物](#meta-instantiation-output)中的名字时，在到达模块前还查该实例的私有辅助作用域，沿用相同的上下文匹配规则。例如，同一次 `Wrap` 生成的包装体可引用它在 `topLevel` 中一同生成的私有函数。原函数体没有该展开身份。同一模板内部遵循[通常遮蔽规则](01-basic-concepts.md#basic-scope-shadow)。
2. 未命中时，`DefinitionSite` 引用先查同次展开生成的兄弟 `CallSite` 声明，再查引用的起源模块（含导入与 Prelude）。因此同一模板生成的私有函数可引用它一同生成的 `public struct Helper`。跨模块引用起源模块的运行期符号要求该符号为 `public`。
3. 均未命中时报未定义符号。跨模块的裸标识符无法误捕展开点的手写局部变量。例如，设 `x` 是运行期局部变量。在原函数中构造的 `quote { x }` 经包装后展开回原词法块或其内层，仍能命中原来的 `x`。若展开至其他函数，原局部 `x` 不在查找范围内。

例如，设 `ModC` 定义了返回 `i32` 的 `public` 运行期函数 `helper()`。`ModB` 将 `ModC` 构造的片段 `c`（`quote[CodeKind.Expr] { helper() }`）嵌入 `quote[CodeKind.Expr] { $(c) + 1 }`。最终在 `ModA` 展开时，`helper` 仍绑定到 `ModC` 的函数。

**新声明的作用域与可见性**

声明进入展开位置的直接作用域。`Decl` 进入目标模块或按 [`meta-instantiation-output`](#meta-instantiation-output) 进入实例的私有辅助作用域，`TypeMember` / `InterfaceMember` 进入目标类型、扩展或接口，`Base` 并入 `BaseClause`，`Stmt` 平铺至当前词法块或包装函数体。生成的嵌套块和函数内部声明仅在内部可见。卫生隔离的声明在跨单元类型键中的表示见 [`ffi-type-key`](09-layout-and-ffi.md#ffi-type-key)。

- 静态命名的局部声明、循环或 `switch` 标签及默认或显式 `private` 的辅助声明按展开身份隔离，不捕获插入的外部 `Code`。展开点的手写代码不能仅凭同名查到这些声明。是否允许同名登记见 [`basic-namespace-single`](01-basic-concepts.md#basic-namespace-single)。
- 动态声明名、动态标签及显式 `public` 声明采用 `CallSite` 可见性，含生成的 `extend` 和嵌套公开类型内的公开声明。声明体内的静态局部名称仍隔离。实例化产物还须遵守[顶层声明限制](#meta-instantiation-output)。
- 接口方法、枚举变体、类型主定义中[兑现接口的方法](06-oop-and-interfaces.md#iface-class-ref-self)和语言协议方法也采用 `CallSite`。动态声明同样遵循 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context) 的保留名规则。

例如，以下两次拼接使用不同的卫生标记。

```ink
comptime const m: Code[CodeKind.TypeMember] = quote[CodeKind.TypeMember] {
    private static func helper() -> void {}
};
struct S {
    $(m);
    $(m); // 编译错误，两个 helper() 的签名冲突
}
```

若第二次改为拼入 `private static func helper(x: i32) -> void {}`，两个方法可以重载。同模块手写的 `S.helper()` 仍不能按名找到这两个方法。若两次拼入的都是 `private const x: i32 = 0;`，则因字段 `x` 重名而报错。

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
- 空片段和空序列贡献零项。拼接以语法结构为单位，移除多余的分隔符，再按目标位置检查完整结果。表达式保留原有分组。自定义分隔符或二元运算符折叠用 `comptime for` 构造。

例如，设 `e` 是调用一个异步函数的表达式片段。构造 `quote[CodeKind.Expr] { await $(e) }` 时捕获 `e`。拼接后才按插入位置检查 [`await` 的归属](11-coroutines-and-async.md#async-await)。把该片段直接用作普通函数的返回表达式时，在语义检查阶段报错。`quote[CodeKind.Stmt] { yield $(item); }` 与 `quote[CodeKind.Stmt] { for await (x in $(items)) {} }` 同样按展开位置检查[产出](11-coroutines-and-async.md#async-yield)和[异步迭代](11-coroutines-and-async.md#async-for-await)。

**片段种类与目标位置**

`quote[Kind]` 按下表选择[主文法](../Ink-grammar-Rules.bnf)的解析入口。表中按声明顺序列出 `CodeKind` 的变体。省略 `[Kind]` 时，必须能从变量标注、返回类型或实参期望类型唯一确定 `Code[Kind]`。例如 `const c = quote { a + b };` 缺少期望类型，报编译错误。

| `CodeKind` | 片段解析入口 | 插入位置 |
| --- | --- | --- |
| `Expr` | `Expr` | 单个表达式。序列可并入位置实参（含 `GenericArgs`）、元组、集合和 `WhereClause` |
| `Stmt` | `Stmt*` | 语句列表中的独立拼接或整个 `ComptimeStmtBranch` |
| `Decl` | `TopLevelDecl*` | 顶层声明，不含导入 |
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
- `Param` 和 `TemplateParam` 保留形参名、类型、参数包标记与默认值，`Param` 还保留 `forward`。拼入 `ParamList`、`NormalParamList` 或 `LambdaParamList` 后，按目标位置复查 [C 变参](09-layout-and-ffi.md#ffi-c-variadic)、[转发](04-calls-and-lifecycle.md#call-param-forward)、[接口](06-oop-and-interfaces.md#iface-class-ref-self)、[属性](#attr-model) 和 [Lambda](04-calls-and-lifecycle.md#closure-type-anon) 的限制。空模板形参片段可单独构造，模板形参列表的确定时机和完整性见 [`gen-two-phase`](07-generics.md#gen-two-phase)。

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

---

## 7. `Attribute` 声明、挂载与记录类型

### attr-model

**内置属性与自定义属性统一契约** `[DONE]`

内置属性与通过 `AttributeDecl` 定义的属性共用语法、解析与求值规则。

内置属性的目标、签名和重复性以本表为准。未标明可重复的属性均为 `repeatable = false`。除另列的专用目标外，允许目标均按 [`attr-meta-enums`](#attr-meta-enums) 中的 `MetaTarget` 解释。属性名的顶层保留规则见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)。异步声明与生成器的附加限制见 [`async-declaration`](11-coroutines-and-async.md#async-declaration) 和 [`async-generators`](11-coroutines-and-async.md#async-generators)。

| 内置属性 | 允许目标 | 签名与实参限制 | 效果与附加约束 |
| --- | --- | --- | --- |
| `#[abi(...)]` | `TopLevelFunc`、`MemberFunc`（仅静态方法，含 `extend`）、`LocalFunc`、`Lambda`（仅无捕获）均须为非 `comptime`。另允许可指定调用约定的 `FuncType` 和带 `#[linkImport]` 或 `#[linkExport]` 的运行期 `TopLevelVar` | `(name: string)`，全局变量仅接受 `"C"` | [`ffi-abi`](09-layout-and-ffi.md#ffi-abi)、[`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol)、[`ffi-c-variadic`](09-layout-and-ffi.md#ffi-c-variadic) |
| `#[repr(...)]` | `Struct`、`Union`、`Enum` | `(kind: string)`，仅接受 `"C"` | [`layout-repr-c`](09-layout-and-ffi.md#layout-repr-c)、[`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag) |
| `#[packed]` | 带体 `Struct`、`Union` | 无参 | [`layout-packed`](09-layout-and-ffi.md#layout-packed) |
| `#[align(...)]` | `Class`、未标 `#[packed]` 的带体 `Struct` 或 `Union`、非导入的运行期 `TopLevelVar`、非 `comptime` 的 `Field`（`#[packed]` 类型仅允许静态字段） | `(alignment: usize)`，须为 2 的幂（含 1），且不超过目标平台支持的最大对齐值，否则报编译错误 | [`layout-align`](09-layout-and-ffi.md#layout-align) |
| `#[tag(...)]` | `Enum` | `(intType: type)`，仅接受一个位置实参，须为[内置整数类型](02-types-and-conversions.md#type-builtin-scalar)（含 `isize`、`usize`），否则报编译错误 | [`type-enum-discriminant`](02-types-and-conversions.md#type-enum-discriminant)、[`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag) |
| `#[linkImport]` | 无体 `TopLevelFunc`、`TopLevelVar`、无体 `Struct` 或 `Union`。均须为模块顶层、非泛型、非 `comptime` 声明 | `()` 或 `(symbol: string)`，无体 `Struct` 或 `Union` 仅允许 `()` | [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol) |
| `#[linkExport]` | 带体 `TopLevelFunc` 或 `TopLevelVar`，均须为非泛型、非 `comptime` 声明 | `()` 或 `(symbol: string)` | [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol) |
| `#[virtual]` | `MemberFunc`（仅 `class` 主定义中显式 `public` 的非泛型运行期实例方法，排除[显式接口实现](06-oop-and-interfaces.md#iface-class-ref-self)及 `__construct__`、`__init__`、`__copy__`、`__assign__`、`__move_assign__`、`__deinit__`） | 无参。接收者须为 `&self` 或 `&const self`。转发形参限制见 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward) | [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch) |
| `#[override]` | `MemberFunc`（主定义中的实例方法，排除 `__deinit__`）、带体 `InterfaceFunc` | 无参 | 覆写资格见 [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch) |
| `#[final]` | `Class`、`MemberFunc`（仅 `class` 虚方法，排除 `__deinit__`） | 无参 | [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch) |
| `#[reflect]` | `Struct`、`Class`、`Union`、`Enum`、`Interface`、`Attribute`（仅 `retention = AttrRetention.Runtime`）。排除无体不透明类型和非泛型的 [`IsComptimeOnly`](#ct-only-types) 类型 | 无参 | 泛型实例的处理及运行期查询见 [`reflect-runtime`](10-reflection.md#reflect-runtime) |
| `#[inline]` | 非 `comptime` 的带体 `MetaTarget.AnyFunc` 或 `Lambda` | `(mode: string = "hint")`，仅允许 `"hint"`、`"always"`、`"never"`，其他值报错 | 提示优化器是否内联。`#[inline("always")]` 与 `#[cold]` 互斥 |
| `#[cold]` | 非 `comptime` 的带体 `MetaTarget.AnyFunc` 或 `Lambda` | 无参 | 标记低频执行路径，供优化器调整代码布局 |
| `#[noreturn]` | `MetaTarget.AnyFunc`（含 `comptime func` 和导入原型）、`Lambda`。排除 `__construct__`、`__init__`、`__deinit__`、`__copy__`、`__assign__`、`__move_assign__`、`__cast_from__` 和 `#[init]` 钩子 | 无参 | [`flow-noreturn`](05-expressions-and-flow.md#flow-noreturn)、[全局分配器方法资格](03-memory-and-ownership.md#mem-new-delete) |
| `#[deprecated]` | `MetaTarget.TopLevelDecl`、`MetaTarget.TypeMember`、`MetaTarget.InterfaceMember` 中的具名声明 | `(message: string = "")` | 模块内外引用该实体时均发出静态废弃告警 |
| `#[allow(...)]` | `MetaTarget.TopLevelDecl`、`MetaTarget.Import`、`MetaTarget.TypeMember`、`MetaTarget.InterfaceMember`、`MetaTarget.LocalDecl`、`MetaTarget.Lambda`。该属性还允许用于声明级 `comptime if/for`、声明级或语句级 `ComptimeBlock` 和 `AttrSpliceDecl` | 一个或多个裸 Lint 标识符，可重复（`repeatable = true`） | 在该作用域及其展开产物中抑制指定告警。名称与未登记项见[告警名称](#attr-lint-names) |
| `#[test]` | `TopLevelFunc`（可直接调用的非泛型运行期带体函数，形参列表为空，返回 `void`） | 无参 | [单元测试选择与隔离](#attr-test) |
| `#[init]` | `TopLevelFunc`（非泛型、非 `comptime` 的带体 `func() -> void`，不允许有任何形参，包括带默认值的形参） | `(priority: i64 = 0)` | [`basic-init-hook`](01-basic-concepts.md#basic-init-hook)、[`basic-init-order`](01-basic-concepts.md#basic-init-order) |
| `#[globalAllocator]` | `TopLevelVar`（仅未标 `#[linkImport]` 的运行期 `const`） | 无参 | [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete) |
| `#[noncopyable]` | 带体 `Struct` 或 `Class` | 无参 | [`mem-copy-protocol`](03-memory-and-ownership.md#mem-copy-protocol) |
| `#[nonmovable]` | 带体 `Struct` 或 `Class` | 无参 | [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move) |
| `#[mutable]` | `Field`（仅 `struct` 或 `class` 主定义中的非 `comptime`、非引用类型的 `var` 实例字段） | 无参 | [`place-const-value`](03-memory-and-ownership.md#place-const-value) |

**声明、绑定与求值**

- `AttributeDecl` 只能在[模块顶层](01-basic-concepts.md#basic-decl-context)声明，不能前置 `comptime`。每个形参都须具名以生成同名记录字段，禁止匿名 `_`、引用类型（`&T`、`&const T`）和形参包 `...`。转发形参限制见 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward)。
- `AttrItem` 和 `Decorator` 的 `MetaPath` 前缀仅用于模块限定。末段在属性位置须绑定到内置属性或 `AttributeDecl`，在装饰器位置须绑定到 `DecoratorDecl`。模块和声明均可使用 [`basic-module-path`](01-basic-concepts.md#basic-module-path) 规定的导入别名。`using` 类型别名不能用作挂载名称，即使它指向属性生成的[记录类型](#attr-runtime-tag)。
- 泛型 `AttributeDecl` 和 `DecoratorDecl` 的模板实参可在挂载处用 `GenericArgs` 指定，或按 [`gen-deduction`](07-generics.md#gen-deduction) 推导。
- 解析路径后检查 `target`、`scope` 和 [`repeatable`](#attr-meta-enums)，再按签名限制绑定位置实参和命名实参，补全默认值。无形参或所有形参均有默认值时可省略括号，写作 `#[Name]`。
- 同一目标上按解析后的属性声明身份判重。导入别名、显式指定或推导出的模板实参均不改变该身份。`repeatable = false` 时重复挂载报编译错误。例如，给定 `template[T: type] attribute[target = MetaTarget.Struct] Mark(x: T);`，`#[Mark[i32](1), Mark(true)] struct S {}` 在第二次挂载处报错。改为 `repeatable = true` 后两项均保留。
- 非依赖实参在编译期求值。属性实参依赖尚未代入的模板参数时，定义点仍检查重复挂载，依赖实参的求值和校验推迟到相应的实例化点。反射结果见 [`meta-reflect-attribute`](10-reflection.md#meta-reflect-attribute)，属性的求值顺序及装饰器的执行时机与实参要求见 [`meta-expand-order`](#meta-expand-order)。
- 多变体 `EnumCaseDecl` 依变体声明顺序为每个目标独立处理整列挂载，等价于将属性列表分别写在各个单变体声明上。每个挂载按本节规定的时点独立求值实参、对自定义属性建立并拥有自己的记录，不拷贝首个变体的求值结果。例如 `#[Mark(probe())] case A, B;` 中，若 `probe` 每次执行一次未抑制的 `compileWarning` 并返回合法实参，先为 `A` 再为 `B` 求值，共产生两条告警。
- 挂在 `LambdaHeader` 上的 `#[allow(...)]` 只对该 Lambda 的形参、函数体和其中的展开产物生效，不影响外层作用域。[捕获初始化表达式](04-calls-and-lifecycle.md#closure-type-anon)仍使用外层的告警设置。

### attr-lint-names

**告警名称与扩展规则** `[DONE]`

[`#[allow(...)]`](#attr-model) 的参数在独立的告警名称表中查找。检查属性前确定本次可用的内置规则、组和扩展规则。扩展将自己的唯一前缀、下划线和非空规则名拼成一个[标识符](../Ink-Lexical-Rules.md#42-下划线与关键字分类)。不同扩展不得共用前缀，规范化后的完整名称不得与已登记规则或组冲突。

例如，`#[allow(unused_task, suspend_with_lock)]` 同时抑制[未使用任务](11-coroutines-and-async.md#async-task)和[持锁挂起](11-coroutines-and-async.md#async-frame)两项告警。

已登记的扩展名与内置单项一样按作用域抑制。未登记的名称触发 `unknown_lint` 告警，同一属性中其余合法项仍然生效。例如，登记前缀 `acme` 下的 `slow_path` 后，`#[allow(acme_slow_path)]` 可抑制该规则，误写为 `acme_slow_pth` 则报告未知名称。

### attr-test

**单元测试选择与隔离** `[DONE]`

- 按[内置属性表](#attr-model)识别 `#[test]` 标记的单元测试函数。被测包的单测版本纳入这些函数及指定的测试专用模块。其他版本在收集依赖前排除测试专用模块，普通模块仍按原有预处理和语法规则解析。
- 普通模块中，未选中的测试函数在收集其依赖和预登记名字前整项排除，不检查其签名和函数体，也不执行其装饰器。按属性身份识别标记。对[展开](#meta-expand-order)产生的声明，在得到声明时做同样的选择。生成声明或确定动态属性路径本身所需的求值和依赖仍然保留。
- 仅供测试的导入放在测试专用模块。普通模块的[导入](01-basic-concepts.md#basic-module-path)独立于函数选择，仍须正常解析。单测版本按原模块的[可见性](01-basic-concepts.md#basic-vis-default)检查声明。
- 用例的[运行配置与筛选](../architecture/toolchain/quality/testing.md#arch-quality-unit)在发现阶段处理，不改变本节的声明选择。

例如，`#[test] func smoke() -> void { checkMock(); }` 不要求普通版本提供 `checkMock`。若同一普通模块另有 `import mock;` 且普通版本缺少该依赖，仍在导入处报编译错误。在单测版本中，`#[test] func bad(x: i32 = 0) -> void {}` 因存在形参报编译错误。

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

- 声明视图的 `kind` 返回具体声明种类。类型和别名按种类匹配所有合法层级，`MemberType`、`MemberTypeAlias`、`LocalType`、`LocalTypeAlias` 仅用于筛选位置。例如顶层、成员和局部 `using` 的 `kind` 均为 `TypeAlias`，嵌套接口为 `Interface`。[显式接口实现](06-oop-and-interfaces.md#iface-class-ref-self)的 `kind` 为 `MemberFunc`。
- `scope` 按展开后的直接声明位置取值。模块顶层为 `TopLevel`，类型、接口或 `extend` 定义体内为 `Member`，局部块内为 `Local`。例如局部结构体自身为 `Struct` / `Local`，其中的方法为 `MemberFunc` / `Member`。装饰器生成顶层声明时另按 [`meta-decorator-slots`](#meta-decorator-slots) 检查宿主链。

下表的五个通配目标只用于筛选，不作为 `kind` 返回。匹配范围以本表为准，与[主文法](../Ink-grammar-Rules.bnf)中的同名产生式相互独立。表中每个成员也可单独指定。

| 通配目标 | 匹配成员 |
| --- | --- |
| `TopLevelDecl` | 仅模块顶层的 `TopLevelVar`、`TopLevelFunc` 和枚举中从 `Struct` 到 `Attribute` 的八种声明，不含 `Import` 和 `Decorator` |
| `TypeMember` | `Field`（实例与静态字段）、`MemberFunc`、`EnumCase`、`MemberType`、`MemberTypeAlias` |
| `InterfaceMember` | `InterfaceFunc` |
| `AnyFunc` | `TopLevelFunc`、`MemberFunc`、`InterfaceFunc`、`LocalFunc` |
| `LocalDecl` | `LocalFunc`、`LocalType`、`LocalTypeAlias`。局部变量不接受属性或装饰器 |

- 仅属性可指定 `Import`、`EnumCase`、`Lambda` 或 `Attribute`（挂载语法见 [`AttributeDecl`](../Ink-grammar-Rules.bnf)）。
- `MetaTarget.Decorator` 不可作为挂载目标（见 [`DecoratorDecl`](../Ink-grammar-Rules.bnf)）。`AttributeDecl` 或 `DecoratorDecl` 的 `target` 单独指定该值或在列表中包含该值时，语义检查在声明处报编译错误。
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

- [`AttrRetention.Comptime`](#attr-meta-enums) 生成 [`ct-only-types`](#ct-only-types) 规定的纯编译期类型，允许 `type`、`Code[Kind]` 等形参，合成全形参的 `comptime func __construct__`，不进入运行期二进制。
- `AttrRetention.Runtime` 生成普通只读值类型。构造器保留全部形参及默认值，包括通常会被 [`init-default-synth`](04-calls-and-lifecycle.md#init-default-synth) 排除的带默认值 `const` 字段。运行期可按可见性用位置或命名实参构造。

运行期 Tag 的字段不要求可拷贝。记录按普通 `struct` 处理，拷贝构造的合成条件见 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy)，访问权限与使用处诊断见 [`mem-copy-protocol`](03-memory-and-ownership.md#mem-copy-protocol)。[传参](04-calls-and-lifecycle.md#call-overload-viable)和[返回](04-calls-and-lifecycle.md#drop-order) 沿用各自的取值规则。

**声明与挂载物化检查**。`AttrRetention.Runtime` 在属性声明处检查生成的记录类型（即全部形参类型），泛型属性在具体实例化时检查。即使挂载时的实际值为空指针、空切片或联合体字段当前不活跃，记录类型也必须满足 [`ct-materialize`](#ct-materialize) 对只读共享物化的类型准入要求；挂载时求得的记录值按同一规则校验实际值并物化为只读静态常量。

记录查询分别见[编译期属性借用](10-reflection.md#meta-reflect-attribute)和[运行期 Tag 查询](10-reflection.md#reflect-runtime-lookup)。

```ink
#[noncopyable] struct Token { var id: i32; }
attribute[target = MetaTarget.Struct, retention = AttrRetention.Runtime] Mark(t: Token);

func makeMark() -> Mark {
    const a = Mark(Token(id = 1));
    // const b = a;          // 编译错误，Mark 的字段 t 不可拷贝
    return move(a);
}
```
