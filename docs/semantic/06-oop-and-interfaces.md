# 06. 面向对象、值类型、封闭式运行期 `interface` 与 `extend` `[DONE]`

本册定义 `class` 单继承与虚分派机制、值类型（`struct` / `enum` / `union`）的无继承零 `vptr` 约定、封闭式运行期 `interface` 及其存在类型（`&Interface` / `&const Interface` 与 `*Interface` / `*const Interface`）、多接口合并与菱形冲突处理，以及纯导入级辅助扩展 `extend` 的模板参数推导与可见性规则。

- **前置参考**：[02-types-and-conversions.md](02-types-and-conversions.md)（多态隐式转换与 `dynCast` / `checkCast`）、[03-memory-and-ownership.md](03-memory-and-ownership.md)（RAII 值/内联内存模型、`new` / `delete` 与 `unmanaged`）、[07-generics.md](07-generics.md)（两阶段模板检查、`where` 布尔谓词与参数包）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`TopLevelTypeDecl`、`StructDeclCore`、`ClassDeclCore`、`EnumDeclCore`、`UnionDeclCore`、`InterfaceDeclCore`、`InterfaceFuncDecl`、`ExtendDecl`、`BaseClause`、`BaseItem`、`ComptimeBaseIf`、`SuperExpr`）

---

## 1. `class` 继承与虚分派

### class-inherit-vdispatch

**单基类继承、默认虚分派与 `#[override]` / `#[final]`** `[DONE]`

