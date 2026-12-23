# 04. 参数传递、重载决议、对象生命周期与闭包 `[DONE]`

实参、形参、函数类型和闭包的语法见[主文法](../Ink-grammar-Rules.bnf)。重载声明见 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims)，调用点决议见 [`call-overload-viable`](#call-overload-viable)。

---

## 1. 参数传递模式（按值 `T` / `&T` / `&const T` / 模板 `forward`）

### call-arg-syntax

**实参传递方式由形参决定** `[DONE]`

`ArgumentList` 中不标注传递方式。编译器根据形参类型和实参的地点分类确定如何传递，见 [`place-category`](03-memory-and-ownership.md#place-category)。普通形参的重载限制见 [`basic-overload-excluded`](01-basic-concepts.md#basic-overload-excluded)。

直接调用声明或[保留匿名类型的闭包](#closure-type-anon)时，实参绑定见 [`call-overload-viable`](#call-overload-viable)。通过 [`FuncType`](09-layout-and-ffi.md#ffi-abi) 间接调用时，即使已知原声明，也必须按位置传齐全部固定实参，否则报编译错误。额外的 C 变参见 [`ffi-c-variadic`](09-layout-and-ffi.md#ffi-c-variadic)。

按[求值顺序](01-basic-concepts.md#basic-exec-order)逐项绑定时，调用方持有已初始化的拥有实参，含按值接收者。进入被调入口时一次性交给被调方，交接本身不增加构造或析构。若后续实参求值时挂起，已绑定的实参仍由调用方持有，取消时按 [`async-cleanup`](11-coroutines-and-async.md#async-cleanup) 清理。[合成构造器](#init-default-synth)直接初始化字段，不另计拥有实参。

例如，给定 `func f(x: i32 = 1) -> i32 { return x; }` 和 `const p: func_ptr(i32) -> i32 = f;`，`f()`、`f(x = 2)` 和 `p(2)` 合法，`p()` 和 `p(x = 2)` 在实参绑定时报错。

```ink
func inc(x: &i32) -> void { x += 1; }

func demoInc() -> void {
    var v: i32 = 0;
    inc(v);     // x 直接绑定 v，调用后 v 为 1
    // inc(&v); // 调用检查报错，取址得到 *i32，不能绑定到 &i32
}
```

### call-param-ref

**可写引用 `&T` 的直接绑定** `[DONE]`

`&T` 必须直接绑定到可变左值（[`place-category`](03-memory-and-ownership.md#place-category) 中的 `MutablePlace`），并满足[局部初始化](03-memory-and-ownership.md#mem-raii-assign)和[对齐](09-layout-and-ffi.md#layout-packed)要求。常规绑定要求目标类型与 `T` 精确匹配。引用的适用位置和已有 `&T` 的透明绑定见 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)。

- 唯一的类型例外是 [`conv-implicit-polymorphic`](02-types-and-conversions.md#conv-implicit-polymorphic) 规定的引用向上绑定。经基类或接口引用操作对象的限制见 [`mem-raii-assign`](03-memory-and-ownership.md#mem-raii-assign) 和 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)。
- 禁止为绑定物化临时值或在转换后写回。例如，给定局部变量 `var a: array[i32, 2] = [1, 2];`，`const r: &slice[i32] = a;` 在绑定检查时报编译错误，因为 [`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr) 的数组转切片不能用于可写引用绑定。
- `&T` 形参不得声明默认值，违反时在语义检查阶段报错。虚方法覆写与接口兑现的签名要求见 [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch)。
- 返回 `&T` 的调用产生 `MutablePlace`，不延长目标寿命。直接借用的返回检查见 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)，失效后的访问见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)。

### call-param-const-ref

**只读 `&const T` 引用绑定：零拷贝直绑与临时物化** `[DONE]`

适用于函数 / 方法形参 `x: &const T`、局部只读引用 `const r: &const T = expr;`、`struct` / `class` 只读引用字段及 `-> &const T` 返回：

- **可接受地点**。接受 `MutablePlace`、`ConstPlace` 和 `Rvalue`。直接绑定须满足[局部初始化](03-memory-and-ownership.md#mem-raii-assign)和[对齐](09-layout-and-ffi.md#layout-packed)要求，局部绑定、字段初始化和引用返回的寿命见 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)。
- **零拷贝直接绑定（优先）**：
  1. `ArgTy == T`（或 `&T` / `&const T`）且为左值（含 `*p` 解引用目标）或精确同类型纯右值 `Rvalue`（含 `IsNonMovable` 纯右值临时）时，直接绑定原对象地址或当前语句临时槽地址（零拷贝、零搬移）；
  2. 派生 `class` → `&const Base` 及接口实现类型 → `&const Interface` 的零拷贝直绑与纯右值临时物化析构按 [`conv-implicit-polymorphic`](02-types-and-conversions.md#conv-implicit-polymorphic) 与 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism) 执行。
- **合法临时物化**：其余满足 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 白名单的情形按转换规则物化临时值后只读绑定，在形参位临时值寿命遵循 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)。

### call-param-forward

**模板转发形参 `forward` 与 `forward(expr)`** `[DONE]`

- **声明边界**：
  - `forward` 是 `ParamCore` 上的传递修饰符，如 `forward x: T`、`forward args: Ts...`。它不构成一等类型。对重载的影响见 [`basic-overload-excluded`](01-basic-concepts.md#basic-overload-excluded)。文法禁止默认值 `= Expr`。禁止匿名形参名 `_` 和顶层引用类型。直接写 `forward x: &T`、`forward x: &const T` 或经非依赖别名得到引用时，在定义点报错。若仅在代入依赖类型后才得到顶层引用，按[签名代换失败](07-generics.md#gen-two-phase)处理。此限制适用于显式和默认模板实参，形参包逐项检查。
  - 函数或方法本身须带 `TemplateHeader`，仅外层类型带模板头不够。适用范围包括泛型局部函数、编译期函数、扩展方法及允许泛型的 `__construct__`、`__call__`、`__cast_from__`。运算符协议的额外限制见 [`op-protocol-table`](05-expressions-and-flow.md#op-protocol-table)。
  - 禁止用于类虚方法、接口方法、属性、装饰器及指定 `#[abi(...)]`、`#[linkImport]`、`#[linkExport]` 或 `#[init]` 的声明。含转发形参的函数只能直接调用。
- **模板推导与三态物理传递特化（`MutRef` / `ConstRef` / `OwnedRvalue`）**：
  - 按 [`gen-deduction`](07-generics.md#gen-deduction) 剥离 `forward` 修饰，`T` 和包 `Ts` 中的每一项都推导为非引用类型。
  - 设代入后的非引用类型为 `P`。`P` 可以是裸接口 `I`，例如直接声明 `forward x: I` 或向 `forward x: T` 代入 `T = I`。此时只允许 `MutRef` 和 `ConstRef`，不能绑定接口引用时该候选不可行。禁止为 `I` 分配 `OwnedRvalue` 槽。
  - 每个转发实参（含包内各项）须满足 [`layout-packed`](09-layout-and-ffi.md#layout-packed) 的转发要求，再按地点确定传递模式。模式向量参与函数单态化及其局部类型身份，见 [`gen-packs-and-value-params`](07-generics.md#gen-packs-and-value-params)。
    1. **`MutRef`（物理 `&P`）**。实参为满足 [`call-param-ref`](#call-param-ref) 的 `MutablePlace`。体内 `x` 与 `forward(x)` 均为 `MutablePlace`。
    2. **`ConstRef`（物理 `&const P`）**。实参为满足 [`call-param-const-ref`](#call-param-const-ref) 零拷贝直绑的 `ConstPlace`，或下列两种 `Rvalue` 之一。若 `P` 为非 `#[final]` 的 `class`，接受其派生类右值。若 `P` 为接口，接受实现该接口的具体类型右值。两种右值都绑定调用点的语句临时。体内 `x` 与 `forward(x)` 均为 `ConstPlace`。
    3. **`OwnedRvalue`（物理按值拥有槽 `P`）**。接收其余 `Rvalue` 实参或经 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 物化的临时值。体内裸访问 `x` 为只读 `ConstPlace`。退出时的清理见 [`drop-order`](#drop-order)。若 `P` 为 `IsNonMovable`，`OwnedRvalue` 下的 `forward(x)` 报不可移动错误，应转发构造实参至 `new T(forward(args)...)`。
- **`forward(expr)` 原语表达式（`ForwardExpr`）**：
  - 仅接受当前直接封闭模板函数/方法的单 `forward` 形参名 `x`、包展开位中的 `forward` 形参包名 `args` 或下标 `args...[i]`（`LambdaExpr` 的 `CaptureList` 属于外层作用域，故 `[xs = forward(args)...]` 合法）；
  - `MutRef` 展开为 `x`（`MutablePlace`），`ConstRef` 展开为 `x`（`ConstPlace`），只有 `OwnedRvalue` 展开为[绑定移出 `move(x)`](03-memory-and-ownership.md#mem-raii-move)，静态标记已移出以防二次转发。
  - 多层透传无损保留 3 种地点分类；位于 [`ct-typeof`](08-comptime-and-metaprog.md#ct-typeof) 等不求值上下文时不消费 `OwnedRvalue` 形参（注意 `typeof` 剥离引用外壳，转发按值返回时使用 `-> (typeof(f(forward(args)...)))`，转发引用返回时须显式标注 `-> &R` / `-> &const R`）。

下例中，右值 `S()` 在显式指定 `I` 与推导出 `S` 时采用不同的传递模式。

```ink
interface I {}
struct S : I {}

template[T: type] func relay(forward x: T) -> void {}

func demoForward(s: &S, r: &const S) -> void {
    relay[I](s);    // MutRef，绑定 &I
    relay[I](r);    // ConstRef，绑定 &const I
    relay[I](S());  // ConstRef，临时 S 存活到本语句结束
    relay(S());     // 推导 T = S，OwnedRvalue
    // relay[I](true);  // 编译错误，bool 不能绑定到接口 I
}

// func bad(x: I) -> void {}  // 编译错误，裸接口不能按值传递
```

**转发构造实参和参数包**

```ink
template[T: type, Args: type...]
func makeBoxPtr(forward args: Args...) -> *T {
    return new T(forward(args)...);
}

template[F: type, Args: type...]
func invoke(f: F, forward args: Args...) -> (typeof(f(forward(args)...))) {
    return f(forward(args)...);
}

template[Args: type...]
func forwardChain(forward args: Args...) -> void {
    // 透传多层：每项独立保持 MutablePlace / ConstPlace / Rvalue
    invoke(targetFn, forward(args)...);
}

template[Args: type...]
func forwardByIndex(forward args: Args...) -> void {
    comptime for (var i: usize = 0; i < packLen(args); i += 1) {
        handleOne(forward(args...[i]));  // 按下标逐项独立转发与跟踪移出状态
    }
}

template[T: type]
func badDoubleForward(forward x: T) -> void {
    consume(forward(x));
    consume(forward(x));                 // 传入 OwnedRvalue（如 move(file)）时编译期报 Use-After-Move 错误
}

// func badNonTemplate(forward x: i32) -> void {}        // Error: call-param-forward（非模板函数禁止 forward）
// template[T: type] func badRef(forward x: &T) -> void {} // Error: call-param-forward（禁止顶层引用类型）
```

以下两个重载共存时，`f[&i32](v)`（`v: i32`）选中第二个。若删除第二个，调用报无可行候选，并指出 `x` 代入后为引用。

```ink
template[T: type] func f(forward x: T) -> void {}
template[T: type] func f(x: i32, extra: bool = false) -> void {}
```

### call-param-class-self

**实例方法的接收者绑定** `[DONE]`

实例方法（含扩展方法）按下表绑定 `self`。构造目标槽的接收者绑定见 [`init-syntax-scope`](#init-syntax-scope)。非 `#[final] class` 的全部实例方法（含私有和扩展方法）及接口方法只允许 `&self` 或 `&const self`。

| 接收者 | 绑定规则 |
| --- | --- |
| `&self` | [可写引用](#call-param-ref) |
| `&const self` | [只读引用](#call-param-const-ref) |
| `self` | [按值拷贝](03-memory-and-ownership.md#mem-struct-copy)或[移动](03-memory-and-ownership.md#mem-raii-move)，方法拥有该值 |

方法体内的地点分类见 [`place-category`](03-memory-and-ownership.md#place-category)，退出时的析构见 [`drop-order`](#drop-order)。类虚方法的额外限制见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)。生命周期协议的接收者见[构造器与初始化钩子](#init-syntax-scope)、[析构](#drop-raii-aggregate)和[拷贝与赋值协议](03-memory-and-ownership.md#mem-copy-protocol)。

---

## 2. 调用点重载决议

### call-overload-viable

**候选收集与可行性筛选（Viable Candidates）** `[DONE]`

调用表达式的期望结果类型不参与重载决议。函数名取值时的期望类型见 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable)。

1. **收集候选与主定义优先分层**：
   - 收集当前可见的同名候选。显式给出泛型实参列表时，按 [`gen-deduction`](07-generics.md#gen-deduction) 确定候选范围。
   - 方法调用先查主定义、基类和接口。类方法的有效声明见 [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch)，接口方法的实现与消歧见 [`iface-class-ref-self`](06-oop-and-interfaces.md#iface-class-ref-self) 和 [`iface-disambig`](06-oop-and-interfaces.md#iface-disambig)。类型限定调用的候选和绑定见 [`class-super-dispatch`](06-oop-and-interfaces.md#class-super-dispatch)。
   - 对全部主候选执行第 2–4 步，即使只有一个主候选也要筛选。只要存在可行主候选，就只在其中决议，遇到歧义也不回退。没有可行主候选时，按 [`extend-methods`](06-oop-and-interfaces.md#extend-methods) 的可见性和类层级依次筛选扩展候选。
   - 上述筛选顺序不改变[扩展声明冲突的检查时机](06-oop-and-interfaces.md#extend-methods)。
2. **形参绑定与默认值**。直接调用时，先按 [`gen-packs-and-value-params`](07-generics.md#gen-packs-and-value-params) 展开 `ArgumentList` 中的实参包。对每个候选，按 [`call-param-class-self`](#call-param-class-self) 和 [`class-super-dispatch`](06-oop-and-interfaces.md#class-super-dispatch) 处理适用的接收者，再依次绑定其余实参。
   1. **位置实参**按形参声明顺序逐一绑定。带默认值的形参可出现在非末尾，绑定时不得跳过。遇到形参包时，将全部剩余位置实参绑定到该包，允许零项。多出的位置实参若不属于 [C 变参](09-layout-and-ffi.md#ffi-c-variadic)，则淘汰该候选。
   2. **命名实参**按名称绑定，不调整已绑定的位置实参。匿名形参 `_` 可重复声明。匿名形参与形参包不参与按名查找。找不到对应形参或该形参已绑定时，淘汰该候选。
   3. **仍未绑定的非包形参**采用默认值，缺少默认值则淘汰该候选。默认表达式在声明处按词法作用域解析。该签名的全部函数形参（含当前形参和形参包）均不参与查找，禁止引用 `self`。可见的模板参数和闭包显式捕获的其他名字仍可用。仅在选中该候选且调用点省略对应实参时，默认值按 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order) 重新求值。虚方法默认值见 [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch)。
3. **泛型推导、`forward` 三态绑定与 `where` 校验**。按 [`gen-deduction`](07-generics.md#gen-deduction) 与 [`closure-type-inference`](#closure-type-inference) 推导缺失模板实参，推导失败则淘汰当前候选。按 [`call-overload-context`](#call-overload-context) 检查已代入类型的 `forward` 形参，再按 [`call-param-forward`](#call-param-forward) 确定物理传递模式，以便在代入签名时求值返回类型中的依赖表达式，如 `-> (typeof(f(forward(args)...)))`。签名代换、`where` 求值和失败处理见 [`gen-two-phase`](07-generics.md#gen-two-phase)。
4. **调用阶段与单实参传递可行性**
   - 对仅编译期可用的候选，按 [`ct-eval-forms`](08-comptime-and-metaprog.md#ct-eval-forms) 检查调用点的阶段，不满足要求时淘汰该候选。
   - 按 [`call-overload-context`](#call-overload-context) 检查各实参与对应形参的匹配，复用推导阶段已确定的结果。
   - 带裸 `'...'` 的 `#[linkImport]` C ABI 变参原型按 [`ffi-c-variadic`](09-layout-and-ffi.md#ffi-c-variadic) 校验可变实参。

有可行候选时，按 [`call-overload-ranking`](#call-overload-ranking) 和 [`call-overload-tiebreak`](#call-overload-tiebreak) 决议。若最终可行候选集为空，除 [`init-syntax-scope`](#init-syntax-scope) 允许的直接初始化外，报无匹配重载错误。

给定 `func f(x: i32 = 10, y: i32) -> i32 { return x - y; }`，`f(y = 3)` 返回 `7`。`f(3)` 和 `f(3, x = 4)` 都把 `3` 绑定到 `x`，分别因缺少 `y` 和重复绑定 `x` 在实参绑定时淘汰唯一候选，报编译错误。

若模块中声明 `const x: i32 = 7;` 和 `func read(x: i32 = x) -> i32 { return x; }`，则 `read()` 返回 `7`。即使调用方有同名局部变量，默认表达式中的 `x` 仍绑定到该模块常量。

例如，`template[Ts: type...] func tail(args: Ts..., _: bool) -> void {}` 在[检查声明](07-generics.md#gen-two-phase)时即报错。改为 `flag: bool` 后可直接调用 `tail(1, flag = true)`。改为 `_: bool = false` 后，`tail(1, true)` 将两个位置实参都绑定到 `args`，匿名形参取默认值 `false`。

例如，设 `S` 的唯一主候选是 `template[T: type] where (T == i32) func f(&const self, x: T) -> void`，扩展提供 `func f(&const self, x: bool) -> void`。对 `s: S` 调用 `s.f(true)` 时，主方法推得 `T = bool`，约束不成立。若该扩展可见，则选中扩展方法，否则报无匹配重载错误。

**后置校验**。选定唯一最佳重载后，按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 和 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move) 检查按值传递的可拷贝性、可移动性及调用中的直接借用与移出冲突。若实参需要[按值上转到基类](02-types-and-conversions.md#conv-implicit-polymorphic)，此时检查基类的拷贝是否可用。这些检查或后续的[编译期求值与物化](08-comptime-and-metaprog.md#ct-materialize)失败时，报编译错误，不回退到其他候选。

#### call-overload-context

**调用实参的独立定型与期望类型**

先在无外层期望类型的条件下，按实参表达式自身的规则推导。能得到具体类型时，该类型就是所有候选共用的**独立定型结果**。未定型数字在此取 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 的默认类型，实际定型和舍入仍按 [`conv-implicit-literal`](02-types-and-conversions.md#conv-implicit-literal) 对最终目标进行。推导保留原表达式的地点和来源，不引入中间绑定，也不为尝试不同候选额外求值或物化实参。

实参绑定到裸 `...` 时，独立定型结果的适用范围见 [`ffi-c-variadic`](09-layout-and-ffi.md#ffi-c-variadic)。

在当前候选层内，对每个候选逐一检查已绑定的实参，只有一个候选时也适用。`&T`、`&const T`、`forward` 与按值 `T` 的传递条件分别见 [`call-param-ref`](#call-param-ref)、[`call-param-const-ref`](#call-param-const-ref)、[`call-param-forward`](#call-param-forward) 和 [`conv-implicit`](02-types-and-conversions.md#conv-implicit)。

1. **优先使用独立定型结果**。该结果能直接绑定或经传递方式允许的[隐式转换](02-types-and-conversions.md#conv-implicit-composition)匹配时，采用该匹配。对函数名可直接使用 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable) 允许的转换。
2. **按需下推期望类型**。仅当没有独立定型结果或该结果无法传递时，才按表达式自身的规则尝试下推。将候选的具体形参类型剥离传递方式后作为期望类型，重新检查原表达式，再检查所得结果能否传递。下推范围和阻断边界见 [`conv-implicit-literal`](02-types-and-conversions.md#conv-implicit-literal)，闭包的推导条件见 [`closure-type-inference`](#closure-type-inference)，模板参数的推导约束见 [`gen-deduction`](07-generics.md#gen-deduction)。
3. **记录匹配结果**。实参的形态、长度、类型、数值范围或传递方式不满足目标要求时，淘汰该候选。已有独立定型结果、但必须经第 2 步才能匹配的实参，记作**重新定型**并按[转换等级](#call-overload-ranking)参与比较。即使形参类型由模板推导得出，也按调用点的原表达式判断。

例如 `[]` 缺少元素类型，`9223372036854775808` 超出默认整型范围。两者均无独立定型结果，分别可由切片和 `u64` 形参定型，均不算重新定型。表达式本身的错误（如 `1 / 0`）和 [`gen-two-phase`](07-generics.md#gen-two-phase) 规定的硬错误仍须报告。

```ink
func f(x: i32) -> void {}
func f(x: i64) -> void {}
func narrow(x: i32) -> void {}
func put(xs: array[i32, 2]) -> void {}
func put(xs: array[i64, 2]) -> void {}
func view(xs: slice[i32]) -> void {}
func span(r: Range[usize]) -> void {}
func span(r: Range[i32]) -> void {}

func checkArguments(c: bool) -> void {
    f(1);                             // 选中 i64
    f(1 + 2);                         // 选中 i64
    f(if (c) 1 else 2);               // 选中 i64
    const x = if (c) 1 else 2;
    f(x);                             // 选中 i64
    f(cast[i32](1));                  // 选中 i32
    narrow(1);                        // 选中 i32
    narrow(if (c) 1 else 2);          // 两个分支均可按 i32 定型
    // narrow(x);                     // 编译错误，已绑定的 i64 不能隐式转为 i32
    put([1, 2]);                      // 选中 array[i64, 2]
    put([cast[i32](1), 2]);           // 选中 array[i32, 2]
    view([]);                         // 直接构造空的 slice[i32]
    view([1, 2]);                     // 下推 i32，构造数组后转为切片
    // span(1..5);                    // 编译错误，两个候选都须改变端点类型且等级相同，重载歧义
    const r: Range[usize] = 1..5;
    span(r);                          // 选中 Range[usize]
}
```

### call-overload-ranking

**单实参转换等级与多参数支配关系** `[DONE]`

按调用点实参位置比较候选，包括方法调用的隐式接收者 `self`。命名实参按调用点的书写顺序对应。采用默认值的形参不占实参位置，计数见 [`call-overload-tiebreak`](#call-overload-tiebreak)。

每个可行候选只生成一个转换等级向量。候选 `A` 严格支配 `B`，当且仅当每个位置上 `A` 的等级都不劣于 `B`，且至少一个位置严格优于 `B`。剔除所有被严格支配的候选，余下候选按[决胜规则](#call-overload-tiebreak)处理。

下表从优到劣排列。按原实参识别未定型数字、`nullptr` 及函数名。`T` 表示剥离传递方式后的形参类型。同类型绑定按形参声明的传递方式定级，[`forward`](#call-param-forward) 的物理传递模式不影响等级。

| 等级 | 匹配条件 |
| --- | --- |
| 1a | 同类型零转换。可变左值绑定 `&T` 或 `&self`，只读左值或右值绑定按值、只读引用或 `forward` |
| 1b | 同类型零转换。可变左值绑定按值、只读引用（含 `&const self`）或 `forward` |
| 1c | 指针或切片仅增加只读限定的[单步转换](02-types-and-conversions.md#conv-implicit-view-ptr)。包括 `*T → *const T`（含接口指针）和 `mut_slice[T] → slice[T]` |
| 2 | 仅对未定型数字[定型](02-types-and-conversions.md#conv-implicit-literal)，含默认定型推导模板参数或形成 `OwnedRvalue` |
| 3a | 其余单步转换且不增加只读限定。包括[多态上转](02-types-and-conversions.md#conv-implicit-polymorphic)（含按值 `Derived → Base`）、数组转切片、[函数值转换](02-types-and-conversions.md#conv-implicit-callable)及 [`nullptr` 到任一允许的目标](02-types-and-conversions.md#conv-nullptr)（含只读指针） |
| 3b | 单步多态上转或数组转切片同时增加只读限定。如 `*Derived → *const Base`、可变数组左值转 `slice[T]` |
| 4(r) | 需要[重新定型](#call-overload-context)。`r` 为重新定型后按 1a 至 3b 得到的等级。所有 4(r) 均劣于 3b，彼此按 `r` 比较 |
| 5 | 仅用于 `#[linkImport]` C 变参的裸 `...` 尾部 |

- 只按整个实参到形参的外层匹配定级。子表达式的定型与转换不另计等级。例如 `[1, 2]` 传给 `array[i32, 2]` 和 `slice[i32]` 都先构造 `array[i32, 2]`，分别为 4(1a) 和 4(3a)。两者同时重载时数组重载胜出。`[]` 直接传给 `slice[i32]` 为 1a。
- 上述规则同样适用于按值或引用 `self`、接口上转和 `forward` 的临时物化。对多态借用和数组视图，可变左值绑定可写目标为 3a，绑定只读目标为 3b。只读左值或右值绑定只读目标为 3a。
- 同级不按继承距离或转换种类细分，也不再比较数字的默认类型、位宽或符号性。例如仅有两个非泛型重载 `f(i32)` 和 `f(u32)` 时，`f(1)` 的两个候选等级均为 4(2)，报重载歧义。`f(-1)` 仅匹配 `i32`，`f(4294967295)` 仅匹配 `u32`。
- 例如两个非泛型重载的唯一形参分别为 `func_ptr() -> void` 与 `func() -> void`。直接传入同签名的 Ink 自由函数名或无捕获闭包时，两项[函数转换](02-types-and-conversions.md#conv-implicit-callable)均为 3a，其他条件相同则报歧义。先绑定到 `func_ptr() -> void` 再传入时，指针重载以同类型匹配胜出。

下表每行是一组独立的非泛型重载。

| 调用 | 形参类型 | 各候选的等级向量（依次） | 决议结果 |
| --- | --- | --- | --- |
| `f(1, 2)` | `(i64, i32)`、`(i32, i32)` | `(2, 4(2))`、`(4(2), 4(2))` | 选中 `(i64, i32)` |
| `f(1, 2)` | `(i64, i32)`、`(i32, i64)` | `(2, 4(2))`、`(4(2), 2)` | 歧义，两个位置互有胜负 |
| `f(1, 2)` | `(i64, i32)`、`(i32, i64)`、`(i64, i64)` | `(2, 4(2))`、`(4(2), 2)`、`(2, 2)` | 选中 `(i64, i64)` |
| `f((1, 2.0))` | `tuple[i32, f32]`、`tuple[i64, f64]` | `(4(1a))`、`(1a)` | 选中 `tuple[i64, f64]` |
| `f(1..5)` | `Range[i32]`、`Range[i64]` | `(4(1a))`、`(1a)` | 选中 `Range[i64]` |
| `f([1, 2])` | `slice[i64]`、`array[i32, 2]` | `(3a)`、`(4(1a))` | 选中 `slice[i64]`，独立推得的数组可转为切片 |
| `f([1, 2], 1)` | `(slice[i64], i64)`、`(array[i64, 2], i32)` | `(3a, 2)`、`(1a, 4(2))` | 歧义，前者第二项更优，后者第一项更优 |
| `f([])` | `slice[i64]`、`slice[i32]` | `(1a)`、`(1a)` | 歧义，等级相同且无法决胜 |

下例假定 `Derived` 继承 `Base` 且可无参构造。

```ink
func show(s: &const string) -> void {}
template[T: type] func show(x: T) -> void {}

func num(x: i32) -> void {}
template[T: type] func num(x: T) -> void {}

func h(x: *Derived) -> void {}
func h(x: *Base) -> void {}

func usePtr(p: *i32) -> void {}
func usePtr(p: *const i32) -> void {}

func useSlice(s: mut_slice[i32]) -> void {}
func useSlice(s: slice[i32]) -> void {}

template[T: type] func pass(forward x: T) -> void {}
func pass(x: *const i32) -> void {}

func demo(derivedPtr: *Derived, buf: mut_slice[i32]) -> void {
    var v: i32 = 1;
    var p: *i32 = &v;
    const q: *i32 = &v;
    var s: string = "hi";
    var d = Derived();
    show(s);                   // OK: 非泛型 &const string（Rank 1b）与泛型 T（Rank 1b）平级，规则 1 选非泛型
    num(1);                    // 泛型 T = i64 的等级 2 优于非泛型 i32 的 4(2)
    num(cast[i32](1));         // 两者均为 1a，选中非泛型 i32
    h(&d);                     // OK: *Derived（Rank 1a）优于 *Base（Rank 3a）
    h(derivedPtr);             // OK: *Derived（Rank 1b）优于 *Base（Rank 3a）
    // h(nullptr);             // 歧义，两个目标都是 Rank 3a
    // usePtr(nullptr);        // 歧义，指向可写或只读目标都是 Rank 3a
    usePtr(p);                 // OK: *i32（Rank 1b）优于 *const i32（Rank 1c）
    usePtr(q);                 // OK: *i32（Rank 1a）优于 *const i32（Rank 1c）
    useSlice(buf);             // OK: mut_slice[i32]（Rank 1b）优于 slice[i32]（Rank 1c）
    pass(p);                   // OK: 泛型 forward（Rank 1b）优于非泛型 *const i32（Rank 1c）
}
```

### call-overload-tiebreak

**决胜规则与歧义诊断** `[DONE]`

对 [`call-overload-ranking`](#call-overload-ranking) 留下的候选按下列规则决胜。

- 只剩一个候选时直接选中。
- 若不同候选在各位置互有胜负，例如 `(3a, 1a)` 与 `(1a, 3a)`，直接报重载歧义。
- 仅当全部剩余候选的等级向量相同时，才依次按以下条件决胜。
  1. 优先选择声明自身不带 `TemplateHeader` 的函数或方法。外层泛型 `struct`、`class` 或 `extend` 的模板头不计入。
  2. 统计本次调用中实际采用默认值的普通形参数量，优先选择数量较少的候选。[`gen-deduction`](07-generics.md#gen-deduction) 补全的默认模板实参不计入。
  3. 模板候选中，优先选择不含形参包的候选。

不比较 `where` 蕴含关系或形参模式的特化程度。仍有多个候选时报告歧义，不按声明顺序选择。

显式实例化泛型函数后取值（如 `const fp = inspect[i32];`）及泛型扩展中的静态方法取值按 [`gen-two-phase`](07-generics.md#gen-two-phase) 筛选候选。函数值的转换、推导与歧义判定见 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable)。扩展冲突诊断以及别名和静态常量的查找见 [`extend-methods`](06-oop-and-interfaces.md#extend-methods)。

```ink
interface Display {}
struct MyDisplay : Display {}          // 无字段，可隐式拷贝
template[T: type] struct Wrapper { public var v: T; }

// 1. 按类型或约束特化统一在单一泛型函数内用 comptime if 表达
template[T: type]
func format(x: T) -> string {
    comptime if (T is Display) {
        return "display";
    } else {
        return "generic";
    }
}

// 2. 区分默认模板实参、普通形参默认值和形参包
template[T: type, Policy: type = bool] func send(x: T) -> void {}
template[T: type] func send(x: T, flags: i32 = 0) -> void {}

template[T: type] func log(x: T) -> void {}
template[Ts: type...] where (packLen(Ts) > 0) func log(args: Ts...) -> void {}

// 3. 形参结构不等价的多个泛型模板重叠直接报歧义
template[T: type] func clone(x: T) -> T { return x; }
template[U: type] func clone(x: Wrapper[U]) -> Wrapper[U] { return x; }

func tiebreakDemo(d: MyDisplay, w: Wrapper[i32], n: i32) -> void {
    _ = format(d);        // OK: 单一泛型函数内由 comptime if 选 Display 分支
    send(d);              // 选第一个 send。Policy 默认取 bool 不计数，第二个 send 须采用 flags 的默认值
                          // 若删去第二个 send 的整个 flags 形参，两个候选都计 0，重载决议报歧义
    log(n);               // OK: 规则 3 非形参包优先，选固定单参 log(x: T)
    // _ = clone(w);      // Error: 两个泛型模板平级重叠，直接报重载歧义
    _ = w;
}
```

---

## 3. 构造、RAII 确定性析构与 `defer` 生命周期协议

### init-syntax-scope

**构造入口与生命周期方法签名** `[DONE]`

`struct` 和 `class` 的普通构造分为[字段构造](#init-definite)和[对象就绪后的初始化](#init-complete)。只有两者的主定义可声明下列方法，均须为带体实例方法。动态声明名见 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context)，派发方式见 [`class-dispatch-static`](06-oop-and-interfaces.md#class-dispatch-static)，属性限制见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)。

| 方法 | 声明与调用 |
| --- | --- |
| `func __construct__(&self) -> void` | 构造器。接收者后可带形参，允许重载。由下述构造表达式、[基类构造或同类型委托](#init-definite)选定。省略时按 [`init-default-synth`](#init-default-synth) 判定能否合成 |
| `func __init__(&self) -> void` | 可选的初始化钩子。每个类型至多声明一个，无其他形参、无模板头，不参与构造器重载决议。只由编译器按 [`init-complete`](#init-complete) 调用 |

编译器直接将两个阶段的 `&self` 绑定到可写的构造目标槽。第一阶段无需目标已有初值，对接收者的使用受 [`init-definite`](#init-definite) 限制。即使构造结果用于初始化 [`const` 绑定](03-memory-and-ownership.md#place-const-value)，该绑定的只读限制也从交付结果时生效。交付后经已有别名写入的限制见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)。

除同类型构造委托外，用户代码直接调用上述任一方法均报编译错误。此限制也适用于 `super`、类型限定和动态成员名。例如 `obj.__init__()`、`super.__construct__()`、`T.__init__(obj)` 和 `self.$#("__init__")()` 均非法。

`__construct__` 可带 `TemplateHeader`。构造器自身的模板实参仅由调用实参自动推导，不占用类型自身 `[...]` 泛型实参槽位。若存在无法由调用实参推导且无默认模板实参的模板参数，在声明期报编译错误。`comptime func __construct__` 允许接收 `type`、`Code[Kind]` 等纯编译期类型参数。两个阶段的调用均须满足 [`ct-eval-forms`](08-comptime-and-metaprog.md#ct-eval-forms)。

- **`struct` 与 `class`**
  - 按值构造 `T(args...)`、堆分配构造 `new T(args...)` 和原地构造 `new[ptr] T(args...)` 共用以下决议规则，支持位置实参、命名实参和默认实参。泛型实参推导见 [`gen-deduction`](07-generics.md#gen-deduction)，`NewExpr` 的求值顺序、分配、指针约束和返回值见 [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete)。
  - **同型直接初始化优先**。确定具体目标 `T` 后，若展开后的调用实参仅有一个位置实参，且它在[独立定型](#call-overload-context)后按[引用透明访问](02-types-and-conversions.md#type-builtin-compound)与 `T` 同型，直接初始化最终目标槽。左值按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 拷贝，拥有右值按 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move) 搬入或就地构造。此时不进行构造器重载决议，即使存在可匹配的泛型、默认实参或可变参数构造器。所需操作不合法时报编译错误。构造钩子见 [`init-complete`](#init-complete)。
  - 在检查类型的主定义或具体实例时，若用户声明的普通 `__construct__` 除 `self` 外仅有一个形参且类型为 `Self`、`&Self` 或 `&const Self`（含透明别名），报编译错误。同型复制使用 [`__copy__`](03-memory-and-ownership.md#mem-copy-protocol)。带额外策略的构造可显式传入其他实参。
  - **其他实参**。按 [`call-overload-viable`](#call-overload-viable) 筛选目标类型自身在调用点可见的 `__construct__`，跨层查找见 [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch)。对于唯一的派生类位置实参，若没有可行的用户构造器，也没有只有一个字段形参且实参精确匹配（[`call-overload-ranking`](#call-overload-ranking) 的 1a 或 1b）的[合成构造器](#init-default-synth)，按 [`conv-implicit-polymorphic`](02-types-and-conversions.md#conv-implicit-polymorphic) 直接按值上转。重载歧义或选定后的校验失败均报编译错误，不回退。
  - 设 `a` 是可拷贝结构体 `T` 的左值。`var b = T(a);`、`var b: T = a;` 和 `var b = a;` 均使用同一个拷贝构造方法。若 `Box[U]` 仅含字段 `value: U`，合成构造器可见，`v` 为 `Box[i32]`，则 `Box[i32](v)` 拷贝 `v`，`Box(v)` 可由合成构造器先推导出外层 `Box[Box[i32]]`。
  - 设 `CallbackOwner` 含一个 Ink ABI 的 `func() -> void` 字段，未提供 [`__copy__`](03-memory-and-ownership.md#mem-copy-protocol)，可移动但不可拷贝。若局部变量 `t` 持有一个 `CallbackOwner`，`p` 指向未初始化的 `CallbackOwner` 槽，单独使用 `CallbackOwner(move(t))`、`new CallbackOwner(move(t))` 或 `new[p] CallbackOwner(move(t))` 均可移出 `t`。直接写 `CallbackOwner(t)` 则因需要拷贝而报编译错误。
- **[枚举](02-types-and-conversions.md#type-enum-discriminant)**。变体构造在 `E.A` 处完成。后接的 `(...)` 按 [`op-call`](05-expressions-and-flow.md#op-call) 调用该枚举值。例如，`E.A()` 与 `(E.A)()` 均按 `E.A.__call__()` 决议，若没有可行的 `__call__`，则报编译错误。
- **联合体**。只允许指定一个具名字段 `U(f = expr)`、使用唯一默认字段 `U()` 或传入一个同类型位置实参 `U(existingU)`。至多一个字段可提供行内默认值。字段限制、字段构造、整值拷贝与活跃字段的寿命见 [`mem-union-pod`](03-memory-and-ownership.md#mem-union-pod)。

枚举与联合体的自定义初始化逻辑通过 `static func` 工厂方法提供。析构、拷贝和赋值协议的声明位置见 [`drop-raii-aggregate`](#drop-raii-aggregate) 和 [`mem-copy-protocol`](03-memory-and-ownership.md#mem-copy-protocol)。

### init-default-synth

**默认构造器合成规则** `[DONE]`

仅当类型没有显式声明 `__construct__` 时，才按下列规则合成构造器。单独声明 `__init__` 不影响合成。内置表示类型、带声明身份的编译期记录和运行期反射句柄的构造限制分别见 [`type-builtin-representation`](02-types-and-conversions.md#type-builtin-representation)、[`meta-reflect-decl-identity`](10-reflection.md#meta-reflect-decl-identity) 和 [`reflect-runtime`](10-reflection.md#reflect-runtime)。

- **`struct`** 自动合成逐字段构造器。
  - **形参构成与可见性**。按声明顺序将全部 `var` 实例字段和无行内默认值的 `const` 实例字段纳入形参。保留 `var` 字段的默认表达式作为对应形参的默认值。引用字段保留 `&T` 或 `&const T` 类型。合成构造器的可见性不高于类型自身及参与形参的最窄字段可见性。
  - **直接初始化字段**。按 [`call-overload-viable`](#call-overload-viable) 绑定形参与默认值。按 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order) 逐项求值实参，每项直接在对应的最终字段槽完成[首次初始化](03-memory-and-ownership.md#mem-raii-assign)或引用绑定。合成构造器不创建或析构独立的形参对象。全部实参处理完毕后，按声明顺序初始化带行内默认值的 `const` 字段。
  - **默认字段顺序告警**。选中合成逐字段构造器后，若带行内默认值的 `const` 字段在声明顺序上早于本次采用默认值的 `var` 字段，在构造点发出 `mixed_field_defaults`，指出这两个字段及实际求值顺序。显式提供值的 `var` 字段不参与此判定。
  - 例如，设 `M` 不可移动但有可访问的 [`__copy__`](03-memory-and-ownership.md#mem-struct-copy)，`struct Box { var m: M; }` 的合成构造器可见。对 `M` 类型的左值 `v`，`Box(v)` 调用一次 `__copy__`，直接以字段 `m` 的槽作为返回值槽。若 `makeM()` 按值返回 `M`，`Box(makeM())` 在该字段槽[就地构造](03-memory-and-ownership.md#mem-raii-move)，不需要拷贝或移动。
- **`class`** 按是否有基类判定。
  - **无基类**。若所有本级实例字段均有行内默认值，自动合成无参 `func __construct__(&self) -> void`，可见性与类自身相同。
  - **有基类**。若所有本级实例字段均有行内默认值，且直接基类存在可访问的非 `comptime` 无参构造器（含全部形参带默认值的构造器），自动合成无参 `func __construct__(&self) -> void`，可见性取类自身与直接基类该构造器可见性中的较窄者。
  - 上述条件不满足时必须显式定义 `__construct__`。

```ink
struct S {
    var x: i32 = tick();
}

struct Mixed {
    const a: i32 = tickA();  // 带默认值 const：不纳入合成构造器形参
    var b: i32 = tickB();    // 带默认值 var：纳入形参，默认值仅作为形参默认值求值
}

func synthDefaultDemo() -> void {
    const s1 = S();          // 调用一次 tick() 初始化 x
    const s2 = S(x = 9);     // 用 9 初始化 x，跳过 tick()
    const m1 = Mixed();      // mixed_field_defaults：先调用 tickB()，再调用 tickA()
    const m2 = Mixed(b = 9); // 先用 9 初始化 b，再调用 tickA()，无此告警
    _ = (s1, s2, m1, m2);
}
```

### init-definite

**第一阶段的字段构造与确定性初始化** `[DONE]`

`__construct__` 只负责基类构造和本级实例字段的初始化。可用局部绑定、控制流和函数调用计算初值。下列约束在语义检查时判定，违反时报编译错误。

**委托与基类构造**

同类型委托 `self.__construct__(...)` 与显式基类构造 `super(...)` 互斥。调用必须是构造器体顶层无条件执行的首条可执行语句，不能放在 `if`、`switch`、循环或其他子块中。求值这两种调用的实参时均不得访问 `self` 或 `super`。

判定首条可执行语句时，可跳过 `using`、`comptime const`、`comptime var`、`LocalTypeDecl`、`LocalFuncDecl` 和 `comptime { ... }`。前置的 `comptime if` 只能展开为非运行期声明，或直接生成上述首条调用。运行期 `var`、`const`、`defer` 及其他执行语句均不可跳过。

先判定是否委托，再决定是否插入 `super()` 和执行字段行内默认值。

- **委托构造器**只在本类型的 `__construct__` 中[决议重载](#call-overload-viable)。无可行候选、重载歧义或形成委托环均报编译错误。委托链中只有末端的指定构造器负责基类和字段初始化。委托返回时本级字段均已有初值。
- **指定构造器**按以下顺序执行。
  1. 派生 `class` 通过 `super(...)` 调用直接基类中可访问的 `__construct__`。省略时在体首插入 `super()`，无法调用时报编译错误。隐式调用时，普通构造器要求基类提供非 `comptime` 的无参或全默认构造器。`comptime func __construct__` 可调用基类的 `comptime` 构造器或支持编译期求值的普通构造器。
  2. 按声明顺序初始化带行内默认值的本级实例字段。行内默认值禁止经 `self` 引用同级字段。合成 `struct` 构造器中已纳入形参的字段按 [`init-default-synth`](#init-default-synth) 处理。
  3. 执行构造器体中余下的语句，完成其余字段的初始化。

**字段与接收者**

- 在每条正常返回路径上，必须能静态证明本级每个直接实例字段都恰好初始化一次。行内默认值也算一次。对当前对象的写入只允许用 `self.f = expr;` 初始化确定尚未写入的本级字段。即使 `f` 是 `var`，只要有一条到达路径可能已写入，就不能在这里再写。禁止用 `self.origin.x = 0;` 分片初始化 `origin` 或用 `(self.a, self.b) = pair;` 解构完成首次初始化。
- 引用字段首次写入绑定目标。非引用字段的初值按[首次初始化](03-memory-and-ownership.md#mem-raii-assign)处理，`IsNonMovable` 字段保证[就地构造](03-memory-and-ownership.md#mem-raii-move)。
- 禁止读取、借用或取址未初始化的字段。计算初值时可使用本级已初始化的字段和 `super(...)` 返回后可见的基类字段，包括读取、调用字段自身的方法和按 [`layout-packed`](09-layout-and-ffi.md#layout-packed) 取字段地址。
- 整个第一阶段都禁止取 `&self`、传出或捕获 `self`、将 `self` 转为接口或以其他方式把它当作完整对象使用。除上述构造委托外，禁止调用自身的实例方法，包括 `super.method(...)`、类型限定调用和 [`self.__call__(...)`](05-expressions-and-flow.md#op-call)。在此阶段注册的 `defer` 也不得访问 `self`。即使本级没有字段、最后一个字段已写入或委托已返回，这些限制也持续到[完整对象就绪](#init-complete)。

```ink
struct Counter {
    var n: i32;

    func __construct__(&self) -> void {
        self.__construct__(1);
        // self.__construct__(2); // 编译错误，委托必须是首条可执行语句
        // self.n = 2;            // 编译错误，委托已经初始化 n
        // self(1);               // 编译错误，第一阶段禁止调用自身实例方法
    }

    func __construct__(&self, x: i32) -> void { self.n = x; }

    func __init__(&self) -> void {
        self(self.n);             // 等价于 (self)(self.n) 和 self.__call__(self.n)
    }

    func __call__(&self, x: i32) -> void { self.n = x + 1; }
}

func callDemo() -> void {
    var c = Counter();            // 委托构造写入 1，钩子执行一次，n 为 2
    c(2);                         // 调用 c.__call__(2)，n 为 3
    // c.__init__();             // 编译错误，不能手动调用初始化钩子
}
```

### init-complete

**完整对象就绪与第二阶段初始化** `[DONE]`

**就绪边界**

一个 `class` 对象及其全部基类子对象共用一次就绪判定。`struct` 按自身判定。按值存储的字段（含[联合体字段](03-memory-and-ownership.md#mem-union-pod)）、元组分量和数组元素各自独立判定，即使它们与宿主共用一块存储。

1. [普通构造](#init-syntax-scope)在最外层 `__construct__` 正常返回时完成第一阶段。`super(...)` 和同类型委托返回都不单独触发第二阶段。[合成拷贝](03-memory-and-ownership.md#mem-struct-copy)在整个目标的基类和字段全部拷贝完成时就绪。无本级字段时也适用。
2. 在此边界，完整对象开始可用。`class` 对象从此以目标的实际类型参与动态分派，与存储位置无关。在此之前，经预先持有的地址（如 `new[p]` 的 `p`）把目标当作已构造对象访问，在运行期属 [UB](03-memory-and-ownership.md#escape-ub-contract)，在编译期求值中报编译错误。[第一阶段](#init-definite)允许的字段操作不受影响。
3. 普通构造按根类到最派生类的顺序，在同一对象上依次执行每层自己声明的 `__init__`，每层恰好一次，未声明的层跳过。`struct` 只执行自身的钩子。各层按声明身份调用，无需向构造表达式所在模块公开钩子。全部钩子正常返回后，调用方才取得构造结果。

`__init__` 中可使用完整的 `self`，包括调用实例方法、建立接口视图和传出 `&self`。跨线程发布见 [`basic-memory-model`](01-basic-concepts.md#basic-memory-model)。从首个钩子开始，虚调用、[接口分派](06-oop-and-interfaces.md#iface-polymorphism)、类型测试、动态转型和反射均观察完整对象的动态类型。此时派生类的字段都有初值，但它的钩子可能尚未运行。

钩子对字段的写入按[普通赋值](03-memory-and-ownership.md#mem-raii-assign)处理。非引用 `const` 字段不可修改，引用字段按[已有绑定](03-memory-and-ownership.md#place-const-ref-view)访问。

```ink
class Base {
    public var seen: i32 = 0;

    func __init__(&self) -> void {
        self.seen = self.id();
    }

    #[virtual]
    public func id(&const self) -> i32 { return 1; }
}

class Derived : Base {
    public var tail: i32;

    public func __construct__(&self, value: i32) -> void {
        super();
        // const p = &self;  // 编译错误，基类返回后仍不能取自身地址
        self.tail = value;
        // _ = self.id();    // 编译错误，写完最后一个字段仍不能调用自身方法
    }

    func __init__(&self) -> void { self.tail += 1; }

    #[override]
    public func id(&const self) -> i32 { return self.tail; }
}

func observeInit() -> i32 {
    var d = Derived(42);   // Base.__init__ 调用 Derived.id() 得 42，Derived.__init__ 再把 tail 改为 43
    return d.seen;         // 42
}
```

**与拷贝、移动及赋值的关系**

- [直接初始化](#init-syntax-scope)按所选操作执行。合成拷贝、[按值上转](02-types-and-conversions.md#conv-implicit-polymorphic)、[移动](03-memory-and-ownership.md#mem-raii-move)、[交换](../std/memory.md#槽位交换)和[赋值](03-memory-and-ownership.md#mem-raii-assign)本身都不调用 `__construct__` 或 `__init__`。这些操作中的显式构造表达式仍按自身决议执行。转发同一结果槽不会重复执行钩子。
- 自定义 [`__copy__`](03-memory-and-ownership.md#mem-struct-copy) 作为普通按值返回方法执行：方法体内若显式执行普通构造（无论是直接 `return Base();` 还是先构造局部值再返回），均在该次普通构造完成时按 `Self` 静态类型当场完成两个阶段并执行其自身的 `__init__`，不跨函数返回链将钩子推迟到外层派生目标就绪。派生类的合成拷贝在基类子对象与全部本级字段拷贝完成后，将对象首槽的 `vptr` 置为最派生类虚表，不再额外调用任何层级的 `__init__`。
  - 上述用户拷贝的基类结果在自己的普通构造完成后按该基类访问。若作为外层合成拷贝的基类子对象交接，从该次拷贝返回到最派生目标就绪，暂停经已发布别名把它当作完成对象访问。提前经别名读取或分派按本节的未就绪访问处理。在最终槽中原地交接时延续同一子对象身份，外层就绪后仍有效的直接借用可继续使用。若实际移出了独立结果，旧借用仍指向原槽，不随值转移，见 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)。普通独立的基类拷贝无此暂停期。

在上例的 `Base` 中添加 `func __copy__(&const self) -> Self`，再执行 `var x = Derived(42); var y = x;`。无论 `Base.__copy__` 写作 `{ return Base(); }` 还是 `{ var b = Base(); return b; }`，`Base.__init__` 均在 `Base.__copy__` 内以 `Base` 动态类型立即执行（调用 `Base.id()` 得 `1`），随后合成拷贝从 `x` 拷贝 `tail` 并将 `y` 的 `vptr` 置为 `Derived`，不再调用 `Derived.__init__`，最终 `y.seen == 1`、`y.tail == 43`。

### drop-order

**临时对象、局部绑定、`defer` 与函数退出的清理顺序** `[DONE]`

迭代绑定转换引入的宿主按 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in) 登记。

[等待和恢复](11-coroutines-and-async.md#async-await)、[生成器交付](11-coroutines-and-async.md#async-yield)与[未启动销毁、取消退出](11-coroutines-and-async.md#async-cleanup)按各自的边界使用本节的清理步骤。

**临时对象的析构顺序**

编译期和运行期均按[对象寿命](03-memory-and-ownership.md#escape-lifetime)确定清理边界。寿命延长的临时对象只在延长后的边界参与清理。专门规定的清理时点、位置和顺序优先。

同一清理边界内，需要独立析构的临时对象按实际完成初始化的逆序析构。匿名剩余项 `...` 和普通 [`for-in`](05-expressions-and-flow.md#iter-for-in) 头部的 `_` 持有的值也与各自清理边界的临时对象一起排序。

- 直接在目标槽构造的值只随目标清理，不额外安排临时对象的析构。
- 临时右值整体转交后不再析构源临时对象。[临时宿主的部分移出](03-memory-and-ownership.md#mem-raii-move)不改变宿主的清理位置。手动移出后的清理责任见 [`drop-rebuild`](#drop-rebuild)。
- 仍归宿主所有的子对象随宿主按[析构链](#drop-raii-aggregate)清理，不单独参与排序。

下例在运行期执行。`observe` 的[实参从左到右求值](01-basic-concepts.md#basic-exec-order)，两个[只读引用形参](#call-param-const-ref)借用调用方的临时对象。`observe` 返回后，调用语句在分号处先析构 `id` 为 `2` 的对象，再析构 `id` 为 `1` 的对象。

```ink
var trace: i32 = 0;

struct Guard {
    var id: i32;
    func __deinit__(&self) -> void { trace = trace * 10 + self.id; }
}

func observe(a: &const Guard, b: &const Guard) -> void {}

func order() -> i32 {
    trace = 0;
    observe(Guard(id = 1), Guard(id = 2));
    return trace;  // 21
}
```

**块退出清理**

1. 每个词法作用域按展开后的源码顺序排列清理项。局部拥有绑定取声明位置，`defer` 取语句位置。`VarDecl` 中[持有值的 `_`](03-memory-and-ownership.md#place-category) 与具名绑定都在所属作用域退出时清理。同一声明按从左到右的顺序排列，包括嵌套解构中的值分量。延迟初始化、[移出](03-memory-and-ownership.md#mem-raii-move)、[重建和赋值](03-memory-and-ownership.md#mem-raii-assign)都不改变绑定的清理位置。每次进入循环体都有独立的清理项。
2. 执行到 `defer` 语句时只激活该项，不求值、不创建闭包、不拷贝变量。清理时读取原绑定的当前值。如需快照，写 `const snap = x; defer emit(snap);`。
3. 正常离开、`return`、`break` 或 `continue` 时，由内向外清理所退出的作用域。每层从后向前逐项处理。遇到 `defer`，仅在该项已激活时执行。跳过从未初始化或仍处于[绑定移出](03-memory-and-ownership.md#mem-raii-move)状态的局部绑定。其余绑定先检查[槽位恢复要求](#drop-rebuild)，再执行析构。短路或条件分支使状态因路径而异时，以实际经过的路径为准。

例如，沿用 [`File`](03-memory-and-ownership.md#mem-raii-move)，设 `mark()` 只记录执行时点。

```ink
func cleanupOrder(rebuild: bool) -> void {
    var a: File;
    defer mark();
    var b = File.open("b");
    a = File.open("a");
    if (rebuild) {
        var old = move(a);
        a = File.open("new");
    }                       // rebuild 为真时，在此析构 old
}                           // 两条路径均依次析构 b、执行 mark()、析构 a
```

下例沿用上面的 `Guard` 和 `trace`，在运行期观察[绑定移出后手动管理原槽](03-memory-and-ownership.md#mem-raii-assign)时的析构顺序。

```ink
func reuseSlot(restore: bool) -> i32 {
    trace = 0;
    {
        var x = Guard(id = 1);
        const p = &x;
        var y = move(x);
        _ = new[p] Guard(id = 2);
        _ = (*p).id;                     // 读到 2
        // _ = x.id;                     // 编译错误，x 仍处于已移出状态
        // x = Guard(id = 3);            // 此时覆盖存活的 Guard，运行期属 UB
        (*p).__deinit__();               // 手动析构 2
        if (restore) {
            x = Guard(id = 3);
        }
    }                                    // 先析构 y，仅在 restore 为真时再析构 x
    return trace;                        // false 得 21，true 得 213
}
```

**其他清理边界**

- `VarDecl` 中的匿名剩余项 `...` 持有的值在整个声明的分号处清理，含分支头和经典循环头中的声明。普通 `ForInHeader` 的清理边界见 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in)，编译期循环见 [`ct-for`](08-comptime-and-metaprog.md#ct-for)。
- 全局和静态 RAII 变量在进程正常退出时的逆序清理见 [`basic-global-init`](01-basic-concepts.md#basic-global-init)（异常终止清理见 [`basic-program-entry`](01-basic-concepts.md#basic-program-entry)）。

下例沿用上面的 `Guard` 和 `observe`。`observe` 返回 [`void`](02-types-and-conversions.md#type-void)。

```ink
func anonymousOrder() -> i32 {
    trace = 0;
    {
        var _ = Guard(id = 1), _ = observe(Guard(id = 2), Guard(id = 3)); // trace 为 32
        defer trace = trace * 10 + 4;
        const (_, _, ...) = (Guard(id = 5), Guard(id = 6), Guard(id = 7)); // 匿名剩余项清理后为 327
    } // 析构 6 和 5，执行 defer，最后析构 1
    return trace; // 3276541
}
```

**函数正常退出**

函数、方法和 `lambda` 正常退出时依次执行以下步骤。返回 [`void`](02-types-and-conversions.md#type-void) 时，裸 `return;` 和自然落出直接从第 3 步开始。`lambda` 的箭头体 `=> expr` 按 `return expr;` 的顺序清理。

1. 求值返回表达式。`return voidExpr;` 只求值，不写返回值槽。非 `void` 结果在清理前写入返回值槽。
2. 按上文规定清理寿命止于该 `return` 语句的临时对象。
3. 按块退出规则由内向外清理各层作用域，直至清理完函数体顶层块。
4. 按展开后的形参声明逆序逐项处理。按值形参和 [`OwnedRvalue` 转发形参](#call-param-forward)按块退出时的局部拥有绑定规则清理。引用形参不析构所借用的对象。`struct` 合成构造器的字段形参见 [`init-default-synth`](#init-default-synth)。
5. 按同一局部拥有绑定规则清理按值接收者，包括 [`self`](#call-param-class-self) 和[异步闭包的隐藏接收者](11-coroutines-and-async.md#async-closure-env)。随后将控制权交还调用方。

例如，设 `Guard` 的方法 `func finish(self, a: Guard, b: Guard) -> void` 执行了 `defer mark();`，且未移出任何形参或接收者。裸 `return;` 和自然落出都会先执行 `mark()`，再依次析构 `b`、`a`、`self`。若以 `return observe(Guard(id = 1), Guard(id = 2));` 退出，则在 `mark()` 前还会先后析构 `id` 为 `2` 和 `1` 的临时对象。

**返回值槽的初始化**

同类型纯右值构造和返回链保证在最终返回值槽中就地构造。异步函数体的[最终槽与结果交付](11-coroutines-and-async.md#async-cleanup)分别判定。例如，`func makeMutex() -> Mutex { return Mutex(); }` 无须移动或拷贝 `Mutex`。若结果需要[按值上转](02-types-and-conversions.md#conv-implicit-polymorphic)，在返回值槽中构造基类值，不将该槽用作派生类的存储。跨 C 系 ABI 的按值传递见 [`ffi-abi`](09-layout-and-ffi.md#ffi-abi)。

按值直接返回同类型[局部拥有绑定](03-memory-and-ownership.md#mem-raii-move)本身（`return x;`，可加括号）时，依次按下列规则判定。

1. 已落位的 [`IsNonMovable`](03-memory-and-ownership.md#mem-raii-move) 绑定一律报编译错误，即使可拷贝且被活跃 `defer` 引用。
2. 对 [`unmanaged`](03-memory-and-ownership.md#mem-unmanaged-def) 值，[拷贝构造](03-memory-and-ownership.md#mem-struct-copy)返回值，原对象保持存活。
3. 若仅因活跃 `defer` 直接引用该绑定而不能移出，在返回处报编译错误，并指出阻止移出的 `defer`。要让清理体继续使用原值，须显式取得副本，例如对可拷贝的 `struct` 或 `class` 写 [`return T(x);`](#init-syntax-scope)。要移交原值，可让 `defer` 改用独立快照。
4. 其余允许移出的绑定按[绑定移出](03-memory-and-ownership.md#mem-raii-move)处理，效果与 `return move(x);` 相同。

其他返回表达式不因 `return` 而隐式移出，包括返回引用、[运行期条件选出的左值](05-expressions-and-flow.md#branch-result-type)和按值转换到其他类型的情形。例如，设 `s` 是可写切片，按值返回同型元素时，`return s[i];` 需要拷贝，显式 `return move(s[i]);` 则按[手动移出](03-memory-and-ownership.md#mem-raii-move)检查。是否为最后一次使用不影响赋值或传参。消除搬移的优化必须保持可观察行为，包括对象寿命、地址比较结果、[借用有效性](03-memory-and-ownership.md#escape-lifetime)和析构顺序。

```ink
#[nonmovable]
struct M {
    var id: i32;
    func __copy__(&const self) -> Self { return M(self.id); }
}

func copyResult() -> M {
    var m = M(1);
    defer _ = m.id;
    // return m; // 编译错误，m 已落位且不可移动
    return m.__copy__(); // 新值直接构造在返回值槽中
}
```

按值返回 `comptime const` 或 [`comptime var` 的只读快照](08-comptime-and-metaprog.md#ct-var-scope)时遵循普通的按值读取规则。需要运行期表示时还须满足[物化条件](08-comptime-and-metaprog.md#ct-materialize)。

例如，`return f.readAll();` 在 `defer f.close();` 或 `f.__deinit__()` 关闭资源前完成读取。

**`defer` 的绑定与移动限制**

- 先按 [`meta-quote-splice`](08-comptime-and-metaprog.md#meta-quote-splice) 在原语法位置检查拼接。检查通过后，`defer SimpleStmt;` 与 `defer { SimpleStmt; }` 执行效果相同。
- `defer` 在注册点绑定其语句体直接引用的外层局部变量。此时变量必须已声明、已初始化且未移出。此处的直接引用不沿指针、引用等别名追溯。
- 从激活到所属块退出，`defer` 直接引用的局部拥有绑定在任何路径上都禁止通过 `move` 或 `forward` 执行[绑定移出](03-memory-and-ownership.md#mem-raii-move)，即使之后会重新赋值。`defer` 体内也禁止对外层局部绑定执行绑定移出。
- 别名不改变返回值取得方式。确定该方式后，按 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract) 检查待执行清理中的失效访问。

例如，`var x: i32 = 1; defer x = 2; return x;` 按 `unmanaged` 规则拷贝返回 `1`。改为 `return move(x);` 则因显式移出 `x` 报编译错误。对 `var s: string = "ink"; defer _ = s;`，`return s;` 即使能拷贝也报编译错误，可显式写 `return stringCopy(s);`。下例的 `defer` 只直接引用 `p`。

```ink
func viaAlias() -> i32 {
    var x: i32 = 1;
    const p = &x;
    defer *p = 2;
    return x;       // 先拷贝 1，defer 再写入仍存活的 x
    // return move(x); // 若改用此句，defer 将写入失效对象，编译错误
}

func observeAfterMove() -> string {
    var s: string = "ink";
    const p = &s;
    defer _ = *p;
    // return s;   // 编译错误，隐式移出后 defer 将读取失效的 s
    return stringCopy(s);
}

func stringCopy(s: &const string) -> string {
    return s;      // s 为借用，按值拷贝所指的字符串
}
```

下例假定 `emit` 依次输出传入的整数。

```ink
func deferTimingDemo() -> i32 {
    var x: i32 = 1;
    const snap: i32 = x;
    defer emit(x);      // 执行时读取 x 的当前值
    defer emit(snap);   // 读取快照
    x = 2;
    defer x = 3;
    return x;           // 先保存返回值 2，再执行 defer，依次输出 1、3，最后返回 2
}
```

#### drop-guard-checks

**锁与守卫的清理检查**

按 [`std.concurrency` 的互斥锁与守卫](../std/memory.md#互斥锁)的声明身份检查，透过类型别名，不匹配用户同名类型或方法。以下检查不改变[清理顺序](#drop-order)或运行期锁契约。

- **析构依赖**。在同一函数的普通退出和同步清理路径上，按实际清理顺序逐项检查。若能确定清理 `Mutex` 时，仍由排在其后的守卫持有这把锁，报编译错误，指出锁、取得守卫的位置及两者的清理顺序。清理次序包括各层作用域、已激活的 `defer` 和临时对象的清理边界。
- 跟踪能直接确定的锁和守卫槽，包括[固定投影和不可重绑的直接别名](03-memory-and-ownership.md#escape-ub-contract)及 `optional[MutexGuard]` 的有值载荷。`lock()` 正常返回和 `tryLock()` 成功时建立关联，无值路径不建立关联。沿同一路径按[移动和赋值](03-memory-and-ownership.md#mem-raii-assign)、[交换](../std/memory.md#槽位交换)、[取出或重置](../std/optional.md#可选值)和析构的实际效果转移或解除关联。只知道可能指向同一把锁、无法确定是否仍持有时，不据此报错。
- **临时守卫告警**。以下两种情形发出 `discarded_lock`，指出成功取得锁时的解锁边界。其一是通过独立表达式语句或 `_ = expr;` 直接丢弃 `lock()` 或 `tryLock()` 的结果。其二是在分支或循环条件中对 `tryLock()` 的临时结果调用 `hasValue()`，且该临时值在进入受控块前销毁。忽略括号。按值持有结果的[匿名声明](03-memory-and-ownership.md#place-category)不属于丢弃。跨挂起点的检查见 [`async-frame`](11-coroutines-and-async.md#async-frame)。

例如，在已导入 `Mutex` 和 `MutexGuard` 的函数中先声明 `var g: optional[MutexGuard];`，再执行 `var m = Mutex(); g = m.tryLock();`。若在块尾前执行 `g.reset();`，两条路径均可安全清理 `m`。省去重置时，成功路径会先清理 `m`，报编译错误。持有守卫的写法见[互斥锁示例](../std/memory.md#互斥锁)。

### drop-raii-aggregate

**`__deinit__` 确定性析构签名、虚析构与复合类型逆序销毁** `[DONE]`

- **`__deinit__` 声明与签名约束**：
  - 只有 `struct` 和 `class` 的主定义可声明 `__deinit__`，每个类型至多声明一个。
  - 必须为**非 `static`、非泛型、非 `comptime` 实例方法**，带函数体 `Block`，唯一形参为 `&self`，返回类型为 `void`（即 `func __deinit__(&self) -> void { ... }`）；
  - `#[virtual]`、`#[override]`、`#[final]` 和 `#[noreturn]` 的适用范围见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)。禁止经 `super.__deinit__()`、`super.$#("__deinit__")()`、`Type.__deinit__(...)` 或 `Type.$#("__deinit__")(...)` 调用析构器。基类析构由析构链自动调用。
  - **可见性**：`__deinit__` 忽略模块 `private` 封装边界，在类型可被销毁的所有可见作用域内均可隐式与显式触发；
  - **自动析构**。对象开始自动析构时，拥有绑定施加于该对象的 [`const` 深度只读限制](03-memory-and-ownership.md#place-const-value)停止生效。编译器将析构器的 `&self` 绑定到可写的对象槽。析构器可以修改 `var` 字段、调用 `&self` 方法。字段自身声明的 `const` 限制持续到该字段开始自动析构时。
    - 例如，声明 `const x = optional[i32](1);` 后，正常退出该作用域时，[`optional` 的析构器](../std/optional.md#可选值)可以调用 `self.reset()`。在作用域内直接写 `x.reset()` 或 `x.__deinit__()` 均报编译错误。
  - **显式析构调用 `place.__deinit__() -> void`**
    - `place` 须为满足 [`layout-packed`](09-layout-and-ffi.md#layout-packed) 对齐要求的 `MutablePlace`，指向已初始化的对象。类对象和[接口视图](06-oop-and-interfaces.md#iface-polymorphism)按当前动态类型执行析构链。其他聚合值执行完整析构链。
    - 析构完成后，当前对象的寿命结束，槽位回到未初始化状态，存储仍保留。[平凡可析构类型](#drop-trivial)也遵循这一规则，运行期无需执行资源清理代码。
    - 析构目标按 [`op-deref`](05-expressions-and-flow.md#op-deref) 确定。例如对指向存活对象的可写指针 `p: *File`，`p.__deinit__()` 结束指针值的寿命，`p->__deinit__()` 和 `(*p).__deinit__()` 结束所指对象的寿命。若 `w` 是拥有该对象的包装器，`w->__deinit__()` 后未重建目标就由 `w` 再次销毁它，属于重复析构。
    - 显式析构后的绑定状态与清理责任见 [`drop-rebuild`](#drop-rebuild)。重复析构等违约见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract) 和 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。
- **单对象确定性销毁顺序（含 `class` 虚析构）**：
  - **`class` 隐式虚析构**。未手写 `__deinit__` 而基类或字段需析构时自动合成。
  - 销毁单个 `struct` 或 `class` 固定按三步执行：
    1. 执行本级 `__deinit__` 函数体（若有；期间对象的动态类型仍为本级类型）；
    2. 派生类先将对象的动态类型回退到直接基类，再按声明逆序销毁本级非平凡字段。字段析构期间经旧接口视图发起的调用遵循 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)；
       - 每一级回退之前，本级类视图的访问资格结束。之后经该级的旧指针或引用访问成员、虚调用或查询动态类型，运行期属 [UB](03-memory-and-ownership.md#escape-ub-contract)，编译期求值报错。仍存活的基类视图保持到该层自己的截止点。已独立取得的字段借用按字段自身的寿命判定，不能通过失效的派生视图重新取字段。
    3. 若为派生 `class`，递归调用直接基类析构流程。
- **内置复合与拥有类型销毁规则**：
  - **`array[T, N]`** / **`tuple[T0, ..., Tk]`**：按元素/分量下标**逆序**销毁所有非平凡可析构项；
  - 联合体的活跃字段与清理责任见 [`mem-union-pod`](03-memory-and-ownership.md#mem-union-pod)。
  - `delete` 触发的销毁与释放见 [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete)。
  - `string` 的析构见 [`type-string`](02-types-and-conversions.md#type-string)。
  - **默认 Ink ABI `func(...) -> R`**：仍拥有捕获环境时，按下述闭包规则销毁捕获成员，堆存储的释放见 [`closure-fn-value`](#closure-fn-value)。
  - **匿名捕获闭包**：按捕获列表与参数包展开声明**逆序**销毁所有非平凡可析构的按值/移动捕获成员。

#### drop-rebuild

**显式析构或手动移出后的槽位恢复**

[显式析构](#drop-raii-aggregate)和[手动移出](03-memory-and-ownership.md#mem-raii-move)均保留绑定原有的移出状态和[自动清理](#drop-order)责任。对单独或随宿主自动清理的槽，须在清理前用指向该槽的 `p` 执行 [`new[p]`](03-memory-and-ownership.md#mem-new-delete) 原地恢复对象，平凡可析构类型也适用。普通赋值不能恢复这种未初始化槽。

绑定移出后在原槽手动构造对象的清理责任见 [`mem-raii-assign`](03-memory-and-ownership.md#mem-raii-assign)。联合体内活跃字段的销毁与重新构造见 [`mem-union-pod`](03-memory-and-ownership.md#mem-union-pod)。

在直接写出的[手动移出](03-memory-and-ownership.md#mem-raii-move)处发出 `manual_move`，指出原槽已空及适用的恢复责任。绑定移出、临时宿主的部分移出和[集合私有搬出入口](03-memory-and-ownership.md#mem-buffer-take)不触发此项。

**自动清理前的静态检查**。沿同一函数的普通退出和同步清理路径，在轮到该槽或其宿主自动清理时，若能确定手动移出的槽尚未恢复，报编译错误并指出移出点和清理点。检查直接可定位的自动清理槽、固定字段与分量、静态确定的数组下标及[不可重绑的直接别名](03-memory-and-ownership.md#escape-ub-contract)。先计入已执行的 `defer` 等清理动作的恢复效果。无法确定槽位或恢复情况时，不据此报错。恢复时重新定位与恢复后访问的区别见 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)。

恢复前访问对象或未按要求恢复的后果见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract) 和 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。

下例沿用 [`Guard` 与 `trace`](#drop-order)。只删去 `new[p]` 所在行，可确定清理 `x` 时槽位仍未恢复，报编译错误。若同时改为 `var y = move(x);`，退出时只析构 `y`，返回 `1`。

```ink
func takeFromSlot() -> i32 {
    trace = 0;
    {
        var x = Guard(id = 1);
        const p = &x;
        var y = move(*p);               // manual_move：x 仍负有清理责任
        _ = new[p] Guard(id = 2);
    }                                   // 先析构 y，再析构 x
    return trace;                       // 返回 12
}
```

#### drop-trivial

**平凡可析构的判定**

平凡可析构性由类型决定，与对象的当前值和存储来源无关。[内置类型](02-types-and-conversions.md#type-builtin-representation)按内置身份判定。下表也适用于[纯编译期类型](08-comptime-and-metaprog.md#ct-only-types)。

| 类型 | 平凡可析构的条件 |
| --- | --- |
| 标量、枚举（含编译期枚举）、`type`、`Code[Kind]`、原生指针、引用、切片、[单槽裸函数指针](09-layout-and-ffi.md#layout-pointer-abi)、[运行期反射句柄](02-types-and-conversions.md#type-builtin-runtime) | 总是成立，不检查借用目标 |
| 非内置 `struct` 和[编译期反射与装饰器内置结构体](01-basic-concepts.md#basic-prelude-reserved) | 未声明 `__deinit__`，且声明的所有非引用实例字段均平凡可析构。即使 `__deinit__` 的函数体为空也不满足此条件 |
| [带体联合体](03-memory-and-ownership.md#mem-union-pod) | 所有实例字段均平凡可析构 |
| `array[T, N]` | `T` 平凡可析构。`N = 0` 时也按 `T` 判定 |
| 元组 | 所有非引用分量均平凡可析构 |
| 匿名闭包 | 所有按值或移动捕获的成员均平凡可析构 |
| `class`（含 `#[final]`）、`string`、Ink ABI 双槽 `func` | 均不成立 |

自定义 `__copy__` 不影响此判定。例如 [`Stamp`](03-memory-and-ownership.md#mem-struct-copy) 平凡可析构，但不满足 [`unmanaged`](03-memory-and-ownership.md#mem-unmanaged-def)。若为它增加 `func __deinit__(&self) -> void {}`，用 [`new[p]`](03-memory-and-ownership.md#mem-new-delete) 覆盖仍存活的 `Stamp` 就违反覆盖条件。

例如，`struct Piece { const expr: Code[CodeKind.Expr]; }` 平凡可析构。

`comptime { const p = new type(i32); _ = new[p] type(u8); delete p; }` 可覆盖存活的 `type` 值。若将 `type` 换成 [`TypeInfo`](10-reflection.md#meta-reflect-comptime)，两次构造分别传入 `typeInfo(i32)` 和 `typeInfo(u8)`，则因 `name` 字段为 `string`，在编译期执行覆盖操作时报错。

### drop-defer-control

**`defer` 与嵌套函数的控制流边界** `[DONE]`

- 清理体中的 [`await`](11-coroutines-and-async.md#async-await)、[`for await`](11-coroutines-and-async.md#async-for-await) 和 [`yield`](11-coroutines-and-async.md#async-yield) 由各自的上下文规则检查。
- 禁止 `return`、`break`、`continue` 以及 `comptime break`、`comptime continue` 逃逸出 `defer` 块。嵌套的 `defer` 归属外层 `defer` 的 `Block`，在该块退出时按 [`drop-order`](#drop-order) 清理。
- 禁止 `break`、`continue`、`comptime break`、`comptime continue` 或 `return` 跨越 `LocalFuncDecl`、`LambdaExpr` 或 `ComptimeBlock`（`comptime { ... }`）边界跳出外层块。编译期循环控制见 [`ct-for`](08-comptime-and-metaprog.md#ct-for)，局部函数对外层绑定的访问见 [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin)。

---

## 4. 闭包（`lambda`）静态类型、RAII 函数值表示、捕获与类型推导

### closure-type-anon

**匿名闭包的类型、显式捕获与静态分派** `[DONE]`

- `CaptureList` 省略时为空。禁止隐式捕获外层运行期局部变量。闭包体内的非限定名称按 [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin) 查找。捕获项自左向右在外层作用域求值，绑定时机见 [`basic-scope-shadow`](01-basic-concepts.md#basic-scope-shadow)。禁止重复捕获名及与本闭包形参重名。支持 `[$#(name)]`、`[$#(name) = expr]`。
- 每处 `lambda` 生成唯一、不可拼写的单态类型。闭包的字段只来自捕获槽位，空参数包不占槽。无捕获闭包的布局见 [`layout-struct-default`](09-layout-and-ffi.md#layout-struct-default)。对[非平凡可析构](#drop-trivial)的闭包自动合成析构。仅当闭包非 [`IsNonMovable`](03-memory-and-ownership.md#mem-raii-move) 且所有按值或移动捕获的槽位均可隐式拷贝时，才允许隐式拷贝。拷贝顺序与引用捕获的处理见 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy)。
- 匿名闭包按[内置写入](03-memory-and-ownership.md#mem-raii-assign)整值替换环境。左值更新按上项取得独立副本，右值更新要求闭包可移动。对应的 [`isCopyAssignable` 与 `isMoveAssignable`](03-memory-and-ownership.md#mem-copy-protocol) 分别按这两项能力判定。先完整取得新环境，再按 [`drop-raii-aggregate`](#drop-raii-aggregate) 清理旧捕获并交付新环境，原捕获槽的借用在替换时失效。引用捕获随新环境保留其原有绑定，引用目标本身不因此销毁。仍禁止单独重绑引用捕获。
- 以裸模板参数 `F: type` 接收匿名闭包时保留匿名类型，静态分派。同步调用只读借用捕获槽，可重复调用。异步调用见 [`async-closure-env`](11-coroutines-and-async.md#async-closure-env)。实参绑定见 [`call-arg-syntax`](#call-arg-syntax)。无期望类型时的推导及转换为 `FuncType` 的规则见 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable)。
- 普通 `lambda` 和 `comptime lambda` 的纯编译期类型判定及构造条件见 [`ct-only-types`](08-comptime-and-metaprog.md#ct-only-types)，`#[abi(...)]` 的适用范围见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)。立即调用和作为泛型 `template[F: type] comptime func` 的回调调用均按 [`ct-eval-forms`](08-comptime-and-metaprog.md#ct-eval-forms) 检查。
- `comptime lambda` 的形参、返回类型和捕获槽可使用 `type`、`Code[Kind]`、`TypeInfo` 等纯编译期类型。在普通运行期函数体内，`comptime lambda` 禁止捕获外层运行期局部变量，仅可捕获可见的外层 `comptime const`、`comptime var` 或 `comptime func`、`comptime { ... }` 解释帧内的局部绑定。捕获方式见 [`closure-capture-value`](#closure-capture-value) 和 [`closure-capture-ref`](#closure-capture-ref)。

### closure-fn-value

**函数值与函数指针的所有权** `[DONE]`

转换资格见 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable)，布局与空指针表示见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)。

- **Ink ABI 的双槽函数值**（如 `func() -> void`）
  - 函数值独占其捕获状态，即使无捕获也禁止隐式拷贝。普通调用只读借用 `f`。可用 [`move(f)`](03-memory-and-ownership.md#mem-raii-move) 转移局部拥有值。
  - 调用时先定位并借用函数槽。等 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order) 所有显式及默认实参绑定完成，再从同一版槽内容成对读取调用入口和捕获环境。异步闭包的处理见 [`async-closure-env`](11-coroutines-and-async.md#async-closure-env)。同步调用期间借用的环境必须持续有效，失效访问见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)。单槽函数指针不适用此读取步骤。
  - 函数名与无捕获闭包不分配堆内存，`storage` 置零，`destroy_fn` 为 `nullptr`；由 `func_ptr` 转换时将源函数指针存入 `storage`，不分配堆内存，`destroy_fn` 为 `nullptr`。
  - 擦除有捕获闭包时，若闭包的尺寸与对齐均不超过 [`storage` 槽](09-layout-and-ffi.md#layout-pointer-abi)，直接在 `storage` 内原位保存闭包，不分配堆内存，[平凡可析构](#drop-trivial)时 `destroy_fn` 为 `nullptr`，否则 `destroy_fn` 原地析构捕获成员；超出 `storage` 槽尺寸或对齐时在堆上分配闭包，`storage` 存放堆指针，`destroy_fn` 析构捕获成员并释放堆分配。编译期求值中，仅走堆分配的闭包擦除计入[编译期堆用量](08-comptime-and-metaprog.md#ct-limits-io)。析构顺序见 [`drop-raii-aggregate`](#drop-raii-aggregate)。
  - 捕获的引用、切片或指针不延长目标寿命。目标失效后经其访问属 UB，见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)。
- **单槽函数指针**（如 `func_ptr() -> void` 和 `#[abi("C")] func() -> void`）。[拷贝](03-memory-and-ownership.md#mem-struct-copy)只复制函数入口。调用不消耗指针，销毁时无须清理环境。其 [`unmanaged` 资格](03-memory-and-ownership.md#mem-unmanaged-def)不延长目标代码的模块寿命。
  - 普通调用 `p(args)` 按 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order) 保存被调指针值并完成实参求值与绑定，然后在转入目标前检查保存的值。若为 `nullptr`，运行期触发确定性陷阱，[编译期实际执行](08-comptime-and-metaprog.md#ct-materialize)时报编译错误。常量折叠须保留运行期陷阱和此前的副作用。
  - `p?.(args)` 先按 [`op-optional-chain`](05-expressions-and-flow.md#op-optional-chain) 判空。`func_ptr` 转换为双槽 `func` 时的检查发生在[转换处](02-types-and-conversions.md#conv-implicit-callable)。

**实参改写被调槽的告警**。对上述两种调用，在显式实参、展开项或默认实参的求值与绑定期间，若直接改写、移出或可写借用已定位的被调槽，发出 `callee_mutation`，指出本次调用采用的入口读取时点。检查包括嵌套调用的可写引用实参、可写接收者和 `forward` 的 `MutRef`，以及可确定为同一槽的[直接别名和内联投影](03-memory-and-ownership.md#escape-ub-contract)。只读借用、复制指针值或仅持有同一函数入口不触发此项。已违反[借用与移出限制](03-memory-and-ownership.md#mem-raii-move)时仍报编译错误。

例如，`replace(f)` 通过可写引用将 `f` 改为另一入口并返回调用实参。`f(replace(f))` 对双槽函数值调用新入口，对单槽函数指针调用原入口，两者均告警。要明确调用新入口，写 `const arg = replace(f); f(arg);`。

例如，设 `const p: func_ptr(i32) -> void = nullptr;`，`tick()` 记录一次调用后返回 `i32`。下列各例独立。

| 代码 | 结果 |
| --- | --- |
| `p(tick())` | 运行期记录一次后触发陷阱 |
| `p?.(tick())` | 跳过 `tick()` 和调用 |
| `const f: func(i32) -> void = p;` | 运行期在初始化 `f` 时触发陷阱，无须调用 `f` |
| `comptime { const q: func_ptr(i32) -> void = nullptr; q(0); }` | 编译期执行 `q(0)` 时报错 |

### closure-capture-value

**按值与移动捕获** `[DONE]`

捕获的值在闭包体内的地点分类见 [`place-category`](03-memory-and-ownership.md#place-category)。捕获初始化器的名称查找见 [`basic-scope-shadow`](01-basic-concepts.md#basic-scope-shadow)。

- `[x]` 和 `[args...]` 执行[拷贝](03-memory-and-ownership.md#mem-struct-copy)。从已有绑定取得不可拷贝值时，使用 `[x = move(y)]` 或 `[xs = move(args)...]`。[转发](#call-param-forward)捕获 `[xs = forward(args)...]` 只移出 `OwnedRvalue` 项。
- [不可移动类型](03-memory-and-ownership.md#mem-raii-move)可用纯右值直接初始化，如 `[m = Mutex()]`。从左值捕获要求可用的 `__copy__`。这种闭包本身也不可移动，不能擦除为运行期函数值。
- `[self]` 按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 拷贝接收者，仅适用于 `struct`、`enum`、`union` 和 `#[final] class` 的实例方法。按值接收者还可写 `[s = move(self)]`。
- `[args...]` 以原名捕获外层值形参包、模板值参数包或已捕获的值包。`[xs = Expr...]` 按[参数包展开](07-generics.md#gen-packs-and-value-params)逐项求值，结果以 `xs` 绑定为只读值包。空包合法。捕获包支持长度查询、下标、再次展开和 [`comptime for`](08-comptime-and-metaprog.md#ct-for)。

### closure-capture-ref

**按引用捕获（无外层变量堆提升）** `[DONE]`

按引用捕获只保存对原目标的借用，不将外层变量提升到堆。接口引用保留原视图，其布局见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)，有效性见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)。

引用捕获的目标须为左值，并满足[局部初始化](03-memory-and-ownership.md#mem-raii-assign)和[对齐](09-layout-and-ffi.md#layout-packed)要求。参数包展开后逐项检查。包下标与单项捕获遵循相同的读写规则。

| 形式 | 可捕获的地点 | 闭包内的地点 |
| --- | --- | --- |
| `[&y]`、`[&x = expr]`、`[&args...]`、`[&xs = expr...]` | [可变借用](#call-param-ref)允许的 `MutablePlace` | `MutablePlace` |
| `[&const y]`、`[&const x = expr]`、`[&const args...]`、`[&const xs = expr...]` | `MutablePlace` 或 `ConstPlace` | `ConstPlace` |

- `[&self]` 要求可写或按值接收者。`[&const self]` 也可用于只读接收者。
- 运行期闭包不得引用捕获外层展开期 `comptime var` 或纯编译期对象和值包。可物化的运行期类型模板值包可按只读常量捕获。
- `comptime lambda` 引用捕获可见的外层 `comptime var` 时，按 [`ct-var-scope`](08-comptime-and-metaprog.md#ct-var-scope) 的访问权限选择上表的捕获形式，调用时读取原目标的当前值。
- 引用捕获不延长目标寿命。闭包可直接调用、传给泛型或按 [`closure-fn-value`](#closure-fn-value) 擦除。悬垂访问见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)。

```ink
func readCurrent() -> i32 {
    comptime var x: i32 = 1;
    comptime const g = comptime lambda[&const x]() -> i32 => x;
    comptime { x = 2; }
    return comptime(g()); // 返回 2。改用 [x] 返回 1，改用 [&x] 在捕获处报编译错误。
}
```

### closure-type-inference

**Lambda 省略参数类型、立即调用与多返回路径类型统一** `[DONE]`

每个 `lambda` 必须在当前表达式检查结束前确定全部形参和返回类型。省略标注不生成泛型调用运算符，也不跨语句推导。

- **省略参数类型、渐进标注与模板内形参包边界**：
  - 可仅标注部分形参，如 `lambda(x: i32, y) => x + y`。显式类型必须与期望形参类型完全相同。模板内的形参包必须显式标注类型（如 `args: &const Ts...`），展开后得到定长签名，见 [`gen-packs-and-value-params`](07-generics.md#gen-packs-and-value-params)。
  - 省略类型时仍须写明引用修饰符。例如期望 `&i32` 时可写 `lambda(&x) { x += 1; }` 或 `lambda(x: &i32) { x += 1; }`，不能只写 `lambda(x)`。
  - 省略 `: Type` 时可保留 `= Expr`。可变引用形参 `&x` 禁止声明默认值，见 [`call-param-ref`](#call-param-ref)。带默认形参的闭包擦除为 `FuncType` 时的签名匹配见 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable)。初始化捕获 `[x = expr]` 独立定型。
- **非立即调用时，省略形参类型有以下四种推导来源**。均不适用时报错。
  1. **期望函数类型**。从上下文的 `FuncType` 下推各形参类型，含只读引用形式。先检查形参个数和引用修饰符。初始化、实参、转换、分支及 `cb orelse (lambda...)` 均可提供期望类型。`func_ptr` 和显式 ABI 的来源限制见 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable)。
  2. **泛型调用**。先使用显式模板实参、`self` 和不依赖闭包形参推导的实参（含能独立定型的闭包）确定模板参数。待其余闭包的形参类型全部确定后，分别检查各闭包体，反推剩余模板参数，如返回类型 `U`。禁止在需要上下文的闭包之间串联推导。
  3. **重载调用**。若仍需上下文补全闭包形参类型，先按 [`call-overload-viable`](#call-overload-viable) 完成不依赖这些类型的筛选，并检查闭包形参数量、显式标注和引用修饰符。对每个待补全的形参，所有剩余候选须给出相同的具体类型，否则报编译错误。仍未确定的裸 `f: F` 无法提供该类型。仅当期望返回类型一致时才下推返回类型，否则由闭包体独立推导。
  4. **无上下文但自带默认值的形参**：按局部 `var x = expr;` 规则从 `expr` 定型（`lambda(&const x = 1)` 推导为 `&const i64`）。
- **立即调用 Lambda（IIFE，如 `(lambda(x) => x + 1)(5)`）**：
  - 剥离括号后 `callee` 为 `LambdaExpr` 时直接调用闭包，不装箱。
  - 省略 `: Type` 时，若实参和默认值只有其一，则由该表达式定型。两者都有时按 [`branch-unify`](05-expressions-and-flow.md#branch-unify) 统一类型。
  - 省略返回类型时，立即调用表达式的外层期望结果类型作为下述 `E`。
- **返回类型推导与多个返回路径的类型统一**。异步闭包先按 [`async-declaration`](11-coroutines-and-async.md#async-declaration) 区分对外签名和体内结果，再应用以下规则。省略返回类型且标注 `#[noreturn]` 时，[`flow-noreturn`](05-expressions-and-flow.md#flow-noreturn) 优先于以下推导规则。
  - **显式标注 `-> R`**：按普通 `func` 规则检查（擦除至期望 `FuncType` 时要求 `R == E` 严格一致）。
  - **省略 `-> Type` 且存在具体期望返回类型 `E`**。按 `E` 下推检查。`E == void` 时箭头体禁止静默丢弃非 `void` 表达式。
  - **省略 `-> Type` 且无具体期望返回类型**：
    - **引用衰减**：省略 `-> Type` 推导返回类型时，与局部变量无标注推导一致（[`place-const-ref-view`](03-memory-and-ownership.md#place-const-ref-view)），对左值或 `&T`/`&const T` 表达式一律衰减为按值返回 `T`。需要引用时显式标注对应签名，异步闭包按 [`async-declaration`](11-coroutines-and-async.md#async-declaration) 标注对外类型。
    - **单表达式箭头体 `=> expr`**：推导为衰减后的 `expr` 静态类型（`void` 推导为 `void`，未定型数字见 [`type-literal-default`](02-types-and-conversions.md#type-literal-default)）；
    - **代码块体 `Block`**：收集直接归属本 `lambda` 体（不含内部嵌套 `LocalFuncDecl` / 嵌套 `LambdaExpr`）展开后全部 `return` 语句：
      1. 按 [`flow-noreturn`](05-expressions-and-flow.md#flow-noreturn) 排除静态发散的返回表达式。没有其余 `return` 或其余全部返回 `void` 时推导为 `void`。
      2. 禁止 `void` 与非 `void` 混用。存在非 `void` 返回时，每条可达路径须返回或终止于静态不可落出的语句。
      3. 多个非 `void` 返回表达式按 [`branch-unify`](05-expressions-and-flow.md#branch-unify) 统一类型。

```ink
func takeOverload(f: func(i32) -> i32) -> void {}
func takeOverload(f: func(string) -> i32) -> void {}

func takeSameParam(f: func(i32) -> i32) -> void {}
func takeSameParam(f: func(i32) -> string) -> void {}

template[T: type, U: type]
func mapOne(x: T, f: func(T) -> U) -> U {
    return f(x);
}

func lambdaInferenceDemo(cb: func_ptr(i32) -> i32, cond: bool) -> void {
    // 1. 直接上下文下推（含 orelse 的期望类型与泛型两阶段推导）
    const f1: func(i32, i32) -> i32 = lambda(a: i32, b) => a + b;      // OK: 渐进省略 b，推导 b: i32
    const f2 = cb orelse (lambda(x) => x + 1);                          // OK: func_ptr(i32) -> i32 下推，x: i32
    const r1 = mapOne(cast[i32](10), lambda(x) => x + 1);               // OK: 一阶段推 T = i32，下推 x: i32，反推 U = i32
    const f3 = lambda(x = 1) => x + 1;                                  // OK: 无上下文由默认值 1 推导 x: i64

    // 2. 重载调用中仍需推导 x 的类型
    takeSameParam(lambda(x) => x + 1);                                  // OK: 两候选均给出 x: i32，体返回 i32 命中首重载
    // takeOverload(lambda(x) => x + 1);                                // Error: closure-type-inference（i32 vs string 冲突，不做试探）
    takeOverload(lambda(x: i32) => x + 1);                              // OK: 显式标注消除歧义

    // 3. 立即调用（IIFE）：实参正向定型 + 外层期望返回类型下推 + 零装箱
    const r2 = (lambda(x) => x + 1)(5);                                 // OK: 5 定型为 i64，r2: i64
    var acc: i32 = 0;
    (lambda[&acc](delta) { acc += delta; })(cast[i32](3));              // OK: 立即调用支持 [&acc]，delta: i32
    const r3: i32 = (lambda[cond]() {
        if (cond) { return 1; }
        return 2;
    })();                                                               // OK: 外层期望 i32 下推，1 与 2 均定型为 i32

    // 4. 多个返回路径的类型统一
    const g1 = lambda(c: bool, n: i32) {
        if (c) { return n; }
        return 0;                                                       // OK: 未定型 0 按 i32 定型，推导返回 i32
    };
    const g2 = lambda(c: bool, p: *i32) {
        if (c) { return p; }
        return nullptr;                                                 // OK: 按另一分支推导为 *i32
    };
    const g3 = lambda(c: bool) {
        if (c) { return 1; }
        while (true) {}                                                 // OK: 无限循环静态发散不计 void 落出，返回 i64
    };
    // const bad1 = lambda(x) => x + 1;                                 // Error: 无上下文与默认值，无法推导 x
    // const bad2 = lambda(c: bool) { if (c) { return 1; } };           // Error: 存在非 void return 且可达落出块尾
    // const bad3 = lambda(c: bool) { if (c) { return new DerivedA(); } return new DerivedB(); }; // Error: 不推导公共基类，须写 -> *Base
    _ = (move(f1), move(f2), r1, f3, r2, acc, r3, g1, g2, g3);
}
```
