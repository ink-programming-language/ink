# 04. 参数传递、重载决议、对象生命周期与闭包 `[DONE]`

本册定义函数调用参数传递模式（按值 `T` / `&T` / `&const T` / 模板 `forward` 转发模式与 `forward(expr)` 原语）、调用点重载决议、复合类型构造与确定性初始化、RAII 确定性析构（`__deinit__`）与 `defer` 的统一 LIFO 执行顺序，以及 `lambda` 闭包的匿名静态类型、RAII 函数值表示、捕获规则与类型推导。

- **前置参考**：[01-basic-concepts.md](01-basic-concepts.md)（声明期重载共存维度）、[02-types-and-conversions.md](02-types-and-conversions.md)（隐式转换白名单）、[03-memory-and-ownership.md](03-memory-and-ownership.md)（地点分类、`new`/`delete`、RAII 拷贝/移动与寿命契约）、[07-generics.md](07-generics.md)（泛型实参推导与两阶段模板检查）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`Argument`、`Param`、`ParamCore`、`ForwardExpr`、`FuncDecl`、`DeferStmt`、`LambdaExpr`、`FuncType`）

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

Ink 不引入一等右值引用类型 `&&`、引用折叠、`xvalue` 值类别或 `__move__` 协议；泛型原地构造（如 `emplaceBack`、`makeUnique`）与通用转发包装器（如 `invoke`、`timedCall`）统一通过**仅限模板形参的 `forward` 传递模式**与 **`forward(expr)` 原语**实现，与破坏性移动 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move) 无缝衔接：

