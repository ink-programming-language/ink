# 第 04 章：模块、包管理与日常工程工具链

**学习目标**：
- 掌握 Ink 的包与子模块文件映射规则，避免常见的路径冲突。
- 熟练运用 `import`、`from ... import ...`、相对导入与别名的全部形式。
- 彻底理解 Ink 的**模块级 `private` 可见性**与公开签名一致性规则。
- 掌握 `ink.toml`、工作区（Workspace）、`ink.lock`、`[features]` 与 `ink pkg` 依赖管理。
- 理解全局变量静态/动态初始化、`#[init]` 启动钩子与确定性三阶段启动/逆序退出机制。
- 将 `ink fmt`、`ink lint`、`ink doc` 和 `ink lsp` 融入日常开发工作流。

**前置知识**：[第 03 章：控制流与函数](03-control-flow-and-functions.md)。

---

## 4.1 模块与文件的 1-to-1 映射规则

在 Ink 中，**模块路径严格对应文件系统路径**（详见 [`basic-module-path`](../semantic/01-basic-concepts.md#basic-module-path)）。假设包名为 `shop`，`src-root` 为默认 `src/`：

```text
shop/
├── ink.toml                 # [package] name = "shop"
└── src/
    ├── mod.ink              # 模块路径：shop
    ├── price.ink            # 模块路径：shop.price
    └── catalog/
        ├── mod.ink          # 模块路径：shop.catalog
        └── item.ink         # 模块路径：shop.catalog.item
```

四条硬性规则：
1. **目录入口固定叫 `mod.ink`**，且 `mod` 本身不能作为模块路径段出现（`catalog/mod.ink` 的路径是 `shop.catalog`，不是 `shop.catalog.mod`）。
2. **叶文件与同名目录互斥**：`price.ink` 和 `price/mod.ink` 不能共存；一旦存在 `price.ink`，`price/` 目录也不能用来放子模块。
3. **严格区分大小写（NFC UTF-8 字节匹配）**：即使在 Windows 或 macOS 的大小写不敏感文件系统上，导入名也必须与磁盘文件名精确一致。
4. **同包内允许模块循环导入**，但**跨包依赖必须严格无环（DAG）**（详见 [`basic-module-cycle`](../semantic/01-basic-concepts.md#basic-module-cycle)）。

---

## 4.2 导入语法：`import`、`from` 与相对路径

Ink 提供两类导入语句，通常放在文件顶部（属于模块顶层项，导入绑定本身是**模块私有**的，不会自动重导出）：

```ink
// 1. 直接导入模块路径（包内绝对路径也以包名开头）
import shop.price;                      // 使用 shop.price.calcTax(...)
import shop.catalog.item as itemMod;    // 只绑定别名 itemMod，用 itemMod.Item 访问
import std.io, std.fmt as fmt;          // 允许逗号分隔导入多个模块

// 2. 从模块导入具体公开声明或子模块
from shop.price import calcTax, Discount as Disc;
from shop.catalog import item;          // 解析为子模块 shop.catalog.item

// 3. 通配符导入：导入目标模块的全部公开声明（不含子模块）
from shop.price import *;

// 4. 相对导入（仅限 from，import 不支持相对路径！）
//    一个点 '.' 表示当前模块所在目录；每多一个点再向上退一级（不可越出包根）
from .item import Item;                 // 在 shop/catalog/mod.ink 中导入同目录 item.ink
from ..price import calcTax;            // 在 shop/catalog/item.ink 中导入上级目录 price.ink
```

> [!IMPORTANT]
> **相对路径的点号计数**：不论当前文件是 `catalog/mod.ink` 还是 `catalog/item.ink`，当前目录都是 `src/catalog/`，所以 `.` 指向 `catalog/`，`..` 指向 `src/`（包根）。同时注意：`from M import Name;` 如果同时存在同名公开声明和同名子模块，会报**歧义编译错误**；另外，引入模块中的 `extend` 扩展方法需要整模块导入（如 `import M;` 或 `from M import *;`），详见第 8 章。

### 导入冲突与重载合并

- 重复导入同一实体到同一名字会自动去重；不同实体重名会报冲突，用 `as` 改名即可。
- 导入的函数与本模块顶层同名函数会自动合并进同一重载集合，按第 3 章的[重载维度](../semantic/01-basic-concepts.md#basic-overload-dims)统一检查（详见 [`basic-module-import-conflict`](../semantic/01-basic-concepts.md#basic-module-import-conflict)）。

---

## 4.3 可见性：`private` 是模块级的！

这是 Ink 与 C++ / Java 最容易混淆的一点（详见 [`basic-vis-default`](../semantic/01-basic-concepts.md#basic-vis-default)–[`basic-vis-consistency`](../semantic/01-basic-concepts.md#basic-vis-consistency)）：

- **默认可见性一律为 `private`**（包括顶层声明、结构体/类成员和 `extend` 成员）。
- **`private` 的边界是“当前模块”，而不是“当前类或结构体”**：同一个 `.ink` 模块内的自由函数、其他类型、嵌套类型和同模块 `extend` 都可以访问彼此的 `private` 成员；离开该模块后一律不可见。Ink 没有 `protected` 或 `friend`。
- **`enum` 变体与 `interface` 成员自动继承宿主可见性**，禁止在其成员上再写 `public` / `private`。
- **公开签名一致性**：`public` 函数签名、`public` 变量/字段、`public` 类型别名或 `public` 基类/接口列表**不得暴露模块私有的类型**（但 `public struct` 内部可以有 `private` 字段，`public func` 函数体内也可以使用私有辅助类型）：

```ink
struct InternalConfig {          // 默认 private
    var retries: i32;
}

public struct Client {
    private var cfg: InternalConfig; // OK: 公开结构体可以持有私有字段
    public var name: string;

    // public func config(&const self) -> &const InternalConfig { ... }
    // 编译错误（语义）：public 签名泄漏了私有类型 InternalConfig
}
```

---

## 4.4 `ink.toml`、工作区与依赖管理

### 常见 `ink.toml` 配置

一个典型工程的 `ink.toml` 可同时管理包信息、依赖、特性开关、编译期配置与构建档位（详见[清单规范](../architecture/toolchain/workspace/manifest.md#arch-workspace-manifest)）：

```toml
[package]
name = "myapp"
version = "0.1.0"
kind = "bin"              # 可选：lib（默认）| bin | staticlib | dylib
src-root = "src"

[dependencies]
"std.io" = { sysroot = true }
"std.collections" = { sysroot = true }
math_utils = { path = "../math_utils", features = ["fast"] }

[dev-dependencies]
"std.test" = { sysroot = true }

[features]
default = ["logging"]
logging = []
metrics = ["math_utils/stats"]

[config]
max_retries = 3
env_name = "dev"

[profile.shipping]
inherits = "release"
opt-level = 3
debug-info = "none"
strip = true
```

### 多包工作区（Workspace）

当项目由多个协同开发的包组成（例如一个库包 + 一个命令行包）时，可以在仓库根目录建一个共享 `ink.toml`：

```toml
[workspace]
members = ["crates/*"]
default-members = ["crates/cli"]

[workspace.dependencies]
"std.io" = { sysroot = true }
"std.collections" = { sysroot = true }
```

成员包可在自己的 `ink.toml` 中通过 `workspace = true` 复用根工作区统一声明的依赖，所有成员共享一份根 `ink.lock` 和 `target/` 构建目录。常用工作区命令：

```powershell
ink build --workspace                  # 构建全部成员
ink build -p cli --profile shipping    # 指定成员与自定义档位
ink build --features metrics --no-default-features
ink check --locked                     # CI 中禁止改动 ink.lock
ink pkg add --path ../math_utils math_utils
ink pkg tree                           # 查看依赖树
ink clean                              # 清理构建缓存
```

> [!NOTE]
> `ink.toml` 支持 `path`、`sysroot`、`meta`/`index` 预编译包及 HTTP(S) 仓库依赖（当前 Windows 宿主支持 `http://`/`https://`，POSIX 宿主仅支持 `http://`，且远程仓库目前仅提供预编译产物）；`git` 远程拉取与远程源码归档解包尚未实现（详见[工作区清单架构](../architecture/toolchain/workspace/manifest.md#清单节与字段定义)与[远程仓库传输](../architecture/toolchain/workspace/scheduler.md#arch-workspace-remote-registry)）。

---

## 4.5 全局初始化、`#[init]` 钩子与程序启停顺序

Ink 的模块级全局变量和 `static` 字段绝不依赖不确定的“静态初始化顺序惨案（Static Initialization Order Fiasco）”，而是采用**确定性三阶段启动**与**严格逆序退出**（详见 [`basic-global-init`](../semantic/01-basic-concepts.md#basic-global-init)–[`basic-init-order`](../semantic/01-basic-concepts.md#basic-init-order)）：

1. **静态初始化**：初值仅包含字面量、`comptime const`、`comptime(...)`、纯静态聚合、静态地址 `&G` 等时，在程序装载时直接就绪（零启动开销）。
2. **动态初始化**：初值调用了普通函数、用户构造器或分配堆内存时，在启动阶段按模块依赖图的强连通分量（SCC）拓扑序确定性执行（同包循环导入不导致动态初始化报错，并列或同一循环分量内按规范模块路径 UTF-8 字节序执行）。
3. **`#[init]` 启动钩子**：可为模块定义 `#[init]` 或 `#[init(priority = N)]` 的无参 `func() -> void` 钩子（禁止用户代码手动调用）。

启动顺序固定分为三阶段：
- **阶段 1**：`priority < 0` 的 `#[init]` 钩子（按优先级升序，同级按依赖拓扑序）。
- **阶段 2**：各模块的动态全局变量与 `static` 字段（按模块依赖 SCC 拓扑序，环内按模块路径升序）。
- **阶段 3**：`priority >= 0` 的 `#[init]` 钩子（默认 `priority = 0`）。

程序从 `main` 正常返回时，所有非平凡可析构的全局变量与静态字段按**初始化注册的严格逆序**执行 `__deinit__`。

```ink
from std.io import println, printlnFmt;

var startupLogCount: i32 = 0; // 静态初始化：在负优先级钩子中读取和修改均安全

#[init(priority = -10)]
func earlySetup() -> void {
    startupLogCount += 1;
    println("[init -10] early setup");
}

#[init]
func defaultSetup() -> void {
    startupLogCount += 1;
    println("[init   0] default setup");
}

func main() -> i32 {
    printlnFmt("inside main (init hooks ran: {})", startupLogCount);
    return 0;
}
```

> [!WARNING]
> 在同一 `priority` 优先级组中，若两个存在循环导入（含经由其他模块间接形成的循环可达）的模块都定义了该优先级的 `#[init]` 钩子，由于无法确定先后顺序，编译器会直接报**编译错误**。

---

## 4.6 日常工程质量工具链

Ink 内置了全套开箱即用的工程工具，统一通过 `ink <子命令>` 调度（详见[工具链总览](../architecture/toolchain/README.md#目录库模块与可执行文件映射)）：

### 1. 代码格式化：`ink fmt`

无损保留注释、`#if` 条件块和 `quote` 片段的格式化器，向上自动查找项目 `.inkfmt.toml`（详见 [`ink-fmt`](../architecture/toolchain/quality/fmt.md#arch-quality-fmt)）：

```powershell
ink fmt                    # 格式化整个工作区
ink fmt --check            # CI 仅检查差异（有差异返回退出码 1）
ink fmt --diff             # 输出 unified diff
```

`.inkfmt.toml` 常用配置：

```toml
indent-width = 4
max-width = 100
use-tabs = false
brace-style = "same-line"  # 或 "allman"
sort-imports = true
```

### 2. 扩展静态分析与自动修复：`ink lint`

在完成语义检查后的 HIR 上运行额外静态审查（正确性、所有权与性能、FFI 边界、风格与复杂度，详见 [`ink-lint`](../architecture/toolchain/quality/lint.md#arch-quality-lint)）：

```powershell
ink lint --list-rules
ink lint --lint-profile pedantic
ink lint --fix-dry-run     # 预览自动修复补丁
ink lint --fix             # 自动应用安全修复（需干净 git 状态或加 --allow-dirty）
```

### 3. API 文档生成：`ink doc`

直接基于编译器语义信息从 `///` 注释提取精确签名、泛型约束、可见 `extend` 扩展与目标布局，生成离线可搜索的 HTML 或 Markdown 文档（详见 [`ink-doc`](../architecture/toolchain/quality/docgen.md#arch-quality-docgen)）：

```powershell
ink doc --check-links --open
```

### 4. IDE 语言服务器：`ink lsp`（底层对应 `ink-lsp`）

提供 LSP 3.17 协议支持（默认 `--stdio`），涵盖实时诊断、跳转定义、重命名、补全（含 `extend` 方法）、`#if` 非活跃分支灰显，以及专属扩展命令：元编程展开预览（`ink/expandMeta`）、内存布局查看（`ink/viewLayout`）和 HIR 视图（`ink/viewHir`）（详见 [`ink-lsp`](../architecture/toolchain/ide/lsp.md#arch-ide-lsp)）。

---

## 4.7 常见陷阱速查

| 误区 | 阶段与原因 | 正确做法 |
| --- | --- | --- |
| 同时建立 `src/util.ink` 和 `src/util/mod.ink` | 语义编译错误：模块路径歧义 | 二选一，需要子模块时只保留 `src/util/mod.ink` |
| 用 `import .helper;` 做相对导入 | 语法错误：相对前缀仅允许在 `from` 中使用 | 写成 `from . import helper;` |
| 在 `modB.ink` 访问 `modA.ink` 未标 `public` 的函数 | 语义编译错误：顶层声明默认 `private` | 给需跨模块访问的声明显式添加 `public` |
| 在 `comptime const` 中读取运行期全局 `const G: i32 = 1;` | 语义编译错误：编译期不可读运行期全局变量 | 把 `G` 改为 `comptime const G: i32 = 1;` |
| 在 `ink.toml` 写 `std.io = { sysroot = true }`（没加引号） | 清单解析错误：点号会被拆成嵌套表 | 加双引号 `"std.io" = { sysroot = true }` |

---

## 4.8 动手练习

1. 在一个包中创建 `src/math/mod.ink` 和 `src/math/stats.ink`，在 `stats.ink` 中定义 `private` 辅助函数和 `public func average(xs: slice[f64]) -> f64`，然后在 `src/mod.ink` 中用 `from <pkg>.math.stats import average;` 调用它。
2. 在两个模块中分别添加 `#[init(priority = -5)]` 与默认 `#[init]` 钩子，观察 `ink run` 的实际打印顺序是否与三阶段启动规则一致。
3. 在项目根目录创建一个 `.inkfmt.toml`，故意打乱代码缩进后运行 `ink fmt --diff` 和 `ink fmt`。

---

## 规范参考

- [模块路径与导入 `basic-module-path`](../semantic/01-basic-concepts.md#basic-module-path)、[冲突与循环导入](../semantic/01-basic-concepts.md#basic-module-import-conflict)
- [可见性规则 `basic-vis-default`](../semantic/01-basic-concepts.md#basic-vis-default) 与 [公开签名一致性 `basic-vis-consistency`](../semantic/01-basic-concepts.md#basic-vis-consistency)
- [全局初始化 `basic-global-init`](../semantic/01-basic-concepts.md#basic-global-init)、[`#[init]` 钩子](../semantic/01-basic-concepts.md#basic-init-hook) 与 [启动顺序 `basic-init-order`](../semantic/01-basic-concepts.md#basic-init-order)
- [工作区清单 `ink.toml`](../architecture/toolchain/workspace/manifest.md#arch-workspace-manifest) 与 [锁文件 `ink.lock`](../architecture/toolchain/workspace/manifest.md#arch-workspace-lockfile)
- [`ink fmt`](../architecture/toolchain/quality/fmt.md#arch-quality-fmt)、[`ink lint`](../architecture/toolchain/quality/lint.md#arch-quality-lint)、[`ink doc`](../architecture/toolchain/quality/docgen.md#arch-quality-docgen)、[`ink lsp`](../architecture/toolchain/ide/lsp.md#arch-ide-lsp)

---

上一章：[第 03 章：控制流与函数](03-control-flow-and-functions.md) ｜ 下一章：[第 05 章：结构体、枚举、联合体与错误处理](05-structs-enums-unions-and-errors.md)
