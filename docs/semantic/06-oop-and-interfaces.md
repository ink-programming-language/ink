# 06. 面向对象、值类型、封闭式运行期 `interface` 与 `extend` `[DONE]`

本册规定类继承、接口实现与方法分派。值类型的布局见 [`value-no-inherit`](#value-no-inherit)，扩展方法的查找见 [`extend-methods`](#extend-methods)。

- **前置参考**：[02-types-and-conversions.md](02-types-and-conversions.md)（多态隐式转换与 `dynCast` / `checkCast`）、[03-memory-and-ownership.md](03-memory-and-ownership.md)（RAII 值/内联内存模型、`new` / `delete` 与 `unmanaged`）、[07-generics.md](07-generics.md)（两阶段模板检查、`where` 布尔谓词与参数包）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`TopLevelTypeDecl`、`StructDeclCore`、`ClassDeclCore`、`EnumDeclCore`、`UnionDeclCore`、`InterfaceDeclCore`、`InterfaceFuncDecl`、`ExtendDecl`、`BaseClause`、`BaseItem`、`ComptimeBaseIf`、`SuperExpr`）

---

## 1. `class` 继承与虚分派

### class-inherit-vdispatch

**单基类继承、默认虚分派与 `#[override]` / `#[final]`** `[DONE]`

- `class` 的 `BaseClause` 展开后至多有一个基类，其余项必须是运行期接口。禁止重复列出基类、继承值类型、构成继承环。条件展开和接口去重见 [`iface-polymorphism`](#iface-polymorphism)，可见性一致性见 [`basic-vis-consistency`](01-basic-concepts.md#basic-vis-consistency)。
- 类主定义中的普通实例方法同时满足以下条件时采用虚分派：显式 `public`、非泛型、非 `comptime`、接收者为 `&self` 或 `&const self`。同模块也须显式写 `public`。静态派发的例外见 [`class-dispatch-static`](#class-dispatch-static)。
- 派生类继承基类已实现的全部接口、相应的存在类型转换和虚方法（含接口默认体）。继承的虚方法仍受 `#[final]` 限制。
- **成员继承与跨层重载**：
  - 将继承链上同名可见方法合入同一重载集。按 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 可区分的重载共存，派生类覆写与原虚方法合并为单个候选。
  - 按派生类定义模块判断可见性。可见的同名成员仅可合法重载或覆写，`static` 与实例方法的冲突见 [`basic-overload-excluded`](01-basic-concepts.md#basic-overload-excluded)。跨模块不可见的基类私有成员不参与冲突检查。即使在基类定义模块，经 `Derived` 访问同名成员仍得到派生类成员。要访问基类私有成员，须在有权限的模块显式使用 `&Base` 或 `Base.method(d)` 等基类视角。
  - 与可见的非虚实例方法签名冲突时报错。`__cast__` 允许逐层回退，见 [`conv-cast`](02-types-and-conversions.md#conv-cast)。
  - 可见的基类静态方法、静态字段、嵌套类型和 `using` 别名可经 `Derived.member` 访问。`__cast_from__` 仅归声明类型所有。
  - 虚析构见 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)，按值 `self` 见 [`call-param-class-self`](04-calls-and-lifecycle.md#call-param-class-self)。

**方法覆写与签名匹配**

在 [`attr-model`](08-comptime-and-metaprog.md#attr-model) 允许的目标中，带体声明替换基类虚方法或接口默认体时，必须标注 `#[override]`。其余声明禁止标注。漏标、未命中或签名不兼容均报编译错误。

- `class`、`struct`、`enum`、`union` 主定义直接替换接口默认体、子接口替换父接口默认体、提供新实现解决[默认方法冲突](#iface-disambig)，均属覆写。沿用已有实现时无需另写声明。
- 仅兑现无体方法、子接口将默认方法重新声明为无体方法（重新抽象）、新增独立重载，均不构成覆写。已被重新抽象取消的默认体不再计入下游的已有实现。
- 类虚方法上的 `#[final]` 禁止继续覆写，可与 `#[override]` 合写为 `#[override, final]`。类上的 `#[final]` 禁止派生。
- **签名匹配**。覆写、接口兑现和接口方法合并均要求方法名、接收者修饰符、非 `self` 形参个数、静态类型（含传递方式）和命名标签逐项相同。类虚方法覆写须保持 `public`。接口成员的可见性见 [`basic-vis-inherited`](01-basic-concepts.md#basic-vis-inherited)，发散约束见 [`flow-noreturn`](05-expressions-and-flow.md#flow-noreturn)。
- **命名标签**。同一位置须双方都无标签或双方都有相同标签。`_` 与 `_` 匹配，与具名形参不匹配，不继承标签。若仅将具名形参换为 `_` 或反向替换，既不匹配也不能构成重载，报编译错误。独立重载按 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 和 [`basic-overload-excluded`](01-basic-concepts.md#basic-overload-excluded) 判定。
- **返回类型**。默认要求相同。若 `D` 严格派生自 `B`，可将返回类型中的 `B` 替换为 `D`。外层形式仅限 `*`、`*const`、`&`、`&const`、`?*`、`?*const`，替换前后须相同。接口实现沿用此规则。例如允许 `*B → *D`，禁止 `*const B → *D`、`??*B → ??*D` 和 `*Interface → *D`。
- **默认实参**。覆写声明禁止写默认值。覆写基类虚方法时，无论经基类还是派生类调用，均沿用首次引入该虚方法的声明上的默认实参，求值见 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable)。仅兑现无体方法时见 [`iface-class-ref-self`](#iface-class-ref-self)。

```ink
class Base {
    public func f(&const self, x: i32 = 10) -> void {}
    public func accept(&const self, _: i32) -> void {}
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
    public func accept(&const self, _: i32) -> void {}   // 仅接受位置实参

    #[override]
    public func inc(&self, v: &i32) -> void { v += 2; }   // OK: 接收者与形参签名逐项一致

    #[override]
    public func clone(&const self) -> *Derived { return new Derived(); } // OK: 单继承原生指针协变返回
}

class BadLabels : Base {
    // #[override] public func f(&const self, _: i32) -> void {}      // 编译错误，缺少标签 x
    // public func accept(&const self, x: i32) -> void {}             // 编译错误，不能仅靠增加标签重载
}
```

### class-dispatch-static

**静态派发边界** `[DONE]`

- `private` 方法、`static` 方法、`__init__`、`__copy__`、按值 `self` 的方法、泛型或 `comptime` 实例方法以及 [`extend`](#extend-methods) 方法均静态派发，不进入类虚表。属性目标见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)，`__deinit__` 的隐式虚分派见 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)。
- `super.f(...)` 和 `Type.f(receiver, ...)` 的静态直接调用见 [`class-super-dispatch`](#class-super-dispatch)。

### class-super-dispatch

**`super` 成员访问与类型限定静态实例方法调用（非虚静态分派）** `[DONE]`

[主文法](../Ink-grammar-Rules.bnf) 的 `SuperExpr` 只允许 `super.member`（含 `super.$#(name)`）与基类构造调用 `super(...)`。后者见 [`init-definite`](04-calls-and-lifecycle.md#init-definite)。`super` 本身不能作为值、赋值目标、地址或类型测试、转换的操作数。

**允许使用 `super.member` 的位置**

- 仅限有直接基类的 `class` 主定义的实例方法及其 `defer`，含构造器、析构器、泛型和 `comptime` 方法。依赖模板参数的 `BaseClause` 在实例化后判定。
- 内部 `lambda` 必须显式捕获 `self`。引用捕获见 [`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref)，可拷贝的 `#[final] class` 还可用 [`[self]`](04-calls-and-lifecycle.md#closure-capture-value)。以捕获的 `self` 为接收者，查找起点不变。
- 局部函数、嵌套类型的方法不得引用外层 `super`。`static` 方法、`extend` 与接口默认体中也禁止使用。

**静态查找与调用**

- `super.member` 从直接基类沿继承链查找可见实例字段或方法，含继承的接口默认体与各级可见实例扩展。禁止访问 `static` 成员。字段遵循 [`basic-vis-default`](01-basic-concepts.md#basic-vis-default) 和 [`place-const-ref-view`](03-memory-and-ownership.md#place-const-ref-view)。
- `Type.method(receiver, args...)` 从 `Type` 开始查找，支持内置类型、具体类型、可唯一推导的泛型名（[`gen-deduction`](07-generics.md#gen-deduction)）、接口和动态成员名。仅允许直接调用，若需回调可用 `lambda` 包装。
- [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable) 规定主定义和扩展的查找顺序。静态候选将全部实参绑定到普通形参。实例候选须以首个位置实参绑定 `self`，满足其类型与可变性要求，不自动解引用原生指针或 `__deref__` 对象。
- 类限定调用接受该类及其派生类。`Iface.method(receiver, ...)` 接受实现该接口的具体类型、该接口或子接口的引用。仅能调用该接口或父接口中已确定的默认体，禁止调用抽象方法、被重新抽象的方法和未消歧的冲突方法，见 [`iface-disambig`](#iface-disambig)。
- 两种调用均按查找起点静态选定实现，忽略更深派生类的覆写和新增重载。虚方法默认实参按 [`class-inherit-vdispatch`](#class-inherit-vdispatch) 继承，其他默认值取自所选声明。进入方法体后，`self.g()` 仍按当前动态类型分派。
- 禁止以这两种形式调用 `__init__`、`__deinit__`，动态成员名亦同。`super.__copy__()` 只允许出现在派生类自身的 `__copy__` 内。对非 `#[final] class`，`Type.__copy__(obj)` 只接受静态精确为 `Type` 的按值对象，防切片规则见 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy)。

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

`struct`、`enum`、`union` 不支持类型继承，`BaseClause` 只接受运行期接口。对象本身没有隐藏的 `vptr`。实现接口时，虚表指针保存在[接口视图](#iface-polymorphism)中，不改变对象的布局、`unmanaged` 和 FFI 安全资格。后两项分别见 [`mem-unmanaged-def`](03-memory-and-ownership.md#mem-unmanaged-def) 和 [`layout-repr-c`](09-layout-and-ffi.md#layout-repr-c)。

---

## 3. 封闭式运行期 `interface`、存在类型与多接口合并

### iface-polymorphism

**封闭式运行期 `interface`、双槽存在类型（`&Interface` / `*Interface`）与虚表绑定** `[DONE]`

**接口声明与实现**

- 只有 `struct`、`class`、`enum`、`union` 可在主定义的 `BaseClause` 中声明实现。内置类型和 FFI 不透明类型不能实现接口。每个已实例化的泛型接口是独立类型，如 `IListener[MouseEvent]` 与 `IListener[KeyEvent]`。
- `ComptimeBaseIf` 的条件须为编译期 `bool`。命中分支贡献 `BaseType` 或 `${ BaseItem, ... }` 经[片段拼接](08-comptime-and-metaprog.md#meta-quote-splice)和[参数包展开](07-generics.md#gen-packs-and-value-params)得到的各项。未命中分支按 [`gen-two-phase`](07-generics.md#gen-two-phase) 跳过名称解析和语义检查。无命中且无 `else` 时贡献零项，展开后列表为空等价于省略 `BaseClause`。
- 接口去重适用于所有展开后的 `BaseClause`，包括 `interface` 的父接口列表。同一列表直接重复列出同一具体接口时报编译错误。仅在泛型实例化后才相同的项合并，例如 `IListener[A]` 与 `IListener[B]` 在 `A == B` 时合并。
- 允许显式列出经基类或其他接口继承的接口。无论经多少条路径到达，同一具体接口只需实现一次，不因路径重复而增加方法槽。不同接口的方法合并见 [`iface-disambig`](#iface-disambig)。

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

接口没有统一的按值尺寸。禁止将裸接口用作变量、字段、按值形参或返回类型、`new` 目标、数组、切片、元组或可空类型的元素。接口可作类型实参，实例化后逐处检查，例如 `UniquePtr[I]` 内的 `?*I` 合法，`var tmp: I;` 报错。转发形参 `forward x: I` 的引用绑定见 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward)。

构造接口视图不分配堆内存。接口引用和指针的双槽布局见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)，转换见 [`conv-implicit-polymorphic`](02-types-and-conversions.md#conv-implicit-polymorphic)。

- `&I`、`&const I` 非空且不可重绑定。前者及 `*I` 的解引用结果为 `MutablePlace`，后者及 `*const I` 的解引用结果为 `ConstPlace`。只读接收者仅能调用 `&const self` 方法。直接初始化局部只读引用的寿命见 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)。
- 这些地点只能用于接口方法调用（含运算符、`__call__` 和接口限定调用）、可变地点显式析构、取址、`is` / `!is`、`runtimeTypeOf` / `runtimeSizeOf` / `runtimeAlignOf`、`typeof`、`forward`、引用捕获以及绑定本接口或父接口引用。禁止按值拷贝、整体赋值或 `move`。
- `*I`、`*const I` 非空，可空形式为 `?*I`、`?*const I`。可写指针变量可重新绑定。`p.method(...)` 与 `p?.method(...)` 单层自动解引用。接口指针无内置成员，禁止对其声明 `extend`，也不支持 `ptrCast`、`fromAddr`、指针步进、FFI 或 `union` 字段。地址查询用 `ptrAddr`、`ptrData`，判等见 [`op-builtin-eq-string`](05-expressions-and-flow.md#op-builtin-eq-string)。
- 接口指针的释放条件和行为见 [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete)。仅析构而不释放内存时，对可变引用写 `d.__deinit__()`，对非空可变指针写 `(*p).__deinit__()`，见 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)。

**接口视图与当前虚表**

每个实现类型 `T` 为接口 `I` 提供静态只读表 `(T, I)`。空指针转换得到 `{0, 0}`，不读取对象。非空视图的 `vtable_ptr` 指向建立视图时的接口表，供识别实现种类和接口。使用视图时按以下规则确定有效表。

1. 对 `struct`、`enum`、`union`，直接使用 `vtable_ptr` 指向的表。
2. 对 `class`，建立视图以及每次方法分派、运行期反射、类型测试、转型、析构和释放时，均经 `data_ptr->vptr->iface_table_ptr` 查找当前就绪层级的 `(CurrentClass, I)`。旧视图及其副本与此刻新建的视图使用同一有效表。类型限定调用仍按 [`class-super-dispatch`](#class-super-dispatch) 选择方法体。
3. `vptr` 的提升和回退分别见 [`init-definite`](04-calls-and-lifecycle.md#init-definite) 和 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)。若当前层级已不实现 `I`，旧视图失效。继续使用失效视图在运行期属 UB，在 `comptime` 中报编译错误。
4. 父接口转换使用有效表中的 `parent_vtables`，类型测试和动态转型分别见 [`op-type-test-is`](05-expressions-and-flow.md#op-type-test-is) 和 [`conv-dyncast`](02-types-and-conversions.md#conv-dyncast)。

例如 `Base : I` 在构造器就绪后保存 `&self` 到 `saved: ?*I`，`Derived : Base` 覆写了 `tag`。经 `saved?.tag()` 调用，派生层就绪前命中 `Base.tag`，就绪后命中 `Derived.tag`，析构回退到基类后又命中 `Base.tag`。若另一个接口仅由 `Derived` 实现，其视图在回退时失效。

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

**接口声明**

- `InterfaceMember` 展开后只允许运行期实例方法。接收者必须是 `&self` 或 `&const self`，其他形参不能有默认值。声明级 [`comptime` 块](08-comptime-and-metaprog.md#ct-eval-forms)仅执行检查，不生成方法。
- [`Self`](01-basic-concepts.md#basic-contextual-self) 在接口中不可用。父接口、非接收者形参和返回类型不能依赖具体实现类型，包括通过 `typeof(self)` 间接引入依赖。
- 展开后的父类型只能是具体接口，继承图不得有环。需要关联类型或结构化约束时使用 [`where` 谓词](07-generics.md#gen-two-phase)。

**实现与调用**

- [主定义](#iface-polymorphism)须满足全部传递继承的接口方法。实现方法必须是显式 `public` 的非泛型运行期实例方法。满足签名的基类具体虚方法也可兑现派生类新增的接口。
- `#[override]`、签名匹配、协变返回和覆写时的默认实参见 [`class-inherit-vdispatch`](#class-inherit-vdispatch)，接收者绑定见 [`call-param-class-self`](04-calls-and-lifecycle.md#call-param-class-self)。
- 仅兑现无体方法时，具体实现可按普通形参规则声明默认值。默认值不参与接口匹配。通过接口视图调用时按接口签名传齐实参。通过具体类型调用时才可省略有默认值的形参。

**接口默认方法**

- 默认方法仅在接口定义点检查一次，泛型接口在实例化点检查。`self` 的静态类型依接收者为 `&CurrentIface` 或 `&const CurrentIface`，操作范围见 [`iface-polymorphism`](#iface-polymorphism)。禁止按值捕获 `self`，使用 `super`、独立 `Self` 或将 `typeof(self)` 用作具体值类型。
- `class` 继承的默认方法成为可覆写的 `public` 虚方法。适配桩按 [`iface-polymorphism`](#iface-polymorphism) 建立当前接口视图，再进入默认体。保留默认体来源供 [`iface-disambig`](#iface-disambig) 判定冲突。
- `struct`、`enum`、`union` 继承的默认方法为 `public` 非虚实例方法，使用 `(T, CurrentIface)` 静态表。与同名字段、签名冲突的私有方法或其他不兼容成员相遇时报错。

### iface-disambig

**多接口继承与实现的同名方法合并、菱形默认冲突与不兼容签名诊断** `[DONE]`

子接口继承父接口、复合类型主定义实现接口时，按以下规则合并方法集合。显式声明的覆写判定见 [`class-inherit-vdispatch`](#class-inherit-vdispatch)。

1. **同签名合并**。按 [`class-inherit-vdispatch`](#class-inherit-vdispatch) 匹配签名并检查返回类型，合并后取最具体的返回类型。例如 `IA.f` 返回 `*Base`、`IB.f` 返回 `*Derived`，合并后要求 `*Derived`。任一来源标注 `#[noreturn]` 时合并签名也要求该属性。一份满足合并要求的 `public` 实现即可兑现全部来源。
2. **合法重载**。按 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 可区分的同名方法在子接口与实现类型中共存，各有独立接口槽位。
3. **默认方法支配、重新抽象、菱形冲突与基类优先**：
   - **子接口覆写与重新抽象**：若子接口 `IB : IA` 对父接口 `IA` 的默认方法提供了新默认实现体，则 `IB` 的默认实现**支配（覆盖）** `IA` 的默认实现；若 `IB` 将其重新声明为无体抽象方法 `;`，则取消对 `IA` 默认实现的继承，要求下游实现类型显式实现；
   - 若所有默认体来自同一祖先，或唯一的最具体默认体支配其余来源，采用该实现。以下情形必须显式消歧：互不支配的不同默认体、未受支配的重新抽象与保留默认体并存、无关接口分别提供抽象声明和同签名默认体。
   - 子接口消歧可提供新默认体或重新抽象。实现类型须提供 `public` 实现，可经 [`ILogger.tag(self)`](#class-super-dispatch) 等方式委派。
   - 对 `Derived : Base, Iface`，基类或祖先类显式声明且满足接口签名及 `#[noreturn]` 约束的 `public` 具体虚方法优先于接口默认体。派生类可在允许覆写时以 `#[override]` 委派给接口。
   - 若基类仅继承其他接口的默认体，则该默认体与新接口一同参与上述判定。冲突时派生类须显式消歧。
4. **不兼容签名**。不能按以上规则合并或重载时，在子接口或实现类型主定义处报错。例如返回类型不同且不能协变精化（`string` 与 `i32`），或只有非 `self` 形参的传递方式不同，见 [`basic-overload-excluded`](01-basic-concepts.md#basic-overload-excluded)。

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
    public func tag(&const self) -> string { return "widget"; } // 直接替换 ILogger.tag，漏标报错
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

// struct BadCombo : ILogger, IBad {}                    // Error: iface-disambig（tag 返回类型 string vs i32 冲突）
```

---

## 4. 扩展声明（`extend`）

### extend-template-params

**`extend` 目标边界、模板参数唯一推导与默认值限制** `[DONE]`

`extend` 声明不存在调用点显式传入 `[...]` 模板实参的语法（调用 `x.helper(...)` 时只能从接收者静态类型 `S` 反推 `extend` 自身的模板参数）。所有 `extend TargetType { ... }` 均须在**模板定义点 / 模块登记阶段**满足以下约束（违者立即报编译错误）：

- **禁止默认模板参数**：`extend` 的 `TemplateHeader` **禁止**为任何模板参数声明默认值（如 `template[T: type = i32] extend ...`）。
- **规范化目标**。展开 [`using`](02-types-and-conversions.md#type-alias-using) 别名，补齐目标类型的默认模板实参，折叠不依赖当前模板参数的常量。
  - 顶层目标禁止 `void`、引用、裸接口、接口指针和裸模板参数。引用可出现在元组或函数签名内部。函数类型按 ABI 及有无 C 变参区分。FFI 不透明类型的值目标 `extend Name` 与指针目标 `extend *Name`、`extend *const Name` 的限制见 [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol)。
  - 泛型指针扩展 `extend *T` 与 `extend *const T` 只匹配单槽原生指针（含指向不透明类型的指针），不匹配[接口指针](#iface-polymorphism)。
  - 目标结构只允许具体类型与常量、模板参数及可唯一反推的构造器（名义类型及其嵌套类型、数组、切片、元组、`Code`、指针、可空类型、函数类型和内部引用）。每个平铺列表最多一个单参数包展开项。
  - 禁止 `array[i32, N + 1]`、`T.Item`、`Ts...[0]` 等依赖当前模板参数的计算。需要算术条件时引入独立参数并在 `where` 中检查。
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

- `extend` 可添加静态或实例方法、`using` 别名和 `static comptime const` 常量。默认可见性见 [`basic-vis-default`](01-basic-concepts.md#basic-vis-default)。禁止添加实例字段、运行期静态字段、嵌套类型、`__init__`、`__deinit__` 和 `__copy__`。其他协议的声明位置见 [`op-protocol-table`](05-expressions-and-flow.md#op-protocol-table)。
- **模块级可见域、导入粒度与非传递性**：
  1. **定义模块内部**：声明 `extend` 的模块自身可见其中的全部成员（含 `private` 成员）；
  2. `import M;`、`import M as Alias;` 和 `from M import *;` 激活模块 `M` 自身的全部公开扩展，不传递激活间接导入。通过 [`from parent import M;`](01-basic-concepts.md#basic-module-path) 或 `from . import M;` 导入子模块（含别名）也适用。`std.core` 核心扩展随 [Prelude](01-basic-concepts.md#basic-prelude-builtin) 可见。
  3. **精准符号导入不激活 `extend`**：`from M import Sym;` 仅导入模块 `M` 内的具名声明符号 `Sym`，**不**激活模块 `M` 的 `extend` 块。
- **接收者目标匹配边界**：
  - `extend Target` 按接收者剥离顶层引用（`&T` / `&const T`）后的静态类型精确匹配目标（不做 `array -> slice`、`mut_slice -> slice` 或 `T -> ?T` 等隐式转换来激活 `extend`）；
  - 对类，从接收者或限定类向基类逐层检查扩展，含实例及静态方法、`using` 和 `static comptime const`。遇到存在可行方法或同名非方法成员的第一层即停止，仅在该层内决议。
  - 针对单槽原生指针的 `extend *T` / `extend *const T` 名称级优先级遵循 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)。
- **泛型模板内的 `extend` 可见性（定义点闭合原则）**：
  - 泛型函数、类型与方法实例化时，成员和协议查找仅考虑主定义、基类、模板定义模块可见的扩展（含其直接导入）和 Prelude。调用点额外导入的扩展不参与查找。单态化键见 [`gen-packs-and-value-params`](07-generics.md#gen-packs-and-value-params)。
- 扩展方法按 [`class-dispatch-static`](#class-dispatch-static) 静态派发。扩展不改变布局、虚表和接口实现集。

**扩展冲突**

1. 定义时检查当前模块可见的主定义和继承成员。扩展方法与已有方法[签名冲突](01-basic-concepts.md#basic-overload-dims)，或与实例字段、嵌套类型、别名或静态数据成员重名时，立即报错。
2. 同一模块内，目标等价的扩展使用[模板重载登记条件](01-basic-concepts.md#basic-overload-dims)。目标不等价的具体扩展和泛型扩展可共存。
3. 调用时按 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable) 和 [`call-overload-tiebreak`](04-calls-and-lifecycle.md#call-overload-tiebreak) 选择方法。别名和静态常量同样优先使用主定义。跨模块扩展在使用点检查歧义，冲突时列出模块名。
