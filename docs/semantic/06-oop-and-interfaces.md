# 06. 面向对象、值类型、封闭式运行期 `interface` 与 `extend` `[DONE]`

本册定义 `class` 单继承与虚分派机制、值类型（`struct` / `enum` / `union`）的无继承零 `vptr` 约定、封闭式运行期 `interface` 及其存在类型（`&Interface` / `&const Interface` 与 `*Interface` / `*const Interface`）、多接口合并与菱形冲突处理，以及纯导入级辅助扩展 `extend` 的模板参数推导与可见性规则。

- **前置参考**：[02-types-and-conversions.md](02-types-and-conversions.md)（多态隐式转换与 `dynCast` / `checkCast`）、[03-memory-and-ownership.md](03-memory-and-ownership.md)（RAII 值/内联内存模型、`new` / `delete` 与 `unmanaged`）、[07-generics.md](07-generics.md)（两阶段模板检查、`where` 布尔谓词与参数包）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`TopLevelTypeDecl`、`StructDeclCore`、`ClassDeclCore`、`EnumDeclCore`、`UnionDeclCore`、`InterfaceDeclCore`、`InterfaceFuncDecl`、`ExtendDecl`、`BaseClause`、`BaseItem`、`ComptimeBaseIf`）

---

## 1. `class` 继承与虚分派

### class-inherit-vdispatch

**单基类继承、默认虚分派与 `#[override]` / `#[final]`** `[DONE]`

