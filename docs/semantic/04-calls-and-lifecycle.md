# 04. 参数传递、重载决议、对象生命周期与闭包 `[DONE]`

本册定义函数调用参数传递模式（按值 `T` / `&T` / `&const T` / 模板 `forward` 转发模式与 `forward(expr)` 原语）、调用点重载决议、复合类型构造与确定性初始化、RAII 确定性析构（`__deinit__`）与 `defer` 的统一 LIFO 执行顺序，以及 `lambda` 闭包的匿名静态类型、RAII 函数值表示、捕获规则与类型推导。

- **前置参考**：[01-basic-concepts.md](01-basic-concepts.md)（声明期重载共存维度）、[02-types-and-conversions.md](02-types-and-conversions.md)（隐式转换白名单）、[03-memory-and-ownership.md](03-memory-and-ownership.md)（地点分类、`new`/`delete`、RAII 拷贝/移动与寿命契约）、[07-generics.md](07-generics.md)（泛型实参推导与两阶段模板检查）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`Argument`、`Param`、`ParamCore`、`InstanceParamList`、`ForwardExpr`、`FuncDecl`、`LocalFuncDecl`、`SuperExpr`、`DeferStmt`、`LambdaExpr`、`LambdaHeader`、`LambdaParam`、`CaptureList`、`CaptureItem`、`FuncType`）

---

## 1. 参数传递模式（按值 `T` / `&T` / `&const T` / 模板 `forward`）

### call-arg-syntax

**调用点禁止显式 `&` / `&const` 标注** `[DONE]`

- 调用点（对应 BNF `Argument`）**不允许显式标注引用修饰**（调用 `func inc(x: &i32)` 直接写作 `inc(v)`；前缀 `&v` 在表达式中为取地址操作产出 `*i32`，而非引用传参标记）。
- 实际传递方式（按值 `T` / 可变引用 `&T` / 只读引用 `&const T` / 模板 `forward` 转发模式）完全由语义层依据被调函数形参类型与实参地点分类决定；因此禁止仅靠同基类型的传值 vs 引用 vs `forward` 重载（见 [`basic-overload-excluded`](01-basic-concepts.md#basic-overload-excluded)）。

### call-param-ref

**可写 `&T` 引用绑定：严格类型不变与多态可变借用边界** `[DONE]`

`&T`（涵盖函数 / 方法形参 `x: &T`、局部引用 `const r: &T = x;`、`struct` / `class` 引用字段初始化以及 `-> &T` 引用返回）在常规类型上严格保持**类型不变（Invariant）**，禁止临时物化或切片写回：

- **绑定目标地点要求**：目标必须是**可变左值（`MutablePlace`，见 [`place-category`](03-memory-and-ownership.md#place-category)）**；禁止绑定 `const` 值绑定、只读字段、只读切片 / 只读指针元素、临时右值及 `#[packed]` 字段及其内联嵌套成员（见 [`layout-packed`](09-layout-and-ffi.md#layout-packed)）。
- **默认值限制**：`&T` 形参不得声明默认值（语义层约束）；虚方法覆写与接口方法兑现同样要求所有形参（含 `&T` / `&const T`）的类型逐项严格一致（见 [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch) 与 [`iface-class-ref-self`](06-oop-and-interfaces.md#iface-class-ref-self)）。
- **常规严格不变与两类零切片多态可变借用**：
  - **常规情形**：要求精确类型匹配（`ArgTy == T`，或本身为 `&T` 透明绑定），禁止触发 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 白名单中的转换（包括 `T` → `&?T`、`*Derived` → `&*Base`、`array[T, N]` → `&slice[T]` / `&mut_slice[T]`、`mut_slice[T]` → `&slice[T]`、`*T` → `&*const T`、`lambda` → `&func(...)` 等），亦不得构造临时对象导致写回静默丢失；
  - **多态基类可变借用（`Derived` → `&Base`）**：允许将派生 `class`（或 `*Derived` 解引用目标）的 `MutablePlace` 零拷贝绑定至基类 `&Base`（调用 `&self` 虚方法按动态类型派发）；为杜绝对象切片，当 `Base` 为非 `#[final]` `class` 时，**禁止**对 `&Base` 执行整体覆盖赋值（`b = rhs`）或 `move(b)`（允许修改可见 `var` 字段与调用 `&self` 方法，见 [`mem-raii-assign`](03-memory-and-ownership.md#mem-raii-assign)）；
  - **运行期接口可变借用（`T` → `&Interface`）**：允许将任意在主定义中实现了运行期接口 `Interface` 的具体类型 `T`（含 `struct` / `class` / `enum` / `union` 及 `*T` / `*Interface` 解引用或子接口引用）的 `MutablePlace` 零拷贝绑定至 `&Interface`，构造零堆分配可变引用胖指针 `{data_ptr, vtable_ptr}`（同样禁止整体赋值或 `move`，见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)）。
- **引用返回**：函数返回 `&T` 时产出 `MutablePlace`；引用不延长所指对象寿命，返回指向局部变量的引用并在返回后读写属 UB（见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）。

### call-param-const-ref

**只读 `&const T` 引用绑定：零拷贝直绑与临时物化** `[DONE]`

适用于函数 / 方法形参 `x: &const T`、局部只读引用 `const r: &const T = expr;`、`struct` / `class` 只读引用字段及 `-> &const T` 返回：

- **可接受地点**：接受 `MutablePlace`、`ConstPlace` 以及 `Rvalue`（注意：局部 `const r: &const T = tempExpr;` 将纯临时右值寿命延长至 `r` 所属词法块结束；字段与 `return` 绑定临时右值不延长寿命，超期访问属 UB，见 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime) 与 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）；禁止直接对 `#[packed]` 字段及其内联嵌套成员取地址绑定（如需传入须按值拷贝为临时值后再绑定，见 [`layout-packed`](09-layout-and-ffi.md#layout-packed)）。
- **零拷贝直接绑定（优先）**：
  1. `ArgTy == T`（或 `&T` / `&const T`）且为左值（含 `*p` 解引用目标）时，直接绑定原对象地址；
  2. 派生 `class` 左值（含 `*Derived` 解引用目标）绑定至 `&const BaseClass` 时，零拷贝直绑（只读不可覆写，无对象切片风险，同时禁止从非 `#[final]` `&const Base` 隐式按值拷贝出 `Base`，见 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy)）；
  3. 任意在主定义中实现了运行期接口 `Interface` 的类型 `T`（`struct`、`class`、`enum`、`union` 以及 `*T` / `*Interface` 解引用或子接口引用）绑定至 `&const Interface` 时，构造零堆分配只读胖指针 `{data_ptr, vtable_ptr}`（见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism) 与 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)）。
