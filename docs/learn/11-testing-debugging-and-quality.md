# 第 11 章：测试体系、调试与代码质量

**学习目标**：
- 掌握 Ink 内置的四套测试体系：单元测试（`#[test]`）、集成测试（`tests/`）、文档测试（`///` 代码块）与编译失败 UI 测试（`ui/`）。
- 熟练使用 `std.test` 断言函数、`[dev-dependencies]`、测试专用目录与 `[test.cases]` 陷阱断言配置。
- 掌握 `ink test` 的筛选、并行、报告输出（JSON / JUnit）与交叉运行器参数。
- 学会使用 `#[allow(...)]` 精准管理告警，以及利用 `std.debug` 回溯、DWARF/CodeView 调试视图、`ink meta` 和 `ink demangle` 定位深层问题。

**前置知识**：[第 10 章：标准库核心实践（集合、迭代、格式化与系统 I/O）](10-stdlib-collections-io-and-system.md)。

---

## 11.1 Ink 的四套测试体系一览

`ink test`（底层对应 `ink-test`）原生支持四类测试（详见[测试框架架构](../architecture/toolchain/quality/testing.md#arch-quality-testing)）：

| 测试类型 | 存放位置 | 默认是否运行 | 核心用途 |
| --- | --- | :---: | --- |
| **单元测试**（`--unit`） | 普通模块或 `[package].unit-tests` 子目录内的 `#[test]` 函数 | 是 | 白盒测试，可访问模块内 `private` 实现 |
| **集成测试**（`--integration`） | `tests/**/*.ink`（每个文件是独立可执行测试包） | 是 | 黑盒测试，从外部消费者视角测试公开 API |
| **文档测试**（`--doc`） | `///` 文档注释中的 `ink program` / `ink statements` 代码块 | 是 | 确保 API 文档里的示例代码永不过期 |
| **编译失败 UI 测试**（`--ui`） | `ui/*.ink` 或 `ui/<group>/*.ink`（含 `// expected-error\|warning\|note ...` 断言） | 否（需显式加 `--ui`） | 验证非法代码或自定义宏/约束按预期产生精确诊断 |

---

## 11.2 单元测试：`#[test]` 与 `std.test`

### 1. 配置测试依赖与隔离原则

先把 `std.test` 加进 `ink.toml` 的 `[dev-dependencies]`（只在测试构建中生效，不会打包进正式发行版），如果测试代码需要导入只在 `[dev-dependencies]` 中存在的包，请将它们放在 `[package].unit-tests` 指定的测试专用子目录下（详见 [`attr-test`](../semantic/08-comptime-and-metaprog.md#attr-test) 与[测试根配置](../architecture/toolchain/workspace/manifest.md#arch-workspace-test-roots)）：

```toml
[package]
name = "calc"
version = "0.1.0"
kind = "lib"
unit-tests = "src/unit"

[dev-dependencies]
"std.test" = { sysroot = true }
```

> [!IMPORTANT]
> **理解 `#[test]` 隔离机制**（[`attr-test`](../semantic/08-comptime-and-metaprog.md#attr-test)）：在非测试构建中，普通模块里的 `#[test]` 函数本身会被整体跳过检查，但该模块顶部的 `import` 声明**不会被跳过**！因此，凡是依赖 `[dev-dependencies]`（例如 `from std.test import assertEq;`）的单元测试，应放在 `unit-tests` 子目录（如 `src/unit/calc_test.ink`）或 `tests/` 集成测试中；或者在普通模块中使用 `#[test]` 搭配不依赖 `dev-dependencies` 的断言。

### 2. 编写单元测试

`#[test]` 函数必须是模块顶层、带函数体、非泛型、非 `comptime`、非 `async`/非 `generator`、**严格零形参**（连带默认值的形参都不允许）且返回 `void` 的普通函数：

```ink
// src/unit/math_test.ink
from calc import divide;
from std.test import assert, assertApproxEq, assertEq, assertErr, assertOk;

#[test]
func testDivideOk() -> void {
    var r = divide(10, 2);
    assertOk(r);
    assertEq(r.take(), 5);
}

#[test]
func testDivideZero() -> void {
    const r = divide(10, 0);
    assertErr(r, "dividing by zero should return Err");
}

#[test]
func testFloatMath() -> void {
    assertApproxEq(0.1 + 0.2, 0.3, 1e-12);
    assert(true);
}
```

### 3. 测试“必定触发运行期陷阱”与跳过慢测试

Ink 不靠字符串匹配 stdout 来断言陷阱，而是通过运行期二进制事件通道精确验证（详见[测试用例配置](../architecture/toolchain/quality/testing.md#测试用例配置)）。单测规范名格式为 `<规范模块路径>::unit::<函数名>`（例如定义在 `src/unit/math_test.ink` 中的用例前缀为 `calc.unit.math_test`，定义在根模块 `src/mod.ink` 中时为 `calc`）；先用 `ink test --list` 确认精确名称，再在 `ink.toml` 中配置 `[test.cases."<规范名>"]`：

```toml
[test.cases."calc.unit.math_test::unit::testOutOfBoundsTrap"]
expect-trap = true

[test.cases."calc.unit.math_test::unit::testHeavyBenchmark"]
ignored = true
```

---

## 11.3 集成测试、文档测试与 UI 编译失败测试

### 1. 集成测试（`tests/`）

`tests/` 目录下的每个 `.ink` 文件都会作为一个独立可执行测试包编译，直接导入被测包 `calc` 和 `[dev-dependencies]`，并定义一个 `func main() -> i32`：

```ink
// tests/end_to_end.ink
from calc import divide;
from std.test import assertEq;

func main() -> i32 {
    var res = divide(20, 4);
    assertEq(res.take(), 5);
    return 0;
}
```

### 2. 文档测试（`///` 注释中的可执行示例）

在 `///` 文档注释中（详见[文档测试提取](../architecture/toolchain/quality/testing.md#arch-quality-testing)）：
- 普通 ```` ```ink ```` 代码块仅用于展示，不参与执行。
- 标明 ```` ```ink program ```` 表示完整程序（须含 `main`）。
- 标明 ```` ```ink statements ```` 会自动包裹进 `func main() -> i32 { ... return 0; }` 执行；若顶部需要 `import` 或辅助声明，用一行独立注释 `// ink-body` 分隔模块头与函数体：

````ink
/// 计算非负整数的阶乘。
///
/// ```ink statements
/// from calc import factorial;
/// // ink-body
/// if (factorial(5) != 120) { return 1; }
/// ```
public func factorial(n: u64) -> u64 {
    if (n <= 1) { return 1; }
    return n * factorial(n - 1);
}
````

### 3. 编译失败 UI 测试（`ui/`）

当你在开发泛型库或自定义 `@decorator` 时，常需要验证“错误用法确实会触发预期的编译诊断”。在 `ui/` 下新建 `.ink` 文件，在预期出错行写内联诊断验证注释（详见[诊断验证器](../architecture/toolchain/quality/testing.md#arch-quality-verify)）：

```ink
// ui/noncopy_fail.ink
#[noncopyable]
struct Secret { var id: i32; }

func main() -> i32 {
    const a = Secret(1);
    const b = a; // expected-error INK-S0819 @7:15..7:16
    _ = b;
    return 0;
}
```

运行 `ink test --ui` 即可自动通过 `inkc --verify-diagnostics` 校验诊断码与精确字节列范围！

---

## 11.4 常用 `ink test` 命令速查

```powershell
ink test                                  # 运行单元 + 集成 + 文档测试
ink test --unit testDivide                # 按子串筛选单元测试
ink test --list                           # 列出所有规范用例名（便于写 [test.cases]）
ink test --nocapture                      # 直通打印测试中的 stdout/stderr
ink test --ignored                        # 仅运行标记 ignored = true 的用例
ink test --ui                             # 运行 ui/ 下的编译失败诊断测试
ink test --format junit --output-report report.xml  # 输出 CI 兼容的 JUnit 报告
ink test --timeout-ms 10000 --fail-fast   # 10 秒超时且遇错即停
```

---

## 11.5 告警管理、恐慌回溯与原生调试

### 1. 精细控制告警：`#[allow(...)]` 与 CLI 标志

Ink 的告警系统分为内置语言告警（如 `unused_task`、`suspend_with_lock`、`manual_move`、`discarded_lock`、`stale_cas_expected`、`compile_warning`、`callee_mutation`）和 `ink lint` 扩展告警（详见 [`attr-lint-names`](../semantic/08-comptime-and-metaprog.md#attr-lint-names)）：

- **局部抑制**（可重复挂载在顶层/成员/局部函数或类型声明、`import`、`lambda` 或 `comptime` 块上；注意**普通局部变量不支持挂载属性**，须挂在外层函数、`lambda` 或 `comptime` 块上）：
  ```ink
  #[allow(manual_move)]
  func takeRawSlot(p: *string) -> string {
      const v = move(*p);
      _ = new[p] string("");
      return v;
  }
  ```
- **全局 CLI 覆盖**（支持 `ink build` / `ink check` / `ink lint` / `inkc`）：
  ```powershell
  ink check -W all -D unused_task -A deprecated
  ```
  - `-A` / `--allow <RULE>`：抑制告警
  - `-W` / `--warn <RULE>`：恢复为告警
  - `-D` / `--deny <RULE>`：把告警升级为**编译错误**（CI 强烈推荐！）

### 2. 运行期恐慌与调用栈回溯（`std.debug`）

遇到不可恢复故障时，`std.debug`（详见 [`std.debug`](../std/io_and_fmt.md#调试恐慌与回溯stddebug)）提供 `panic`、`assertMsg`、`debugAssert`、`todo`、`unreachable` 与主动抓取调用栈的 `Backtrace`：

```ink
from std.debug import Backtrace;
from std.io import println;

func dumpStack() -> void {
    const bt = Backtrace.capture(16);
    println(bt.toString());
}
```

### 3. 原生调试器与配套视图（GDB / LLDB / Visual Studio）

- `debug` 构建默认开启 `--debug-info full`（Linux ELF 映像内嵌 **DWARF v5**，macOS Mach-O 输出 **DWARF v5 + `.dSYM`**，Windows MSVC 输出 **CodeView + `.pdb`**），`release` 默认保留 `line-tables`（详见[调试信息与交付](../architecture/toolchain/ecosystem/debug.md#arch-ecosystem-debug)）。
- 工具链自带了三大调试器的类型美化脚本（位于安装目录 `share/ink/debug/`）：
  - **LLDB**：`ink_lldb.py`
  - **GDB**：`ink_gdb.py`
  - **Visual Studio / WinDbg**：`ink.natvis`
  加载后可直观查看 `string`（区分 `[static]`/`[heap]`）、`slice[T]`、`optional[T]`、接口胖指针、闭包与 `List`/`Map`/`Set` 内容。

### 4. 深层排查神器：`ink meta` 与 `ink demangle`

当排查跨包接口变更、符号链接冲突或崩溃调用栈里的修饰符号时，两个检查工具能省去大量时间：

```powershell
# 查看编译产出的 .inkmeta 元数据（产物位于 pkgs/<pkg>-<16位指纹>/ 下）
ink meta info target/x86_64-pc-windows-msvc/debug/pkgs/mylib-<fingerprint>/mylib.inkmeta

# 转储类型布局、虚表或 HIR（dump / diff 须用 --with-dep / --old-dep / --new-dep 补齐完整依赖闭包，否则报 INK-M0003）
ink meta dump --layouts --vtables --with-dep std.builtin=<sysroot>/std.builtin.inkmeta --with-dep std.core=<sysroot>/std.core.inkmeta mylib.inkmeta

# 跨版本检查是否引入了破坏性源码或 ABI 变更（CI 发布卡点）
ink meta diff old.inkmeta new.inkmeta --old-dep std.builtin=<...> --old-dep std.core=<...> --new-dep std.builtin=<...> --new-dep std.core=<...> --fail-on-breaking

# 还原崩溃栈或链接器错误中的 Ink 修饰符号（_INKv2_ 前缀；长载荷哈希符号可用 --with-meta 展开）
ink demangle _INKv2_mi_32_1f6162636465666768696a6b6c6d6e6f707172737475767778797a3031323334
ink demangle --with-meta mylib.inkmeta _INKv2_fn_h_<sha256>
```

---

## 11.6 常见陷阱速查

| 误区 | 阶段与原因 | 正确做法 |
| --- | --- | --- |
| 在普通模块顶部 `from std.test import assertEq;`（仅声明在 `[dev-dependencies]`） | 非测试 `ink build` 报导入错误：普通模块顶层 `import` 不会被跳过 | 把使用 `std.test` 的单元测试放到 `[package].unit-tests` 子目录或 `tests/` |
| 给 `#[test]` 函数加了默认参数 `func t(x: i32 = 0)` | 单测构建报语义错误：`#[test]` 严禁任何形参 | 保持严格零参数 `func t() -> void` |
| 在 `///` 里写了 ```` ```ink ```` 却发现 `ink test --doc` 没跑它 | 设计约定：无模式标记的代码块仅作展示 | 改写成 ```` ```ink program ```` 或 ```` ```ink statements ```` |
| 在 `ink.toml` 为 `bin`/`dylib` 配置 `strip = true` 但未关闭调试信息 | 构建配置校验报错：最终映像 `strip = true` 要求 `debug-info = "none"` | 同时配置 `debug-info = "none"` 与 `strip = true` |

---

## 11.7 动手练习

1. 为第 10 章的任意库包开启 `unit-tests = "src/unit"`，编写 3 个单元测试（覆盖正常路径、边界条件和一个标记 `expect-trap = true` 的越界陷阱测试）。
2. 在 `tests/` 目录下添加一个集成测试，并在公开函数的 `///` 注释中补写一条 ```` ```ink statements ```` 文档测试，运行 `ink test --nocapture` 验证全部通过。
3. 使用 `ink check --error-format json` 与 `ink meta info` 观察结构化诊断与 `.inkmeta` 元数据的实际输出。

---

## 规范参考

- [单元测试选择与隔离 `attr-test`](../semantic/08-comptime-and-metaprog.md#attr-test) 与 [告警名称 `attr-lint-names`](../semantic/08-comptime-and-metaprog.md#attr-lint-names)
- [测试框架架构 `arch-quality-testing`](../architecture/toolchain/quality/testing.md#arch-quality-testing)、[单元测试](../architecture/toolchain/quality/testing.md#arch-quality-unit)、[用例配置](../architecture/toolchain/quality/testing.md#测试用例配置)与[诊断验证器](../architecture/toolchain/quality/testing.md#arch-quality-verify)
- [调试支持与视图交付 `arch-ecosystem-debug`](../architecture/toolchain/ecosystem/debug.md#arch-ecosystem-debug)
- [`ink-meta` 审计与 ABI Diff](../architecture/toolchain/inspect/meta.md#arch-inspect-meta) 与 [`ink-demangle`](../architecture/toolchain/inspect/demangle.md#arch-inspect-demangle)
- [`std.test`](../std/io_and_fmt.md#测试断言stdtest) 与 [`std.debug`](../std/io_and_fmt.md#调试恐慌与回溯stddebug)

---

上一章：[第 10 章：标准库核心实践（集合、迭代、格式化与系统 I/O）](10-stdlib-collections-io-and-system.md) ｜ 下一章：[第 12 章：条件编译与编译期计算（Comptime）](12-comptime-and-conditional-compilation.md)
