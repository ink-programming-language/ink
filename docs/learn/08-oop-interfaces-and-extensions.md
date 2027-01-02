# 第 08 章：面向对象、接口多态与类型扩展

**学习目标**：
- 明确 `struct` 与 `class` 的本质区别，知道何时选择哪种抽象。
- 掌握 `class` 单继承、显式 `#[virtual]` / `#[override]` / `#[final]`、两阶段构造中的 `super(...)` 与析构虚表回退。
- 理解引用/指针多态与按值对象切片，掌握 `is` / `!is`、`dynCast` 与 `checkCast`。
- 掌握零布局开销的封闭运行期 `interface`、隐式与显式实现、多接口冲突消歧与存在视图（`&I` / `*I`）。
- 熟练运用 `extend` 为已有类型（含内置与泛型类型）扩展方法，理解导入激活与分层查找规则。

**前置知识**：[第 07 章：闭包（Lambda）与运算符重载协议](07-closures-and-operators.md)。

---

## 8.1 `struct` vs `class`：该用哪一个？

在 Ink 中，`struct` 和 `class` **都是值存储、无 GC、确定性 RAII 的复合类型**，它们的区别只在于是否需要继承与内置虚表：

| 对比项 | `struct` | `class` |
| --- | --- | --- |
| 类型继承 | **不支持**（仅可实现 `interface`，见 [`value-no-inherit`](../semantic/06-oop-and-interfaces.md#value-no-inherit)） | **单基类继承** + 多接口实现 |
| 内存中的 `vptr` | **无**（零开销，配合 `#[repr("C")]` 可安全过 FFI） | **对象头部必含 `vptr`**（永不 FFI 安全、永不 `unmanaged`） |
| 合成构造器 | 自动合成逐字段构造器 | 仅当全部本级实例字段有默认值，且（若有基类）直接基类有可访问的无参/全默认构造器时，合成无参构造器 |
| 析构器 | 非虚 | **隐式虚析构**（即使 `#[final]` 也非平凡可析构） |
| 按值 `self` 方法 | 允许 | 仅 `#[final]` 类允许，非 `#[final]` 类强制 `&self`/`&const self` |

> [!TIP]
> **默认优先使用 `struct` + `interface` + `extend`**：只有当你确实需要共享基类字段状态与虚方法层次结构时再选用 `class`。

---

## 8.2 `class` 继承、显式虚分派与 `super`

Ink 的 `class` 继承非常克制且防错（详见 [`class-inherit-vdispatch`](../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch)–[`class-super-dispatch`](../semantic/06-oop-and-interfaces.md#class-super-dispatch)）：

- **方法默认非虚**：只有显式标有 **`#[virtual]`** 的 `public`、非泛型、运行期 `&self`/`&const self` 方法才参与动态分派。
- **没有 `#[abstract]` 抽象类**：纯抽象契约一律用 `interface` 表达。
- **`#[override]` 严格精确**：覆写基类虚方法或替换接口默认方法体时**必须**标注 `#[override]`，其他地方**禁止**标注；派生类也不允许静默隐藏基类同名同签名的非虚方法（直接报编译错误）。
- **覆写禁止重新声明默认实参**：默认实参统一由首次引入该虚方法的基类声明决定，杜绝“通过基类指针和派生类指针调用得到不同默认值”的经典 C++ 坑。
- **协变返回类型**：仅在基类到派生类的指针/引用包装（`*`、`*const`、`&`、`&const`）下允许，且替换前后外层包装必须完全一致（既不可放宽也不可收紧 `const`，且不支持 `*Interface` → `*Derived`）。
- **`#[final]`**：标在 `class` 上禁止继承，标在虚方法上禁止继续覆写（可写 `#[override, final]`）。

```ink
from std.io import printlnFmt;

public class Shape {
    public var name: string;

    public func __construct__(&self, name: string) -> void {
        self.name = move(name);
    }

    #[virtual]
    public func area(&const self) -> f64 {
        return 0.0;
    }

    public func __init__(&self) -> void {
        // 注意：阶段 2 __init__ 运行时，派生类字段已就绪且最终 vptr 已安装！
        // 因此这里调用虚方法 self.area() 会动态分派到派生类的实现！
        printlnFmt("Initialized {}: area = {:.2f}", self.name, self.area());
    }
}

#[final]
public class Circle : Shape {
    public var radius: f64;

    public func __construct__(&self, radius: f64) -> void {
        super("Circle");     // 必须作为 __construct__ 的首条可执行语句
        self.radius = radius;
    }

    #[override, final]
    public func area(&const self) -> f64 {
        const baseArea = super.area(); // super.member 静态调用直接基类实现
        return baseArea + 3.14159265 * self.radius * self.radius;
    }
}

func printArea(s: &const Shape) -> void {
    printlnFmt("{} area = {:.2f}", s.name, s.area());
}

func main() -> i32 {
    const c = Circle(2.0);
    printArea(c);            // 隐式向上绑定 &const Shape，零堆分配，虚分派到 Circle.area
    return 0;
}
```

> [!WARNING]
> **析构期的虚表回退**：与 `__init__` 相反，在 `Circle` 析构时，执行完 `Circle.__deinit__` 后，对象的动态类型（`vptr`）会**回退到 `Shape`**，然后析构 `Circle` 的字段，再执行 `Shape.__deinit__`。因此在 `Shape.__deinit__` 中调用虚方法不会再分派到已销毁的 `Circle`。

### 多态、对象切片、`is` 与 `dynCast` / `checkCast`

- **真正的多态通过引用或指针实现**：`&Base`、`&const Base`、`*Base`、`*const Base` 零拷贝保留动态类型。
- **按值上转会切片**：`var b: Base = derivedObj;` 合法（前提是 `Base` 可拷贝），但只拷贝 `Base` 子对象，丢弃派生部分。
- **动态类型测试与向下转型**（[`op-type-test-is`](../semantic/05-expressions-and-flow.md#op-type-test-is)、[`conv-dyncast`](../semantic/02-types-and-conversions.md#conv-dyncast)、[`conv-checkcast`](../semantic/02-types-and-conversions.md#conv-checkcast)）：
  - `s is Circle` 或 `p is *const Circle` 返回 `bool`（不需要标注 `#[reflect]`！）。
  - `dynCast[*const Circle](p)` 安全向下转型，不匹配或 `p == nullptr` 时返回 `nullptr`。
  - `checkCast[*const Circle](p)` 转型失败或为空时触发**确定性运行期陷阱**。
  - 若编译器在静态阶段即可证明不可能成功（例如从 `#[final]` 类转到无关类），`is`、`dynCast` 与 `checkCast` 会直接报**编译错误**。

```ink
func inspect(p: *const Shape) -> void {
    if (const c = dynCast[*const Circle](p); c != nullptr) {
        printlnFmt("It is a Circle with r = {}", c->radius);
    }
}
```

---

## 8.3 封闭运行期 `interface`：零开销多态

Ink 的 [`interface`](../semantic/06-oop-and-interfaces.md#iface-polymorphism) 专为高效运行期多态而设计：
- **只包含运行期实例方法**（无体抽象方法或带体默认方法，接收者须为 `&self` 或 `&const self`）；不包含字段、静态方法、构造器、默认形参值或 `Self`（泛型静态约束改用第 9 章的 `where` 谓词）。
- **值类型零开销实现**：`struct`、`enum`、`union` 在主定义中列出 `: IA, IB` 即可实现接口，**不增加任何字节，不插入 `vptr`**！
- **多态视图（存在类型）**：不能直接声明按值变量 `var x: IDrawable;`（无统一尺寸），而是使用双槽胖指针视图 `&I`、`&const I`、`*I`、`*const I`（存储 `{data_ptr, vtable_ptr}`，零堆分配）。

### 隐式实现、默认方法与显式接口实现

```ink
from std.io import printlnFmt;

public interface Greeter {
    func greet(&const self) -> string;

    // 默认方法体：实现类型可直接继承，也可加 #[override] 替换
    func shout(&const self) -> string {
        return self.greet() + "!!!";
    }
}

public interface Named {
    func greet(&const self) -> string; // 与 Greeter.greet 同名冲突演示
}

public struct Bot : Greeter, Named {
    public const id: i32;

    // 1. 隐式实现（普通 public 方法）：实现抽象方法时禁止写 #[override]！
    public func greet(&const self) -> string {
        return "Bot#" + self.id.toString();
    }

    // 2. 替换接口默认方法：必须写 #[override]
    #[override]
    public func shout(&const self) -> string {
        return "[LOUD] " + Greeter.shout(self); // 类型限定静态调用接口默认体！
    }

    // 3. 显式接口实现：仅在通过 Named 视图调用时生效，不污染 Bot 自身方法集
    func Named.greet(&const self) -> string {
        return "NamedBot#" + self.id.toString();
    }
}

func runGreeter(g: &const Greeter) -> void { printlnFmt("Greeter: {}", g.shout()); }
func runNamed(n: &const Named) -> void { printlnFmt("Named: {}", n.greet()); }

func main() -> i32 {
    const bot = Bot(7);
    runGreeter(bot); // 隐式构造 &const Greeter 胖引用 -> [LOUD] Bot#7!!!
    runNamed(bot);   // 隐式构造 &const Named 胖引用   -> NamedBot#7
    return 0;
}
```

> [!NOTE]
> 在 `class` 中用 `#[override]` 替换接口默认方法后，该方法在类上默认仍是**非虚**的；若希望子类可以继续覆写它，请同时标注 `#[virtual, override]`（详见 [`iface-class-ref-self`](../semantic/06-oop-and-interfaces.md#iface-class-ref-self)）。

### 多接口继承与冲突消歧（[`iface-disambig`](../semantic/06-oop-and-interfaces.md#iface-disambig)）

- 接口支持多继承（`interface C : A, B {}`），菱形继承同一祖先方法自然去重。
- 若两个无关父接口 `A`、`B` 各有同名方法 `f` 且子接口 `C` 未统一重声明，直接经 `&C` 调用 `c.f()` 会报歧义，可向上绑定为 `&A` 或 `&B` 消歧；实现类型既可用一个 `public func f` 共享实现，也可用 `func A.f` 与 `func B.f` 分别实现。
- 子接口若想把父接口的默认方法改回抽象方法，只需重声明其无体签名（**不加 `#[override]`**）。

---

## 8.4 类型扩展：`extend`

[`extend`](../semantic/06-oop-and-interfaces.md#extend-methods) 允许你在原类型主定义之外，为已有类型（包括 `i32`、`string`、`array[T, N]`、`slice[T]`、`*T` 以及其他模块的自定义类型）补充静态分派的方法、`static` 辅助函数、`using` 别名和 `static comptime const`（标准库中的 `i32.MAX`、`arr.len()`、`x.toString()` 全部是用 `extend` 实现的！）：

```ink
extend i32 {
    public func isEven(&const self) -> bool {
        return (self % 2) == 0;
    }

    public func clamped(&const self, lo: i32, hi: i32) -> i32 {
        if (self < lo) { return lo; }
        if (self > hi) { return hi; }
        return self;
    }
}

// 泛型扩展：模板参数必须能从目标类型结构中唯一推导，且禁止默认模板参数
template[T: type]
extend slice[T] {
    public func lastOrNull(&const self) -> *const T {
        if (self.len() == 0) { return nullptr; }
        return &self[self.len() - 1];
    }
}
```

### 牢记 `extend` 的 4 条边界规则

1. **不可改变布局或接口集合**：`extend` 中禁止添加实例字段、运行期 `static var`/`static const`、嵌套类型、生命周期钩子（`__construct__`/`__deinit__`/`__copy__` 等）或实现新接口。
2. **导入激活机制**：
   - `import M;`、`import M as Alias;`、`from M import *;` 会激活模块 `M` 中的所有 `public extend`。
   - **仅 `from M import SomeType;` 不会激活 `M` 的扩展方法！**（这是初学者调用 `std.math` 的 `x.sqrt()` 或 `std.iter` 的 `.collectList()` 时最常踩的坑——必须写 `import std.math;` 或 `import std.iter;`！）
3. **主定义优先的分层查找**（[`call-overload-viable`](../semantic/04-calls-and-lifecycle.md#call-overload-viable)）：调用方法时先在主定义 + 基类 + 接口层查找，只要主层有任何可行候选（即使主层内部歧义），都**不会**回退到 `extend` 层；且 `extend` 匹配精确静态接收者类型（不会为了命中 `extend slice[T]` 而把 `array` 隐式转切片）。
4. **泛型模板的定义点闭包**：泛型函数体内只看得见**模板定义所在模块**（及其直接导入和 Prelude）激活的 `extend`，绝不会受到调用点临时导入的 `extend` 影响。

---

## 8.5 常见陷阱速查

| 误区 | 阶段与原因 | 正确做法 |
| --- | --- | --- |
| 忘记给基类方法写 `#[virtual]` 就试图在子类 `#[override]` | 语义编译错误：`class` 方法默认非虚 | 在基类显式加 `#[virtual]`，子类加 `#[override]` |
| 实现无体接口方法时顺手写了 `#[override]` | 语义编译错误：`#[override]` 仅用于替换已有实现 | 去掉 `#[override]`（替换接口默认体时才加） |
| 写 `var x: MyInterface = ...;` | 语义编译错误：接口不能按值持有 | 使用 `&MyInterface`、`&const MyInterface`、`*MyInterface` 或泛型 `T` |
| 用 `from std.math import PI;` 后调用 `x.sqrt()` 报错 | 语义编译错误：按名导入单个声明不激活模块的 `extend` | 补写 `import std.math;` |
| 写 `template[T: type] extend T { ... }` | 语义编译错误：`extend` 禁止裸模板参数、引用、接口、接口指针（`*I`/`*const I`）或 `void` 目标 | 针对具体构造器（如 `extend slice[T]`）或改写自由泛型函数 |
| 在 `Derived.__init__` 前以为 `Base.__init__` 看不到派生类覆写 | 语义事实：`__init__` 期完整对象已就绪，`Base.__init__` 会虚分派到派生类 | 若 `Base.__init__` 调虚方法，确保派生类所需字段已在 `__construct__` 填妥 |

---

## 8.6 动手练习

1. 定义一个 `interface Measurable`（含抽象方法 `area(&const self) -> f64` 和默认方法 `isLarge(&const self) -> bool` 当 `area > 100.0`），分别用值类型 `struct Rect` 和 `struct Triangle` 实现它，再写一个接收 `slice[*const Measurable]` 的函数计算总面积。
2. 构造一个两层 `class` 继承层次 `Animal` → `Dog`（`#[final]`），演示 `super(...)` 构造、`#[virtual]`/`#[override]` 方法分派，以及通过 `dynCast[*const Dog](p)` 安全访问子类专有字段。
3. 为 `string` 编写一个 `extend string` 添加 `public func hasPrefixChar(&const self, ch: char) -> bool`，观察在不同模块中用 `import` 与 `from ... import` 时扩展可见性的区别。

---

## 规范参考

- [类继承与虚分派 `class-inherit-vdispatch`](../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch)、[静态分派 `class-dispatch-static`](../semantic/06-oop-and-interfaces.md#class-dispatch-static)、[`super` 与限定调用 `class-super-dispatch`](../semantic/06-oop-and-interfaces.md#class-super-dispatch)
- [值类型无继承 `value-no-inherit`](../semantic/06-oop-and-interfaces.md#value-no-inherit)
- [接口多态 `iface-polymorphism`](../semantic/06-oop-and-interfaces.md#iface-polymorphism)、[实现与默认方法 `iface-class-ref-self`](../semantic/06-oop-and-interfaces.md#iface-class-ref-self) 与 [冲突消歧 `iface-disambig`](../semantic/06-oop-and-interfaces.md#iface-disambig)
- [扩展目标与查找 `extend-template-params`](../semantic/06-oop-and-interfaces.md#extend-template-params) / [`extend-methods`](../semantic/06-oop-and-interfaces.md#extend-methods)
- [类型测试 `op-type-test-is`](../semantic/05-expressions-and-flow.md#op-type-test-is) 与 [动态转型 `conv-dyncast`](../semantic/02-types-and-conversions.md#conv-dyncast) / [`conv-checkcast`](../semantic/02-types-and-conversions.md#conv-checkcast)

---

上一章：[第 07 章：闭包（Lambda）与运算符重载协议](07-closures-and-operators.md) ｜ 下一章：[第 09 章：泛型编程、约束与参数包](09-generics-and-constraints.md)