- **合法临时物化**：其余满足 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 白名单（含 [`conv-implicit-composition`](02-types-and-conversions.md#conv-implicit-composition) 两段式组合转换，如 `*Derived` → `?*Base`、`*T` → `?*const T`）的情形（未定型数字表达式定型、`T -> ?T`、数组转只读切片、闭包擦除等）按转换规则物化临时值后只读绑定，在形参位临时值寿命延续至所在完整调用语句结束并在语句末确定性析构（见 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)）。

### call-param-forward

**`forward` 模板转发形参模式与 `forward(expr)` 完美转发原语** `[DONE]`

泛型原地构造（如 `emplaceBack`、`makeUnique`）与通用转发包装器通过**仅限模板形参的 `forward` 传递模式**与 **`forward(expr)` 原语**实现，与 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move) 无缝衔接：

- **声明边界**：
  - `forward` 仅为 `ParamCore` 上的模板形参传递修饰符（`forward x: T`、`forward args: Ts...`），不是一等类型，不参与重载区分，文法层禁止默认值 `= Expr`，语义层禁止匿名 `_` 形参名（`forward _: T`）与顶层引用类型标注（`forward x: &T` / `&const T`，显式 `[...]` 代入引用类型亦直接报错）；
  - 仅允许出现在**自带 `TemplateHeader`** 的非 `#[abi(...)]` 函数或方法声明中（含顶层、`struct`/`class`/`extend` 方法、泛型 `__init__`/`__call__`、泛型 `LocalFuncDecl`、泛型 `comptime func`）；禁止用于非模板函数、`class` 虚方法、`interface`、`AttributeDecl`、`DecoratorDecl`、`#[linkImport]`、`#[linkExport]` 与 `#[init]`。
