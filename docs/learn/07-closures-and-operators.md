# 第 07 章：闭包（Lambda）与运算符重载协议

**学习目标**：
- 熟练编写 `lambda` 闭包（单表达式箭头体与代码块体）与显式捕获列表（值、移动、引用、初始化捕获）。
- 清晰分辨 Ink 的三种可调用表示：匿名闭包类型、独占双槽 `func(...) -> R` 与单槽函数指针 `func_ptr(...) -> R`。
- 理解闭包形参和返回类型的推导边界与立即调用（IIFE）。
- 掌握全部 `__*__` 运算符重载协议，包括原地复合赋值、双路径下标写回、`__deref__`、`__call__`、`__cast_from__`。
- 学会实现自定义 `for-in` 迭代协议与集合字面量构造协议（`[...]`、`[:]`）。

**前置知识**：[第 06 章：内存模型、所有权、RAII 与生命周期](06-ownership-memory-and-lifecycle.md)。

---

## 7.1 闭包（`lambda`）与显式捕获

Ink 中的匿名函数使用关键字 **`lambda`**，支持两种函数体写法：
- **单表达式箭头体**：`lambda(x: i32) => x * 2`
- **代码块体**：`lambda(x: i32) -> i32 { return x * 2; }`

与 C++ 类似且比 Rust 更显式的一点：**Ink 禁止隐式捕获外层运行期局部变量**（详见 [`closure-type-anon`](../semantic/04-calls-and-lifecycle.md#closure-type-anon)）。凡是要用到的外层局部变量，都必须在方括号捕获列表 `[...]` 中显式写明方式：

| 捕获形式 | 含义 | 闭包体内地点分类 |
| --- | --- | --- |
| `[x]` | 按值**拷贝**捕获 `x` | `ConstPlace`（只读） |
| `[x = move(y)]` | **移动**捕获（适用于 `#[noncopyable]`） | `ConstPlace`（只读） |
| `[x = expr]` | **初始化捕获**（在闭包构造时求值，支持就地构造 `#[nonmovable]`） | `ConstPlace`（只读） |
| `[&x]` | **可变引用**捕获（不堆提升外层变量！） | `MutablePlace` |
| `[&const x]` | **只读引用**捕获（不堆提升外层变量！） | `ConstPlace` |
| `[self]` / `[&self]` / `[&const self]` | 捕获方法接收者 | 按对应规则 |

```ink
from std.io import printlnFmt;

func main() -> i32 {
    const base: i32 = 10;
    var acc: i32 = 0;

    // 按值捕获 base，按可变引用捕获 acc
    const addToAcc = lambda[base, &acc](delta: i32) -> void {
        acc += base + delta;
    };

    addToAcc(5);   // acc 变为 15
    addToAcc(7);   // acc 变为 32

    // 立即调用 Lambda（IIFE）：注意必须用括号包住整个 lambda 再接 (实参)
    const doubled = (lambda(x) => x * 2)(acc);
    printlnFmt("acc = {}, doubled = {}", acc, doubled);
    return 0;
}
```

> [!CAUTION]
> **引用捕获不延长外层变量寿命**（[`closure-capture-ref`](../semantic/04-calls-and-lifecycle.md#closure-capture-ref)）：Ink 不会像 Go/JS 那样把 `[&x]` 捕获的栈变量自动提升到堆上。如果你把一个含 `[&localVar]` 的闭包返回到函数外部并在之后调用，将触发**未定义行为（UB）**。需要逃逸出当前作用域的闭包请按值捕获 `[x]` 或移动捕获 `[x = move(y)]`！

---

## 7.2 三种可调用类型：匿名闭包 vs `func` vs `func_ptr`

理解这三者的分工，就能把性能和灵活性同时拿捏住（详见 [`closure-type-anon`](../semantic/04-calls-and-lifecycle.md#closure-type-anon)、[`closure-fn-value`](../semantic/04-calls-and-lifecycle.md#closure-fn-value) 与 [`conv-implicit-callable`](../semantic/02-types-and-conversions.md#conv-implicit-callable)）：

| 类型 | 底层表示与开销 | 可否捕获状态 | 可否拷贝 | 可否为空 | 适用场景 |
| --- | --- | :---: | :---: | :---: | --- |
| **匿名闭包**（直接用于局部变量或 `template[F: type]`） | 仅含捕获字段，零虚调、可完全内联 | 是 | 若非 `#[nonmovable]` 且按值/移动捕获均可拷贝则是 | 否 | 泛型高阶函数、局部辅助回调（零成本首选） |
| **`func(P...) -> R`**（默认 Ink ABI 函数值） | 双槽 `{storage, vtable_ptr}`；小捕获内联（SBO），大捕获堆分配 | 是 | **否（独占所有权，需 `move`）** | 否 | 存入结构体字段、容器、非泛型接口参数 |
| **`func_ptr(P...) -> R`**（单槽裸函数指针） | 单槽函数地址，零堆分配 | **否**（仅普通函数与无捕获 `lambda`） | 是（`unmanaged`） | **是（`nullptr`）** | 轻量表驱动、无需捕获的回调、跨线程入口 |

```ink
func doubleIt(x: i32) -> i32 { return x * 2; }

func applyOwned(v: i32, f: func(i32) -> i32) -> i32 {
    return f(v);
}

func demoCallables() -> i32 {
    // 1. func_ptr：可拷贝、可判空
    const fp: func_ptr(i32) -> i32 = doubleIt;
    const maybeNull: func_ptr(i32) -> i32 = nullptr;
    const safeVal = maybeNull?.(5) orelse fp(5); // 10（直接调用 nullptr 的 func_ptr 会触发运行期陷阱！）

    // 2. func(...) -> R：独占捕获环境，不可拷贝，传递时 move
    const offset: i32 = 3;
    const adder: func(i32) -> i32 = lambda[offset](x) => x + offset; // 上下文自动推导出 x: i32
    return applyOwned(safeVal, move(adder));     // 13
}
```

> [!NOTE]
> **参数与返回类型推导**（[`closure-type-inference`](../semantic/04-calls-and-lifecycle.md#closure-type-inference)）：当有明确期望类型（如 `const f: func(i32) -> i32 = lambda(x) => x + 1;`）、泛型推导或默认值（`lambda(x = 1)`）时，可以省略参数和返回类型；但**引用修饰符不可省略**（期望 `&i32` 时须写 `lambda(&x) { ... }`）。没有任何上下文时写 `lambda(x) => x + 1` 会报编译错误。

---

## 7.3 运算符重载协议（`__*__`）

Ink 把运算符重载设计为清晰、统一的双下划线协议方法（[`op-protocol-table`](../semantic/05-expressions-and-flow.md#op-protocol-table)），无需继承特殊接口即可在 `struct`、`class`、`enum`、`union`、`interface` 或可见 `extend` 中实现（内置类型禁止用户劫持 `__*__` 协议；`enum` 禁止重定义 `__eq__`；`__cast_from__` 仅允许在用户复合类型主定义及非 `enum` 的 `extend` 中声明）。

### 常用运算符协议速查

| 运算符 | 协议方法 | 签名要求 |
| --- | --- | --- |
| `+` `-` `*` `/` `%` | `__add__` `__sub__` `__mul__` `__div__` `__mod__` | `(&const self, rhs: T \| &const T) -> NonVoid` |
| `&` `\|` `^` `<<` `>>` | `__bitand__` `__bitor__` `__bitxor__` `__shl__` `__shr__` | 同上 |
| `+a` `-a` `~a` | `__pos__` `__neg__` `__bitnot__` | `(&const self) -> NonVoid` |
| `+=` `-=` 等 10 种复合赋值 | `__iadd__` `__isub__` `__imul__` ... | `(&self, rhs: T \| &const T) -> void`（无原地协议时自动回退到 `__op__` + 赋值） |
| `==` / `!=` | `__eq__` | `(&const self, rhs: T \| &const T) -> bool`（`!=` 自动脱糖为 `!a.__eq__(b)`） |
| `<` `<=` `>` `>=` | `__lt__` `__le__` `__gt__` `__ge__` | 各自 `(&const self, rhs: ...) -> bool` |
| `x in c` / `x !in c` | `__contains__` | `(&const self, x: ...) -> bool`（`x` 先求值、`c` 后求值，再调 `c.__contains__(x)`！） |
| `*p` 与 `p->m` | `__deref__` | `(&self) -> &T` 和/或 `(&const self) -> &const T` |
| `a[i]` / `a[i] = v` | `__getitem__` / `__setitem__` | `__getitem__(&const self / &self, ...)`；`__setitem__(&self, v, idx...) -> void` |
| `f(args...)` | `__call__` | 实例方法，可重载、支持默认/命名实参与参数包 |
| `cast[Target](x)` | `__cast_from__` | `static func __cast_from__(src: S \| &const S) -> Self` |

> [!NOTE]
> **不可重载的运算符**：`=`、`&&`、`||`、`!`、`&x`（取址）、`.`、`->`、`?.`、`orelse`、`is`/`!is`、`..`/`..=`、`await` 均不可重载。

### 实战示例：二维向量 `Vec2`

```ink
from std.io import printlnFmt;

public struct Vec2 {
    public var x: f64;
    public var y: f64;

    public func __add__(&const self, rhs: &const Self) -> Self {
        return Self(self.x + rhs.x, self.y + rhs.y);
    }

    public func __iadd__(&self, rhs: &const Self) -> void {
        self.x += rhs.x;
        self.y += rhs.y;
    }

    public func __neg__(&const self) -> Self {
        return Self(-self.x, -self.y);
    }

    public func __eq__(&const self, rhs: &const Self) -> bool {
        return self.x == rhs.x && self.y == rhs.y;
    }

    // 支持 cast[Vec2](scalar) 显式构造对角向量
    public static func __cast_from__(v: f64) -> Self {
        return Self(v, v);
    }
}

func main() -> i32 {
    var a = Vec2(1.0, 2.0);
    const b = cast[Vec2](3.0);
    a += b;
    const c = a + (-b);
    printlnFmt("a=({}, {}), c==Vec2(1,2): {}", a.x, a.y, c == Vec2(1.0, 2.0));
    return 0;
}
```

### 自定义下标写入的“双路径选择”规则

当你的容器重载了 `[]` 时（[`op-index-protocol`](../semantic/05-expressions-and-flow.md#op-index-protocol)），写 `c[i] = v` 有两条合法路径：
1. **通过可变引用写入**：`__getitem__(&self, i)` 返回 `&V`，直接对返回的引用赋值（`List[T]`、`array` 的方式）。
2. **通过写入方法**：调用 `__setitem__(&self, v, i)`（**注意被赋的值 `v` 是接收者后的第一个形参，下标在后面！**）。

如果两条路径对同一调用**同时可行**，编译器会报**写入歧义错误**——因此，一般容器只需成对提供 `&const self -> &const V` 和 `&self -> &V` 的 `__getitem__` 重载，即可同时支持只读访问、写入和 `+=`；只有当元素不能直接返回 `&V`（例如位向量 `BitSet` 或需要校验写入的稀疏表）时，才让 `__getitem__` 按值返回并配合 `__setitem__`。

---

## 7.4 让自定义类型支持 `for-in` 与集合字面量

### 1. 自定义 `for-in` 迭代协议（[`iter-for-in`](../semantic/05-expressions-and-flow.md#iter-for-in)）

按绑定形式，只需实现对应的方法（无需继承任何接口）：
- 按值遍历 `for (x in c)`：`__iter__(&const self) -> Iter`，迭代器提供 `__next__(&self) -> optional[Item]`。
- 只读引用遍历 `for (&const x in c)`：`__iter_ref__(&const self) -> RefIter`，迭代器提供 `__next__(&self) -> *const Item`（返回 `nullptr` 结束）。
- 可写引用遍历 `for (&x in c)`：`__iter_mut__(&self) -> MutIter`，迭代器提供 `__next__(&self) -> *Item`（返回 `nullptr` 结束）。

```ink
public struct CountdownIter {
    private var cur: i32;

    public func __next__(&self) -> optional[i32] {
        if (self.cur <= 0) { return optional[i32](); }
        const val = self.cur;
        self.cur -= 1;
        return optional[i32](val);
    }
}

public struct Countdown {
    public const start: i32;

    public func __iter__(&const self) -> CountdownIter {
        return CountdownIter(self.start);
    }
}

// 使用：for (n in Countdown(3)) { /* 依次产出 3, 2, 1 */ }
```

### 2. 自定义集合字面量协议（[`op-collection-literal`](../semantic/05-expressions-and-flow.md#op-collection-literal)）

只需提供三个方法，你自己的目标容器类型 `T` 就可以像 `List` / `Map` 一样直接用 `[1, 2, 3]` 或 `["a": 1]` 初始化（带明确目标类型标注时触发）：
- **列表协议**：`T` 提供 `static func __list_builder__(capacity: usize) -> B`，构造器 `B` 提供 `__list_push__(&self, value: Elem) -> void`（或 `&const Elem`）与 `__list_finish__(&self) -> T`。
- **字典协议**：`T` 提供 `static func __map_builder__(capacity: usize) -> B`，构造器 `B` 提供 `__map_insert__(&self, key: K, value: V) -> void`（键/值亦可 `&const`）与 `__map_finish__(&self) -> T`。

---

## 7.5 常见陷阱速查

| 误区 | 阶段与原因 | 正确做法 |
| --- | --- | --- |
| 在 `lambda` 里直接使用外层 `var x` 却没写 `[x]` 或 `[&x]` | 语义编译错误：禁止隐式捕获 | 显式写入捕获列表 `[x]` / `[&x]` / `[&const x]` |
| 把 `const f: func(i32) -> i32 = ...;` 传给函数两次 | 语义编译错误：双槽 `func` 不可拷贝（移动后失效） | 无需捕获时改用 `func_ptr`，或通过 `&const func(...)` 借用调用 |
| 写 `lambda(x) => x + 1(5)` 期望立即调用 | 优先级误解（解析为 `x + (1(5))` 导致语义错误）：`=>` 读入完整右式 | 给整个闭包加括号：`(lambda(x) => x + 1)(5)` |
| 把 `struct` 实现 `__call__` 后直接传给 `func(i32) -> i32` | 语义编译错误：仿函数不隐式装箱为 `func` | 显式包一层 `lambda[obj](x) => obj(x)` 或用泛型 `F: type` |
| 给 `__setitem__` 把下标写在前面 `(&self, i: usize, v: i32)` | 语义误用：`__setitem__` 第一个非 `self` 形参固定是值 `v` | 写 `func __setitem__(&self, v: i32, i: usize) -> void` |
| `p.method()` 期望自动解引用 `__deref__` | 语义规则：`.` 访问包装器自身，`->` 才解引用一次 | 访问被包装对象成员请写 `p->method()` |

---

## 7.6 动手练习

1. 编写一个高阶函数 `transform(xs: mut_slice[i32], f: &const func(i32) -> i32) -> void`，在 `main` 中用一个捕获缩放因子 `scale` 的 `lambda[scale](v) => v * scale` 调用它。
2. 定义一个 `struct Matrix2x2`，实现 `__add__`、`__mul__`、`__eq__` 以及二维下标 `__getitem__(&const self, r: usize, c: usize) -> f64` 和 `__getitem__(&self, r: usize, c: usize) -> &f64`（试试 `m[0, 1] = 5.0;`！）。
3. 实现一个支持 `for (x in StepRange(0, 10, 2))` 的自定义步进范围结构体，并为其实现 `__contains__` 以支持 `4 in StepRange(0, 10, 2)`。

---

## 规范参考

- [闭包类型与显式捕获 `closure-type-anon`](../semantic/04-calls-and-lifecycle.md#closure-type-anon)、[函数值与函数指针 `closure-fn-value`](../semantic/04-calls-and-lifecycle.md#closure-fn-value)
- [按值/移动捕获 `closure-capture-value`](../semantic/04-calls-and-lifecycle.md#closure-capture-value)、[按引用捕获 `closure-capture-ref`](../semantic/04-calls-and-lifecycle.md#closure-capture-ref) 与 [类型推导 `closure-type-inference`](../semantic/04-calls-and-lifecycle.md#closure-type-inference)
- [运算符协议总表 `op-protocol-table`](../semantic/05-expressions-and-flow.md#op-protocol-table)、[`op-deref`](../semantic/05-expressions-and-flow.md#op-deref)、[`op-index-protocol`](../semantic/05-expressions-and-flow.md#op-index-protocol)、[`op-call`](../semantic/05-expressions-and-flow.md#op-call)、[`op-compound-assign`](../semantic/05-expressions-and-flow.md#op-compound-assign)
- [`for-in` 协议 `iter-for-in`](../semantic/05-expressions-and-flow.md#iter-for-in) 与 [集合字面量协议 `op-collection-literal`](../semantic/05-expressions-and-flow.md#op-collection-literal)

---

上一章：[第 06 章：内存模型、所有权、RAII 与生命周期](06-ownership-memory-and-lifecycle.md) ｜ 下一章：[第 08 章：面向对象、接口多态与类型扩展](08-oop-interfaces-and-extensions.md)
