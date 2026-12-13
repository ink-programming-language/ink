# 04. 参数传递、重载决议、对象生命周期与闭包 `[PARTIAL]`

本册定义函数调用参数传递模式（按值 / `ref` / `const ref`）、调用点重载决议、复合类型构造与确定性初始化、`defer` 的全延迟求值与 LIFO 顺序，以及 `lambda` 闭包的匿名静态类型、函数值表示与捕获规则。

- **前置参考**：[01-basic-concepts.md](01-basic-concepts.md)（声明期重载共存维度）、[02-types-and-conversions.md](02-types-and-conversions.md)（隐式转换白名单）、[03-memory-and-ownership.md](03-memory-and-ownership.md)（地点分类、值拷贝与静态逃逸拦截）、[07-generics.md](07-generics.md)（泛型实参推导与 `where` 偏序消歧）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`Argument`、`Param`、`FuncDecl`、`DeferStmt`、`LambdaExpr`、`FuncType`）

---

## 1. 参数传递模式（按值 / `ref` / `const ref`）

### call-arg-syntax

**调用点免 `ref` 标注** `[DONE]`

- 调用点（对应 BNF `Argument`）**不要求显式 `ref` 标注**，统一写作 `foo(x)`。
- 实际传递方式（按值 / `ref` / `const ref`）完全由语义层依据被调函数形参签名决定；因此禁止仅靠传递修饰符重载（见 [`basic-overload-excluded`](01-basic-concepts.md#basic-overload-excluded)）。

### call-param-ref

**可写 `ref T` 形参：严格类型不变** `[DONE]`

`ref T` 形参在全语言范围内统一采用**严格类型不变（Invariant）**规则，零例外：

- **实参地点要求**：实参必须是**可变左值（`MutablePlace`，见 [`place-category`](03-memory-and-ownership.md#place-category)）**；禁止传入 `const` 绑定、只读字段、只读切片 / 只读指针元素、临时右值及 `#[packed]` 字段及其内联嵌套成员（见 [`layout-packed`](09-layout-and-ffi.md#layout-packed)）。
- **默认值限制**：`ref` 形参不得声明默认值（对应 BNF `Param` 约束）；虚方法覆写与接口方法兑现同样要求非 `self` 形参的按值 / `ref` / `const ref` 传递方式逐项严格一致（见 [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch) 与 [`iface-class-ref-self`](06-oop-and-interfaces.md#iface-class-ref-self)）。
- **禁止隐式转换与临时物化**：要求精确类型匹配（`ArgTy == ParamTy`），禁止触发 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 白名单中的任何转换（包括派生 `class` → `ref BaseClass`、`T` → `ref ?T`、具体类型 → `ref Interface`、`array[T, N]` → `ref slice[T]` / `ref mut_slice[T]`、`mut_slice[T]` → `ref slice[T]`、`ptr[T]` → `ref const_ptr[T]`、`lambda` → `ref func(...)` 等），亦不得构造临时对象导致写回静默丢失。

### call-param-const-ref

**只读 `const ref T` 形参：零拷贝直绑与临时物化** `[DONE]`

- **可接受地点**：接受 `MutablePlace`、`ConstPlace` 以及 `Rvalue`；禁止直接对 `#[packed]` 字段及其内联嵌套成员取地址绑定（如需传入须按值拷贝为临时值后再绑定，见 [`layout-packed`](09-layout-and-ffi.md#layout-packed)）。
- **零拷贝直接绑定（优先）**：
  1. `ArgTy == ParamTy` 且为左值时，直接绑定原对象地址；
  2. 派生 `class` 左值绑定至 `const ref BaseClass` 时，零拷贝直绑（只读不可重绑定，无协变写入风险）；
  3. 实现对象安全接口（见 [`iface-object-safety`](06-oop-and-interfaces.md#iface-object-safety)）的 `class` 实例（或子接口存在类型）绑定至 `const ref Interface` 时，在栈上构造临时双槽胖指针 `{data_ptr, vtable_ptr}` 并只读绑定（零 GC 堆分配，槽位宽度与 GC 追踪规则见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)；由于 `data_ptr` 恒为 GC 托管 `class` 引用，被调函数按值拷贝或返回 `x` 均天然安全；值类型禁止绑定至 `const ref Interface`，见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)）。
- **合法临时物化**：其余满足 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 白名单（含 [`conv-implicit-composition`](02-types-and-conversions.md#conv-implicit-composition) 两段式组合转换，如 `Derived` → `?Base`、`ptr[T]` → `?const_ptr[T]`）的情形（未定型字面量定型、`T -> ?T`、数组转只读切片、闭包擦除等）按转换规则物化临时值后只读绑定，临时值寿命延续至所在完整调用语句结束（见 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)）。

### call-param-class-self

**`class` 参数与实例方法 `self` 约束** `[DONE]`

- `ref` 与 `const ref` 均统一适用于值类型与 `class`（例如泛型 `swap(ref a: T, ref b: T)`，或通过 `ref` 改写调用方的 `class` 引用指向——此时调用方须持有与形参静态类型完全一致的 `var` 槽位）。
- 在非泛型代码中显式对 `class` 使用 `const ref` 语义合法，但编译器可发出冗余告警（对应 BNF `Param` 约定）。
- `class` 实例方法遵循 BNF 约束：**禁止 `ref self`**，仅允许 `self` 与 `const ref self`；当 `class` 实现带有 `ref self` 方法的接口时，直接以 `self` 兑现（详见 [`iface-class-ref-self`](06-oop-and-interfaces.md#iface-class-ref-self)）。

---

## 2. 调用点重载决议

声明期允许哪些重载共存由 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 与 [`basic-overload-excluded`](01-basic-concepts.md#basic-overload-excluded) 规定；在调用点选出唯一最佳候选依次经过**候选筛选 → 转换分级与支配比较 → 决胜与歧义诊断**三步。

### call-overload-viable

**候选收集与可行性筛选（Viable Candidates）** `[DONE]`

1. **收集候选**：收集当前调用点可见的全部同名候选（函数重载、基类与派生类成员方法、以及当前作用域可见的 `extend` 扩展方法，参见 [`extend-orphan`](06-oop-and-interfaces.md#extend-orphan) 与 [`extend-methods`](06-oop-and-interfaces.md#extend-methods)）；基类与派生类方法、类型主定义与 `extend` 同名方法**合并进入同一候选集**参与重载决议（不按继承层静默遮蔽不同签名的基类重载；派生类覆写同签名基类虚方法合并为单一候选，覆写签名逐项一致要求见 [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch)；不同接口的同签名冲突按 [`iface-disambig`](06-oop-and-interfaces.md#iface-disambig) 处理）。
2. **形参绑定、位置/命名序与默认值补全**：
   - 所有位置实参必须位于命名实参之前（命名实参后禁止再出现位置实参），同一形参禁止重复绑定；
   - 默认实参表达式在**被调函数定义作用域**中解析，并在**每次调用点**于未传入该实参时按需重新求值（默认实参表达式禁止引用同签名其他形参或 `self`；`struct` 合成成员构造器中纳入形参的带默认值 `var` 字段同样按本条规则作为形参默认值求值，见 [`init-default-synth`](#init-default-synth)）；对 `class` 虚方法调用，默认实参统一继承并取自首次引入该虚方法的基类声明并在该基类定义作用域中解析（`#[override]` 覆写方法与 `interface` 方法声明均禁止书写默认值 `= Expr`，见 [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch) 与 [`iface-class-ref-self`](06-oop-and-interfaces.md#iface-class-ref-self)）；
   - 按位置实参、命名实参标签、默认值与参数包规则校验参数个数与标签匹配，不匹配者淘汰。
3. **泛型推导与约束检查**：对泛型模板候选，代入显式 `[...]` 实参或按 [`gen-deduction`](07-generics.md#gen-deduction) 自动推导缺失实参，并校验 `where` 约束；推导失败或约束不满足者淘汰。
4. **单实参传递可行性**：
   - `ref T` 形参要求实参为 `MutablePlace` 且精确匹配 `ArgTy == ParamTy`（[`call-param-ref`](#call-param-ref)）；
   - 按值形参与 `const ref T` 形参要求实参满足精确匹配、零拷贝直绑（[`call-param-const-ref`](#call-param-const-ref)）或命中 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 隐式转换白名单；
   - 若候选为带裸 `'...'` 的 C ABI 变参函数，固定形参之后的可变实参仅允许位置实参并按 [`ffi-c-variadic`](09-layout-and-ffi.md#ffi-c-variadic) 执行 FFI 安全性校验与 C 变参默认参数提升；
   - 任一实参不满足则淘汰该候选；若可行候选集为空，报无匹配重载错误。

### call-overload-ranking

**单实参匹配分级与多参数支配关系** `[PARTIAL]`

- **已定单实参匹配优先级（由高到低，对应 [`conv-implicit-composition`](02-types-and-conversions.md#conv-implicit-composition) 两段式转换模型）**：
  1. **精确匹配（Exact Match）**：0 步转换，`ArgTy == ParamTy`（包括按值与 `const ref T` 对同类型的绑定）；
  2. **纯字面量定型（Literal Typing）**：仅执行阶段 1 的未定型数字字面量定型（[`conv-implicit-literal`](02-types-and-conversions.md#conv-implicit-literal)），不叠加可空包装（如 `1 → i32`）；
  3. **单步白名单隐式转换（Single-Step Implicit Conversion）**：仅执行 1 步非字面量隐式转换——阶段 1 非字面量核心转换（[`conv-implicit-polymorphic`](02-types-and-conversions.md#conv-implicit-polymorphic)、[`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr) 或 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable)），或阶段 2 单步可空转换（[`conv-implicit-nullable`](02-types-and-conversions.md#conv-implicit-nullable)，含 `T → ?T` 与 `null → ?T`）；
  4. **两段式组合隐式转换（Composed Implicit Conversion）**：按 [`conv-implicit-composition`](02-types-and-conversions.md#conv-implicit-composition) 依次执行阶段 1 核心转换（[`conv-implicit-literal`](02-types-and-conversions.md#conv-implicit-literal)、[`conv-implicit-polymorphic`](02-types-and-conversions.md#conv-implicit-polymorphic)、[`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr) 或 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable)）+ 阶段 2 单层可空包装（`T → ?T`），共 2 步（如 `1 → ?i32`、`Derived → ?Base`、`ptr[i32] → ?const_ptr[i32]`）。
- **多参数逐位支配（Pairwise Dominance）**：候选 `A` 在匹配等级上优于候选 `B`，当且仅当对每个实参位置 `A` 均**不劣于** `B`，且至少存在一个实参位置 `A` **严格优于** `B`。

```ink
func f(x: i32) -> void {}
func f(x: ?i32) -> void {}

func g(x: Base) -> void {}
func g(x: ?Base) -> void {}

func h(x: ?Derived) -> void {}
func h(x: ?Base) -> void {}

func k(x: const_ptr[i32]) -> void {}
func k(x: ?const_ptr[i32]) -> void {}

func demo() -> void {
    var v: i32 = 1;
    f(v);          // OK: f(x: i32)（1 级精确匹配）优于 f(x: ?i32)（3 级单步可空包装）
    f(1);          // OK: f(x: i32)（2 级纯字面量定型）优于 f(x: ?i32)（4 级两段式组合）
    g(Derived());  // OK: g(x: Base)（3 级单步多态）优于 g(x: ?Base)（4 级两段式组合）
    h(Derived());  // OK: h(x: ?Derived)（3 级单步可空包装）优于 h(x: ?Base)（4 级两段式组合）
    k(&v);         // OK: k(x: const_ptr[i32])（3 级单步只读退化）优于 k(x: ?const_ptr[i32])（4 级两段式组合）
}
```

> **待细化 `[OPEN]`**：同属第 3 级“单步白名单隐式转换”或第 4 级“两段式组合隐式转换”内部不同类别之间的细粒度排序（如 `Derived -> Base` 继承链距离、`array[T, N]` 转 `mut_slice[T]` vs `slice[T]`、`T -> ?T` 与其他单步隐式转换比较，以及未定型数字字面量同时命中多个具体数值或可空数值重载时是否偏向默认 `i64`/`f64` 或直接报歧义）待进入类型检查器实现阶段拍定；未细化前同级一律按平级处理。

### call-overload-tiebreak

**决胜规则与歧义诊断** `[DONE]`

若多个可行候选在 [`call-overload-ranking`](#call-overload-ranking) 支配比较后仍互不支配（平级），依次按以下决胜规则消歧：

1. **非泛型优先于泛型**：普通非模板候选严格优于泛型模板候选；
2. **`where` 约束偏序消歧（Subsumption）**：两个泛型模板候选之间按 [`gen-where-subsumption`](07-generics.md#gen-where-subsumption) 比较，约束更特化的候选胜出；
3. **非参数包优先于形参包**：不含形参包的模板候选优于含形参包（`args: Ts...`）的模板候选；
4. **更少默认实参优先**：使用更少默认实参补全的候选优于使用更多默认实参的候选。

若经上述全部步骤后仍无法选出唯一最优候选（包括多参数交叉胜出或完全平级），**直接报重载歧义错误**，不依赖源码声明顺序做隐式破平。

---

## 3. 构造与 `defer` 生命周期协议

### init-syntax-scope

**构造语法、`__init__` 允许范围与签名约束** `[DONE]`

- **`struct` 与 `class`**：
  - 统一使用 `TypeName(args...)` 语法构造（语言不设 `new` 关键字），支持位置实参、命名实参和默认实参；
  - **仅 `struct` 与 `class` 主定义允许声明 `func __init__`**（禁止在顶层、`extend`、`interface` 或局部块中声明，亦禁止经 `$(Expr)` 动态拼接名绕过校验，参见 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context)）。
- **`__init__` 签名与调用边界**：
  - 复用 `MemberFuncDecl -> InstanceMethodCore`：必须为**非 `static` 实例方法**、**强制带函数体 `Block`**（禁止无体原型 `;`）且**返回类型必须为 `void`**；
  - **`self` 修饰符约束**：`struct` 的 `__init__` 首参必须为 `ref self`，`class` 的 `__init__` 首参必须为 `self`，两者均**禁止使用 `const ref self`**（亦禁止 `class` 使用 `ref self`）；
  - **禁止外部直接调用**：构造器仅由 `TypeName(args...)` 构造表达式、`super(...)` 及同类型 `__init__` 内的 `self(...)` 触发，禁止在外部代码中以普通方法语法（如 `obj.__init__(...)`）或经 `obj.$("__init__")(...)` 直接调用；
  - **泛型与编译期构造器**：`__init__` 允许带 `TemplateHeader`（泛型构造器的模板实参仅由调用实参自动推导，不占用类型自身 `[...]` 泛型实参槽位）；标记 `comptime` 的 `comptime func __init__` 仅限编译期调用，允许接收 `type` / `Code[Kind]` 等编译期专属类型参数。
- **`enum`**：
  - **禁止声明 `func __init__`**；
  - 构造语法按变体声明形态严格对应（见 [`type-enum-discriminant`](02-types-and-conversions.md#type-enum-discriminant)），自定义初始化逻辑通过 `static func` 工厂方法提供：
    - **无载荷变体**（声明不带 `(...)`，如 `case Red;`）：严格使用无括号语法 `EnumName.Variant`（禁止带空括号写作 `EnumName.Variant()`）；
    - **载荷列表变体**（声明带 `(...)`，含位置载荷、命名载荷及 0 元位置载荷变体 `case Invoke();`）：统一使用带括号构造语法 `EnumName.Variant(args...)`（0 元位置载荷变体及泛型中 0 长度包展开 `Command.Invoke(args...)` 均须带空括号写作 `EnumName.Variant()`，禁止省略括号写作 `EnumName.Variant`）。
- **`union`**：
  - **禁止声明 `func __init__`**，且**禁止声明 `const` 实例字段**（防止通过重叠字段改写破坏 `const` 不可变性）；
  - 统一通过**单具名字段构造** `UnionName(fieldName = expr)` 初始化（至多允许 1 个字段提供行内默认值；当且仅当存在 1 个带行内默认值的字段时允许无参 `UnionName()` 按该默认字段初始化，禁止同时为多个字段提供默认值或位置多参构造），自定义初始化逻辑通过 `static func` 工厂方法提供。

### init-default-synth

**默认构造器合成规则** `[DONE]`

当 `struct` 或 `class` 未显式定义任何 `__init__` 时：

- **`struct`**：自动合成**逐实例字段成员构造器**：
  - **形参构成与可见性**：将全部 `var` 实例字段（含带行内默认值者，保留其默认表达式作为对应形参默认值）与无行内默认值的 `const` 实例字段按声明顺序纳入形参；**带行内默认值的 `const` 实例字段不纳入合成构造器形参**（与 [`init-definite`](#init-definite) 禁止覆写带默认值 `const` 字段保持一致）；合成构造器的可见性不高于类型自身及参与形参的最窄字段可见性；
  - **默认值求值唯一性与顺序**：纳入形参的带默认值 `var` 字段，其行内默认值表达式**仅作为对应形参的默认值**按 [`call-overload-viable`](#call-overload-viable) 在 `struct` 定义作用域解析并在调用点未传入该实参时按需重新求值，进入合成构造器体前**不再重复执行**这些字段的行内默认值初始化；完成调用实参（含省略 `var` 形参的默认值）求值并进入合成构造器后，先按字段声明顺序对**未纳入形参的带默认值 `const` 字段**各执行一次行内默认值初始化，再将各形参直接写入对应字段。
- **`class`**：若所有本级实例字段均有默认值，且直接基类存在可访问的无参 `__init__`，则自动合成无参 `func __init__(self) -> void`，其可见性取**类自身可见性与直接基类无参 `__init__` 可见性中的较窄者**（无基类时与类自身可见性相同）；否则必须显式定义 `__init__`。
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
  2. **跳过本级实例字段的行内默认值初始化**（全部字段初始化交由目标指定构造器执行一次，杜绝副作用重复执行与 `const` 字段二次写入）；
  3. `self(...)` 返回时，基类与本级全部实例字段均已确定性初始化完毕；后续语句可自由访问 `self` 与修改 `var` 字段，但**禁止对任何 `const` 实例字段（无论有无行内默认值）赋值**。
- **指定构造器（非 `self(...)` 委托）**：
  1. **基类构造（仅派生 `class`）**：若显式调用 `super(...)`，必须位于函数体的**首条可执行语句**；若省略 `super(...)`，编译器自动在体首隐式插入基类无参 `super()`（若直接基类无可用的无参 `__init__` 则直接报编译错误）；`super(...)` 实参求值期间禁止访问 `self` 或 `super`；
  2. **本级实例字段行内默认值**：派生 `class` 在 `super(...)` 返回之后、执行本级剩余函数体之前按字段声明顺序初始化；`struct` 与无基类 `class` 在进入本级函数体之前按字段声明顺序初始化（此时基类字段均已就绪，行内默认值表达式可安全读取基类状态，但禁止经 `self` 引用同级其他实例字段）；**`struct` 合成成员构造器除外**：对纳入合成构造器形参的带默认值 `var` 字段，合成构造器体前跳过其行内默认值初始化（已由调用点形参或形参默认值直接初始化），体前仅按声明顺序初始化未纳入形参的带默认值 `const` 字段（见 [`init-default-synth`](#init-default-synth)）；用户显式编写的 `struct` / `class` 指定 `__init__` 仍一律在体前执行全部本级实例字段行内默认值；
  3. **确定性初始化与 `const` 保护**：函数体每条正常返回路径结束前，所有无默认值的本级实例字段（含无初值 `const` 实例字段）必须被静态证明已确定性初始化；禁止对带行内默认值的 `const` 实例字段重复赋值，且无初值 `const` 实例字段在每条路径上至多赋值一次。
- **未就绪期 `self` 与构造期虚分派限制**：在基类与本级所有必需实例字段初始化完成前，**禁止读取未初始化字段、将 `self` 传出或调用普通实例方法**；在 `class` 的 `__init__` 执行期间，对象虚表指针指向**当前正在构造的类级别**（不向下动态分派至尚未初始化的派生类覆写方法，与 C++ 一致）。

### drop-order

**`defer` 全语句延迟求值、`return` 求值先后与严格 LIFO 执行顺序** `[DONE]`

- **注册期零求值与块退出原地延迟求值**：
  - 执行到达 `defer` 语句时，仅在当前词法块内标记该 `defer` 已激活，**不求值**其内部任何子表达式，亦不拷贝外层变量快照；
  - 单句形态 `defer SimpleStmt;` 在语义上**严格等价于**代码块形态 `defer { SimpleStmt; }`；
  - 离开任意词法块时（包括正常落出、`return`、无标签或带标签 `break` / `continue`），按该块内**已实际执行到达（已激活）**的 `defer` 注册**严格逆序（LIFO）**原地求值执行（未执行到达的 `defer` 不触发；循环体词法块每轮迭代独立激活并在当轮退出时清理完毕）；
  - `defer` 不是闭包（零闭包对象构造、零 GC 堆提升），直接在原函数栈帧上按离开词法块时刻的最新状态读写外层局部变量存储槽（天然支持访问 `IsStackOnly` 视图及对值类型局部变量调用 `ref self` 清理方法；若需保留注册点时刻的值快照，显式先绑定局部不可变常量 `const snap = x; defer emit(snap);`）。
- **与 `return expr;` 的求值先后顺序**：
  - 执行 `return expr;` 时，**先完整求值 `expr` 并按当前函数返回类型完成隐式转换、写入返回值槽位**，随后才由内向外按 LIFO 依次执行从当前最内层词法块直至函数体顶层块中全部已激活的 `defer`；
  - 因此 `return f.readAll();` 在 `defer f.close();` 关闭资源前完成读取，而 `var x: i32 = 1; defer x = 2; return x;` 中后续 `defer` 修改局部变量 `x` 不会篡改已写入返回值槽的结果 `1`。
- **词法可见性、确定性初始化与同块寿命序**：
  - `defer` 体内仅可访问该 `defer` 语句之前已声明的同块局部绑定及外层作用域绑定，且所访问的外层局部变量必须在**到达该 `defer` 注册点时**已被静态证明完成确定性初始化（见 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context)，防止注册后提前跳出词法块时读取未初始化栈槽）；
  - 同一词法块内先声明的绑定在静态寿命序上严格长寿于后声明的绑定（与 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime) 一致）；`defer` 体内新建的借用同样受 [`escape-static-checks`](03-memory-and-ownership.md#escape-static-checks) 约束。
- **与控制流类型收窄（Smart Cast）的边界**：
  - 由于 [`flow-smart-cast`](05-expressions-and-flow.md#flow-smart-cast) 仅作用于独立不可变局部绑定（如局部 `const`、不可变模式 / 循环绑定、闭包按值捕获与 `class` 的 `self`，初始化后不可改写），`defer` 体内读取外层已收窄绑定时直接保留该 `defer` 注册点的控制流收窄类型；`defer` 体内部自身建立的局部收窄正常生效且不向外层泄漏。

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

### drop-defer-control

**`defer` 控制流逃逸、分支体约束与局部函数非捕获边界** `[DONE]`

- 禁止 `return`、`break`、`continue` 逃逸出 `defer` 块。
- 文法层已将 `DeferStmt` 限定于语句列表槽位 `Stmt`（`Block` / `${ ... }`），禁止将裸 `DeferStmt` 直接用作 `MatchStmtArm` / `ComptimeMatchStmtArm` 的单条分支体（例如 `1 => defer close(f);` 直接报语法错误；须显式使用 `Block` `{ defer close(f); }` 或在 `comptime match` 中使用 `${ defer close(f); }` 明确 `defer` 的词法作用域）。
- 禁止 `break`、`continue` 或 `return` 跨越局部函数或 Lambda 边界跳出外层块。
- **局部函数禁止捕获**：词法块内声明的局部函数（`LocalFuncDecl`，含局部泛型函数）**严格禁止捕获外层运行期局部变量**（仅允许访问外层 `comptime const`、外层模板参数及模块作用域符号）；需捕获外层局部状态时统一使用显式 `lambda[...]` 闭包。

---

## 4. 闭包（`lambda`）静态类型、函数值表示与捕获规则

### closure-type-anon

**唯一匿名闭包值类型、显式捕获原则与泛型零开销** `[DONE]`

- **显式捕获原则**：`lambda` 省略 `CaptureList`（如 `lambda(x) => x + 1`）**等价于无捕获 `lambda[]`**，禁止隐式捕获外层运行期局部变量；凡需捕获外层运行期局部变量，必须显式写入 `[x]`、`[x = expr]`、`[ref x]` 或 `[const ref x]`（保证栈借用与堆装箱完全显式可见）。
- 源码中每处 `lambda` 表达式均生成唯一、不可拼写的匿名闭包值类型，其内存布局仅包含被捕获变量槽（无捕获时为零大小）。
- 作为实参传给泛型模板（如 `template[F: type] func apply(f: F) -> void`）或由 `var f = lambda...` 直接推导类型时，保留该匿名闭包类型并按值留在栈上，调用处采用直接静态派发（零 GC 堆分配、完全可内联）。
- 由于不同 `lambda` 表达式生成的匿名闭包类型互异，如需对同一变量重新赋值为不同闭包，须显式标注 `func(...) -> R` 函数类型。

### closure-fn-value

**函数值表示与隐式类型擦除** `[DONE]`

与隐式转换白名单 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable) 严格对应：

- **默认 Ink ABI 的 `func(...) -> R`**：
  - 运行期表示为双槽胖指针 `{fn_ptr, env_ptr}`（槽位宽度、对齐与 GC 追踪契约见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)：仅 `env_ptr` 由 GC 追踪，`fn_ptr` 为非 GC 代码 / 适配桩指针），兼作可存储的通用运行期回调类型；
  - **非 `IsStackOnly`** 的 Ink `lambda`（无捕获，或仅按值捕获非 `IsStackOnly` 值）以及默认 Ink ABI 的自由函数、`static` 方法与局部函数（局部函数恒不捕获）均可隐式擦除转换至签名兼容的默认 Ink ABI `func(...) -> R`；
  - 有捕获时将匿名闭包对象装箱至 GC 堆形成 `env_ptr` 并绑定适配桩 `fn_ptr`；无捕获 `lambda`、自由函数、`static` 方法与局部函数的 `env_ptr` 为空，零堆分配；
  - **禁止 `IsStackOnly` 闭包擦除**：含 `[ref]` / `[const ref]` 捕获或按值捕获任意 `IsStackOnly` 值（如 `slice[T]`、`mut_slice[T]` 或含切片的 `struct` / `?T`）的匿名闭包自身传染为 `IsStackOnly`（见 [`mem-stack-only`](03-memory-and-ownership.md#mem-stack-only)），**严格禁止**擦除装箱至 `func(...) -> R`，仅允许留在栈上直接调用或作为同步泛型回调传给 `template[F: type]`。
- **非 Ink `#[abi(...)]` 函数类型（如 `#[abi("C")]`）**：
  - 运行期表示为单槽纯裸函数指针 `fn_ptr`（宽度与对齐严格遵循目标平台 C ABI，不参与 GC 追踪，见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)）；
  - 仅接受签名与 ABI 兼容的自由函数、`static` 方法、局部函数或无捕获 `lambda`（`lambda[]` 或省略捕获列表）退化转换，严格禁止任何外部变量捕获。

### closure-capture-value

**按值捕获、体内只读性、GC 擦除与借用寿命传递** `[DONE]`

- **按值捕获 `[x]`**（含初始化捕获 `[x = expr]`）将值按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 直接拷贝存入匿名闭包对象中，且**在闭包函数体内默认为只读 `ConstPlace`**（值类型副本深度只读、不可修改字段或重绑定；`class` 引用槽位不可重绑定但可按 [`place-const-ref-view`](03-memory-and-ownership.md#place-const-ref-view) 修改其 `var` 字段；禁止同一 `CaptureList` 出现重复捕获名）：
  - 值类型（标量、`struct`、`array`、`tuple`、`enum`、`union`）按值拷贝；
  - `class`、`string`（及动态 `interface` 存在类型）拷贝其 GC 引用槽并由 GC 保活。
- **GC 擦除边界与底层借用寿命传递**：
  - 由于值类型不含 `__deinit__`，所有**仅按值捕获非 `IsStackOnly` 值**的匿名闭包均允许擦除装箱为 GC 托管的 Ink `func(...) -> R`；但 **GC 仅保活闭包环境对象本身及其直接持有的 `class` / `string` / 动态 `interface` / 内嵌闭包环境强引用，绝不保活按值拷贝进去的非拥有原生指针目标**；
  - **含 `IsStackOnly` 按值捕获的闭包禁止擦除**：当按值捕获了 `slice[T]`、`mut_slice[T]` 或递归包含上述成分的 `IsStackOnly` 复合值类型（如含切片的 `?T` / `struct` / `tuple` / `array` / `enum` 或嵌套 `IsStackOnly` 闭包）时，该匿名闭包自身传染为 **`IsStackOnly`**（见 [`mem-stack-only`](03-memory-and-ownership.md#mem-stack-only)），禁止擦除装箱至 `func(...) -> R`，仅限留在栈上使用并继续受 [`escape-static-checks`](03-memory-and-ownership.md#escape-static-checks) 约束；
  - **无借用成分的自足闭包可无条件安全逃逸**：当捕获的全部值（递归展开所有字段与元素）均非 `IsStackOnly` 且不包含指向非静态存储的 `ptr[T]` / `const_ptr[T]` 时，该闭包擦除装箱后可无条件安全逃逸；
  - **含裸指针按值捕获的逃逸拦截与责任传递**：当按值捕获了原生裸指针 `ptr[T]` / `const_ptr[T]`（或递归包含它们的复合值类型 `?T` / `struct` / `tuple` / `array` / `enum` / `union`）时，闭包整体继承其全部捕获借用中最短的底层目标真实寿命（[`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)）：
    - 过程内可静态追踪的局部指针逃逸，按 [`escape-static-checks`](03-memory-and-ownership.md#escape-static-checks) 直接**报编译错误**（例如 `var x = 1; const p = &x; return lambda[p]() => *p;`）；
    - 超出过程内静态追踪边界的原生指针（如形参传入的 `ptr[T]` 或手动分配的原生堆 `ptr[T]`）允许按值捕获并擦除逃逸，由调用方按 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract) 保证在闭包可能被调用期间底层目标持续存活，超期调用属 UB。

### closure-capture-ref

**按引用捕获（无堆提升、`IsStackOnly` 限定）** `[DONE]`

无论被捕获变量 `y` 为值类型还是 `class`，按引用捕获均**不做外层变量的 GC 堆提升**，仅在匿名闭包对象中保存外层变量槽的内存地址（保证泛型零特例、同步泛型回调零堆分配且不侵入外层栈帧）：

- **可借用来源、只读性传播与 `self` 捕获约束**：
  - `[ref y]` / `[ref x = expr]`：目标必须是 `MutablePlace`（禁止 `const` 绑定、只读字段、临时右值及 `#[packed]` 字段及其内联嵌套成员，并遵守 [`call-param-ref`](#call-param-ref) 类型不变规则），闭包体内按 `MutablePlace` 访问（仍受 [`mem-quadrant`](03-memory-and-ownership.md#mem-quadrant) 第 3 条约束，禁止对引用捕获及其内联嵌套成员直接取裸指针 `&`）；
  - `[const ref y]` / `[const ref x = expr]`：目标必须是 `MutablePlace` 或 `ConstPlace`（禁止绑定临时右值及 `#[packed]` 字段及其内联嵌套成员），闭包体内按 `ConstPlace` 传播只读性（值类型深度只读，`class` 槽位不可重绑定但可修改其 `var` 字段，见 [`place-const-ref-view`](03-memory-and-ownership.md#place-const-ref-view)）；
  - **`self` 捕获约束**：在 `class` 实例方法中禁止 `[ref self]`（按值捕获 `[self]` 即可访问并修改 `var` 字段）；在 `const ref self` 方法中禁止 `[ref self]`。
- **`IsStackOnly` 禁擦除与静态逃逸拦截**：
  - 含 `[ref]` / `[const ref]` 捕获的匿名闭包恒为 **`IsStackOnly`**（见 [`mem-stack-only`](03-memory-and-ownership.md#mem-stack-only)），**严格禁止擦除装箱至 `func(...) -> R`、禁止存入 `class` 字段 / 运行期全局变量 / 动态容器**，仅限在栈上直接调用或作为同步泛型回调传给 `template[F: type]`（如需可逃逸的共享可变回调，改为按值捕获 GC `class` 引用）；
  - 编译器对直接 `return` 含局部栈引用捕获的闭包或将内层块 / 循环体局部栈引用捕获闭包赋给更外层 / 同块更早声明的变量等必悬垂模式按 [`escape-static-checks`](03-memory-and-ownership.md#escape-static-checks) 直接**报编译错误**（借用 GC 堆 `class` 内部字段的引用捕获槽位于栈上，由 GC StackMap 托管内部指针保活与随迁，见 [`mem-quadrant`](03-memory-and-ownership.md#mem-quadrant) 与 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)）；超出过程内边界时（如经不透明途径超期调用指向已销毁栈槽的闭包）属 UB（[`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）。
- **冗余告警**：非泛型处显式以 `[const ref c]` 捕获 `class` 变量合法，但编译器发出冗余告警。
