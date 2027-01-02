# 第 12 章：条件编译与编译期计算（Comptime）

**学习目标**：
- 清晰区分 Layer 1 预处理条件编译（`#if`）与 Layer 2+ 编译期分支（`comptime if`）的职责与检查边界。
- 熟练运用 `comptime const`、`comptime var`、`comptime func`、`comptime(expr)` 与 `comptime { ... }`。
- 掌握 `comptime for` 的双路径展开（Path A 编译期值 vs Path B 运行期位置展开）及 `comptime break`/`continue` 语义。
- 理解 `typeof(expr)` 的未求值边界。
- 掌握纯编译期类型（`IsComptimeOnly`）、跨期物化规则、`compileError` 静态断言、编译期文件读取沙箱与资源上限。

**前置知识**：[第 09 章：泛型编程、约束与参数包](09-generics-and-constraints.md)。

---

## 12.1 两层条件编译：`#if` vs `comptime if`

Ink 刻意把“构建配置裁剪”与“语言内编译期分支”分成两层，避免 C 宏的混乱：

| 对比维度 | Layer 1 预处理 `#if` / `#elif` / `#else` / `#endif` | Layer 2+ `comptime if` / `elif` / `else` |
| --- | --- | --- |
| 运行阶段 | 主文法解析**之前**（词法之后） | 语法解析**之后**，语义展开阶段 |
| 可读条件 | 仅读编译器与构建系统注入的只读环境键（`target.*`、`build.mode`、`ink.version`、`feature.*`、`config.*`） | 可读 Ink 声明：`comptime const`、模板参数、`typeInfo(T)`、`isMovable(T)` 等 |
| 未选中分支检查 | 只做词法扫描、嵌套 `#if` 结构与条件表达式语法校验；**跳过主文法解析**（适合隔离新版本语法或平台专有语法！） | **必须通过主文法解析**；跳过语义检查与代码生成 |
| 条件运算 | `==`/`!=`/`<`/`<=`/`>`/`>=`/`in`/`!in`/`&&`/`||`/`!` 与一元 `+-`（**无二元算术**） | 完整 Ink 编译期布尔表达式 |

### Layer 1 `#if` 实用示例（[`ct-preprocess-cond`](../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond)）

```ink
// 条件必须加括号！可用内置枚举：TargetOS, TargetArch, TargetBackend, ByteOrder, BuildMode
#if (target.os == TargetOS.Windows)
    public comptime const PathSep: char = '\\';
#elif (target.os in [TargetOS.Linux, TargetOS.MacOS])
    public comptime const PathSep: char = '/';
#else
    public comptime const PathSep: char = '/';
#endif

// 检查编译器版本、目标 CPU 特性与 ink.toml 中已声明的 [features]
// 注意：活跃条件引用未在 ink.toml [features]（或 --feature）中声明的 feature.<name> 会直接报编译错误（不是默认 false）
#if (ink.version >= version(0, 0, 3) && target.hasFeature("sse2") && feature.logging)
    from std.io import println;
    public func logInit() -> void { println("logging enabled"); }
#endif
```

---

## 12.2 编译期计算基础：`comptime` 的五种形态

Ink 内置了完整的确定性编译期解释器，绝大多数普通 Ink 函数（只要可见函数体、不调用 `#[linkImport]`、不碰运行期全局变量、不操作协程/指针地址整数）都可以直接在编译期运行！

### 1. `comptime const` 与 `comptime var`（[`ct-var-scope`](../semantic/08-comptime-and-metaprog.md#ct-var-scope)）

- 模块顶层与类型体中仅允许 **`comptime const`** / **`static comptime const`**（必须带初值，禁止顶层 `comptime var`）。
- 函数局部作用域同时允许 `comptime const` 与 `comptime var`：
  - 局部 `comptime var` 只能在**直接展开流**（顶层语句、`comptime if`/`comptime for`、`comptime { ... }`）内修改。
  - 进入普通 `if`/`while`/`for`/`switch`/`defer` 或闭包后（包括编译期求值帧，且嵌套 `comptime { ... }` 也不恢复写权限），对外层 `comptime var` 仅允许只读访问。
  - 任何运行期位置读取 `comptime var`（无论是否在控制流内）都会冻结该展开点的独立**只读快照**，后续编译期修改不会影响先前的运行期快照（而在 `comptime lambda[&const x]` 中引用捕获则读取原槽当前值）。

### 2. `comptime func` 与 `comptime(expr)`（[`ct-eval-forms`](../semantic/08-comptime-and-metaprog.md#ct-eval-forms)）

