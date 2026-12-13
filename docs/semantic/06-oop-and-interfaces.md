# 06. 面向对象、值类型接口、`interface` 与 `extend` `[DONE]`

本册定义 `class` 单继承与虚分派机制、值类型（`struct` / `enum` / `union`）的无继承约定与接口实现、`interface` 的运行期存在类型与对象安全条件，以及 `extend` 的包级孤儿规则、可见性与冲突处理。

- **前置参考**：[02-types-and-conversions.md](02-types-and-conversions.md)（多态隐式转换）、[03-memory-and-ownership.md](03-memory-and-ownership.md)（值/引用内存模型）、[07-generics.md](07-generics.md)（两阶段模板检查与 `where` 约束偏序消歧）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`TopLevelTypeDecl`、`StructDeclCore`、`ClassDeclCore`、`EnumDeclCore`、`UnionDeclCore`、`InterfaceDeclCore`、`ExtendDecl`、`BaseClause`、`GenericArg`）

---

## 1. `class` 继承与虚分派

### class-inherit-vdispatch

**单基类继承、默认虚分派与 `#[override]` / `#[final]`** `[DONE]`

- `class` 支持**单基类继承 + 多接口实现**；基类必须为非 `#[final]` 的其他 `class`（禁止继承 `struct` / `enum` / `union`）。
- `class` 主定义内声明的 `public`、非 `static`、非 `comptime` 的非泛型普通实例方法**默认采用虚分派（动态绑定）**；编译器不设 `#[virtual]` 属性。
  - **显式可见性提示**：由于省略可见性默认为 `private`（[`basic-vis-default`](01-basic-concepts.md#basic-vis-default)）且 `private` 方法强制静态派发（[`class-dispatch-static`](#class-dispatch-static)），所有希望被派生类覆写的虚方法均须显式标注 `public`（同模块继承亦同）。
- **覆写与配套内置属性**（见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)）：
  - **`#[override]`（覆写强制显式标注）**：派生类覆写基类虚方法**必须显式标注 `#[override]`**（漏标直接报编译错误，防止意外同名冲突或静默覆写）；未命中基类虚方法或签名不兼容同样报编译错误：
    - **签名逐项严格一致**：除可见性须保持 `public`、返回类型严格一致（不做协变返回）外，接收者 `self` 修饰符（`self` / `const ref self`）以及所有非 `self` 形参的**个数、传递方式（按值 / `ref` / `const ref`，见 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)）、静态类型与命名参数标签**均须与基类虚方法逐项严格一致；因命名参数标签参与 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 重载区分，派生类未标 `#[override]` 且仅命名参数标签不同者视作新增重载，与继承的基类方法共存；若派生类未标 `#[override]` 且形参个数、静态类型与命名参数标签均相同但仅传递方式不同，按 [`basic-overload-excluded`](01-basic-concepts.md#basic-overload-excluded) 直接报编译错误；
    - **默认实参禁写与基类继承**：标注 `#[override]` 的派生类方法**禁止**为任何形参声明默认值 `= Expr`（无论基类对应形参原本有无默认值）；无论通过基类还是派生类静态类型调用该虚方法，省略实参时均统一继承并采用**首次引入该虚方法的基类声明**上的默认实参（在该基类定义作用域中解析，并于每次调用点按需重新求值，见 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable)）；
  - **`#[final]`**：标注在虚方法上时禁止派生类继续覆写该方法；标注在 `class` 声明上时禁止该类被任何其他 `class` 继承；禁止标注在 `struct` / `enum` / `union` / `interface` 或静态派发方法上。

```ink
class Base {
    public func f(self, x: i32 = 10) -> void {}
    public func inc(self, ref v: i32) -> void { v += 1; }
}

class Derived : Base {
    #[override]
    public func f(self, x: i32) -> void {}            // OK: 签名逐项一致，调用 d.f() / b.f() 均沿用 Base.f 的默认实参 10
    // #[override] public func f(self, x: i32 = 20) -> void {}   // Error: #[override] 禁止声明默认值
    // #[override] public func f(self, ref x: i32) -> void {}    // Error: 传参方式按值 vs ref 不一致
    // #[override] public func f(self, y: i32) -> void {}        // Error: 命名参数标签 x vs y 不一致，未命中基类虚方法
    public func f(self, y: i32) -> void {}            // OK: 未标 #[override] 且标签不同，作为新重载与 Base.f(x:) 共存
    // public func inc(self, v: i32) -> void {}       // Error: 禁止仅靠传参修饰符与继承方法重载

    #[override]
    public func inc(self, ref v: i32) -> void { v += 2; } // OK: ref 传参方式、类型与标签逐项一致
}
```

