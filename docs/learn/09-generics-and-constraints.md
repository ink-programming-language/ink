# 第 09 章：泛型编程、约束与参数包

**学习目标**：
- 熟练编写带类型参数、值参数和默认参数的 `template[...]` 泛型声明。
- 掌握 Ink 独具特色的布尔谓词约束 `where (...)`（无 Trait Bound 语法）。
- 理解两阶段模板检查、SFINAE 候选淘汰与硬错误的分界，以及方法体按需惰性实例化。
- 掌握模板实参推导（含外层类型实参推导与显式空 `[]`）。
- 精通可变参数包（`Ts: type...`、`args: Ts...`、`packLen`、`pack...[i]`、`Pattern...`）与 `forward` 三态完美转发。
- 理解用户泛型的严格不变性与 Ink 中的特化惯用法（`comptime if` 与互斥 `where`）。

**前置知识**：[第 08 章：面向对象、接口多态与类型扩展](08-oop-interfaces-and-extensions.md)。

---

## 9.1 `template[...]` 语法：类型参数、值参数与默认值

Ink 使用方括号 **`template[...]`** 声明泛型，可作用于函数、结构体、类、枚举、联合体、接口、`using` 别名、`extend`、自定义属性与装饰器（详见 [`gen-packs-and-value-params`](../semantic/07-generics.md#gen-packs-and-value-params)）：

```ink
// 1. 类型参数（T: type）、值参数（N: usize）与默认模板参数
template[T: type, N: usize = 16]
public struct FixedStack {
    private var data: array[T, N];
    private var count: usize = 0;

    public func len(&const self) -> usize { return self.count; }
    public func capacity(&const self) -> usize { return N; }
}

// 2. 泛型类型别名（透明）
template[T: type]
public using Pair = tuple[T, T];

// 3. 泛型函数
template[T: type]
public func identity(x: T) -> T {
    return x;
}
```

### 值泛型参数的白名单规则

模板值参数（如 `N: usize`、`Tag: string`、`Mode: MyEnum`）在模板体内是只读 `comptime const`，且参与单态化身份判等。因此它**只允许支持结构相等的值类型**：
- **允许**：内置整数、`bool`、`char`、`string`、`type`、标量 `enum`，以及由它们递归组成的无自定义拷贝/析构、可移动且无内部可变性的 `tuple` / `array` / `struct`。
- **禁止**：`f32` / `f64`（因 `NaN` 与 `-0.0` 破坏规范相等性）以及 5 种运行期反射句柄。

> [!TIP]
> 默认模板实参甚至可以出现在**非末尾位置**！后续未给默认值的参数可通过命名模板实参绑定，例如 `Foo[U = bool]`。

---

## 9.2 布尔谓词约束：`where (...)`

Ink **没有** Rust 式的 `T: Trait + Clone` 约束语法，而是统一使用**编译期布尔表达式列表 `where (cond1, cond2, ...)`**（[`gen-two-phase`](../semantic/07-generics.md#gen-two-phase)）：

- 你可以直接在 `where (...)` 中组合任意编译期布尔谓词：
  - 接口/继承关系：`T is Display`、`T is Base`（编译期 `is` 不穿透指针与引用！）
  - 内置能力查询：`isMovable(T)`、`isCopyConstructible(T)`、`isCopyAssignable(T)`、`isMoveAssignable(T)`、`isUnmanaged(T)`、`hasEq(T)`、`hasLt(T)`、`hasLe(T)`、`hasGt(T)`、`hasGe(T)`
  - 数值与反射断言：`N > 0 && N <= 1024`、`typeInfo(T).kind == TypeKind.Int`
- **从左到右短路求值**：前一项为 `false`（或 `&&` 左侧为 `false`）时，后续依赖项不会求值、不会实例化，也不产生错误。

```ink
from std.core import Display;
from std.io import printlnFmt;

// 注意：内置标量（如 i32）不实现接口，此约束仅匹配显式实现 Display 且支持 < 的自定义类型
template[T: type] where (T is Display && hasLt(T))
public func printSmaller(a: &const T, b: &const T) -> void {
    if (a < b) {
        printlnFmt("smaller = {}", a);
    } else {
        printlnFmt("smaller = {}", b);
    }
}

template[T: type, N: usize] where (N > 0 && isCopyConstructible(T))
public func firstElement(arr: &const array[T, N]) -> T {
    return arr[0];
}
```

---

## 9.3 两阶段检查、SFINAE 与按需实例化

了解编译器如何分两阶段检查泛型，能帮你一眼看懂模板报错（详见 [`gen-two-phase`](../semantic/07-generics.md#gen-two-phase)、[`gen-member-instantiation`](../semantic/07-generics.md#gen-member-instantiation)、[`gen-dependent-lookup`](../semantic/07-generics.md#gen-dependent-lookup)）：

1. **阶段 1（模板定义点）**：
   - 立即检查所有不依赖模板参数的名称、语法和类型（包括 `where` 和 `comptime if` 条件中非依赖部分的 `bool` 类型）。
   - **没有 C++ 的 ADL（实参依赖查找）**：模板内查找名称永远只看模板定义所在作用域、导入与 Prelude，绝不会意外拾取调用点模块的同名函数或 `extend`。
2. **阶段 2（实例化点）**：
   - **SFINAE（静默淘汰候选）**：在重载/扩展筛选的**直接代入上下文**（签名、使用到的默认模板实参、`where`）中，若 `where` 为 `false`、依赖成员 `T.Item` 不存在、或产生非法复合类型（如把 `T = &i32` 代入 `&T`——**Ink 没有引用折叠！**），该候选被静默排除。
   - **硬错误（立即报错，不尝试其他候选）**：直接实例化泛型类型但 `where` 失败（如 `var x: OnlyInt[bool];`）、执行 `compileError(...)`、递归深度超限，或候选胜出后在函数体内报错。
3. **成员声明急切检查、方法体惰性实例化**：
   - 实例化泛型类型时，编译器立刻检查其字段布局、全部方法签名与接口履行，但**只实例化你实际调用到的方法体**（虚方法与接口表槽位除外）。例如 `template[T: type] struct Holder { public var v: T; public func doubled(&const self) -> T { return self.v + self.v; } }` 实例化为 `Holder[bool]` 是完全合法的，只要不调用 `doubled()`，其方法体里的 `self.v + self.v` 就不会触发错误。（若希望连方法声明本身也在不满足条件时隐藏——如标准库 `List[T].clone()` 那样——则应使用声明级 `comptime if (isCopyConstructible(T)) ${ ... }`。）

---

## 9.4 模板实参推导

调用泛型函数或构造泛型类型时，多数情况下可以省略 `[...]`（详见 [`gen-deduction`](../semantic/07-generics.md#gen-deduction)）：

```ink
template[T: type]
public struct Wrapper {
    public var value: T;

    public static func make(v: T) -> Self { return Self(v); }
}

func demoDeduction() -> void {
    // 1. 外层类型实参推导：构造器、new、静态工厂均支持省略 [i32]
    const w1 = Wrapper(cast[i32](42));   // 推导 Wrapper[i32]
    const w2 = Wrapper.make(cast[i32](7));
    const wp = new Wrapper(true);        // *Wrapper[bool]
    delete wp;

    // 2. 混合具体值与未定型字面量：同模板参数 T 采用具体类型
    //    same(cast[i32](1), 2) -> T 推导为 i32；same(1, 2) -> T 默认为 i64

    // 3. 显式空 GenericArgs []：强制只匹配带 TemplateHeader 的泛型候选
    //    f[]() 不会选中非泛型重载 f()
    _ = (w1, w2);
}
```

**常见非推导上下文（必须显式传 `[...]`）**：
- 返回类型（除非把泛型函数名赋给已知的 `FuncType` / `func_ptr` 变量）。
- `where` 子句和函数体内部。
- 孤立的 `nullptr`（没有类型信息，必须由另一实参或显式 `[T]` 确定）。
- 依赖表达式，如 `array[i32, N + 1]`、`T.Item`、`Ts...[0]`。

---

## 9.5 参数包（Parameter Packs）与 `forward` 完美转发

### 1. 参数包与同步展开

每个模板参数列表末尾最多可声明一个类型或值参数包（`Ts: type...`、`Ns: usize...`），函数形参列表对应写成 `args: Ts...`（详见 [`gen-packs-and-value-params`](../semantic/07-generics.md#gen-packs-and-value-params)）：

- **`packLen(Ts)` / `packLen(args)`**：编译期查询包长度（`usize`）。
- **`Ts...[i]` / `args...[i]`**：编译期常量下标索引第 `i` 项。
- **`Pattern...`**：把模式中涉及的全部参数包按同等长度**同步锁步展开**（支持函数调用、元组、数组、`where`、基类列表、闭包捕获等）。

```ink
from std.io import printlnFmt;

template[Ts: type...]
func printAll(args: &const Ts...) -> void {
    printlnFmt("Arg count = {}", packLen(Ts));
    // 用 comptime for 逐项展开遍历不同类型实参（第 12 章详解）
    comptime for (i: usize in 0..packLen(Ts)) {
        printlnFmt("  [{}] = {}", i, args...[i]);
    }
}

// 同步包展开：把每个参数翻倍打包成元组
template[Ts: type...]
func doubledTuple(args: Ts...) -> tuple[Ts...] {
    return ((args + args)...);
}
```

### 2. `forward` 三态完美转发

在 C++ 中完美转发需要右值引用 `T&&`、引用折叠和 `std::forward<T>`；Ink 用更干净的 **`forward`** 关键字原生支持（[`call-param-forward`](../semantic/04-calls-and-lifecycle.md#call-param-forward)）：

- 在带 `TemplateHeader` 的函数/方法形参前写 `forward x: T`（或包 `forward args: Ts...`）。
- 编译器根据每个调用点的实参地点自动按**三种物理模式**单态化：
  1. 传入 `MutablePlace` → `MutRef`（物理 `&T`）
  2. 传入 `ConstPlace`（或需多态借用的右值）→ `ConstRef`（物理 `&const T`）
  3. 传入纯 `Rvalue` → `OwnedRvalue`（物理按值拥有槽；在函数体内裸用 `x` 只读，写 `forward(x)` 时执行绑定 `move(x)`，二次 `forward(x)` 编译报错！）

```ink
// 类似 optional.emplace / Box.make 的原地转发工厂：
template[T: type, Args: type...]
public func makeOnHeap(forward args: Args...) -> *T {
    return new T(forward(args)...); // 完美保留每个实参的左值可变借用、只读借用或右值移动！
}
```

---

## 9.6 严格不变性与 Ink 的特化惯用法

### 严格不变性

所有用户泛型类型和泛型接口对其模板参数都是**严格不变（Invariant）**的：`Box[*Derived]` 不能隐式转为 `Box[*Base]`，`slice[Derived]` 也不能转为 `slice[Base]`（避免容器写入或步幅错位破坏类型安全）。

### Ink 没有偏特化——正确做法是什么？

与 C++ 不同，Ink **不支持**结构体/类的显式特化或偏特化，泛型函数重载决胜（[`call-overload-tiebreak`](../semantic/04-calls-and-lifecycle.md#call-overload-tiebreak)）也**不比较 `where` 蕴含关系或模式特异度**（例如 `func f(x: T)` 和 `func f(x: Wrapper[U])` 会报歧义！）。

在 Ink 中实现类型特化的**两条地道惯用法**：

1. **首选：单一泛型 + 内部 `comptime if`**（零重载冲突，结构体与函数通用）：
   ```ink
   template[T: type]
   public func describe(x: &const T) -> string {
       comptime if (T == bool) {
           return if (x) "YES" else "NO";
       } elif (typeInfo(T).kind == TypeKind.Int) {
           return "Int(" + x.toString() + ")";
       } else {
           return "Other(" + comptime(typeInfo(T).name) + ")";
       }
   }
   ```
2. **互斥 `where (...)` 重载**（**所有**冲突的泛型重载都必须显式写 `where`，不可留一个无约束兜底）：
   ```ink
   template[T: type] where (typeInfo(T).kind == TypeKind.Int)
   func tagOf(x: T) -> string { _ = x; return "signed"; }

   template[T: type] where (typeInfo(T).kind == TypeKind.UInt)
   func tagOf(x: T) -> string { _ = x; return "unsigned"; }
   ```

---

## 9.7 常见陷阱速查

| 误区 | 阶段与原因 | 正确做法 |
| --- | --- | --- |
| 写 `template[T: Display]` 试图用 Trait Bound | 语义误解：`:` 后是模板参数自身的类型（`type` 或值类型） | 写成 `template[T: type] where (T is Display)` |
| 写 `template[X: f64]` 值泛型参数 | 语义编译错误：浮点禁止作值泛型参数 | 改用整数、定点数或运行时参数 |
| 一个无 `where` 泛型和一个带 `where` 泛型同签名重载 | 语义编译错误：冲突泛型重载须全部显式写 `where` | 合并为一个函数内用 `comptime if`，或两端写互斥 `where` |
| 对 `forward` 转发形参调用两次 `forward(x)` | 语义编译错误（传入右值时）：首次 `forward(x)` 已移出 | 仅在最后一次移交点使用 `forward(x)`，之前直接读 `x` |
| 给外层泛型类型的普通方法加 `forward` 却没给方法自身写 `template[...]` | 语义编译错误：`forward` 要求该函数/方法自身带 `TemplateHeader` | 为方法加上自身的 `template[...]` |
| 在泛型函数内依赖调用点才 `import` 的 `extend` | 语义编译错误：泛型遵循定义点闭包，无 ADL | 在模板定义模块导入所需扩展，或要求实现接口 |

---

## 9.8 动手练习

1. 实现一个泛型结构体 `template[T: type, N: usize] where (N > 0 && isMovable(T)) public struct RingBuffer`，提供 `push`、`pop() -> optional[T]` 与 `len()`（提示：可从 `std.core` 导入 `MaybeUninit`，内部用 `MaybeUninit[array[T, N]]` 实现；若改用 `array[optional[T], N]` 并以 `[optional[T](); N]` 重复字面量初始化，还须额外约束 `isCopyConstructible(T)`）。
2. 编写一个泛型函数 `template[T: type] func maxOfSlice(xs: slice[T]) -> optional[T]`（添加恰当的 `where` 约束），用 `i32` 和 `string` 切片分别测试。
3. 使用可变参数包 `Ts: type...` 和 `forward args: Ts...`，实现一个通用日志包装器 `callWithArgs`，打印参数个数后把参数完美转发给一个目标函数并返回结果。

---

## 规范参考

- [两阶段检查、SFINAE 与 `where` 约束 `gen-two-phase`](../semantic/07-generics.md#gen-two-phase)
- [成员惰性实例化 `gen-member-instantiation`](../semantic/07-generics.md#gen-member-instantiation) 与 [依赖名称查找 `gen-dependent-lookup`](../semantic/07-generics.md#gen-dependent-lookup)
- [模板实参推导 `gen-deduction`](../semantic/07-generics.md#gen-deduction)
- [参数包与值参数 `gen-packs-and-value-params`](../semantic/07-generics.md#gen-packs-and-value-params)
- [完美转发 `call-param-forward`](../semantic/04-calls-and-lifecycle.md#call-param-forward) 与 [重载决胜 `call-overload-tiebreak`](../semantic/04-calls-and-lifecycle.md#call-overload-tiebreak)

---

上一章：[第 08 章：面向对象、接口多态与类型扩展](08-oop-interfaces-and-extensions.md) ｜ 下一章：[第 10 章：标准库核心实践（集合、迭代、格式化与系统 I/O）](10-stdlib-collections-io-and-system.md)
