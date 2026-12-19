# 06. 面向对象、值类型、封闭式运行期 `interface` 与 `extend` `[DONE]`

相关语法见[主文法](../Ink-grammar-Rules.bnf)中的 `TopLevelTypeDecl`、`StructDeclCore`、`ClassDeclCore`、`EnumDeclCore`、`UnionDeclCore`、`InterfaceDeclCore`、`InterfaceFuncDecl`、`ExtendDecl`、`BaseClause`、`BaseItem`、`ComptimeBaseIf` 和 `SuperExpr`。

---

## 1. `class` 继承与虚分派

### class-inherit-vdispatch

**单基类继承与显式虚方法** `[DONE]`

- `class` 的 `BaseClause` 展开后至多有一个基类，其余项必须是接口。禁止重复列出基类、继承值类型、构成继承环。接口实现资格、条件展开和接口去重见 [`iface-polymorphism`](#iface-polymorphism)，可见性一致性见 [`basic-vis-consistency`](01-basic-concepts.md#basic-vis-consistency)。
- 普通类实例方法默认非虚。选中非虚方法时直接调用该实现。限定调用见 [`class-super-dispatch`](#class-super-dispatch)。
- 普通方法用 `#[virtual]` 声明为类虚方法，每个重载单独指定。标注目标或签名不满足 [`attr-model`](08-comptime-and-metaprog.md#attr-model) 时报编译错误。隐式虚析构见 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)。
- 覆写基类虚方法保持该方法的虚分派。槽位分配见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)。
- 派生类继承基类已实现的全部接口和相应的存在类型转换。接口方法的分派与类方法的可覆写性见 [`iface-class-ref-self`](#iface-class-ref-self)。
- **成员继承与跨层重载**：
  - 将继承链上同名可见的普通方法合入同一重载集。按 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 可区分的重载共存。
  - 按派生类定义模块判断可见性。可见的同名成员仅可合法重载或覆写，`static` 与实例方法的冲突见 [`basic-overload-excluded`](01-basic-concepts.md#basic-overload-excluded)。跨模块不可见的基类私有成员不参与冲突检查。即使在基类定义模块，经 `Derived` 访问同名成员仍得到派生类成员。要访问基类私有成员，须在有权限的模块显式使用 `&Base` 或 `Base.method(d)` 等基类视角。
  - 派生类声明与基类显式声明的可见非虚实例方法签名冲突时报编译错误。标注 `#[virtual]` 或 `#[override]` 也不能覆写该方法。
  - 可见的基类静态方法、静态字段、嵌套类型和 `using` 别名可经 `Derived.member` 访问。
  - 上述实例方法冲突与静态成员继承规则中，`__cast__` 和 `__cast_from__` 的例外见 [`conv-cast`](02-types-and-conversions.md#conv-cast)。
  - 各层的[构造器](04-calls-and-lifecycle.md#init-syntax-scope)、[初始化钩子](04-calls-and-lifecycle.md#init-complete)、[拷贝构造](03-memory-and-ownership.md#mem-struct-copy)、[拷贝赋值](03-memory-and-ownership.md#mem-copy-assign)和[析构](04-calls-and-lifecycle.md#drop-raii-aggregate)按各自的生命周期规则处理，不参与普通方法的跨层重载合并和签名冲突检查。

**按调用阶段选择类虚方法**

每个类虚方法在继承链上只有一个重载候选。给定查找起点和[调用点阶段](08-comptime-and-metaprog.md#ct-eval-forms)，从该类向基类查找，取首个在该阶段参与覆写的声明，找不到覆写时取引入该虚方法的声明。运行期方法在两个阶段都参与，`comptime` 方法只在编译期参与。覆写声明须在它参与的每个阶段分别满足对直接基类相应有效声明的覆写要求。

1. **静态检查**先从接收者的静态类型选取当前阶段的有效声明，再做[重载决议](04-calls-and-lifecycle.md#call-overload-viable)。调用结果的静态类型、[发散判定](05-expressions-and-flow.md#flow-noreturn)和实参绑定以该声明为准，默认实参见下文。
2. **虚调用**对选中的虚方法从对象当前的动态类型按同一阶段选取方法体。编译期实际执行的方法体仍须满足 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)，执行失败不重试基类实现。

例如，`B` 声明 `#[virtual] public func make(&const self) -> *B`，`D : B` 声明 `#[override] public comptime func make(&const self) -> *D`，两者都有函数体。对已构造的 `D` 对象，以下结果不受运行期表达式是否被常量折叠影响。

| 接收者的静态类型 | 编译期调用点的结果类型和方法体 | 运行期调用点的结果类型和方法体 |
| --- | --- | --- |
| `&const D` | `*D`，`D.make` | `*B`，`B.make` |
| `&const B` | `*B`，`D.make` | `*B`，`B.make` |

**方法覆写与签名匹配**

在 [`attr-model`](08-comptime-and-metaprog.md#attr-model) 允许的目标中，带体声明替换基类虚方法或至少一个[有效接口默认体](#iface-disambig)时，必须标注 `#[override]`。其余声明禁止标注。漏标、未命中或签名不兼容均报编译错误。

- 仅兑现无体方法、重新抽象和新增独立重载均不构成覆写。沿用已有实现时无需另写声明。
- 类虚方法上的 `#[final]` 禁止继续覆写，可与 `#[override]` 合写为 `#[override, final]`。类上的 `#[final]` 禁止派生。
- **签名匹配**。覆写、接口兑现和子接口的统一声明均要求方法名、接收者修饰符、非 `self` 形参个数、静态类型（含传递方式）和命名标签逐项相同。类虚方法覆写须保持 `public` 且不能自带模板头。接口成员的可见性见 [`basic-vis-inherited`](01-basic-concepts.md#basic-vis-inherited)，发散约束见 [`flow-noreturn`](05-expressions-and-flow.md#flow-noreturn)。
- **命名标签**。同一位置须双方都无标签或双方都有相同标签。`_` 与 `_` 匹配，与具名形参不匹配，不继承标签。若仅将具名形参换为 `_` 或反向替换，既不匹配也不能构成重载，报编译错误。独立重载按 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 和 [`basic-overload-excluded`](01-basic-concepts.md#basic-overload-excluded) 判定。
- **返回类型**。默认要求相同。若 `D` 严格派生自 `B`，可将返回类型中的 `B` 替换为 `D`。外层形式仅限 `*`、`*const`、`&`、`&const`，替换前后须相同。接口实现沿用此规则。例如允许 `*B → *D`，禁止 `*const B → *D` 和 `*Interface → *D`。
- **默认实参**。覆写声明禁止写默认值。覆写基类虚方法时，无论经基类还是派生类调用，均沿用首次引入该虚方法的声明上的默认实参，求值见 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable)。仅兑现无体方法时见 [`iface-class-ref-self`](#iface-class-ref-self)。

```ink
public class Base {
    public func reset(&self) -> void {}                   // 非虚
    #[virtual]
    public func f(&const self, x: i32 = 10) -> void {}
    #[virtual]
    public func accept(&const self, _: i32) -> void {}
    #[virtual]
    public func inc(&self, v: &i32) -> void { v += 1; }
    #[virtual]
    public func clone(&const self) -> *Base { return new Base(); }
}

public class Derived : Base {
    #[override]
    public func f(&const self, x: i32) -> void {}         // 沿用 Base.f 的默认实参 10
    public func f(&const self, y: i32) -> void {}         // 标签不同，新增非虚重载，与 Base.f(x:) 共存

    #[override]
    public func accept(&const self, _: i32) -> void {}   // 仅接受位置实参

    #[override]
    public func inc(&self, v: &i32) -> void { v += 2; }   // OK: 接收者与形参签名逐项一致

    #[override]
    public func clone(&const self) -> *Derived { return new Derived(); } // OK: 单继承原生指针协变返回
}

class BadOverride : Base {
    // 每次只启用一条声明，均在检查派生类成员时报编译错误。
    // #[override] public func reset(&self) -> void {}                // Base.reset 非虚
    // #[virtual] public func reset(&self) -> void {}                 // 与可见的非虚方法签名冲突
    // #[virtual] public func f(&const self, x: i32) -> void {}      // 覆写 Base.f 缺少 #[override]
    // #[override] public func f(&self, x: i32) -> void {}           // 接收者与 Base.f 的 &const self 不匹配
    // #[override] public func f(&const self, x: i32 = 20) -> void {} // 覆写声明禁止指定默认值
    // #[override] public func f(&const self, x: &i32) -> void {}    // 形参传递方式与 Base.f 的按值传递不匹配
    // #[override] public func f(&const self, y: i32) -> void {}     // 标签 y 与 Base.f 的 x 不匹配
    // #[override] public func f(&const self, _: i32) -> void {}     // 缺少标签 x
    // public func accept(&const self, x: i32) -> void {}            // 不能仅靠增加标签重载
    // public func inc(&self, v: i32) -> void {}                     // 不能仅靠改变传递方式重载 Base.inc
}
```

### class-dispatch-static

**静态派发边界** `[DONE]`

- 普通方法的分派方式见 [`class-inherit-vdispatch`](#class-inherit-vdispatch)。`__construct__`、`__init__`、`__copy__`、`__assign__`、[按值 `self` 的方法](04-calls-and-lifecycle.md#call-param-class-self)和 [`extend`](#extend-methods) 方法始终静态派发，不占类虚表槽。
- `super.f(...)` 和 `Type.f(receiver, ...)` 的静态直接调用见 [`class-super-dispatch`](#class-super-dispatch)。

### class-super-dispatch

**`super` 与类型限定调用的静态分派** `[DONE]`

[主文法](../Ink-grammar-Rules.bnf) 的 `SuperExpr` 只允许 `super.member`（含 `super.$#(name)`）与基类构造调用 `super(...)`。后者见 [`init-definite`](04-calls-and-lifecycle.md#init-definite)。`super` 本身不能作为值、赋值目标、地址或类型测试、转换的操作数。

**允许使用 `super.member` 的位置**

- 仅限有直接基类的 `class` 主定义的实例方法及其 `defer`，含构造器、初始化钩子、析构器、泛型和 `comptime` 方法。第一阶段对接收者的使用还须满足 [`init-definite`](04-calls-and-lifecycle.md#init-definite)。依赖模板参数的 `BaseClause` 在实例化后判定。
- 内部 `lambda` 必须显式捕获 `self`，以捕获的 `self` 为接收者，查找起点不变。捕获条件见 [`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref) 和 [`closure-capture-value`](04-calls-and-lifecycle.md#closure-capture-value)。
- 局部函数、嵌套类型的方法不得引用外层 `super`。`static` 方法、`extend` 与接口默认体中也禁止使用。

**静态查找与调用**

- `super.member` 从直接基类沿继承链查找可见实例字段或方法，含继承的接口默认体与各级可见实例扩展。禁止访问 `static` 成员。字段遵循 [`basic-vis-default`](01-basic-concepts.md#basic-vis-default) 和 [`place-const-ref-view`](03-memory-and-ownership.md#place-const-ref-view)。
- 类型限定调用从限定类型开始查找，如下例的 `Base.tag(d)` 从 `Base` 开始。限定类型可以是内置类型、具体类型、可唯一推导的泛型名（[`gen-deduction`](07-generics.md#gen-deduction)）或接口。成员名可以是动态名称。
- 类型限定调用同时考虑静态方法和实例方法。两类候选按 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable) 筛选。
  - 对 `static` 方法，全部实参绑定到普通形参。
  - 对实例方法，首个位置实参按 [`call-param-class-self`](04-calls-and-lifecycle.md#call-param-class-self) 绑定到 `self`，不自动解引用原生指针或 `__deref__` 对象。以类型限定实例方法时仅允许直接调用，若需回调可用 `lambda` 包装。
- 类限定的实例方法调用接受该类及其派生类作为接收者。接口限定调用接受实现该接口的具体类型、该接口或子接口的引用。仅能调用该接口或父接口中已确定的默认体，禁止调用抽象方法、被重新抽象的方法和未消歧的冲突方法，见 [`iface-disambig`](#iface-disambig)。
- `super` 成员调用与类型限定调用均按查找起点静态选定实现，忽略更深派生类的覆写和新增重载。类虚方法取该起点的[阶段有效声明及其继承的默认实参](#class-inherit-vdispatch)，其他默认值取自所选声明。限定调用只影响这一次调用。方法体内的 `self.g()` 仍按 `g` 自身的分派规则执行。
- 对生命周期方法使用 `super` 或类型限定时，`__construct__`、`__init__` 的调用限制见 [`init-syntax-scope`](04-calls-and-lifecycle.md#init-syntax-scope)，`__deinit__` 见 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)。
- `Type.__copy__(obj)` 和 `Type.__assign__(obj, other)` 分别选用限定类型自身的[拷贝构造](03-memory-and-ownership.md#mem-struct-copy)和[拷贝赋值](03-memory-and-ownership.md#mem-copy-assign)。用 `super` 限定时选用直接基类的实现。`super.__copy__()` 只允许出现在派生类自身的 `__copy__` 内。派生类的 `__assign__` 可用 `super.__assign__(other)` 更新基类子对象。

```ink
class GrandBase {
    #[virtual]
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
        _ = GrandBase.tag(self);                       // 实例方法，self 绑定到接收者，返回 "GrandBase"
        _ = GrandBase.kind();                          // static 方法，无接收者，返回 "G"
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

`struct`、`enum`、`union` 不支持类型继承，`BaseClause` 只接受接口。对象本身没有隐藏的 `vptr`。[实现接口](#iface-polymorphism)时，虚表指针保存在接口视图中，不改变对象的布局、`unmanaged` 和 FFI 安全资格。后两项分别见 [`mem-unmanaged-def`](03-memory-and-ownership.md#mem-unmanaged-def) 和 [`layout-repr-c`](09-layout-and-ffi.md#layout-repr-c)。

---

## 3. 封闭式运行期 `interface`、存在类型与接口实现

### iface-polymorphism

**封闭式运行期 `interface`、双槽存在类型（`&Interface` / `*Interface`）与虚表绑定** `[DONE]`

**接口声明与实现**

- 只有 `struct`、`class`、`enum`、`union` 可在主定义的 `BaseClause` 中声明实现。内置类型和 FFI 不透明类型不能实现接口。[纯编译期类型](08-comptime-and-metaprog.md#ct-only-types)直接实现接口或从基类继承接口均报编译错误，即使接口没有方法。
- 每个已实例化的泛型接口是独立类型，如 `IListener[MouseEvent]` 与 `IListener[KeyEvent]`。实例的合法性见 [`iface-class-ref-self`](#iface-class-ref-self)。
- `ComptimeBaseIf` 的条件须为编译期 `bool`。命中分支贡献 `BaseType` 或 `${ BaseItem, ... }` 经[片段拼接](08-comptime-and-metaprog.md#meta-quote-splice)和[参数包展开](07-generics.md#gen-packs-and-value-params)得到的各项。未命中分支按 [`gen-two-phase`](07-generics.md#gen-two-phase) 跳过名称解析和语义检查。无命中且无 `else` 时贡献零项，展开后列表为空等价于省略 `BaseClause`。
- 接口去重适用于所有展开后的 `BaseClause`，包括 `interface` 的父接口列表。同一列表直接重复列出同一具体接口时报编译错误。仅在泛型实例化后才相同的项合并，例如 `IListener[A]` 与 `IListener[B]` 在 `A == B` 时合并。
- 允许显式列出经基类或其他接口继承的接口。无论经多少条路径到达，同一具体接口只需实现一次。同名方法的来源和消歧见 [`iface-disambig`](#iface-disambig)，接口表布局见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)。

```ink
interface IA {}
interface IB : IA {}
interface IC : IB, IA {}  // 直接和经 IB 继承的 IA 合并
struct S : IB, IA {}      // IA 只实现一次
class Base : IB {}
class D : Base, IA {}     // 允许显式列出 Base 已实现的 IA
// struct Bad : IA, IA {} // 编译错误，同一列表直接重复
```

**存在类型的操作**

接口没有统一的按值尺寸。裸接口不能用作变量、字段、按值形参或返回类型。接口可作类型实参，实例化后逐处检查。例如，`UniquePtr[I]` 内的 `*I` 合法，`var tmp: I;` 在类型检查时报错。复合类型的元素、`new` 的目标和 `forward x: I` 的绑定分别见 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)、[`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete) 和 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward)。

构造接口视图不分配堆内存。接口引用和指针的布局见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)，向上转型见 [`conv-implicit-polymorphic`](02-types-and-conversions.md#conv-implicit-polymorphic)。

- 接口引用或解引用接口指针得到的地点按 [`place-category`](03-memory-and-ownership.md#place-category) 分类。操作仅限接口方法调用（含运算符、`__call__` 和接口限定调用）、可变地点显式析构、取址、`is` / `!is`、`runtimeTypeOf` / `runtimeSizeOf` / `runtimeAlignOf`、`typeof`、`forward`、引用捕获以及绑定本接口或父接口引用。禁止按值拷贝、整体赋值或 `move`。
- 接口指针本身没有内置成员。`p.method(...)` 和 [`p?.method(...)`](05-expressions-and-flow.md#op-optional-chain) 按 [`op-deref`](05-expressions-and-flow.md#op-deref) 自动解引用后查找接口方法。接收者绑定见 [`call-param-class-self`](04-calls-and-lifecycle.md#call-param-class-self)。

| 需要判定的问题 | 规则 |
| --- | --- |
| 指针方法与地址提取 | [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)、[编译期限制](08-comptime-and-metaprog.md#ct-materialize) |
| 句柄重绑定、局部只读引用的寿命 | [`place-const-ref-view`](03-memory-and-ownership.md#place-const-ref-view)、[`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime) |
| 扩展目标、指针重解释、判等 | [`extend-template-params`](#extend-template-params)、[`conv-ptrcast`](02-types-and-conversions.md#conv-ptrcast)、[`op-builtin-eq-string`](05-expressions-and-flow.md#op-builtin-eq-string) |
| C ABI 与 `union` 字段资格 | [`layout-repr-c`](09-layout-and-ffi.md#layout-repr-c)、[`mem-union-pod`](03-memory-and-ownership.md#mem-union-pod) |
| 显式析构与堆释放 | [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)、[`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete) |

**接口视图与当前虚表**

接口 `I` 由视图的静态类型给出。[空指针转换](02-types-and-conversions.md#conv-nullptr)不读取对象或查表，表示见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)。非空视图的 `vtable_ptr` 指向建立视图时的[静态只读接口表](09-layout-and-ffi.md#layout-pointer-abi) `(T, I)`，其中 `T` 为当时的实现类型。使用视图时先读取该表的 `type_desc_ptr` 所指[描述符](09-layout-and-ffi.md#layout-type-desc)的 `kind`，按 [`TypeKind`](10-reflection.md#reflect-type-kind) 区分实现种类。

1. 对 `Struct`、`Enum`、`Union`，从具体类型建立视图时按静态实现类型 `T` 选取 `(T, I)`。保存的表就是有效表，无需从 `data_ptr` 读取 `vptr`。
2. 对 `Class`，建立视图以及每次方法分派、运行期反射、类型测试、转型、析构和释放时，均在 `data_ptr->vptr->iface_table_ptr` 指向的[接口索引](09-layout-and-ffi.md#layout-type-desc)中查找 `I`，使用当前动态类型的 `(CurrentClass, I)`。旧视图及其副本与此刻新建的视图使用同一有效表。类型限定调用仍按 [`class-super-dispatch`](#class-super-dispatch) 选择方法体。

`vptr` 的安装和回退分别见 [`init-complete`](04-calls-and-lifecycle.md#init-complete) 和 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)。当 `vptr` 回退到不实现 `I` 的层级时，按以下规则处理旧视图及其副本。

- 若[整体替换](03-memory-and-ownership.md#mem-raii-assign)的目标是视图所指的对象本身，回退前有效的视图从此时起暂不可用，直到新值写入原槽后才可继续使用。
- 其他情况下，旧视图失效，包括视图所指的子对象随宿主的旧值一起销毁的情形。同槽重建后的借用见 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)。

使用暂不可用或已经失效的视图，在运行期属 UB，在 `comptime` 中报编译错误。

父接口上转使用有效表中的 `parent_vtables`。类型测试和动态转型分别见 [`op-type-test-is`](05-expressions-and-flow.md#op-type-test-is) 和 [`conv-dyncast`](02-types-and-conversions.md#conv-dyncast)。

例如，接口 `I` 声明 `func tag(&const self) -> i32;`，`Base : I` 用 `#[virtual]` 实现该方法，`Derived : Base` 覆写它。执行 `new Derived()` 时，`Base.__init__` 将 `&self` 保存到 `saved: *I`，随即调用 `saved?.tag() orelse 0`，命中 `Derived.tag`。若对象未移动，`Derived.__deinit__` 中的同一调用仍命中 `Derived.tag`，回退到基类后则命中 `Base.tag`。

下例中只有 `Derived` 实现 `I`。`replaceDerived` 在整体替换完成后才调用 `i.tag()`。

```ink
interface I { func tag(&const self) -> i32; }
class Base {}
class Derived : Base, I {
    var value: i32 = 10;
    public func tag(&const self) -> i32 { return self.value; }
}

func replaceDerived() -> i32 {
    var d = Derived();
    d.value = 100;
    const i: &const I = d;
    d = Derived();
    return i.tag();                     // 返回 10
}
```

下例假定已导入 `List[T]`，其 `push(&self, value: T) -> void` 在列表末尾追加一个元素。`existentialDemo` 存入 `items` 的两个接口指针不拥有对象。调用方用完对象后，须对这两个指针各执行一次 [`delete`](03-memory-and-ownership.md#mem-new-delete)。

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
    #[virtual]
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
        const r: *IResizable = dynCast[*IResizable](d2); // OK: 封闭接口表支持确定性跨接口转型
        r?.resize(2.0);
    }
    items.push(d1);
    items.push(d2);
}
```

### iface-class-ref-self

**`interface` 声明契约、方法兑现、可见性与默认方法规则** `[DONE]`

**接口声明**

- `interface` 只定义运行期接口。`InterfaceMember` [展开](07-generics.md#gen-two-phase)后只允许运行期实例方法。包括继承方法在内，所有方法均须满足[运行期函数签名限制](08-comptime-and-metaprog.md#ct-only-types)。纯编译期实参可以用于区分接口实例或选择声明分支。
- 接收者的声明与绑定见 [`call-param-class-self`](04-calls-and-lifecycle.md#call-param-class-self)，其余形参不能有默认值。声明级 `comptime` 块见 [`ct-eval-forms`](08-comptime-and-metaprog.md#ct-eval-forms)。
- 父接口、非接收者形参和返回类型不能依赖具体实现类型，包括通过 `typeof(self)` 间接引入依赖。`Self` 的作用域及默认方法中局部类型的例外见 [`basic-contextual-self`](01-basic-concepts.md#basic-contextual-self)。
- 展开后的父类型只能是具体接口，继承图不得有环。需要关联类型或结构化约束时使用 [`where` 谓词](07-generics.md#gen-two-phase)。

例如，给定 `template[T: type] interface ITag {}`，`ITag[FieldInfo]` 合法。上例的 `IListener[FieldInfo]` 在实例化时报编译错误，因为 `onEvent` 的形参类型为 `&const FieldInfo`。

**实现与调用**

[主定义](#iface-polymorphism)须满足全部直接或间接引入的接口方法。逐项按 [`iface-disambig`](#iface-disambig) 确定要兑现的声明。实现方法须为非泛型运行期实例方法。签名匹配、协变返回、`#[override]` 和覆写时的默认实参见 [`class-inherit-vdispatch`](#class-inherit-vdispatch)。

- **显式接口实现**。在 [`InstanceMethodName`](../Ink-grammar-Rules.bnf) 中限定接口，如 `func A.f(&self) -> i32` 或 `func M.I[T].f(&self) -> i32`。宿主须为实现类型的主定义。限定部分展开别名后须为该类型所实现的具体接口，以末段方法名和签名匹配该接口直接声明的唯一方法。违反上述要求（如写在 `extend` 中）报编译错误。依赖项的检查时机见 [`gen-two-phase`](07-generics.md#gen-two-phase)。
- 显式实现优先于普通方法。对[须共用实现的所有来源](#iface-disambig)，一次显式实现绑定整组，重复绑定报编译错误，含从基类继承的显式实现。无论[可见性](01-basic-concepts.md#basic-vis-default)如何，显式实现都不向宿主引入同名普通成员，不参与类方法的覆写，只能通过相应的接口视图分派到它。[类型限定调用](#class-super-dispatch)仍选择接口默认体。
- **普通方法兑现**。对其余要求，使用满足签名的显式 `public` 普通方法，或按下文采用接口默认体。
- **接口调用**。仅兑现无体方法时，具体实现可以声明默认值。默认值不参与接口匹配，只有经具体类型调用普通方法时才可省略相应实参。通过接口视图调用时按静态接口签名传齐实参，判定结果类型和发散性质，按 [`iface-polymorphism`](#iface-polymorphism) 取得有效接口表。若绑定的是类虚方法，按[调用点阶段](#class-inherit-vdispatch)选择方法体。编译期对实际选中的方法体应用 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 的执行限制。

**接口默认方法**

- 默认方法仅在接口定义点检查一次，泛型接口在实例化点检查。`self` 的静态类型依接收者为 `&CurrentIface` 或 `&const CurrentIface`，操作范围见 [`iface-polymorphism`](#iface-polymorphism)。禁止将 `typeof(self)` 用作具体值类型。
- `super` 的使用范围见 [`class-super-dispatch`](#class-super-dispatch)。`self` 的捕获限制见 [`closure-capture-value`](04-calls-and-lifecycle.md#closure-capture-value) 和 [`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref)。
- 采用的默认方法成为 `public` 非虚实例方法。适配桩按 [`iface-polymorphism`](#iface-polymorphism) 建立当前接口视图，再进入默认体。与同名字段、签名冲突的私有方法或其他不兼容成员相遇时报错。
- 类的普通方法仅替换接口默认体时，默认仍为非虚方法。若还要允许派生类覆写，写 `#[virtual, override]`。

### iface-disambig

**接口方法的来源、共享实现与调用消歧** `[DONE]`

**声明身份**。每个具体接口直接声明的方法各有自己的身份。不同接口的同签名声明即使指向同一个方法体也分别保留。菱形继承的多条路径到达同一声明时只计一次。方法清单和槽位分别见 [`meta-reflect-members`](10-reflection.md#meta-reflect-members) 和 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)。

**查找与兑现**

1. 按 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 可区分的同名方法照常重载。子接口可对同签名的父方法重新声明一个统一方法。该声明在子接口上参与查找，取代它所覆盖的父声明。
2. 继承后仍可见的各来源分别参与[候选筛选](04-calls-and-lifecycle.md#call-overload-viable)和[重载决胜](04-calls-and-lifecycle.md#call-overload-tiebreak)。例如，两个无关父接口声明的同签名抽象方法会在调用处产生歧义，即使具体对象共享一个实现也一样。可通过相应的父接口视图选择。
3. **实现的唯一性**。同一接口方法在一个实现类型中只能有一个目标。子接口的统一声明和它覆盖的全部父声明须共用一个实现。多条路径上的声明覆盖了同一个祖先方法时也须共用，不能分别绑定到两个方法体。其余独立来源可[分别显式实现或共享普通方法](#iface-class-ref-self)。
4. 统一声明和共享实现须逐一满足各来源的[签名和返回类型](#class-inherit-vdispatch)及[发散约束](05-expressions-and-flow.md#flow-noreturn)，否则在检查主定义时报错。例如 `IA.f`、`IB.f` 分别返回 `*Base`、`*Derived` 时，共享方法可返回 `*Derived`，只返回 `*Base` 则不满足 `IB.f`。返回 `string` 和 `i32` 或仅非 `self` 形参传递方式不同的要求无法用一个方法满足，见 [`basic-overload-excluded`](01-basic-concepts.md#basic-overload-excluded)。

**默认方法与继承**

- 子接口为父接口方法提供的新默认体支配被覆写的默认体。重新声明为无体方法会取消被覆盖的默认体（重新抽象），要求下游提供实现。覆写标注见 [`class-inherit-vdispatch`](#class-inherit-vdispatch)。
- 对同一来源经多条路径继承的默认体，采用唯一最具体的实现。互不支配的不同默认体、未受支配的重新抽象与保留默认体并存、无关接口分别提供抽象声明和同签名默认体时，须在主定义中消歧。子接口可提供新默认体或重新抽象。实现类型按上文的实现唯一性要求消歧，方法体可用 [`ILogger.tag(self)`](#class-super-dispatch) 委派。
- 对 `Derived : Base, Iface`，基类或祖先类已声明且符合要求的普通方法优先于接口默认体。只有该方法为未标 `#[final]` 的虚方法时，派生类才能覆写它。基类仅采纳的接口默认体与新接口的默认体一同参与上项判定。

```ink
interface A { func f(&self) -> i32; }
interface B { func f(&self) -> i32; }
interface C : A, B {}
interface Unified : A, B { func f(&self) -> i32; }

struct Shared : C {
    public func f(&self) -> i32 { return 1; }
}

struct Split : C {
    func A.f(&self) -> i32 { return 1; }
    func B.f(&self) -> i32 { return 2; }
}

func readBoth(c: &C) -> i32 {
    const a: &A = c;
    const b: &B = c;
    // _ = c.f();               // 两个来源，调用歧义
    return a.f() + b.f();       // 传入 Shared 得 2，传入 Split 得 3
}

func direct(s: &Shared, t: &Split) -> i32 {
    // _ = t.f();               // Split 没有普通成员 f
    // _ = A.f(t);              // A.f 没有默认体
    return s.f();
}

func unified(x: &Unified) -> i32 {
    return x.f();               // 命中 Unified 自己声明的 f
}
```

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

public class WidgetLogger : ILogger {
    #[override]
    public func tag(&const self) -> string { return "widget"; } // 替换 ILogger.tag，漏标报错。WidgetLogger.tag 非虚
    public func write(&self, msg: string = "") -> void {}       // 仅兑现无体方法，标注 #[override] 报错
}

public interface ITrace : ILogger {
    #[override]
    func tag(&const self) -> string { return "trace"; }
}

public interface IRequired : ILogger {
    func tag(&const self) -> string;                    // 重新抽象
}

public struct Telemetry : ILogger, IMetrics {
    #[override]
    public func tag(&const self) -> string { return "telemetry"; } // 显式覆写解决两个默认体的冲突
    public func write(&self, msg: string) -> void {}               // OK: 满足 ILogger.write
    public func write(&const self, code: i32) -> void {}           // OK: 与上方 write 重载共存，满足 IMetrics.write
}

// interface BadCombo : IRequired, IBad { func tag(&const self) -> i32; } // 统一声明的返回类型不满足 IRequired.tag
```

---

## 4. 扩展声明（`extend`）

### extend-template-params

**`extend` 目标边界、模板参数唯一推导与默认值限制** `[DONE]`

调用点不能用 `[...]` 显式传入 `extend` 自身的模板实参。调用 `x.helper(...)` 时，这些实参只能从接收者的静态类型 `S` 反推。所有 `extend` 声明在模板定义或模块登记时检查以下约束，违反任一项立即报编译错误。

- `extend` 的 `TemplateHeader` 禁止声明默认模板参数，如 `template[T: type = i32] extend ...`。
- **规范化目标**。展开 [`using`](02-types-and-conversions.md#type-alias-using) 别名，补齐目标类型的默认模板实参，折叠不依赖当前模板参数的常量。
  - 顶层目标禁止 `void`、引用、裸接口、接口指针和裸模板参数。引用可出现在元组或函数签名内部。函数类型按 [`ffi-abi`](09-layout-and-ffi.md#ffi-abi) 的类型身份匹配。FFI 不透明类型的值目标 `extend Name` 与指针目标 `extend *Name`、`extend *const Name` 的限制见 [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol)。
  - 泛型指针扩展 `extend *T` 与 `extend *const T` 只匹配单槽原生指针，含指向不透明类型的指针。
  - 目标结构只允许具体类型与常量、模板参数及可唯一反推的构造器（名义类型及其嵌套类型、数组、切片、元组、`Code`、指针、函数类型和内部引用）。每个平铺列表最多一个单参数包展开项。
  - 禁止 `array[i32, N + 1]`、`T.Item`、`Ts...[0]` 等依赖当前模板参数的计算。需要算术条件时引入独立参数并在 `where` 中检查。
- **模板参数推导**。规范化 `TargetType` 后，须能从其结构唯一反推出 `extend` 的每个模板参数。
  - 参数须在包展开之外的刚性位置至少出现一次。参数包本身也可按包展开模式出现。
  - 仅在 `where (...)`、方法体或被透明 `using` 丢弃的位置出现的参数不满足要求。非包参数也不能只出现在包展开内部，如 `template[T: type, Us: type...] extend tuple[Pair[T, Us]...]` 中的 `T`。
  - 仅供单个方法使用的额外模板参数须声明在该方法的 `TemplateHeader` 上。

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

**扩展成员的可见性与冲突** `[DONE]`

`extend` 可添加静态或实例方法、`using` 别名和 [`static comptime const` 常量](08-comptime-and-metaprog.md#ct-var-scope)。禁止添加实例字段、运行期静态字段和嵌套类型。生命周期协议的声明位置见 [`init-syntax-scope`](04-calls-and-lifecycle.md#init-syntax-scope)、[`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate) 和 [`mem-copy-protocol`](03-memory-and-ownership.md#mem-copy-protocol)，其他协议见 [`op-protocol-table`](05-expressions-and-flow.md#op-protocol-table)。

**模块内的可见性与导入**

模块自身声明的扩展遵循 [`basic-vis-default`](01-basic-concepts.md#basic-vis-default)。`import M;`、`import M as Alias;` 和 `from M import *;` 激活 `M` 自身的全部公开扩展。扩展不会随间接导入传递。`std.core` 核心扩展的引入见 [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin)。

`from M import Name;` 和 `from . import Name;` 按 [`basic-module-path`](01-basic-concepts.md#basic-module-path) 解析 `Name`。使用 `as` 别名不改变下表的结果。

| `Name` 解析为 | 扩展激活结果 |
| --- | --- |
| 子模块 | 激活该子模块自身的全部公开扩展 |
| 具名声明或重载集 | 不激活声明所属模块的扩展 |

**扩展成员查找**

- **接收者目标匹配边界**：
  - `extend Target` 按接收者剥离顶层引用（`&T` / `&const T`）后的静态类型精确匹配目标（不做 `array -> slice` 或 `mut_slice -> slice` 等隐式转换来激活 `extend`）；
  - 对类，从接收者或限定类向基类逐层检查扩展，含实例及静态方法、`using` 和 `static comptime const`。遇到存在可行方法或同名非方法成员的第一层即停止，仅在该层内决议。
  - 针对单槽原生指针的 `extend *T` / `extend *const T` 名称级优先级遵循 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)。
- **泛型模板内的 `extend` 可见性（定义点闭合原则）**：
  - 泛型函数、类型与方法实例化时，成员和协议查找仅考虑主定义、基类、模板定义模块可见的扩展（含其直接导入）和 Prelude。调用点额外导入的扩展不参与查找。单态化键见 [`gen-packs-and-value-params`](07-generics.md#gen-packs-and-value-params)。
- 扩展不改变布局、虚表和接口实现集。方法分派见 [`class-dispatch-static`](#class-dispatch-static)。

**扩展成员的登记与冲突**

- 定义时检查当前模块可见的主定义和继承成员。扩展方法与已有方法[签名冲突](01-basic-concepts.md#basic-overload-dims)，或与实例字段、嵌套类型、别名或静态数据成员重名时，立即报错。
- 同一模块内，按[规范化后的目标](#extend-template-params)检查扩展之间的冲突。目标不等价的具体扩展和泛型扩展可共存。目标等价时按成员检查。
  - 方法按 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 登记。泛型 `extend` 提供签名冲突的方法时，其扩展模板也适用该规则的模板登记条件。
  - `using` 别名和 `static comptime const` 不得与其他扩展成员重名。即使 `where` 条件互斥，也在登记时报重复定义。

**使用点查找**

- 方法调用按 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable) 和 [`call-overload-tiebreak`](04-calls-and-lifecycle.md#call-overload-tiebreak) 决议。
- 查找别名和静态常量时优先使用主定义。需要查找扩展时，对已登记的同名候选按 [`gen-two-phase`](07-generics.md#gen-two-phase) 筛选。同一查找层级仍有多个候选时报歧义。
- 跨模块扩展在使用点检查歧义，冲突时列出模块名。

例如，以下两个扩展的目标等价。`Box[i32].Wide` 为 `i64`，`Box[bool].Item` 为 `bool`。若将第二个条件改为 `where (true)`，`Box[i32]` 同时拥有 `Wide` 和 `Item`。

```ink
template[T: type] struct Box {}

template[T: type] where (T == i32)
extend Box[T] {
    public using Wide = i64;
    public static comptime const Bits: i32 = 32;
}

template[U: type] where (U != i32)
extend Box[U] {
    public using Item = U;
    // public using Wide = U;                       // 登记时报错，与第一个扩展的 Wide 重名
    // public static comptime const Bits: i32 = 64; // 登记时报错，与第一个扩展的 Bits 重名
}
```