### class-dispatch-static

**静态派发边界** `[DONE]`

- `private` 方法、`static` 方法、`__init__` 构造器、**`template[...]` 泛型实例方法**、**`comptime` 实例方法**，以及通过 `extend` 为 `class` 追加的方法一律采用**静态派发**（按接收者静态类型直接静态派发或单态化），不进入定长虚表（vtable）且不改变原有 `class` 的 vtable 布局，禁止标注 `#[override]` 或 `#[final]`。
- 通过 `super.f(...)` 发起的基类方法调用同样绕过虚分派，按 [`class-super-dispatch`](#class-super-dispatch) 执行非虚静态直接分派。

### class-super-dispatch

**`super` 成员访问与非虚静态分派** `[DONE]`

对应 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf) `SuperExpr ::= 'super' ( '.' DeclName | '(' ArgumentList? ')' )`（其中 `__init__` 体首的基类构造调用 `super(...)` 见 [`init-definite`](04-calls-and-lifecycle.md#init-definite)），`super.DeclName`（含动态成员 `super.$(Expr)`）遵循以下确定性语义：

- **禁止孤立作值**：`super` 仅限用于 `super.DeclName`（含 `super.$(Expr)`）与 `__init__` 体首 `super(...)`，**不得**单独作为值表达式、赋值目标、函数实参、`&super` 取址目标、`is` / `!is` 类型测试或显式转换原语操作数。
- **允许上下文边界**：
  - 仅允许出现在**声明了直接基类的 `class` 主定义**内部的非 `static` 实例方法（含 `__init__`、普通实例方法、`template[...]` 泛型实例方法与 `comptime` 实例方法）以及这些方法体内的 `defer` 语句中；
  - 在实例方法内部的 `lambda` 闭包中，遵循显式捕获原则（[`closure-type-anon`](04-calls-and-lifecycle.md#closure-type-anon)）：仅当该闭包显式捕获了 `self`（`[self]` 或 `[const ref self]`）时允许使用 `super.member`（静态查找起点仍为最内层封闭 `class` 的直接基类，接收者即被捕获的 `self`）；未显式捕获 `self` 时禁止使用 `super`；
  - 在无直接基类的 `class`、`static` 方法、局部函数 `LocalFuncDecl`（按 [`drop-defer-control`](04-calls-and-lifecycle.md#drop-defer-control) 禁止捕获外层 `self`）、嵌套类型定义内部方法、`extend` 块（含 `extend Derived` 与 `extend Derived : Iface`）、`struct` / `enum` / `union`、`interface` 默认实现（见 [`iface-class-ref-self`](#iface-class-ref-self)）以及顶层函数中，一律禁止使用 `super`。
- **绕过虚分派（非虚静态直接分派）**：
  - `super.f(...)` **绕过运行期虚表（vtable）动态分派，采用非虚静态直接分派**：编译期以**当前 `class` 的直接基类**作为查找起点，沿 `class` 基类继承链向上收集可见的同名实例方法候选（涵盖直接基类及其祖先 `class` 的虚方法、非虚实例方法、泛型实例方法、`comptime` 实例方法、基类继承的接口默认实现，以及当前作用域可见的针对直接基类或其祖先类的 `extend` 方法；不包含当前类及其更深派生类的 `#[override]`、新增重载或 `extend` 方法），经 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable)–[`call-overload-tiebreak`](04-calls-and-lifecycle.md#call-overload-tiebreak) 选定唯一候选后，**静态锁定至直接基类视图下的具体实现并直接调用**（若直接基类未覆写该虚方法，则静态锁定至沿继承链向上最近定义或覆写该方法的祖先实现或接口默认实现，绝不按 `self` 的运行期动态类型重新向下分派至派生类覆写）；
  - **被调基类方法内部仍维持正常多态**：`super.f(...)` 仅对该次调用本身绕过虚分派；进入目标基类方法体后，其内部通过 `self.g(...)` 发起的虚方法调用仍按 `self` 的实际运行期动态类型正常执行虚分派（构造期则遵循 [`init-definite`](04-calls-and-lifecycle.md#init-definite) 指向当前正在构造的类级别虚表）。
- **默认实参、实例成员访问与禁止项**：
  - **默认实参**：`super.f(...)` 省略带默认值的实参时，对虚方法沿用 [`class-inherit-vdispatch`](#class-inherit-vdispatch) 与 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable) 统一规则，取**首次引入该虚方法的基类声明**上的默认实参（在该基类定义作用域解析并于调用点按需重新求值）；对非虚方法取被选定重载声明上的默认实参；
  - **实例字段与动态成员**：`super.field` 与 `super.$(Expr)`（见 [`meta-quote-hygiene`](08-comptime-and-metaprog.md#meta-quote-hygiene)）从直接基类起沿基类继承链查找可见的实例字段或实例方法，遵守 [`basic-vis-default`](01-basic-concepts.md#basic-vis-default) 模块级 `private` 访问控制；基类 `var` 实例字段归属 `MutablePlace`，`const` 实例字段归属 `ConstPlace`（遵循 `class` 浅绑定规则，见 [`place-const-ref-view`](03-memory-and-ownership.md#place-const-ref-view)）；
  - **禁止 `static` 成员与显式 `__init__`**：`super` 仅访问实例成员，禁止经 `super.staticMember` 访问基类 `static` 字段或 `static` 方法（应以基类名限定写作 `Base.staticMember`），亦禁止经 `super.__init__(...)` 或 `super.$("__init__")(...)` 直接调用构造器（见 [`init-syntax-scope`](04-calls-and-lifecycle.md#init-syntax-scope)）；
  - **构造期未就绪边界**：在派生类 `__init__` 中，遵循 [`init-definite`](04-calls-and-lifecycle.md#init-definite)：`super(...)` 实参求值期间禁止访问 `super`；在基类与本级所有必需实例字段完成确定性初始化之前，禁止调用 `super.method(...)`（防止目标基类方法内部经 `self` 虚分派回调至尚未完成初始化的派生类覆写方法）。

```ink
class GrandBase {
    public func tag(self) -> string { return "GrandBase"; }
    public func describe(self) -> string { return self.tag(); }
    public static func kind() -> string { return "G"; }
}

class Base : GrandBase {
    #[override]
    public func tag(self) -> string { return "Base"; }

    public func callGrand(self) -> string {
        return super.tag();      // 静态直调 GrandBase.tag（即使运行时 self 为 Derived，也不回落至 Derived.tag）
    }
}

class Derived : Base {
    #[override]
    public func tag(self) -> string {
        return super.tag() + "->Derived";     // OK: 绕过虚分派直调 Base.tag，不引发无限递归
    }

    public func demo(self) -> void {
        _ = super.describe();                 // OK: 非虚进入 GrandBase.describe，但其内部 self.tag() 仍虚分派至 Derived.tag
        const f = lambda[self]() => super.tag(); // OK: 显式捕获 self 后允许使用 super
        // const bad1 = lambda() => super.tag(); // Error: 未显式捕获 self 禁止使用 super
        // _ = super.kind();                     // Error: super 禁止访问 static 成员（应写作 Base.kind()）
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
  1. 开放式继承树与运行期虚分派：使用 `class`（[`class-inherit-vdispatch`](#class-inherit-vdispatch)）；
  2. 封闭集合的高性能零堆分配动态派发：使用带载荷 `enum` + 穷尽 `match`（[`match-exhaustiveness`](05-expressions-and-flow.md#match-exhaustiveness)）；
  3. 开放式跨类型静态派发：使用 `struct` 实现 `interface` 并配合泛型 `where (T is Iface)` 走零开销静态单态化（`struct` 绝不隐式装箱为运行期存在类型；若需进入运行期异构容器 `List[Iface]`，显式使用 `class` 承载或封装，见 [`iface-polymorphism`](#iface-polymorphism)）；
  4. 零 GC 底层自定义动态派发（如自定义 `Allocator`）：使用 `ptr` + 静态 VTable 结构体组合（可由 `comptime` 反射自动生成）；字段复用通过首字段组合、方法复用通过 `interface` 默认方法或 `@decorator` 委托完成。

---

## 3. `interface` 运行期存在类型与对象安全

### iface-polymorphism

**静态约束单态化与运行期存在类型** `[DONE]`

`interface` **同时支持静态泛型约束与运行期动态类型（存在类型）**，且严格分离值类型静态派发与 `class` 运行期多态：

- **静态泛型约束（所有实现类型通用）**：`class`、`struct`、`enum`、`union` 及经 `extend` 扩展的内置类型均可实现 `interface`，用于 `where (T is Drawable)` 泛型约束、`for-in` 等编译期协议与条件 `extend` 时走零开销单态化静态派发。
- **运行期存在类型（仅限 `class`，零隐式装箱）**：满足对象安全条件（[`iface-object-safety`](#iface-object-safety)）的 `interface` 直接用作变量、形参、返回类型、字段或容器元素类型（如 `var s: Drawable = Sprite();`、`array[Drawable, 4]`）时，运行期表示为双槽胖指针 `{data_ptr, vtable_ptr}`（槽位宽度、对齐与 GC 追踪契约见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)：仅 `data_ptr` 由 GC 追踪，`vtable_ptr` 指向 `.rodata` 静态虚表；转换入口见 [`conv-implicit-polymorphic`](02-types-and-conversions.md#conv-implicit-polymorphic)）：
  - **仅接受实现了该接口的 `class` 实例及子接口存在类型**：直接取其 GC 对象指针构造 `{data_ptr, vtable_ptr}`，零额外堆装箱分配，`data_ptr` 恒为有效 GC 托管 `class` 引用；
  - **禁止值类型隐式转换或装箱至运行期存在类型**：`struct`、`enum`、`union` 与内置值类型**不得**隐式或显式转换至按值 `Interface` 或 `const ref Interface`（杜绝隐藏 GC 堆分配、装箱后语义滑变为共享引用以及栈借用逃逸）；需要运行期异构多态时显式使用 `class` 承载或封装，需要零开销抽象时使用泛型 `where (T is Interface)`；
  - **按值复制与返回安全**：由于存在类型底层 `data_ptr` 恒为 GC 托管 `class` 引用，`func keep(const ref x: I) -> I { return x; }`、赋值给字段 / 容器或按值捕获进逃逸闭包均为安全的双槽胖指针浅拷贝，无需重新装箱，无栈悬垂风险。
- **运行期类型检查与向下转型**：运行期存在类型支持通过 `is` / `!is` 及 `match` 类型模式对 `class` 实现类型或父 / 子接口执行动态类型检查与向下转型（零拆箱拷贝；对不可能存入存在类型的值类型做运行期 `is` 判定直接按静态不可达 / 类型错误诊断）。

### iface-object-safety

**对象安全规则（Object Safety）** `[DONE]`

仅满足以下**全部三条条件**（覆盖本接口及其全部父接口）的 `interface` 才允许直接作为运行期存在类型使用，否则仅允许用作静态泛型 `where` 约束：

1. **无未绑定关联类型且无 GAT**：不包含未绑定的关联类型 `assoc`，且不包含泛型关联类型（GAT，如 `template[T: type] assoc Rebind;`——GAT 无法在类型实参中绑定为单一具体类型）；若所有普通关联类型均已在类型实参中通过命名泛型实参绑定（如 `Iterator[Item = i32]`、`Converter[i32, Out = string]`），或接口本身无关联类型，则满足条件（注：普通下标访问处禁止使用命名 `GenericArg`）；
2. **无泛型实例方法**：不包含带 `template[...]` 的非 `comptime` 实例方法（单态化模型下无法为开放泛型实例方法生成定长 vtable 槽位）；
3. **归一化后的非接收者签名不出现 `Self`**：在完成条件 1 的普通关联类型绑定，并对方法签名中所有已绑定的关联类型投影（如 `Self.Item`、`implOf[Self, SuperIface].Item` 及其所在的复合类型如 `?Self.Item`）执行归一化替换后，非 `comptime` 实例方法除首参接收者 `self` 外，其余形参类型与返回类型（包括 `Self`、`const ref Self`、`?Self` 或复合类型中的 `Self`）**均不得残留依赖具体实现类型的 `Self`**（防止存在类型调用端传入不同具体实现类型或返回未知具体类型破坏类型安全）。

- **对象安全检查顺序与关联类型投影归一化**：判定存在类型（如 `Iterator[Item = i32]`）是否满足条件 3 时，语义分析按以下顺序执行：
  1. 完成接口（含父接口）所有普通关联类型的显式绑定（如 `Item = i32`）；
  2. 将各非 `comptime` 实例方法签名中所有已绑定的关联类型投影归一化为绑定后的具体类型（含复合类型内部及可继续归一化的链式投影）；
  3. 检查归一化后的非接收者形参类型与返回类型中是否仍存在 `Self`。例如在 `Iterator[Item = i32]` 中，`-> Self.Item` 归一化为 `-> i32`、`-> ?Self.Item` 归一化为 `-> ?i32` 均满足对象安全；而 `-> Self`、`-> ?Self` 与 `const ref Self` 归一化后仍依赖具体实现类型 `Self`，一律禁止。
- **`static` 与 `comptime` 方法屏蔽规则**：接口中的 `static` 方法与 `comptime` 方法（含 `comptime` 实例方法，无论是否带 `template[...]` 或引用 `Self`）均**不破坏对象安全、不纳入存在类型 vtable**；在运行期存在类型视角下自动屏蔽所有 `static` 与 `comptime` 方法（仅暴露运行期实例方法），接口的 `static` 与 `comptime` 方法仅允许通过具体实现类型或静态泛型约束 `where (T is Iface)` 静态 / 编译期调用。

### iface-class-ref-self

**`interface` 方法签名兑现、可变接收者（`ref self`）与默认实参边界** `[DONE]`

实现类型（`struct` / `class` / `enum` / `union` 主定义或 `extend T : Iface`）兑现 `interface` 方法时，对接收者 `self`、非 `self` 形参、返回类型与默认实参遵守以下统一契约：

- **接收者 `self` 兑现规则**（`interface` 中的 `ref self` 表示“允许原地修改接收者状态”）：
  - **值类型实现（`struct` / `enum` / `union` 及内置值类型 `extend`）**：接收者修饰符须与接口声明**严格一致**——`ref self` 须以 `ref self` 实现（原地借用调用方存储槽修改状态），`const ref self` 须以 `const ref self` 实现（强制深只读约束），按值 `self` 须以 `self` 实现；
  - **引用类型实现（`class`）**：遵循 [`call-param-class-self`](04-calls-and-lifecycle.md#call-param-class-self) 禁止 `ref self` 的约束，接口的 `ref self` 直接以 `self` 签名兑现（底层 `self` 与值类型 `ref self` 同样传递目标数据指针宽度的对象地址 `data_ptr`，见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)，可直接修改对象 `var` 字段且不破坏继承类型安全）；接口的 `const ref self` 允许写作 `const ref self` 或 `self`（按 [`place-const-ref-view`](03-memory-and-ownership.md#place-const-ref-view) 均为浅绑定不可重赋值语义）；接口的按值 `self` 须以 `self` 兑现。
- **非 `self` 形参、返回类型与命名参数标签逐项严格一致**：
  - 无论实例方法还是 `static` 方法，实现声明中所有非 `self` 形参的**个数、传递方式（按值 / `ref` / `const ref`，见 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)）、静态类型（经 `Self` 与关联类型投影归一化后）、形参包形态（`...`）与命名参数标签**以及**返回类型**（不做协变返回）均须与接口声明**逐项严格一致**；
  - 方法的 `static` / `comptime` 属性以及泛型模板头（类型/值参数种类与约束）同样须与接口声明匹配。
- **`interface` 方法默认实参边界**：
  - **`interface` 声明禁止形参默认值**：`interface` 体内声明的方法（含抽象方法与带函数体的默认方法）**禁止**为任何形参书写默认值 `= Expr`（避免多接口共用实现时出现默认值菱形冲突及接口/实现视角语义分裂；接口协议如需提供缺省实参快捷入口，在接口内声明转发至全参方法的默认方法重载即可）；
  - **实现侧默认值与接口视角隔离**：实现类型在自身具体方法上声明的形参默认值不影响接口协议匹配；通过接口视角（存在类型、`where (T is Iface)` 泛型约束、`Iface.method(...)` 或 `implOf[T, Iface].method(...)`）调用时始终按接口声明签名检查实参（无默认值），通过具体类型（及其派生 `class`）视角调用时按该具体类型声明及其继承规则（[`class-inherit-vdispatch`](#class-inherit-vdispatch)）补全默认值。
- **泛型与存在类型调用边界**：
  - 在泛型约束（如 `where (T is Iterator)`）或存在类型变量上通过接口视角调用 `ref self` 方法时，统一要求接收者为 `MutablePlace`（例如 `const it: Iterator[Item = i32]` 不可调用 `it.__next__()`）；泛型单态化到具体 `class` 时，编译器自动从 `ref T` 加载对象引用并转调 `class` 的 `self` 方法；
  - 直接持有具体 `class` 实例（含 `const c: MyIter`）调用该方法时，按该 `class` 自身的 `self` 签名与浅绑定规则（[`place-const-ref-view`](03-memory-and-ownership.md#place-const-ref-view)）判定。
- **接口默认实现与可见性**：
  - 带函数体的 `interface` 默认实现中，即使方法签名为 `ref self`，亦禁止对 `self` 变量本身执行整体重新赋值（`self = ...`），且禁止使用 `super`（`super` 仅用于带直接基类的 `class` 主定义实例方法，见 [`class-super-dispatch`](#class-super-dispatch)）；默认实现可自由调用本接口及父接口声明的其他方法与关联类型；
  - 通过接口视角（存在类型、静态泛型 `where (T is Iface)` 或 [`iface-disambig`](#iface-disambig) 限定调用）访问接口方法时遵循所属接口的可见性。

### iface-disambig

**多接口同名方法与关联类型冲突消歧** `[DONE]`

为避免不同第三方包接口因方法名或关联类型名碰撞而导致类型无法同时实现两套协议，同时坚持值类型零装箱原则（[`iface-polymorphism`](#iface-polymorphism)），Ink 采用独立 `extend` 隔离实现 + 接口限定消歧规则：

- **定义侧**：
  - 允许同一类型通过独立的 `extend S : I1 { ... }` 与 `extend S : I2 { ... }` 同时实现包含同名方法或同名 `assoc` 的两个接口；
  - 若在类型主定义 `struct/class S : I1, I2 { ... }` 中同时实现两接口：按 [`iface-class-ref-self`](#iface-class-ref-self) 签名完全一致的同名方法可共用同一份实现；若存在传参方式或返回类型冲突、不同父接口同名默认方法菱形冲突或同名 `assoc` 冲突，必须显式覆写（仅不同父接口同名默认方法冲突时适用）或拆至独立的 `extend S : I1` / `extend S : I2` 块中分别兑现（否则报编译错误）。
- **调用与引用侧消歧（对 `class` 与值类型 `struct` 统一零装箱生效）**：
  - **方法消歧**：当 `s.method(...)` 在多个已实现接口间存在同签名歧义时直接报错；使用接口限定调用 **`I1.method(s, ...)`**（将接收者 `s` 作为首实参传递，复用现有 `PostfixExpr` 文法）显式指定目标接口实现；
  - **关联类型消歧**：当 `S.Assoc` 在多个已实现接口间存在同名歧义时直接报错；在类型位与编译期 `type` 表达式位统一使用 **`implOf[S, I1].Assoc`**（对应 BNF `NamedType` 与 `PostfixExpr`，无需外层括号；编译期接口限定语义见 [`conv-explicit-cast`](02-types-and-conversions.md#conv-explicit-cast)）唯一投影至 `S` 实现 `I1` 时的关联类型（含 GAT `implOf[S, I1].Rebind[Args]`、动态成员名 `implOf[S, I1].$(name)`、链式投影 `implOf[S, I1].Iter.Item` 与嵌套 `implOf[implOf[S, I1].Iter, I2].Item`；在表达式 / 静态方法位亦允许 `implOf[S, I1].method(s, ...)` 统一消歧；`implOf[S, I1]` 为编译期接口限定视图，禁止不接成员投影独立用作类型或一等 `type` 值）。

```ink
interface JsonCodec { assoc Output; func encode(const ref self) -> Self.Output; }
interface XmlCodec  { assoc Output; func encode(const ref self) -> Self.Output; }

struct User { public var name: string; }
extend User : JsonCodec { assoc Output = string; public func encode(const ref self) -> string { return "{}"; } }
extend User : XmlCodec  { assoc Output = array[u8, 4]; public func encode(const ref self) -> array[u8, 4] { return [0; 4]; } }

func demo(u: User) -> void {
    // const bad1: User.Output = u.encode();                        // Error: 多接口同名 assoc 与方法歧义
    const j: implOf[User, JsonCodec].Output = JsonCodec.encode(u);  // OK: 零装箱显式消歧
    const x: implOf[User, XmlCodec].Output = implOf[User, XmlCodec].encode(u); // OK: 静态/实例方法统一消歧
    _ = (j, x);
}
```

---

## 4. `extend` 孤儿规则、可见性与严格偏序特化

### extend-orphan

**包级接口扩展孤儿规则（Orphan Rule）、全范围查重时机与全局可见性** `[DONE]`

- **包级孤儿规则**：声明实现接口的扩展块 `extend T : Iface`（含带 `where` 的条件 `extend`）要求目标类型 `T`（其最外层类型构造器）或接口 `Iface` **至少有一个定义在当前包（Package）**，与 [`basic-module-cycle`](01-basic-concepts.md#basic-module-cycle) 的包级独立编译边界一致。
  - 若目标类型 `T` 为裸模板类型参数（全覆盖 blanket 实现，如 `template[T: type] extend T : Iface`），仅允许定义 `Iface` 的包编写；
  - 该规则防止互不相关的外部包对同一 `(T, Iface)` 对提供冲突的接口实现；
  - 允许同一包内跨模块组织类型、接口及其 `extend` 实现（例如零依赖核心包 `std.core` 在包内子模块中为 `std.builtin` 的 `array[T, N]`、`slice[T]`、`mut_slice[T]` 实现定义在 `std.core` 内的 `Iterable`，天然满足孤儿规则，无需任何特例）。
- **全范围一致性查重与早报时机**：
  - 查重覆盖**全部实现来源**：同一模块内的多个 `extend`、复合类型主定义 `struct/class/enum/union S : Iface` 与 `extend S : Iface` 之间、同包不同模块之间，以及当前包实现与已加载依赖包导入的上游 blanket 实现之间；
  - **模块级早报**：同一模块内的重复或不可消歧重叠实现（包括同模块为 `S : I` 写两个 `extend`，或主定义与同模块 `extend` 重复实现同一接口），在**模块接口实现登记阶段**立即报编译错误，绝不推迟至方法调用或 `S.A` 解析点；
  - **包编译边界早报**：同包跨模块重叠以及下游包相对上游依赖包导入实现的重叠冲突，在**包编译边界汇总接口实现表阶段**立即报编译错误（无论源码是否实际引用该实现，内部索引见 [`arch-sema-session`](architecture.md#arch-sema-session)）；
  - 允许重叠的严格偏序特化边界与关联类型解析规则见 [`extend-specialization`](#extend-specialization)。
- **全局可见性**：由于包级孤儿规则与上述一致性查重保证任意具体 `(T, Iface)` 对至多存在唯一最特化实现，`extend T : Iface` 随定义它的包被加载 / 链接即**全局一致生效**（由包级元数据汇总索引，见 [`arch-sema-session`](architecture.md#arch-sema-session)），**不要求调用点显式 `import` 定义该 `extend` 块的具体子模块**。

### extend-specialization

**接口实现重叠边界、严格偏序特化与关联类型 `assoc` 唯一解析** `[DONE]`

类型主定义上的接口实现（`struct/class/enum/union S : Iface`）在一致性与特化判定中等价于一条无条件 `extend S : Iface`。两个实现 `Impl1` 与 `Impl2` 的共存、选择与关联类型解析遵守以下确定性规则：

- **允许重叠的充要条件（重叠域严格偏序封闭）**：
  - 若 `Impl1` 与 `Impl2` 的 `(TargetType, IfaceArgs)` 头部不存在公共具体实例（永不相交，如 `extend Box[i32] : I` 与 `extend Box[string] : I`），互不冲突、自由共存；
  - 若两者存在公共具体实例（即头部可合一，设最一般合一为 `θ`），仅当在重叠域内存在**唯一严格更特化的实现**时允许共存，否则按 [`extend-orphan`](#extend-orphan) 在登记 / 包汇总阶段直接报重叠冲突错误：
    1. 两者本身满足严格偏序（`Impl2 < Impl1` 或 `Impl1 < Impl2`）；或
    2. 在当前已汇总的接口实现表中存在第三条实现 `Impl3`，在 `θ` 重叠域上同时严格特化于两者（`Impl3 < Impl1` 且 `Impl3 < Impl2`，例如同时提供 `extend Pair[i32, T] : I`、`extend Pair[T, i32] : I` 与交集特化 `extend Pair[i32, i32] : I`，或 `where (T is A)`、`where (T is B)` 与交集特化 `where (T is A, T is B)`）；
  - **典型非法反例（登记 / 包汇总期直接报错）**：
    - 同一模块或同包内为具体类型 `S : I` 写两条无条件 `extend S : I`（即使给出了不同的 `assoc A = i32` 与 `assoc A = bool`，两者头部与约束完全等价、不存在更特化候选，立即报重复实现错误）；
    - `template[T: type] where (T is A) extend Box[T] : I` 与 `template[T: type] where (T is B) extend Box[T] : I`（`A` 与 `B` 互不蕴含）在未提供交集特化 `where (T is A, T is B)` 时，立即报重叠冲突错误。
- **两层严格偏序定义（`Impl2 < Impl1`，表示 `Impl2` 严格更特化于 `Impl1`）**：
  1. **头部模式特化优先**：`Impl2` 的 `(TargetType, IfaceArgs)` 是 `Impl1` 的真替换实例（即存在替换 `θ` 使 `θ(Impl1.Head) == Impl2.Head` 且反向不成立，如 `Box[i32] < Box[T]`、`Box[Vec[T]] < Box[T]`），并且 `Impl2` 的 `where` 约束蕴含代入后的 `Impl1` 约束（`C2 => θ(C1)`，按 [`gen-where-subsumption`](07-generics.md#gen-where-subsumption) 判定）；
  2. **头部等价时的 `where` 约束严格蕴含**：`Impl2` 与 `Impl1` 的 `(TargetType, IfaceArgs)` 在 α-重命名下等价（如均为 `template[T: type] extend Box[T] : I`），并且 `Impl2` 的 `where` 约束严格蕴含 `Impl1` 的 `where` 约束（`C2 => C1` 且 `!(C1 => C2)`，按 [`gen-where-subsumption`](07-generics.md#gen-where-subsumption) 判定）。
- **整块独立实现与整块选用（不做跨块部分拼装）**：
  - 每条 `extend T : Iface` 必须独立满足 `Iface` 的全部必需方法与 `assoc` 绑定（允许沿用接口声明的默认方法与默认 `assoc`）；
  - 命中更特化实现时，**整体选用该最特化实现的全部方法、全部 `assoc` 绑定以及（对 `class`）对应的存在类型虚表（vtable）**，不在父/子特化 `extend` 之间拆分拼装成员或关联类型。
- **关联类型 `S.A` / `T.A` 的唯一解析边界**：
  - **具体类型 `S`**：上述一致性与偏序封闭规则保证 `(S, I)` 存在唯一最特化实现 `Impl*`，`S.A` 唯一解析为 `Impl*.A`；若 `S` 同时实现了两个**不同**接口 `I1` 与 `I2` 且两者各自声明了同名 `assoc A`，则裸写 `S.A` 报歧义错误，须按 [`iface-disambig`](#iface-disambig) 使用 `implOf[S, I1].A` 显式消歧；
  - **泛型模板内依赖类型 `T.A`**：遵循两阶段模板检查（[`gen-two-phase`](07-generics.md#gen-two-phase)），在模板**定义点**将 `T.A` 保留为抽象依赖关联类型，**绝不提前折叠为泛化 `extend` 的 `assoc` 绑定**；待**实例化点**代入具体类型 `S` 后，再唯一选定 `S` 的最特化实现并解析 `S.A`（避免特化覆盖 `assoc` 引发类型不健全）。

```ink
interface I { assoc A; }
template[T: type] struct Box {}

template[T: type]
extend Box[T] : I { assoc A = i32; }                // 泛化实现

template[T: type] where (T is Comparable)
extend Box[T] : I { assoc A = bool; }               // OK: 头部等价且 where 严格蕴含无约束，严格更特化

extend Box[i32] : I { assoc A = string; }           // OK: 头部模式真特化于 Box[T] 且 i32 满足约束链

// Error（模块登记期立即报错）: 对同一具体 (S, I) 存在两个无条件 extend
// struct S {}
// extend S : I { assoc A = i32; }
// extend S : I { assoc A = bool; }
```

### extend-methods

**纯方法扩展的可见域与歧义处理** `[DONE]`

- 不声明 `: Iface` 的纯辅助方法扩展 `extend T { ... }` 允许任意包 / 模块定义，且仅在显式导入了该模块的作用域（或随隐式 Prelude 自动导入的 `std.core` 核心扩展，见 [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin)）内可见。
- 纯方法扩展不影响 `T` 的接口实现集合，亦不参与 `where (T is Iface)` 约束判定。
- 同一作用域内若多个可见 `extend` 为同一类型定义了同名且按 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 无法消歧的方法，调用处直接报歧义错误。