- `class` 支持**单基类继承 + 多封闭式运行期接口实现**（`BaseClause` 支持参数包展开与编译期条件基类/接口 `comptime if (cond) BaseType (else ...)?`，全部条件与参数包在实例化点展开后，至多允许包含 1 个非 `#[final]` 的基类 `class`，其余全部项须为运行期 `interface`；禁止直接或间接循环继承，亦禁止继承 `struct` / `enum` / `union`）。`class` 采用单 `vptr` 内联值/RAII 布局，跨继承层的多态传递通过 `&Base` / `&const Base` 或 `*Base` / `*const Base` 完成，禁止按值对象切片（见 [`mem-class-raii`](03-memory-and-ownership.md#mem-class-raii) 与 [`conv-implicit-polymorphic`](02-types-and-conversions.md#conv-implicit-polymorphic)）。
- `class` 主定义内声明的 `public`、非 `static`、非 `comptime`、使用 `&self` 或 `&const self` 的非泛型普通实例方法（以及该类因实现 `interface` 而继承的接口默认方法，见 [`iface-class-ref-self`](#iface-class-ref-self)）**默认采用虚分派（动态绑定）**。
  - **显式可见性要求**：由于省略可见性默认为 `private`（[`basic-vis-default`](01-basic-concepts.md#basic-vis-default)）且 `private` 方法强制静态派发（[`class-dispatch-static`](#class-dispatch-static)），所有希望被派生类覆写的虚方法以及兑现 `interface` 的方法均须显式标注 `public`（同模块继承亦同）；
  - **接口实现自动沿继承链传递**：若基类 `Base` 在主定义中实现了某 `interface`（含直接实现与父接口链），全部派生类 `Derived : Base` 无条件自动继承该接口实现及其存在类型转换能力，禁止在 `Derived` 的 `BaseClause` 中显式重复列出 `Base` 已实现的同一接口；由于 `Base` 兑现接口的方法（含继承的接口默认方法）均已进入 `Base` 的类虚表，`Derived` 可一律通过 `#[override]` 覆写定制多态行为；
  - **成员继承、冲突与 `static` 成员可见性**：
    - **实例字段与同名成员冲突**：派生类不可声明与基类（含祖先类）在当前模块**可见**的实例字段同名的成员，亦不可在可见实例字段、方法、嵌套类型或 `using` 之间同名冲突；跨模块不可见的基类 `private` 字段与方法各自独立隔离、互不冲突（各自仅在定义模块内可见）；
    - **非虚方法冲突**：派生类声明的方法若与基类可见的非虚实例方法（如 `private`、泛型或 `comptime` 实例方法）签名冲突（不构成合法重载），直接报编译错误；
    - **`static` 成员继承**：基类可见的 `static` 方法、`static` 字段、嵌套类型与 `using` 别名自动可经由 `Derived.member` 访问（派生类可按合法重载规则新增同名 `static` 方法，禁止与基类可见非重载 `static` 成员同名冲突）；
  - **隐式虚析构 `__deinit__`**：所有 `class` 的析构函数 `func __deinit__(&self) -> void`（无论用户显式定义还是编译器自动合成）均**隐式采用虚分派**，使经 `delete basePtr` 或 `(*basePtr).__deinit__()` 销毁派生类时按实际动态类型由派生类向基类自动链式析构（见 [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete) 与 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)）；**禁止**在 `__deinit__` 上标注 `#[override]` 或 `#[final]`；
  - **按值 `self` 方法不参与虚分派**：按值接收者 `self` 仅允许声明在 `#[final]` `class` 上（见 [`call-param-class-self`](04-calls-and-lifecycle.md#call-param-class-self)），不进入虚表且不可覆写。
- **覆写与配套内置属性**（见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)）：
  - **`#[override]`（覆写强制显式标注）**：派生类覆写基类虚方法（含基类实现的接口方法或继承的接口默认方法）**必须显式标注 `#[override]`**（漏标直接报编译错误）；未命中基类虚方法或签名不兼容同样报编译错误：
    - **签名逐项严格一致与单继承原生指针/引用协变返回**：除可见性须保持 `public`、接收者修饰符（`&self` vs `&const self`）严格一致，且满足 `#[noreturn]` 协变（基类虚方法标注 `#[noreturn]` 时派生类覆写必须同样标注 `#[noreturn]`，见 [`flow-noreturn`](05-expressions-and-flow.md#flow-noreturn)）外，所有非 `self` 形参的**个数、静态类型（含按值 `T` / `&T` / `&const T` 区分，见 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)）与命名参数标签**均须与基类虚方法逐项严格一致；返回类型须满足以下二者之一：
      1. 与基类虚方法返回类型严格一致；
      2. **单继承 `class` 原生指针 / 引用协变返回**：基类返回 `*Base` / `*const Base` / `&Base` / `&const Base` / `?*Base` / `?*const Base` 时，派生类覆写允许返回对应严格派生类 `Derived` 的 **`*Derived` / `*const Derived` / `&Derived` / `&const Derived` / `?*Derived` / `?*const Derived`**（要求指针 vs 引用种类、可变 vs `const` 只读限定以及可空层数 `0` vs `1` 均严格一致——例如 `*Derived` 不得覆写 `*const Base` 或 `?*Base`，亦不放开多层 `??*Derived`、按值 `Derived -> Base`、泛型容器或单槽 `*Concrete` 与双槽 `*Interface` 之间的协变；得益于 Ink `class` 单继承前缀布局兼容，该协变返回零 thunk、虚表槽位直接填入派生类入口）。
      因命名参数标签与实例方法接收者可变性（`&self` vs `&const self`）参与 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 重载区分，派生类未标 `#[override]` 且仅命名参数标签不同、或仅 `&self` vs `&const self` 不同者视作新增重载，与继承的基类方法共存（各自拥有独立虚槽位）；若派生类未标 `#[override]` 且仅非 `self` 形参的传值/引用修饰符不同，按 [`basic-overload-excluded`](01-basic-concepts.md#basic-overload-excluded) 直接报编译错误；
    - **默认实参禁写与基类继承**：标注 `#[override]` 的派生类方法**禁止**为任何形参声明默认值 `= Expr`（无论基类对应形参原本有无默认值）；无论通过基类还是派生类静态类型调用该虚方法，省略实参时均统一继承并采用**首次引入该虚方法的基类声明**上的默认实参（在该基类定义作用域中解析，并于每次调用点按需重新求值，见 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable)）；
  - **`#[final]`**：标注在虚方法上时禁止派生类继续覆写该方法；标注在 `class` 声明上时禁止该类被任何其他 `class` 继承；禁止标注在 `struct` / `enum` / `union` / `interface`、`__deinit__` 或静态派发方法上。

```ink
class Base {
    public func f(&const self, x: i32 = 10) -> void {}
    public func inc(&self, v: &i32) -> void { v += 1; }
    public func clone(&const self) -> *Base { return new Base(); }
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

    #[override]
    public func clone(&const self) -> *Derived { return new Derived(); } // OK: 单继承原生指针协变返回（零 thunk）
}
```

### class-dispatch-static

**静态派发边界** `[DONE]`

- `private` 方法、`static` 方法、`__init__` 构造器、`__copy__` 拷贝协议方法、`#[final]` `class` 的按值 `self` 方法、**`template[...]` 泛型实例方法**、**`comptime` 实例方法**，以及通过纯辅助扩展 `extend` 为 `class` 追加的方法（`extend` 不得实现 `interface`，见 [`extend-methods`](#extend-methods)）一律采用**静态派发**（按接收者静态类型直接静态派发或单态化），不进入定长虚表（vtable）且不改变原有 `class` 的 vtable 布局，禁止标注 `#[override]` 或 `#[final]`（注：`__deinit__` 为例外，对 `class` 隐式虚分派且同样禁止标注 `#[override]` 或 `#[final]`）。
- 通过 `super.f(...)` 以及类型限定静态实例方法调用 `Type.f(receiver, ...)` 发起的方法调用同样绕过虚分派，按 [`class-super-dispatch`](#class-super-dispatch) 执行非虚静态直接分派。

### class-super-dispatch

**`super` 成员访问与类型限定静态实例方法调用（非虚静态分派）** `[DONE]`

对应 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf) `SuperExpr ::= 'super' ( '.' DeclName | '(' ArgumentList? ')' )`（其中 `__init__` 体首的基类构造调用 `super(...)` 见 [`init-definite`](04-calls-and-lifecycle.md#init-definite)），`super.DeclName`（含动态成员 `super.$#(Expr)`）遵循以下确定性语义：

- **禁止孤立作值**：`super` 仅限用于 `super.DeclName`（含 `super.$#(Expr)`）与 `__init__` 体首 `super(...)`，**不得**单独作为值表达式、赋值目标、函数实参、`&super` 取址目标、`is` / `!is` 类型测试或显式转换原语操作数。
- **允许上下文边界**：
  - 仅允许出现在**声明了直接基类的 `class` 主定义**内部的非 `static` 实例方法（含 `__init__`、`__deinit__`、普通实例方法、`template[...]` 泛型实例方法与 `comptime` 实例方法）以及这些方法体内的 `defer` 语句中；
  - 在实例方法内部的 `lambda` 闭包中，遵循显式捕获原则（[`closure-type-anon`](04-calls-and-lifecycle.md#closure-type-anon)）：仅当该闭包显式捕获了 `self`（`[&self]` / `[&const self]`，见 [`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref)；或 `#[final]` 按值 `self` 方法中的 `[self]`）时允许使用 `super.member`（静态查找起点仍为最内层封闭 `class` 的直接基类，接收者即被捕获的 `self`）；未显式捕获 `self` 时禁止使用 `super`；
  - 在无直接基类的 `class`、`static` 方法、局部函数 `LocalFuncDecl`（按 [`drop-defer-control`](04-calls-and-lifecycle.md#drop-defer-control) 禁止捕获外层 `self`）、嵌套类型定义内部方法、`extend` 块、`struct` / `enum` / `union`、`interface` 默认实现（见 [`iface-class-ref-self`](#iface-class-ref-self)）以及顶层函数中，一律禁止使用 `super`。
- **绕过虚分派（非虚静态直接分派）**：
  - `super.f(...)` 绕过运行期虚表动态分派，以**当前 `class` 的直接基类**为起点沿继承链向上收集可见的同名实例方法候选（含基类与祖先类的虚方法、非虚/泛型/`comptime` 实例方法、基类继承的接口默认实现，以及当前作用域可见的针对直接基类或其祖先类的 `extend` 方法；不包含当前类及更深派生类的 `#[override]`、新增重载或 `extend` 方法）；
  - 经 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable)–[`call-overload-tiebreak`](04-calls-and-lifecycle.md#call-overload-tiebreak) 选定唯一候选后，**静态锁定至直接基类视图下的具体实现并直接调用**（直接基类未覆写时锁定至沿链向上最近定义或覆写的祖先实现或接口默认实现）；
  - **被调基类方法内部仍维持正常多态**：进入目标基类方法体后，其内部经 `self.g(...)` 发起的虚方法调用仍按 `self` 的实际运行期动态类型虚分派（构造期与析构期虚表分别遵循 [`init-definite`](04-calls-and-lifecycle.md#init-definite) 与 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)）。
- **默认实参、实例成员访问与禁止项**：
  - **默认实参**：`super.f(...)` 省略带默认值的实参时，对虚方法取**首次引入该虚方法的基类声明**上的默认实参（在该基类定义作用域解析并于调用点按需重新求值）；对非虚方法取所选重载声明上的默认实参；
  - **实例字段与动态成员**：`super.field` 与 `super.$#(Expr)`（见 [`meta-quote-hygiene`](08-comptime-and-metaprog.md#meta-quote-hygiene)）从直接基类起沿继承链查找可见实例字段或方法，遵守 [`basic-vis-default`](01-basic-concepts.md#basic-vis-default) 模块级访问控制，地点可变性与深只读语义遵循 [`place-const-value`](03-memory-and-ownership.md#place-const-value) 与 [`place-const-ref-view`](03-memory-and-ownership.md#place-const-ref-view)；
  - **禁止 `static` 成员与显式 `__init__` / `__deinit__`**：`super` 仅访问实例成员，禁止经 `super.staticMember` 访问基类 `static` 字段或方法（应写作 `Base.staticMember`），亦禁止经 `super.__init__(...)`、`super.__deinit__()` 或 `super.$#("__init__")(...)` / `super.$#("__deinit__")()` 直接调用构造器或析构器；
  - **构造期未就绪边界**：在派生类 `__init__` 中（见 [`init-definite`](04-calls-and-lifecycle.md#init-definite)），`super(...)` 实参求值期间禁止访问 `super`；在基类与本级必需字段完成确定性初始化前禁止调用 `super.method(...)`（就绪并切换至本级虚表后方可调用）。
- **类型限定静态实例方法调用（`Type.method(receiver, args...)`，含跨层祖先基类调用）**：
  - **支持目标与直接调用形态**：允许对任意具体类型（含 `class`、`struct`、`enum`、`union`、内置类型如 `i32.toString(x)` / `slice[i32].len(s)`、泛型实例化 `Holder[i32]`、未写 `[...]` 时从 `receiver` 自动推导模板实参的泛型名 `Holder.unwrap(h)`，以及动态成员名 `Type.$#(name)`）或运行期 `interface`（沿该接口及其父接口链查找带默认实现体的方法，如 `ILogger.tag(self)` 用于 [`iface-disambig`](#iface-disambig) 多接口冲突委派），以 **`Type.method(receiver, args...)`** 形态直接调用其可见实例方法（含当前作用域可见的 `extend Type` 实例方法）；**仅限直接调用形态**，不引入一等成员指针类型（需要回调值时写作无捕获 `lambda(x: &Type, ...) => Type.method(x, ...)`）；
  - **显式接收者与非虚静态直接分派**：首实参必须为**位置实参**（禁止命名实参绑定 `self`），须满足所选方法的 `self` 接收者类型与可变性要求（`class` 允许传入 `Type` 或其派生类；非可继承类型支持按值 `self`；`interface` 允许传入任意实现了该接口的接收者，禁止对无函数体的抽象接口方法直接限定调用）；编译期以 `Type` 为查找起点沿其基类链 / 父接口链收集候选（不含更深派生类的 `#[override]`），**绕过 vtable 静态直接派发至 `Type` 视图下的具体实现**（进入目标方法体后，其内部经 `self.other()` 发起的虚调用仍按 `self` 实际动态类型正常虚分派）；
  - **与 `static` 方法共存及安全边界**：当 `Type` 同时存在可见同名 `static` 方法与实例方法时，调用 `Type.method(a1, ...)` 将两者统一并入 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable) 重载候选集（`static` 候选绑定全部实参至普通形参，实例候选将首位置实参绑定至 `self`、其余实参绑定至普通形参），按常规分级与决胜规则选定唯一最佳候选，平级报歧义错误；与 `super` 对称，禁止经 `Type.__init__(...)` / `Type.__deinit__(...)` 直接调用构造器或析构器，在 `__init__` 未就绪期禁止传入未就绪的 `self`，且虚方法默认实参统一取自首次引入该虚方法的基类声明。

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
        _ = GrandBase.tag(self);                       // OK: 跨层静态直调 GrandBase.tag，绕过 Base.tag 与虚分派
        const f = lambda[&const self]() => super.tag(); // OK: 显式捕获 &const self 后允许使用 super
        // const bad1 = lambda() => super.tag();       // Error: 未显式捕获 self 禁止使用 super
        // _ = super.kind();                           // Error: super 禁止访问 static 成员（应写作 Base.kind()）
        _ = f();
    }
}

func qualifiedStaticCallDemo(d: &const Derived) -> string {
    return Base.tag(d);                                // OK: 类外部显式静态指定调用 Base.tag，绕过 Derived.tag 虚分派
}
```

---

## 2. 值类型的无继承约定与多态分工

### value-no-inherit

**值类型无继承、零 `vptr` 值布局与多态分工** `[DONE]`

- **禁止值类型继承**：`struct`、`enum`、`union` **均不支持类型继承**，禁止继承任何 `struct` 或 `class`；其主定义的 `BaseClause` 仅允许列出所实现的封闭式运行期 `interface`。
- **零开销值布局（实现 `interface` 亦无隐藏 `vptr`）**：所有 `struct`、`enum`、`union` 无论实现多少个 `interface`，其对象本体均**无隐藏虚表指针（无 `vptr`）**，运行期多态所需的 `vtable_ptr` 外置在 `&Interface` / `*Interface` 双槽胖指针句柄中；因此纯值 `struct` 完整保留 `unmanaged`、`#[repr("C")]`、`#[packed]`、`union` 与 FFI 内存布局兼容性（见 [`mem-unmanaged-def`](03-memory-and-ownership.md#mem-unmanaged-def) 与 [`layout-repr-c`](09-layout-and-ffi.md#layout-repr-c)）。
- **多态与复用分工（编译期约束与运行期接口正交解耦）**：
  1. **开放式单继承树与运行期虚分派**：使用 `class`（单 `vptr` 内联按值 RAII 布局，经 `&Base` / `&const Base` 或 `*Base` / `*const Base` 多态传递，配合 `new` / `delete` 或标准库智能指针管理堆生命周期，见 [`class-inherit-vdispatch`](#class-inherit-vdispatch)）；
  2. **编译期零开销静态多态与协议约束**：使用两阶段泛型模板 `template[...]` 配合 `where (...)` 布尔断言（复用 `comptime func` 谓词、`typeInfo(T)` 反射、`T is Iface` 与结构化协议方法如 `__add__` / `__eq__` / `__iter__` / `toString`，成员关联类型直接使用 `using` 类型别名），走零开销单态化静态派发（见 [`gen-two-phase`](07-generics.md#gen-two-phase)）；
  3. **跨具体类型运行期动态多态（封闭式运行期 `interface` 存在类型）**：短寿命非空借用使用引用存在类型 `&Interface` / `&const Interface`（零堆分配、零拷贝）；需要可空、可重绑、存入异构集合（如 `List[*Interface]`）、由 `new` / `delete` 或标准库智能指针（如 `UniquePtr[Interface]`）管理堆生命周期、由自定义分配器 / Arena 托管（`(*p).__deinit__()` + `ptrData` / `runtimeSizeOf` / `runtimeAlignOf`）或跨越 AOT / InkVM 动态边界时，使用指针存在类型 `*Interface` / `*const Interface`（见 [`iface-polymorphism`](#iface-polymorphism)）；
  4. **紧凑标签分派与底层自定义动态派发**：纯标量 `enum` 作为判别标签配合 `switch` / `if` 分流，或配合无标签 `union` / `*T` + 静态 VTable 结构体组合（可由 `comptime` 反射自动生成）；字段复用通过首字段组合、方法复用通过 `interface` 默认方法或 `@decorator` 委托完成。

---

## 3. 封闭式运行期 `interface`、存在类型与多接口合并

### iface-polymorphism

**封闭式运行期 `interface`、双槽存在类型（`&Interface` / `*Interface`）与虚表绑定** `[DONE]`

Ink 的 `interface` 专用于**运行期动态多态**，在实现类型的主定义处封闭声明，且严格保证**零隐式堆分配**：

- **封闭实现、条件接口实现与泛型接口模板**：
  - `interface` 仅允许在 `struct`、`class`、`enum`、`union` 的**主定义 `BaseClause`** 中声明实现（内置标量/复合类型与 FFI 不透明类型不可实现运行期 `interface`；如需适配外部包已有类型，使用轻量适配器 `struct` 包装）；
  - **条件基类 / 接口实现（`ComptimeBaseIf`）**：`BaseClause` 允许通过 `comptime if (cond) BaseType (elif (cond2) BaseType)* (else BaseType)?` 按编译期 `bool` 条件决定是否纳入对应基类、接口或参数包（遵循 [`gen-two-phase`](07-generics.md#gen-two-phase) 两阶段检查：未命中分支跳过名称解析与语义检查；无 `else` 且条件全为 `false` 时贡献 0 项，若所有 `BaseItem` 均贡献 0 项则等价于无基类/无接口实现）；
  - `interface` 支持 `TemplateHeader`（如 `template[E: type] interface IListener { func onEvent(&self, e: &const E) -> void; }`），在实例化点代入具体模板实参后生成独立的具象运行期接口（`IListener[MouseEvent]` 与 `IListener[KeyEvent]` 为不同运行期接口类型）；
  - 所有具体或已实例化的运行期 `interface` 均遵守 [`iface-class-ref-self`](#iface-class-ref-self) 约束，均可直接构成存在类型。
- **禁止无包装按值 `Interface` 类型（允许作为泛型类型实参传递）**：
  - 由于不同实现类型的内存尺寸各异，**禁止**将裸 `Interface` 直接用作局部变量类型、字段类型、按值形参、按值返回类型、`new Interface(...)` 目标，或 `array` / `slice` / `mut_slice` / `tuple` / `?Interface` 的元素/内层类型（例如 `var d: IDrawable = ...;` 直接报编译错误）；
  - 允许将具体或已实例化 `Interface` 作为泛型模板类型实参 `T: type` 传入仅在合法存在类型/指针/引用位置使用 `T` 的泛型类型或函数（例如 `UniquePtr[IDrawable]` 中的 `?*T` / `&T` / `&const T`，或 `template[T: type] func render(x: &const T)`）；若模板实例化体中在禁止的按值位置使用该 `T`（如 `var tmp: T`），于实例化点直接报无尺寸接口类型错误。
- **两种对称的运行期存在类型形态**（槽位 ABI 见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)，转换入口见 [`conv-implicit-polymorphic`](02-types-and-conversions.md#conv-implicit-polymorphic)）：
  1. **引用存在类型（`&Interface` / `&const Interface`）**：
     - 与一般引用类型 `&T` / `&const T` 一致（不可空、不可重绑定），允许出现在函数 / 方法形参、局部变量（`const d: &const IDrawable = q;`）、`struct` / `class` 实例字段（字段须标 `const`）、`tuple` 元素及函数返回类型中，运行期表示为双槽非拥有胖指针 `{data_ptr, vtable_ptr}`；
     - **支持任意在主定义实现了该接口的类型 `T`**（`struct`、`class`、`enum`、`union`，以及 `*T` / `*Interface` 解引用或子接口引用），零拷贝、零堆分配直绑；
     - `&Interface` 要求目标为 `MutablePlace`，允许调用接口的 `&self` / `&const self` 方法以及显式 `d.__deinit__()`（不可重绑，禁止对 `&Interface` 整体赋值或 `move`）；`&const Interface` 接受任意地点且仅允许调用 `&const self` 方法；不触发自动析构（局部 `const d: &const Interface = tempExpr;` 按 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime) 将临时对象寿命延长至 `d` 离开作用域）。
  2. **指针存在类型（`*Interface` / `*const Interface`，含可空 `?*Interface` / `?*const Interface`）**：
     - 与一般指针类型 `*T` / `*const T` 对称（可空、可重绑定、满足 `isUnmanaged(*Interface) == true`、支持按 `data_ptr` 执行 `==` / `!=` 与 `?*Interface == ?*Interface`、可存入 `List[*Interface]` / `UniquePtr[Interface]` / 字段 / 全局变量，并支持跨越 AOT / InkVM 动态边界 [`ffi-aot-vm-boundary`](09-layout-and-ffi.md#ffi-aot-vm-boundary)），运行期表示为双槽非拥有胖指针 `{data_ptr, vtable_ptr}`（可空形态以 `data_ptr == 0` 表示）；
     - **零重分配向上转型**：`*T`（任意实现 `Interface` 的具体类型指针，含 `new ConcreteType(...)` 堆指针与 `&x` 地址）或 `*SubIface` 均可隐式转为 `*Interface` / `*const Interface`，`*const T` / `*const SubIface` 隐式转为 `*const Interface`（多父接口向上转型通过虚表内嵌父接口虚表指针 O(1) 完成）；
     - **单层自动解引用与零方法名遮蔽**：`p.method(...)` / `p?.method(...)` 单层自动解引用分派接口方法（`*Interface` 允许 `&self` 与 `&const self`，`*const Interface` 仅允许 `&const self`）；`*Interface` / `*const Interface` **自身不挂载任何内置成员方法**（亦禁止 `extend *Interface` / `extend *const Interface`，杜绝遮蔽目标接口的同名方法），底层地址、裸字节指针与动态布局查询统一通过内置原语 `ptrAddr(p)`、`ptrData(p)`、`runtimeTypeOf(p)`、`runtimeSizeOf(p)`、`runtimeAlignOf(p)` 完成；
     - **堆释放 `delete` 与自定义分配器解耦析构 `(*p).__deinit__()`**：
       - 对经由 `new` 分配并转型的可变指针 `p: *Interface` / `?*Interface` 执行 `delete p;` 时，经虚表的 `delete_thunk` 确定性调用最派生具体类型的 `__deinit__` 并归还统一进程堆（`null` 时无操作，见 [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete)）；
       - 对自定义分配器 / Arena / SBO 管理的 `p: *Interface` 显式调用 `(*p).__deinit__()` 时，仅经虚表的 `drop_in_place` 槽执行具体对象析构链而**不释放内存**，再由调用方通过 `ptrData(p)`、`runtimeSizeOf(p)` 与 `runtimeAlignOf(p)` 归还自定义分配器。
- **具体动态虚表绑定（`*Base -> *Interface` 一致性保证）与封闭跨接口动态转型**：
  - 每个具体类型 `T` 对其实现的每个 `Interface` 持有静态只读虚表 `(T, Interface)`（完整内存与槽位布局见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)），包含最派生具体类型的 `type_id`、`rtti_ptr`（`#[reflect]` 时非空）、封闭静态接口表 `iface_table_ptr`、`size`、`align`、`drop_in_place`、`delete_thunk` 及全部接口方法直调槽位；
  - **向上转型点锁定最派生虚表**：从静态具体类型（`struct`/`enum`/`union`/`#[final] class` 或确定具体类型的 `class` 值）构造存在类型时，静态填入 `(T, Interface)` 虚表指针；**从非 `#[final]` 的多态 `*Base` / `&Base`（或 `*const Base` / `&const Base`）向上转型为 `*Interface` / `&Interface` 时，在转型点经 `data_ptr->vptr->iface_table_ptr` 动态查表载入实际最派生类 `(MostDerived, Interface)` 的静态虚表指针**。由此保证任意 `{data_ptr, vtable_ptr}` 的 `vtable_ptr` 恒精确对应 `data_ptr` 所指最派生具体类型——所有元数据查询（`runtimeTypeOf`/`runtimeSizeOf`/`runtimeAlignOf`）、`is`/`dynCast`/`checkCast`、析构/释放（`(*p).__deinit__()`/`delete p`）以及接口方法调用均可直接单跳读取 `vtable_ptr`，零元数据失配、零双层间接跳转；
  - **运行期类型检查与向下 / 跨接口转型**：由于每个具体类型实现的接口集合在其主定义处完全封闭，AOT 与 InkVM 之间无需全局动态注册表即可确定性执行：
    - 引用存在类型 `&const Interface` / `&Interface`：`x is ConcreteType`、`x is SubIface`、`x is OtherIface`（见 [`op-type-test-is`](05-expressions-and-flow.md#op-type-test-is)）；
    - 指针存在类型 `*Interface` / `*const Interface`（及可空形态）：`p is *ConcreteType` / `p is *SubIface` / `p is *OtherIface`，以及 `dynCast[*Target](p)` / `checkCast[*Target](p)`（`Target` 可为具体类型或任意运行期 `interface`；对静态可证明必不可能成立的转型直接报编译错误）。

```ink
public interface IDrawable {
    func draw(&const self) -> void;
}

public interface IResizable {
    func resize(&self, scale: f32) -> void;
}

template[E: type]
public interface IListener {
    func onEvent(&self, e: &const E) -> void;
}

// 纯 POD struct 实现多个 interface：对象本体仍为 16 字节纯 C 布局、零 vptr、isUnmanaged(Quad) == true
#[repr("C")]
public struct Quad : IDrawable, IResizable {
    public var x: f32;
    public var y: f32;
    public var w: f32;
    public var h: f32;

    public func draw(&const self) -> void {}
    public func resize(&self, scale: f32) -> void {
        self.w *= scale;
        self.h *= scale;
    }
}

public class Widget : IDrawable {
    public func draw(&const self) -> void {}
}

public class Button : Widget, IResizable {
    public var width: f32 = 100.0;
    #[override]
    public func draw(&const self) -> void {}
    public func resize(&self, scale: f32) -> void { self.width *= scale; }
}

func renderOnce(d: &const IDrawable) -> void {
    d.draw();                                            // OK: 零堆分配引用存在类型分派
}

func existentialDemo(items: &List[*IDrawable]) -> void {
    const q = Quad(x = 0.0, y = 0.0, w = 10.0, h = 20.0);
    const view: &const IDrawable = q;                    // OK: 纯 POD struct 零堆分配直绑 &const IDrawable
    view.draw();
    renderOnce(q);

    // var bad: IDrawable = q;                           // Error: 禁止无包装按值 Interface 类型
    const d1: *IDrawable = new Quad(x = 0.0, y = 0.0, w = 1.0, h = 1.0);
    const d2: *IDrawable = new Button();                 // OK: *Button -> *Widget -> *IDrawable
    renderOnce(*d1);
    if (d1 != d2) {                                      // OK: *IDrawable 支持按 data_ptr 判等
        const r: ?*IResizable = dynCast[*IResizable](d2); // OK: 封闭接口表支持确定性跨接口转型
        r?.resize(2.0);
    }
    items.push(d1);
    items.push(d2);
}
```

### iface-class-ref-self

**`interface` 声明契约、方法兑现、可见性与默认方法规则** `[DONE]`

- **`interface` 成员与声明约束**：
  - **仅允许运行期实例方法**：`interface` 体内只允许声明非 `static`、非泛型（无 `TemplateHeader`）、非 `comptime` 的运行期实例方法（对应 BNF `InterfaceFuncDecl`，首参接收者必须为 `&self` 或 `&const self`，**禁止按值 `self`**），以及在展开期生成此类方法的 `comptime if` / `comptime for` / `comptime { ... }` / `$(Expr);`；
  - **明确禁止项**：禁止在 `interface` 内声明字段、`static` 方法、`comptime` 方法、泛型方法、`using` 类型别名、嵌套类型，以及任何形参默认值 `= Expr`（如需缺省实参快捷入口，在接口内声明转发至全参方法的默认方法重载即可）；
  - **禁止独立 `Self` 与接收者依赖签名**：`interface` 作用域不注入隐式 `Self`（见 [`basic-contextual-self`](01-basic-concepts.md#basic-contextual-self)），且非接收者形参类型、返回类型与父接口列表均禁止出现依赖具体实现类型的类型表达（包括在返回类型位使用 `(typeof(self))` 等等价引用）；
  - **禁止接口继承环**：`interface` 的 `BaseClause` 经条件项 `ComptimeBaseIf` 与参数包展开后，仅允许包含其他具体或已实例化运行期 `interface`，直接或间接继承成环直接报编译错误；
  - **编译期结构化能力约束**：需要表达依赖 `Self`、关联类型或运算符的编译期静态协议（如 `Comparable`、`Iterator`、`Clone`、`__add__`）时，直接使用结构化方法 + `using` 成员类型别名 + `where (...)` 配合可复用 `comptime func` 谓词与 `typeInfo(T)` 反射（见 [`gen-two-phase`](07-generics.md#gen-two-phase)），不通过 `interface` 建模。
- **实现方签名兑现、重复接口与可见性契约**：
  - **封闭于主定义与基类沿用**：实现 `interface`（含传递继承的全部父接口方法）必须在 `struct` / `class` / `enum` / `union` 主定义体内完成；`class` 派生类不仅沿用基类已实现的接口，其继承自基类的普通 `public` 具体虚方法若与派生类新声明 `interface` 的方法签名及 `#[noreturn]` 契约逐项严格一致，亦可直接满足该新接口要求（无需重复转发）；
  - **同一 `BaseClause` 中的重复接口**：在同一声明的 `BaseClause` 中直接重复写出同一具体非泛型接口（如 `struct S : IA, IA`）报编译错误；经由子父接口冗余列出（如 `IB : IA` 时的 `struct S : IB, IA`）或泛型模板实例化后产生同一具体接口（如 `S[A, B] : IListener[A], IListener[B]` 代入 `A = i32, B = i32`）自动去重合并为单次实现；
  - **强制 `public` 非泛型非 `comptime` 非 `static` 实例方法**：实现类型（含 `struct` / `class` / `enum` / `union`）中兑现 `interface` 方法的声明必须为显式标注 `public` 的非 `static`、非泛型、非 `comptime` 运行期实例方法；
  - **签名逐项严格一致与 `#[noreturn]` 协变**：接收者修饰符（`&self` vs `&const self`）、非 `self` 形参的**个数、静态类型（含按值 `T` / `&T` / `&const T` 区分）与命名参数标签**以及**返回类型**（接口方法不做协变返回）均须与接口声明**逐项严格一致**；若接口方法标注了 `#[noreturn]`，实现方法必须同样标注 `#[noreturn]`（见 [`flow-noreturn`](05-expressions-and-flow.md#flow-noreturn)）；
  - **实现侧默认实参与接口视角隔离**：实现类型在自身具体方法上声明的形参默认值不影响接口协议匹配；通过存在类型（`&Interface` / `&const Interface` / `*Interface` / `*const Interface`）调用时始终按接口声明签名检查实参（无默认值），通过具体类型（及其派生 `class`）调用时按该具体类型声明及其继承规则（[`class-inherit-vdispatch`](#class-inherit-vdispatch)）补全默认值；
  - **接收者可变性统一遵守**：调用 `&self` 接口方法要求接收者为 `MutablePlace`（`*const Interface` / `&const Interface` 不可调用 `&self` 方法）；调用 `&const self` 接口方法接受 `MutablePlace`、`ConstPlace` 或 `Rvalue`。
- **接口默认方法的检查时机与 `class` 虚表规则**：
  - **按接口契约单次检查**：带函数体的 `interface` 默认方法在**接口定义点（泛型接口在接口实例化点）按接口自身契约单次执行类型检查**（不是按每个实现类型重做鸭子类型实例化）；默认方法体内的 `self` 仅具备本接口及其父接口声明的方法视图，**禁止**对 `self` 整体赋值（`self = ...`）、`move(self)`、使用 `super` 或查询具体实现类型字段；
  - **自动进入 `class` 虚表**：当 `class` 实现含默认方法的 `interface` 且未在类体内显式重声明该方法时，该接口默认方法自动作为 `public` 虚方法进入该 `class` 的虚表；其派生类可直接继承，或使用 `#[override]` 显式覆写该默认方法。

### iface-disambig

**多接口继承与实现的同名方法合并、菱形默认冲突与不兼容签名诊断** `[DONE]`

当一个子接口继承多个父接口（`interface C : A, B`）或一个复合类型主定义实现多个接口（`struct/class/enum/union S : A, B`）时，按以下规则合并方法集合：

1. **完全同签名合并与 `#[noreturn]` 汇合**：若多个接口声明了名称、接收者修饰符（`&self` vs `&const self`）、所有非 `self` 形参类型与命名参数标签以及返回类型均完全一致的方法，则它们合并为**同一逻辑签名**——实现类型 `S` 只需提供一份 `public` 实现即可同时满足全部相关接口；若任一来源接口对该签名标注了 `#[noreturn]`，则合并后的逻辑签名要求 `#[noreturn]`（实现方及子接口新默认体均须标注 `#[noreturn]`）；
2. **合法重载共存**：若多个接口的同名方法在形参个数、形参静态类型、命名参数标签或接收者可变性（`&self` vs `&const self`）上满足 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 可区分条件，则在子接口与实现类型中作为合法重载共存，在存在类型虚表中各自拥有独立槽位；
3. **默认方法支配、重新抽象、菱形冲突与基类优先**：
   - **子接口覆写与重新抽象**：若子接口 `IB : IA` 对父接口 `IA` 的默认方法提供了新默认实现体，则 `IB` 的默认实现**支配（覆盖）** `IA` 的默认实现；若 `IB` 将其重新声明为无体抽象方法 `;`，则取消对 `IA` 默认实现的继承，要求下游实现类型显式实现；
   - **唯一支配默认 vs 冲突消歧**：在多路径菱形继承或实现中，若全部提供默认实现的来源均指向同一份祖先默认体，或存在唯一最具体子接口默认体支配其余全部来源，则自动采用该唯一默认实现；反之，若存在**两条以上互不支配的路径提供了互异默认体**、**某未支配路径重抽象 `;` 而另一路径保留默认体**，或**一无关接口声明抽象方法而另一无关接口提供同签名默认体**，则在子接口定义处须显式提供新默认体或重新声明为抽象 `;`，在实现类型处须显式提供 `public` 实现（可在实现体内经 [`Type.method(self, ...)`](#class-super-dispatch) 如 `ILogger.tag(self)` 委派至特定父接口默认体），否则报接口默认方法冲突错误；
   - **`class` 基类具体方法优先于新接口默认**：对 `Derived : Base, Iface`，若基类 `Base` 已提供与 `Iface` 默认方法签名及 `#[noreturn]` 完全兼容的 `public` 具体实现，则优先沿用 `Base` 的实现而不与 `Iface` 默认体冲突（若 `Derived` 希望改用 `Iface` 默认体，显式 `#[override]` 并委派 `Iface.method(self, ...)`）；
4. **不兼容冲突签名直接报错**：若多个接口的同名方法违反 [`basic-overload-excluded`](01-basic-concepts.md#basic-overload-excluded)（例如形参签名相同但返回类型不同，或仅非 `self` 形参的按值 `T` 与 `&T` 修饰不同），在子接口声明或实现类型主定义处直接报**接口签名不兼容冲突**错误（同一类型不可直接同时实现两个签名互斥的接口；如需适配外部冲突接口，使用轻量适配器 `struct` 分别封装）。

```ink
public interface ILogger {
    func tag(&const self) -> string { return "log"; }
    func write(&self, msg: string) -> void;
}

public interface IMetrics {
    func tag(&const self) -> string { return "metrics"; }
    func write(&const self, code: i32) -> void;          // 与 ILogger.write 签名可重载共存
}

public interface IBad {
    func tag(&const self) -> i32;                        // 返回类型与 ILogger.tag 冲突
}

public struct Telemetry : ILogger, IMetrics {
    public func tag(&const self) -> string { return "telemetry"; } // OK: 显式覆写解决菱形默认方法冲突
    public func write(&self, msg: string) -> void {}               // OK: 满足 ILogger.write
    public func write(&const self, code: i32) -> void {}           // OK: 与上方 write 重载共存，满足 IMetrics.write
}

// struct BadCombo : ILogger, IBad {}                    // Error: iface-disambig（tag 返回类型 string vs i32 冲突）
```

---

## 4. 纯方法扩展（`extend`）的模板参数推导与可见性

`extend` 专用于为已有类型（含内置类型与泛型类型）补充导入级静态派发辅助方法、`using` 类型别名与 `static comptime const` 常量，不改变目标类型的布局、虚表或接口实现集。

### extend-template-params

**`extend` 目标边界、模板参数唯一推导与默认值限制** `[DONE]`

`extend` 声明不存在调用点显式传入 `[...]` 模板实参的语法（调用 `x.helper(...)` 时只能从接收者静态类型 `S` 反推 `extend` 自身的模板参数）。所有 `extend TargetType { ... }` 均须在**模板定义点 / 模块登记阶段**满足以下约束（违者立即报编译错误）：

- **禁止默认模板参数**：`extend` 的 `TemplateHeader` **禁止**为任何模板参数声明默认值（如 `template[T: type = i32] extend ...`）。
- **目标类型规范化与禁止目标**：执行判定前，对 `TargetType` 完全展开透明 `using` 类型别名（[`type-alias-using`](02-types-and-conversions.md#type-alias-using)）、补齐目标类型自身声明的默认模板实参，并折叠不依赖当前模板参数的地面编译期常量：
  - **禁止的顶层目标**：禁止将 `void`、顶层引用 `&U` / `&const U`（引用透明代理底层类型 `U` 的方法，允许引用出现在 `tuple` / `func` 等复合目标内部）、裸运行期接口 `Interface`、接口存在类型指针 `*Interface` / `*const Interface`，以及无外层刚性类型构造器包裹的**裸模板参数**（如无约束全类型匹配 `template[T: type] extend T`）用作 `extend` 的顶层目标；
  - **指针扩展匹配边界**：形如 `template[T: type] extend *T` 或 `template[T: type] extend *const T` 的泛型指针扩展仅匹配**单槽具体类型原生指针**，**绝不**匹配双槽存在类型指针 `*Interface` / `*const Interface`（保持 [`iface-polymorphism`](#iface-polymorphism) 的零遮蔽契约）；
  - **纯刚性目标结构**：规范化后的 `TargetType` 仅允许由具体刚性类型/常量值、裸模板参数 `T` / `N`、单射结构化类型构造器（名义复合类型及其嵌套类型、`array` / `slice` / `mut_slice` / `tuple` / `Code`、`*U` / `*const U`、`?U`、`func(...) -> R`、内部 `&U` / `&const U`）以及每个平铺实参/形参列表至多 1 个单参数包展开项 `Pattern...` 递归构成；**禁止**在 `TargetType` 中写入依赖当前模板参数的计算表达式（如 `array[i32, N + 1]`、`T.Item`、`Ts...[0]`）或同列表多包展开（算术或成员等式条件应引入独立裸参数并写入 `where (...)`，如 `template[N: usize, M: usize] where (M == N + 1) extend DimPair[N, M] { ... }`）；
  - **全部模板参数受约束出现**：`extend` 的每个模板参数都必须能从规范化后的 `TargetType` **结构化唯一反推**（至少出现一次于非包展开的刚性位置，或参数包自身按包展开模式出现）；仅出现在 `where (...)`、方法体、被透明 `using` 丢弃位置的参数，或仅出现在参数包展开内部的非包参数（如 `template[T: type, Us: type...] extend tuple[Pair[T, Us]...]`），均不计作受约束，定义点立即报错；仅服务于单个方法的额外泛型参数须声明在该方法自身的 `TemplateHeader` 上。

```ink
struct User {}
template[T: type] struct Holder { public var inner: T; }
template[X: usize, Y: usize] struct DimPair {}

// OK: 全部模板参数均可从 TargetType 结构化唯一反推
template[T: type]
extend Holder[T] {
    public func unwrap(&const self) -> &const T { return self.inner; }
}

template[N: usize, M: usize]
where (M == N + 1)
extend DimPair[N, M] {
    public func isNext(&const self) -> bool { return true; }
}

// Error（定义点立即报错）
// template[T: type = i32] extend Holder[T] {}           // Error: extend 禁止默认模板参数
// template[T: type] extend User { public func take(&const self, x: T) -> void {} } // Error: 无法从 User 反推 T（应写在 take 上）
// template[N: usize] extend array[i32, N + 1] {}        // Error: TargetType 禁止依赖模板参数的计算表达式
```

### extend-methods

**纯方法扩展的可见域、静态派发与歧义处理** `[DONE]`

- `extend TargetType { ... }` 允许任意模块为已有类型补充辅助方法（含静态方法、实例方法与结构化协议方法如 `toString`、`__iter__`、`__add__`、`__call__` 等）、`using` 类型别名与 `static comptime const` 常量（禁止新增实例字段、运行期 `static var/const`、嵌套类型、`__init__`、`__deinit__` 与 `__copy__`，见 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context)；省略可见性时成员默认为 `private`，见 [`basic-vis-default`](01-basic-concepts.md#basic-vis-default)）。
- **模块级可见域与导入粒度**：
  1. **定义模块内部**：声明 `extend` 的模块自身可见其中的全部成员（含 `private` 成员）；
  2. **跨模块激活条件**：当且仅当使用方模块通过 `import M;`、`import M as Alias;` 或 `from M import *;` 导入模块 `M` 时，激活 `M` 内的全部 `public` `extend` 成员（随隐式 Prelude 自动导入的 `std.core` 核心扩展在所有模块中均可见，见 [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin)）；
  3. **精准符号导入不激活 `extend`**：`from M import Sym;` 仅导入具名符号 `Sym`，**不**激活模块 `M` 的 `extend` 块。
- **泛型模板内的 `extend` 可见性（定义点闭合原则）**：
  - 泛型函数、泛型类型与泛型方法的模板体在实例化点解析成员方法与结构化协议（含 `toString`、`__iter__`、`__add__` 等）时，**严格仅检索模板定义所在模块（及其模块导入）与隐式 Prelude（`std.core`）中的可见 `extend`，以及类型 `T` 自身主定义与基类成员**，**绝不**将调用点模块额外导入的 `extend` 泄漏进入泛型模板体内（保证同一模板实例 `(Template, Args)` 全局 ODR 唯一，且单态化缓存键仅取决于模板定义与实参，见 [`gen-two-phase`](07-generics.md#gen-two-phase)）。
- **严格静态派发**：通过 `extend` 为 `class` 追加的方法一律按 [`class-dispatch-static`](#class-dispatch-static) 执行静态派发，不进入 `class` 虚表，不影响 `T is Iface` 结果。
- **歧义与冲突诊断**：
  - **方法歧义**：同一作用域内若多个可见 `extend`（或类型主定义与可见 `extend`）为同一类型定义了同名且按 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 与 [`call-overload-ranking`](04-calls-and-lifecycle.md#call-overload-ranking)–[`call-overload-tiebreak`](04-calls-and-lifecycle.md#call-overload-tiebreak) 无法消歧的方法，调用处直接报歧义错误；
  - **`using` 与 `static comptime const` 冲突**：同一作用域内若可见 `extend` 提供的 `using` 类型别名或 `static comptime const` 与类型主定义（含基类可见成员）或其他可见 `extend` 同名，使用处直接报成员歧义错误。
