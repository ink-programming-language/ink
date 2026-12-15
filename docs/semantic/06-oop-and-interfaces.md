# 06. 面向对象、值类型接口、`interface` 与 `extend` `[DONE]`

本册定义 `class` 单继承与虚分派机制、值类型（`struct` / `enum` / `union`）的无继承约定与接口实现、`interface` 的运行期存在形态（引用型 `&Interface` / `&const Interface` 与指针型 `*Interface` / `*const Interface`）与对象安全条件，以及 `extend` 的包级孤儿规则、非重叠冲突检查与可见性。

- **前置参考**：[02-types-and-conversions.md](02-types-and-conversions.md)（多态隐式转换）、[03-memory-and-ownership.md](03-memory-and-ownership.md)（RAII 值/内联内存模型与 `new` / `delete`）、[07-generics.md](07-generics.md)（两阶段模板检查、`where` 约束与参数包）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`TopLevelTypeDecl`、`StructDeclCore`、`ClassDeclCore`、`EnumDeclCore`、`UnionDeclCore`、`InterfaceDeclCore`、`ExtendDecl`、`BaseClause`、`GenericArg`）

---

## 1. `class` 继承与虚分派

### class-inherit-vdispatch

**单基类继承、默认虚分派与 `#[override]` / `#[final]`** `[DONE]`

- `class` 支持**单基类继承 + 多接口实现**；基类必须为非 `#[final]` 的其他 `class`（禁止继承 `struct` / `enum` / `union`）。`class` 采用内联值/RAII 布局（含 `vptr`），跨继承层的多态传递通过 `&Base` / `&const Base` 或 `*Base` / `*const Base` 完成，禁止按值对象切片（见 [`mem-class-raii`](03-memory-and-ownership.md#mem-class-raii) 与 [`conv-implicit-polymorphic`](02-types-and-conversions.md#conv-implicit-polymorphic)）。
- `class` 主定义内声明的 `public`、非 `static`、非 `comptime`、使用 `&self` 或 `&const self` 的非泛型普通实例方法**默认采用虚分派（动态绑定）**；编译器不设 `#[virtual]` 属性。
  - **显式可见性提示**：由于省略可见性默认为 `private`（[`basic-vis-default`](01-basic-concepts.md#basic-vis-default)）且 `private` 方法强制静态派发（[`class-dispatch-static`](#class-dispatch-static)），所有希望被派生类覆写的虚方法均须显式标注 `public`（同模块继承亦同）；
  - **隐式虚析构 `__deinit__`**：所有 `class` 的析构函数 `func __deinit__(&self) -> void`（无论用户显式定义还是编译器自动合成）均**隐式采用虚分派**，使经 `delete basePtr` 释放派生类时按实际动态类型由派生类向基类自动链式析构（见 [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete) 与 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)）；**禁止**在 `__deinit__` 上标注 `#[override]` 或 `#[final]`；
  - **按值 `self` 方法不参与虚分派**：按值接收者 `self` 会消耗/搬移固定尺寸对象，仅允许声明在 `#[final]` `class` 上（见 [`call-param-class-self`](04-calls-and-lifecycle.md#call-param-class-self)），不进入虚表且不可覆写。
- **覆写与配套内置属性**（见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)）：
  - **`#[override]`（覆写强制显式标注）**：派生类覆写基类虚方法**必须显式标注 `#[override]`**（漏标直接报编译错误，防止意外同名冲突或静默覆写）；未命中基类虚方法或签名不兼容同样报编译错误：
    - **签名逐项严格一致**：除可见性须保持 `public`、接收者修饰符（`&self` vs `&const self`）严格一致、返回类型严格一致（不做协变返回）外，所有非 `self` 形参的**个数、静态类型（含按值 `T` / `&T` / `&const T` 区分，见 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)）与命名参数标签**均须与基类虚方法逐项严格一致；因命名参数标签与实例方法接收者可变性（`&self` vs `&const self`）参与 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 重载区分，派生类未标 `#[override]` 且仅命名参数标签不同、或仅 `&self` vs `&const self` 不同者视作新增重载，与继承的基类方法共存（各自拥有独立虚槽位）；若派生类未标 `#[override]` 且仅非 `self` 形参的传值/引用修饰符不同，按 [`basic-overload-excluded`](01-basic-concepts.md#basic-overload-excluded) 直接报编译错误；
    - **默认实参禁写与基类继承**：标注 `#[override]` 的派生类方法**禁止**为任何形参声明默认值 `= Expr`（无论基类对应形参原本有无默认值）；无论通过基类还是派生类静态类型调用该虚方法，省略实参时均统一继承并采用**首次引入该虚方法的基类声明**上的默认实参（在该基类定义作用域中解析，并于每次调用点按需重新求值，见 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable)）；
  - **`#[final]`**：标注在虚方法上时禁止派生类继续覆写该方法；标注在 `class` 声明上时禁止该类被任何其他 `class` 继承；禁止标注在 `struct` / `enum` / `union` / `interface`、`__deinit__` 或静态派发方法上。

```ink
class Base {
    public func f(&const self, x: i32 = 10) -> void {}
    public func inc(&self, v: &i32) -> void { v += 1; }
}

class Derived : Base {
    #[override]
    public func f(&const self, x: i32) -> void {}         // OK: 签名与接收者修饰符逐项一致，沿用 Base.f 的默认实参 10
    // #[override] public func f(&self, x: i32) -> void {}          // Error: &const self vs &self 不一致
    // #[override] public func f(&const self, x: i32 = 20) -> void {} // Error: #[override] 禁止声明默认值
    // #[override] public func f(&const self, x: &i32) -> void {}   // Error: 形参类型按值 i32 vs &i32 不一致
    // #[override] public func f(&const self, y: i32) -> void {}    // Error: 命名参数标签 x vs y 不一致
    public func f(&const self, y: i32) -> void {}         // OK: 未标 #[override] 且标签不同，作为新重载与 Base.f(x:) 共存
    // public func inc(&self, v: i32) -> void {}          // Error: 禁止仅靠按值与引用类型（i32 vs &i32）与继承方法重载

    #[override]
    public func inc(&self, v: &i32) -> void { v += 2; }   // OK: 接收者与形参签名逐项一致
}
```

### class-dispatch-static

**静态派发边界** `[DONE]`