- **声明边界（非一等类型，仅限自带 `TemplateHeader` 的函数 / 方法）**：
  - `forward` 仅为 `ParamCore` 上的模板形参传递修饰符（`forward x: T`、`forward args: Ts...`），**不是一等类型**——禁止出现在局部变量、字段、返回值、`FuncType`、`LambdaExpr` 或 `self` 接收者位置，且不参与重载区分（禁止仅靠 `forward` 与普通 `T` / `&T` / `&const T` 区分两个模板重载，见 [`basic-overload-excluded`](01-basic-concepts.md#basic-overload-excluded)）；
  - 仅允许出现在**自身带有 `TemplateHeader`** 的函数或方法声明中（含顶层模板函数、复合类型与 `extend` 的模板 `static` / 实例方法、模板 `__init__`、模板 `__call__`、模板 `LocalFuncDecl` 及模板 `comptime func`）；**禁止**用于非模板函数 / 方法、`class` 虚方法、`interface` 方法、`AttributeDecl`、`DecoratorDecl`（即便带有 `TemplateHeader`）、非 Ink `#[abi(...)]` 函数以及 `#[linkImport]` / `#[linkExport]` / `#[init]` 声明；
  - `forward` 形参在文法层禁止声明默认值 `= Expr`，在语义层禁止顶层引用类型标注（如 `forward x: &T`、`forward x: &const T`、`forward args: &Ts...` 均直接报编译错误；通过显式 `[...]` 向 `forward` 形参类型位代入 `&U` / `&const U` 同样直接报编译错误）。
- **模板推导与三态物理传递特化（`MutRef` / `ConstRef` / `OwnedRvalue`）**：
  - 模板实参推导时剥离 `forward` 修饰，模板类型参数 `T` / `Ts` **一律推导为纯净的非引用值类型**（绝不污染为 `&U` / `&const U`，见 [`gen-deduction`](07-generics.md#gen-deduction)）；
  - 在调用点实例化模板时，设该 `forward` 形参代入后的非引用值类型为 `P`，编译器依据实参地点分类（[`place-category`](03-memory-and-ownership.md#place-category)）与匹配方式，为每个 `forward` 形参（以及 `forward args: Ts...` 参数包的每个独立元素位置 `i`）分配独立的物理传递模式，并将其纳入该模板单态化实例键（见 [`gen-two-phase`](07-generics.md#gen-two-phase)）：
    1. **`MutRef`（底层物理形参 `&P`）**：实参为非 `#[packed]` 的 `MutablePlace` 且满足 [`call-param-ref`](#call-param-ref)（`ArgTy == P`，或 `Derived -> &Base` / `Impl -> &Interface` 零拷贝可变借用）；函数体内直接访问 `x` 与 `forward(x)` 均为 `MutablePlace`；
    2. **`ConstRef`（底层物理形参 `&const P`）**：实参为非 `#[packed]` 的 `ConstPlace` 且满足 [`call-param-const-ref`](#call-param-const-ref) 零拷贝直绑（`ArgTy == P`，或 `Derived -> &const Base` / `Impl -> &const Interface`）；函数体内直接访问 `x` 与 `forward(x)` 均为 `ConstPlace`；
    3. **`OwnedRvalue`（底层物理形参按值拥有槽 `P`）**：实参为 `Rvalue`（含调用点显式 `move(v)` 与临时值），或需经 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 白名单隐式转换物化出临时 `P`（如未定型数字定型、`T -> ?T`、数组转切片、闭包擦除等）；函数体内**直接（裸）访问 `x` 为只读 `ConstPlace`**（允许按 `&const P` 只读观察或按值拷贝，禁止直接绑定 `&P` 或重赋值，与直接对临时右值调用保持一致），同时作为本函数帧的按值拥有形参槽接入 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move) 与 [`drop-order`](#drop-order)——若在返回前未被 `forward(x)` 移出（或仅在部分分支移出），离开函数时自动借 `DropFlag` 确定性调用 `__deinit__`（注意：若 `P` 属于 [`IsNonMovable`](03-memory-and-ownership.md#mem-raii-move)，则无法对已落位形参槽 `x` 执行破坏性 `move`，故 `forward(x)` 在 `OwnedRvalue` 分支报错；转发构造 `IsNonMovable` 应传递其构造实参至 `new T(forward(args)...)` / `new[slot] T(forward(args)...)`）；
  - **禁止直接传入未对齐 `#[packed]` 左值**：与 [`call-param-ref`](#call-param-ref) / [`call-param-const-ref`](#call-param-const-ref) 一致，禁止将 `#[packed]` 字段及其内联嵌套成员的左值直接传入 `forward` 形参（须先在调用点按值拷贝为临时值或局部变量）。
- **`forward(expr)` 原语表达式（`ForwardExpr`）与静态移出安全**：
  - **合法操作数边界**：`forward(expr)` 仅接受当前直接封闭模板函数 / 方法自身的：① 单个 `forward` 形参名 `x`；② 处于参数 / 元组 / 数组 / 闭包捕获等包展开上下文 `...` 内的 `forward` 形参包名 `args`（如 `callee(forward(args)...)`、`new[slot] T(forward(args)...)`、`lambda[xs = forward(args)...]()`，按位置逐项独立展开）；③ `forward` 形参包下标 `args...[i]`（按第 `i` 项独立特化并独立跟踪移出状态）。禁止对普通变量、非 `forward` 形参、`self`、成员字段（如 `forward(x.field)`）、一般表达式（如 `forward(a + b)`）或跨 `LambdaExpr` / `LocalFuncDecl` 边界的外层 `forward` 形参调用 `forward(...)`（`LambdaExpr` 的 `CaptureList` 在外层作用域求值，故 `[xs = forward(args)...]` 合法）；
  - **按模式展开与防二次移动**：在实例化体中，`forward(x)` 对 `MutRef` 展开为 `x`（`MutablePlace`）、对 `ConstRef` 展开为 `x`（`ConstPlace`）、对 `OwnedRvalue` 展开为破坏性 **`move(x)`**（`Rvalue`，将 `x` 静态标记为已移出，后续任何读取、借用、再次 `forward(x)` 或与活跃 `defer` 的冲突均按 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move) 与 [`drop-order`](#drop-order) 在编译期直接报错）；
  - **多层透传与不求值上下文**：当 `forward(x)` / `forward(args)...` 继续传入下一层模板函数的 `forward` 形参时，3 种地点分类（`MutablePlace` / `ConstPlace` / `Rvalue`）无损逐层传递；当 `forward(x)` / `forward(args)...` 位于 [`ct-typeof`](08-comptime-and-metaprog.md#ct-typeof) 等**不求值的值位**（如返回类型位 `-> (typeof(f(forward(args)...)))`）时，仅执行静态重载决议与类型提取，**不消费** `OwnedRvalue` 形参，亦不标记其为已移出。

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

- 在无 GC 的 C++ 风格值/内联 RAII 模型下，`struct` 与 `class` 统一遵守相同的 `self` 接收者规则（对应 BNF `RefModifier? 'self'`，与 [`place-const-value`](03-memory-and-ownership.md#place-const-value) 一致）：
  - **`&self`**：原地可变引用接收者（等价于 `&Self`，要求调用方持有 `MutablePlace`，如 `var` 绑定或 `*T` 指针自动解引用）；修改字段直接作用于原对象；
  - **`&const self`**：只读零拷贝引用接收者（等价于 `&const Self`，接受 `MutablePlace`、`ConstPlace` 或 `Rvalue`；方法体内 `self` 深度只读）；
  - **按值 `self`**：按值接收对象（拷贝或显式 `move(obj)` 消费接收者所有权）；
- **`class` 实例方法与协议方法 `self` 约束**：
  - 非 `#[final]` 的可继承 `class` 的所有实例方法（含 `public` 虚方法与 `private` 非虚方法）**必须使用 `&self` 或 `&const self`**，按值接收者 `self` 仅允许声明在 `#[final] class`（及 `struct` / `enum` / `union`）上，防止经基类或派生类调用时触发对象切片（与 [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch) 保持一致）；
  - `struct` 与 `class` 的构造器 `__init__` 与析构器 `__deinit__` 均**强制使用 `&self`**；拷贝协议 `__copy__` 均**强制使用 `&const self`**。

---

## 2. 调用点重载决议

声明期允许哪些重载共存由 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 与 [`basic-overload-excluded`](01-basic-concepts.md#basic-overload-excluded) 规定；在调用点选出唯一最佳候选依次经过**候选筛选 → 转换分级与支配比较 → 决胜与歧义诊断**三步。

### call-overload-viable

**候选收集与可行性筛选（Viable Candidates）** `[DONE]`

1. **收集候选**：收集当前调用点可见的全部同名候选（函数重载、基类与派生类成员方法，以及当前作用域可见的纯 `extend` 扩展方法，参见 [`extend-methods`](06-oop-and-interfaces.md#extend-methods)；当采用类型限定直接调用 `Type.method(a1, ...)` 时，同时合并 `Type` 视图下可见的 `static` 候选与将第 1 个位置实参绑定为 `self` 接收者的实例方法候选，见 [`class-super-dispatch`](06-oop-and-interfaces.md#class-super-dispatch)）；基类与派生类方法、类型主定义与 `extend` 同名方法**合并进入同一候选集**参与重载决议（不按继承层静默遮蔽不同签名的基类重载；派生类覆写同签名基类虚方法合并为单一候选，覆写签名逐项一致要求见 [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch)；同一类型主定义实现多个接口时的同名方法合并与冲突规则见 [`iface-disambig`](06-oop-and-interfaces.md#iface-disambig)）。
2. **形参绑定、位置/命名序与默认值补全**：
   - 所有位置实参必须位于命名实参之前（命名实参后禁止再出现位置实参），同一形参禁止重复绑定；
   - 默认实参表达式在**被调函数定义作用域**中解析，并在**每次调用点**于未传入该实参时按需重新求值（默认实参表达式禁止引用同签名其他形参或 `self`；`struct` 合成成员构造器中纳入形参的带默认值 `var` 字段同样按本条规则作为形参默认值求值，见 [`init-default-synth`](#init-default-synth)）；对 `class` 虚方法调用，默认实参统一继承并取自首次引入该虚方法的基类声明并在该基类定义作用域中解析（`#[override]` 覆写方法与 `interface` 方法声明均禁止书写默认值 `= Expr`，见 [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch) 与 [`iface-class-ref-self`](06-oop-and-interfaces.md#iface-class-ref-self)）；
   - 按位置实参、命名实参标签、默认值与参数包规则校验参数个数与标签匹配，不匹配者淘汰。
3. **泛型推导、未标注 Lambda 推导与 `where` 布尔断言校验**：对泛型模板候选，代入显式 `[...]` 实参或按 [`gen-deduction`](07-generics.md#gen-deduction) 自动推导缺失实参（含省略形参类型 `lambda` 实参时的两阶段推导与重载集唯一一致期望形参类型规则，见 [`closure-type-inference`](#closure-type-inference)——不按多候选逐一试探检查 `lambda` 体），并代入该调用点具体实参求值 `where` 布尔断言列表；推导失败或断言为 `false` 者淘汰。
4. **单实参传递可行性**：
   - `&T` 形参要求实参为 `MutablePlace` 且满足 [`call-param-ref`](#call-param-ref)（精确匹配，或多态 `Derived -> &Base` / `T -> &Interface` 借用）；
   - 按值形参与 `&const T` 形参要求实参满足精确匹配、零拷贝直绑（[`call-param-const-ref`](#call-param-const-ref)）或命中 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 隐式转换白名单；
   - `forward` 模板转发形参禁止接受未对齐 `#[packed]` 左值，其余实参按 [`call-param-forward`](#call-param-forward) 分别以 `MutRef`（满足 `call-param-ref`）、`ConstRef`（满足 `call-param-const-ref` 零拷贝直绑）或 `OwnedRvalue`（`Rvalue` 精确匹配或命中 `conv-implicit`）判定可行性；
   - 若候选为带裸 `'...'` 的 C ABI 变参函数，固定形参之后的可变实参仅允许位置实参并按 [`ffi-c-variadic`](09-layout-and-ffi.md#ffi-c-variadic) 执行 FFI 安全性校验与 C 变参默认参数提升；
   - 任一实参不满足则淘汰该候选；若可行候选集为空，报无匹配重载错误。

### call-overload-ranking

**单实参匹配分级与多参数支配关系** `[DONE]`

- **单实参匹配优先级（由高到低，对应 [`conv-implicit-composition`](02-types-and-conversions.md#conv-implicit-composition) 两段式转换模型）**：
  1. **精确匹配（Exact Match）**：0 步转换，`ArgTy == BaseParamTy`（包括按值 `T`、`MutablePlace` 绑定 `&T` / `&self`、`ConstPlace` / `Rvalue` 绑定 `&const T` / `&const self`，以及 `forward` 形参在 `ArgTy == BaseParamTy` 时的 `MutRef` / `ConstRef` / `OwnedRvalue` 零转换直绑；注意：`MutablePlace` 或 `&T` 绑定至 `&const T` / `&const self` 时涉及只读退化，归入第 3 级而非第 1 级，从而保证实例方法 `&self` 与 `&const self` 重载在 `MutablePlace` 接收者上优先选择 `&self`、在 `ConstPlace` / `Rvalue` 上选择 `&const self`）；
  2. **纯字面量定型（Literal Typing）**：仅执行阶段 1 的未定型数字表达式定型（[`conv-implicit-literal`](02-types-and-conversions.md#conv-implicit-literal)，含字面量与纯 `comptime_int` / `comptime_float` 运算），不叠加可空包装（如 `1 → i32`、`1 + 2 → i32`）；
  3. **单步白名单隐式转换（Single-Step Implicit Conversion）**：仅执行 1 步非字面量隐式转换——阶段 1 非字面量核心转换（[`conv-implicit-polymorphic`](02-types-and-conversions.md#conv-implicit-polymorphic)、[`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr) 或 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable)），或阶段 2 单步可空转换（[`conv-implicit-nullable`](02-types-and-conversions.md#conv-implicit-nullable)，含 `T → ?T` 与 `null → ?T`）；
  4. **两段式组合隐式转换（Composed Implicit Conversion）**：按 [`conv-implicit-composition`](02-types-and-conversions.md#conv-implicit-composition) 依次执行阶段 1 核心转换（[`conv-implicit-literal`](02-types-and-conversions.md#conv-implicit-literal)、[`conv-implicit-polymorphic`](02-types-and-conversions.md#conv-implicit-polymorphic)、[`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr) 或 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable)）+ 阶段 2 单层可空包装（`T → ?T`），共 2 步（如 `1 → ?i32`、`1 + 2 → ?i32`、`*Derived → ?*Base`、`*i32 → ?*const i32`）。
- **同级不做子排序（简洁确定原则）**：第 2 级、第 3 级与第 4 级内部**一律不引入细粒度子排序**——不按继承距离、不按 `mut_slice` vs `slice`、不按 `T -> ?T` 与多态转换的先后、也不在未定型数字表达式同时匹配多个具体数值重载（如 `f(i32)` 与 `f(i64)` 收到 `f(1)`）时偏向 `i64`/`f64`；同级冲突统一直接报重载歧义错误，由调用方通过显式 `cast[T](...)` 或命名参数消歧。
- **多参数逐位支配（Pairwise Dominance）**：候选 `A` 在匹配等级上优于候选 `B`，当且仅当对每个实参位置 `A` 均**不劣于** `B`，且至少存在一个实参位置 `A` **严格优于** `B`。

```ink
func f(x: i32) -> void {}
func f(x: ?i32) -> void {}

func g(x: *Base) -> void {}
func g(x: ?*Base) -> void {}

func h(x: ?*Derived) -> void {}
func h(x: ?*Base) -> void {}

func k(x: *const i32) -> void {}
func k(x: ?*const i32) -> void {}

func demo() -> void {
    var v: i32 = 1;
    var d = Derived();
    f(v);                      // OK: f(x: i32)（1 级精确匹配）优于 f(x: ?i32)（3 级单步可空包装）
    f(1);                      // OK: f(x: i32)（2 级纯字面量定型）优于 f(x: ?i32)（4 级两段式组合）
    g(&d);                     // OK: g(x: *Base)（3 级单步多态）优于 g(x: ?*Base)（4 级两段式组合）
    h(&d);                     // OK: h(x: ?*Derived)（3 级单步可空包装）优于 h(x: ?*Base)（4 级两段式组合）
    k(&v);                     // OK: k(x: *const i32)（3 级单步只读退化）优于 k(x: ?*const i32)（4 级两段式组合）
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
- **`class`**：若所有本级实例字段均有默认值，且直接基类存在可访问的无参 `__init__`，则自动合成无参 `func __init__(&self) -> void`，其可见性取**类自身可见性与直接基类无参 `__init__` 可见性中的较窄者**（无基类时与类自身可见性相同）；否则必须显式定义 `__init__`（含无默认值 `&T` / `&const T` 引用字段的 `class` 须显式定义 `__init__` 完成绑定）。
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

`__init__` 按首条可执行语句是否委托 `self(...)` 划分为**委托构造器**与**指定构造器**两条严格路径，保证基类先于派生类、且每个实例字段的行内默认值在一次对象构造中**至多执行一次**：

- **委托构造器（首条可执行语句为 `self(...)`）**：
  1. `self(...)` 必须位于函数体的**首条可执行语句**，禁止与 `super(...)` 共存；`self(...)` 实参求值期间禁止访问 `self` 或 `super`；编译器静态禁止直接或间接的 `self(...)` 委托环；
  2. **跳过本级实例字段的行内默认值初始化**（全部字段初始化交由目标指定构造器执行一次，避免副作用重复执行与 `const` 字段二次写入）；
  3. `self(...)` 返回时，基类与本级全部实例字段均已确定性初始化完毕；后续语句可自由访问 `self` 与修改 `var` 字段，但**禁止对任何 `const` 实例字段（无论有无行内默认值）赋值**。
- **指定构造器（非 `self(...)` 委托）**：
  1. **基类构造（仅派生 `class`）**：若显式调用 `super(...)`，必须位于函数体的**首条可执行语句**；若省略 `super(...)`，编译器自动在体首隐式插入基类无参 `super()`（若直接基类无可用的无参 `__init__` 则直接报编译错误）；`super(...)` 实参求值期间禁止访问 `self` 或 `super`；
  2. **本级实例字段行内默认值**：派生 `class` 在 `super(...)` 返回之后、执行本级剩余函数体之前按字段声明顺序初始化；`struct` 与无基类 `class` 在进入本级函数体之前按字段声明顺序初始化（此时基类字段均已就绪，行内默认值表达式可安全读取基类状态，但禁止经 `self` 引用同级其他实例字段）；**`struct` 合成成员构造器除外**：对纳入合成构造器形参的带默认值 `var` 字段，合成构造器体前跳过其行内默认值初始化（已由调用点形参或形参默认值直接初始化），体前仅按声明顺序初始化未纳入形参的带默认值 `const` 字段（见 [`init-default-synth`](#init-default-synth)）；用户显式编写的 `struct` / `class` 指定 `__init__` 仍一律在体前执行全部本级实例字段行内默认值；
  3. **确定性初始化与 `const` / 引用 / `IsNonMovable` 字段保护**：函数体每条正常返回路径结束前，所有无默认值的本级实例字段（含无初值 `const` 实例字段、`&T` / `&const T` 引用字段及 [`IsNonMovable`](03-memory-and-ownership.md#mem-raii-move) 字段）必须被静态证明已确定性初始化；禁止对带行内默认值的 `const` 实例字段重复赋值，且无初值 `const` 实例字段与引用字段在每条路径上至多初始化绑定一次（对处于**必然未初始化**状态的引用字段执行 `self.refField = target;` 为首次引用绑定，对处于**必然已初始化**状态的引用字段再次赋值对 `&T` 写入所指目标、对 `&const T` 报错；若某条控制流汇合点上引用字段同时存在已初始化与未初始化前驱路径，则禁止直接执行 `self.refField = target;` 并报初始化状态歧义编译错误）；对处于必然未初始化状态的 `IsNonMovable` 字段执行首次 `self.field = T(...)`（以及行内默认值）按 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move) 保证直接在字段内存槽就地构造（完成初始化后禁止再对其整体覆盖赋值，汇合点存在初始化状态歧义时亦直接报错）。
- **未就绪期 `self` 约束**：在基类与本级所有必需实例字段完成确定性初始化前（**未就绪期**），**禁止读取未初始化字段、将 `self` 传出（含存入外部变量 / 字段、传给函数或被闭包捕获）或调用普通实例方法**（含经 `super.method(...)` 调用基类实例方法，见 [`class-super-dispatch`](06-oop-and-interfaces.md#class-super-dispatch)）。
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
            return asDerived.name;
        }
        return snap.tag();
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
- **与 `return expr;` 的求值先后顺序（含 RVO 与保证就地构造）**：
  - 执行 `return expr;` 时，**先完整求值 `expr`（对于直接构造右值或直接返回就地构造调用执行保证就地构造——即使返回类型为 [`IsNonMovable`](03-memory-and-ownership.md#mem-raii-move) 亦直接构造于调用方目标槽位；对于直接返回同类型可移动局部变量执行强制返回值优化 RVO / 移动转移，不触发多余拷贝，而 `IsNonMovable` 已落位局部变量禁止直接 `return localVar;`；若局部变量被尚未执行的已激活 `defer` 引用，则不提前移出该变量——可拷贝类型执行拷贝，不可拷贝类型报与活跃 `defer` 冲突错误）并按当前函数返回类型完成隐式转换、写入返回值槽位**，随后才由内向外按 LIFO 依次执行从当前最内层词法块直至函数体顶层块中全部已激活的 `defer` 与剩余未移出局部变量的 `__deinit__`（最后按形参声明逆序析构按值形参及未移出的 `OwnedRvalue` `forward` 形参）；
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
  - **显式析构调用（与 Placement `new[ptr]` 及自定义分配器配对，类 C++ 显式析构 / 伪析构）**：允许用户代码对任意具体类型或可变存在类型（`&Interface` / `*Interface` 解引用）的非 `#[packed]` `MutablePlace` 显式调用 `place.__deinit__()`（常用形态为 `(*ptr).__deinit__()` 或经单层自动解引用的 `ptr.__deinit__()`，返回 `void`）——对 `class` 执行虚析构链、对 `*Interface` / `&Interface` 经 `.rodata` 接口虚表内嵌的 `drop_in_place` 槽销毁具体对象、对 `struct` / `array` / `tuple` / `?U` / `string` / `func(...) -> R` 执行完整聚合或资源析构链、对平凡可析构类型（如标量 / 裸指针 / `enum` / `union`）为空操作（便于泛型容器 `List[T]` 与自定义 `Arena` 统一编写 `(*slot).__deinit__()`）；显式调用仅执行对象析构而**不释放内存**，且不会自动取消局部变量离开词法块时的自动析构（对局部变量显式析构后未以 Placement `new[&x]` 原地重建，或对已析构槽位重复析构，在运行期属 UB、在 `comptime` 中作为确定性编译错误拦截；`__deinit__` 在类型可被销毁的所有可见作用域内均可被隐式与显式触发）。
- **单对象确定性销毁顺序（含 `class` 虚析构）**：
  - **`class` 隐式虚析构**：每个 `class` 的虚表均包含析构槽位（即使用户未手写 `__deinit__`，只要本级字段或基类需要析构，编译器亦自动合成对应虚析构入口）；通过 `delete basePtr` 销毁指向派生类实例的堆对象或调用 `(*basePtr).__deinit__()` 时，自动动态派发至最派生类析构入口（见 [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete)）；
  - 对单个 `struct` 或 `class` 实例执行销毁时，固定按以下三步执行：
    1. 若本级定义了 `__deinit__`，先执行本级 `__deinit__` 函数体；
    2. 按**实例字段声明逆序**自动销毁所有非平凡可析构的本级实例字段；
    3. 若为派生 `class`，先将对象虚表指针回退至直接基类虚表（无论直接基类是否手写 `__deinit__`，防止销毁基类字段期间经外部别名误派发至已销毁的派生类成员，与 [`init-definite`](#init-definite) 及 [`arch-sema-hir-hooks`](architecture.md#arch-sema-hir-hooks) 严格对称），再自动调用直接基类的析构流程（递归直至最顶层基类）。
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

- 禁止 `return`、`break`、`continue` 以及 `comptime break`、`comptime continue` 逃逸出 `defer` 块。
- 文法层已将 `DeferStmt` 限定于语句列表槽位 `Stmt`（`Block` / `${ ... }`）。
- 禁止 `break`、`continue`、`comptime break`、`comptime continue` 或 `return` 跨越局部函数或 Lambda 边界跳出外层块。
- **局部函数禁止捕获**：词法块内声明的局部函数（`LocalFuncDecl`，含局部泛型函数）**严格禁止捕获外层运行期局部变量**（仅允许访问外层 `comptime const`、外层模板参数及模块作用域符号）；需捕获外层局部状态时统一使用显式 `lambda[...]` 闭包。

---

## 4. 闭包（`lambda`）静态类型、RAII 函数值表示、捕获与类型推导

### closure-type-anon

**匿名闭包的类型、显式捕获与静态分派** `[DONE]`

- 省略 `CaptureList` 等价于空捕获 `lambda[]`。禁止隐式捕获外层运行期局部变量。需要捕获时，必须显式写出 `[x]`、`[x = expr]`、`[&x]`、`[&const x]`、动态符号捕获 `[$#(name) = expr]` / `[$#(name)]` 或参数包捕获（`[args...]`、`[xs = move(args)...]`、`[&args...]`、`[&const args...]`、`[&xs = expr...]`、`[&const xs = expr...]`）。
- 每处 `lambda` 表达式都生成唯一、不可拼写的匿名闭包值类型。内存布局只包含捕获变量的槽位（参数包捕获按包内元素顺序逐槽展开，0 长度参数包占 0 个槽位），无捕获时大小为零；若捕获了非平凡可析构的值，该匿名闭包类型自动合成确定性 `__deinit__`（按捕获声明与参数包元素展开顺序的严格逆序销毁，见 [`drop-raii-aggregate`](#drop-raii-aggregate)）且默认禁止隐式拷贝（支持 `move` 转移）。
- 直接由 `var f = lambda...` 推导类型，或传给 `template[F: type] func apply(f: F) -> void` 等泛型模板时，保留该匿名类型，按值存放在栈上。调用采用直接静态分派，零堆分配，允许内联。
- 由于不同 `lambda` 表达式生成的匿名闭包类型互异，如需对同一变量重新赋值为不同闭包，须显式标注 `func(...) -> R` 函数类型。

### closure-fn-value

**RAII 函数值表示与隐式类型擦除** `[DONE]`

与隐式转换白名单 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable) 严格对应：

- **默认 Ink ABI 的 `func(...) -> R`**：
  - 运行期表示为 **RAII 独占拥有型双槽胖指针 `{fn_ptr, env_ptr}`**（槽位宽度与对齐见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)），兼作可存储的通用运行期回调类型，并直接支持 AOT 与 InkVM 跨层无损传递（[`ffi-aot-vm-boundary`](09-layout-and-ffi.md#ffi-aot-vm-boundary)）；
  - **RAII 移动语义与借用调用**：因为 `env_ptr` 可能独占拥有堆分配的闭包环境（含不可拷贝的 RAII 捕获如 `File` / 智能指针），默认 Ink ABI `func(...) -> R` 恒为**带 `__deinit__` 的不可隐式拷贝 RAII 类型**（通过 `move(f)` 转移所有权，或经 `&const` / `&` 借用传递；直接调用 `f(args...)` 仅只读借用函数值本身，**不消费 `f`**，可重复调用任意次）；
  - 有捕获时（含按值/移动捕获及按引用捕获 `[&]` / `[&const]`）将匿名闭包对象独占分配至堆形成 `env_ptr` 并绑定调用与析构适配桩 `fn_ptr`（离开作用域时由 `__deinit__` 确定性析构捕获成员并释放堆环境内存）；无捕获 `lambda`、自由函数、`static` 方法与局部函数的 `env_ptr` 为空，零堆分配、`__deinit__` 为空操作；
  - 若擦除至 `func(...) -> R` 的闭包携带了局部栈引用捕获（`[&]` / `[&const]`）、局部切片或裸指针，在被捕获目标寿命结束后继续调用该闭包属未定义行为（UB，见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）。
- **非 Ink `#[abi(...)]` 函数类型（如 `#[abi("C")] func(...) -> R`）**：
  - 运行期表示为单槽纯裸函数指针 `fn_ptr`（宽度与对齐严格遵循目标 C ABI，`unmanaged` 且平凡可拷贝，无 `__deinit__`，见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)）；
  - 仅接受签名与 ABI 兼容的自由函数、`static` 方法、局部函数或无捕获 `lambda`（`lambda[]` 或省略捕获列表）退化转换，严格禁止任何外部变量捕获。

### closure-capture-value

**按值 / 移动捕获、体内只读性与 RAII 堆擦除** `[DONE]`

- **按值捕获 `[x]`、移动捕获 `[x = move(y)]` 与参数包按值 / 移动捕获 `[args...]` / `[xs = move(args)...]` / `[xs = forward(args)...]`**：将值按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 拷贝或按 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move)（含 `OwnedRvalue` `forward` 形参经 `forward(...)` 移出）搬移存入匿名闭包对象中，且**在闭包函数体内为只读 `ConstPlace`**（按 [`place-const-value`](03-memory-and-ownership.md#place-const-value) 深度只读；禁止同一 `CaptureList` 出现重复捕获名；支持 `DeclName` 动态符号捕获 `[$#(name) = expr]` / `[$#(name)]`）：
  - 支持隐式拷贝的值类型（标量、平凡 `struct` / `class`、`enum`、`union`、`string`、原生指针等）可直接 `[x]` 或 `[args...]` 按值拷贝捕获，亦可用 `[x = move(x)]` 或 `[xs = move(args)...]` 显式移动避免拷贝；
  - 不可隐式拷贝的可移动 RAII 类型（如 `File`、智能指针 `UniquePtr[T]`、带捕获 `func(...) -> R`）禁止直接 `[x]` / `[args...]` 隐式拷贝，须显式使用移动初始化捕获 `[f = move(file)]` / `[fs = move(args)...]` 转移所有权至闭包中，并随闭包离开作用域由 `__deinit__` 按逆序确定性析构；[`IsNonMovable`](03-memory-and-ownership.md#mem-raii-move) 类型禁止按值或按移动捕获至闭包（若未实现 `__copy__` 直接报错，请改用 `[&x]` / `[&const x]` 引用捕获或移动 `*T` / `UniquePtr[T]` 句柄）；
  - **参数包捕获展开规则**：省略 `= Expr` 的 `[args...]` 要求 `args` 为外层可见的值参数包（形参包、模板值参数包或外层闭包的已捕获值包），将其全部元素逐项按值拷贝捕获并仍以 `args` 绑定为闭包内值包；带 `= Expr` 的 `[xs = Expr...]` 要求 `Expr` 内包含至少一个外层参数包（多包按 [`gen-packs-and-value-params`](07-generics.md#gen-packs-and-value-params) 同步 lockstep 展开），逐项求值后以 `xs` 绑定为闭包内只读值包（`ConstPlace`，长度可为 `0`，支持 `packLen(xs)`、`xs...[i]`、`callee(xs...)` 与语句级 `comptime for` 路径 B）。
- **RAII 堆擦除与寿命边界**：
  - 按值 / 移动捕获（含参数包捕获）的匿名闭包均可擦除装箱为独占堆管理的 Ink `func(...) -> R`（`__deinit__` 确定性逆序析构全部捕获成员并释放堆环境）；
  - 若按值捕获了原生指针、切片或含引用字段的对象，闭包不延长其所指底层目标的寿命，目标销毁后继续调用属 UB（见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）。

### closure-capture-ref

**按引用捕获（无外层变量堆提升）** `[DONE]`

按引用捕获**不做外层变量的隐式堆提升**，仅在匿名闭包对象中保存外层变量槽的内存地址（保证泛型零特例、同步回调零额外堆分配且不侵入外层栈帧）：

- **可借用来源、只读性传播、参数包引用捕获与 `self` 捕获约束**：
  - `[&y]` / `[&x = expr]` 与参数包形式 `[&args...]` / `[&xs = expr...]`：每个被捕获目标（参数包按展开后的每一项）都必须是 `MutablePlace`（禁止 `const` 值绑定、只读字段、临时右值 `Rvalue` 及 `#[packed]` 字段及其内联嵌套成员，并遵守 [`call-param-ref`](#call-param-ref) 规则），闭包体内按 `MutablePlace`（参数包各下标 `xs...[i]` 亦为 `MutablePlace`）访问；
  - `[&const y]` / `[&const x = expr]` 与参数包形式 `[&const args...]` / `[&const xs = expr...]`：每个被捕获目标都必须是 `MutablePlace` 或 `ConstPlace`（禁止绑定临时右值 `Rvalue` 及 `#[packed]` 字段及其内联嵌套成员），闭包体内按 `ConstPlace` 传播深度只读性（见 [`place-const-value`](03-memory-and-ownership.md#place-const-value)）；
  - **`self` 捕获约束**：在 `&const self` 实例方法中禁止 `[&self]`；在 `&self` 实例方法中允许 `[&self]` 或 `[&const self]`；`self` 在文法层禁止带 `'...'` 后缀。
- **擦除与悬垂责任边界**：
  - 含 `[&]` / `[&const]` 捕获的匿名闭包既可直接留在栈上调用或传给泛型模板，也允许擦除为 `func(...) -> R`（堆环境中保存指向外层变量槽的地址）；
  - 按引用捕获不延长被捕获变量的寿命，在被捕获变量离开作用域或销毁后继续调用该闭包属未定义行为（UB，见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）；需要跨作用域持有独立状态时，可通过 `new` 堆对象指针或按移动捕获拥有型句柄管理生命周期。

### closure-type-inference

**Lambda 省略参数类型、立即调用与多返回路径类型统一** `[DONE]`

`lambda` 始终生成唯一、单态的匿名闭包值类型（[`closure-type-anon`](#closure-type-anon)），遵循全语言**局部双向类型检查**模型——不为省略类型参数生成泛型模板调用运算符，亦不做跨语句延迟 Hindley-Milner 统一（与空集合字面量 `[]` / `[:]` 和孤立 `null` 一致，每处 `lambda` 须在当前表达式检查完成时确定全部形参类型与返回类型）：

- **省略参数类型与渐进标注边界**：
  - **支持逐参数渐进省略**：同一 `LambdaParamList` 内允许部分形参显式标注 `: Type`、其余形参省略 `: Type`（如 `lambda(x: i32, y) => x + y`）；若显式写出 `: T` 且存在上下文期望形参类型 `P`，要求 `T == P` 精确匹配（严格不变）。
  - **引用修饰不隐式推导**：省略 `: Type` 仅省略底层类型，**不得省略 `&` 或 `&const`**；当上下文期望函数类型在对应形参位置声明为 `&P` 或 `&const P` 时，省略类型的 `lambda` 形参必须显式写出相同的 `RefModifier`（如 `lambda(&x) { x += 1; }`、`lambda(&const x) => x`），或显式写出完整类型（`lambda(x: &i32) { x += 1; }`），否则视为签名不匹配（防止静默改变按值拷贝与按引用写回语义，对齐 [`call-param-ref`](#call-param-ref)）。
  - **默认值与擦除边界**：省略 `: Type` 时允许仅保留默认值 `= Expr`（对应 BNF `LambdaParam`）；带默认值形参的匿名闭包在直接调用或立即调用时支持省略实参，但在隐式擦除至 `FuncType`（[`closure-fn-value`](#closure-fn-value)）时按完整形参个数与签名逐项匹配（`FuncType` 不携带默认值）。形参包 `args: Ts...` 在文法层已强制 `: Type`；初始化捕获 `[x = expr]` 按局部 `const` 规则直接由 `expr` 独立定型，不参与形参双向推导。
- **省略参数类型的 4 类合法推导来源**（除下列来源及下方立即调用外，无上下文的未标注形参如 `var f = lambda(x) => x + 1;` 直接报编译错误）：
  1. **直接上下文期望函数类型下推**：当 `lambda` 处于期望类型为 `func(P1, ...) -> R`、`#[abi(...)] func(P1, ...) -> R` 或经 [`conv-implicit-composition`](02-types-and-conversions.md#conv-implicit-composition) 剥离单层可空后的 `?func(...) -> R` / `?#[abi(...)] func(...) -> R` 的位置时（变量初始化、赋值、显式返回、函数实参、`cast[TargetFn](...)`、`IfExpr` / 集合字面量下推），在校验形参个数与各位置引用类别（按值 / `&` / `&const`）匹配后，将对应 `Pi` 填入省略 `: Type` 的形参（若该形参还带有默认值 `= defExpr`，再以 `Pi` 为期望类型检查 `defExpr`）；括号分组 `(lambda(...) ...)` 透明转发期望类型；在无外层期望类型的空合并表达式 `cb orelse (lambda(...) ...)` 中（[`op-nullable-ops`](05-expressions-and-flow.md#op-nullable-ops) 推导模式第 1 条），若左操作数为 `?T` 且解包后内层类型 `T` 为函数类型，将 `T` 作为期望类型下推至右操作数；
  2. **泛型调用两阶段实参推导**（与 [`gen-deduction`](07-generics.md#gen-deduction) 联动）：调用泛型函数 / 方法 / 构造器（如 `arr.map(lambda(x) => x + 1)`）时，先由显式 `[...]`、`self` 及非未标注 `lambda` 实参推导可确定的模板参数，再将其代入未标注 `lambda` 对应形参的期望 `FuncType`——若此时全部被省略的形参类型均已具体确定（允许期望返回类型仍含未定模板参数，如 `func(i32) -> U`），则将具体形参类型下推至 `lambda` 完成体检查与返回类型推导，再用推导出的返回类型反推剩余模板参数 `U`；若代入后仍有省略形参依赖未定模板参数，或目标形参为无函数类型结构的裸模板参数（如 `template[F: type] func apply(f: F)` 传入 `apply(lambda(x) => x + 1)`），直接报编译错误；
  3. **重载调用点的唯一一致期望形参类型（保守策略，禁止试探检查）**：当含省略类型形参的 `lambda` 传入重载集（[`call-overload-viable`](#call-overload-viable)）时，先按实参个数、命名标签、其余非未标注实参、泛型一阶段推导以及 `lambda` 自身形参个数与引用类别（按值 / `&` / `&const`）过滤初步候选集——仅当初步候选集剩余**唯一**候选，或**全部**保留候选对 `lambda` 的每个被省略形参均给出**完全一致的具体形参类型（含是否 `&` / `&const`）**（即使各候选期望返回类型不同，如 `foo(func(i32) -> i32)` 与 `foo(func(i32) -> string)`）时，才下推该唯一形参类型并由推导出的返回类型参与后续 [`call-overload-ranking`](#call-overload-ranking)；若不同候选对同一省略形参给出不一致的期望类型（如 `foo(func(i32) -> i32)` 与 `foo(func(string) -> i32)` 收到 `foo(lambda(x) => x + 1)`），**不对各候选逐一试探检查 `lambda` 体**，直接报参数类型推导歧义错误，要求调用方显式标注形参类型；
  4. **无上下文但自带默认值的形参**：若省略 `: Type` 的形参未从上下文获得期望类型，但声明了 `= expr`（如 `var f = lambda(x = 1) => x + 1;`），则按局部 `var x = expr;` 规则从 `expr` 独立定型（未定型数字表达式按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型为 `i64` / `f64`，孤立 `null` / `[]` / `[:]` 报编译错误）。
- **立即调用 Lambda（IIFE，如 `(lambda(x) => x + 1)(5)`）**：
  - **识别与栈上直调**：对调用表达式 `callee(args...)`，剥离任意层括号分组 `(...)` 后若 `callee` 直接为 `LambdaExpr`，则按立即调用 Lambda 路径检查；立即调用保持匿名闭包值类型于当前栈帧直接执行（零擦除、零堆装箱）。
  - **调用实参正向定型**：先按 [`call-overload-viable`](#call-overload-viable) 第 2 步完成位置实参、命名实参、参数包展开与默认值向 `LambdaParamList` 的绑定：
    - 带显式 `: Type` 的形参以该类型作为期望类型检查实参（按值 / `&const T` 允许 [`conv-implicit`](02-types-and-conversions.md#conv-implicit)，`&T` 遵循 [`call-param-ref`](#call-param-ref)）；
    - 省略 `: Type` 且绑定了实参 `arg`（无默认值）的形参直接由 `arg` 正向定型（未定型数字表达式按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型为 `i64` / `f64`，故 `(lambda(x) => x + 1)(5)` 推导出 `x: i64`；`arg` 为无独立类型的 `null` / `[]` / `[:]` 时直接报错；`&x` 形参要求 `arg` 为 `MutablePlace` 且精确绑定其类型，`&const x` 遵循 [`call-param-const-ref`](#call-param-const-ref)）；
    - 省略 `: Type` 且省略实参回退默认值 `defExpr` 时按上方来源 4 由 `defExpr` 定型；同时存在实参 `arg` 与默认值 `defExpr` 时，按未定型数字表达式优先贴合唯一具体数值类型统一定型（两具体类型须兼容，双未定型数字表达式按 `type-literal-default` 定型）。
  - **外层期望返回类型下推**：当立即调用整体处于具有上下文期望结果类型 `E` 的位置，且该 `lambda` 未显式标注 `-> ReturnType` 时，将 `E` 下推作为 `lambda` 体的期望返回类型；若 `lambda` 已显式标注 `-> R`，则 `lambda` 体按 `R` 检查，再将调用结果 `R` 按 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 检入外层期望类型 `E`。
- **返回类型推导与多个返回路径的类型统一**：
  - **显式标注 `-> R`**：按普通 `func` 规则（[`type-void`](02-types-and-conversions.md#type-void) 与 [`conv-implicit`](02-types-and-conversions.md#conv-implicit)）检查箭头体或全部 `return`；若同时向外部期望 `FuncType`（返回类型 `E`）转换，要求 `R == E` 精确一致（不做隐式返回类型协变包装）。
  - **省略 `-> Type` 且存在具体上下文期望返回类型 `E`**（来自目标 `FuncType`——不含未定模板参数——或来自 IIFE 外层期望结果类型）：将 `E` 下推检查整个 `lambda` 体（允许触发 `conv-implicit`）；当 `E == void` 时，单表达式箭头体 `lambda(...) => expr` 仍严格遵循 [`type-void`](02-types-and-conversions.md#type-void)，**仅当 `expr` 静态类型为 `void` 时合法，禁止静默丢弃非 `void` 表达式结果**；当 `E != void` 时，`Block` 内全部可达路径须以 `return` 或静态不可落出语句（见 [`flow-for-classic`](05-expressions-and-flow.md#flow-for-classic)、[`flow-switch`](05-expressions-and-flow.md#flow-switch) 与 [`flow-noreturn`](05-expressions-and-flow.md#flow-noreturn)）终止。
  - **省略 `-> Type` 且无具体上下文期望返回类型**：
    - **单表达式箭头体 `=> expr`**：推导返回类型为 `expr` 的静态类型（`void` 推导为 `void`；未定型数字表达式按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型；孤立 `null` / `[]` / `[:]` 报编译错误）；
    - **代码块体 `Block`**：收集本 `lambda` 体内（排除嵌套 `lambda` 与 `LocalFuncDecl`，且经 `comptime if` / `comptime for` 展开后留存的）全部 `return` 语句（含运行期死代码中的 `return`，与 [`gen-two-phase`](07-generics.md#gen-two-phase) 一致）：
      1. **纯 `void` 路径**：若不存在任何 `return` 语句（含无 `return` 的静态发散体），或全部 `return` 均为裸 `return;` / 返回 `void` 的 `return voidExpr;`，则推导返回类型为 **`void`**；
      2. **`void` 与非 `void` 禁止混用**：同时出现非 `void` 的 `return expr;` 与裸 `return;` / `return voidExpr;` 直接报编译错误（禁止与 `void` 统一或合成 `?void`）；
      3. **非 `void` 路径禁止可达落出**：一旦存在至少一条非 `void` 的 `return expr;`，本 `lambda` 体所有可达路径必须以 `return` 或静态不可落出语句终止（发散路径不计为隐式 `void` 返回）；若可到达 `Block` 末尾正常落出，直接报缺少 `return` 错误；
      4. **多条非 `void` `return expr;` 统一规则（与 [`branch-result-type`](05-expressions-and-flow.md#branch-result-type) 四条规则完全一致）**：
         - ① **同类型**：全部分支静态类型相同 → 结果为 `T`；
         - ② **未定型数字表达式定型**：仅含未定型数字表达式（`comptime_int` / `comptime_float`）与唯一具体数值类型 `T`（同属整型或同属浮点型）→ 未定型表达式按 `T` 定型并校验范围，结果为 `T`（全未定型整型默认 `i64`，全未定型浮点默认 `f64`；异具体数值类型直接报错）；
         - ③ **单层可空合并（`T` / `?T` / `null`）**：仅由 `null`、类型 `T`（或经规则 ② 定型为 `T` 的未定型数字表达式）与 `?T` 组成（`T` 非 `void`）→ 统一提升为 `?T`（仅自动包装一层；仅未定型数字表达式与 `null` 时先定型为 `i64` / `f64` 再包装；全为 `null` 无期望类型直接报错）；
         - ④ **其余异类型直接报错**：`*Derived` 与 `*Base`、`*T` 与 `*Interface`、`array` 与 `slice` / `mut_slice`、`*T` 与 `*const T`、不同匿名闭包等在无期望类型时**不做隐式公共超类型推导或自动擦除**，直接报返回类型不一致错误，须显式标注 `-> ReturnType` 或提供上下文期望类型。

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
