# 04. 参数传递、重载决议、对象生命周期与闭包 `[DONE]`

实参、形参、函数类型和闭包的语法见[主文法](../Ink-grammar-Rules.bnf)。重载声明见 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims)，调用点决议见 [`call-overload-viable`](#call-overload-viable)。

---

## 1. 参数传递模式（按值 `T` / `&T` / `&const T` / 模板 `forward`）

### call-arg-syntax

**调用点禁止显式 `&` / `&const` 标注** `[DONE]`

`ArgumentList` 中不标注传递方式。编译器按形参类型和实参地点分类决定如何传递。例如 `func inc(x: &i32) -> void` 写作 `inc(v)`。`inc(&v)` 取 `v` 的地址，传入指针。仅改变普通形参的传递方式不能构成重载，见 [`basic-overload-excluded`](01-basic-concepts.md#basic-overload-excluded)。

### call-param-ref

**可写 `&T` 引用绑定：严格类型不变与多态可变借用边界** `[DONE]`

`&T`（涵盖函数 / 方法形参 `x: &T`、局部引用 `const r: &T = x;`、`struct` / `class` 引用字段初始化以及 `-> &T` 引用返回）在常规类型上严格保持**类型不变（Invariant）**，禁止临时物化或切片写回：

- **绑定目标**须为 [`MutablePlace`](03-memory-and-ownership.md#place-category)，并满足 [`layout-packed`](09-layout-and-ffi.md#layout-packed) 的引用绑定要求。
- **默认值限制**：`&T` 形参不得声明默认值（语义层约束）；虚方法覆写与接口方法兑现同样要求所有形参（含 `&T` / `&const T`）的类型逐项严格一致（见 [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch) 与 [`iface-class-ref-self`](06-oop-and-interfaces.md#iface-class-ref-self)）。
- **常规严格不变与多态可变借用**：
  - **常规情形**：要求精确类型匹配（`ArgTy == T`，或本身为 `&T` 透明绑定），禁止触发 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 白名单中的转换（包括 `T` → `&?T`、`*Derived` → `&*Base`、`array[T, N]` → `&slice[T]` / `&mut_slice[T]`、`mut_slice[T]` → `&slice[T]`、`*T` → `&*const T`、`lambda` → `&func(...)` 等），亦不得构造临时对象导致写回静默丢失；
  - **多态可变借用（`Derived` → `&Base` 与 `T` → `&Interface`）**：允许按 [`conv-implicit-polymorphic`](02-types-and-conversions.md#conv-implicit-polymorphic) 对 `MutablePlace` 执行零拷贝多态绑定（防对象切片与存在类型操作限制见 [`mem-raii-assign`](03-memory-and-ownership.md#mem-raii-assign) 与 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)）。
- **引用返回**：函数返回 `&T` 时产出 `MutablePlace`；引用不延长所指对象寿命，返回指向局部变量的引用并在返回后读写属 UB（见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）。

### call-param-const-ref

**只读 `&const T` 引用绑定：零拷贝直绑与临时物化** `[DONE]`

适用于函数 / 方法形参 `x: &const T`、局部只读引用 `const r: &const T = expr;`、`struct` / `class` 只读引用字段及 `-> &const T` 返回：

- **可接受地点**。接受 `MutablePlace`、`ConstPlace` 和 `Rvalue`。直接绑定的对齐要求见 [`layout-packed`](09-layout-and-ffi.md#layout-packed)，局部绑定、字段初始化和引用返回的寿命见 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)。
- **零拷贝直接绑定（优先）**：
  1. `ArgTy == T`（或 `&T` / `&const T`）且为左值（含 `*p` 解引用目标）或精确同类型纯右值 `Rvalue`（含 `IsNonMovable` 纯右值临时）时，直接绑定原对象地址或当前语句临时槽地址（零拷贝、零搬移）；
  2. 派生 `class` → `&const Base` 及接口实现类型 → `&const Interface` 的零拷贝直绑与纯右值临时物化析构按 [`conv-implicit-polymorphic`](02-types-and-conversions.md#conv-implicit-polymorphic) 与 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism) 执行。
- **合法临时物化**：其余满足 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 白名单（含 [`conv-implicit-composition`](02-types-and-conversions.md#conv-implicit-composition) 两段式组合转换）的情形按转换规则物化临时值后只读绑定，在形参位临时值寿命遵循 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)。

### call-param-forward

**模板转发形参 `forward` 与 `forward(expr)`** `[DONE]`

- **声明边界**：
  - `forward` 仅为 `ParamCore` 上的模板形参传递修饰符（`forward x: T`、`forward args: Ts...`），不是一等类型，不参与重载区分，文法层禁止默认值 `= Expr`，语义层禁止匿名 `_` 形参名（`forward _: T`）与顶层引用类型标注（`forward x: &T` / `&const T`，经 `using` 别名、默认模板实参或显式 `[...]` 代入引用类型均直接报硬错误）；
  - 函数或方法本身须带 `TemplateHeader`，仅外层类型带模板头不够。适用范围包括泛型局部函数、编译期函数、扩展方法及允许泛型的 `__init__`、`__call__`、`__cast_from__`。运算符协议的额外限制见 [`op-protocol-table`](05-expressions-and-flow.md#op-protocol-table)。
  - 禁止用于类虚方法、接口方法、属性、装饰器及指定 `#[abi(...)]`、`#[linkImport]`、`#[linkExport]` 或 `#[init]` 的声明。含转发形参的函数只能直接调用。
- **模板推导与三态物理传递特化（`MutRef` / `ConstRef` / `OwnedRvalue`）**：
  - 按 [`gen-deduction`](07-generics.md#gen-deduction) 剥离 `forward` 修饰，`T` 和包 `Ts` 中的每一项都推导为非引用类型。
  - 设代入后的非引用类型为 `P`。`P` 可以是裸接口 `I`，例如直接声明 `forward x: I` 或向 `forward x: T` 代入 `T = I`。此时只允许 `MutRef` 和 `ConstRef`，不能绑定接口引用时该候选不可行。禁止为 `I` 分配 `OwnedRvalue` 槽。
  - 每个转发实参（含包内各项）须满足 [`layout-packed`](09-layout-and-ffi.md#layout-packed) 的转发要求，再按地点确定传递模式。模式向量参与函数单态化及其局部类型身份，见 [`gen-packs-and-value-params`](07-generics.md#gen-packs-and-value-params)。
    1. **`MutRef`（物理 `&P`）**。实参为满足 [`call-param-ref`](#call-param-ref) 的 `MutablePlace`。体内 `x` 与 `forward(x)` 均为 `MutablePlace`。
    2. **`ConstRef`（物理 `&const P`）**。实参为满足 [`call-param-const-ref`](#call-param-const-ref) 零拷贝直绑的 `ConstPlace`，或下列两种 `Rvalue` 之一。若 `P` 为非 `#[final]` 的 `class`，接受其派生类右值。若 `P` 为接口，接受实现该接口的具体类型右值。两种右值都绑定调用点的语句临时。体内 `x` 与 `forward(x)` 均为 `ConstPlace`。
    3. **`OwnedRvalue`（物理按值拥有槽 `P`）**：其余 `Rvalue` 实参或经 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 物化的临时值；体内裸访问 `x` 为只读 `ConstPlace`，离开函数时对未移出槽位确定性析构（若 `P` 为 `IsNonMovable`，`OwnedRvalue` 下的 `forward(x)` 报不可移动错误，应转发构造实参至 `new T(forward(args)...)`）。
- **`forward(expr)` 原语表达式（`ForwardExpr`）**：
  - 仅接受当前直接封闭模板函数/方法的单 `forward` 形参名 `x`、包展开位中的 `forward` 形参包名 `args` 或下标 `args...[i]`（`LambdaExpr` 的 `CaptureList` 属于外层作用域，故 `[xs = forward(args)...]` 合法）；
  - `MutRef` 展开为 `x`（`MutablePlace`），`ConstRef` 展开为 `x`（`ConstPlace`），`OwnedRvalue` 展开为破坏性 `move(x)`（静态标记已移出，防二次转发）；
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

### call-param-class-self

**实例方法 `self` 接收者修饰符（所有复合类型与扩展统一规则）** `[DONE]`

实例方法和扩展方法按接收者声明绑定：

| 接收者 | 实参要求 | 方法体中的 `self` |
| --- | --- | --- |
| `&self` | [可变借用](#call-param-ref) | `MutablePlace` |
| `&const self` | [只读借用](#call-param-const-ref)，允许临时值 | `ConstPlace` |
| `self` | 按值拷贝或移动 | 拥有型 `MutablePlace`，离开方法时析构未移出值 |

非 `#[final] class` 的全部实例方法（含私有和扩展方法）及接口方法只接受引用接收者。特殊协议分别见 [`init-syntax-scope`](#init-syntax-scope)、[`drop-raii-aggregate`](#drop-raii-aggregate)、[`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy)。

---

## 2. 调用点重载决议

调用点先筛选可行候选，再比较转换等级，最后在平级候选间决胜。

### call-overload-viable

**候选收集与可行性筛选（Viable Candidates）** `[DONE]`

1. **收集候选与主定义优先分层**：
   - 收集当前可见的同名候选。方法调用先查主定义、基类和接口，覆写与被覆写方法合并为一个候选。`Type.method(...)` 同时考虑静态和实例方法，绑定规则见 [`class-super-dispatch`](06-oop-and-interfaces.md#class-super-dispatch)。
   - 对主候选执行第 2–4 步。只要有可行主候选，就只在其中决议，即使歧义也不回退。否则按 [`extend-methods`](06-oop-and-interfaces.md#extend-methods) 的可见性和类层级依次筛选扩展候选。
2. **形参绑定与默认值**：
   - 位置实参和命名实参的排列由主文法 `ArgumentList` 规定。同一形参只能绑定一次。匿名形参 `_` 可重复出现。匿名形参与形参包不可按名绑定，形参包接收剩余位置实参，包后形参只能用命名实参或默认值。带默认值的形参可出现在非末尾。
   - 默认值在定义作用域解析，调用点省略实参时才重新求值。禁止引用同签名其他形参和 `self`，闭包可引用已捕获变量。默认值不参与泛型推导。虚方法默认值见 [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch)，实参求值顺序见 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order)。
3. **泛型推导、`forward` 三态绑定与 `where` 校验**：按 [`gen-deduction`](07-generics.md#gen-deduction) 与 [`closure-type-inference`](#closure-type-inference) 推导缺失模板实参，先按各实参地点分类确定 `forward` 形参的三态物理传递模式（使返回类型中的依赖表达式如 `-> (typeof(f(forward(args)...)))` 在签名代入期即可完成求值与 SFINAE），再按 [`gen-two-phase`](07-generics.md#gen-two-phase) 从左到右短路求值 `where` 断言（推导失败、签名代入 SFINAE 失败或断言为 `false` 者淘汰）。
4. **单实参传递可行性**：
   - `&T`、`&const T`、`forward` 与按值 `T` 分别遵循 [`call-param-ref`](#call-param-ref)、[`call-param-const-ref`](#call-param-const-ref)、[`call-param-forward`](#call-param-forward) 与 [`conv-implicit`](02-types-and-conversions.md#conv-implicit)；
   - 带裸 `'...'` 的 `#[linkImport]` C ABI 变参原型，固定形参之后的可变实参仅允许位置实参并按 [`ffi-c-variadic`](09-layout-and-ffi.md#ffi-c-variadic) 校验；
   - **后置校验**。选定唯一最佳重载后，按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 和 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move) 检查按值传递的可拷贝性、可移动性及调用中的直接借用与移出冲突。失败时报编译错误，不回退到其他候选。
   - 若最终可行候选集为空，除 [`init-syntax-scope`](#init-syntax-scope) 允许的同类型直接初始化外，报无匹配重载错误。

### call-overload-ranking

**单实参匹配分级与多参数支配关系** `[DONE]`

按下表从优到劣为每个实参定级。`T` 表示剥离传递方式后的形参类型。除 Rank 2 和涉及定型的 Rank 4 外，均按已定型的实参比较。同类型绑定按形参声明的传递方式定级，[`forward`](#call-param-forward) 的物理传递模式不影响等级。

| 等级 | 匹配条件 |
| --- | --- |
| 1a | 同类型零转换。可变左值绑定 `&T` 或 `&self`，只读左值或右值绑定按值、只读引用或 `forward` |
| 1b | 同类型零转换。可变左值绑定按值、只读引用（含 `&const self`）或 `forward` |
| 1c | 指针或切片仅增加只读限定的[单步转换](02-types-and-conversions.md#conv-implicit-view-ptr)。包括 `*T → *const T`、`?*T → ?*const T`（两者均含接口指针）和 `mut_slice[T] → slice[T]` |
| 2 | 仅对未定型数字[定型](02-types-and-conversions.md#conv-implicit-literal)，含默认定型推导模板参数或形成 `OwnedRvalue`，不叠加可空包装 |
| 3a | 其余单步转换且不增加只读限定。包括保持可空层数的多态上转、数组转切片、[函数值转换](02-types-and-conversions.md#conv-implicit-callable)、`T → ?T` 及 `null → ?T` |
| 3b | 单步多态上转或数组转切片同时增加只读限定，保持可空层数。如 `*Derived → *const Base`、`?*Derived → ?*const Base`、可变数组左值转 `slice[T]` |
| 4 | [两段式组合](02-types-and-conversions.md#conv-implicit-composition)，先执行核心转换再包装一层可空。如 `1 → ?i32`、`*Derived → ?*Base`、`?*Derived → ??*Base` |
| 5 | 仅用于 `#[linkImport]` C 变参的裸 `...` 尾部 |

- 上述规则同样适用于按值或引用 `self`、接口上转和 `forward` 的临时物化。对多态借用和数组视图，可变左值绑定可写目标为 3a，绑定只读目标为 3b。只读左值或右值绑定只读目标为 3a。
- 同级不按继承距离、转换种类或默认数字类型细分。例如 `f(i32)` 与 `f(i64)` 收到 `f(1)` 时均为 Rank 2。
- **多参数逐位支配**：按**调用点实参位置**（含方法调用的隐式接收者 `self` 槽位；命名实参按调用点实参一一对应而非声明序；省略而回退默认值的形参不占实参位置，交由决胜规则 2 处理）比较各候选的等级向量。候选 `A` 严格支配 `B`，当且仅当对每个调用点实参位置 `A` 的等级均不劣于 `B`，且至少存在 1 个实参位置 `A` 严格优于 `B`。

下例假定 `Derived` 继承 `Base` 且可无参构造。

```ink
func f(x: i32) -> void {}
func f(x: ?i32) -> void {}

func show(s: &const string) -> void {}
template[T: type] func show(x: T) -> void {}

func num(x: i32) -> void {}
template[T: type] func num(x: T) -> void {}

func g(x: *Base) -> void {}
func g(x: ?*Base) -> void {}

func h(x: ?*Derived) -> void {}
func h(x: ?*Base) -> void {}

func k(x: *const i32) -> void {}
func k(x: ?*const i32) -> void {}

func usePtr(p: *i32) -> void {}
func usePtr(p: *const i32) -> void {}

func useSlice(s: mut_slice[i32]) -> void {}
func useSlice(s: slice[i32]) -> void {}

template[T: type] func pass(forward x: T) -> void {}
func pass(x: *const i32) -> void {}

func demo(optDerived: ?*Derived, buf: mut_slice[i32]) -> void {
    var v: i32 = 1;
    var p: *i32 = &v;
    const q: *i32 = &v;
    var s: string = "hi";
    var d = Derived();
    f(v);                      // OK: f(x: i32)（Rank 1b）优于 f(x: ?i32)（Rank 3a）
    f(1);                      // OK: f(x: i32)（Rank 2）优于 f(x: ?i32)（Rank 4）
    show(s);                   // OK: 非泛型 &const string（Rank 1b）与泛型 T（Rank 1b）平级，规则 1 选非泛型
    num(1);                    // OK: 非泛型 i32（Rank 2）与泛型 T（Rank 2）平级，规则 1 选非泛型
    g(&d);                     // OK: g(x: *Base)（Rank 3a）优于 g(x: ?*Base)（Rank 4）
    h(&d);                     // OK: h(x: ?*Derived)（Rank 3a）优于 h(x: ?*Base)（Rank 4）
    h(optDerived);             // OK: h(x: ?*Derived)（Rank 1b）优于 h(x: ?*Base)（Rank 3a）
    k(&v);                     // OK: k(x: *const i32)（Rank 1c）优于 k(x: ?*const i32)（Rank 4）
    usePtr(p);                 // OK: *i32（Rank 1b）优于 *const i32（Rank 1c）
    usePtr(q);                 // OK: *i32（Rank 1a）优于 *const i32（Rank 1c）
    useSlice(buf);             // OK: mut_slice[i32]（Rank 1b）优于 slice[i32]（Rank 1c）
    pass(p);                   // OK: 泛型 forward（Rank 1b）优于非泛型 *const i32（Rank 1c）
}
```

### call-overload-tiebreak

**决胜规则与歧义诊断** `[DONE]`

按 [`call-overload-ranking`](#call-overload-ranking) 剔除被严格支配的候选。

- 只剩一个候选时直接选中。
- 若不同候选在各位置互有胜负，例如 `(3a, 1a)` 与 `(1a, 3a)`，直接报重载歧义。
- 只有全部剩余候选的等级向量相同时，才依次应用以下规则：
  1. **非泛型优先于泛型**：仅检查该函数或方法声明**自身是否带有 `TemplateHeader`**（不含外层泛型 `struct` / `class` / `extend` 的类型模板头）——自身无 `TemplateHeader` 的普通候选严格优于自身带 `TemplateHeader` 的泛型候选；
  2. **更少默认实参优先**：使用更少默认实参补全的候选优于使用更多默认实参的候选；
  3. **非参数包优先于形参包**：不含形参包的模板候选优于含形参包（`args: Ts...`）的模板候选。

不比较 `where` 蕴含关系或形参模式的特化程度。仍有多个候选时报告歧义，不按声明顺序选择。扩展冲突诊断见 [`extend-methods`](06-oop-and-interfaces.md#extend-methods)。

显式泛型函数值实例化（如 `const fp = inspect[i32];`）及泛型扩展中的静态成员或类型查找也须淘汰 `where` 为假的候选。有期望函数类型时按 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable) 筛选签名。查找后仍有两个及以上候选则报歧义。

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

// 2. 更少默认实参与非形参包优先
template[T: type] func send(x: T) -> void {}
template[T: type] func send(x: T, flags: i32 = 0) -> void {}

template[T: type] func log(x: T) -> void {}
template[Ts: type...] where (packLen(Ts) > 0) func log(args: Ts...) -> void {}

// 3. 形参结构不等价的多个泛型模板重叠直接报歧义
template[T: type] func clone(x: T) -> T { return x; }
template[U: type] func clone(x: Wrapper[U]) -> Wrapper[U] { return x; }

func tiebreakDemo(d: MyDisplay, w: Wrapper[i32], n: i32) -> void {
    _ = format(d);        // OK: 单一泛型函数内由 comptime if 选 Display 分支
    send(d);              // OK: 规则 2 更少默认实参优先，选 1 参 send(x: T)
    log(n);               // OK: 规则 3 非形参包优先，选固定单参 log(x: T)
    // _ = clone(w);      // Error: 两个泛型模板平级重叠，直接报重载歧义
    _ = w;
}
```

---

## 3. 构造、RAII 确定性析构与 `defer` 生命周期协议

### init-syntax-scope

**构造语法、`__init__` 允许范围与签名约束** `[DONE]`

- **`struct` 与 `class`**：
  - 按值构造 `T(args...)`、堆分配构造 `new T(args...)` 和原地构造 `new[ptr] T(args...)` 共用以下决议规则，支持位置实参、命名实参和默认实参。泛型实参推导见 [`gen-deduction`](07-generics.md#gen-deduction)，分配、指针约束和返回值见 [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete)。
  - 按 [`call-overload-viable`](#call-overload-viable) 筛选构造器。可行候选中，用户构造器优先于同类型直接初始化。[合成构造器](#init-default-synth)只有一个字段形参且实参精确匹配时（[`call-overload-ranking`](#call-overload-ranking) 的 1a 或 1b）也优先。重载歧义或选定后的校验失败均报编译错误，不回退。
  - **同类型直接初始化**。若没有上述优先匹配，且展开后的实参列表仅含一个与目标 `T` 同型的位置实参，则直接初始化目标槽，不调用 `__init__`。左值按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 拷贝，右值按 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move) 搬入或就地构造。所需操作不合法时报编译错误。
  - 设 `File` 可移动、不可拷贝且没有匹配的同型构造器，局部变量 `f` 持有一个 `File`，`p` 指向未初始化的 `File` 槽。单独使用 `File(move(f))`、`new File(move(f))` 或 `new[p] File(move(f))` 均可移出 `f`。直接写 `File(f)` 则因需要拷贝而报编译错误。
  - **仅 `struct` 与 `class` 主定义允许声明 `func __init__`**（禁止在顶层、`extend`、`interface` 或局部块中声明，亦禁止经 `$#(Expr)` 动态符号名绕过校验，参见 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context)）。
- **`__init__` 签名与调用边界**：
  - 构造器须为带体实例方法，首参为 `&self`，返回类型为 `void`。`#[noreturn]` 的适用范围见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)。
  - **禁止外部直接调用**。构造器仅由 `TypeName(args...)`、`new TypeName(args...)`、`new[ptr] TypeName(args...)` 构造表达式、`super(...)` 及同类型 `__init__` 内的委托 `self(...)` 触发。禁止以普通方法或静态限定语法（如 `obj.__init__(...)`、`TypeName.__init__(...)`）或经 `obj.$#("__init__")(...)` 直接调用。
  - **泛型与编译期构造器**：`__init__` 允许带 `TemplateHeader`（泛型构造器的模板实参仅由调用实参自动推导，不占用类型自身 `[...]` 泛型实参槽位；若存在无法由调用实参推导且无默认模板实参的模板参数，在声明期直接报错）；标记 `comptime` 的 `comptime func __init__` 仅限编译期调用，允许接收 `type` / `Code[Kind]` 等编译期专属类型参数。
- **`enum`**：
  - 禁止声明 `func __init__`（`__deinit__` / `__copy__` 禁令见 [`drop-raii-aggregate`](#drop-raii-aggregate) 与 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy)）；
  - Ink 仅支持纯标量 `enum`（见 [`type-enum-discriminant`](02-types-and-conversions.md#type-enum-discriminant)），所有变体一律使用无括号语法 `EnumName.Variant` 构造（禁止附带括号 `EnumName.Variant()`），自定义初始化逻辑通过 `static func` 工厂方法提供。
- **`union`**：
  - 禁止声明 `func __init__` 及 `const` 实例字段（防止通过重叠字段改写破坏 `const` 不可变性；`__deinit__` / `__copy__` 禁令同上）；
  - 只允许指定一个具名字段 `U(f = expr)`、使用唯一默认字段 `U()` 或传入一个同类型位置实参 `U(existingU)`。至多一个字段可提供行内默认值。字段构造、整值拷贝及编译期活跃字段见 [`mem-union-pod`](03-memory-and-ownership.md#mem-union-pod)。自定义初始化逻辑通过 `static func` 工厂方法提供。

### init-default-synth

**默认构造器合成规则** `[DONE]`

当 `struct` 或 `class` 未显式定义任何 `__init__` 时：

- **`struct`**：自动合成**逐实例字段成员构造器**：
  - **形参构成与可见性**：将全部 `var` 实例字段（含带行内默认值者，保留其默认表达式作为对应形参默认值）与无行内默认值的 `const` 实例字段（含 `&T` / `&const T` 引用字段，形参类型即为对应 `&T` / `&const T`）按声明顺序纳入形参；**带行内默认值的 `const` 实例字段不纳入合成构造器形参**（与 [`init-definite`](#init-definite) 禁止覆写带默认值 `const` 字段保持一致）；合成构造器的可见性不高于类型自身及参与形参的最窄字段可见性；
  - **求值顺序**。带默认值的 `var` 字段只在调用点省略对应实参时求值一次，规则见 [`call-overload-viable`](#call-overload-viable)。进入合成构造器后，先按声明顺序初始化带默认值的 `const` 字段，再写入或绑定各形参对应的字段。`IsNonMovable` 字段的直接构造右值和默认构造表达式按 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move) 在目标槽位就地初始化。
- **`class`**：
  - **无基类 `class`**：若所有本级实例字段均有行内默认值，自动合成无参 `func __init__(&self) -> void`（可见性与类自身相同）；
  - **派生 `class`**：若所有本级实例字段均有行内默认值，且直接基类存在可访问的非 `comptime` 无参构造器（含全部形参带默认值的构造器），自动合成无参 `func __init__(&self) -> void`（可见性取类自身与直接基类该构造器可见性中的较窄者）；
  - 上述条件不满足时必须显式定义 `__init__`。
- 一旦用户显式定义了任意一个 `__init__`，编译器不再自动合成默认构造器。

```ink
struct S {
    var x: i32 = tick();
}

struct Mixed {
    const a: i32 = tickA();  // 带默认值 const：不纳入合成构造器形参
    var b: i32 = tickB();    // 带默认值 var：纳入形参，默认值仅作为形参默认值求值
}

func synthDefaultDemo() -> void {
    const s1 = S();          // tick() 执行 1 次（调用点形参默认值求值，体前不再重复执行）
    const s2 = S(x = 9);     // tick() 执行 0 次（直接使用实参 9 初始化 self.x）
    const m1 = Mixed();      // 先在调用点求值 tickB()，进入合成构造器后再求值 tickA()（各 1 次）
    const m2 = Mixed(b = 9); // 跳过 tickB()（0 次），进入合成构造器后仅求值 tickA()（1 次）
    _ = (s1, s2, m1, m2);
}
```

### init-definite

**初始化顺序与确定性初始化校验** `[DONE]`

构造委托 `self(...)` 和显式基类构造 `super(...)` 都必须是构造器体顶层无条件执行的首条可执行语句，禁止放在 `if`、`switch`、循环或其他子块中。两者不能共存，实参求值期间均不得访问 `self` 或 `super`。

判定首条可执行语句时，可跳过 `using`、`comptime const`、`comptime var`、`LocalTypeDecl`、`LocalFuncDecl` 和 `comptime { ... }`。前置的 `comptime if` 只能展开为非运行期声明，或直接生成上述首条调用。运行期 `var`、`const`、`defer` 及其他执行语句均不可跳过。

- **委托构造器**以 `self(...)` 调用本类型的另一构造器，禁止委托环。
  1. 本级实例字段的行内默认值只由被委托的构造器初始化一次。
  2. `self(...)` 返回时全部字段均已就绪。后续禁止对非引用 `const` 实例字段或 `&const T` 字段再赋值。对 `&T` 字段赋值写入其所指目标。
- **指定构造器**不委托给本类型的其他构造器。
  1. **基类构造（仅派生 `class`）**。`super(...)` 选中的直接基类 `__init__` 须在派生类中可访问。若省略调用，编译器在体首插入 `super()`，按以下条件检查，无法调用时报错。
     - 普通构造器要求基类提供非 `comptime` 的无参或全默认构造器。
     - `comptime func __init__` 可调用基类的 `comptime` 构造器或支持编译期求值的普通构造器。
  2. **本级实例字段行内默认值**：按声明顺序初始化（派生 `class` 在 `super(...)` 之后，禁止经 `self` 引用同级字段；`struct` 合成构造器跳过已纳入形参的带默认值 `var` 字段，详见 [`init-default-synth`](#init-default-synth)）；
  3. **确定性初始化与字段重赋值边界**：
     - 确定性初始化以**直接实例字段为原子单位**（禁止对未初始化复合字段执行 `self.origin.x = 0;` 分片初始化，亦禁止以元组解构赋值 `(self.a, self.b) = pair;` 首次初始化未初始化字段）；函数体每条正常返回路径结束前，所有无默认值的本级实例字段必须静态证明已确定性初始化；
     - **普通 `var` RAII 字段**：对必然未初始化字段执行 `self.f = expr;` 直接初始化；对必然已初始化字段（含带行内默认值者）重赋值按 [`mem-raii-assign`](03-memory-and-ownership.md#mem-raii-assign) 先析构旧值再写入；对控制流汇合后处于**可能已初始化**状态的 `var` RAII 字段重赋值时，按运行期条件析构旧值后再写入新值；
     - 非引用 `const` 和禁止整体覆写的 `var` 字段按 [`mem-raii-assign`](03-memory-and-ownership.md#mem-raii-assign) 每条路径最多初始化一次。行内默认值已算一次初始化。可能已初始化时也不得再赋值。`IsNonMovable` 字段首次初始化保证就地构造。
     - 引用字段首次赋值绑定目标。确定已绑定时，对 `&T` 赋值写入所指对象，对 `&const T` 赋值报错。可能已绑定时均禁止赋值。
- **就绪后的 `self(...)`** 按 [`op-protocol-table`](05-expressions-and-flow.md#op-protocol-table) 解析为当前类型的 `__call__` 调用。
- **未就绪期 `self` 约束**。完成基类与本级全部必需实例字段的确定性初始化前，禁止读取未初始化字段、取 `&self`、传出或捕获 `self`、调用 `self` 自身的实例方法（含 `super.method(...)`）。在此期间注册的 `defer` 也不得访问 `self` 或调用其方法。
  - 对本级已初始化的字段，以及 `super(...)` 返回后基类已初始化的可见字段，允许读取、调用字段的方法（如 `self.readyField.method()`）或取址（如 `&self.readyField`）。这些操作仍须满足 [`layout-packed`](09-layout-and-ffi.md#layout-packed)。
- **构造期的 `vptr`**。栈、内联和堆对象均以已完成确定性初始化的最高层级为当前动态类型。
  1. 根类虚表可在分配时或本级就绪时写入。
  2. 派生类在 `super(...)` 返回后保留直接基类虚表，包括计算本级字段默认值期间。当前路径上本级全部必需字段就绪时，立即切换到本级虚表。若无须在函数体中初始化的字段，切换点紧跟本级行内默认值初始化。
  3. 委托构造由被委托的指定构造器完成切换，`self(...)` 返回时本级已就绪。
- **外部别名**。本级就绪后可发布 `self`。虚调用、类型测试、动态转型和反射均观察当前 `vptr`，因此派生类就绪前只能访问已完成的基类层级。已发布接口视图如何随层级变化见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)。跨线程发布见 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order)。

```ink
var leakedBase: ?*const Base = null;

class Base {
    public var id: i32;

    public func __init__(&self) -> void {
        self.id = 1;
        leakedBase = &self; // Base 本级字段已就绪，允许取址发布（此时动态虚表为 Base）
    }

    public func tag(&const self) -> string { return "Base"; }
}

func probeLeaked() -> string {
    const snap = leakedBase;
    // 派生类 Derived 字段尚未就绪期间，对象虚表仍维持 Base：
    // snap?.tag() 分派至 Base.tag()，dynCast[*const Derived](snap) 为 null
    if (snap != null) {
        const asDerived = dynCast[*const Derived](snap);
        if (asDerived != null) {
            return checkCast[*const Derived](asDerived).name;
        }
        return checkCast[*const Base](snap).tag();
    }
    return "none";
}

class Derived : Base {
    public const name: string;

    public func __init__(&self) -> void {
        super();
        const s = probeLeaked(); // 未就绪期：vtable 仍为 Base，外部别名无法触及未初始化的 self.name
        self.name = move(s);     // 全部必需字段就绪：对象虚表在此处切换为 Derived
        _ = self.tag();          // 就绪期：动态分派至 Derived.tag()
    }

    #[override]
    public func tag(&const self) -> string { return self.name; }
}
```

### drop-order

**`defer` 与局部 RAII 析构的统一 LIFO 顺序及 `return` 求值先后** `[DONE]`

- 先按 [`meta-quote-splice`](08-comptime-and-metaprog.md#meta-quote-splice) 在原语法位置检查拼接。检查通过后，`defer SimpleStmt;` 与 `defer { SimpleStmt; }` 执行效果相同。到达注册点时只记录清理项，不求值、不创建闭包、不拷贝变量。离开时直接访问原栈帧中的当前值。如需快照，写 `const snap = x; defer emit(snap);`。
- 正常离开、`return`、`break` 或 `continue` 时，由内向外清理所退出的词法作用域。每层按登记逆序执行已激活的 `defer` 并析构已初始化且未移出的拥有绑定。每次进入循环体独立登记。局部绑定的生存期与清理顺序见 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)，析构过程见 [`drop-raii-aggregate`](#drop-raii-aggregate)。
- **局部声明忽略位、解构与全局退出边界**：
  - 匿名忽略位和匿名剩余项持有的值在整个 `VarDecl` 的分号处逆序析构，含循环头和分支头中的声明。无返回值的忽略项见 [`type-void`](02-types-and-conversions.md#type-void)。例如 `var _ = guard(), b = observe();` 先执行 `observe()` 再析构被丢弃的值。具名解构绑定在离开所属作用域时按声明逆序析构，如 `var (a, b) = pair();` 先析构 `b` 再析构 `a`。
  - 全局/静态 RAII 变量在进程退出时的清理顺序随 [`basic-program-entry`](01-basic-concepts.md#basic-program-entry) 确定。
- **与 `return expr;` 的求值与析构先后（含 RVO 与语句临时）**：
  - 执行 `return expr;` 时固定按以下顺序执行：
    1. 求值 `expr` 并写入返回值槽位。纯右值构造和返回链保证就地构造。按值直接返回同类型局部拥有绑定（含按值形参、`OwnedRvalue` 转发形参和按值 `self`）时，仅对 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move) 允许移出的绑定执行强制 RVO / 隐式移动。禁止直接按值返回已落位的 `IsNonMovable` 局部变量。若绑定被活跃 `defer` 引用，可拷贝时拷贝，否则报错。按值返回 `comptime const` 或 [`comptime var` 的只读快照](08-comptime-and-metaprog.md#ct-var-scope)时遵循普通的按值读取规则。
    2. 逆序析构 `return expr;` 语句内部产生的临时对象（严格早于下述块清理，避免临时对象持有悬垂引用）；
    3. 由内向外按 LIFO 依次执行当前块直至函数体顶层块中全部已激活的 `defer` 与剩余未移出局部绑定的 `__deinit__`；
    4. 按形参声明逆序析构所有未移出的按值形参和 `OwnedRvalue` 转发形参，最后析构未移出的按值接收者 `self`。
  - 因此 `return f.readAll();` 在 `defer f.close();` 或 `f.__deinit__()` 关闭资源前完成读取，而 `var x: i32 = 1; defer x = 2; return x;` 中后续 `defer` 修改局部变量 `x` 不会篡改已写入返回值槽的结果 `1`。
- **词法可见性、确定性初始化与 `move` 交互**：
  - `defer` 对外层局部变量的引用在注册点绑定。此时变量必须已声明、已初始化且未移出。
  - 激活后直到所属块退出，禁止在任何路径上通过 `move` 或 `forward` 移出它引用的局部绑定、按值形参、按值 `self` 及 `OwnedRvalue` 形参，即使之后会重新赋值。`defer` 体内也禁止移出外层局部绑定，见 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move)。

```ink
func deferTimingDemo() -> i32 {
    var x: i32 = 1;
    const snap: i32 = x;
    defer emit(x);      // 最后执行（LIFO），读取已被前序 defer 改写后的 x 当前栈槽：传递 3
    defer emit(snap);   // 第二条执行（LIFO），读取不可变快照：传递 1
    x = 2;
    defer x = 3;        // 最先执行（LIFO），将栈槽 x 改为 3，但不影响已写入返回值槽的 2
    return x;           // 先求值 x (= 2) 写入返回值槽，再按 LIFO 执行三条 defer（依次输出 1、3），最终返回 2
}
```

### drop-raii-aggregate

**`__deinit__` 确定性析构签名、虚析构与复合类型逆序销毁** `[DONE]`

- **`__deinit__` 声明与签名约束**：
  - 仅允许在 **`struct` 与 `class` 的主定义体**内声明（禁止在 `enum`、`union`、`extend`、`interface`、顶层或局部块中声明），每个类型至多声明 1 个 `__deinit__`；
  - 必须为**非 `static`、非泛型、非 `comptime` 实例方法**，带函数体 `Block`，唯一形参为 `&self`，返回类型为 `void`（即 `func __deinit__(&self) -> void { ... }`）；
  - `#[override]`、`#[final]` 和 `#[noreturn]` 的适用范围见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)。禁止经 `super.__deinit__()`、`super.$#("__deinit__")()`、`Type.__deinit__(...)` 或 `Type.$#("__deinit__")(...)` 调用析构器。基类析构由析构链自动调用。
  - **可见性**：`__deinit__` 忽略模块 `private` 封装边界，在类型可被销毁的所有可见作用域内均可隐式与显式触发；
  - **显式析构调用 `place.__deinit__() -> void`（严禁自动解引用）**：
    - `place` 须为满足 [`layout-packed`](09-layout-and-ffi.md#layout-packed) 对齐要求的 `MutablePlace`。类和接口通过 `drop_in_place` 执行析构链，接口表按 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism) 确定。其他聚合值执行完整析构链。对标量、裸指针、`enum`、`union` 等平凡类型为空操作。
    - 禁止 `opt?.__deinit__()` 及其动态名形式，否则会在销毁载荷后保留活跃标签。
    - **禁止自动解引用**：`.__deinit__()` **从不**对原生指针 `*T` 或实现 `__deref__` 的智能指针执行自动解引用——对 `p: *File` 写 `p.__deinit__()` 是平凡裸指针空操作，销毁指针所指对象必须显式写作 **`(*p).__deinit__()`**（防止泛型 `slot.__deinit__()` 在 `T = *File` 时误销毁外部对象）；
    - 显式调用仅执行析构而不释放内存，且不取消局部变量离开词法块时的自动析构（未用 Placement `new[&x]` 重建或重复析构在运行期属 UB；`comptime` 下统一按 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 追踪槽位初始化态）。
- **单对象确定性销毁顺序（含 `class` 虚析构）**：
  - **`class` 隐式虚析构**：每个 `class` 的虚表均包含 `drop_in_place` 与 `delete_thunk` 析构槽位（未手写 `__deinit__` 而基类或字段需析构时自动合成，布局见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)），`(*basePtr).__deinit__()` 经 `drop_in_place`、`delete basePtr` 经 `delete_thunk` 动态派发至最派生类析构入口；
  - 销毁单个 `struct` 或 `class` 固定按三步执行：
    1. 执行本级 `__deinit__` 函数体（若有；期间对象 `vptr` 仍维持本级虚表）；
    2. 派生类先将 `vptr` 回退到直接基类虚表，再按声明逆序销毁本级非平凡字段。字段析构期间经旧接口视图发起的调用遵循 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)；
    3. 若为派生 `class`，递归调用直接基类析构流程。
- **内置复合与拥有类型销毁规则**：
  - **`array[T, N]`** / **`tuple[T0, ..., Tk]`**：按元素/分量下标**逆序**销毁所有非平凡可析构项；
  - **`?T`**：运行期仅当非空时销毁内层 `T` 值；
  - **`delete` 触发的堆对象销毁**：按 [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete) 与 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism) 走动态析构并归还统一进程堆分配器；
  - **`string`**：运行期堆串确定性释放独占缓冲，静态只读串为空操作（[`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)）；
  - **默认 Ink ABI `func(...) -> R`**：当 `env_ptr != null` 时调用环境析构桩逆序销毁捕获成员并释放堆环境内存块；
  - **匿名捕获闭包**：按捕获列表与参数包展开声明**逆序**销毁所有非平凡可析构的按值/移动捕获成员。

### drop-defer-control

**`defer` 控制流逃逸与局部函数非捕获边界** `[DONE]`

- 禁止 `return`、`break`、`continue` 以及 `comptime break`、`comptime continue` 逃逸出 `defer` 块；嵌套在 `defer { ... }` 内的内层 `defer` 归属该外层 `defer` 的 `Block`，在该 `defer` 块退出时 LIFO 执行。
- 禁止 `break`、`continue`、`comptime break`、`comptime continue` 或 `return` 跨越 `LocalFuncDecl`、`LambdaExpr` 或 `ComptimeBlock`（`comptime { ... }`）边界跳出外层块（编译期循环控制边界详见 [`ct-for`](08-comptime-and-metaprog.md#ct-for)）。
- **局部函数禁止捕获**：词法块内声明的局部函数（`LocalFuncDecl`，含局部泛型函数）**严格禁止捕获外层运行期局部变量**（仅允许访问外层 `comptime const`、外层模板参数及模块作用域符号）；需捕获外层局部状态时统一使用显式 `lambda[...]` 闭包。

---

## 4. 闭包（`lambda`）静态类型、RAII 函数值表示、捕获与类型推导

### closure-type-anon

**匿名闭包的类型、显式捕获与静态分派** `[DONE]`

- `CaptureList` 省略时为空。禁止隐式捕获外层运行期局部变量。捕获项自左向右在外层作用域求值，绑定时机见 [`basic-scope-shadow`](01-basic-concepts.md#basic-scope-shadow)。禁止重复捕获名及与本闭包形参重名。支持 `[$#(name)]`、`[$#(name) = expr]`。
- 每处 `lambda` 生成唯一、不可拼写的单态类型。对象只含捕获槽位，无捕获时大小为零，空参数包不占槽。含非平凡可析构值时自动合成析构。仅全部槽位均可隐式拷贝且闭包非 `IsNonMovable` 时允许隐式拷贝。
- `var f = lambda...` 和以模板参数 `F: type` 接收时保留匿名类型，静态分派。调用只读借用捕获槽，可重复调用并使用命名实参。擦除为 `func(...) -> R` 后忽略形参名和默认值，见 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable)。
- **编译期闭包 `comptime lambda`**：
  - 带 `comptime` 前缀的 `comptime lambda[...](...) -> ...` 生成的匿名闭包类型为**纯编译期类型（`IsComptimeOnly = true`，见 [`ct-only-types`](08-comptime-and-metaprog.md#ct-only-types)）**，**仅限在 `comptime` 求值上下文内构造与调用**（含立即调用 IIFE 及作为泛型 `template[F: type] comptime func` 的高阶回调实参）；
  - 形参、返回类型与捕获列表可持有 `type`、`Code[Kind]`、`TypeInfo` 等 `IsComptimeOnly` 类型。`#[abi(...)]` 的适用范围见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)，擦除资格见 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable)。位于普通运行期函数体内时，禁止捕获外层运行期局部变量，仅可捕获外层 `comptime const` / `comptime var` 值快照或位于 `comptime func` / `comptime { ... }` 解释帧内的局部绑定。

### closure-fn-value

**RAII 函数值表示与隐式类型擦除** `[DONE]`

转换资格见 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable)，双槽/单槽 ABI 布局见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)：

- **默认 Ink ABI 的 `func(...) -> R`**：
  - 函数值独占其环境，禁止隐式拷贝。用 `move(f)` 转移所有权，调用只读借用 `f`。已物化无捕获函数值的重读例外见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。
  - 擦除有捕获闭包时在堆上保存闭包并绑定调用与析构适配桩。无捕获闭包（含空包展开后无捕获的闭包）、自由函数、静态方法和局部函数的 `env_ptr` 为空，无堆分配，析构为空操作。
  - 捕获的引用、切片或指针不延长目标寿命。目标失效后经其访问属 UB，见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)。
- **非 Ink `#[abi(...)]` 函数类型（如 `#[abi("C")] func(...) -> R`）**：
  - 运行期表示为单槽纯裸函数指针 `fn_ptr`（`unmanaged` 且平凡可拷贝），转换来源与 0 捕获约束见 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable)。

### closure-capture-value

**按值与移动捕获** `[DONE]`

捕获的值在闭包体内均为 [`ConstPlace`](03-memory-and-ownership.md#place-const-value)。捕获初始化器的名称查找见 [`basic-scope-shadow`](01-basic-concepts.md#basic-scope-shadow)。

- `[x]` 和 `[args...]` 执行[拷贝](03-memory-and-ownership.md#mem-struct-copy)。从已有绑定取得不可拷贝值时，使用 `[x = move(y)]` 或 `[xs = move(args)...]`。[转发](#call-param-forward)捕获 `[xs = forward(args)...]` 只移出 `OwnedRvalue` 项。
- [不可移动类型](03-memory-and-ownership.md#mem-raii-move)可用纯右值直接初始化，如 `[m = Mutex()]`。从左值捕获要求可用的 `__copy__`。这种闭包本身也不可移动，不能擦除为运行期函数值。
- `[self]` 拷贝接收者，仅适用于 `struct`、`enum`、`union` 和 `#[final] class` 的实例方法。按值接收者还可写 `[s = move(self)]`。
- `[args...]` 以原名捕获外层值形参包、模板值参数包或已捕获的值包。`[xs = Expr...]` 按[参数包展开](07-generics.md#gen-packs-and-value-params)逐项求值，结果以 `xs` 绑定为只读值包。空包合法。捕获包支持长度查询、下标、再次展开和 [`comptime for`](08-comptime-and-metaprog.md#ct-for)。

### closure-capture-ref

**按引用捕获（无外层变量堆提升）** `[DONE]`

按引用捕获只保存对原目标的借用，不将外层变量提升到堆。接口引用保留双槽视图，见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)。

引用捕获的目标须为左值，并满足 [`layout-packed`](09-layout-and-ffi.md#layout-packed) 的对齐要求。参数包展开后逐项检查。包下标与单项捕获遵循相同的读写规则。

| 形式 | 可捕获的地点 | 闭包内的地点 |
| --- | --- | --- |
| `[&y]`、`[&x = expr]`、`[&args...]`、`[&xs = expr...]` | [可变借用](#call-param-ref)允许的 `MutablePlace` | `MutablePlace` |
| `[&const y]`、`[&const x = expr]`、`[&const args...]`、`[&const xs = expr...]` | `MutablePlace` 或 `ConstPlace` | `ConstPlace` |

- `[&self]` 要求可写或按值接收者。`[&const self]` 也可用于只读接收者。
- 运行期闭包不得引用捕获外层展开期 `comptime var` 或纯编译期对象和值包。可物化的运行期类型模板值包可按只读常量捕获。编译期闭包仍须遵守 [`ct-var-scope`](08-comptime-and-metaprog.md#ct-var-scope)。
- 引用捕获不延长目标寿命。闭包可直接调用、传给泛型或按 [`closure-fn-value`](#closure-fn-value) 擦除。悬垂访问见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)。

### closure-type-inference

**Lambda 省略参数类型、立即调用与多返回路径类型统一** `[DONE]`

每个 `lambda` 必须在当前表达式检查结束前确定全部形参和返回类型。省略标注不生成泛型调用运算符，也不跨语句推导。

- **省略参数类型、渐进标注与模板内形参包边界**：
  - 可仅标注部分形参，如 `lambda(x: i32, y) => x + y`。显式类型必须与期望形参类型完全相同。模板内的形参包必须显式标注类型（如 `args: &const Ts...`），展开后得到定长签名，见 [`gen-packs-and-value-params`](07-generics.md#gen-packs-and-value-params)。
  - 省略类型时仍须写明引用修饰符。例如期望 `&i32` 时可写 `lambda(&x) { x += 1; }` 或 `lambda(x: &i32) { x += 1; }`，不能只写 `lambda(x)`。
  - 省略 `: Type` 时可保留 `= Expr`。可变引用形参 `&x` 禁止声明默认值，见 [`call-param-ref`](#call-param-ref)。带默认形参的闭包擦除为 `FuncType` 时仍按完整形参个数和签名匹配。初始化捕获 `[x = expr]` 独立定型。
- **非立即调用时，省略形参类型有以下四种推导来源**。均不适用时报错。
  1. **期望函数类型**。从上下文的 `func(P1, ...) -> R` 下推各 `Pi`，含显式 ABI、只读引用及单层可空形式。先检查形参个数和引用修饰符。初始化、实参、转换、分支及 `cb orelse (lambda...)` 均可提供期望类型。
  2. **泛型调用**。先使用显式模板实参、`self` 和不依赖闭包参数推导的其他实参确定模板参数。所有省略的形参类型均已确定后，再独立检查各闭包体，反推剩余模板参数，如返回类型 `U`。禁止在未标注闭包之间串联推导，裸 `f: F` 无法提供期望形参类型。
  3. **重载调用**。先按实参个数与名称、其他已定型实参的可行性和模板推导结果、闭包形参数量及引用修饰符筛选。可剥离一层可空包装。所有剩余候选须给出具体函数类型，且每个省略标注的形参类型须一致，否则报错，含裸 `f: F` 候选也报错。仅当期望返回类型一致时才下推返回类型，否则由闭包体独立推导后排名。
  4. **无上下文但自带默认值的形参**：按局部 `var x = expr;` 规则从 `expr` 定型（`lambda(&const x = 1)` 推导为 `&const i64`）。
- **立即调用 Lambda（IIFE，如 `(lambda(x) => x + 1)(5)`）**：
  - 剥离括号后 `callee` 为 `LambdaExpr` 时在栈帧直接执行（零装箱）；
  - 省略 `: Type` 时，若实参和默认值只有其一，则由该表达式定型。两者都有时按 [`branch-unify`](05-expressions-and-flow.md#branch-unify) 统一类型。
  - 省略返回类型时，立即调用表达式的外层期望结果类型作为下述 `E`。
- **返回类型推导与多个返回路径的类型统一**。省略返回类型且标注 `#[noreturn]` 时，[`flow-noreturn`](05-expressions-and-flow.md#flow-noreturn) 优先于以下推导规则。
  - **显式标注 `-> R`**：按普通 `func` 规则检查（擦除至期望 `FuncType` 时要求 `R == E` 严格一致）。
  - **省略 `-> Type` 且存在具体期望返回类型 `E`**。按 `E` 下推检查。`E == void` 时箭头体禁止静默丢弃非 `void` 表达式。
  - **省略 `-> Type` 且无具体期望返回类型**：
    - **引用衰减**：省略 `-> Type` 推导返回类型时，与局部变量无标注推导一致（[`place-const-ref-view`](03-memory-and-ownership.md#place-const-ref-view)），对左值或 `&T`/`&const T` 表达式一律衰减为按值返回 `T`（需返回引用时须显式标注 `-> &T` / `-> &const T`）；
    - **单表达式箭头体 `=> expr`**：推导为衰减后的 `expr` 静态类型（`void` 推导为 `void`，未定型数字按 `i64`/`f64` 定型）；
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

func lambdaInferenceDemo(cb: ?func(i32) -> i32, cond: bool) -> void {
    // 1. 直接上下文下推（含 orelse 内层类型转发与泛型两阶段推导）
    const f1: func(i32, i32) -> i32 = lambda(a: i32, b) => a + b;      // OK: 渐进省略 b，推导 b: i32
    const f2 = move(cb) orelse (lambda(x) => x + 1);                    // OK: orelse 内层 func(i32) -> i32 下推，x: i32
    const r1 = mapOne(cast[i32](10), lambda(x) => x + 1);               // OK: 一阶段推 T = i32，下推 x: i32，反推 U = i32
    const f3 = lambda(x = 1) => x + 1;                                  // OK: 无上下文由默认值 1 推导 x: i64

    // 2. 重载集保守策略：唯一一致参数类型放行，多候选参数类型冲突直接报错
    takeSameParam(lambda(x) => x + 1);                                  // OK: 两候选均给出 x: i32，体返回 i32 命中首重载
    // takeOverload(lambda(x) => x + 1);                                // Error: closure-type-inference（i32 vs string 冲突，不做试探）
    takeOverload(lambda(x: i32) => x + 1);                              // OK: 显式标注消除歧义

    // 3. 立即调用（IIFE）：实参正向定型 + 外层期望返回类型下推 + 栈上零装箱
    const r2 = (lambda(x) => x + 1)(5);                                 // OK: 5 定型为 i64，r2: i64
    var acc: i32 = 0;
    (lambda[&acc](delta) { acc += delta; })(cast[i32](3));              // OK: 栈上直调支持 [&acc]，delta: i32
    const r3: i32 = (lambda[cond]() {
        if (cond) { return 1; }
        return 2;
    })();                                                               // OK: 外层期望 i32 下推，1 与 2 均定型为 i32

    // 4. 多个返回路径的类型统一
    const g1 = lambda(c: bool, n: i32) {
        if (c) { return n; }
        return 0;                                                       // OK: 未定型 0 按 i32 定型，推导返回 i32
    };
    const g2 = lambda(c: bool) {
        if (c) { return 5; }
        return null;                                                    // OK: 5 默认 i64 与 null 合并，推导返回 ?i64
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