- `private` 方法、`static` 方法、`__init__` 构造器、`__copy__` 拷贝协议方法、`#[final]` `class` 的按值 `self` 方法、**`template[...]` 泛型实例方法**、**`comptime` 实例方法**，以及通过 `extend` 为 `class` 追加的方法一律采用**静态派发**（按接收者静态类型直接静态派发或单态化），不进入定长虚表（vtable）且不改变原有 `class` 的 vtable 布局，禁止标注 `#[override]` 或 `#[final]`（注：`__deinit__` 为例外，对 `class` 隐式虚分派且同样禁止标注 `#[override]` 或 `#[final]`）。
- 通过 `super.f(...)` 发起的基类方法调用同样绕过虚分派，按 [`class-super-dispatch`](#class-super-dispatch) 执行非虚静态直接分派。

### class-super-dispatch

**`super` 成员访问与非虚静态分派** `[DONE]`

对应 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf) `SuperExpr ::= 'super' ( '.' DeclName | '(' ArgumentList? ')' )`（其中 `__init__` 体首的基类构造调用 `super(...)` 见 [`init-definite`](04-calls-and-lifecycle.md#init-definite)），`super.DeclName`（含动态成员 `super.$(Expr)`）遵循以下确定性语义：

- **禁止孤立作值**：`super` 仅限用于 `super.DeclName`（含 `super.$(Expr)`）与 `__init__` 体首 `super(...)`，**不得**单独作为值表达式、赋值目标、函数实参、`&super` 取址目标、`is` / `!is` 类型测试或显式转换原语操作数。
- **允许上下文边界**：
  - 仅允许出现在**声明了直接基类的 `class` 主定义**内部的非 `static` 实例方法（含 `__init__`、`__deinit__`、普通实例方法、`template[...]` 泛型实例方法与 `comptime` 实例方法）以及这些方法体内的 `defer` 语句中；
  - 在实例方法内部的 `lambda` 闭包中，遵循显式捕获原则（[`closure-type-anon`](04-calls-and-lifecycle.md#closure-type-anon)）：仅当该闭包显式捕获了 `self`（`[&self]` / `[&const self]`，见 [`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref)；或 `#[final]` 按值 `self` 方法中的 `[self]`）时允许使用 `super.member`（静态查找起点仍为最内层封闭 `class` 的直接基类，接收者即被捕获的 `self`）；未显式捕获 `self` 时禁止使用 `super`；
  - 在无直接基类的 `class`、`static` 方法、局部函数 `LocalFuncDecl`（按 [`drop-defer-control`](04-calls-and-lifecycle.md#drop-defer-control) 禁止捕获外层 `self`）、嵌套类型定义内部方法、`extend` 块（含 `extend Derived` 与 `extend Derived : Iface`）、`struct` / `enum` / `union`、`interface` 默认实现（见 [`iface-class-ref-self`](#iface-class-ref-self)）以及顶层函数中，一律禁止使用 `super`。
- **绕过虚分派（非虚静态直接分派）**：
  - `super.f(...)` **绕过运行期虚表（vtable）动态分派，采用非虚静态直接分派**：编译期以**当前 `class` 的直接基类**作为查找起点，沿 `class` 基类继承链向上收集可见的同名实例方法候选（涵盖直接基类及其祖先 `class` 的虚方法、非虚实例方法、泛型实例方法、`comptime` 实例方法、基类继承的接口默认实现，以及当前作用域可见的针对直接基类或其祖先类的 `extend` 方法；不包含当前类及其更深派生类的 `#[override]`、新增重载或 `extend` 方法），经 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable)–[`call-overload-tiebreak`](04-calls-and-lifecycle.md#call-overload-tiebreak) 选定唯一候选后，**静态锁定至直接基类视图下的具体实现并直接调用**（若直接基类未覆写该虚方法，则静态锁定至沿继承链向上最近定义或覆写该方法的祖先实现或接口默认实现，不按 `self` 的运行期动态类型向下分派至派生类覆写）；
  - **被调基类方法内部仍维持正常多态**：`super.f(...)` 仅对该次调用本身绕过虚分派；进入目标基类方法体后，其内部通过 `self.g(...)` 发起的虚方法调用仍按 `self` 的实际运行期动态类型正常执行虚分派（构造期遵循 [`init-definite`](04-calls-and-lifecycle.md#init-definite) 指向已完成确定性初始化的最高类级别虚表；析构期遵循 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate) 逐层回退虚表）。
- **默认实参、实例成员访问与禁止项**：
  - **默认实参**：`super.f(...)` 省略带默认值的实参时，对虚方法沿用 [`class-inherit-vdispatch`](#class-inherit-vdispatch) 与 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable) 统一规则，取**首次引入该虚方法的基类声明**上的默认实参（在该基类定义作用域解析并于调用点按需重新求值）；对非虚方法取被选定重载声明上的默认实参；
  - **实例字段与动态成员**：`super.field` 与 `super.$(Expr)`（见 [`meta-quote-hygiene`](08-comptime-and-metaprog.md#meta-quote-hygiene)）从直接基类起沿基类继承链查找可见的实例字段或实例方法，遵守 [`basic-vis-default`](01-basic-concepts.md#basic-vis-default) 模块级 `private` 访问控制；在 `&self` 方法中基类 `var` 实例字段归属 `MutablePlace`、`const` 非引用字段归属 `ConstPlace`；在 `&const self` 方法中所有经 `super` 访问的基类字段统一遵守 [`place-const-value`](03-memory-and-ownership.md#place-const-value) 深度只读语义（`&T` 引用字段按 [`place-const-ref-view`](03-memory-and-ownership.md#place-const-ref-view) 浅绑定规则处理）；
  - **禁止 `static` 成员与显式 `__init__` / `__deinit__`**：`super` 仅访问实例成员，禁止经 `super.staticMember` 访问基类 `static` 字段或 `static` 方法（应以基类名限定写作 `Base.staticMember`），亦禁止经 `super.__init__(...)`、`super.__deinit__()` 或 `super.$("__init__")(...)` / `super.$("__deinit__")()` 直接调用构造器或析构器（见 [`init-syntax-scope`](04-calls-and-lifecycle.md#init-syntax-scope) 与 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)）；
  - **构造期未就绪边界**：在派生类 `__init__` 中，遵循 [`init-definite`](04-calls-and-lifecycle.md#init-definite)：`super(...)` 实参求值期间禁止访问 `super`；在基类与本级所有必需实例字段完成确定性初始化之前，禁止调用 `super.method(...)`（未就绪期统一禁止经 `self` 或 `super` 发起实例方法调用或传出 `self`，且此时对象虚表仍维持直接基类级别；本级全部必需字段就绪并切换至本级虚表后方可调用 `super.method(...)`，此时目标基类方法内部经 `self` 发起的虚分派指向本级虚表，不向下分派至更深层尚未初始化的派生类）。

```ink
class GrandBase {
    public func tag(&const self) -> string { return "GrandBase"; }
    public func describe(&const self) -> string { return self.tag(); }
    public static func kind() -> string { return "G"; }
}

class Base : GrandBase {
    #[override]
    public func tag(&const self) -> string { return "Base"; }

    public func callGrand(&const self) -> string {
        return super.tag();      // 静态直调 GrandBase.tag（即使运行时 self 为 Derived，也不回落至 Derived.tag）
    }
}

class Derived : Base {
    #[override]
    public func tag(&const self) -> string {
        return super.tag() + "->Derived";              // OK: 绕过虚分派直调 Base.tag，不引发无限递归
    }

    public func demo(&const self) -> void {
        _ = super.describe();                          // OK: 非虚进入 GrandBase.describe，但其内部 self.tag() 仍虚分派至 Derived.tag
        const f = lambda[&const self]() => super.tag(); // OK: 显式捕获 &const self 后允许使用 super
        // const bad1 = lambda() => super.tag();       // Error: 未显式捕获 self 禁止使用 super
        // _ = super.kind();                           // Error: super 禁止访问 static 成员（应写作 Base.kind()）
        _ = f();
    }
}
```

---

## 2. 值类型的无继承约定与多态分工

### value-no-inherit

**值类型无继承与零开销值布局** `[DONE]`

- **禁止值类型继承**：`struct`、`enum`、`union` **均不支持类型继承**，禁止继承任何 `struct` 或 `class`；其 `BaseClause` 仅允许列出所实现的 `interface`（支持多 `interface` 实现）。
- **零开销值布局**：所有 `struct` 均**无隐藏虚表指针（无 vptr）**，天然保持零开销值布局并完全兼容 `#[repr("C")]`（见 [`layout-repr-c`](09-layout-and-ffi.md#layout-repr-c)）。
- **多态与复用分工**：
  1. **开放式继承树与运行期虚分派**：使用 `class`（内联按值布局，经 `&Base` / `&const Base` 或 `*Base` / `*const Base` 多态传递，配合 `new` / `delete` 或标准库智能指针管理堆生命周期，见 [`class-inherit-vdispatch`](#class-inherit-vdispatch)）；
  2. **开放式跨类型零开销静态派发**：使用 `struct`、`class`、`enum`、`union` 实现 `interface` 并配合泛型 `where (T is Iface)` 走零开销单态化静态派发；
  3. **跨类型运行期动态派发（接口存在类型）**：短寿命非空借用使用引用存在类型 `&Interface` / `&const Interface`；需要可空、可重绑、存入异构集合（如 `List[*Interface]`）、由 `new` / `delete` 或标准库智能指针（如 `UniquePtr[Interface]`）管理堆生命周期或跨越 AOT / InkVM 动态边界时，使用指针存在类型 `*Interface` / `*const Interface`（见 [`iface-polymorphism`](#iface-polymorphism)）；
  4. **紧凑标签分派与底层自定义动态派发**：纯标量 `enum` 作为判别标签配合 `if` 分流，或配合无标签 `union` / `*T` + 静态 VTable 结构体组合（可由 `comptime` 反射自动生成）；字段复用通过首字段组合、方法复用通过 `interface` 默认方法或 `@decorator` 委托完成。

---

## 3. `interface` 运行期存在类型与对象安全

### iface-polymorphism

**静态约束单态化、引用存在类型与指针存在类型（`&Interface` / `*Interface`）** `[DONE]`

`interface` 同时支持编译期静态泛型约束与运行期多态（存在类型），且严格保证**零隐式堆分配**：

- **静态泛型约束（所有实现类型通用）**：`struct`、`class`、`enum`、`union` 及经 `extend` 扩展的内置类型均可实现 `interface`，用于 `where (T is Drawable)` 泛型约束、`for-in` 等编译期协议与条件 `extend` 时走零开销单态化静态派发。
- **禁止无包装按值 `Interface` 类型**：由于不同实现类型的内存尺寸各异，**禁止**将裸 `Interface` 直接用作局部变量类型、字段类型、按值形参、返回类型或 `new Interface(...)` 目标（例如 `var d: Drawable = ...;` 直接报编译错误）。满足对象安全条件（[`iface-object-safety`](#iface-object-safety)）的 `interface` 在运行期提供以下两种对称的存在类型形态（槽位 ABI 见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)，转换入口见 [`conv-implicit-polymorphic`](02-types-and-conversions.md#conv-implicit-polymorphic)）：
  1. **引用存在类型（`&Interface` / `&const Interface`）**：
     - 与一般引用类型 `&T` / `&const T` 一致（不可空、不可重绑定），允许出现在函数 / 方法形参、局部变量（`const d: &const Drawable = p;`）、`struct` / `class` 实例字段（字段须标 `const`）、`tuple` 元素及函数返回类型中，运行期表示为双槽非拥有胖指针 `{data_ptr, vtable_ptr}`；
     - **支持任意实现该接口的类型 `T`**（`struct`、`class`、`enum`、`union`、内置类型，以及 `*T` / `*Interface` 解引用或子接口引用），零拷贝、零堆分配直绑；
     - `&Interface` 要求目标为 `MutablePlace` 且允许调用接口的 `&self` 与 `&const self` 方法（不可重绑，且因动态尺寸未知禁止对 `&Interface` 整体赋值或 `move`）；`&const Interface` 接受任意地点且仅允许调用 `&const self` 方法；不触发额外析构（局部 `const d: &const Interface = tempExpr;` 按 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime) 将临时对象寿命延长至 `d` 离开作用域）。
  2. **指针存在类型（`*Interface` / `*const Interface`，含可空 `?*Interface` / `?*const Interface`）**：
     - 与一般指针类型 `*T` / `*const T` 对称（可空、可重绑定、可存入 `List[*Interface]` / 字段 / 全局变量，并支持跨越 AOT / InkVM 动态边界 [`ffi-aot-vm-boundary`](09-layout-and-ffi.md#ffi-aot-vm-boundary)），运行期表示为双槽非拥有胖指针 `{data_ptr, vtable_ptr}`（可空形态以 `data_ptr == 0` 表示），其中 `.rodata` 静态虚表除全部接口方法槽位外，还内嵌**类型擦除析构释放槽（drop thunk）**；
     - **零重分配向上转型**：`*T`（任意满足 `T is Interface` 的具体类型指针，包括 `new ConcreteType(...)` 产出的堆指针与普通 `&x` 指针）或 `*SubIface` 均可隐式转为 `*Interface` / `*const Interface`，`*const T` / `*const SubIface` 隐式转为 `*const Interface`；
     - **单层自动解引用与 `delete` 确定性析构**：`p.method(...)` / `p?.method(...)` 单层自动解引用分派接口方法（`*Interface` 允许 `&self` 与 `&const self`，`*const Interface` 仅允许 `&const self`）；对经由 `new` 分配并转型的可变指针 `p: *Interface` / `?*Interface` 执行 `delete p;` 时，经 `.rodata` 虚表释放槽确定性调用具体类型的 `__deinit__` 并释放堆内存（`null` 时无操作，见 [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete)）；
     - 需要 RAII 自动管理异构堆对象所有权时，标准库或用户可直接用普通 `struct` + `__deinit__`（内部持有 `?*Interface` 并在 `__deinit__` 中 `delete`）封装智能指针，无需编译器特殊装箱类型。
- **运行期类型检查与向下转型**：
  - 对引用存在类型 `&const Interface` / `&Interface`：使用 `x is ConcreteType` 或 `x is SubIface` / `x is OtherIface` 执行动态类型测试（见 [`op-type-test-is`](05-expressions-and-flow.md#op-type-test-is)）；
  - 对指针存在类型 `*Interface` / `*const Interface`（及可空形态）：使用 `p is *ConcreteType` / `p is *SubIface` / `p is *OtherIface` 执行动态类型测试，并使用 `dynCast[*ConcreteType](p)` / `checkCast[*ConcreteType](p)` 执行动态指针转型（对静态不可能实现目标接口的无关类型直接按静态不可达 / 类型错误诊断）。

```ink
interface Drawable {
    func draw(&const self) -> void;
}

struct Point : Drawable {
    public var x: f32;
    public var y: f32;
    public func draw(&const self) -> void {}
}

func renderOnce(d: &const Drawable) -> void {
    d.draw();                            // OK: 零堆分配引用存在类型分派
}

func existentialDemo(items: &List[*Drawable]) -> void {
    const p = Point(x = 1.0, y = 2.0);
    const view: &const Drawable = p;     // OK: 局部零堆分配直绑 &const Drawable
    view.draw();
    renderOnce(p);                       // OK: struct 零堆分配直绑 &const Drawable

    // var bad: Drawable = p;            // Error: 禁止无包装按值 Interface 类型
    const d: *Drawable = new Point(x = 1.0, y = 2.0); // OK: new 分配并隐式向上转型为 *Drawable
    renderOnce(*d);                      // OK: *Drawable 解引用绑定 &const Drawable
    const maybePt: ?*Point = dynCast[*Point](d);
    if (maybePt != null) {
        _ = checkCast[*Point](maybePt).x; // OK: dynCast + checkCast（或直接 maybePt?.x）访问具体字段
    }
    items.push(d);                       // OK: 存入异构指针容器（容器清理时逐项 delete 经虚表释放槽销毁 Point）
}
```

### iface-object-safety

**对象安全规则（Object Safety）** `[DONE]`

仅满足以下**全部三条条件**（覆盖本接口及其全部父接口）的 `interface` 才允许用作运行期存在类型（`&Interface` / `&const Interface` 与 `*Interface` / `*const Interface`），否则仅允许用作静态泛型 `where` 约束：

1. **无未绑定关联类型且无 GAT**：不包含未绑定的关联类型 `assoc`，且不包含泛型关联类型（GAT，如 `template[T: type] assoc Rebind;`——GAT 无法在类型实参中绑定为单一具体类型）；若所有普通关联类型均已在类型实参中通过命名泛型实参绑定（如 `Iterator[Item = i32]`、`Converter[i32, Out = string]`），或接口本身无关联类型，则满足条件（注：普通下标访问处禁止使用命名 `GenericArg`）；
2. **无泛型实例方法且无按值消耗 `self` 的实例方法**：不包含带 `template[...]` 的非 `comptime` 实例方法（单态化模型下无法为开放泛型实例方法生成定长 vtable 槽位），且所有非 `comptime` 运行期实例方法的接收者必须为 `&self` 或 `&const self`（禁止按值 `self`，因为存在类型通过 `{data_ptr, vtable_ptr}` 间接分派，无法按值搬移编译期尺寸未知的具体实现对象）；
3. **非 `Self` 依赖接口且归一化后非接收者签名不残留 `Self`**：接口本身不得为 [`iface-self-inheritance`](#iface-self-inheritance) 定义的 **`Self` 依赖接口**，且在完成条件 1 的普通关联类型绑定，并对方法签名中所有已绑定的关联类型投影（如 `Self.Item`、`implOf[Self, SuperIface].Item` 及其所在的复合类型如 `?Self.Item`）执行归一化替换后，非 `comptime` 实例方法除首参接收者 `&self` / `&const self` 外，其余形参类型与返回类型（包括 `Self`、`&Self`、`&const Self`、`?Self` 或复合类型中的 `Self`）**均不得残留依赖具体实现类型的 `Self`**（防止存在类型调用端传入不同具体实现类型或返回未知具体类型破坏类型安全，并保证所有对象安全接口的运行期动态测试 `is`、存在类型虚表身份与编译期 `T is Iface` 完全一致）。

- **对象安全检查顺序与关联类型投影归一化**：判定存在类型（如 `Iterator[Item = i32]`）是否满足条件 3 时，语义分析按以下顺序执行：
  1. 先校验该接口（含全部父接口链）是否属于 [`iface-self-inheritance`](#iface-self-inheritance) 定义的 `Self` 依赖接口（若是，直接判定非对象安全，例如含 `static func create() -> Self;` 或 `assoc Builder : ListLiteralBuilder[Output = Self];` 的接口）；
  2. 完成接口（含父接口）所有普通关联类型的显式绑定（如 `Item = i32`）；
  3. 将各非 `comptime` 实例方法签名中所有已绑定的关联类型投影归一化为绑定后的具体类型（含复合类型内部及可继续归一化的链式投影）；
  4. 检查归一化后的非接收者形参类型与返回类型中是否仍存在 `Self`。例如在 `Iterator[Item = i32]` 中，`-> Self.Item` 归一化为 `-> i32`、`-> ?Self.Item` 归一化为 `-> ?i32` 均满足对象安全；而 `-> Self`、`-> ?Self` 与 `&Self` / `&const Self` 归一化后仍依赖具体实现类型 `Self`，一律禁止。
- **`static` 与 `comptime` 方法屏蔽规则**：接口中**不含独立 `Self`**（即不使接口成为 `Self` 依赖接口）的 `static` 方法与 `comptime` 方法（含 `comptime` 实例方法与 `comptime` 泛型方法）均**不破坏对象安全、不纳入存在类型 vtable**；在运行期存在类型视角下自动屏蔽所有 `static` 与 `comptime` 方法（仅暴露运行期实例方法），接口的 `static` 与 `comptime` 方法仅允许通过具体实现类型或静态泛型约束 `where (T is Iface)` 静态 / 编译期调用。若某接口既需运行期存在类型多态又需 `static func create() -> Self` 一类 `Self` 依赖能力，应将运行期多态接口与 `Self` 依赖子接口拆分（如 `interface DrawableFactory : Drawable { static func create() -> Self; }`，其中 `Drawable` 保持对象安全且随继承传递）。

### iface-class-ref-self

**`interface` 方法签名兑现、接收者（`&self` / `&const self`）与默认实参边界** `[DONE]`

实现类型（`struct` / `class` / `enum` / `union` 主定义或 `extend T : Iface`）兑现 `interface` 方法时，对接收者 `self`、非 `self` 形参、返回类型与默认实参遵守以下统一契约：

- **接收者 `self` 统一严格一致**：
  - **所有实现类型（`struct`、`class`、`enum`、`union` 及内置类型 `extend`）一视同仁**——接收者修饰符必须与接口声明**严格一致**：接口的 `&self` 须以 `&self` 兑现（原地可变借用），`&const self` 须以 `&const self` 兑现（强制深度只读），按值 `self` 须以 `self` 兑现（注：按 [`call-param-class-self`](04-calls-and-lifecycle.md#call-param-class-self) 与 [`iface-object-safety`](#iface-object-safety)，含非 `comptime` 按值 `self` 实例方法的接口仅允许由无派生类的封闭类型如 `struct` / `enum` / `union` / `#[final] class` 实现，且该接口不满足对象安全）。
- **非 `self` 形参、返回类型与命名参数标签逐项严格一致**：
  - 无论实例方法还是 `static` 方法，实现声明中所有非 `self` 形参的**个数、静态类型（含按值 `T` / `&T` / `&const T` 区分，经 `Self` 与关联类型投影归一化后，见 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)）、形参包形态（`...`）与命名参数标签**以及**返回类型**（不做协变返回）均须与接口声明**逐项严格一致**；
  - 方法的 `static` / `comptime` 属性以及泛型模板头（类型/值参数种类与约束）同样须与接口声明逐项一致。
- **`interface` 方法默认实参边界**：
  - **`interface` 声明禁止形参默认值**：`interface` 体内声明的方法（含抽象方法与带函数体的默认方法）**禁止**为任何形参书写默认值 `= Expr`（避免多接口共用实现时出现默认值菱形冲突及接口/实现视角语义分裂；接口协议如需提供缺省实参快捷入口，在接口内声明转发至全参方法的默认方法重载即可）；
  - **实现侧默认值与接口视角隔离**：实现类型在自身具体方法上声明的形参默认值不影响接口协议匹配；通过接口视角（存在类型、`where (T is Iface)` 泛型约束、`Iface.method(...)` 或 `implOf[T, Iface].method(...)`）调用时始终按接口声明签名检查实参（无默认值），通过具体类型（及其派生 `class`）视角调用时按该具体类型声明及其继承规则（[`class-inherit-vdispatch`](#class-inherit-vdispatch)）补全默认值。
- **泛型与存在类型调用边界**：
  - 无论通过泛型约束（`where (T is Iterator)`）、存在类型（`&Interface` / `&const Interface` / `*Interface` / `*const Interface`）还是具体类型（`struct` / `class` / `*T`）调用接口方法，均统一遵守接收者可变性规则：调用 `&self` 方法要求接收者为 `MutablePlace`（例如 `*const Iterator[Item = i32]` 或 `&const` 视图不可调用 `it.__next__()`）；调用 `&const self` 方法接受 `MutablePlace`、`ConstPlace` 或 `Rvalue`。
- **接口默认实现与可见性**：
  - 带函数体的 `interface` 默认实现（以及裸模板类型参数 blanket `extend T : Iface` 实现）中，即使方法签名为 `&self`，亦禁止对 `self` 变量本身执行整体重新赋值（`self = ...`）或 `move(self)`（防止用于非 `#[final]` `class` 或存在类型时触发对象切片或留下空洞），且禁止使用 `super`（`super` 仅用于带直接基类的 `class` 主定义实例方法，见 [`class-super-dispatch`](#class-super-dispatch)）；默认实现可自由调用本接口及父接口声明的其他方法与关联类型；
  - 通过接口视角（存在类型、静态泛型 `where (T is Iface)` 或 [`iface-disambig`](#iface-disambig) 限定调用）访问接口方法时遵循所属接口的可见性。

### iface-self-inheritance

**`Self` 依赖接口的判定与 `class` 继承封闭边界** `[DONE]`

由于 `class` 虚方法覆写不做协变返回（[`class-inherit-vdispatch`](#class-inherit-vdispatch)）且基类兑现带 `Self` 的接口时会将 `Self` 固定归一化为基类自身（如 `Animal.clone(&const self) -> Animal`），若可继承基类 `Animal` 实现 `Clone` 而派生类 `Dog : Animal` 自动继承 `Dog is Clone`，在泛型 `where (T is Clone)` 中调用 `value.clone()` 将破坏类型健全性；而若让派生类悄悄丢失基类接口再靠独立 `extend` 补丁修复，又会造成同名裸调用歧义与继承模型割裂。为从根源上保证“**基类实现的每一个接口都无条件沿 `class` 继承链传递给派生类**”，Ink 对 `Self` 依赖接口实施简洁的封闭划界：

- **`Self` 依赖接口的确定性判定**：
  - 对接口 `I`（递归覆盖本接口及其全部父接口链，在完成接口自身 `TemplateHeader` 实参代入、成员级编译期展开并完全展开透明 `using` 类型别名后），检查除**实例方法首参接收者 `self` / `&self` / `&const self`**与**纯关联类型投影基底 `Self.Assoc` / `implOf[Self, Super].Assoc`**之外的以下任意契约位置（递归检查复合类型、泛型实参、命名关联类型绑定与投影内实参，如 `?Self`、`*Self`、`Self.Rebind[Self]`、`Super[Self]`、`Output = Self`）：
    1. 任意方法（含实例方法、`static` 方法、`comptime` 方法与泛型方法，无论是否有默认实现）的非接收者形参类型、返回类型、方法 `TemplateHeader` 与 `WhereClause`；
    2. 接口的父接口列表 `BaseClause`（含父接口泛型实参与命名关联类型绑定）；
    3. 关联类型 `assoc`（含 GAT）的接口上界 `BaseClause`、`WhereClause` 与 GAT 的 `TemplateHeader`（`InterfaceAssocTypeDecl` 中仅作缺省实现的 `= Expr` 默认类型右值不构成接口契约约束，不计为 `Self` 依赖）；
    4. 接口体内部条件、迭代表达式或动态拼接表达式直接引用独立 `Self` 的成员级编译期结构（`ComptimeInterfaceIf` / `ComptimeInterfaceFor` / `SpliceDecl`）。
  - 只要上述任一位置出现独立 `Self`，即判定 `I` 为 **`Self` 依赖接口**（典型示例：`Clone` 的 `func clone(&const self) -> Self;`、`Equatable` 的 `func eq(&const self, other: &const Self) -> bool;`、`Default` 的 `static func default() -> Self;`、`FromListLiteral` 的 `assoc Builder : ListLiteralBuilder[Output = Self];`）；否则判定为**非 `Self` 依赖接口**（典型示例：`Drawable`、`ToString`、仅通过纯基底 `Self.Item` / `Self.Iter` 投影引用关联类型的 `Iterator` / `Iterable` / `ListLiteralBuilder`，以及用显式泛型参数代替 `Self` 的 CRTP 接口 `CloneAs[U]`）。
- **禁止非 `#[final]` 的可继承 `class` 实现 `Self` 依赖接口**：
  - **`Self` 依赖接口仅允许由无子类的封闭类型实现**：仅 **`struct`、`enum`、`union`、内置类型（`extend`）以及显式标注 `#[final]` 的 `class`** 允许实现 `Self` 依赖接口 `I`；
  - 对未标注 `#[final]` 的可继承 `class` 在主定义 `class Base : I` 或独立 `extend Base : I` 中声明实现 `Self` 依赖接口 `I` 时，直接报编译错误（若某泛型 blanket `extend` 实现 `Self` 依赖接口，则仅对非可继承类类型生效，尝试在非 `#[final] class` 上满足或实例化该实现时视为不满足 / 报类型错误）；
  - **可继承 `class` 体系的推荐建模**：对开放继承树需要多态克隆或工厂构造时，直接声明返回基类指针或对象安全接口指针（或标准库智能指针）的普通虚方法（如 `interface Cloneable { func clonePtr(&const self) -> *Cloneable; }` 或基类虚方法 `public func clonePtr(&const self) -> *Animal`），或在无需继续派生的叶子实体类上显式标注 `#[final]` 后实现 `Self` 依赖接口。
- **非 `Self` 依赖接口随 `class` 继承无条件自动传递**：
  - 由于可继承 `class` 所能实现的全部接口均为非 `Self` 依赖且不含按值 `self` 的接口，若基类 `Base` 已实现任意接口 `I`（经主定义 `class Base : I`、`extend Base : I` 或命中 `Base` 的 blanket `extend`），则其全部派生类 `Derived : Base` **无条件自动满足 `Derived is I`**，直接继承 `Base` 的接口实现、关联类型绑定与存在类型虚表（派生类可通过 `#[override]` 覆写基类虚方法定制多态行为）；
  - 禁止为 `Derived` 在主定义或独立 `extend Derived : I` 中再次重复实现基类已实现的接口 `I`（见 [`extend-orphan`](#extend-orphan)）；
  - **与对象安全的一致性**：所有 `Self` 依赖接口均不满足 [`iface-object-safety`](#iface-object-safety)，禁止用作运行期存在类型（`&I` / `&const I` / `*I` / `*const I`）、运行期 `expr is I` 或 `dynCast` / `checkCast` 目标，保证运行期动态测试与编译期 `T is I` 永不分裂。

```ink
interface Clone {
    func clone(&const self) -> Self;             // 非接收者返回类型含独立 Self -> Self 依赖接口
}

interface Cloneable {
    func cloneNode(&const self) -> *Cloneable;   // 不含独立 Self -> 非 Self 依赖且对象安全
}

struct Vec2 : Clone {                            // OK: 值类型无继承，允许实现 Self 依赖接口
    public var x: f32;
    public var y: f32;
    public func clone(&const self) -> Vec2 { return self; }
}

#[final]
class Config : Clone {                           // OK: #[final] class 无派生类，允许实现 Self 依赖接口
    public var name: string = "default";
    public func clone(&const self) -> Config {
        var c = Config();
        c.name = self.name;
        return c;
    }
}

// class Animal : Clone { ... }                  // Error: iface-self-inheritance（非 #[final] class 禁止实现 Self 依赖接口 Clone）

class Node : Cloneable {                         // OK: 可继承 class 实现非 Self 依赖接口，所有派生类无条件自动继承
    public func cloneNode(&const self) -> *Cloneable { return new Node(); }
}

class SpriteNode : Node {
    #[override]
    public func cloneNode(&const self) -> *Cloneable { return new SpriteNode(); }
}
```

### iface-disambig

**多接口同名方法与关联类型冲突消歧** `[DONE]`

为避免不同第三方包接口因方法名或关联类型名碰撞而导致类型无法同时实现两套协议，同时坚持零隐式堆分配静态派发原则（[`iface-polymorphism`](#iface-polymorphism)），Ink 采用独立 `extend` 隔离实现 + 接口限定消歧规则：

- **定义侧**：
  - 允许同一类型通过独立的 `extend S : I1 { ... }` 与 `extend S : I2 { ... }` 同时实现包含同名方法或同名 `assoc` 的两个接口；
  - 若在类型主定义 `struct/class S : I1, I2 { ... }` 中同时实现两接口：按 [`iface-class-ref-self`](#iface-class-ref-self) 签名完全一致的同名方法可共用同一份实现；若存在形参类型（含按值与引用）或返回类型冲突、不同父接口同名默认方法菱形冲突或同名 `assoc` 冲突，必须显式覆写（仅不同父接口同名默认方法冲突时适用）或拆至独立的 `extend S : I1` / `extend S : I2` 块中分别兑现（否则报编译错误）。
- **调用与引用侧消歧（对 `class` 与 `struct` / `enum` / `union` 统一零堆分配生效）**：
  - **方法消歧**：当 `s.method(...)` 在多个已实现接口间存在同形参签名歧义时直接报错；使用接口限定调用 **`I1.method(s, ...)`**（将接收者 `s` 作为首实参传递，复用现有 `PostfixExpr` 文法）显式指定目标接口实现；
  - **关联类型消歧**：当 `S.Assoc` 在多个已实现接口间存在同名歧义时直接报错；在类型位与编译期 `type` 表达式位统一使用 **`implOf[S, I1].Assoc`**（对应 BNF `NamedType` 与 `PostfixExpr`，无需外层括号；编译期接口限定语义见 [`conv-explicit-cast`](02-types-and-conversions.md#conv-explicit-cast)）唯一投影至 `S` 实现 `I1` 时的关联类型（含 GAT `implOf[S, I1].Rebind[Args]`、动态成员名 `implOf[S, I1].$(name)`、链式投影 `implOf[S, I1].Iter.Item` 与嵌套 `implOf[implOf[S, I1].Iter, I2].Item`；在表达式 / 静态方法位亦允许 `implOf[S, I1].method(s, ...)` 统一消歧；`implOf[S, I1]` 为编译期接口限定视图，禁止不接成员投影独立用作类型或一等 `type` 值）。

```ink
interface JsonCodec { assoc Output; func encode(&const self) -> Self.Output; }
interface XmlCodec  { assoc Output; func encode(&const self) -> Self.Output; }

struct User { public var name: string; }
extend User : JsonCodec { assoc Output = string; public func encode(&const self) -> string { return "{}"; } }
extend User : XmlCodec  { assoc Output = array[u8, 4]; public func encode(&const self) -> array[u8, 4] { return [0; 4]; } }

func demo(u: User) -> void {
    // const bad1: User.Output = u.encode();                        // Error: 多接口同名 assoc 与方法歧义
    const j: implOf[User, JsonCodec].Output = JsonCodec.encode(u);  // OK: 零装箱显式消歧
    const x: implOf[User, XmlCodec].Output = implOf[User, XmlCodec].encode(u); // OK: 静态/实例方法统一消歧
    _ = (j, x);
}
```

---

## 4. `extend` 孤儿规则、模板参数约束、非重叠冲突检查与可见性

### extend-orphan

**接口扩展的孤儿规则、包级非重叠一致性检查与可见性** `[DONE]`

- **包级孤儿规则**：声明实现接口的扩展块 `extend T : Iface`（含带 `where` 的条件 `extend`）要求目标类型 `T`（其最外层类型构造器）或接口 `Iface` **至少有一个定义在当前包（Package）**，与 [`basic-module-cycle`](01-basic-concepts.md#basic-module-cycle) 的包级独立编译边界一致。
  - 若目标类型 `T` 为裸模板类型参数（全覆盖 blanket 实现，如 `template[T: type] extend T : Iface`），仅允许定义 `Iface` 的包编写；
  - 该规则防止互不相关的外部包对同一 `(T, Iface)` 对提供冲突的接口实现；
  - 允许同一包内跨模块组织类型、接口及其 `extend` 实现（例如零依赖核心包 `std.core` 在包内子模块中为 `std.builtin` 的 `array[T, N]`、`slice[T]`、`mut_slice[T]` 实现定义在 `std.core` 内的 `Iterable`，天然满足孤儿规则，无需任何特例）。

**包级非重叠一致性检查（Coherence，不做实现特化偏序）**

为保持语义简单可预测，并使增量编译、跨包复用与 InkVM 热重载具备稳定低开销的检查边界，Ink 对接口实现采用**严格非重叠（Disjoint）规则**，不引入 `extend` 特化偏序与交集覆盖求解：

- **参与检查的全部实现**：覆盖当前包全部模块以及已加载上游依赖包中的所有接口实现，包括类型主定义（`struct/class/enum/union S : Iface`，等价于无条件 `extend S : Iface`）、所有 `extend`（含上游 blanket 实现），以及按 [`iface-self-inheritance`](#iface-self-inheritance) 沿 `class` 单继承链自动传递的基类接口实现（禁止派生类在主定义或 `extend` 中重复实现基类已实现的接口；需定制多态行为时在派生类主定义内用 `#[override]` 覆写对应基类虚方法）。
- **前置约束**：每条泛型 `extend`（以及带 `BaseClause` 接口项的泛型类型主定义 `struct/class/enum/union`）必须先在模块登记阶段满足孤儿规则与 [`extend-template-params`](#extend-template-params)，确保规范化后的实现头部 `H = (TargetType, IfaceArgs)` **仅由刚性结构项组成**（禁止任何依赖当前声明模板参数的计算表达式，且任意平铺实参 / 形参列表至多包含 1 个参数包展开项），并确保匹配 `(TargetType, IfaceArgs)` 的替换 `θ` 唯一确定全部模板参数；每条实现必须独立满足 `Iface` 的全部必需方法与 `assoc` 绑定（允许沿用接口默认方法与默认 `assoc`）。
- **任意两条实现 `Impl1 = (H1, C1)` 与 `Impl2 = (H2, C2)` 的共存条件**（头部 `H = (TargetType, IfaceArgs)` 均先按 [`extend-template-params`](#extend-template-params) 完成规范化——展开透明 `using`、补齐目标类型与接口自身声明的默认模板实参、替换上下文 `Self`，并将不含当前声明模板参数的地面编译期类型 / 值常量表达式折叠为具体刚性类型或具体常量值，折叠失败或遇循环依赖直接报错——随后在包编译边界收集完整表后一次性校验，结果与文件拆分和模块遍历顺序无关）：
  1. **无模板参数包实现**：因规范化后的 `H1` 与 `H2` 仅由单射结构构造器、具体常量与裸模板参数构成，一阶合一不可合一即等价于无公共具体类型实例；若 `H1` 与 `H2` 经一阶合一不可合一（如 `extend Wrapper[i32] : I` 与 `extend Wrapper[string] : I`），自由共存；若 `H1` 与 `H2` 可经最一般合一 `θ` 合一（例如 `extend Wrapper[T] : I` 与 `extend Wrapper[i32] : I`，或 `where (T is A) extend Wrapper[T] : I` 与 `where (T is B) extend Wrapper[T] : I`，或将计算条件改写至 `where` 后的 `where (Y == N + 1) extend DimPair[N, Y] : I` 与 `where (Z == M * 2) extend DimPair[M, Z] : I`），除下述**静态空交集豁免**外一律报**重叠接口实现冲突**编译错误；
     - **静态空交集豁免（仅限地面常量谓词静态恒假）**：仅当合一替换 `θ` 使 `θ(C1)` 或 `θ(C2)` 中存在不再含模板参数的地面约束（各自按 [`gen-two-phase`](07-generics.md#gen-two-phase) 从左到右短路顺序扫描求值：前项求值为 `false` 即短路证伪并跳过后续依赖项，跳过仍含模板参数的项；如 `LocalSecret is Display`、`isUnmanaged(string)`、`3 == 1 + 1`、`string == Foo.Item`）在当前包及上游依赖包完整表上静态求值为 `false`（例如上游包 blanket `template[T: type] where (T is Display) extend T : ToString` 与下游包 `extend LocalSecret : ToString` 在 `LocalSecret` 未实现 `Display` 时，由包级孤儿规则与包依赖 DAG 保证更下游包无法补写 `extend LocalSecret : Display`；又如 `template[N: usize, Y: usize] where (Y == N + 1) extend DimPair[N, Y] : I` 与 `extend DimPair[1, 3] : I` 代入 `N = 1, Y = 3` 后 `3 == 1 + 1` 静态为 `false`），才因重叠域静态为空而允许共存；遇到跨接口循环约束或地面谓词编译期求值失败时按 [`arch-sema-session`](architecture.md#arch-sema-session) 报编译错误（不得作为豁免放行）；
  2. **含模板参数包实现**：因 [`extend-template-params`](#extend-template-params) 已禁止头部出现依赖模板参数的计算表达式与同列表多处参数包展开，头部各列表必为固定长度刚性列表或单参数包刚性列表；仅当 `H1` 与 `H2` 满足下列任一**确定性结构互斥条件**时允许共存，否则直接报**参数包重叠冲突**错误（不求解词方程，亦不支持特化覆盖）：
     - 在任意对齐的非参数包位置上，外层类型构造器、名义类型、内建构造器或具体值泛型实参不可合一（如 `Wrapper[tuple[Ts...]]` 与 `Vec[tuple[Us...]]`、`Pair[tuple[Ts...], i32]` 与 `Pair[tuple[Us...], string]`）；
     - 一侧为固定长度列表（长度 `n`）、另一侧为含单参数包列表（前后固定元素数之和为 `l + r`），且 `n < l + r`（如 `tuple[]` 与 `tuple[T, Ts...]`）；
     - 一侧为固定长度列表（长度 `n`）、另一侧为含单参数包列表且 `n >= l + r`，将参数包按唯一长度 `k = n - (l + r)` 展开后（若同一参数包在多处导出不同长度亦判互斥）与对齐位置联合一阶合一失败（如 `tuple[string]` 与 `tuple[i32, Ts...]`）；
     - 两侧均为含单参数包列表，将其对齐前缀（前 `min(l1, l2)` 位）、对齐后缀（后 `min(r1, r2)` 位）及全部对齐非包位置联合一阶合一失败（如 `tuple[i32, Ts...]` 与 `tuple[string, Us...]`、`tuple[Ts..., i32]` 与 `tuple[Us..., string]`）。
- **关联类型解析与按类型定制路径**：
  - 非重叠一致性保证对每个具体 `(S, Iface)` **至多存在唯一一条匹配实现**，且其模板实参唯一确定；`implOf[S, Iface].A`（以及无跨接口同名冲突时的 `S.A`）直接唯一解析为该实现的 `assoc A` 绑定；
  - 当需要针对特定具体类型或能力分支定制更快实现（如 `i32` / `unmanaged` 快速路径 vs 通用路径）时，在单条泛型 `extend` 的方法体或编译期类型计算内部使用 **`comptime if` + `typeInfo(T)` / `isUnmanaged(T)`** 显式分流（见 [`gen-two-phase`](07-generics.md#gen-two-phase) 与 [`meta-reflect-comptime`](08-comptime-and-metaprog.md#meta-reflect-comptime)）。

**全局可见性**

定义 `extend T : Iface` 的包一经加载或链接，该实现即在下游全局生效；调用点无须显式 `import` 声明该扩展的子模块。

```ink
interface FastHash {
    func hash(&const self) -> u64;
}

template[T: type]
struct Wrapper {
    public var inner: T;
}

// OK: 单条泛化实现内用 comptime if 按类型能力显式定制快速路径，零重叠冲突
template[T: type]
extend Wrapper[T] : FastHash {
    public func hash(&const self) -> u64 {
        comptime if (T == i32 || T == u32) {
            return cast[u64](self.inner) * 2654435761;
        } else {
            return genericHash(self.inner);
        }
    }
}

// Error（包汇总期报错）: 与上方 Wrapper[T] 头部可合一，禁止重叠实现
// extend Wrapper[i32] : FastHash { public func hash(&const self) -> u64 { return 0; } }

// OK: 裸模板 blanket 实现按包级非重叠规则自动覆盖全部满足 FastHash 的具体类型
interface PrettyHash { func prettyHash(&const self) -> u64; }
template[T: type] where (T is FastHash) extend T : PrettyHash {
    public func prettyHash(&const self) -> u64 { return self.hash(); }
}
```

### extend-template-params

**`extend` 模板参数的唯一推导、刚性实现头与默认值限制** `[DONE]`

与泛型函数 / 方法不同，`extend` 声明不存在使用点显式传入 `[...]` 模板实参的语法（无论是 `S.Item`、`implOf[S, I].Item`、`where (S is I)` 还是 `x.method(...)`，均只能提供具体目标类型 `S` 与目标接口 `I`）。同时，[`extend-orphan`](#extend-orphan) 使用一阶合一与单参数包结构互斥规则检查包级非重叠一致性，要求所有实现头部不含未求值的非单射计算表达式。为同时保证每条 `extend` 匹配时全部模板参数均可唯一确定、且包级一阶合一判定严格可靠，所有带 `TemplateHeader` 的 `extend`（以及带 `BaseClause` 接口项的泛型类型主定义，见下方适用范围）均须在**模板定义点 / 模块登记阶段**满足以下约束（违者立即报编译错误，不推迟至调用点或 `S.A` 解析点）：

- **禁止默认模板参数**：`extend` 的 `TemplateHeader` **禁止**为任何模板参数声明默认值（如 `template[T: type = i32] extend ...`）；默认值既无法在使用点显式覆写，亦不得用于绕过下述受约束检查。
- **头部规范化与检查范围**：执行判定前，对头部执行规范化：完全展开透明 `using` 类型别名（见 [`type-alias-using`](02-types-and-conversions.md#type-alias-using)），补齐目标类型及接口自身声明的默认模板实参，将 `BaseClause` 内的上下文隐式 `Self`（见 [`basic-contextual-self`](01-basic-concepts.md#basic-contextual-self)）替换为 `TargetType`，并将不依赖当前声明模板参数的地面编译期类型 / 值常量表达式折叠为具体刚性类型或具体常量值（折叠期求值失败或遇循环依赖按 [`arch-sema-session`](architecture.md#arch-sema-session) 立即报编译错误）：
  1. **纯方法扩展 `extend TargetType { ... }`**：规范化后的 `TargetType` 须满足下述**纯刚性头部结构**，且 `extend` 声明的每一个模板参数（类型参数、值泛型参数与参数包）都必须能从 `TargetType` 单独结构化唯一反推；仅服务于单个方法的额外泛型参数须声明在该方法自身的 `TemplateHeader` 上；
  2. **接口实现扩展 `extend TargetType : B1, B2, ... { ... }`**：
     - 对 `BaseClause` 中的每个普通接口项 `Iface_k`（取其接口定义与规范化后的接口泛型实参 `IfaceArgs`），`(TargetType, Iface_k)` 须满足下述**纯刚性头部结构**，且 `extend` 声明的每一个模板参数都必须能从该单条头部 `(TargetType, Iface_k)` 结构化唯一反推（防止如 `template[T: type] extend User : I1[T], I2` 在查询 `User : I2` 时残留自由参数 `T`）；
     - 若 `BaseClause` 包含参数包展开项（如 `Handler[Ts]...` 或 `Is...`），则 `TargetType` 与各展开模式（如 `Handler[Ts]`）均须满足**纯刚性头部结构**，且 `extend` 声明的每一个模板参数都必须能从 `TargetType` 单独结构化唯一反推（故 `template[Ts: type...] extend Wrapper[Ts...] : Handler[Ts]...` 合法，而 `template[Is: type...] extend User : Is...` 直接报错）；
  3. **泛型类型主定义 `struct/class/enum/union S : B1, B2, ...`**：因其等价于无条件接口实现（见 [`extend-orphan`](#extend-orphan)），其 `BaseClause` 中每条接口项的规范化泛型实参（及参数包展开模式）同样须满足下述**纯刚性头部结构**要求（禁止在主定义 `BaseClause` 中写入依赖类型模板参数的计算表达式或同列表多包展开）。
- **纯刚性头部结构与禁止项（防止非单射计算破坏一阶合一）**：
  - **允许组成**：规范化后的整个头部（含 `TargetType`、`BaseClause` 各接口项及参数包展开模式内部）**只能**由以下元素递归构成：
    1. 不依赖当前声明模板参数的具体刚性类型与具体编译期常量值（经上述规范化折叠后的结果，如 `i32`、`array[i32, 4]`）；
    2. 直接位于类型位的裸类型模板参数 `T`（含 blanket `extend T : I`）与直接位于值泛型实参位的裸值模板参数 `N`（如 `array[T, N]`、`Matrix[T, R, C]`）；
    3. 单射结构化类型构造器：名义泛型类型（`struct` / `class` / `enum` / `union` 及其泛型外层下的名义嵌套类型）、内建泛型类型构造器（`array` / `slice` / `mut_slice` / `tuple` / `Code`）、前置原生指针构造器（`*U` / `*const U`）、前置引用构造器（`&U` / `&const U`，仅允许出现在 `tuple` / `func` 等复合头部内部；禁止直接将 `&U` / `&const U` 用作 `extend` 的顶层目标类型，因为引用透明代理底层类型 `U` 的方法与接口实现）、可空类型 `?U`、函数类型 `func(P...) -> R`（含属性与 C 变参标记），以及带命名关联类型绑定的存在类型（如 `*Iterator[Item = T]`，其绑定类型亦须递归为刚性结构）；
    4. **单参数包展开项**：在任意单个平铺实参或形参列表中，**至多允许 1 个**参数包展开项 `Pattern...`（如 `tuple[Ts...]`、`tuple[H, Ts...]`、`tuple[Holder[Ts]...]`、`func(Ts...) -> R`），且其展开模式 `Pattern` 内部递归只由上述刚性元素构成。
  - **头部严格禁止项（无论相关模板参数是否已在头部其他位置受约束，定义点一律立即报错）**：
    1. **任何依赖当前声明模板参数的计算表达式**：
       - 关联类型投影（如 `T.Item`、`implOf[T, I].Item`、`T.Rebind[U]`）；
       - 编译期类型计算表达式（如 `(chooseType(T))`、`(typeof(...))`、依赖当前模板参数的 `$(Expr)` 拼接）；
       - 非裸值泛型计算表达式（如 `array[i32, N + 1]`、`DimPair[N, N + 1]`、`FixedBuf[N * 2]`、`DimPair[N, calc(N)]`）；
       - 参数包下标与长度表达式（如 `Ts...[0]`、`Ns...[i]`、`array[i32, packLen(Ts)]`）；
       - 经透明 `using` 展开或目标类型 / 接口默认模板实参补齐后产生上述任意依赖计算表达式的写法（如 `template[N: usize] using PlusOne = array[i32, N + 1]; template[N: usize] extend PlusOne[N] : I`）。
    2. **同一平铺实参 / 形参列表中的多处参数包展开**（如 `tuple[Ts..., Ts...]`、`Pair[tuple[Ts...], tuple[Ts..., Ts...]]`）。
  - **标准改写方式**：需要表达关联类型相等、算术关系、编译期类型计算或参数包拼接等非刚性条件时，必须引入独立模板参数承接头部对应的刚性位置，并将计算等式写入 `where (...)` 子句（如 `template[T: type, U: type] where (T is I, U == T.Item) extend Pair[T, U] : I`、`template[N: usize, M: usize] where (M == N + 1) extend DimPair[N, M] : I`），再由 [`extend-orphan`](#extend-orphan) 的包级一阶合一与地面常量谓词静态空交集豁免统一校验。
- **模板参数唯一反推（受约束出现）要求**：在满足上述纯刚性头部结构的前提下，`extend` 声明的每一个模板参数还必须在对应头部中**至少出现一次**于受约束位置（同一参数允许在头部多处刚性位置重复出现，如 `extend Pair[T, T] : I`，或在 `where` / `extend` 体中引用）：
  - **计作受约束的位置**：位于非展开刚性位置的裸模板参数 `T` / `N`（可递归穿过单射类型构造器），以及在单参数包展开项的展开模式中按包展开位置出现的参数包 `Ts` / `Ns`；
  - **不计作受约束的位置**：
    1. 仅出现在 `extend` 定义体（`assoc` 绑定、方法签名与函数体）或 `where (...)` 约束子句中（含 `T is Foo`、`U == T.Item`、`N == 4` 等谓词——`where` 仅作过滤条件，不充当反向推导来源，与 [`gen-deduction`](07-generics.md#gen-deduction) 一致）；
    2. 透明 `using` 类型别名展开后被丢弃的实参（如 `template[T: type] using DropToI32 = i32; template[T: type] extend DropToI32[T] : I` 展开后等价于 `extend i32 : I`）；
    3. 非参数包模板参数**仅**出现在参数包展开 `...` 内部（如 `template[T: type, Us: type...] extend tuple[Pair[T, Us]...] : I`，在 0 长度包 `tuple[]` 下无法确定 `T`；若 `T` 同时出现在头部另一非展开刚性位置，如 `extend Pair[T, tuple[Pair[T, Us]...]] : I`，则合法）。

```ink
interface I { assoc Item; }
template[T: type] interface Accept { func accept(&const self, x: T) -> void; }
interface Foo {}
struct User {}
template[T: type] struct Holder {}
template[A: type, B: type] struct Pair {}
template[X: usize, Y: usize] struct DimPair {}
template[T: type] using DropToI32 = i32;

// OK: 头部严格为纯刚性结构，全部模板参数均可唯一反推；关联类型与算术约束统一写入 where
template[T: type] extend Holder[T] : I { assoc Item = T; }
template[T: type] extend User : Accept[T] { public func accept(&const self, x: T) -> void {} }
template[T: type, N: usize] extend array[T, N] : I { assoc Item = T; }
template[T: type, U: type] where (T is I, U == T.Item) extend Pair[T, U] : I { assoc Item = U; } // OK: 关联类型等式写入 where
template[N: usize, M: usize] where (M == N + 1) extend DimPair[N, M] : I { assoc Item = i32; }   // OK: 算术关系写入 where

// Error（定义点立即报错）: 头部含依赖模板参数的计算表达式、同列表多包展开、无法唯一反推或含默认模板参数
// template[T: type] extend User : I { assoc Item = T; }                                                      // Error: T 未出现在 (User, I)
// template[T: type = i32] extend User : I { assoc Item = T; }                                                // Error: extend 禁止默认模板参数且 T 未受约束
// template[T: type] where (T is Foo) extend User : I { assoc Item = T; }                                     // Error: where 不充当推导来源
// template[T: type] where (T is I) extend Pair[T, T.Item] : I { assoc Item = T.Item; }                       // Error: 头部禁止关联类型投影 T.Item（即使 T 已在首位受约束）
// template[T: type] where (T is I) extend Holder[T.Item] : I { assoc Item = T; }                             // Error: 头部禁止关联类型投影且 T 未受约束
// template[N: usize] extend DimPair[N, N + 1] : I { assoc Item = i32; }                                      // Error: 头部禁止依赖模板参数的值计算表达式 N + 1
// template[N: usize] extend array[i32, N + 1] : I { assoc Item = i32; }                                      // Error: 头部禁止依赖模板参数的值计算表达式且 N 未受约束
// template[N: usize] struct Fixed : Accept[array[i32, N + 1]] {}                                             // Error: 泛型类型主定义 BaseClause 同样禁止依赖计算表达式
// template[T: type] extend DropToI32[T] : I { assoc Item = T; }                                              // Error: 展开透明 using 后等价于 extend i32 : I
// template[T: type] extend User : Accept[T], I { assoc Item = T; public func accept(&const self, x: T) -> void {} } // Error: 对接口项 (User, I) 无法反推 T
// template[T: type] extend User { public func take(&const self, x: T) -> void {} }                           // Error: 纯 extend 无法从 User 反推 T（应将 template 写在 take 上）
// template[Ts: type...] extend tuple[Ts..., Ts...] : I { assoc Item = i32; }                                 // Error: 头部禁止同列表多包展开
// template[Ts: type...] extend Pair[tuple[Ts...], tuple[Ts..., Ts...]] : I { assoc Item = i32; }             // Error: 头部任意列表均禁止多包展开（即使参数包已在别处受约束）
```

### extend-methods

**纯方法扩展的可见域与歧义处理** `[DONE]`

- 不声明 `: Iface` 的纯辅助方法扩展 `extend T { ... }` 允许任意包 / 模块定义，且仅在显式导入了该模块的作用域（或随隐式 Prelude 自动导入的 `std.core` 核心扩展，见 [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin)）内可见。
- 纯方法扩展同样遵守 [`extend-template-params`](#extend-template-params)：其 `TemplateHeader` 禁止默认模板参数，规范化后的目标类型 `T` 须为纯刚性结构（禁止依赖模板参数的计算表达式与同列表多包展开），且全部模板参数必须能从 `T` 单独结构化唯一反推；仅用于某个方法的泛型参数应声明在该方法自身的 `TemplateHeader` 上。
- 纯方法扩展不影响 `T` 的接口实现集合，亦不参与 `where (T is Iface)` 约束判定。
- 同一作用域内若多个可见 `extend` 为同一类型定义了同名且按 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 无法消歧的方法，调用处直接报歧义错误。
