# 第 05 章：结构体、枚举、联合体与错误处理

**学习目标**：
- 熟练定义和使用 `struct`，理解合成逐字段构造器、三种 `self` 接收者、`static` 成员与 `Self`。
- 掌握透明类型别名 `using` 的行为。
- 掌握 Ink 的纯标量 `enum` 与无标签 `union`（含活跃字段切换与平凡联合体规则）。
- 彻底掌握 Ink 无异常设计下的错误处理体系：`optional[T]`、`Result[T, E]`、`Error` 接口与 `panic` 的使用边界。

**前置知识**：[第 04 章：模块、包管理与日常工程工具链](04-modules-packages-and-toolchain.md)。

---

## 5.1 结构体（`struct`）

`struct` 是 Ink 中最核心的值类型数据容器：直接内联存储、零 `vptr` 开销、可实现 `interface`（第 8 章），且默认按值语义管理生命周期（详见 [`mem-struct-value`](../semantic/03-memory-and-ownership.md#mem-struct-value)）。

```ink
from std.io import printlnFmt;

public struct Point {
    public var x: f64 = 0.0;
    public var y: f64 = 0.0;

    // 静态工厂方法：使用 Self 指代当前类型 Point
    public static func origin() -> Self {
        return Self(0.0, 0.0);
    }

    // 只读借用接收者（&const self）：可在 const 与 var 实例上调用
    public func distSquared(&const self) -> f64 {
        return self.x * self.x + self.y * self.y;
    }

    // 可变借用接收者（&self）：原地修改字段，要求调用对象为 var（MutablePlace）
    public func translate(&self, dx: f64, dy: f64) -> void {
        self.x += dx;
        self.y += dy;
    }

    // 按值接收者（self）：接收副本或移动进来的所有权
    public func moved(self, dx: f64, dy: f64) -> Self {
        return Self(self.x + dx, self.y + dy);
    }
}

func main() -> i32 {
    // 未自定义 __construct__ 时，编译器自动合成逐字段构造器（支持位置与命名实参）
    var p = Point(x = 3.0, y = 4.0);
    p.translate(1.0, -1.0);
    const q = Point.origin();
    printlnFmt("p=({}, {}), d2={}, q.x={}", p.x, p.y, p.distSquared(), q.x);
    return 0;
}
```

### 合成逐字段构造器的细节

当 `struct` 未声明自定义 `__construct__` 时，编译器按声明顺序自动合成构造器（详见 [`init-default-synth`](../semantic/04-calls-and-lifecycle.md#init-default-synth)）：
- 参与形参列表的字段为：**全部 `var` 字段**（保留内联默认值）以及**没有内联默认值的 `const` 字段**。
- 带有内联默认值的 `const` 字段（例如 `const version: i32 = 1;`）不进入合成构造器形参，而是在构造时自动按默认值初始化。
- 合成构造器的可见性取结构体与所有形参字段可见性的交集（只要存在参与形参列表的 `private` 字段——包括带默认值的 `private var`——跨模块就无法直接调用合成构造器，可提供 `public static func` 工厂或显式 `public func __construct__`）。
- 结构体中可声明 `static var`、`static const` 和 `static comptime const`，也可嵌套定义子类型和 `using` 别名（嵌套类型不隐式捕获外层 `self`，详见 [`basic-decl-context`](../semantic/01-basic-concepts.md#basic-decl-context)）。

### 透明类型别名：`using`

`using Alias = TargetType;` 创建**完全透明**的类型别名（[`type-alias-using`](../semantic/02-types-and-conversions.md#type-alias-using)），不产生新名义类型——可用于变量、构造器调用（`Alias(...)`）、枚举变体访问、泛型、`is` 与重载中完全等价于原类型：

```ink
public using UserId = u64;
public using ByteSlice = slice[u8];
```

---

## 5.2 枚举（`enum`）：纯标量判别值

> [!IMPORTANT]
> 与 Rust / Swift 的代数数据类型（Tagged Union）不同，Ink 的 [`enum`](../semantic/02-types-and-conversions.md#type-enum-discriminant) 是**纯标量整数判别值枚举**——禁止声明实例字段，变体不直接携带载荷数据。需要带载荷的多态变体时，常见模式是 `enum` 标签 + `union` 存储（就像标准库 `optional[T]` 和 `Result[T, E]` 的实现那样）或使用 `interface` / `class`。

```ink
#[tag(u16)]                      // 可选：固定判别值定型与底层存储类型（未指定且无 #[repr("C")] 时自动选用最小固定宽度整型）
public enum HttpStatus {
    case Ok = 200;
    case Created;                // 自动递增为 201
    case NotFound = 404, ServerError = 500;

    public func isSuccess(&const self) -> bool {
        const code = cast[u16](self); // &const self 是透明引用，无需解引用 *
        return code >= 200 && code < 300;
    }
}

func describe(st: HttpStatus) -> string {
    switch (st) {                // enum 无 default 时必须穷举全部变体！
        case HttpStatus.Ok: { return "OK"; }
        case HttpStatus.Created: { return "Created"; }
        case HttpStatus.NotFound: { return "Not Found"; }
        case HttpStatus.ServerError: { return "Server Error"; }
    }
}
```

几点需要注意：
- **所有变体判别值必须唯一**；若需别名，用 `public static comptime const Success: Self = Self.Ok;`。
- `enum` 变体恒继承宿主 `enum` 的可见性，无需也不能写 `public case`。
- 内置支持 `==`、`!=`（禁止手写 `__eq__`）以及 `cast[IntType](e)` 转为整数；**没有内置的 `cast[Enum](int)`**（若需安全转换，请写 `switch` 或 `static func fromCode(...) -> optional[Self]`，防止非法位模式触发 UB）。

---

## 5.3 联合体（`union`）：无标签共享存储

[`union`](../semantic/03-memory-and-ownership.md#mem-union-pod) 的所有实例字段均位于偏移 `0`、共享同一块内存，且**不带运行期判别标签**（由外层结构体自行维护标签，例如 `optional[T]` 中的 `engaged: bool`）。

### 构造与切换活跃字段

```ink
union NumberBox {
    var i: i64 = 0;   // 最多允许一个字段提供内联默认值
    var f: f64;
}

func unionDemo() -> f64 {
    var box = NumberBox();          // 激活带默认值的字段 i (= 0)
    var box2 = NumberBox(i = 42);   // 命名字段构造，激活 i
    box2.i = 100;                   // 更新已活跃的字段 i

    // 切换活跃字段必须使用 placement new：new[&u.field] T(...)
    _ = new[&box2.f] f64(3.14);     // 此时活跃字段变为 f（若旧字段非平凡可析构或不可移动，切换前须先显式 __deinit__ 或合法移出！）
    _ = box;
    return box2.f;
}
```

### 平凡按位可拷贝联合体 vs 含 RAII 字段的联合体

- **平凡联合体**（[`mem-union-plain`](../semantic/03-memory-and-ownership.md#mem-union-plain)）：全部字段均为内置标量（不含 `enum`）、单槽原生数据指针（或非 Ink ABI 单槽裸函数指针）或由它们递归组成的无 `const` 字段、无内部可变性且可合成拷贝的 `struct`/`union`/`array` 时，支持整值拷贝，且在运行期允许以只读方式重叠读取另一字段（但在编译期仍禁止借联合体做类型双关，请改用 `bitCast`）。
- **含 RAII 字段的联合体**：允许存放 `string`、`List[T]` 甚至 `#[nonmovable]` 类型，但**联合体不会自动析构其活跃字段**——持有者必须在覆盖或销毁前手动调用 `u.field.__deinit__()` 或 `move(u.field)`（这就是 `optional[T].reset()` 做的事情，见 [`docs/std/optional.md`](../std/optional.md#可选值)）。

---

## 5.4 Ink 的错误处理哲学：无异常，显式表达失败

Ink **没有 C++ / Java 风格的异常（`try`/`catch`/`throw`）**。一切失败按性质清晰分为三类：

| 失败类型 | 适用场景 | Ink 惯用手段 |
| --- | --- | --- |
| **值可能缺失** | 查找未命中、队列为空、可选配置项 | `optional[T]`（`std.builtin`，Prelude 自带） |
| **可恢复的业务/系统错误** | 文件不存在、解析格式错误、网络超时 | `Result[T, E]`（`from std.core import Result;`） |
| **不可恢复的程序 Bug / 契约违约** | 不变量被破坏、数组越界、对空 `optional` 强行取值 | `std.debug.panic(...)`（上层标准库，需配置 `sysroot = true` 并导入）或语言确定性陷阱（Trap） |

### 1. 使用 `optional[T]` 处理“有值 / 无值”

[`optional[T]`](../semantic/02-types-and-conversions.md#type-optional) 是一个普通泛型结构体（不是魔法可空语法糖），**不会从 `T` 隐式包装，也不支持 `?.` / `orelse`（它们专用于指针）**。这种显式设计保证了 `optional[*i32]()`（无值）与 `optional[*i32](nullptr)`（有值且值为空指针）严格区分！

```ink
from std.io import printlnFmt;

func findIndex(xs: slice[i32], target: i32) -> optional[usize] {
    for (i: usize in 0..xs.len()) {
        if (xs[i] == target) {
            return optional[usize](i); // 显式构造有值 optional
        }
    }
    return optional[usize]();          // 显式构造无值 optional
}

func demoOptional() -> void {
    const data: array[i32, 3] = [10, 20, 30];
    var found = findIndex(data, 20);

    if (found.hasValue()) {
        printlnFmt("Found at index {}", found.value()); // .value() 返回 &const usize
    }

    // 也可以取指针配合 if 初始化头安全解包：
    if (const ptr = found.asPtr(); ptr != nullptr) {
        printlnFmt("Via pointer: {}", *ptr);
    }

    // 取出所有权（会令 found 变为空）或提供默认值：
    const idx = found.take();                           // 此时 found.hasValue() == false
    const fallback = findIndex(data, 99).valueOr(0);
    printlnFmt("taken = {}, fallback = {}", idx, fallback);
}
```

> [!CAUTION]
> 对空 `optional[T]` 直接调用 `.value()` 或 `.take()` 会触发**确定性运行期陷阱**（在 `comptime` 中为编译错误）。务必先检查 `hasValue()`，或使用 `asPtr()` / `valueOr(...)`。

### 2. 使用 `Result[T, E]` 与 `Error` 处理可恢复错误

[`Result[T, E]`](../std/core.md#基础协议与结果类型) 需要从 `std.core` 导入（`from std.core import Result, Error;`）。当操作成功但不产出具体数据时，使用 `Result[tuple[], MyError]` 并返回 `Result[tuple[], MyError].ok(())`。

```ink
from std.core import Error, Result;
from std.io import printlnFmt;

public enum ParseErrKind {
    case Empty, Negative, OutOfRange;
}

public struct AgeError : Error {
    public const kind: ParseErrKind;
    public const msg: string;

    public func message(&const self) -> string { return self.msg; }
    public func code(&const self) -> i32 { return cast[i32](self.kind); }
}

func validateAge(raw: i32) -> Result[u8, AgeError] {
    if (raw < 0) {
        return Result[u8, AgeError].err(AgeError(ParseErrKind.Negative, "age cannot be negative"));
    }
    if (raw > 150) {
        return Result[u8, AgeError].err(AgeError(ParseErrKind.OutOfRange, "age exceeds 150"));
    }
    return Result[u8, AgeError].ok(cast[u8](raw));
}

func main() -> i32 {
    var r = validateAge(25);
    if (r.isOk()) {
        printlnFmt("Valid age: {}", r.take());
    } else {
        const e: &const AgeError = r.error();
        printlnFmt("Error [{}]: {}", e.code(), e.message());
    }

    // 函数式链式组合：map / valueOr
    const nextAge = validateAge(25).map(lambda(a: u8) -> u8 => a + 1).valueOr(0);
    printlnFmt("Next year: {}", nextAge);
    return 0;
}
```

### 3. 何时使用 `panic`？

`std.debug.panic("msg")`（以及 `assert`、`unreachable`、`todo`，见 [`std.debug`](../std/io_and_fmt.md#调试恐慌与回溯stddebug)；属上层标准库，工程中须在 `ink.toml` 添加 `"std.debug" = { sysroot = true }` 并显式 `import std.debug;` 或 `from std.debug import panic;`）用于**调用者无法恢复的程序错误**，它会向 stderr 打印消息并立即中止进程（不保证执行栈展开清理）。凡是来自外部输入（文件、网络、用户输入）的可预期失败，都应返回 `Result[T, E]` 或 `optional[T]`。

---

## 5.5 常见陷阱速查

| 误区 | 阶段与原因 | 正确做法 |
| --- | --- | --- |
| 在 `enum` 中写带载荷变体 `case Ok(i32)` | 语法错误：`enum` 仅支持纯标量整数判别值 | 使用 `struct` + `enum` 标签 + `union`，或直接用 `Result`/`optional` |
| 直接返回 `42` 给 `-> optional[i32]` 函数 | 语义编译错误：`optional[T]` 禁止隐式包装 | 显式写 `return optional[i32](42);` |
| 对 `optional[T]` 使用 `opt?.x` 或 `opt orelse 0` | 语义编译错误：`?.` / `orelse` 仅作用于原生指针 | 使用 `opt.hasValue()` / `opt.asPtr()` / `opt.valueOr(0)` |
| 写 `Result[void, IoError]` | 语义编译错误：`void` 不能作值类型字段 | 改用 `Result[tuple[], IoError]` 并返回 `.ok(())` |
| 不 `import` 就直接写 `Result` | 语义编译错误：`Result` 不在无限定 Prelude 中 | 加 `from std.core import Result;` 或写 `std.core.Result` |
| 用 `u.b = 1.0;` 切换联合体活跃字段 | 运行期 UB（`comptime` 编译错误）：普通赋值只更新已活跃字段 | 切换活跃字段必须用 `_ = new[&u.b] f64(1.0);` |

---

## 5.6 动手练习

1. 定义一个 `struct BankAccount`，包含 `public const owner: string` 和 `private var balance: i64 = 0`，提供 `deposit`、`withdraw(&self, amount: i64) -> Result[i64, string]`（余额不足或金额非正时返回 `err`）和只读查询方法 `currentBalance(&const self) -> i64`（注意：同一类型内字段与方法共享命名空间，方法不能与字段 `balance` 同名）。
2. 定义一个 `#[tag(u8)] enum LogLevel { case Debug, Info, Warn, Error; }`，为它编写 `label(&const self) -> string` 方法，并用穷举 `switch` 实现。
3. 编写一个 `safeDivide(a: i64, b: i64) -> optional[i64]` 函数（除数为 0 时返回空 `optional`，避免运行期除零陷阱），并在 `main` 中演示 `hasValue()`、`asPtr()` 和 `valueOr()` 三种消费方式。

---

## 规范参考

- [结构体值语义 `mem-struct-value`](../semantic/03-memory-and-ownership.md#mem-struct-value) 与 [合成构造器 `init-default-synth`](../semantic/04-calls-and-lifecycle.md#init-default-synth)
- [透明别名 `type-alias-using`](../semantic/02-types-and-conversions.md#type-alias-using) 与 [枚举判别值 `type-enum-discriminant`](../semantic/02-types-and-conversions.md#type-enum-discriminant)
- [联合体寿命 `mem-union-pod`](../semantic/03-memory-and-ownership.md#mem-union-pod) 与 [平凡联合体 `mem-union-plain`](../semantic/03-memory-and-ownership.md#mem-union-plain)
- [可选值语言绑定 `type-optional`](../semantic/02-types-and-conversions.md#type-optional) 与 [`std.builtin.optional`](../std/optional.md#可选值)
- [`std.core.Result` 与 `Error`](../std/core.md#基础协议与结果类型)

---

上一章：[第 04 章：模块、包管理与日常工程工具链](04-modules-packages-and-toolchain.md) ｜ 下一章：[第 06 章：内存模型、所有权、RAII 与生命周期](06-ownership-memory-and-lifecycle.md)
