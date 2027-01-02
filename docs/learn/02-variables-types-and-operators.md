# 第 02 章：变量、基础类型与运算符

**学习目标**：
- 掌握 `var` 与 `const` 的区别、局部类型推导、同块遮蔽（Shadowing）与 `_` 忽略绑定。
- 熟悉 Ink 全部内置标量类型、`void` 与空元组 `tuple[]` 的分工。
- 理解字面量规则、`comptime_int` 精确计算、为什么禁止隐式数值转换，以及 `cast[T]` / `bitCast[T]` 的语义。
- 掌握整数回绕、除零陷阱与移位规则，学会使用 `std.core` 的检查/饱和算术方法。
- 初识内置复合类型：元组 `tuple`、定长数组 `array[T, N]`、切片 `slice[T]`/`mut_slice[T]`、字符串 `string` 与范围 `Range`。

**前置知识**：[第 01 章：环境准备与第一个 Ink 程序](01-getting-started.md)。

---

## 2.1 变量与常量：`var`、`const` 与遮蔽

在函数体内部，Ink 提供两种局部绑定关键字：
- **`var`**：可变绑定，允许重新赋值或修改其内部字段。
- **`const`**：不可变绑定；对于拥有数据的局部变量（结构体、数组、数值等），`const` 是**深度只读**的——既不能重新绑定，也不能修改其内联字段或元素（详见 [`place-const-value`](../semantic/03-memory-and-ownership.md#place-const-value)）。

```ink
from std.io import printlnFmt;

func main() -> i32 {
    var count: i32 = 1;       // 显式类型标注 + 可变
    count += 2;               // OK: count 变为 3

    const limit = 10;         // 省略标注：未定型整数默认推导为 i64
    // limit = 20;            // 编译错误（语义）：不能向 ConstPlace 赋值

    // 延迟初始化：非引用局部变量可先声明、后赋值，但使用前必须确定已初始化
    const label: string;
    label = "ready";          // 首次初始化，OK
    // label = "again";       // 编译错误（语义）：const 不能二次赋值

    // 同块遮蔽：允许后声明的局部变量遮蔽先前的同名值绑定，且可改变类型
    const count = count.toString(); // 右侧 count 仍是旧的 i32（3），新 count 是 string
    printlnFmt("count = {}, limit = {}, label = {}", count, limit, label);
    return 0;
}
```

几个要点：
- **单条语句可声明多个绑定**：`var a: i32 = 1, b = a + 2;` 从左到右依次生效。
- **忽略与丢弃 `_`**：
  - `_ = expr;` 求值 `expr` 并丢弃结果（对左值只检查可读性，不拷贝也不移动）。
  - `var _ = expr;` / `const _ = expr;` 创建一个**匿名拥有槽位**，存活到当前块结束再析构（在第 16 章持有互斥锁守卫时会非常关键！详见 [`place-category`](../semantic/03-memory-and-ownership.md#place-category)）。
- **模块顶层与静态变量必须写类型和初值**：与局部变量不同，模块顶层 `var` / `const` 禁止省略类型标注，也禁止省略初值（`#[linkImport]` 导入的外部全局变量除外，详见 [`basic-global-init`](../semantic/01-basic-concepts.md#basic-global-init)）。

---

## 2.2 内置标量类型与 `void`

Ink 的内置[标量类型](../semantic/02-types-and-conversions.md#type-builtin-scalar)设计得非常克制、清晰：

| 分类 | 类型 | 说明 |
| --- | --- | --- |
| 有符号定宽整数 | `i8`、`i16`、`i32`、`i64` | 二进制补码表示（无 `i128`） |
| 无符号定宽整数 | `u8`、`u16`、`u32`、`u64` | 无符号二进制整数（无 `u128`） |
| 指针宽度整数 | `isize`、`usize` | 32 位目标为 32 位，64 位目标为 64 位；下标与长度统一使用 `usize` |
| IEEE 754 浮点数 | `f32`、`f64` | 单精度 32 位 / 双精度 64 位，默认舍入到偶数 |
| 布尔与字符 | `bool`、`char` | `bool` 占 1 字节；`char` 是 4 字节 Unicode 标量值（`U+0000..=U+D7FF` 或 `U+E000..=U+10FFFF`） |
| 无返回值标记 | `void` | 仅表示函数“不返回值”，**不是**一等值类型 |

> [!IMPORTANT]
> **`isize` / `usize` 是独立名义类型**：即使在 64 位平台上，`usize` 也不等于 `u64`，`isize` 也不等于 `i64`，彼此之间必须显式转换。

**为什么 `void` 不能作变量或字段类型？**
在 Ink 中，[`void`](../semantic/02-types-and-conversions.md#type-void) 只代表“没有返回值”，不能写 `var x: void;`、`*void` 或 `Result[void, IoError]`：
- 需要“无内容的值占位符”（例如成功但不带数据的 `Result`）时，使用**空元组 `tuple[]`**，其唯一值是 `()`。
- 需要通用无类型原始字节指针时，使用 `*u8` 或 `*const u8`（FFI 中亦可使用 `std.ffi.CVoidPtr`）。

所有内置整数和浮点类型都通过 `std.core` 自动拥有上下界和位宽常量（详见[数值扩展](../std/numeric.md#整数上下界)）：

```ink
const maxU32: u32 = u32.MAX;       // 4294967295
const minI8: i8 = i8.MIN;          // -128
const bits: u32 = i64.BITS;        // 64
const inf: f64 = f64.INF;
const nan: f64 = f64.NAN;
```

---

## 2.3 字面量规则与 `comptime_int`

### 常见字面量写法与词法陷阱

```ink
const dec = 42;            // 十进制（允许前导零，如 0009 仍是十进制！）
const bin = 0b1010;        // 二进制
const oct = 0o755;         // 八进制
const hex = 0xDEAD;        // 十六进制
const flt = 3.14159;       // 浮点数（科学记数法如 1.5e-3）
const ch = '中';            // 单个 Unicode 标量值（允许 emoji 如 '😀'）
const ok = true;           // bool

// 字符串：普通、原始 r"..."、多行 """..."""、原始多行 r"""..."""
const normal = "line1\nline2\t\u0041\N{SNOWMAN}";
const rawPath = r"C:\Users\ink\docs";
const poem = """
第一行
第二行
""";
```

> [!WARNING]
> **三个极易踩坑的词法规则**：
> 1. **禁止数字下划线分隔符**（详见[数值禁止形态](../Ink-Lexical-Rules.md#53-禁止形态与不回退错误边界)）：`1_000_000` 会报**词法错误**！直接写 `1000000`。
> 2. **禁止数字类型后缀**（同见[数值禁止形态](../Ink-Lexical-Rules.md#53-禁止形态与不回退错误边界)）：`1u32`、`2.5f32` 会报**词法错误**！请通过变量类型标注或 `cast[u32](1)` 定型。
> 3. **字符字面量严格按 Unicode 标量值计数**：`'a'`、`'😀'` 合法，但由两个码点组合的 `'e\u0301'` 或国旗 emoji 会报**词法错误**（详见[字符字面量](../Ink-Lexical-Rules.md#7-字符字面量char_literal)）。

### 未定型数字的 256 位精确求值

纯由未定型整数字面量构成的常量表达式（内部称为 `comptime_int`）会在**256 位有符号精确整数**范围内先算完，再按目标类型做范围校验（详见 [`conv-implicit-literal`](../semantic/02-types-and-conversions.md#conv-implicit-literal)）：

```ink
const mask: u8 = (1 << 8) - 1;    // 先精确算出 256 - 1 = 255，落入 u8 范围 -> OK!
// const overflow: i8 = 127 + 1;  // 编译错误：128 超出 i8 范围 [-128, 127]
// const badFloat: f64 = 1;       // 编译错误：整数字面量不能直接定型为浮点，应写 1.0
```

当上下文没有提供期望类型时（如 `const n = 10;`、`const pi = 3.14;`），未定型整数默认定型为 **`i64`**，未定型浮点默认定型为 **`f64`**（详见 [`type-literal-default`](../semantic/02-types-and-conversions.md#type-literal-default)）。

---

## 2.4 显式类型转换：为什么没有 `as` 强转

Ink 奉行**零隐式数值转换**原则（[`conv-numeric-explicit`](../semantic/02-types-and-conversions.md#conv-numeric-explicit)）：即使是 `i32` 到 `i64`、`f32` 到 `f64` 或 `i32` 到 `f64`，也必须显式转换。

而且，**`as` 在 Ink 中不是类型转换运算符**（`as` 仅用于 `import` 别名）。所有显式转换都使用编译器内置特殊形式：

| 转换原语 | 用途 | 关键语义 |
| --- | --- | --- |
| `cast[T](x)` | 常规数值、字符、枚举、向上转型、用户 `__cast_from__` | 整数缩窄截断低位、拓宽按源类型做符号扩展或零扩展；**浮点转整数为向零饱和截断**（`NaN -> 0`，超界钳位到 `T.MIN`/`T.MAX`，无陷阱无 UB！） |
| `bitCast[T](x)` | 等位宽数值标量位模式重解释 | 如 `f32 <-> u32`、`f64 <-> u64`、`i32 <-> u32`（`isize`/`usize` 只能互转；**禁止**用于 `bool`、`char`、`enum`） |
| `dynCast[P](p)` | 多态指针向下转型 / 跨接口转型 | 失败返回 `nullptr`（第 8 章详解） |
| `checkCast[T](x)` | 带检查的指针非空/多态转型 | 失败触发确定性运行期陷阱（第 8 章详解） |
| `constCast[P](p)` | 指针增删顶层 `const` | 仅运行期（第 6 章详解） |
| `ptrCast[P](p)` | 单槽原生指针类型重解释 | 不得去 `const`、不得用于 `*Interface`（第 6 章详解） |

```ink
const a: i32 = -5;
const b: i64 = cast[i64](a);          // 符号扩展为 -5
const c: u8 = cast[u8](258);          // 未定型整数在 cast[u8] 中直接截断低 8 位 -> 2
const d: i32 = cast[i32](3.9);        // 浮点向零截断 -> 3
const sat: i8 = cast[i8](999.0);      // 饱和钳位 -> 127（i8.MAX），无 UB
const flagInt: i32 = cast[i32](true); // bool -> 整数允许 -> 1
// const badBool = cast[bool](1);     // 编译错误：禁止整数转 bool，请写 x != 0
const bits: u32 = bitCast[u32](cast[f32](1.0)); // 0x3F800000
```

> [!TIP]
> `char` 转整数可用 `cast[u32](ch)`；整数转 `char` 时只有 `u8` 支持 `cast[char](byteVal)`，其他整数（如 `u32`）请使用安全的 `char.fromU32(code)`（返回 `optional[char]`，详见[字符构造](../std/numeric.md#字符构造)）。

---

## 2.5 运算符、整数溢出与安全算术

### 运算符优先级速览（从高到低）

| 优先级 | 运算符 | 说明 |
| --- | --- | --- |
| 1（最高） | `f(...)`、`a[i]`、`a.m`、`p->m`、`p?.m` | 后缀操作 |
| 2 | `+`、`-`、`!`、`~`、`*`、`&`、`delete`、`await` | 一元前缀 |
| 3 | `*`、`/`、`%` | 乘、除、取余（浮点**不支持** `%`，用 `std.math` 的 `fmod`） |
| 4 | `+`、`-` | 加、减（`string` 支持 `+` 拼接） |
| 5 | `<<`、`>>` | 移位 |
| 6 | `&` → `^` → `\|` | 按位与、按位异或、按位或（仅整数） |
| 7 | `..`、`..=` | 范围构造（不可连写） |
| 8 | `==`、`!=`、`<`、`<=`、`>`、`>=`、`in`、`!in`、`is`、`!is` | 比较与类型测试（**不可连写**，不能写 `a < b < c`） |
| 9 | `&&` → `\|\|` | 逻辑与、逻辑或（短路求值，操作数必须为 `bool`） |
| 10 | `orelse` | 指针空值回退（第 6 章详解） |
| 11（最低） | `if (...) ... else ...`、`comptime if`、`lambda` | 作为外层运算的操作数时须加括号 |

**两条重要语法差异**：
- **没有 `++` 和 `--`**：`++x` 或 `--x` 会直接报编译错误（[`op-prefix-signs`](../semantic/05-expressions-and-flow.md#op-prefix-signs)），请写 `x += 1;` 或 `x -= 1;`。
- **赋值是语句，不是表达式**：`=`、`+=` 等属于 `SimpleStmt`，不能连写 `a = b = 0;` 或写进 `if (a = 1)`。

### 整数运算的确定性语义（无 UB）

与 C/C++ 把有符号溢出当作未定义行为不同，Ink 为全部具体整数运算定义了确定性语义（[`arith-int-wrapping`](../semantic/02-types-and-conversions.md#arith-int-wrapping)–[`arith-int-shift`](../semantic/02-types-and-conversions.md#arith-int-shift)）：

- **`+`、`-`、`*` 与有符号一元 `-`**：统一采用**二进制补码回绕**（Wrap），不会触发陷阱也没有 UB。
- **无符号整数禁止一元 `-`**：对 `u32` / `usize` 写 `-x` 是**编译错误**（需回绕取负可写 `0 - x`）。
- **整数 `/` 和 `%`**：向零截断；**除数为 `0` 触发确定性运行期陷阱**（编译期求值中为编译错误）；`T.MIN / -1` 与 `T.MIN % -1` 按补码回绕（分别得 `T.MIN` 与 `0`），不触发陷阱。
- **移位 `<<`、`>>`**：
  - 右操作数可以是任意整数类型；当移位量 `k >= 位宽` 时结果明确（左移与无符号右移为 `0`，有符号右移按符号位扩展为 `0` 或 `-1`）。
  - 移位量 `k < 0` 时：若 `k` 为字面量、纯未定型整数表达式或展开期常量（`comptime const`），类型检查即报**编译错误**；若为普通运行期变量（含普通局部 `const`），运行期触发**确定性运行期陷阱**（在 `comptime` 求值中报编译错误）。

当你希望显式检测溢出或使用饱和算术时，`std.core` 为所有内置整数提供了开箱即用的方法（详见[整数检查运算与位操作](../std/numeric.md#整数检查运算与位操作)）：

```ink
const a: u8 = 250;
const wrapped = a + 10;              // 4（补码回绕）
const sat = a.saturatingAdd(10);     // 255（饱和到 u8.MAX）
const checked = a.checkedAdd(10);    // optional[u8]()（溢出返回空）
const ones = a.countOnes();          // 位操作：统计 1 的个数
```

---

## 2.6 初识内置复合类型

### 1. 元组（`tuple`）

元组把多个不同类型的值打包在一起，通过**编译期常量下标**（`t[0]`、`t[1]`）访问或解构绑定：

```ink
const pair: tuple[i32, string] = (200, "OK");
const code = pair[0];                // 200（下标必须是编译期 usize 常量）
const (status, msg) = pair;          // 元组解构
const single = (42,);                // 单元素元组必须保留尾部逗号，区分 (42) 分组括号
const unit: tuple[] = ();            // 空元组（单元值）

// 解构支持任意位置至多一个剩余模式 rest... 或 ...
const quad = (1, 2, 3, 4);
const (head, middle..., tail) = quad;   // head=1, middle=(2, 3), tail=4
```

### 2. 定长数组（`array[T, N]`）与切片（`slice[T]` / `mut_slice[T]`）

- **`array[T, N]`** 是内联连续存储的定长值类型，长度 `N` 是编译期 `usize` 常量。
- **`slice[T]`**（只读视图）与 **`mut_slice[T]`**（可写视图）是不拥有内存的轻量肥指针 `{ptr, len}`，可直接从数组隐式转换或通过范围切片取得（详见 [`op-indexing-slicing`](../semantic/05-expressions-and-flow.md#op-indexing-slicing)）。

```ink
var nums: array[i32, 4] = [10, 20, 30, 40];
const zeros = [0; 8];                // 重复字面量：推导为 array[i64, 8]
const n = nums.len();                // 4（类型 usize）

// 单元素下标严格要求 usize，运行期越界触发确定性陷阱
nums[1] = 25;
// const bad = nums[cast[i32](0)];   // 编译错误：不能用 i32 作下标

// 范围切片（支持 a..b、a..=b、a..、..b、..=b、.. 六种形式）
const mid: mut_slice[i32] = nums[1..3]; // 借用 [25, 30]（mut_slice 为非拥有视图，const 仅禁止重绑 mid，仍可写元素）
mid[0] = 99;                            // 直接改写原数组 nums[1]！
const all: slice[i32] = nums;           // 数组隐式转为只读切片
```

> [!WARNING]
> **范围变量不会自动推导为 `usize`**：直接写 `nums[1..3]` 时编译器会把 `usize` 下推给 `1` 和 `3`；但如果你先写 `const r = 1..3;`，`r` 会默认定型为 `Range[i64]`，后续写 `nums[r]` 就会报类型错误！应写 `const r: Range[usize] = 1..3;`。

### 3. 字符串（`string`）

[`string`](../semantic/02-types-and-conversions.md#type-string) 是拥有所有权的不可变 UTF-8 值类型：
- 字面量和空串存储在静态只读区，零堆分配；运行期拼接产生的非空串拥有独立堆缓冲区，离开作用域自动释放。
- **禁止直接整数下标 `s[0]`**：UTF-8 是变长编码，按字节访问请用 `s.bytes()`（返回 `slice[u8]`），按 Unicode 字符遍历请用 `s.chars()`（详见[字符串扩展](../std/string.md#字符串扩展)）。
- **拼接不会隐式调用 `toString()`**：`"id=" + 42` 是编译错误，必须显式写 `"id=" + cast[i32](42).toString()`，或使用 `std.fmt.format` / `std.io.printlnFmt`。

```ink
const greeting = "你好, Ink!";
const byteLen = greeting.len();      // UTF-8 字节数：12（非字符数）
const hasInk = "Ink" in greeting;    // true（子串包含查询）
const hasComma = ',' in greeting;    // true（字符包含查询）
const combined = greeting + " #" + byteLen.toString();
```

---

## 2.7 常见陷阱速查

| 误区 | 阶段与原因 | 正确做法 |
| --- | --- | --- |
| `const big = 1_000_000;` 或 `1u32` | 词法错误：禁止数字下划线与类型后缀 | 写 `1000000`、`cast[u32](1)` |
| `const y: i64 = x;`（`x: i32`） | 语义编译错误：禁止隐式数值转换 | 写 `cast[i64](x)` |
| `const x = a as i64;` | 语法错误：`as` 不是转型运算符 | 写 `cast[i64](a)` |
| `++i;` | 语义编译错误：无自增/自减运算符 | 写 `i += 1;` |
| `var u: u32 = 5; var v = -u;` | 语义编译错误：无符号整数禁止一元 `-` | 写 `0 - u` 或先转有符号类型 |
| `arr[idx]` 中 `idx` 为 `i32` | 语义编译错误：内置下标严格要求 `usize` | 将索引定义为 `usize` 或 `cast[usize](idx)` |
| `const s = "count: " + n;` | 语义编译错误：字符串 `+` 要求右侧为 `string` | 写 `"count: " + n.toString()` 或 `std.fmt.format("count: {}", n)` |
| `const bad = arr[99];` | 运行期触发确定性越界陷阱（`comptime` 中为编译错误） | 确保 `idx < arr.len()` |

---

## 2.8 动手练习

1. 声明一个 `array[i32, 5]`，用范围切片取出中间 3 个元素的 `mut_slice[i32]`，把切片内每个元素翻倍后打印整个原数组，验证切片是零拷贝视图。
2. 用 `comptime_int` 精确计算 `(1 << 16) - 1` 并赋值给 `u16`；再尝试给 `u8` 赋 `255 + 1`，观察编译器报出的范围错误。
3. 声明一个 `string` 包含中文与 ASCII 混合文本，分别打印 `s.len()`（字节数）以及通过 `for (ch in s.chars())` 统计出的 Unicode 标量值个数（`for-in` 的完整用法见第 3 章，也可先按第 1 章的 `for` 写法体验）。

---

## 规范参考

- [标量与内置复合类型](../semantic/02-types-and-conversions.md#type-builtin-scalar)、[`void`](../semantic/02-types-and-conversions.md#type-void)、[`string`](../semantic/02-types-and-conversions.md#type-string)、[范围类型](../semantic/02-types-and-conversions.md#type-builtin-range)
- [字面量推导 `type-literal-default`](../semantic/02-types-and-conversions.md#type-literal-default) 与 [未定型数值 `conv-implicit-literal`](../semantic/02-types-and-conversions.md#conv-implicit-literal)
- [显式转换 `cast` / `bitCast`](../semantic/02-types-and-conversions.md#conv-cast)
- [整数回绕、除余与移位规则](../semantic/02-types-and-conversions.md#arith-int-wrapping) 与 [浮点运算](../semantic/02-types-and-conversions.md#arith-float)
- [下标与 6 族切片 `op-indexing-slicing`](../semantic/05-expressions-and-flow.md#op-indexing-slicing)
- [标准库数值扩展](../std/numeric.md#整数上下界)、[字符串扩展](../std/string.md#字符串扩展) 与 [`toString()`](../std/formatting.md#文本格式化)

---

上一章：[第 01 章：环境准备与第一个 Ink 程序](01-getting-started.md) ｜ 下一章：[第 03 章：控制流与函数](03-control-flow-and-functions.md)