- `class` 支持**单基类继承 + 多封闭式运行期接口实现**（`BaseClause` 支持参数包展开与编译期条件基类/接口 `comptime if (cond) BaseType (else ...)?`，全部条件与参数包在实例化点展开后，至多允许包含 1 个非 `#[final]` 的基类 `class`，其余全部项须为运行期 `interface`；禁止继承 `struct` / `enum` / `union`）。`class` 采用单 `vptr` 内联值/RAII 布局，跨继承层的多态传递通过 `&Base` / `&const Base` 或 `*Base` / `*const Base` 完成，禁止按值对象切片（见 [`mem-class-raii`](03-memory-and-ownership.md#mem-class-raii) 与 [`conv-implicit-polymorphic`](02-types-and-conversions.md#conv-implicit-polymorphic)）。
- `class` 主定义内声明的 `public`、非 `static`、非 `comptime`、使用 `&self` 或 `&const self` 的非泛型普通实例方法（以及该类因实现 `interface` 而继承的接口默认方法，见 [`iface-class-ref-self`](#iface-class-ref-self)）**默认采用虚分派（动态绑定）**；编译器不设 `#[virtual]` 属性。
  - **显式可见性提示**：由于省略可见性默认为 `private`（[`basic-vis-default`](01-basic-concepts.md#basic-vis-default)）且 `private` 方法强制静态派发（[`class-dispatch-static`](#class-dispatch-static)），所有希望被派生类覆写的虚方法以及兑现 `interface` 的方法均须显式标注 `public`（同模块继承亦同）；
  - **接口实现自动沿继承链传递**：若基类 `Base` 在主定义中实现了某 `interface`（含直接实现与父接口链），全部派生类 `Derived : Base` 无条件自动继承该接口实现及其存在类型转换能力，禁止在 `Derived` 的 `BaseClause` 中重复列出 `Base` 已实现的同一接口；由于 `Base` 兑现接口的方法（含继承的接口默认方法）均已进入 `Base` 的类虚表，`Derived` 可一律通过 `#[override]` 覆写定制多态行为；
  - **隐式虚析构 `__deinit__`**：所有 `class` 的析构函数 `func __deinit__(&self) -> void`（无论用户显式定义还是编译器自动合成）均**隐式采用虚分派**，使经 `delete basePtr` 或 `(*basePtr).__deinit__()` 销毁派生类时按实际动态类型由派生类向基类自动链式析构（见 [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete) 与 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)）；**禁止**在 `__deinit__` 上标注 `#[override]` 或 `#[final]`；
  - **按值 `self` 方法不参与虚分派**：按值接收者 `self` 会消耗/搬移固定尺寸对象，仅允许声明在 `#[final]` `class` 上（见 [`call-param-class-self`](04-calls-and-lifecycle.md#call-param-class-self)），不进入虚表且不可覆写。
- **覆写与配套内置属性**（见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)）：
  - **`#[override]`（覆写强制显式标注）**：派生类覆写基类虚方法（含基类实现的接口方法或继承的接口默认方法）**必须显式标注 `#[override]`**（漏标直接报编译错误，防止意外同名冲突或静默覆写）；未命中基类虚方法或签名不兼容同样报编译错误：
    - **签名逐项严格一致与单继承原生指针/引用协变返回**：除可见性须保持 `public`、接收者修饰符（`&self` vs `&const self`）严格一致外，所有非 `self` 形参的**个数、静态类型（含按值 `T` / `&T` / `&const T` 区分，见 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)）与命名参数标签**均须与基类虚方法逐项严格一致；返回类型须满足以下二者之一：
      1. 与基类虚方法返回类型严格一致；
      2. **单继承 `class` 原生指针 / 引用协变返回**：基类返回 `*Base` / `*const Base` / `&Base` / `&const Base` / `?*Base` / `?*const Base` 时，派生类覆写允许返回对应严格派生类 `Derived` 的 **`*Derived` / `*const Derived` / `&Derived` / `&const Derived` / `?*Derived` / `?*const Derived`**（要求指针 vs 引用种类、可变 vs `const` 只读限定以及可空层数 `0` vs `1` 均严格一致——例如 `*Derived` 不得覆写 `*const Base` 或 `?*Base`，亦不放开多层 `??*Derived`、按值 `Derived -> Base`、泛型容器 `UniquePtr[Derived] -> UniquePtr[Base]` 或单槽 `*Concrete` 与双槽胖指针 `*Interface` 之间的协变；得益于 Ink `class` 单继承前缀布局兼容，该协变返回零 thunk、零运行期开销，虚表槽位直接填入派生类函数入口）。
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
  - `super.f(...)` **绕过运行期虚表（vtable）动态分派，采用非虚静态直接分派**：编译期以**当前 `class` 的直接基类**作为查找起点，沿 `class` 基类继承链向上收集可见的同名实例方法候选（涵盖直接基类及其祖先 `class` 的虚方法、非虚实例方法、泛型实例方法、`comptime` 实例方法、基类继承的接口默认实现，以及当前作用域可见的针对直接基类或其祖先类的 `extend` 方法；不包含当前类及其更深派生类的 `#[override]`、新增重载或 `extend` 方法），经 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable)–[`call-overload-tiebreak`](04-calls-and-lifecycle.md#call-overload-tiebreak) 选定唯一候选后，**静态锁定至直接基类视图下的具体实现并直接调用**（若直接基类未覆写该虚方法，则静态锁定至沿继承链向上最近定义或覆写该方法的祖先实现或接口默认实现，不按 `self` 的运行期动态类型向下分派至派生类覆写）；
  - **被调基类方法内部仍维持正常多态**：`super.f(...)` 仅对该次调用本身绕过虚分派；进入目标基类方法体后，其内部通过 `self.g(...)` 发起的虚方法调用仍按 `self` 的实际运行期动态类型正常执行虚分派（构造期遵循 [`init-definite`](04-calls-and-lifecycle.md#init-definite) 指向已完成确定性初始化的最高类级别虚表；析构期遵循 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate) 逐层回退虚表）。
- **默认实参、实例成员访问与禁止项**：
  - **默认实参**：`super.f(...)` 省略带默认值的实参时，对虚方法沿用 [`class-inherit-vdispatch`](#class-inherit-vdispatch) 与 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable) 统一规则，取**首次引入该虚方法的基类声明**上的默认实参（在该基类定义作用域解析并于调用点按需重新求值）；对非虚方法取被选定重载声明上的默认实参；
  - **实例字段与动态成员**：`super.field` 与 `super.$#(Expr)`（见 [`meta-quote-hygiene`](08-comptime-and-metaprog.md#meta-quote-hygiene)）从直接基类起沿基类继承链查找可见的实例字段或实例方法，遵守 [`basic-vis-default`](01-basic-concepts.md#basic-vis-default) 模块级 `private` 访问控制；在 `&self` 方法中基类 `var` 实例字段归属 `MutablePlace`、`const` 非引用字段归属 `ConstPlace`；在 `&const self` 方法中所有经 `super` 访问的基类字段统一遵守 [`place-const-value`](03-memory-and-ownership.md#place-const-value) 深度只读语义（`&T` 引用字段按 [`place-const-ref-view`](03-memory-and-ownership.md#place-const-ref-view) 浅绑定规则处理）；
  - **禁止 `static` 成员与显式 `__init__` / `__deinit__`**：`super` 仅访问实例成员，禁止经 `super.staticMember` 访问基类 `static` 字段或 `static` 方法（应以基类名限定写作 `Base.staticMember`），亦禁止经 `super.__init__(...)`、`super.__deinit__()` 或 `super.$#("__init__")(...)` / `super.$#("__deinit__")()` 直接调用构造器或析构器（见 [`init-syntax-scope`](04-calls-and-lifecycle.md#init-syntax-scope) 与 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)）；
  - **构造期未就绪边界**：在派生类 `__init__` 中，遵循 [`init-definite`](04-calls-and-lifecycle.md#init-definite)：`super(...)` 实参求值期间禁止访问 `super`；在基类与本级所有必需实例字段完成确定性初始化之前，禁止调用 `super.method(...)`（未就绪期统一禁止经 `self` 或 `super` 发起实例方法调用或传出 `self`，且此时对象虚表仍维持直接基类级别；本级全部必需字段就绪并切换至本级虚表后方可调用 `super.method(...)`，此时目标基类方法内部经 `self` 发起的虚分派指向本级虚表，不向下分派至更深层尚未初始化的派生类）。
- **类型限定静态实例方法调用（`Type.method(receiver, args...)`，含跨层祖先基类调用）**：
  - **直接调用形态（不引入成员指针类型）**：允许对任意具名复合类型（`class`、`struct`、`enum`、`union`，含泛型实例化 `Type[Args]` 及动态成员名 `Type.$#(name)`）或带默认实现体的运行期 `interface`（如 `ILogger.tag(self)` 用于 [`iface-disambig`](#iface-disambig) 多接口默认冲突显式委派），以 **`Type.method(receiver, args...)`** 形态直接传入显式接收者调用其可见实例方法（含当前作用域可见的 `extend Type` 实例方法）；**仅限直接调用形态**，不引入一等成员指针类型（需要回调值时通过无捕获 `lambda(x: &Type, ...) => Type.method(x, ...)` 表达，见 [`closure-fn-value`](04-calls-and-lifecycle.md#closure-fn-value)）；
  - **显式接收者与跨层非虚静态直接分派**：首实参必须为**位置实参**（禁止使用命名实参标签绑定 `self`），须满足所选实例方法的 `self` 接收者类型与可变性要求（对 `class` 允许传入 `Type` 或其任意派生类的 `MutablePlace` / `ConstPlace` / `Rvalue` 对应 `&self` / `&const self`；对 `struct` / `enum` / `union` / `#[final] class` 亦支持按值 `self`；对 `interface` 默认方法允许传入任意实现了该接口的接收者，禁止对无函数体的抽象接口方法直接限定调用）；编译期以 `Type` 为查找起点沿其基类链收集候选（不含更深派生类的 `#[override]`），**绕过 vtable 静态直接派发至 `Type` 视图下的具体实现**（由此派生类内部可写 `GrandBase.tag(self)` 跨层直调祖先实现，类外部亦可写 `Base.tag(derivedObj)` 静态绕过虚分派；进入目标方法体后，其内部通过 `self.other()` 发起的虚调用仍按 `self` 实际动态类型正常虚分派）；
  - **与 `static` 方法共存及安全边界**：当 `Type` 同时存在可见的同名 `static` 方法与实例方法时，调用 `Type.method(a1, ...)` 将两者统一并入 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable) 重载候选集（`static` 候选绑定全部实参至普通形参，实例候选将首位置实参绑定至 `self`、其余实参绑定至普通形参），按常规分级与决胜规则选出唯一最佳候选，平级报歧义错误；与 `super` 对称，**禁止**经 `Type.__init__(...)` / `Type.__deinit__(...)` 直接调用构造器或析构器，在 `__init__` 未就绪期禁止传入未就绪的 `self`，且虚方法默认实参仍统一取自首次引入该虚方法的基类声明。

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

- **禁止值类型继承**：`struct`、`enum`、`union` **均不支持类型继承**，禁止继承任何 `struct` 或 `class`；其主定义的 `BaseClause` 仅允许列出所实现的封闭式运行期 `interface`（支持多 `interface` 实现，不允许经 `extend` 事后追加接口实现）。
- **零开销值布局（实现 `interface` 亦无隐藏 `vptr`）**：所有 `struct`、`enum`、`union` 无论实现多少个 `interface`，其对象本体均**无隐藏虚表指针（无 `vptr`）**，运行期多态所需的 `vtable_ptr` 外置在 `&Interface` / `*Interface` 双槽胖指针句柄中；因此纯值 `struct` 完整保留 `unmanaged`、`#[repr("C")]`、`#[packed]`、`union` 与 FFI 内存布局兼容性（见 [`mem-unmanaged-def`](03-memory-and-ownership.md#mem-unmanaged-def) 与 [`layout-repr-c`](09-layout-and-ffi.md#layout-repr-c)）。
- **多态与复用分工（编译期约束与运行期接口正交解耦）**：
  1. **开放式单继承树与运行期虚分派**：使用 `class`（单 `vptr` 内联按值 RAII 布局，经 `&Base` / `&const Base` 或 `*Base` / `*const Base` 多态传递，配合 `new` / `delete` 或标准库智能指针管理堆生命周期，见 [`class-inherit-vdispatch`](#class-inherit-vdispatch)）；
  2. **编译期零开销静态多态与协议约束**：使用两阶段泛型模板 `template[...]` 配合 `where (...)` 布尔断言（复用 `comptime func` 谓词、`typeInfo(T)` 反射、`T is Iface` 与结构化协议方法如 `__add__` / `__eq__` / `__iter__` / `toString`，成员关联类型直接使用 `using` 类型别名），走零开销单态化静态派发（见 [`gen-two-phase`](07-generics.md#gen-two-phase)）；
  3. **跨具体类型运行期动态多态（封闭式运行期 `interface` 存在类型）**：短寿命非空借用使用引用存在类型 `&Interface` / `&const Interface`（零堆分配、零拷贝）；需要可空、可重绑、存入异构集合（如 `List[*Interface]`）、由 `new` / `delete` 或标准库智能指针（如 `UniquePtr[Interface]`）管理堆生命周期、由自定义分配器 / Arena 托管（`(*p).__deinit__()` + `ptrData` / `runtimeSizeOf` / `runtimeAlignOf`）或跨越 AOT / InkVM 动态边界时，使用指针存在类型 `*Interface` / `*const Interface`（见 [`iface-polymorphism`](#iface-polymorphism)）；
  4. **紧凑标签分派与底层自定义动态派发**：纯标量 `enum` 作为判别标签配合 `switch` / `if` 分流，或配合无标签 `union` / `*T` + 静态 VTable 结构体组合（可由 `comptime` 反射自动生成）；字段复用通过首字段组合、方法复用通过 `interface` 默认方法或 `@decorator` 委托完成。

---

## 3. 封闭式运行期 `interface`、存在类型与多接口合并

### iface-polymorphism

**封闭式运行期 `interface`、双槽存在类型（`&Interface` / `*Interface`）与 `.rodata` 虚表布局** `[DONE]`

Ink 的 `interface` 专用于**运行期动态多态**，并在实现类型的主定义处封闭声明（不支持事后 `extend T : Iface`），同时严格保证**零隐式堆分配**：

- **封闭实现、条件接口实现与泛型接口模板**：
  - `interface` 仅允许在 `struct`、`class`、`enum`、`union` 的**主定义 `BaseClause`** 中声明实现（`extend` 仅用于纯导入级辅助方法，见 [`extend-methods`](#extend-methods)；内置标量/复合类型与 FFI 不透明类型不可实现运行期 `interface`；需将外部包的已有类型适配至本包接口时，使用轻量适配器 `struct` 包装）；
  - **条件基类 / 接口实现（`ComptimeBaseIf`）**：`BaseClause` 允许通过 `comptime if (cond) BaseType (elif (cond2) BaseType)* (else BaseType)?` 按编译期 `bool` 条件决定是否纳入对应基类、接口或参数包（遵循 [`gen-two-phase`](07-generics.md#gen-two-phase) 两阶段检查：未命中分支跳过名称解析与语义检查；无 `else` 且条件全为 `false` 时贡献 0 项，若所有 `BaseItem` 均贡献 0 项则等价于无基类/无接口实现），使泛型容器（如 `Box[T]`、`UniquePtr[T]`）可按 `T` 的能力条件实现运行期 `interface`，亦使泛型 `interface` 可按条件继承父接口；
  - `interface` 支持 `TemplateHeader`（如 `template[E: type] interface IListener { func onEvent(&self, e: &const E) -> void; }`），在实例化点代入具体模板实参后生成独立的具象运行期接口（不同模板实参实例如 `IListener[MouseEvent]` 与 `IListener[KeyEvent]` 为不同的运行期接口类型）；
  - 所有具体或已实例化的运行期 `interface` 均遵守 [`iface-class-ref-self`](#iface-class-ref-self) 约束，**天然全部满足运行期存在类型条件**（无需额外的对象安全筛选或 `Self` 依赖分类）。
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
     - **零重分配向上转型**：`*T`（任意实现 `Interface` 的具体类型指针，含 `new ConcreteType(...)` 堆指针与 `&x` 地址）或 `*SubIface` 均可隐式转为 `*Interface` / `*const Interface`，`*const T` / `*const SubIface` 隐式转为 `*const Interface`（多父接口向上转型通过 `.rodata` 虚表内嵌父接口虚表指针 O(1) 完成）；
     - **单层自动解引用与零方法名遮蔽**：`p.method(...)` / `p?.method(...)` 单层自动解引用分派接口方法（`*Interface` 允许 `&self` 与 `&const self`，`*const Interface` 仅允许 `&const self`）；`*Interface` / `*const Interface` **自身不挂载任何内置成员方法**（杜绝遮蔽目标接口的同名方法），底层地址、裸字节指针与动态布局查询统一通过内置原语 `ptrAddr(p)`、`ptrData(p)`、`runtimeTypeOf(p)`、`runtimeSizeOf(p)`、`runtimeAlignOf(p)` 完成；
     - **堆释放 `delete` 与自定义分配器解耦析构 `(*p).__deinit__()`**：
       - 对经由 `new` 分配并转型的可变指针 `p: *Interface` / `?*Interface` 执行 `delete p;` 时，经 `.rodata` 虚表的 `delete_thunk` 确定性调用具体类型的 `__deinit__` 并归还统一进程堆（`null` 时无操作，见 [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete)）；
       - 对自定义分配器 / Arena / SBO 管理的 `p: *Interface` 显式调用 `(*p).__deinit__()` 时，仅经虚表的 `drop_in_place` 槽执行具体对象析构链而**不释放内存**，再由调用方通过 `ptrData(p)`、`runtimeSizeOf(p)` 与 `runtimeAlignOf(p)` 归还自定义分配器。
- **`.rodata` 静态虚表布局与封闭跨接口动态转型**：
  - 每个具体实现 `(T, Interface)` 在 `.rodata` 发射静态只读虚表，包含头部元数据与定长方法槽位：
    1. `type_id`：具体类型的唯一规范身份标识（即使未标注 `#[reflect]` 亦存在，轻量无字段/方法反射膨胀；当底层为非 `#[final] class` 且由 `*Base` 向上转型时，动态身份与接口表经 `data_ptr->vptr` 读取最派生类头部）；
    2. `rtti_ptr`：`?RuntimeTypeInfo`（仅标注 `#[reflect]` 时非空，供 `runtimeTypeOf(obj)` 读取，见 [`reflect-runtime`](08-comptime-and-metaprog.md#reflect-runtime)）；
    3. `iface_table_ptr`：指向该具体类型在主定义处生成的**封闭静态接口表**（映射每个已实现接口至其 `.rodata` 虚表指针）；
    4. `size: usize` 与 `align: usize`：具体对象的运行期字节尺寸与对齐（供 `runtimeSizeOf(obj)` / `runtimeAlignOf(obj)` 查询）；
    5. `drop_in_place`（仅析构槽，供 `(*p).__deinit__()` 使用）与 `delete_thunk`（析构并释放至进程堆，供 `delete p` 使用）；
    6. 定长接口方法槽位表（含继承自父接口的全部方法槽位，以及多父接口向上转型所需的父虚表指针；对非 `#[final] class` 通过 `data_ptr->vptr` 虚分派至最派生类覆写）。
  - **运行期类型检查与向下 / 跨接口转型**：由于每个具体类型实现的接口集合在其主定义处完全封闭，AOT 与 InkVM 之间无需全局动态一致性注册表即可确定性执行：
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
- **实现方签名兑现与可见性契约**：
  - **封闭于主定义**：实现 `interface`（含传递继承的全部父接口方法）必须在 `struct` / `class` / `enum` / `union` 主定义体内完成（`class` 派生类可沿用或 `#[override]` 基类已实现的接口方法）；
  - **强制 `public` 可见性**：实现类型中兑现 `interface` 方法的声明**必须显式标注 `public`**（确保 `class` 兑现的接口方法一律进入类虚表并可由派生类 `#[override]`，消除 `private` 默认可见性与静态派发冲突）；
  - **签名逐项严格一致**：接收者修饰符（`&self` vs `&const self`）、非 `self` 形参的**个数、静态类型（含按值 `T` / `&T` / `&const T` 区分）与命名参数标签**以及**返回类型**（接口方法不做协变返回，避免单槽 `*Concrete` 与双槽胖指针 `*Interface` 的 ABI 不匹配）均须与接口声明**逐项严格一致**；
  - **实现侧默认实参与接口视角隔离**：实现类型在自身具体方法上声明的形参默认值不影响接口协议匹配；通过存在类型（`&Interface` / `&const Interface` / `*Interface` / `*const Interface`）调用时始终按接口声明签名检查实参（无默认值），通过具体类型（及其派生 `class`）调用时按该具体类型声明及其继承规则（[`class-inherit-vdispatch`](#class-inherit-vdispatch)）补全默认值；
  - **接收者可变性统一遵守**：调用 `&self` 接口方法要求接收者为 `MutablePlace`（`*const Interface` / `&const Interface` 不可调用 `&self` 方法）；调用 `&const self` 接口方法接受 `MutablePlace`、`ConstPlace` 或 `Rvalue`。
- **接口默认方法的检查时机与 `class` 虚表规则**：
  - **按接口契约单次检查**：带函数体的 `interface` 默认方法在**接口定义点（泛型接口在接口实例化点）按接口自身契约单次执行类型检查**（不是按每个实现类型重做鸭子类型实例化）；默认方法体内的 `self` 仅具备本接口及其父接口声明的方法视图，**禁止**对 `self` 整体赋值（`self = ...`）、`move(self)`、使用 `super` 或查询具体实现类型字段；
  - **自动进入 `class` 虚表**：当 `class` 实现含默认方法的 `interface` 且未在类体内显式重声明该方法时，该接口默认方法自动作为 `public` 虚方法进入该 `class` 的虚表；其派生类可直接继承，或使用 `#[override]` 显式覆写该默认方法。

### iface-disambig

**多接口继承与实现的同名方法合并、菱形默认冲突与不兼容签名诊断** `[DONE]`

当一个子接口继承多个父接口（`interface C : A, B`）或一个复合类型主定义实现多个接口（`struct/class/enum/union S : A, B`）时，按以下规则合并方法集合：

1. **完全同签名合并**：若多个接口声明了名称、接收者修饰符（`&self` vs `&const self`）、所有非 `self` 形参类型与命名参数标签以及返回类型均完全一致的方法，则它们合并为**同一逻辑签名**——实现类型 `S` 只需提供一份 `public` 实现即可同时满足全部相关接口；
2. **合法重载共存**：若多个接口的同名方法在形参个数、形参静态类型、命名参数标签或接收者可变性（`&self` vs `&const self`）上满足 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 可区分条件，则在子接口与实现类型中作为合法重载共存，在存在类型虚表中各自拥有独立槽位；
3. **菱形默认方法冲突显式消歧**：若同一合并签名在两条以上不同的父接口路径上提供了**互异的默认方法体**（同一公共祖先接口经多路径菱形继承而来的同一份默认方法不构成冲突），则在子接口定义处须显式提供新的默认实现或重新声明为抽象方法 `;`，在具体实现类型处须显式提供 `public` 实现（可在实现体内通过 [`Type.method(self, ...)`](#class-super-dispatch) 如 `ILogger.tag(self)` 显式委派至特定父接口默认实现），否则报菱形默认方法冲突错误；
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

`extend` 专用于为已有类型（含内置类型与泛型类型）补充导入级辅助方法、`using` 类型别名与 `static comptime const` 常量，**不声明 `: BaseClause`，不实现 `interface`，不改变类型布局或 `class` 虚表，亦不需要包级孤儿规则或一致性求解**。

### extend-template-params

**`extend` 模板参数的唯一推导与默认值限制** `[DONE]`

与泛型函数 / 方法不同，`extend` 声明不存在调用点显式传入 `[...]` 模板实参的语法（调用 `x.helper(...)` 时只能从接收者静态类型 `S` 推导 `extend` 自身的模板参数）。因此，所有带 `TemplateHeader` 的 `extend TargetType { ... }` 均须在**模板定义点 / 模块登记阶段**满足以下约束（违者立即报编译错误，不推迟至调用点）：

- **禁止默认模板参数**：`extend` 的 `TemplateHeader` **禁止**为任何模板参数声明默认值（如 `template[T: type = i32] extend ...`）；默认值无法在使用点显式覆写，亦不得用于绕过受约束检查。
- **目标类型规范化与结构化唯一反推**：执行判定前，对 `TargetType` 执行规范化——完全展开透明 `using` 类型别名（[`type-alias-using`](02-types-and-conversions.md#type-alias-using)）、补齐目标类型自身声明的默认模板实参，并将不依赖当前声明模板参数的地面编译期类型 / 值常量表达式折叠为具体类型或具体常量值：
  - **禁止顶层引用目标**：禁止直接将 `&U` / `&const U` 用作 `extend` 的顶层目标类型（引用透明代理底层类型 `U` 的方法，允许 `&U` / `&const U` 出现在 `tuple` / `func` 等复合目标内部）；
  - **纯刚性目标结构**：规范化后的 `TargetType` 仅允许由具体刚性类型/常量值、裸模板参数 `T` / `N`、单射结构化类型构造器（名义复合类型及其嵌套类型、`array` / `slice` / `mut_slice` / `tuple` / `Code`、`*U` / `*const U`、`?U`、`func(...) -> R`、内部 `&U` / `&const U`）以及每个平铺实参/形参列表至多 1 个单参数包展开项 `Pattern...` 递归构成；**禁止**在 `TargetType` 中写入依赖当前声明模板参数的计算表达式（如 `array[i32, N + 1]`、`T.Item`、`Ts...[0]`）或同列表多包展开（算术或成员等式条件应引入独立裸参数并写入 `where (...)`，如 `template[N: usize, M: usize] where (M == N + 1) extend DimPair[N, M] { ... }`）；
  - **全部模板参数受约束出现**：`extend` 声明的每一个模板参数都必须能从规范化后的 `TargetType` **结构化唯一反推**（至少出现一次于非包展开的刚性位置，或参数包自身按包展开模式出现）；仅出现在 `where (...)`、方法体或被透明 `using` 丢弃位置的参数，以及仅出现在参数包展开内部的非包参数（如 `template[T: type, Us: type...] extend tuple[Pair[T, Us]...]`），均不计作受约束，定义点立即报错；仅服务于单个方法的额外泛型参数须声明在该方法自身的 `TemplateHeader` 上。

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

- `extend TargetType { ... }` 允许任意包 / 模块为已有类型补充辅助方法（含静态方法与实例方法，以及结构化协议方法如 `toString`、`__iter__`、`__add__`、`__call__` 等）、`using` 类型别名与 `static comptime const` 常量（禁止新增实例字段、运行期 `static var/const`、嵌套类型、`__init__`、`__deinit__` 与 `__copy__`，见 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context)）。
- **导入级作用域可见性**：`extend TargetType { ... }` 仅在**显式导入了声明该 `extend` 的模块**的作用域（或随隐式 Prelude 自动导入的 `std.core` 核心扩展，例如内置整型的 `toString()` 与 `array` / `slice` / `mut_slice` 的 `__iter__` / `__iter_ref__` / `__iter_mut__`，见 [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin)）内可见，不跨未导入模块产生全局副作用。
- **严格静态派发**：通过 `extend` 为 `class` 追加的方法一律按 [`class-dispatch-static`](#class-dispatch-static) 执行静态派发，不进入 `class` 虚表，不影响 `T is Iface` 结果。
- **歧义诊断**：同一作用域内若多个可见 `extend`（或类型主定义与可见 `extend`）为同一类型定义了同名且按 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 与 [`call-overload-ranking`](04-calls-and-lifecycle.md#call-overload-ranking)–[`call-overload-tiebreak`](04-calls-and-lifecycle.md#call-overload-tiebreak) 无法消歧的方法，调用处直接报歧义错误。
