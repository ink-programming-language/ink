# 第 01 章：环境准备与第一个 Ink 程序

**学习目标**：
- 安装并验证 Ink 工具链（`ink`、`inkc`、`inkup`）。
- 使用 `ink new --bin` 创建标准工程，理解 `ink.toml` 与 `src/mod.ink` 的职责。
- 编写并运行带标准输出和命令行参数的第一个 Ink 程序。
- 掌握 `ink check`、`ink build`、`ink run` 与单文件驱动 `inkc` 的日常用法。
- 了解 Ink 源码编码、注释与 `///` 文档注释的基本规范。

**前置知识**：无（具备任意编程语言或命令行基础即可）。

---

## 1.1 安装与验证工具链

Ink 工具链包含统一工程入口 `ink`、单包编译器驱动 `inkc`、链接器 `ink-link`、测试工具 `ink-test`、格式化器 `ink-fmt`、静态检查 `ink-lint`、文档生成 `ink-doc`、FFI 绑定工具 `ink-ffi`、语言服务器 `ink-lsp`、包检查工具 `ink-meta`、符号反修饰 `ink-demangle` 与多版本管理工具 `inkup`。

根据你的环境，有两种常见安装方式（详见[项目说明](../../README.md)的“安装与独立验证”一节）：

1. **下载预编译安装包**（Windows `.exe` / macOS `.pkg` / Linux `.run`）：运行安装器后会自动安装工具链、预编译标准库 Sysroot、调试视图并配置 `PATH` / `INK_HOME`。
2. **从仓库源码一键构建并安装**：
   - Windows（PowerShell）：`powershell -ExecutionPolicy Bypass -File scripts/install-from-source.ps1`
   - Linux / macOS（Bash）：`./scripts/install-from-source.sh`

安装完成后，打开新终端验证工具链和当前激活版本：

```powershell
ink --version
inkc --version
inkup show
```

