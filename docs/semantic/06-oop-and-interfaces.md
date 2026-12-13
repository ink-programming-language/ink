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
    - **签名逐项严格一致**：`class` 实例方法遵循 [`call-param-class-self`](04-calls-and-lifecycle.md#call-param-class-self) 接收者一律为 `self`；除可见性须保持 `public`、返回类型严格一致（不做协变返回）外，所有非 `self` 形参的**个数、传递方式（按值 / `ref` / `const ref`，见 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)）、静态类型与命名参数标签**均须与基类虚方法逐项严格一致；因命名参数标签参与 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 重载区分，派生类未标 `#[override]` 且仅命名参数标签不同者视作新增重载，与继承的基类方法共存；若派生类未标 `#[override]` 且形参个数、静态类型与命名参数标签均相同但仅传递方式不同，按 [`basic-overload-excluded`](01-basic-concepts.md#basic-overload-excluded) 直接报编译错误；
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

**`interface` 方法签名兑现、接收者（`ref self` / `const ref self`）与默认实参边界** `[DONE]`

实现类型（`struct` / `class` / `enum` / `union` 主定义或 `extend T : Iface`）兑现 `interface` 方法时，对接收者 `self`、非 `self` 形参、返回类型与默认实参遵守以下统一契约：

- **接收者 `self` 兑现规则**（`interface` 中的 `ref self` 表示“允许原地修改接收者状态”）：
  - **值类型实现（`struct` / `enum` / `union` 及内置值类型 `extend`）**：接收者修饰符须与接口声明**严格一致**——`ref self` 须以 `ref self` 实现（原地借用调用方存储槽修改状态），`const ref self` 须以 `const ref self` 实现（强制深只读约束），按值 `self` 须以 `self` 实现；
  - **引用类型实现（`class`）**：遵循 [`call-param-class-self`](04-calls-and-lifecycle.md#call-param-class-self) 禁止 `ref self` 与 `const ref self` 的约束，接口中的 `ref self`、`const ref self` 与按值 `self` **一律统一以 `self` 签名兑现**（底层 `self` 与值类型 `ref self` / `const ref self` 同样传递目标数据指针宽度的对象地址 `data_ptr`，见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)，为独立不可重绑定的浅绑定 `ConstPlace` 槽位，可直接修改对象 `var` 字段且绝不别名调用方变量槽，完全守住继承虚分派、存在类型分派与 [`flow-smart-cast`](05-expressions-and-flow.md#flow-smart-cast) 的类型安全）。
- **非 `self` 形参、返回类型与命名参数标签逐项严格一致**：
  - 无论实例方法还是 `static` 方法，实现声明中所有非 `self` 形参的**个数、传递方式（按值 / `ref` / `const ref`，见 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)）、静态类型（经 `Self` 与关联类型投影归一化后）、形参包形态（`...`）与命名参数标签**以及**返回类型**（不做协变返回）均须与接口声明**逐项严格一致**；
  - 方法的 `static` / `comptime` 属性以及泛型模板头（类型/值参数种类与约束）同样须与接口声明匹配。
- **`interface` 方法默认实参边界**：
  - **`interface` 声明禁止形参默认值**：`interface` 体内声明的方法（含抽象方法与带函数体的默认方法）**禁止**为任何形参书写默认值 `= Expr`（避免多接口共用实现时出现默认值菱形冲突及接口/实现视角语义分裂；接口协议如需提供缺省实参快捷入口，在接口内声明转发至全参方法的默认方法重载即可）；
  - **实现侧默认值与接口视角隔离**：实现类型在自身具体方法上声明的形参默认值不影响接口协议匹配；通过接口视角（存在类型、`where (T is Iface)` 泛型约束、`Iface.method(...)` 或 `implOf[T, Iface].method(...)`）调用时始终按接口声明签名检查实参（无默认值），通过具体类型（及其派生 `class`）视角调用时按该具体类型声明及其继承规则（[`class-inherit-vdispatch`](#class-inherit-vdispatch)）补全默认值。
- **泛型与存在类型调用边界**：
  - 在泛型约束（如 `where (T is Iterator)`）或存在类型变量上通过接口视角调用 `ref self` 方法时，统一要求接收者为 `MutablePlace`（例如 `const it: Iterator[Item = i32]` 不可调用 `it.__next__()`）；调用 `const ref self` 方法时接受 `MutablePlace`、`ConstPlace` 或 `Rvalue`。泛型单态化到具体 `class` 时，编译器统一从 `ref T` / `const ref T` 单次加载对象引用 `obj_ptr` 并按值转调 `class` 的 `self` 方法；
  - 直接持有具体 `class` 实例（含 `const c: MyIter`）调用该方法时，按该 `class` 自身的 `self` 签名与浅绑定规则（[`place-const-ref-view`](03-memory-and-ownership.md#place-const-ref-view)）判定。
- **接口默认实现与可见性**：
  - 带函数体的 `interface` 默认实现（以及裸模板类型参数 blanket `extend T : Iface` 实现）中，即使方法签名为 `ref self`，亦禁止对 `self` 变量本身执行整体重新赋值（`self = ...`），且禁止使用 `super`（`super` 仅用于带直接基类的 `class` 主定义实例方法，见 [`class-super-dispatch`](#class-super-dispatch)）；当上述默认实现或 blanket 实现被具体 `class` 继承或单态化（含经存在类型 `{data_ptr, vtable_ptr}` 分派）时，其 `ref self` / `const ref self` 均按值接收单槽对象引用 `obj_ptr`（`data_ptr`），绝不别名调用方变量槽；默认实现可自由调用本接口及父接口声明的其他方法与关联类型；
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

## 4. `extend` 孤儿规则、模板参数约束、可见性与严格偏序特化

### extend-orphan

**包级接口扩展孤儿规则（Orphan Rule）、全范围查重时机与全局可见性** `[DONE]`

- **包级孤儿规则**：声明实现接口的扩展块 `extend T : Iface`（含带 `where` 的条件 `extend`）要求目标类型 `T`（其最外层类型构造器）或接口 `Iface` **至少有一个定义在当前包（Package）**，与 [`basic-module-cycle`](01-basic-concepts.md#basic-module-cycle) 的包级独立编译边界一致。
  - 若目标类型 `T` 为裸模板类型参数（全覆盖 blanket 实现，如 `template[T: type] extend T : Iface`），仅允许定义 `Iface` 的包编写；
  - 该规则防止互不相关的外部包对同一 `(T, Iface)` 对提供冲突的接口实现；
  - 允许同一包内跨模块组织类型、接口及其 `extend` 实现（例如零依赖核心包 `std.core` 在包内子模块中为 `std.builtin` 的 `array[T, N]`、`slice[T]`、`mut_slice[T]` 实现定义在 `std.core` 内的 `Iterable`，天然满足孤儿规则，无需任何特例）。
- **全范围一致性查重与早报时机（与同包拆文件及模块顺序无关）**：
  - 查重覆盖**全部实现来源**：同一模块内的多个 `extend`、复合类型主定义 `struct/class/enum/union S : Iface` 与 `extend S : Iface` 之间、同包不同模块之间，以及当前包实现与已加载依赖包导入的上游 blanket 实现之间；
  - **模块级早报（仅限局部不可逆冲突）**：在**模块接口实现登记阶段**，仅立即拦截孤儿规则违例、[`extend-template-params`](#extend-template-params) 违例以及同一模块内**完全等价的重复实现**（头部在 α-重命名下等价且规范化 `where` 约束相互蕴含，包括同模块为 `S : I` 写两个无条件 `extend`，或主定义与同模块 `extend` 重复实现同一接口——任何其他模块补充的交集特化都无法消除此类重复）；**不得**在单模块登记阶段对互不偏序的交叉重叠提前报错（负责覆盖交集的第三条实现可能位于同包其他模块）；
  - **包编译边界全量统一校验**：先完整收集当前包**全部模块**的接口实现，并与全部已加载上游依赖包导入的接口实现合并为**最终全量接口实现表**，再在该完整表上**一次性**执行全范围重复检查、重叠冲突检测、精确交集特化闭合检查与严格偏序索引构建（无论源码是否实际引用该实现，且结果严格独立于同包模块文件拆分方式与模块遍历顺序；早于包内函数体类型检查与 `S.A` 解析，绝不推迟至调用点或解析点，内部索引见 [`arch-sema-session`](architecture.md#arch-sema-session)）；
  - 允许重叠的严格偏序特化、精确交集覆盖与关联类型解析规则见 [`extend-specialization`](#extend-specialization)。
- **全局可见性**：由于包级孤儿规则、[`extend-template-params`](#extend-template-params) 模板参数唯一推导约束与上述一致性查重保证任意具体 `(T, Iface)` 对至多存在唯一最特化实现且其模板实参唯一确定，`extend T : Iface` 随定义它的包被加载 / 链接即**全局一致生效**（由包级元数据汇总索引，见 [`arch-sema-session`](architecture.md#arch-sema-session)），**不要求调用点显式 `import` 定义该 `extend` 块的具体子模块**。

### extend-template-params

**`extend` 模板参数受约束、唯一反推边界与禁设默认实参** `[DONE]`

与泛型函数 / 方法不同，`extend` 声明不存在使用点显式传入 `[...]` 模板实参的语法（无论是 `S.Item`、`implOf[S, I].Item`、`where (S is I)` 还是 `x.method(...)`，均只能提供具体目标类型 `S` 与目标接口 `I`）。为保证每条 `extend` 在匹配时全部模板参数均可唯一确定、避免单条 `extend` 因自由模板参数自我衍生出无穷冲突实现（例如 `template[T: type] extend User : I { assoc Item = T; }` 使 `User.Item` 无唯一类型），所有带 `TemplateHeader` 的 `extend` 均须在**模板定义点 / 模块登记阶段**满足以下约束（违者立即报编译错误，绝不推迟至调用点或 `S.A` 解析点）：

- **禁止默认模板参数**：`extend` 的 `TemplateHeader` **禁止**为任何模板参数声明默认值（如 `template[T: type = i32] extend ...`）；默认值既无法在使用点显式覆写，亦不得用于绕过下述受约束检查。
- **按扩展形态划定的受约束头部**：执行判定前，先完全展开透明 `using` 类型别名（见 [`type-alias-using`](02-types-and-conversions.md#type-alias-using)），并将 `BaseClause` 内的上下文隐式 `Self`（见 [`basic-contextual-self`](01-basic-concepts.md#basic-contextual-self)）替换为 `TargetType`：
  1. **纯方法扩展 `extend TargetType { ... }`**：`extend` 声明的每一个模板参数（类型参数、值泛型参数与参数包）都必须能从 `TargetType` 单独结构化唯一反推；仅服务于单个方法的额外泛型参数须声明在该方法自身的 `TemplateHeader` 上；
  2. **接口实现扩展 `extend TargetType : B1, B2, ... { ... }`**：
     - 对 `BaseClause` 中的每个普通接口项 `Iface_k`（取其接口定义与接口泛型实参 `IfaceArgs`），`extend` 声明的每一个模板参数都必须能从该单条头部 `(TargetType, Iface_k)` 结构化唯一反推（防止如 `template[T: type] extend User : I1[T], I2` 在查询 `User : I2` 时残留自由参数 `T`）；
     - 若 `BaseClause` 包含参数包展开项（如 `Handler[Ts]...` 或 `Is...`），则 `extend` 声明的每一个模板参数都必须能从 `TargetType` 单独结构化唯一反推（故 `template[Ts: type...] extend Wrapper[Ts...] : Handler[Ts]...` 合法，而 `template[Is: type...] extend User : Is...` 直接报错）。
- **受约束（可结构化唯一反推）位置与非推导位置**：`extend` 的每一个模板参数须在对应头部中**至少出现一次**于受约束位置（满足该条件后，同一参数允许在头部其他位置或 `where` / `extend` 体中再次出现，待唯一反推后代入校验一致性）：
  - **受约束位置**：
    1. 直接作为类型位的裸类型参数 `T`（含 blanket `extend T : I`），或直接作为值泛型实参位的裸值参数 `N`（如 `array[T, N]`、`Matrix[T, R, C]`）；
    2. 递归穿过单射结构化类型构造器的直接实参 / 组成位：名义泛型类型（`struct` / `class` / `enum` / `union` 及其泛型外层下的名义嵌套类型）、内建泛型类型构造器（`array` / `slice` / `mut_slice` / `ptr` / `const_ptr` / `tuple` / `GcRoot`）、可空类型 `?U`、函数类型 `func(P...) -> R`，以及存在类型及其命名关联类型绑定（如 `Box[Iterator[Item = T]]`）；
    3. **参数包 `Ts...` / `Ns...`**：在单个结构化实参或形参列表中作为**该平铺列表内唯一的参数包展开项**（如 `tuple[Ts...]`、`tuple[H, Ts...]`、`tuple[Pair[Ts, Us]...]`、`func(Ts...) -> R`），且其展开模式内对该包元素位于受约束位置；**注意**：非参数包模板参数若**仅**出现在参数包展开 `...` 内部（如 `template[T: type, Us: type...] extend tuple[Pair[T, Us]...] : I`），在 0 长度包 `tuple[]` 下无法确定 `T`，不计作受约束。
  - **非推导（不计作受约束）位置**：
    1. 仅出现在 `extend` 定义体（`assoc` 绑定、方法签名与函数体）或 `where (...)` 约束子句中（含 `T is Foo`、`T.Item == U`、`N == 4` 等谓词——`where` 仅作过滤条件，绝不充当反向推导来源，与 [`gen-deduction`](07-generics.md#gen-deduction) 一致）；
    2. 透明 `using` 类型别名展开后被丢弃的实参（如 `template[T: type] using DropToI32 = i32; template[T: type] extend DropToI32[T] : I` 展开后等价于 `extend i32 : I`）；
    3. 关联类型投影（如 `T.Item`、`implOf[T, I].Item`、`T.Rebind[U]`）及一般编译期类型计算表达式（如 `(chooseType(T))`、`(typeof(...))`、`$(Expr)`）；
    4. 非裸值泛型表达式（如 `array[i32, N + 1]`、`FixedBuf[N * 2]`——不做算术 / 代数反向求解，与 [`gen-where-subsumption`](07-generics.md#gen-where-subsumption) 一致）；
    5. 同一平铺实参 / 形参列表中的多处参数包展开（如 `tuple[As..., Bs...]`，切分边界不唯一），或仅通过包下标 `Ts...[i]` / `packLen(Ts)` 引用参数包。

```ink
interface I { assoc Item; }
template[T: type] interface Accept { func accept(const ref self, x: T) -> void; }
interface Foo {}
struct User {}
template[T: type] struct Box {}
template[A: type, B: type] struct Pair {}
template[T: type] using DropToI32 = i32;

// OK: 全部模板参数均在头部受约束位置出现，可唯一反推
template[T: type] extend Box[T] : I { assoc Item = T; }
template[T: type] extend User : Accept[T] { public func accept(const ref self, x: T) -> void {} }
template[T: type, N: usize] extend array[T, N] : I { assoc Item = T; }
template[T: type] where (T is I) extend Pair[T, T.Item] : I { assoc Item = T.Item; } // OK: 首实参 T 受约束，次实参 T.Item 代入校验

// Error（定义点立即报错）: 模板参数无法由扩展头唯一反推或含默认模板参数
// template[T: type] extend User : I { assoc Item = T; }                                                      // Error: T 未出现在 (User, I)
// template[T: type = i32] extend User : I { assoc Item = T; }                                                // Error: extend 禁止默认模板参数且 T 未受约束
// template[T: type] where (T is Foo) extend User : I { assoc Item = T; }                                     // Error: where 不充当推导来源
// template[T: type] where (T is I) extend Box[T.Item] : I { assoc Item = T; }                                // Error: T 仅在非单射关联类型投影中出现
// template[N: usize] extend array[i32, N + 1] : I { assoc Item = i32; }                                      // Error: 非裸值表达式不做反向求解
// template[T: type] extend DropToI32[T] : I { assoc Item = T; }                                              // Error: 展开透明 using 后等价于 extend i32 : I
// template[T: type] extend User : Accept[T], I { assoc Item = T; public func accept(const ref self, x: T) -> void {} } // Error: 对接口项 (User, I) 无法反推 T
// template[T: type] extend User { public func take(self, x: T) -> void {} }                                  // Error: 纯 extend 无法从 User 反推 T（应将 template 写在 take 上）
// template[As: type..., Bs: type...] extend tuple[As..., Bs...] : I { assoc Item = i32; }                    // Error: 同列表多包展开切分不唯一
```

### extend-specialization

**接口实现重叠边界、严格偏序特化与关联类型 `assoc` 唯一解析** `[DONE]`

类型主定义上的接口实现（`struct/class/enum/union S : Iface`）在一致性与特化判定中等价于一条无条件 `extend S : Iface`。参与登记与特化比较的每条泛型 `extend` 均须先满足 [`extend-template-params`](#extend-template-params)（确保任意匹配其 `(TargetType, IfaceArgs)` 头部的替换 `θ` 都能对其全部模板参数给出唯一赋值）。两个实现 `Impl1` 与 `Impl2` 的共存、选择与关联类型解析遵守以下确定性规则：

- **允许重叠的充要条件（全量汇总后的交集格严格偏序封闭）**：
  - 所有重叠与交集特化判定统一在**包编译边界全量汇总完成后的完整接口实现表**（当前包全部模块 ∪ 全部已加载上游依赖包）上一次性执行，绝不在单模块登记期或逐模块增量汇总途中提前判定缺少交集特化；
  - 若 `Impl1` 与 `Impl2` 的 `(TargetType, IfaceArgs)` 头部（展开透明 `using` 并替换上下文 `Self` 后）不可合一（永不相交，如 `extend Box[i32] : I` 与 `extend Box[string] : I`），互不冲突、自由共存；
  - 若两者头部可合一，设最一般合一为 `θ`，记交集头部 `H∩ = θ(Impl1.Head) == θ(Impl2.Head)`、交集约束 `C∩ = θ(C1) && θ(C2)`（按 [`gen-where-subsumption`](07-generics.md#gen-where-subsumption) 规则 3 在全量表上对 `θ` 产生的地面原子约束执行静态真 / 假化简；若地面约束求值触发跨接口约束环，按 [`arch-sema-session`](architecture.md#arch-sema-session) 报编译期循环约束错误）：
    - **静态空交集豁免**：若 `C∩` 经地面约束化简后静态为恒假 `false`（例如上游包 blanket `template[T: type] where (T is Display) extend T : ToString` 与下游包 `extend Secret : ToString` 在 `Secret` 未实现 `Display` 时产生静态恒假的 `Secret is Display`——由 [`extend-orphan`](#extend-orphan) 与 [`basic-module-cycle`](01-basic-concepts.md#basic-module-cycle) 的包级 DAG 保证任何更下游包均无法再补写 `extend Secret : Display`），则两者不存在公共具体实例，自由共存；
    - **非空重叠域的精确偏序封闭**：否则，仅当在完整接口实现表中满足以下两条之一时允许共存，否则按 [`extend-orphan`](#extend-orphan) 在包编译边界直接报重复或重叠冲突错误：
      1. 两者本身满足严格偏序（`Impl2 < Impl1` 或 `Impl1 < Impl2`）；或
      2. 在完整接口实现表中存在第三条实现 `Impl3 = (H3, C3)`，**精确覆盖完整重叠域并严格更特化于两者**：
         - **头部精确等价于交集**：`H3` 与 `H∩` 在模板参数 α-重命名下等价（存在模板参数双射 `ψ` 使 `ψ(H3) == H∩`，禁止以更窄的具体头如 `extend Box[Foo] : I` 充当泛型交集 `Box[T]` 的交集特化）；
         - **约束与交集双向等价（完整覆盖）**：在 `ψ` 对齐下，按 [`gen-where-subsumption`](07-generics.md#gen-where-subsumption) 同时满足 `ψ(C3) => C∩` 与 `C∩ => ψ(C3)`（保证 `Impl3` 完整覆盖 `Impl1 ∩ Impl2` 的全部具体实例，禁止凭空附加额外条件如 `T is C` 或以更强子接口 `T is Sub` 缩窄覆盖域；若需对 `T is A, T is B, T is C` 进一步特化，须同时提供精确覆盖交集的 `where (T is A, T is B)` 与更特化的 `where (T is A, T is B, T is C)`）；
         - **严格偏序**：`Impl3 < Impl1` 且 `Impl3 < Impl2`（保证完全等价的重复实现无法被任何第三条实现消歧）；
         - 例：`extend Pair[i32, T] : I`、`extend Pair[U, i32] : I` 与 `extend Pair[i32, i32] : I`；`where (T is A)`、`where (T is B)` 与 `where (T is A, T is B)`；或上游 blanket `where (T is A) extend T : I`、下游 `where (U is B) extend LocalBox[U] : I` 与下游任意模块中的 `where (LocalBox[U] is A, U is B) extend LocalBox[U] : I`。
  - **典型非法反例（模块登记期或包汇总期直接报错）**：
    - 同一模块（模块登记期立即报错）或跨模块（包汇总期立即报错）为具体类型 `S : I` 写两条无条件 `extend S : I`（即使给出了不同的 `assoc A = i32` 与 `assoc A = bool`，两者头部与约束完全等价、不存在更特化候选，立即报重复实现错误）；
    - `template[T: type] where (T is A) extend Box[T] : I` 与 `template[T: type] where (T is B) extend Box[T] : I`（`A` 与 `B` 互不蕴含）在全包汇总表中未提供交集特化 `where (T is A, T is B)` 时，在包编译边界立即报重叠冲突错误；
    - **交集覆盖不完整（包编译边界立即报错）**：上述 `where (T is A)` 与 `where (T is B)` 仅补充了 `where (T is A, T is B, T is C)`（虽满足 `Impl3 < Impl1` 且 `Impl3 < Impl2`，但附加了额外前提 `T is C`，不满足 `C∩ => ψ(C3)`，无法覆盖同时实现 `A`、`B` 却未实现 `C` 的类型），或仅补充具体特化 `extend Box[Foo] : I`（头部窄于 `H∩ = Box[T]`），均报重叠冲突错误。
- **两层严格偏序定义（`Impl2 < Impl1`，表示 `Impl2` 严格更特化于 `Impl1`）**：
  1. **头部模式特化优先**：`Impl2` 的 `(TargetType, IfaceArgs)` 是 `Impl1` 的真替换实例（即存在替换 `θ` 使 `θ(Impl1.Head) == Impl2.Head` 且反向不成立，如 `Box[i32] < Box[T]`、`Box[Vec[T]] < Box[T]`），并且 `Impl2` 的 `where` 约束蕴含代入后的 `Impl1` 约束（`C2 => θ(C1)`，按 [`gen-where-subsumption`](07-generics.md#gen-where-subsumption) 判定）；
  2. **头部等价时的 `where` 约束严格蕴含**：`Impl2` 与 `Impl1` 的 `(TargetType, IfaceArgs)` 在 α-重命名下等价（如均为 `template[T: type] extend Box[T] : I`），并且 `Impl2` 的 `where` 约束严格蕴含 `Impl1` 的 `where` 约束（`C2 => C1` 且 `!(C1 => C2)`，按 [`gen-where-subsumption`](07-generics.md#gen-where-subsumption) 判定）。
- **整块独立实现与整块选用（不做跨块部分拼装）**：
  - 每条 `extend T : Iface` 必须独立满足 `Iface` 的全部必需方法与 `assoc` 绑定（允许沿用接口声明的默认方法与默认 `assoc`）；
  - 命中更特化实现时，**整体选用该最特化实现的全部方法、全部 `assoc` 绑定以及（对 `class`）对应的存在类型虚表（vtable）**，不在父/子特化 `extend` 之间拆分拼装成员或关联类型。
- **关联类型 `S.A` / `T.A` 的唯一解析边界**：
  - **具体类型 `S`**：上述一致性、[`extend-template-params`](#extend-template-params) 模板参数唯一反推约束与偏序封闭规则保证 `(S, I)` 存在唯一最特化实现 `Impl*` 且其全部模板参数唯一确定，`S.A` 唯一解析为 `Impl*.A`；若 `S` 同时实现了两个**不同**接口 `I1` 与 `I2` 且两者各自声明了同名 `assoc A`，则裸写 `S.A` 报歧义错误，须按 [`iface-disambig`](#iface-disambig) 使用 `implOf[S, I1].A` 显式消歧；
  - **泛型模板内依赖类型 `T.A`**：遵循两阶段模板检查（[`gen-two-phase`](07-generics.md#gen-two-phase)），在模板**定义点**将 `T.A` 保留为抽象依赖关联类型，**绝不提前折叠为泛化 `extend` 的 `assoc` 绑定**；待**实例化点**代入具体类型 `S` 后，再唯一选定 `S` 的最特化实现并解析 `S.A`（避免特化覆盖 `assoc` 引发类型不健全）。

```ink
interface I { assoc A; }
template[T: type] struct Box {}

template[T: type]
extend Box[T] : I { assoc A = i32; }                // 泛化实现

template[T: type] where (T is Comparable)
extend Box[T] : I { assoc A = bool; }               // OK: 头部等价且 where 严格蕴含无约束，严格更特化

extend Box[i32] : I { assoc A = string; }           // OK: 头部模式真特化于 Box[T] 且 i32 满足约束链

// OK: 交叉重叠须提供精确覆盖完整交集的 Impl3（可位于同包任意模块），其上可继续叠加更特化实现
// interface A {} interface B {} interface C {}
// template[T: type] where (T is A) extend Box[T] : I { assoc A = i32; }
// template[T: type] where (T is B) extend Box[T] : I { assoc A = string; }
// template[T: type] where (T is A, T is B) extend Box[T] : I { assoc A = bool; }           // OK: 精确覆盖 A && B
// template[T: type] where (T is A, T is B, T is C) extend Box[T] : I { assoc A = u8; }     // OK: 严格特化于 A && B

// Error（包汇总期立即报错）: 仅有 A、B 与 A && B && C 而缺少精确交集 A && B 时，无法覆盖仅实现 A、B 的类型

// Error（模块登记期立即报错）: 对同一具体 (S, I) 存在两个无条件 extend
// struct S {}
// extend S : I { assoc A = i32; }
// extend S : I { assoc A = bool; }
```

### extend-methods

**纯方法扩展的可见域与歧义处理** `[DONE]`

- 不声明 `: Iface` 的纯辅助方法扩展 `extend T { ... }` 允许任意包 / 模块定义，且仅在显式导入了该模块的作用域（或随隐式 Prelude 自动导入的 `std.core` 核心扩展，见 [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin)）内可见。
- 纯方法扩展同样遵守 [`extend-template-params`](#extend-template-params)：其 `TemplateHeader` 禁止默认模板参数，且全部模板参数必须能从目标类型 `T` 单独结构化唯一反推；仅用于某个方法的泛型参数应声明在该方法自身的 `TemplateHeader` 上。
- 纯方法扩展不影响 `T` 的接口实现集合，亦不参与 `where (T is Iface)` 约束判定。
- 同一作用域内若多个可见 `extend` 为同一类型定义了同名且按 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 无法消歧的方法，调用处直接报歧义错误。
