# 第 03 章：控制流与函数

**学习目标**：
- 熟练使用 `if` / `elif` / `else` 语句、条件表达式与前置初始化头。
- 掌握 `switch` 的 5 类离散判别类型、范围匹配、无隐式贯穿与枚举穷举检查。
- 掌握 `while`、`do ... while`、经典 `for`、`for-in` 迭代绑定与带标签跳转。
- 熟练编写函数、默认实参、命名实参、重载与局部函数。
- 理解值传参、`&T` 与 `&const T` 引用传参（调用点无需写 `&`），以及 `#[noreturn]` 静态发散。

**前置知识**：[第 02 章：变量、基础类型与运算符](02-variables-types-and-operators.md)。

---

## 3.1 条件分支：`if` / `elif` / `else`

### 语句形式与前置初始化

Ink 使用 **`elif`**（而不是 `else if`），条件必须放在圆括号内且静态类型严格为 **`bool`**（不支持把整数或指针直接当真假条件）：

```ink
func classify(score: i32) -> string {
    if (score >= 90) {
        return "A";
    } elif (score >= 60) {
        return "Pass";
    } else {
        return "Fail";
    }
}
```

`if` 和 `elif` 支持**前置初始化语句**（[`flow-if-init`](../semantic/05-expressions-and-flow.md#flow-if-init)），把临时绑定限制在当前条件链内部，避免污染外层作用域：

```ink
func firstPositive(xs: slice[i32]) -> i32 {
    if (const n = xs.len(); n > 0 && xs[0] > 0) {
        return xs[0];
    } elif (n > 1 && xs[1] > 0) {
        // 前序 if 头部的绑定 n 在后续 elif / else 中仍可见
        return xs[1];
    } else {
        return 0;
    }
    // 此处 n 已离开作用域，不可访问
}
```

### 条件表达式（`IfExpr`）

Ink 没有三元运算符 `?:`，而是直接把 `if (...) ... elif (...) ... else ...` 用作表达式（必须带 `else` 分支，详见 [`branch-result-type`](../semantic/05-expressions-and-flow.md#branch-result-type) 与 [`branch-unify`](../semantic/05-expressions-and-flow.md#branch-unify)）：

```ink
const absVal = if (x >= 0) x else -x;

// 当所有分支都是同类型左值时，IfExpr 甚至可以直接选出原地点并写入！
var a: i32 = 1;
var b: i32 = 2;
(if (pickA) a else b) = 99; // 必须加括号，避免与语句级 if 冲突
```

> [!WARNING]
> **类型统一不寻找公共基类**：无外层期望类型时，所有非发散分支必须统一到同一类型（或唯一具体数值类型 + 未定型字面量，或同类型指针 + `nullptr`）。并且常规算术运算符不会向内层 `IfExpr` 下推期望类型——例如 `const bad: i32 = (if (c) 1 else 2) + 3;` 会因内层 `if` 默认推成 `i64` 而报编译错误，应写成 `(if (c) cast[i32](1) else 2) + 3` 或显式标注中间变量。

---

## 3.2 多路分支：`switch`

Ink 没有 `match` 关键字，多路离散分支使用更简洁、强约束的 [`switch`](../semantic/05-expressions-and-flow.md#flow-switch)：

- **允许的 5 类判别类型**：全部内置整数、`char`、`bool`、纯标量 `enum`、`string`（精确 UTF-8 内容匹配）。
- **绝无隐式贯穿（No Fallthrough）**：每个 `case` / `default` 都是独立花括号块 `{ ... }`，执行完自动退出 `switch`，不需要写 `break;`。
- **支持范围匹配与多项合并**：所有 `case` 单值与范围端点必须是**展开期常量**；整数与 `char` 可直接写非空范围 `a..b`（`a < b`）或 `a..=b`（`a <= b`，不可用 `Range` 变量代替）；多值用逗号隔开；所有 `case` 项不得重复或重叠。
- **支持前置初始化**：`switch (const c = nextChar(); c) { ... }`。
- **`enum` 强制穷举**：当判别类型是 `enum` 且未写 `default:` 时，必须覆盖全部变体，否则报编译错误。

```ink
func charCategory(ch: char) -> string {
    switch (ch) {
        case '0'..='9': { return "digit"; }
        case 'a'..='z', 'A'..='Z': { return "letter"; }
        case '_', '$': { return "symbol"; }
        default: { return "other"; }
    }
}

func httpMeaning(method: &const string) -> i32 {
    switch (method) {
        case "GET": { return 1; }
        case "POST", "PUT": { return 2; }
        default: { return 0; }
    }
}
```

> [!TIP]
> 在循环内嵌套 `switch` 时，无标签 `break;` 退出 `switch`，无标签 `continue;` 会**跳过 `switch`** 直接进入外层循环的下一轮！如果要从 `switch` 内部直接跳出外层循环，请使用带标签的 `break outer;`。

---

## 3.3 循环：`while`、`do-while`、`for` 与 `for-in`

### `while` 与 `do ... while`

```ink
var n: i32 = 5;
while (n > 0) {
    n -= 1;
}

var tries: i32 = 0;
do {
    tries += 1;
} while (tries < 3);
```

### 经典三段式 `for`

与 C/Go 类似，经典 `for` 允许在头部声明多个变量和多个步进语句（详见 [`flow-for-classic`](../semantic/05-expressions-and-flow.md#flow-for-classic)）：

```ink
var total: i32 = 0;
for (var i: i32 = 0, j: i32 = 10; i < j; i += 1, j -= 1) {
    total += j - i;
}
```

### 迭代循环 `for-in`

[`for-in`](../semantic/05-expressions-and-flow.md#iter-for-in) 是 Ink 中最常用的遍历方式，根据绑定写法自动选择不同的迭代协议：

| 绑定形式 | 语义 | 适用场景 |
| --- | --- | --- |
| `for (x in src)` / `for (const x in src)` | 按值拷贝/取出只读副本（默认 `const`） | 遍历整数范围、标量或只读值 |
| `for (var x in src)` | 按值取出**可修改的本轮副本**（不改写原容器） | 循环体内需要改写局部副本 |
| `for (&const x in src)` | 零拷贝只读借用原元素 | 遍历大结构体或不可拷贝容器 |
| `for (&x in src)` | 零拷贝可写借用原元素 | 原地修改数组、切片或列表元素 |
| `for ((a, b) in src)` | 元组解构按值遍历 | 遍历键值对或二元组序列 |

```ink
var scores: array[i32, 4] = [70, 80, 90, 100];

// 1. 原地修改元素（&x）
for (&s in scores) {
    s += 5;
}

// 2. 只读零拷贝借用（&const x）
var sum: i32 = 0;
for (&const s in scores) {
    sum += s;
}

// 3. 范围迭代：显式标注绑定类型会把类型下推给字面量范围
for (i: usize in 0..scores.len()) {
    scores[i] -= 1;
}
for (b: u8 in 0..=255) {
    // RangeInclusive[u8] 可以安全遍历到 u8.MAX，绝不回绕死循环！
    _ = b;
}
```

> [!NOTE]
> `for-in` 不会对原生指针自动解引用；若要遍历指针指向的数组或容器，请显式写 `for (x in *ptr)`。

### 带标签跳转（`LabeledStmt`）

循环和 `switch` 均可附加标签 `label:`，用 `break label;` 或 `continue label;` 精准控制外层循环（`continue label;` 只能指向循环，不能指向 `switch`）：

```ink
func findPair(matrix: slice[array[i32, 3]], target: i32) -> i32 {
    var found: i32 = -1;
    search: for (r: usize in 0..matrix.len()) {
        for (c: usize in 0..3) {
            if (matrix[r][c] == target) {
                found = cast[i32](r * 3 + c);
                break search;
            }
        }
    }
    return found;
}
```

---

## 3.4 函数定义、默认实参、命名实参与重载

### 基本声明、默认实参与命名实参

函数必须显式标注所有形参类型和返回类型（无返回值时写 `-> void`）：

```ink
func connect(host: string, port: u16 = 8080, useTls: bool = false) -> string {
    return host + ":" + port.toString() + (if (useTls) " (TLS)" else "");
}

func demoCalls() -> void {
    _ = connect("localhost");                            // port=8080, useTls=false
    _ = connect("example.com", useTls = true);           // 命名实参跳过中间默认参数
    _ = connect(useTls = true, host = "api.ink", port = 443); // 命名实参可任意顺序
}
```

**参数绑定与求值顺序规则**（详见 [`basic-exec-order`](../semantic/01-basic-concepts.md#basic-exec-order) 与 [`call-overload-viable`](../semantic/04-calls-and-lifecycle.md#call-overload-viable)）：
- 位置实参必须出现在命名实参之前；一旦出现首个 `name = expr`，后续实参都必须是命名实参。
- 实参严格按**源码从左到右顺序**求值，省略的默认实参随后按形参声明顺序求值（每次省略时在调用点重新求值，默认值表达式中不可引用同一签名的其他形参）。
- 如果不希望某个参数在调用点被命名，可以把形参名写成匿名 `_`（例如 `func tag(_: i32) -> void`）。

### 函数重载规则

Ink 支持同作用域函数重载，但严格限定哪些维度可以区分重载（详见 [`basic-overload-dims`](../semantic/01-basic-concepts.md#basic-overload-dims) 与 [`basic-overload-excluded`](../semantic/01-basic-concepts.md#basic-overload-excluded)）：

| 可区分重载的维度 | 不可区分重载（会报冲突编译错误） |
| --- | --- |
| 形参数量 | 仅返回类型不同 |
| 形参静态类型 | 仅非 `self` 传递模式不同（`T` vs `&T` vs `&const T`） |
| **命名形参标签**（如同名 `temperature(celsius: f64)` vs `temperature(fahrenheit: f64)`，或 `angle(deg: f64)` vs `angle(rad: f64)`；匿名形参 `_` 不携带标签） | 仅默认实参不同 |
| 模板形参个数/顺序/种类 | 仅 `comptime`/`async`/`#[virtual]` 等修饰符不同 |
| 实例方法接收者 `&self` vs `&const self` | 仅 `static func f(x: S)` 与 `func f(&self)` 冲突 |

```ink
// 利用命名形参标签区分同类型重载，清晰又安全！
func makeAngle(deg: f64) -> f64 { return deg; }
func makeAngle(rad: f64) -> f64 { return rad * 57.2957795; }

func demoAngles() -> void {
    const a = makeAngle(deg = 90.0);
    const b = makeAngle(rad = 1.5707963);
    _ = (a, b);
}
```

### 局部函数（`LocalFuncDecl`）

函数内部可以定义辅助函数。注意：局部函数在同块内**不可重载**，且**不能捕获外层运行期局部变量**或 `comptime var`（跨过局部函数边界时，外层局部**值绑定**仅限 `comptime const` 可用，外层局部类型/别名/模板参数与模块顶层声明均可正常访问；需要捕获运行期局部变量时请使用第 7 章的 `lambda` 闭包）：

```ink
func sumSquares(n: i32) -> i32 {
    func square(x: i32) -> i32 {
        return x * x;
    }

    var acc: i32 = 0;
    for (i: i32 in 1..=n) {
        acc += square(i);
    }
    return acc;
}
```

---

## 3.5 参数传递模式初览：值、`&T` 与 `&const T`

Ink 的传参模式完全由**形参签名**决定——**调用点不写 `&`**（与 C++ 类似，不同于 C/Rust 指针传参；调用点写 `&x` 传递的是原生指针 `*T`！详见 [`call-arg-syntax`](../semantic/04-calls-and-lifecycle.md#call-arg-syntax)）：

```ink
func addOne(x: &i32) -> void {           // 可变引用：直接原地修改调用方变量
    x += 1;
}

func preview(s: &const string) -> usize { // 只读引用：零拷贝借用，也可接收临时右值
    return s.len();
}

func main() -> i32 {
    var counter: i32 = 10;
    addOne(counter);                     // OK：直接传 counter，不要写 addOne(&counter)！
    // addOne(&counter);                 // 编译错误：&counter 的类型是 *i32，不是 &i32

    const msg = "hello";
    _ = preview(msg);                    // OK：零拷贝借用 msg
    _ = preview("temp " + msg);          // OK：&const T 可直接绑定临时右值
    return counter;                      // 返回 11
}
```

记住三条黄金规则（第 6 章会进一步深入）：
1. **`T`（按值）**：传入独立副本或移交所有权。
2. **`&T`（可变引用）**：只能直接绑定到已初始化、对齐的 `MutablePlace`，**禁止声明默认实参**（[`call-param-ref`](../semantic/04-calls-and-lifecycle.md#call-param-ref)）。
3. **`&const T`（只读引用）**：接受任意左值与右值，同类型优先零拷贝直接绑定（[`call-param-const-ref`](../semantic/04-calls-and-lifecycle.md#call-param-const-ref)）。

---

## 3.6 `#[noreturn]` 与静态发散

如果一个函数保证绝不正常返回（例如触发恐慌 `std.debug.panic`、终止进程或进入无 `break` 的无限循环），可以标注 [`#[noreturn]`](../semantic/05-expressions-and-flow.md#flow-noreturn)（返回类型必须为 `void`）。

编译器利用结构化控制流识别静态发散表达式（包括直接调用 `#[noreturn]` 函数、省略条件或字面量 `true` 且无可达 `break` 的循环、以及全分支发散的 `if`/`switch`），因此在非 `void` 函数的分支中无需补无意义的伪 `return`：

```ink
// 需在 ink.toml 的 [dependencies] 中声明 "std.debug" = { sysroot = true }
from std.debug import panic;

#[noreturn]
func failFast(reason: &const string) -> void {
    panic(reason);
}

func requirePositive(x: i32) -> i32 {
    // IfExpr 的 else 分支静态发散，整个表达式仍推导为 i32
    return if (x > 0) x else failFast("x must be positive");
}
```

> [!NOTE]
> Ink **没有** `never` 底类型，也不对普通条件做通用常量折叠来判断可达性（例如 `while (1 == 1) {}` 仍不被视为静态不可落出，必须写 `while (true) {}` 或 `for (;;) {}`）。把 `#[noreturn]` 函数转成函数值 `func() -> void` 后，间接调用也不再具有静态发散属性。

---

## 3.7 常见陷阱速查

| 误区 | 阶段与原因 | 正确做法 |
| --- | --- | --- |
| 写 `else if (...)` | 语法错误 | 使用关键字 `elif (...)` |
| `if (ptr)` 或 `while (count)` | 语义编译错误：条件必须为 `bool` | 写 `if (ptr != nullptr)`、`while (count != 0)` |
| 在 `addOne(x: &i32)` 调用处写 `addOne(&n)` | 语义编译错误：`&n` 产出 `*i32` 指针 | 直接写 `addOne(n)` |
| 忘记给 `for (x in arr)` 加 `&` 却试图写 `x = 1;` | 语义编译错误：无修饰绑定默认为只读 `const` | 改原元素写 `for (&x in arr)`，改副本写 `for (var x in arr)` |
| `switch` 枚举时漏掉某个 `case` 且无 `default` | 语义编译错误：枚举 `switch` 必须穷举 | 补全全部变体，或显式写 `default: {}` |
| 在 `LocalFuncDecl` 中直接读外层局部变量 `var x` | 语义编译错误：局部函数不可捕获运行期局部 | 改用参数传入，或改用第 7 章的 `lambda[&x]` |

---

## 3.8 动手练习

1. 编写一个 `fizzBuzz(n: i32) -> string` 函数，用 `if` / `elif` / `else` 与 `switch` 分别实现，并在 `main` 中用 `for (i: i32 in 1..=20)` 打印结果。
2. 写一个 `swapIfGreater(a: &i32, b: &i32) -> bool` 函数：当 `a > b` 时交换两数并返回 `true`，否则返回 `false`。在 `main` 中调用并验证原变量已被修改。
3. 使用同参数量、同类型的命名实参重载设计一对 `makePoint(x: f64, y: f64) -> tuple[f64, f64]` 与 `makePoint(r: f64, theta: f64) -> tuple[f64, f64]` 函数（将直角坐标或极坐标规范化为 `(x, y)`），尝试以不同顺序传命名实参调用它们。

---

## 规范参考

- [前置初始化 `flow-if-init`](../semantic/05-expressions-and-flow.md#flow-if-init)、[分支表达式 `branch-result-type`](../semantic/05-expressions-and-flow.md#branch-result-type) 与 [类型统一 `branch-unify`](../semantic/05-expressions-and-flow.md#branch-unify)
- [`switch` 语义 `flow-switch`](../semantic/05-expressions-and-flow.md#flow-switch)
- [`for-in` 迭代 `iter-for-in`](../semantic/05-expressions-and-flow.md#iter-for-in) 与 [经典循环 `flow-for-classic`](../semantic/05-expressions-and-flow.md#flow-for-classic)
- [`#[noreturn]` 与静态发散 `flow-noreturn`](../semantic/05-expressions-and-flow.md#flow-noreturn)
- [参数传递与重载决议](../semantic/04-calls-and-lifecycle.md#call-arg-syntax)、[重载维度 `basic-overload-dims`](../semantic/01-basic-concepts.md#basic-overload-dims) 与 [求值顺序 `basic-exec-order`](../semantic/01-basic-concepts.md#basic-exec-order)

---

上一章：[第 02 章：变量、基础类型与运算符](02-variables-types-and-operators.md) ｜ 下一章：[第 04 章：模块、包管理与日常工程工具链](04-modules-packages-and-toolchain.md)