如果你需要在一台机器上管理多个版本的 Ink 工具链或交叉编译目标 Sysroot，可以通过 `inkup` 切换全局默认版本或为单个目录设置覆盖版本（详见[工具链管理 `inkup`](../architecture/toolchain/ecosystem/debug.md#arch-ecosystem-inkup)）：

```powershell
inkup toolchain list
inkup which inkc
```

---

## 1.2 创建第一个工程：`ink new --bin`

使用 `ink new` 创建一个可执行程序包。注意：`ink new` 默认创建库包（`--lib`）且 `--vcs` 默认为 `none`；创建可执行程序并生成 `.gitignore` 需要加上 `--bin --vcs git`（详见[工作区命令](../architecture/toolchain/workspace/scheduler.md#arch-workspace-cli)）：

```powershell
ink new --bin --vcs git hello_ink
cd hello_ink
```

生成的目录结构如下（若省略 `--vcs git`，则不生成 `.gitignore`，详见[标准包与工作区目录约定](../architecture/toolchain/workspace/README.md#标准包与工作区目录约定)）：

```text
hello_ink/
├── .gitignore    # 由 --vcs git 生成，默认忽略 /target/
├── ink.toml      # 包清单文件
└── src/
    └── mod.ink   # 包根模块源码
```

> [!IMPORTANT]
> 与 Rust 的 `main.rs` / `lib.rs` 不同，Ink **不论可执行包还是库包，包根模块统一命名为 `src/mod.ink`**。

打开自动生成的 `ink.toml` 与 `src/mod.ink`：

```toml
# ink.toml
[package]
name = "hello_ink"
version = "0.1.0"
kind = "bin"
```

```ink
// src/mod.ink
func main() -> i32 {
    return 0;
}
```

现在可以直接运行它：

```powershell
ink run
```

程序静默执行并返回退出码 `0`（同时生成 `ink.lock` 和 `target/` 构建缓存目录）。

---

## 1.3 编写 Hello World：引入 `std.io`

Ink 的标准库分为两层：
- **底层内置与核心库**（`std.builtin` 和 `std.core`）：默认自动可用，无需在 `ink.toml` 中声明。
- **上层标准库**（如 `std.io`、`std.fmt`、`std.collections`、`std.task` 等）：按需在 `ink.toml` 的 `[dependencies]` 中声明 `sysroot = true`，再于源码中通过 `import` 或 `from ... import ...` 引入（详见[标准库依赖声明](../architecture/toolchain/workspace/manifest.md#arch-workspace-std-dependencies)）。

### 第一步：在 `ink.toml` 中添加 `std.io`

```toml
[package]
name = "hello_ink"
version = "0.1.0"
kind = "bin"

[dependencies]
"std.io" = { sysroot = true }
```

> [!TIP]
> 包含点号的包名（如 `"std.io"`）在 TOML 中必须加双引号，否则会被解析成嵌套表键。

### 第二步：在 `src/mod.ink` 中输出文本

```ink
from std.io import println, printlnFmt;

func main() -> i32 {
    println("Hello, Ink!");

    const language = "Ink";
    const year: i32 = 2027;
    printlnFmt("Welcome to {} ({})!", language, year);
    return 0;
}
```

运行 `ink run`，终端将输出：

```text
Hello, Ink!
Welcome to Ink (2027)!
```

让我们逐行拆解这段代码：
1. `from std.io import println, printlnFmt;`：从 `std.io` 模块导入两个函数；每条导入语句和表达式语句都以 `;` 结尾。
2. `func main() -> i32`：可执行程序的入口函数。`-> i32` 声明返回类型，返回值作为进程退出码交还给操作系统（`0` 表示成功）。
3. `println(...)` 接收一个字符串引用 `&const string` 并追加换行输出；`printlnFmt(...)` 使用 `{}` 占位符按顺序格式化后续参数（详见[标准流与打印辅助](../std/io_and_fmt.md#标准流缓冲器与内存流)与[格式串语法](../std/io_and_fmt.md#文本格式化与解析stdfmt)）。
4. `const language = "Ink";` 定义不可变常量，类型自动推导为 `string`；`const year: i32 = 2027;` 显式标注为 32 位有符号整数。

---

## 1.4 理解程序入口 `main` 与命令行参数

Ink 对可执行程序入口 [`main`](../semantic/01-basic-concepts.md#basic-program-entry) 的要求非常明确：
- 必须由根模块（`src/mod.ink`）顶层**自行定义**（不能经 `import` 引入），是带函数体的非泛型、非 `comptime` 普通函数（非 `async` / `generator`），且**不可重载**。
- 只允许以下两种签名之一（形参名可自定义）：
  1. `func main() -> i32`
  2. `func main(args: slice[string]) -> i32`

> [!NOTE]
> `args` **只包含程序名之后的用户参数**（与 C 的 `argv[0]` 包含程序名不同），且保留空字符串参数。使用有参入口 `main(args: slice[string])` 时，如果宿主传入了非法 UTF-8 字节序列（或 Windows 等宽字符宿主传入非法 Unicode 标量值），运行时会在进入 `main` 之前报错并以退出码 `1` 终止，不会用替换字符静默吞掉错误。

试试把 `src/mod.ink` 改为接收命令行参数：

```ink
from std.io import println, printlnFmt;

func main(args: slice[string]) -> i32 {
    if (args.len() == 0) {
        println("Usage: ink run -- <name> [extra...]");
        return 1;
    }

    printlnFmt("Hello, {}! Total args: {}", args[0], args.len());
    for (i: usize in 0..args.len()) {
        printlnFmt("  arg[{}] = {}", i, args[i]);
    }
    return 0;
}
```

使用 `--` 将 `ink run` 自身选项与程序参数隔开：

```powershell
ink run -- Alice "Ink Learner"
```

预期输出：

```text
Hello, Alice! Total args: 2
  arg[0] = Alice
  arg[1] = Ink Learner
```

---

## 1.5 日常构建命令与单文件编译

在开发过程中，你最常用到的是这四条命令：

| 命令 | 作用 | 适用场景 |
| --- | --- | --- |
| `ink check` | 仅执行前端与语义检查，不做代码生成与链接 | 写代码时快速检查类型和借用错误 |
| `ink build` | 编译并按包类型发布/链接目标产物（默认 `debug` 配置） | 生成可执行文件、`.inkmeta` 或库产物 |
| `ink build --release` | 启用优化（`-O2`）生成发布构建 | 性能测试与交付 |
| `ink run -- <args>` | 编译并直接运行可执行包 | 调试与运行 CLI 程序 |

如果你只想快速编译一个独立的 `.ink` 文件，而不想创建 `ink.toml` 工程，可以直接调用底层编译器驱动 [`inkc`](../architecture/toolchain/driver/inkc.md#arch-driver-inkc)：

```powershell
# 编译单个文件为可执行程序
inkc --crate-type=bin demo.ink -o demo.exe

# 查看各编译阶段产物（如 HIR 或 LLVM IR），不指定 -o 时直接打印到标准输出
inkc --emit=hir demo.ink
inkc --emit=llvm-ir demo.ink
```

> [!NOTE]
> 独立调用 `inkc` 默认仅自动加载 `std.builtin` 与 `std.core`：如果单文件导入了 `std.io` 等上层标准库，须通过 `--extern std.io=<sysroot中std.io.inkmeta路径>` 显式传入依赖，或直接使用 `ink` 工程构建。另外，单文件默认以文件名作为包名，若文件名为 `mod.ink` 等保留名，须额外指定 `--package-name <合法包名>`。

---

## 1.6 源码编码、注释与文档注释

在写更多代码前，先了解 4 条容易忽略的[词法规则](../Ink-Lexical-Rules.md#1-源文本编码与全局校验)：

1. **必须是无 BOM 的严格 UTF-8 文件**：源码中出现 UTF-8 BOM（`EF BB BF`）或原始 NUL 字节（`0x00`）会直接报**词法错误**。
   > [!WARNING]
   > 在 Windows PowerShell 5.1 中，`Set-Content -Encoding UTF8` 会默认写入 BOM，导致编译器报错。请确保编辑器保存为 **UTF-8（无 BOM）**。
2. **空白字符白名单严格**：普通代码区只把 ASCII 空格、`\t` 和物理换行（LF/CR/CRLF）视为空白；全角空格（`　`）或行尾 `\` 续行都会报**词法错误**。
3. **行注释与块注释**（详见[注释规则](../Ink-Lexical-Rules.md#3-注释)）：
   - `//` 到行尾结束，不支持行尾 `\` 续行。
   - `/* ... */` **不支持嵌套**，遇到第一个 `*/` 即结束。
4. **文档注释 `///`**（详见[文档注释规则](../Ink-Lexical-Rules.md#31-文档注释)）：
   - 仅以恰好三个斜杠 `///` 开头的行注释（第 4 个字符不能是 `/`）才是文档注释；`/** ... */` 属于普通块注释，不生成 API 文档。
   - `///` 必须紧贴目标声明（中间只允许出现该声明的属性或装饰器，不能插入空行或普通注释），供 `ink doc`、`ink-lsp` 悬停提示和文档测试使用：

```ink
/// 计算两个整数的和。
///
/// 演示文档注释与前导属性的合法紧贴写法。
#[inline]
public func add(a: i32, b: i32) -> i32 {
    return a + b;
}
```

---

## 1.7 常见陷阱速查

| 误区 | 实际结果与原因 | 正确做法 |
| --- | --- | --- |
| 把入口文件写成 `src/main.ink` | 包根缺失（工作区构建错误） | 统一使用 `src/mod.ink` |
| 直接调用 `println` 却未配置 `ink.toml` 或未 `import` | 语义编译错误：未定义标识符 `println` | 在 `ink.toml` 添加 `"std.io" = { sysroot = true }` 并 `from std.io import println;` |
| 把 `main` 返回值写成 `void` | 语义编译错误：不符合 [`basic-program-entry`](../semantic/01-basic-concepts.md#basic-program-entry) | 写成 `func main() -> i32` 并返回状态码 |
| Windows 下保存为带 BOM 的 UTF-8 | 词法编译错误：文件头 BOM 非法 | 使用 UTF-8（无 BOM）编码 |
| 在 `///` 文档注释和函数之间留空行 | 不会报错，但注释与函数断联，`ink doc` 看不到文档 | 删除空行，或仅在中间放置属性/装饰器 |

---

## 1.8 动手练习

1. 用 `ink new --bin greeter` 创建一个新工程，引入 `std.io`。
2. 编写程序：当不传参数时输出 `"Hello, stranger!"` 并返回 `0`；当传入一个或多个参数时，逐行向每个名字打招呼，例如 `ink run -- Alice Bob` 输出：
   ```text
   1. Hello, Alice!
   2. Hello, Bob!
   ```
3. 为一个辅助函数添加 `///` 文档注释，然后运行 `ink check` 与 `ink build --release` 观察构建结果。

---

## 规范参考

- [程序入口与终止 `basic-program-entry`](../semantic/01-basic-concepts.md#basic-program-entry)
- [源码编码、空白与注释规则](../Ink-Lexical-Rules.md#1-源文本编码与全局校验)
- [标准包目录约定](../architecture/toolchain/workspace/README.md#标准包与工作区目录约定) 与 [`ink` 子命令](../architecture/toolchain/workspace/scheduler.md#arch-workspace-cli)
- [`inkc` 单文件与包驱动](../architecture/toolchain/driver/inkc.md#arch-driver-inkc)
- [`std.io` 标准流与打印接口](../std/io_and_fmt.md#标准流缓冲器与内存流)

---

上一章：[学习指南总览](README.md) ｜ 下一章：[第 02 章：变量、基础类型与运算符](02-variables-types-and-operators.md)