- **模板推导与三态物理传递特化（`MutRef` / `ConstRef` / `OwnedRvalue`）**：
  - 模板推导时剥离 `forward` 修饰，模板参数 `T` / `Ts` 一律推导为纯净非引用值类型；
  - 设代入后的非引用类型为 `P`，按调用点实参地点分类为每个 `forward` 形参（及参数包各元素位置 `i`）分配物理传递模式并纳入单态化键：
    1. **`MutRef`（物理 `&P`）**：实参为非 `#[packed]` 的 `MutablePlace` 且满足 [`call-param-ref`](#call-param-ref)；体内 `x` 与 `forward(x)` 均为 `MutablePlace`；
    2. **`ConstRef`（物理 `&const P`）**：实参为非 `#[packed]` 的 `ConstPlace` 且满足 [`call-param-const-ref`](#call-param-const-ref) 零拷贝直绑，**或** `P` 为非 `#[final]` `class` 基类 / 裸 `Interface` 而实参为对应派生类 / 实现类的 `Rvalue` 临时对象（绑定调用点语句临时，避免非法切片或分配无尺寸槽）；体内 `x` 与 `forward(x)` 均为 `ConstPlace`；
    3. **`OwnedRvalue`（物理按值拥有槽 `P`）**：其余 `Rvalue` 实参或经 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 物化的临时值；体内裸访问 `x` 为只读 `ConstPlace`，离开函数时对未移出槽位确定性析构（若 `P` 为 `IsNonMovable`，`OwnedRvalue` 下的 `forward(x)` 报不可移动错误，应转发构造实参至 `new T(forward(args)...)`）。
  - 禁止将未对齐 `#[packed]` 左值直接传入 `forward` 形参。
- **`forward(expr)` 原语表达式（`ForwardExpr`）**：
  - 仅接受当前直接封闭模板函数/方法的单 `forward` 形参名 `x`、包展开位中的 `forward` 形参包名 `args` 或下标 `args...[i]`（`LambdaExpr` 的 `CaptureList` 属于外层作用域，故 `[xs = forward(args)...]` 合法）；
  - `MutRef` 展开为 `x`（`MutablePlace`），`ConstRef` 展开为 `x`（`ConstPlace`），`OwnedRvalue` 展开为破坏性 `move(x)`（静态标记已移出，防二次转发）；
  - 多层透传无损保留 3 种地点分类；位于 [`ct-typeof`](08-comptime-and-metaprog.md#ct-typeof) 等不求值上下文时不消费 `OwnedRvalue` 形参（注意 `typeof` 剥离引用外壳，转发按值返回时使用 `-> (typeof(f(forward(args)...)))`，转发引用返回时须显式标注 `-> &R` / `-> &const R`）。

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

**实例方法 `self` 接收者修饰符（`struct` 与 `class` 统一规则）** `[DONE]`

- `struct` 与 `class` 统一遵守相同的 `self` 接收者规则（`&self`、`&const self`、按值 `self`）：
  - **`&self`**：可变引用接收者，要求 `MutablePlace`；
  - **`&const self`**：只读引用接收者，接受 `MutablePlace`、`ConstPlace` 或 `Rvalue`；
  - **按值 `self`**：按值消费接收者（拷贝或 `move`）；
- **`class` 与协议方法约束**：
  - 非 `#[final]` 的可继承 `class` 的所有实例方法（含 `public` 虚方法、`private` 非虚方法以及 `extend NonFinalClass` 扩展实例方法）**必须使用 `&self` 或 `&const self`**，禁止按值 `self`（防对象切片）；
  - `__init__` 与 `__deinit__` 强制 `&self`；`__copy__` 强制 `&const self`。

---

## 2. 调用点重载决议

声明期允许哪些重载共存由 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 与 [`basic-overload-excluded`](01-basic-concepts.md#basic-overload-excluded) 规定；在调用点选出唯一最佳候选依次经过**候选筛选 → 转换分级与支配比较 → 决胜与歧义诊断**三步。

### call-overload-viable

**候选收集与可行性筛选（Viable Candidates）** `[DONE]`

1. **收集候选**：收集当前调用点可见的同名候选（函数重载、基类与派生类成员方法以及当前作用域可见的 `extend` 扩展方法；泛型模板体内仅收集模板定义模块与 Prelude 可见的 `extend`，见 [`extend-methods`](06-oop-and-interfaces.md#extend-methods)）；类型限定调用 `Type.method(a1, ...)` 同时合并 `static` 与以首参为 `self` 的实例方法候选。基类与派生类、主定义与 `extend` 合并入同一候选集（派生类覆写同签名基类虚方法合并为单一候选）。
2. **形参绑定与默认值**：
   - 位置实参必须先于命名实参，同一形参禁止重复绑定；匿名形参 `_` 允许同签名多次出现但不可命名绑定；允许带默认值形参位于非末尾位置（其后无默认形参须以位置或命名实参提供）；
   - 默认实参在被调函数定义作用域解析，并在每次调用点未传入时按需重新求值（不得引用同签名其他形参或 `self`；Lambda 默认实参允许引用已捕获变量；默认实参**不参与**泛型模板实参推导；虚方法默认实参取自首次引入该虚方法的基类声明）。
3. **泛型推导与 `where` 校验**：按 [`gen-deduction`](07-generics.md#gen-deduction) 与 [`closure-type-inference`](#closure-type-inference) 推导缺失模板实参，并按 [`gen-two-phase`](07-generics.md#gen-two-phase) 从左到右短路求值 `where` 断言（推导失败、签名代入 SFINAE 失败或断言为 `false` 者淘汰）。
4. **单实参传递可行性**：
   - `&T` 遵循 [`call-param-ref`](#call-param-ref)；按值 `T` 与 `&const T` 遵循精确匹配、[`call-param-const-ref`](#call-param-const-ref) 或 [`conv-implicit`](02-types-and-conversions.md#conv-implicit)；
   - `forward` 形参禁止未对齐 `#[packed]` 左值，其余按 [`call-param-forward`](#call-param-forward) 三态判定；
   - 带裸 `'...'` 的 `#[linkImport]` C ABI 变参原型，固定形参之后的可变实参仅允许位置实参并按 [`ffi-c-variadic`](09-layout-and-ffi.md#ffi-c-variadic) 校验；
   - 若可行候选集为空，报无匹配重载错误。

### call-overload-ranking

**单实参匹配分级与多参数支配关系** `[DONE]`

- **单实参匹配优先级（由高到低，共 6 级）**：
  1. **Rank 1a — 精确匹配（Exact Match）**：0 步转换，`ArgTy == BaseParamTy`（按值 `T`、`MutablePlace` → `&T`/`&self`、`ConstPlace`/`Rvalue` → `&const T`/`&const self`，以及 `forward` 形参在 `ArgTy == BaseParamTy` 时的零转换直绑）；
  2. **Rank 1b — 同类型只读限定退化（Qualification Conversion）**：仅增加只读限定、不改变底层类型（`MutablePlace`/`&T` → `&const T`/`&const self`、`*T` → `*const T`、`?*T` → `?*const T`、`*Interface` → `*const Interface`、`?*Interface` → `?*const Interface`、`mut_slice[T]` → `slice[T]`），保证 `var` 实参绑定同类型 `&const T` 及可空可变指针退化只读严格优于可空再套层/多态转换，且 `MutablePlace` 仍优先 `&self`；
  3. **Rank 2 — 纯字面量定型（Literal Typing）**：仅执行阶段 1 的未定型数字表达式定型（[`conv-implicit-literal`](02-types-and-conversions.md#conv-implicit-literal)），不叠加可空包装；
  4. **Rank 3a — 单步非只读退化隐式转换**：仅执行 1 步非只读退化的单步白名单转换——多态向上转型且保持同只读性与同可空层级（`Derived` → `&Base`、`*Derived` → `*Base`、`*const Derived` → `*const Base`、`?*Derived` → `?*Base`、`?*const Derived` → `?*const Base`、`Impl` / `SubIface` → `&Interface`、`*Impl` / `*SubIface` → `*Interface`、`*const Impl` / `*const SubIface` → `*const Interface`、`?*Impl` / `?*SubIface` → `?*Interface`、`?*const Impl` / `?*const SubIface` → `?*const Interface`）、`array[T, N]` → `mut_slice[T]` / `slice[T]`、函数值/闭包转换（[`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable)），或单步可空转换（`T → ?T`、`null → ?T`）；
  5. **Rank 3b — 单步多态 + 只读限定退化**：单步多态向上转型并同步附加只读限定退化且保持同可空层级（`MutablePlace Derived` → `&const Base`、`*Derived` → `*const Base`、`?*Derived` → `?*const Base`、`MutablePlace Impl` → `&const Interface`、`*Impl` / `*SubIface` → `*const Interface`、`?*Impl` / `?*SubIface` → `?*const Interface`），保证派生类可变对象或可空可变指针在可变与只读基类/接口重载对中稳定优先可变候选；
  6. **Rank 4 — 两段式组合隐式转换（Composed Implicit Conversion）**：按 [`conv-implicit-composition`](02-types-and-conversions.md#conv-implicit-composition) 依次执行阶段 1 核心转换 + 阶段 2 单层可空包装 `U → ?U`（如 `1 → ?i32`、`*Derived → ?*Base`、`*i32 → ?*const i32`、`?*Derived → ??*Base`）。
- **同级不做子排序**：同一级别内部**一律不引入细粒度子排序**（不按继承距离、不按 `T -> ?T` 与多态先后、不在 `f(i32)` vs `f(i64)` 收到 `f(1)` 时偏向 `i64`）；同级冲突直接进入决胜或报重载歧义错误。
- **多参数逐位支配**：候选 `A` 优于 `B` 当且仅当对每个实参位置 `A` 均不劣于 `B`，且至少存在 1 个实参位置 `A` 严格优于 `B`。

> **注（泛型 `forward` 与非泛型 `&const T` 的交互）**：当非泛型 `func f(x: &const i32)` 与泛型 `template[T] func f(forward x: T)` 共存并收到 `var v: i32` 时，为防止泛型 `forward` 的 `MutRef`（Rank 1a）意外劫持非泛型 `&const i32`（Rank 1b），在比较非泛型 `&const T` 与泛型 `forward` 的匹配等级时，若两者仅相差同类型只读限定退化（Rank 1a vs Rank 1b），视为平级并交由 [`call-overload-tiebreak`](#call-overload-tiebreak) 规则 1（非泛型优先）胜出。

```ink
func f(x: i32) -> void {}
func f(x: ?i32) -> void {}

func g(x: *Base) -> void {}
func g(x: ?*Base) -> void {}

func h(x: ?*Derived) -> void {}
func h(x: ?*Base) -> void {}

func k(x: *const i32) -> void {}
func k(x: ?*const i32) -> void {}

func demo(optDerived: ?*Derived) -> void {
    var v: i32 = 1;
    var d = Derived();
    f(v);                      // OK: f(x: i32)（Rank 1a）优于 f(x: ?i32)（Rank 3a）
    f(1);                      // OK: f(x: i32)（Rank 2）优于 f(x: ?i32)（Rank 4）
    g(&d);                     // OK: g(x: *Base)（Rank 3a）优于 g(x: ?*Base)（Rank 4）
    h(&d);                     // OK: h(x: ?*Derived)（Rank 3a）优于 h(x: ?*Base)（Rank 4）
    h(optDerived);             // OK: h(x: ?*Derived)（Rank 1a）优于 h(x: ?*Base)（Rank 3a）
    k(&v);                     // OK: k(x: *const i32)（Rank 1b）优于 k(x: ?*const i32)（Rank 4）
}
```

### call-overload-tiebreak

**决胜规则与歧义诊断** `[DONE]`

若多个可行候选在 [`call-overload-ranking`](#call-overload-ranking) 支配比较后仍互不支配（平级），依次按以下三条简洁决胜规则消歧：

1. **非泛型优先于泛型**：普通非模板候选严格优于泛型模板候选；
2. **更少默认实参优先**：使用更少默认实参补全的候选优于使用更多默认实参的候选；
3. **非参数包优先于形参包**：不含形参包的模板候选优于含形参包（`args: Ts...`）的模板候选。

Ink 不对多个泛型模板候选执行 `where` 约束偏序消歧（Subsumption）或形参模式偏序；若经上述三条规则后仍无法选出唯一最优候选，**直接报重载歧义错误**，不依赖源码声明顺序做隐式破平。按接口约束或类型结构做分支特化时，统一在单一泛型函数体内通过 `comptime if` 与 `typeInfo(T)` 显式表达。

```ink
interface Display {}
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
  - 统一使用 `TypeName(args...)` 语法按值/内联构造（需堆分配时显式使用 `new TypeName(args...)` 返回 `*TypeName`，见 [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete)），支持位置实参、命名实参和默认实参；
  - **仅 `struct` 与 `class` 主定义允许声明 `func __init__`**（禁止在顶层、`extend`、`interface` 或局部块中声明，亦禁止经 `$#(Expr)` 动态符号名绕过校验，参见 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context)）。
- **`__init__` 签名与调用边界**：
  - 复用 `MemberFuncDecl -> InstanceMethodCore`：必须为**非 `static` 实例方法**、**强制带函数体 `Block`**（禁止无体原型 `;`）且**返回类型必须为 `void`**；
  - **`self` 修饰符约束**：`struct` 与 `class` 的 `__init__` 首参均**必须为 `&self`**（禁止 `&const self` 与按值 `self`，见 [`call-param-class-self`](#call-param-class-self)）；
  - **禁止外部直接调用**：构造器仅由 `TypeName(args...)` 构造表达式、`super(...)` 及同类型 `__init__` 内的 `self(...)` 触发，禁止在外部代码中以普通方法语法（如 `obj.__init__(...)`）或经 `obj.$#("__init__")(...)` 直接调用；
  - **泛型与编译期构造器**：`__init__` 允许带 `TemplateHeader`（泛型构造器的模板实参仅由调用实参自动推导，不占用类型自身 `[...]` 泛型实参槽位）；标记 `comptime` 的 `comptime func __init__` 仅限编译期调用，允许接收 `type` / `Code[Kind]` 等编译期专属类型参数。
- **`enum`**：
  - **禁止声明 `func __init__`、`func __deinit__` 与 `func __copy__`**；
  - Ink 仅支持纯标量 `enum`（见 [`type-enum-discriminant`](02-types-and-conversions.md#type-enum-discriminant)），所有变体一律使用无括号语法 `EnumName.Variant` 构造（禁止附带括号 `EnumName.Variant()`），自定义初始化逻辑通过 `static func` 工厂方法提供。
- **`union`**：
  - **禁止声明 `func __init__`、`func __deinit__`、`func __copy__`**，且**禁止声明 `const` 实例字段**（防止通过重叠字段改写破坏 `const` 不可变性）；
  - 统一通过**单具名字段构造** `UnionName(fieldName = expr)` 初始化（至多允许 1 个字段提供行内默认值；当且仅当存在 1 个带行内默认值的字段时允许无参 `UnionName()` 按该默认字段初始化，禁止同时为多个字段提供默认值或位置多参构造），自定义初始化逻辑通过 `static func` 工厂方法提供。

### init-default-synth

**默认构造器合成规则** `[DONE]`

当 `struct` 或 `class` 未显式定义任何 `__init__` 时：

- **`struct`**：自动合成**逐实例字段成员构造器**：
  - **形参构成与可见性**：将全部 `var` 实例字段（含带行内默认值者，保留其默认表达式作为对应形参默认值）与无行内默认值的 `const` 实例字段（含 `&T` / `&const T` 引用字段，形参类型即为对应 `&T` / `&const T`）按声明顺序纳入形参；**带行内默认值的 `const` 实例字段不纳入合成构造器形参**（与 [`init-definite`](#init-definite) 禁止覆写带默认值 `const` 字段保持一致）；合成构造器的可见性不高于类型自身及参与形参的最窄字段可见性；
  - **默认值求值唯一性与顺序**：纳入形参的带默认值 `var` 字段，其行内默认值表达式**仅作为对应形参的默认值**按 [`call-overload-viable`](#call-overload-viable) 在 `struct` 定义作用域解析并在调用点未传入该实参时按需重新求值，进入合成构造器体前**不再重复执行**这些字段的行内默认值初始化；完成调用实参（含省略 `var` 形参的默认值）求值并进入合成构造器后，先按字段声明顺序对**未纳入形参的带默认值 `const` 字段**各执行一次行内默认值初始化，再将各形参直接写入或绑定至对应字段（对 [`IsNonMovable`](03-memory-and-ownership.md#mem-raii-move) 字段，传入直接构造右值或省略而回退行内默认构造表达式时按保证就地构造直接在目标字段槽位原地初始化）。
- **`class`**：若所有本级实例字段均有默认值，且直接基类存在可访问的非 `comptime` 无参构造器（含全部形参带默认值的构造器），则自动合成无参 `func __init__(&self) -> void`，其可见性取类自身与直接基类该构造器可见性中的较窄者；否则必须显式定义 `__init__`。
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

`__init__` 按首条可执行语句是否委托 `self(...)` 划分为**委托构造器**与**指定构造器**两条路径（“首条可执行语句”之前仅允许出现 `using`、`comptime const`、`LocalTypeDecl`、`LocalFuncDecl` 与 `comptime { ... }` 等非运行期声明/断言，禁止前置运行期 `var`/`const`/`defer` 或其他执行语句）：

- **委托构造器（首条可执行语句为 `self(...)`）**：
  1. `self(...)` 必须位于首条可执行语句，禁止与 `super(...)` 共存；实参求值期间禁止访问 `self` / `super`；禁止委托环；
  2. **跳过本级实例字段行内默认值初始化**（交由被委托构造器执行一次）；
  3. `self(...)` 返回时全部字段均已就绪；后续语句禁止对任何 `const` 实例字段赋值。
- **指定构造器（非 `self(...)` 委托）**：
  1. **基类构造（仅派生 `class`）**：显式 `super(...)` 须位于首条可执行语句；省略时编译器自动在体首插入基类无参 `super()`（支持全默认形参的非 `comptime` 基类 `__init__`，否则报错）；实参求值期间禁止访问 `self` / `super`；
  2. **本级实例字段行内默认值**：按声明顺序初始化（派生 `class` 在 `super(...)` 之后，禁止经 `self` 引用同级字段；`struct` 合成构造器跳过已纳入形参的带默认值 `var` 字段，详见 [`init-default-synth`](#init-default-synth)）；
  3. **确定性初始化与字段重赋值边界**：
     - 确定性初始化以**直接实例字段为原子单位**（禁止对未初始化复合字段执行 `self.origin.x = 0;` 分片初始化）；函数体每条正常返回路径结束前，所有无默认值的本级实例字段必须静态证明已确定性初始化；
     - **普通 `var` RAII 字段**：对必然未初始化字段执行 `self.f = expr;` 直接初始化；对必然已初始化字段（含带行内默认值者）重赋值按 [`mem-raii-assign`](03-memory-and-ownership.md#mem-raii-assign) 先析构旧值再写入；对控制流汇合后处于**可能已初始化**状态的 `var` RAII 字段重赋值时，按运行期条件析构旧值后再写入新值；
     - **`const` / 引用 / `IsNonMovable` 字段**：禁止覆写带默认值的 `const` 字段；无初值 `const` 字段与引用字段每条路径至多首次初始化绑定一次（对必然已初始化的 `&T` 字段再赋值写入所指目标，对 `&const T` 报错）；无初值 `IsNonMovable` 字段首次赋值保证就地构造且完成后禁止整体覆写；在控制流汇合点处于“可能已初始化”状态时，禁止直接对引用字段或 `IsNonMovable` 字段再次赋值（报初始化状态歧义错误）。
- **未就绪期 `self` 约束**：完成基类与本级全部必需实例字段确定性初始化前，禁止读取未初始化字段、取 `&self` 或将 `self` 传出/捕获、调用普通实例方法（含 `super.method(...)`），亦禁止在未就绪期内注册的 `defer` 中访问 `self` 或调用实例方法（允许对**已初始化**的非 `#[packed]` 字段取 `&self.readyField`）。
- **构造期虚表延迟切换（就绪切换原则）与反提前发布保护**：
  1. **动态虚表按就绪层级逐步提升**：在 `class` 实例构造全过程中，对象用于动态分派与运行期类型判定的虚表指针（`vtable_ptr`）始终指向**已完成确定性初始化的最高类级别**，不因进入派生类 `__init__` 而提前切换：
     - **派生 `class`（`Derived : Base`）指定构造器**：`super(...)` 返回并进入 `Derived.__init__` 后，对象虚表指针**维持直接基类 `Base` 不变**（涵盖本级实例字段行内默认值求值与函数体尚未完成确定性初始化的整个未就绪期）；**仅当沿当前执行路径完成基类及本级全部必需实例字段的确定性初始化（即 `self` 从未就绪期转入就绪期的时刻；若本级无须在函数体初始化的无初值必需字段，则紧接本级行内默认值初始化完成后）**，才将对象虚表指针切换为 `Derived`；
     - **委托构造器（`self(...)`）**：由被委托的指定构造器在其就绪切换点完成虚表切换，`self(...)` 返回时对象虚表指针已指向当前类级别；
     - **无基类 `class`**：进入 `__init__` 前对象对外部不可见，就绪前禁止传出 `self`，进入就绪期时对象虚表指针指向本级类（或在分配时即置为本级虚表，外部不可区分）。
  2. **动态类型观测一致性**：在构造期任意时刻，虚方法动态分派、`is` / `!is`（[`op-type-test-is`](05-expressions-and-flow.md#op-type-test-is)）、`dynCast` / `checkCast`（[`conv-explicit-cast`](02-types-and-conversions.md#conv-explicit-cast)）、存在类型接口转换（[`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)）以及 [`runtimeTypeOf`](08-comptime-and-metaprog.md#reflect-runtime) 均以对象当前已安装的虚表为准。因此即便基类 `__init__` 在基类就绪后提前向外部发布了 `self`，在派生类本级字段完成确定性初始化前，经外部别名（包括派生类字段行内默认值或函数体中调用的外部函数）也仅能观测到已完整初始化的基类视图——既不向下分派至派生类覆写方法，亦不能通过向下转型、派生类新增接口转型或运行期反射访问未初始化的派生类字段（含 `const` 字段）；由于虚表仅沿继承链单调向下推进，已成立的 `is T` 判定绝不失效。
  3. **内联与堆槽位统一就绪**：无论 `class` 实例在栈上、宿主对象内联槽还是 `new` 堆槽中构造，均在进入最顶层基类 `__init__` 时按层级逐步写入对应虚表指针；各实例字段在完成确定性初始化后才对后续读取与析构生效。
  4. **并发边界备注**：本规则在单线程顺序执行模型下完整保证构造期健全性；跨线程并发发布 `self` 指针的可见性与数据竞争约束随 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order) 的多线程并发内存模型一并确定。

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

- **注册期零求值与块退出原地延迟求值**：
  - 执行到达 `defer` 语句时，仅在当前词法块内标记该 `defer` 已激活，**不求值**其内部任何子表达式，亦不拷贝外层变量快照；
  - 单句形态 `defer SimpleStmt;` 在语义上**严格等价于**代码块形态 `defer { SimpleStmt; }`；
  - 离开任意词法块时（包括正常落出、`return`、无标签或带标签 `break` / `continue`），当前词法块内**已激活的 `defer` 语句**与**已初始化且未移出（Not Moved-From）的局部拥有绑定（调用 `__deinit__`，见 [`drop-raii-aggregate`](#drop-raii-aggregate)）**共享同一条清理栈，按声明 / 激活的**严格逆序（LIFO）**依次执行（未执行到达的 `defer` 与已移出的绑定均不触发；循环体词法块每轮迭代独立激活并在当轮退出时清理完毕）；
  - `defer` 不是闭包（零闭包对象构造、零堆分配），直接在原函数栈帧上按离开词法块时刻的最新状态读写外层局部变量存储槽（天然支持访问视图/引用、调用 `&self` 清理方法及执行 `defer delete p;`；若需保留注册点时刻的值快照，显式先绑定局部不可变常量 `const snap = x; defer emit(snap);`）。
- **局部声明忽略位、解构与全局退出边界**：
  - 局部声明中的匿名忽略位与匿名剩余项（`var _ = makeGuard();`、`var (_, b) = (makeGuard(), 1);`、`var (a, ...) = (1, makeGuard());`）在**该声明语句分号处立即逆序析构丢弃**（不留存至块尾）；具名 `TupleBinding` 局部绑定（`var (a, b) = ...`）在离开词法块时按绑定声明逆序（`b` 先于 `a`）析构；
  - 全局/静态 RAII 变量在进程退出时的清理顺序随 [`basic-program-entry`](01-basic-concepts.md#basic-program-entry) 确定。
- **与 `return expr;` 的求值与析构先后（含 RVO 与语句临时）**：
  - 执行 `return expr;` 时固定按以下顺序执行：
    1. 求值 `expr` 并写入返回值槽位（纯右值构造/返回链执行保证就地构造；直接返回同类型可移动局部变量、按值形参或按值 `self` 执行强制 RVO / 隐式移动；`IsNonMovable` 已落位局部变量禁止直接 `return localVar;`；若被活跃 `defer` 引用则不提前移出——可拷贝类型拷贝，不可拷贝类型报错）；
    2. 逆序析构 `return expr;` 语句内部产生的临时对象（严格早于下述块清理，避免临时对象持有悬垂引用）；
    3. 由内向外按 LIFO 依次执行当前块直至函数体顶层块中全部已激活的 `defer` 与剩余未移出局部绑定的 `__deinit__`；
    4. 按形参声明逆序析构按值形参及未移出的 `OwnedRvalue` `forward` 形参。
  - 因此 `return f.readAll();` 在 `defer f.close();` 或 `f.__deinit__()` 关闭资源前完成读取，而 `var x: i32 = 1; defer x = 2; return x;` 中后续 `defer` 修改局部变量 `x` 不会篡改已写入返回值槽的结果 `1`。
- **词法可见性、确定性初始化与 `move` 交互**：
  - `defer` 体内仅可访问该 `defer` 语句之前已声明的同块局部绑定及外层作用域绑定，且所访问的外层局部变量不仅须在**到达该 `defer` 注册点时**完成确定性初始化且未被 `move` 移出，在**触发该 `defer` 执行的所有块退出路径上**亦不得处于已移出状态（禁止在注册 `defer` 后移出该 `defer` 仍将访问的变量，亦**禁止在 `defer` 体内对外层局部绑定执行 `move`**，防止跨 LIFO `defer` 或内层块 `defer` 造成 Use-After-Move，见 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context) 与 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move)）；
  - 同一词法块内先声明的绑定在寿命上严格长于后声明的绑定（与 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime) 一致）。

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
  - 禁止显式标注 `#[override]` 或 `#[final]`，禁止调用 `super.__deinit__()`（基类析构由析构链自动调用）；
  - **可见性**：`__deinit__` 忽略模块 `private` 封装边界，在类型可被销毁的所有可见作用域内均可隐式与显式触发；
  - **显式析构调用 `place.__deinit__() -> void`（严禁自动解引用）**：
    - 允许对任意具体类型或可变存在类型（`&Interface` / `*Interface` 解引用）的非 `#[packed]` `MutablePlace` 显式调用 `place.__deinit__()`：对 `class` 走虚析构链、对 `&Interface` / `(*ifacePtr)` 走虚表 `drop_in_place` 槽、对聚合/RAII 类型走完整析构链、对平凡可析构类型（含标量、**裸指针**、`enum`、`union`）为空操作；
    - **禁止自动解引用**：`.__deinit__()` **从不**对原生指针 `*T` 或实现 `__deref__` 的智能指针执行自动解引用——对 `p: *File` 写 `p.__deinit__()` 是平凡裸指针空操作，销毁指针所指对象必须显式写作 **`(*p).__deinit__()`**（防止泛型 `slot.__deinit__()` 在 `T = *File` 时误销毁外部对象）；
    - 显式调用仅执行析构而不释放内存，且不取消局部变量离开词法块时的自动析构（未用 Placement `new[&x]` 重建或重复析构在运行期属 UB、在 `comptime` 报编译错误）。
- **单对象确定性销毁顺序（含 `class` 虚析构）**：
  - **`class` 隐式虚析构**：每个 `class` 的虚表均包含析构槽位（未手写 `__deinit__` 而基类或字段需析构时自动合成），`delete basePtr` 与 `(*basePtr).__deinit__()` 均动态派发至最派生类析构入口；
  - 销毁单个 `struct` 或 `class` 固定按三步执行：
    1. 执行本级 `__deinit__` 函数体（若有）；
    2. 按实例字段声明逆序销毁所有非平凡可析构的本级实例字段；
    3. 若为派生 `class`，先将对象虚表指针回退至直接基类虚表（与 [`init-definite`](#init-definite) 构造期就绪切换严格对称），再递归调用直接基类析构流程。
- **内置复合与拥有类型销毁规则**：
  - **`array[T, N]`**：按元素下标**逆序**（`N - 1` 至 `0`）销毁所有非平凡可析构元素；
  - **`tuple[T0, ..., Tk]`**：按分量位置**逆序**（`k` 至 `0`）销毁所有非平凡可析构分量；
  - **`?T`**：运行期仅当非空时销毁内层 `T` 值；
  - **`delete` 触发的堆对象销毁**：`delete p` 对 `*Base` 走虚析构、对 `*Interface` 走虚表内嵌 `delete_thunk`（显式 `(*p).__deinit__()` 仅走 `drop_in_place` 不释放内存）、对具体 `*T` 走 `T` 析构链，并归还统一进程堆分配器；
  - **`string`**：释放运行期独占堆缓冲（`.rodata` 静态串为空操作）；
  - **默认 Ink ABI `func(...) -> R`**：当 `env_ptr != null` 时调用环境析构桩逆序销毁捕获成员并释放堆环境内存块；
  - **匿名捕获闭包**：按捕获列表声明逆序销毁所有非平凡可析构的按值/移动捕获成员。

### drop-defer-control

**`defer` 控制流逃逸与局部函数非捕获边界** `[DONE]`

- 禁止 `return`、`break`、`continue` 以及 `comptime break`、`comptime continue` 逃逸出 `defer` 块；嵌套在 `defer { ... }` 内的内层 `defer` 归属该外层 `defer` 的 `Block`，在该 `defer` 块退出时 LIFO 执行。
- 文法层已将 `DeferStmt` 限定于语句列表槽位 `Stmt`（`Block` / `${ ... }`）。
- 禁止 `break`、`continue`、`comptime break`、`comptime continue` 或 `return` 跨越局部函数或 Lambda 边界跳出外层块。
- **局部函数禁止捕获**：词法块内声明的局部函数（`LocalFuncDecl`，含局部泛型函数）**严格禁止捕获外层运行期局部变量**（仅允许访问外层 `comptime const`、外层模板参数及模块作用域符号）；需捕获外层局部状态时统一使用显式 `lambda[...]` 闭包。

---

## 4. 闭包（`lambda`）静态类型、RAII 函数值表示、捕获与类型推导

### closure-type-anon

**匿名闭包的类型、显式捕获与静态分派** `[DONE]`

- 省略 `CaptureList` 等价于空捕获 `lambda[]`（捕获列表内多项初始化表达式按源码**从左到右**依次在外层旧作用域求值）。禁止隐式捕获外层运行期局部变量。
- 每处 `lambda` 表达式生成唯一、不可拼写的匿名闭包值类型：
  - 内存布局只包含捕获槽位（0 长度参数包捕获占 0 槽位），无捕获时大小为零；捕获了非平凡可析构值时自动合成确定性 `__deinit__`（按捕获声明与包展开逆序销毁）并默认禁止隐式拷贝；
  - 直接由 `var f = lambda...` 推导或传入泛型 `template[F: type]` 时保留匿名类型、栈上静态分派；不同 `lambda` 匿名类型互异，需统一存储时显式标注 `func(...) -> R`。
- **编译期闭包 `comptime lambda`**：
  - 带 `comptime` 前缀的 `comptime lambda[...](...) -> ...` 生成的匿名闭包类型为**纯编译期类型（`IsComptimeOnly = true`，见 [`ct-only-types`](08-comptime-and-metaprog.md#ct-only-types)）**，**仅限在 `comptime` 求值上下文内构造与调用**（含立即调用 IIFE 及作为泛型 `template[F: type] comptime func` 的高阶回调实参）；
  - 允许形参、返回类型与捕获列表合法持有 `type`、`Code[Kind]`、`TypeInfo` 等 `IsComptimeOnly` 类型；禁止标注非 Ink `#[abi(...)]`，禁止转换/擦除为运行期 `func(...) -> R`；位于普通运行期函数体内时，禁止捕获外层运行期局部变量（仅可捕获外层 `comptime const` / `comptime var` 值快照或位于 `comptime func` / `comptime { ... }` 解释帧内的局部绑定）。

### closure-fn-value

**RAII 函数值表示与隐式类型擦除** `[DONE]`

与隐式转换白名单 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable) 严格对应：

- **默认 Ink ABI 的 `func(...) -> R`**：
  - 运行期表示为 **RAII 独占拥有型双槽胖指针 `{fn_ptr, env_ptr}`**（槽位宽度与对齐见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)），兼作可存储的通用运行期回调类型，并直接支持 AOT 与 InkVM 跨层无损传递（[`ffi-aot-vm-boundary`](09-layout-and-ffi.md#ffi-aot-vm-boundary)）；
  - **RAII 移动语义与借用调用**：因为 `env_ptr` 可能独占拥有堆分配的闭包环境（含不可拷贝的 RAII 捕获如 `File` / 智能指针），默认 Ink ABI `func(...) -> R` 恒为**带 `__deinit__` 的不可隐式拷贝 RAII 类型**（通过 `move(f)` 转移所有权，或经 `&const` / `&` 借用传递；直接调用 `f(args...)` 仅只读借用函数值本身，**不消费 `f`**，可重复调用任意次）；
  - 有捕获时（含按值/移动捕获及按引用捕获）将匿名闭包对象独占分配至堆形成 `env_ptr` 并绑定调用与析构适配桩；无捕获 `lambda`（**含实例化后捕获包长度为 0 的零槽闭包**）、自由函数、`static` 方法与局部函数的 `env_ptr == null`，零堆分配、`__deinit__` 空操作；
  - 若擦除至 `func(...) -> R` 的闭包携带局部引用/切片/裸指针，在目标寿命结束后调用属 UB（[`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）。
- **非 Ink `#[abi(...)]` 函数类型（如 `#[abi("C")] func(...) -> R`）**：
  - 运行期表示为单槽纯裸函数指针 `fn_ptr`（`unmanaged` 且平凡可拷贝）；
  - 仅接受签名与 ABI 兼容的自由函数、`static` 方法、局部函数或 0 捕获槽位 `lambda`（含 `lambda[]`、省略捕获列表，以及实例化后捕获包长度为 0 的 `lambda[args...]`），禁止任何非空外部捕获。

### closure-capture-value

**按值 / 移动捕获、体内只读性与 RAII 堆擦除** `[DONE]`

- **按值捕获 `[x]`、移动捕获 `[x = move(y)]` 与参数包按值 / 移动捕获 `[args...]` / `[xs = move(args)...]` / `[xs = forward(args)...]`**：将值按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 拷贝或按 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move)（含 `OwnedRvalue` `forward` 形参经 `forward(...)` 移出）搬移存入匿名闭包对象中，且**在闭包函数体内为只读 `ConstPlace`**（按 [`place-const-value`](03-memory-and-ownership.md#place-const-value) 深度只读；禁止同一 `CaptureList` 出现重复捕获名；支持 `DeclName` 动态符号捕获 `[$#(name) = expr]` / `[$#(name)]`）：
  - 支持隐式拷贝的值类型（标量、平凡 `struct` / `class`、`enum`、`union`、`string`、原生指针等）可直接 `[x]` 或 `[args...]` 按值拷贝捕获，亦可用 `[x = move(x)]` 或 `[xs = move(args)...]` 显式移动避免拷贝；
  - 不可隐式拷贝的可移动 RAII 类型（如 `File`、`UniquePtr[T]`、带捕获 `func(...) -> R`）须显式使用移动捕获 `[f = move(file)]` / `[fs = move(args)...]`；[`IsNonMovable`](03-memory-and-ownership.md#mem-raii-move) 类型禁止按移动捕获，仅当该类型显式实现 `__copy__` 时允许按值拷贝捕获（且捕获后该匿名闭包自身传染为 `IsNonMovable`，禁止擦除至运行期 `func(...) -> R`）；否则须改用 `[&x]` / `[&const x]` 引用捕获或移动 `*T` / `UniquePtr[T]` 句柄；
  - **`[self]` 按值捕获**：允许在 `struct` / `enum` / `union` / `#[final] class` 的实例方法中写作 `[self]`（按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 拷贝 `self`；按值 `self` 方法中亦支持 `[s = move(self)]` 移动）；**禁止**在非 `#[final] class` 的 `&self` / `&const self` 方法或 `interface` 默认方法中使用 `[self]`（防止对象切片或拷贝无尺寸接口）；
  - **参数包捕获展开规则**：省略 `= Expr` 的 `[args...]` 要求 `args` 为外层可见的值参数包（形参包、模板值参数包或外层闭包的已捕获值包），将其全部元素逐项按值拷贝捕获并仍以 `args` 绑定为闭包内值包；带 `= Expr` 的 `[xs = Expr...]` 要求 `Expr` 内包含至少一个外层参数包（多包按 [`gen-packs-and-value-params`](07-generics.md#gen-packs-and-value-params) 同步 lockstep 展开），逐项求值后以 `xs` 绑定为闭包内只读值包（`ConstPlace`，长度可为 `0`，支持 `packLen(xs)`、`xs...[i]`、`callee(xs...)` 与语句级 `comptime for` 路径 B）。
- **RAII 堆擦除与寿命边界**：
  - 按值 / 移动捕获（含参数包捕获）的匿名闭包均可擦除装箱为独占堆管理的 Ink `func(...) -> R`（`__deinit__` 确定性逆序析构全部捕获成员并释放堆环境）；
  - 若按值捕获了原生指针、切片或含引用字段的对象，闭包不延长其所指底层目标的寿命，目标销毁后继续调用属 UB（见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）。

### closure-capture-ref

**按引用捕获（无外层变量堆提升）** `[DONE]`

按引用捕获**不做外层变量的隐式堆提升**，仅在匿名闭包对象中保存外层变量槽的内存地址（保证泛型零特例、同步回调零额外堆分配且不侵入外层栈帧）：

- **可借用来源、只读性传播、参数包引用捕获与 `self` 捕获约束**：
  - `[&y]` / `[&x = expr]` 与参数包形式 `[&args...]` / `[&xs = expr...]`：每个被捕获目标（参数包按展开后的每一项）都必须是 `MutablePlace`（禁止 `const` 值绑定、只读字段、临时右值 `Rvalue` 及 `#[packed]` 字段及其内联嵌套成员，并遵守 [`call-param-ref`](#call-param-ref) 规则），闭包体内按 `MutablePlace`（参数包各下标 `xs...[i]` 亦为 `MutablePlace`）访问；
  - **`[&const y]` / `[&const x = expr]` / `[&const args...]` / `[&const xs = expr...]`**：每个被捕获目标须为 `MutablePlace` 或 `ConstPlace`（禁止 `Rvalue` 与 `#[packed]` 未对齐地点；支持模板值参数包 `Ns` 按只读常量捕获），闭包体内按 `ConstPlace` 传播深度只读性；
  - **`self` 引用捕获**：`&const self` 方法禁止 `[&self]`；`&self` 与按值 `self` 方法允许 `[&self]` 或 `[&const self]`；`self` 禁止带 `'...'` 后缀。
- **擦除与悬垂责任边界**：
  - 含 `[&]` / `[&const]` 捕获的匿名闭包既可直接留在栈上调用或传给泛型模板，也允许擦除为 `func(...) -> R`（堆环境中保存指向外层变量槽的地址）；
  - 按引用捕获不延长被捕获变量的寿命，在被捕获变量离开作用域或销毁后继续调用该闭包属未定义行为（UB，见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）；需要跨作用域持有独立状态时，可通过 `new` 堆对象指针或按移动捕获拥有型句柄管理生命周期。

### closure-type-inference

**Lambda 省略参数类型、立即调用与多返回路径类型统一** `[DONE]`

`lambda` 始终生成唯一、单态的匿名闭包值类型（[`closure-type-anon`](#closure-type-anon)），遵循全语言**局部双向类型检查**模型——不为省略类型参数生成泛型模板调用运算符，亦不做跨语句延迟 Hindley-Milner 统一（与空集合字面量 `[]` / `[:]` 和孤立 `null` 一致，每处 `lambda` 须在当前表达式检查完成时确定全部形参类型与返回类型）：

- **省略参数类型与渐进标注边界**：
  - **支持逐参数渐进省略**：同一 `LambdaParamList` 内允许部分形参显式标注 `: Type`、其余形参省略 `: Type`（如 `lambda(x: i32, y) => x + y`）；若显式写出 `: T` 且存在上下文期望形参类型 `P`，要求 `T == P` 精确匹配（严格不变）。
  - **引用修饰不隐式推导**：省略 `: Type` 仅省略底层类型，**不得省略 `&` 或 `&const`**；当上下文期望函数类型在对应形参位置声明为 `&P` 或 `&const P` 时，省略类型的 `lambda` 形参必须显式写出相同的 `RefModifier`（如 `lambda(&x) { x += 1; }`、`lambda(&const x) => x`），或显式写出完整类型（`lambda(x: &i32) { x += 1; }`），否则视为签名不匹配（防止静默改变按值拷贝与按引用写回语义，对齐 [`call-param-ref`](#call-param-ref)）。
  - **默认值与擦除边界**：省略 `: Type` 时允许保留 `= Expr`（注意按 [`call-param-ref`](#call-param-ref)，可变引用形参 `&x` 禁止声明默认值，故 `lambda(&x = y)` 报错；`lambda(&const x = 1)` 合法并推导为 `&const i64`）；带默认值形参的闭包擦除至 `FuncType` 时按完整形参个数与签名匹配。初始化捕获 `[x = expr]` 独立定型。
- **省略参数类型的 4 类合法推导来源**（其余无上下文未标注形参直接报编译错误）：
  1. **直接上下文期望函数类型下推**：处于期望类型为 `func(P1, ...) -> R`、`#[abi(...)] func(...) -> R` 或剥离单层可空后的 `?func(...)` 位置时（变量初始化、赋值、显式返回、实参、元组/集合字面量、`new FuncType(...)`、`cast[TargetFn](...)`、`IfExpr`、括号分组与 `cb orelse (lambda...)`），在校验形参个数与引用类别后填入 `Pi`；
  2. **泛型调用两阶段实参推导**：先由显式 `[...]`、`self` 与非未标注 `lambda` 实参推导可确定的模板参数并代入期望 `FuncType`，若被省略形参均已具体确定则下推检查 `lambda` 体并反推剩余模板参数（如返回类型 `U`）；裸模板形参 `f: F` 不做反推，直接报错；
  3. **重载调用点的唯一一致期望形参类型（保守策略）**：过滤初步候选后，仅当全部保留候选对每个被省略形参给出**完全一致的具体形参类型**时下推该形参类型（仅当全部保留候选同时给出完全一致的具体期望返回类型时，才一并下推期望返回类型；若各候选返回类型不同，则不向 `lambda` 体下推返回类型，改由体自身正向推导后再参与排名）；参数类型冲突时直接报错，不做试探检查；
  4. **无上下文但自带默认值的形参**：按局部 `var x = expr;` 规则从 `expr` 定型（`lambda(&const x = 1)` 推导为 `&const i64`）。
- **立即调用 Lambda（IIFE，如 `(lambda(x) => x + 1)(5)`）**：
  - 剥离括号后 `callee` 为 `LambdaExpr` 时在栈帧直接执行（零装箱）；
  - 省略 `: Type` 的形参：仅绑定 `arg` 时由 `arg` 正向定型；仅回退默认值 `defExpr` 时由 `defExpr` 定型；同时存在 `arg` 与 `defExpr` 时按 [`branch-result-type`](05-expressions-and-flow.md#branch-result-type) 规则统一定型（未定型数字优先贴合唯一具体类型、支持 `T` 与 `null` 合并为 `?T`，不兼容则报错）；
  - 存在外层期望结果类型 `E` 且未标注 `-> ReturnType` 时下推 `E`（但标注 `#[noreturn]` 的 `lambda` 强制推导 `-> void`，见 [`flow-noreturn`](05-expressions-and-flow.md#flow-noreturn)）。
- **返回类型推导与多个返回路径的类型统一**：
  - **显式标注 `-> R`**：按普通 `func` 规则检查（擦除至期望 `FuncType` 时要求 `R == E` 严格一致）。
  - **省略 `-> Type` 且存在具体期望返回类型 `E`**：按 `E` 下推检查（标注 `#[noreturn]` 时优先强制 `void`；`E == void` 时箭头体禁止静默丢弃非 `void` 表达式）。
  - **省略 `-> Type` 且无具体期望返回类型**：
    - **引用衰减**：省略 `-> Type` 推导返回类型时，与局部变量无标注推导一致（[`place-const-ref-view`](03-memory-and-ownership.md#place-const-ref-view)），对左值或 `&T`/`&const T` 表达式一律衰减为按值返回 `T`（需返回引用时须显式标注 `-> &T` / `-> &const T`）；
    - **单表达式箭头体 `=> expr`**：推导为衰减后的 `expr` 静态类型（`void` 推导为 `void`，未定型数字按 `i64`/`f64` 定型）；
    - **代码块体 `Block`**：收集本 `lambda` 体展开后全部 `return` 语句：
      1. 无 `return` 或全为 `void` 返回 → 推导为 `void`；
      2. 禁止 `void` 与非 `void` 混用；
      3. 存在非 `void` `return` 时所有可达路径须以 `return` 或静态不可落出语句终止；
      4. 多条非 `void` `return` 按 [`branch-result-type`](05-expressions-and-flow.md#branch-result-type) 四条规则统一（特别地，当唯一非 `null` 类型本身已是 `?U` 时，`{?U, null}` 保持为 `?U`，不额外套层为 `??U`）。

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

    // 4. 多返回路径统一（对齐 branch-result-type）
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