- **`comptime func`**：只能在编译期调用（不生成运行期机器码与链接符号），参数和返回值可使用 `type`、`TypeInfo`、`Code[Kind]` 等纯编译期类型。
- **`comptime(expr)`**：在运行期位置**显式**触发编译期求值并把结果物化到运行期。
  > [!IMPORTANT]
  > **运行期绝不隐式调用 `comptime func`**：即使所有实参都是字面量，在运行期表达式或运行期全局变量初值中调用 `comptime func`，也必须显式写 `comptime(makeTable())`！同时注意：在 `comptime func f(x: i32)` 体内，形参 `x` 不是展开期常量，不能再套 `comptime(x + 1)`，直接写 `x + 1` 即可（详见 [`ct-expansion-constant`](../semantic/08-comptime-and-metaprog.md#ct-expansion-constant)）。

### 3. `comptime { ... }` 静态断言与编译期执行块

Ink **没有**单独的 `staticAssert` 关键字——标准做法是在声明级或语句级写 `comptime { ... }` 配合 `compileError(...)`（[`ct-limits-io`](../semantic/08-comptime-and-metaprog.md#ct-limits-io)）：

```ink
// 在编译期预计算查表，运行期零开销直接使用！
comptime func buildSquares() -> array[u32, 8] {
    var table: array[u32, 8] = [0; 8];
    for (i: usize in 0..8) {
        const n = cast[u32](i);
        table[i] = n * n;
    }
    return table;
}

public comptime const Squares: array[u32, 8] = buildSquares();

// 声明级 comptime 块：在布局计算完成后的阶段 5 执行，非常适合做静态断言！
comptime {
    if (Squares[7] != 49) {
        compileError("Squares table mismatch");
    }
    if (typeInfo(u32).size.value() != 4) {
        compileError("u32 must be 4 bytes");
    }
}

func fastSquare(i: usize) -> u32 {
    return Squares[i]; // 运行期直接读取静态只读表
}
```

### 4. `comptime if` 的四种位置

- **表达式**：`const x = comptime if (flag) 1 else "two";`（必须有 `else`，各分支可为**不同类型**！）。
- **语句**：分支可用 `{ ... }`（引入新作用域）或 `${ ... }`（**平铺展开到外层块**，不引入新作用域）。
- **顶层 / 类型成员 / 接口成员声明**：**必须使用 `${ ... }`** 或单条拼接 `$(code);`（见第 5 章 `optional[T]` 中根据 `isMovable(T)` 条件声明方法！）。
- **基类/接口列表**：`struct S : comptime if (enableTag) ITagged {}`。

---

## 12.3 `comptime for`：双路径编译期展开

[`comptime for`](../semantic/08-comptime-and-metaprog.md#ct-for) 是 Ink 编译期编程的一大利器。理解它的**两条截然不同的展开路径**非常关键：

### 路径 A（展开期常量源，语句与声明位置通用）

遍历类型参数包 `Ts`、值参数包 `Ns`、编译期常量元组/数组/切片或常量 `Range`（如 `0..4`）。
- 绑定默认成为 `comptime const`，支持 `&const x` 借用，**禁止可变引用 `&x`**。
- 可直接用于声明位置批量生成扩展或方法（就像 `std.core` 用 `comptime for (T in (i8, i16, ...)) ${ extend T { ... } }` 一次性为 10 种整数生成 `toString()` 那样！）。

### 路径 B（运行期已知长度位置展开，仅语句位置）

遍历长度与逐项类型在编译期已知、但值在运行期才确定的**元组、定长数组或函数值参数包 `args`**。
- 每轮独立展开语句体、独立执行重载决议与模板实例化（可用于遍历异构元组 `(1, "hi", true)`！）。
- 支持 `&x` 可变借用（原位修改异构元组里的每个字段！），但不能把运行期元素值放进 `comptime if` 条件。

```ink
from std.io import printlnFmt;

// 路径 B：遍历异构运行期元组！
func inspectTuple(t: &const tuple[i32, string, bool]) -> void {
    comptime for (&const item in t) {
        printlnFmt("type = {}, value = {}", comptime(typeInfo(typeof(item)).name), item);
    }
}

// 经典计数 comptime for + comptime break/continue（停止编译期展开）
func sumFirstThree() -> i32 {
    var acc: i32 = 0;
    comptime for (var i: i32 = 0; i < 10; i += 1) {
        comptime if (i == 3) {
            comptime break; // 编译期即停止展开，后续 i=3..9 不生成代码
        }
        acc += i;
    }
    return acc; // 0 + 1 + 2 = 3
}
```

> [!NOTE]
> **`comptime break` vs 普通 `break`**：`comptime break` / `comptime continue` 控制**编译期展开**，禁止跨越运行期 `if`/`switch`/循环；而在语句级 `comptime for (...) { ... }`（非 `${ ... }`）中写普通 `break`，则会展开成运行期跳转，并正常执行沿途内层块与当前轮的 `defer` 与局部析构清理（先前各轮块已在离开各自块时完成清理）。

---

## 12.4 `typeof(expr)` 的未求值边界

[`typeof(expr)`](../semantic/08-comptime-and-metaprog.md#ct-typeof) 在编译期获取任意表达式的静态类型（返回 `type` 值；用在类型标注位置时必须加括号 `(typeof(expr))`）：
- **值位置不求值**：`typeof(sideEffect())`、`typeof(move(x))`、`typeof(comptime(readFile("a.txt")))` 均**不执行**副作用、不移动变量、也不读取文件。
- **结构与类型部分仍求值**：`comptime if` 条件、数组重复长度 `[v; N]`、元组下标 `t[i]`、包下标 `args...[i]` 仍需在编译期确定。
- **可用于返回类型**：`func get(&const self) -> (typeof(self.value))` 允许在返回类型中未求值地引用前面已定型的形参或 `self`。

---

## 12.5 纯编译期类型、跨期物化与沙箱 IO

### 1. 纯编译期类型（`IsComptimeOnly`，[`ct-only-types`](../semantic/08-comptime-and-metaprog.md#ct-only-types)）

`type`、`Code[Kind]`、编译期元枚举（`CodeKind`、`MetaTarget`、`DecoratorRole` 等）、20 种编译期反射/装饰器结构体（`TypeInfo`、`FieldInfo` 等）、`comptime lambda` 以及 `AttrRetention.Comptime` 属性记录都属于**纯编译期类型**。
- **传染性**：结构体/类/联合体只要含有一个纯编译期实例字段，整个类型及其指针/切片/数组/元组都将成为纯编译期类型，没有运行期 ABI 布局，绝不能出现在运行期变量或函数签名中。
- （对比：`TypeKind` 与 5 种 `Runtime*Info` 句柄是普通运行期类型！）

### 2. 跨期物化规则（[`ct-materialize`](../semantic/08-comptime-and-metaprog.md#ct-materialize)）

把编译期算出的结果带到运行期称为**物化（Materialization）**。为了保证二进制确定性与内存安全，只有满足条件的值才能跨期物化：

| 允许物化到运行期 | 禁止物化（报编译错误） |
| --- | --- |
| 标量、运行期 `enum`、`string`（转为静态只读串） | 任何 `IsComptimeOnly` 类型（`type`、`TypeInfo`、`Code` 等） |
| `func_ptr` / 非 Ink `#[abi]` 单槽函数指针 | 引用 `&T`/`&const T`、`class`、匿名闭包、Ink 双槽 `func` |
| 无自定义 `__deinit__`/`__copy__`/`__assign__`/`__move_assign__` 的结构体、数组、元组、有活跃字段的联合体 | 带用户自定义析构/拷贝/赋值的类型（如 `List`、`Map`、`File`） |
| 为 `nullptr` 的 `*T`、`RuntimeTypeInfo` 族句柄，或指向静态符号（含全局 `var`/`#[linkImport]`）/静态串/`readFileBytes` 的 `*const T` | 指向编译期堆（`new`/`allocBuffer`）、栈局部或临时数组的指针 |
| 空 `slice[T]`/`mut_slice[T]`，或指向静态只读存储（静态串字节、`readFileBytes`、物化只读常量数组、Ink 定义的无内部可变性静态初始化全局/静态 `const` 数组）的非空 `slice[T]` | 非空 `mut_slice[T]`；指向运行期 `var`/`static var`、动态初始化全局、含内部可变性存储、`#[linkImport]` 符号、编译期堆或局部/临时数组的非空 `slice[T]` |

> [!TIP]
> **为什么 `comptime(("a" + "b").bytes())` 报错，而先存成 `comptime const S = "a" + "b";` 再取 `comptime(S.bytes())` 就能通过？**
> 因为将字符串保存为 `comptime const` 时会把它“封印”进静态只读存储；未封印的临时动态字符串仍位于编译期临时堆上，其字节切片不能直接跨越到运行期！同理，不能在运行期直接物化 `List[T]`，而应在编译期计算完后拷贝进定长 `array[T, N]` 返回。

### 3. 编译期文件读取沙箱与资源上限（[`ct-limits-io`](../semantic/08-comptime-and-metaprog.md#ct-limits-io)）

Ink 内置 `readFile(path: string) -> optional[string]` 与 `readFileBytes(path: string) -> optional[slice[u8]]`（`readFileBytes` 返回静态只读切片，零堆开销、可直接物化！）：
- 相对路径按调用点所在源文件目录解析，默认**仅允许读取本包语言包根（即 `ink.toml` 中的 `src-root`，默认 `src/`）内的文件**（与 `ink.toml` 同级的工程根目录本身不自动获得授权）；越权读取包根外路径或绝对路径会直接报**硬编译错误**（需在 `ink.toml` 的 `[comptime]` 中声明请求并在 CLI 显式授权 `--grant-comptime-outside-io <PKG>` / `--grant-comptime-abs-io <PKG>`，详见[编译期权限控制](../architecture/toolchain/workspace/manifest.md#arch-workspace-comptime-access)）。
- 编译器对编译期执行步数、调用深度与编译期堆内存设有确定性上限（可通过 `[comptime]` 或 `--comptime-max-steps` 等调节），防止死循环卡死编译。

---

## 12.6 常见陷阱速查

| 误区 | 阶段与原因 | 正确做法 |
| --- | --- | --- |
| `#if target.os == TargetOS.Linux` 漏写括号 | 预处理语法错误：`#if` 条件必须加括号 | 写成 `#if (target.os == TargetOS.Linux)` |
| 在 `#if` 中写 `config.ver + 1 == 2` | 预处理语法错误：`#if` 不支持二元算术 | 改用 `comptime if` 或在 `[config]` 直接提供目标值 |
| 在声明级 `comptime if (cond) { ... }` 漏写 `$` | 语法错误：声明级分支须用 `${ ... }` 或 `$(x);` | 写成 `comptime if (cond) ${ ... }` |
| 直接把 `comptime` 里构建的 `List[i32]` 返回到运行期 | 语义编译错误：`List` 含自定义 `__deinit__` 不可物化 | 在 `comptime` 中产出定长 `array[i32, N]` 返回到运行期 |
| 在 `comptime func` 内部对运行期/普通形参套 `comptime(x)` | 语义编译错误：形参 `x` 不是展开期常量 | 直接写 `x`，仅在外部调用点用 `comptime(fn(...))` |
| 以为 `if (false) { comptime { compileError("x"); } }` 不会报错 | 语义编译错误：运行期 `if (false)` 不阻止 `comptime` 块展开 | 改用 `comptime if (false) { ... }` |

---

## 12.7 动手练习

1. 用 `comptime func` 生成一张包含 256 个 `u32` 的 CRC-32 查找表（`comptime const CrcTable: array[u32, 256]`），在 `main` 中直接查表计算 `"hello ink"` 的校验和，并用声明级 `comptime { ... }` 验证表中第 1 项与第 255 项。
2. 编写一个泛型函数 `template[Ts: type...] func printFields(t: &const tuple[Ts...]) -> void`，使用 Path B `comptime for` 打印任意异构元组每一项的类型名与值。
3. 在 `ink.toml` 的 `[features]` 中定义一个 `verbose = []` 特性，配合 `#if (feature.verbose)` 控制调试日志输出，分别用 `ink run` 和 `ink run --features verbose` 对比运行结果。

---

## 规范参考

- [预处理条件裁剪 `ct-preprocess-cond`](../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond) 与 [预处理文法](../Ink-Preprocessor-Rules.bnf)
- [纯编译期类型 `ct-only-types`](../semantic/08-comptime-and-metaprog.md#ct-only-types) 与 [跨期物化 `ct-materialize`](../semantic/08-comptime-and-metaprog.md#ct-materialize)
- [编译期绑定作用域 `ct-var-scope`](../semantic/08-comptime-and-metaprog.md#ct-var-scope)、[`typeof`](../semantic/08-comptime-and-metaprog.md#ct-typeof)、[求值形式 `ct-eval-forms`](../semantic/08-comptime-and-metaprog.md#ct-eval-forms) 与 [`comptime for`](../semantic/08-comptime-and-metaprog.md#ct-for)
- [资源上限、诊断与文件读取 `ct-limits-io`](../semantic/08-comptime-and-metaprog.md#ct-limits-io)
- [特性开关与编译期 IO 授权](../architecture/toolchain/workspace/manifest.md#arch-workspace-comptime-access)

---

上一章：[第 11 章：测试体系、调试与代码质量](11-testing-debugging-and-quality.md) ｜ 下一章：[第 13 章：元编程：Quote、代码拼接、自定义属性与装饰器](13-metaprogramming-and-decorators.md)
