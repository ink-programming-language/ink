# 01. 基础语义概念（Basic Concepts） `[PARTIAL]`

本册定义 Ink 的程序与模块组织、全局初始化顺序、命名空间与声明顺序、隐式 Prelude、可见性、签名与重载，以及表达式求值顺序。

- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`TranslationUnit`、`ImportDecl`、`Visibility`、`DeclName`、`FuncSignature`）

---

## 1. 程序与模块模型

### basic-program-entry

**程序入口点与终止** `[OPEN]`

> 入口函数（如 `main`）的允许签名、命令行参数和退出码的传递方式，以及进程异常终止时的清理规则尚未确定。全局变量的静态/动态初始化、正常退出或模块卸载时的逆序析构以及模块启动顺序见 [`basic-global-init`](#basic-global-init)、[`basic-init-hook`](#basic-init-hook) 与 [`basic-init-order`](#basic-init-order)。

### basic-module-path

**模块路径映射与相对导入** `[DONE]`

**绝对导入与绑定**

- 编译器将包名映射到包根目录。`std` 为标准库保留。本包内的绝对路径也以包名起始。`import pkg;` 查找 `<pkg_root>/mod.ink`，`import pkg.b.c;` 查找 `<pkg_root>/b/c.ink` 或 `<pkg_root>/b/c/mod.ink`。
- `import pkg.b.c;` 建立限定路径 `pkg.b.c`，导出项写作 `pkg.b.c.Sym`。共享前缀的路径合并到同一棵命名空间树。未单独导入的中间模块 `pkg.b` 不因此可用。`import pkg.b.c as alias;` 只绑定 `alias`。
- 同时导入 `a` 和 `a.b`（或其后代）时，若 `a` 也公开导出 `b`，访问 `a.b` 报路径与符号歧义。模块路径根与同作用域的顶层声明、别名或硬保留名冲突时报错。标准库子模块挂在预置 `std` 根下。
- 导入绑定仅在当前模块可见。禁止直接导入自身，间接循环见 [`basic-module-cycle`](#basic-module-cycle)。

**模块路径与源文件一一对应**

- `a/b.ink` 和 `a/b/mod.ink` 同时存在时，路径 `pkg.a.b` 有歧义。存在叶文件 `a/b.ink` 时，不得再把 `a/b/` 作为子模块根。即使存在 `a/b/c.ink`，`import pkg.a.b.c;` 也报错。
- `mod` 仅用于目录入口文件 `mod.ink`，不能作为模块路径段或子模块名。`a/mod.ink` 的路径为 `pkg.a`。
- 模块路径各段与磁盘名称按 NFC 形式的 UTF-8 字节精确匹配，区分大小写。文件系统自动分解或忽略大小写时也须检查原名。
- 相对路径和别名归一到同一全限定路径。不同规范路径因符号链接或包根重叠指向同一个文件时报错。

**相对路径与导入目标**

只有 `from` 路径可使用 `RelativePrefix`。源码中 N 个点号表示从当前目录向上 N − 1 级，越出包根时报错。`a/b.ink` 与 `a/mod.ink` 的 `.` 都指 `<pkg_root>/a/`，`..` 指包根。相邻约束见[词法接口契约](../Ink-Lexical-Rules.md#12-与预处理器及主文法的词法接口契约)。

`from m import Name;` 可选 `as Alias`。`m` 可以是相对目录（如 `from . import Name;`），也可以是没有 `mod.ink` 的目录。先按上述路径规则确定合法的子模块候选，再与 `m` 中名为 `Name` 的声明一起判断。

1. 同时有同名声明和子模块时报歧义，不考虑声明的可见性。
2. 只有声明时，导入所有公开重载或单个公开声明。仅有私有声明时报不可访问。[初始化钩子](#basic-init-hook)不可导入。
3. 只有子模块时，绑定该子模块。二者均不存在时报未定义。

例如，若 `pkg.a.b` 唯一对应的 `a/b.ink` 声明了 `public func c() -> void {}`，则 `from pkg.a.b import c;` 导入该函数。即使磁盘上有 `a/b/c.ink`，它也不构成子模块候选。

`from m import *;` 要求 `m` 是实际存在的其他模块，只导入除初始化钩子外的公开顶层声明，不包括子模块和 `m` 的导入绑定。扩展激活见 [`extend-methods`](06-oop-and-interfaces.md#extend-methods)。

**显式导入依赖**

按各导入项最终解析到的模块取并集。导入模块时计入该模块，导入具名声明或重载集时计入声明所在的模块。`from m import *;` 总是计入 `m`，即使没有可导入的声明。仅为消歧而查询的父模块可登记为增量编译依赖，查询本身不建立显式导入依赖。

例如，若 `pkg` 的 `mod.ink` 中没有名为 `child` 的声明，且 `child.ink` 是唯一候选，则 `from pkg import child;` 和 `import pkg.child as child;` 都只引入对 `pkg.child` 的依赖。若入口模块没有经其他路径导入 `pkg`，且 `pkg` 未参与最终链接，启动时不执行 `pkg` 的[初始化钩子](#basic-init-hook)。

### basic-module-import-conflict

**导入命名冲突与跨模块重载合并** `[DONE]`

- 同一模块或声明以同一本地名称重复导入时只保留一次。例如在 `pkg/b.ink` 中，若包根没有同名声明，`import pkg.a as a; from . import a;` 都将兄弟模块 `pkg.a` 绑定为 `a`。`from .a import Foo; from pkg.a import Foo;` 也只绑定一次 `Foo`。
- 同一作用域内，导入的非重载符号或模块别名与本地声明或其他导入同名且指向不同实体时，报名称冲突错误。须用 `as` 别名或全限定路径消歧。
- 去重后，导入的同名函数与本地同名顶层函数合并为当前模块的一个重载集，按 [`basic-overload-dims`](#basic-overload-dims) 检查签名能否共存。具名导入（如 `from m1 import f; from m2 import f;`）、使用 `as g` 的别名导入和 `from m import *;` 均适用。

### basic-module-cycle

**跨包依赖 DAG 与同包循环导入边界** `[DONE]`

- 跨包依赖必须构成有向无环图。包是独立语义编译和确定链接顺序的边界。
- 同包模块可以循环导入。初始化冲突按 [`basic-init-order`](#basic-init-order) 判定。

---

## 2. 全局变量初始化与模块初始化钩子（`#[init]`）

### basic-global-init

**运行期全局变量与类型静态字段的初始化与退出析构** `[DONE]`

本规则适用于运行期全局变量和非 `comptime` 的静态字段。

- **声明与存储类型**　`TypedVarBinding` 给出显式类型。外部导入的全局变量遵循 [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol) 的初始化器规则，其余声明必须提供初值。声明类型须为合法的具体运行期对象类型，禁止 `void`、[`IsComptimeOnly`](08-comptime-and-metaprog.md#ct-only-types)、裸接口、不透明类型和[顶层/静态引用](02-types-and-conversions.md#type-builtin-compound)。允许含自定义构造器、`__init__`、`__deinit__`、[`#[nonmovable]`](03-memory-and-ownership.md#mem-raii-move) 的结构体、`class` 及函数值（须经动态初始化构造）。
- **静态初始化与动态初始化分界**
  - **静态初始化（加载时就绪、零启动开销）**：仅当初始化表达式完全由字面量、`comptime const` / `static comptime const`、显式 [`comptime(expr)`](08-comptime-and-metaprog.md#ct-eval-forms)、纯静态聚合/数组/元组构造（不含函数调用或用户构造器）、静态符号取址 `&G`、函数名转 `func_ptr`、[`runtimeTypeInfo(T)`](10-reflection.md#reflect-runtime) 或满足切片物化条件的静态只读切片构成，且目标类型与结果满足 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 的独立目标槽物化条件时，按静态初始化直接落盘。无内部可变性的静态初始化 `const` 位于只读静态段。[`#[globalAllocator]`](03-memory-and-ownership.md#mem-new-delete) 实例必须满足静态初始化并在加载时就绪（不满足时报编译错误）。
  - **动态初始化（运行期启动时执行）**：其余合法初始化表达式（包括调用普通函数、用户构造器、`class` / RAII 对象构造、堆分配、读取运行期全局变量等）均在运行期按 [`basic-init-order`](#basic-init-order) 执行动态初始化。动态初始化按普通运行期阶段检查，不得隐式调用仅编译期函数（须显式写 `comptime(...)`，见 [`ct-eval-forms`](08-comptime-and-metaprog.md#ct-eval-forms)）。动态初始化执行前，其存储槽先按零字节预初始化；动态初始化的 `const` 全局位于可写存储段，待其初始化完成后进入逻辑只读（[`place-const-value`](03-memory-and-ownership.md#place-const-value)）。
  - **泛型运行期静态字段**：同一单态化实例的运行期静态字段跨编译单元共享同一存储槽（[`ffi-shared-definition`](09-layout-and-ffi.md#ffi-shared-definition)）。采用动态初始化时，通过一次性初始化守卫（InitGuard）保证全程序至多构造一次。
- **编译期边界与声明类型环**　所有编译期求值（含静态初始化、[`comptime(...)`](08-comptime-and-metaprog.md#ct-eval-forms) 与 `comptime const`）均按 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) **禁止读取任何运行期全局变量或运行期静态字段的值**（需要跨常量复用的值应声明为 `comptime const` / `static comptime const`）。全局或静态变量的声明类型表达式（如 `typeof(...)`）形成循环依赖时报编译错误。取静态符号地址只依赖目标类型和符号身份，类型无环时允许地址互指。动态初始化不静态禁止跨全局值引用；若在某全局或静态对象完成动态初始化前提前读取、写入或调用其成员，属运行期 UB（[`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）。
- **正常退出与模块卸载逆序析构**　对[非平凡可析构](04-calls-and-lifecycle.md#drop-trivial)的运行期全局与静态对象，在其动态初始化完成时刻登记退出析构（泛型动态静态字段仅在其一次性守卫完成构造时登记一次）。进程正常退出（或 InkVM 卸载对应模块）时，严格按动态初始化完成的**逆序**执行 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)。在后续全局析构期间访问已析构全局对象属运行期 UB（[`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）。

下例对比静态初始化、显式 `comptime(...)`、运行期动态初始化、纯地址互指与 `#[init]`：

```ink
#[reflect] struct A {}
#[reflect] struct B {}
struct Config {}

struct State {
    const id: i32;
    const next: *const State;
}

comptime const BaseVal: i32 = 10;
func readA() -> i32 { return A + 1; }
func computeTable() -> array[i32, 3] { return [1, 2, 3]; }

const Table: array[i32, 3] = comptime(computeTable()); // OK: 显式 comptime(...) 静态初始化（落只读段）
var Counter: i32 = 0;                                  // OK: 字面量静态初始化
const CounterPtr: *const i32 = &Counter;               // OK: 只读指针静态符号地址重定位
const StateA: State = State(id = 1, next = &StateB);   // OK: 声明类型无环的纯静态地址互指
const StateB: State = State(id = 2, next = &StateA);   // OK: 静态重定位打破循环
const Registry: array[RuntimeTypeInfo, 2] = [runtimeTypeInfo(A), runtimeTypeInfo(B)]; // OK: 静态只读反射句柄

const A: i32 = BaseVal;                                // OK: 静态初始化
const DynamicB: i32 = readA();                         // OK: 运行期动态初始化（同模块按声明序位于 A 之后）
var GlobalCfg: *Config = new Config();                 // OK: 运行期动态初始化（不再强制绕行 #[init]）
var LazyCfg: *Config = nullptr;                        // OK: 静态初值为 nullptr，按需由 #[init] 控制优先级

#[init(priority = -100)]
func initEarly() -> void {
    LazyCfg = new Config();                            // OK: 负优先级 #[init] 早于普通模块动态全局初始化
}

// var BadUninit: i32;                                      // Error: 非 #[linkImport] 全局变量禁止省略初始化器
// comptime const BadReadRuntime: i32 = A + 1;              // Error: 编译期求值禁止读取运行期全局 const A
// const BadComptimeRead: i32 = comptime(readA());          // Error: comptime(...) 内禁止读取运行期全局 const A
// const BadTypeCycleA: (typeof(BadTypeCycleB)) = 1;        // Error: 声明类型表达式循环依赖
// const BadTypeCycleB: (typeof(BadTypeCycleA)) = 2;
```

### basic-init-hook

**`#[init]` / `#[init(priority = N)]` 声明约束** `[DONE]`

- `#[init]` 的适用目标、参数、重复性及与 `#[noreturn]` 的组合限制见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)。初始化钩子禁止重载，也不能标注 `#[abi(...)]`、`#[linkImport]` 或 `#[linkExport]`。
- 即使标为 `public`，用户代码也不能调用、取函数值、在 `typeof` 中引用或显式导入此函数。通配导入跳过它。
- 参与最终链接或被入口模块[直接、间接导入](#basic-module-path)的模块均在启动时执行一次初始化钩子，含只用于编译期的导入。InkVM 动态加载时，在首次调用导出符号前仅初始化本次新加载且未初始化的模块。两种场景的顺序见 [`basic-init-order`](#basic-init-order)。

```ink
#[init]
func initDefault() -> void {}                // OK: priority = 0

#[init(priority = -100)]
func initEarly() -> void {}                  // OK: 早于默认优先级执行

// #[init]
// func badInit(x: i32 = 0) -> void {}       // Error: 必须严格零形参
```

### basic-init-order

**模块动态全局初始化与 `#[init]` 钩子的执行顺序** `[DONE]`

[静态初始化](#basic-global-init)在加载时就绪。随后按以下三阶段顺序执行启动初始化。输入文件顺序、文件系统枚举顺序和导入语句的书写顺序都不参与排序。依赖图包含全部[显式导入依赖](#basic-module-path)与以下隐式依赖：

- 除 `std.builtin` 自身外，各模块都依赖 `std.builtin`。自动加载[核心包](#basic-prelude-builtin)时，普通模块还依赖 `std.core` 包内各模块。核心包内模块之间只计显式导入。
- 实际使用 Prelude 的 `Map` 或触发无期望类型的默认字典字面量时，依赖 `Map` 所属模块。

**三阶段启动顺序**

1. **`priority < 0` 的 `#[init]` 分组**：按 `priority` 从小到大逐组执行；执行完一组后再执行下一组，跨组依赖不改变顺序。每组仅以本组有钩子的模块为顶点，若 `v` 直接或间接依赖另一顶点 `u`（可达性须经过本组无钩子的模块），加入 `u → v`。组内依赖图有环（同一强连通分量的两个不同模块在同组均有钩子）时报编译错误；否则反复选取零入度顶点中规范化全限定路径最小（逐段按 UTF-8 字节序比较，相同前缀下较短路径优先）的模块，按[展开后声明顺序](08-comptime-and-metaprog.md#meta-expand-order)执行其本组钩子后移除。
2. **模块动态全局与静态字段初始化**：在全部负优先级 `#[init]` 完成后、默认 `priority = 0` `#[init]` 之前执行。跨模块沿上述模块依赖图缩点后的强连通分量（SCC）拓扑序执行（无环依赖间严格先初始化被依赖模块，零入度分量按其最小规范模块路径 UTF-8 字节序最小优先）；同包循环导入形成多模块 SCC 时**不报编译错误**，分量内各模块按规范模块路径 UTF-8 字节序依次执行。单个模块内按[展开后声明顺序](08-comptime-and-metaprog.md#meta-expand-order)依次初始化其顶层动态全局变量、本模块定义的非泛型具体类型动态静态字段，以及本模块触发且尚未构造的泛型运行期静态字段（经一次性守卫去重）。
3. **`priority >= 0` 的 `#[init]` 分组**：自 `priority = 0` 起按 `priority` 从小到大逐组执行，依赖建图、同组环报错与模块/钩子排序规则与步骤 1 完全一致。

InkVM 动态加载新模块时，仅对本次新加载且尚未初始化的模块集合按上述三阶段执行；程序正常退出或 InkVM 卸载模块时，按 [`basic-global-init`](#basic-global-init) 的完成逆序执行全局析构。

---

## 3. 命名空间、声明顺序与作用域

### basic-namespace-single

**单一命名空间** `[DONE]`

类型、变量、常量、函数和模块别名共享名称空间。同一声明空间内，除[合法重载](#basic-overload-dims)和[局部遮蔽](#basic-scope-shadow)外，不同实体不得重名。

同一类型直接声明的字段按展开后的名字判重。即使卫生标记不同，字段同名也报编译错误。类继承成员的冲突检查见 [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch)，限定的 `InstanceMethodName` 见[显式接口实现](06-oop-and-interfaces.md#iface-class-ref-self)，多个接口引入同名声明见 [`iface-disambig`](06-oop-and-interfaces.md#iface-disambig)。

循环与 `switch` 的标签使用独立名称空间，动态标签以展开后的名字判断。禁止与同函数或同层声明展开作用域内仍活跃的外层标签重名。并列语句可复用标签。进入局部函数、闭包或局部类型的方法体时重置标签作用域。跳转边界见 [`drop-defer-control`](04-calls-and-lifecycle.md#drop-defer-control) 和 [`ct-for`](08-comptime-and-metaprog.md#ct-for)。

### basic-decl-order

**声明顺序与前向引用** `[DONE]`

- **模块顶层声明与复合类型 / 接口成员**的名称可见性与声明先后无关，支持任意前向引用与互相引用。需要确定声明顺序时，见 [`meta-expand-order`](08-comptime-and-metaprog.md#meta-expand-order)。
- **函数体与局部词法块内的声明**：按源码先后顺序生效（先声明后使用）；`LocalFuncDecl` 与 `LocalTypeDecl` 自声明头起即进入作用域（允许直接自递归，禁止声明前前向互递归）；`LocalTypeAliasDecl` 先在既有作用域求值右侧 `= Expr`，完成后再入域（支持 `using T = array[T, 2];` 遮蔽外层 `T`）。
- **环检测与合法递归**：
  - 编译期常量、`using` 别名、按值无限尺寸或对齐依赖布局（含 `array[Self, 0]` 这类零长但仍依赖元素对齐的递归字段）以及元编程展开形成循环依赖时，均报编译错误（全局变量/静态字段的声明类型环检测、静态/动态初始化边界及纯地址互指见 [`basic-global-init`](#basic-global-init)，元编程环见 [`meta-expand-order`](08-comptime-and-metaprog.md#meta-expand-order)）；
  - 经裸指针、引用、切片（`slice[T]` / `mut_slice[T]`）、接口指针/引用（`*Interface` / `&Interface`）或[函数值和函数指针](04-calls-and-lifecycle.md#closure-fn-value)打破布局循环的递归类型均合法（如 `class Node { var next: *Node = nullptr; }`、`struct Graph { var edges: slice[Graph]; }`）。

### basic-scope-shadow

**局部同名遮蔽（Shadowing）与名称绑定时机** `[DONE]`

- 内层局部声明遮蔽外层同名绑定或整个重载集，查找顺序见 [`basic-prelude-builtin`](#basic-prelude-builtin)。模板参数的遮蔽限制见 [`gen-two-phase`](07-generics.md#gen-two-phase)。
- 形参、循环头和分支头各自位于主体块的外层，主体内可遮蔽头部绑定。同一形参列表不能重复使用具名形参名。
- 同一块中，后续局部变量声明可遮蔽先前的局部值绑定。局部函数、类型和别名不得与同块内的其他声明重名。
- 每个 `VarBinding` 先在已有作用域解析类型和初值，再引入新绑定。无初值的 `var x: i32;` 也立即遮蔽旧值，新绑定的使用限制见 [`mem-raii-assign`](03-memory-and-ownership.md#mem-raii-assign)。同一 `VarDecl` 的各项从左到右依次生效，后项能看到前项，各项不得重复引入同名绑定。
- `VarBinding` 和 `TupleBinding` 中的 `_` 不引入名字，同一声明中可以重复使用。匿名绑定如何取得值见 [`place-category`](03-memory-and-ownership.md#place-category)，清理见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)。
- `for (x in x)` 的源表达式和闭包的所有捕获初始化器都在外层作用域解析。例如 `lambda[x = x + 1, y = x * 2]() {}` 中两个右侧都读取外层 `x`。
- 遮蔽产生独立存储，旧绑定仍活到块尾。先前注册的 `defer`、已有借用及捕获沿用原绑定，析构顺序见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)。

**元组解构**

- 右侧求值完成后，全部具名分量同时生效。`move(pair)` 按分量转移所有权。嵌套解构内的名字也不可重复。匿名剩余项 `...` 不引入名字。
- 每层最多一个剩余项，可在任意位置。先匹配前后固定分量，剩余项按原顺序组成元组。即使只剩零个或一个分量，类型仍为 `tuple[]` 或 `tuple[T]`。
- 省略类型时保留原元组的引用分量。具名引用须用 `const`，忽略引用无需绑定。若 `refPair` 首项为引用，`var (_, n) = refPair;` 合法，`var (r, n) = refPair;` 报错。显式标注非引用元组类型时逐项读取并执行隐式转换。

```ink
func shadowBindingTimingDemo(opt: *const i32) -> i32 {
    var x: i32 = 1;
    const p: *const i32 = &x;             // 指向旧 x₁（= 1），持续存活至函数块结束
    defer _ = x;                          // 注册点绑定旧 x₁
    var x = x + 1;                        // OK: 右侧 x 绑定旧 x₁，新 x₂（= 2）在语句结束后生效
    const x = x * 10;                     // OK: 冻结新绑定 x₃（= 20），右侧 x 绑定 x₂

    var (a, b): tuple[i32, i32] = (1, 2);
    var (a, b) = (b, a);                  // OK: 右侧在旧作用域完整求值后，新 (a, b) = (2, 1) 同时生效
    // var (dup, dup) = (1, 2);           // Error: 同一 TupleBinding 内禁止重复绑定名

    var y = 10;                           // 旧 y₁ 为 i64
    var y: i32;                           // OK: 声明结束后新 y₂（i32）以未初始化状态遮蔽旧 y₁
    // y = y + 1;                         // Error: 读取未初始化的新 y₂（不再指向旧 y₁）
    y = 3;

    var cur: *const i32 = opt;
    const cur = cur;                      // OK: 同名冻结为不可变局部快照
    if (cur != nullptr) {
        return x + a + b + y + *p + *cur;
    }
    return x + a + b + y + *p;
}
```

### basic-decl-context

**声明位置与协议保留名** `[DONE]`

按直接包含 `TypeMember` 的类型或 `extend` 定义体检查成员的声明位置。手写成员、`comptime if / for` 展开的成员、拼接和装饰器生成的成员遵循同一规则。分支检查时机见 [`gen-two-phase`](07-generics.md#gen-two-phase)。独立的 `Code[CodeKind.TypeMember]` 片段在插入目标定义体时才检查其直接成员的宿主限制。

- `EnumCaseDecl` 仅允许出现在 `enum` 主定义体内。即使 `extend` 的目标是枚举，也不得向其追加变体。例如 `quote[CodeKind.TypeMember] { case A; }` 可插入 `enum` 主定义，插入 `struct` 时报告编译错误。
- `enum` 禁止声明实例字段，即不带 `static` 的 `MemberVarDecl`，包括 `var` 和 `const`。
- 带定义体的 `struct`、`class`、`union` 和 `enum` 均可声明 `static comptime const`，包括局部类型和嵌套类型。
- 上述四类定义还可声明 `static var` 和 `static const`，但局部类型及其嵌套类型、[`IsComptimeOnly`](08-comptime-and-metaprog.md#ct-only-types) 类型禁止声明这两种运行期静态字段。泛型类型的运行期静态字段按具体实例分别存储。`extend` 的成员限制见 [`extend-methods`](06-oop-and-interfaces.md#extend-methods)。
- 嵌套类型不隐式捕获外层实例 `self`。局部类型不能捕获外层运行期局部变量。
- 首尾均为 `__` 且长度至少为 5 个字符的标识符保留给协议，包括 `_____`。未知协议名在所有声明位置均禁止。已知协议名只能声明符合协议签名的成员方法。动态声明名在 `$#(Expr)` 展开后接受相同检查。

**声明规则索引**

声明前缀和嵌套位置见[主文法](../Ink-grammar-Rules.bnf)。以下各项只指向额外约束的定义位置。

| 主题 | 规则 |
| --- | --- |
| 初值和引用 | [全局与静态存储](#basic-global-init)、[局部首次初始化](03-memory-and-ownership.md#mem-raii-assign)、[构造器字段初始化](04-calls-and-lifecycle.md#init-definite)、[引用类型](02-types-and-conversions.md#type-builtin-compound)、[编译期绑定](08-comptime-and-metaprog.md#ct-var-scope) |
| 类型成员 | [枚举](02-types-and-conversions.md#type-enum-discriminant)、[联合体](03-memory-and-ownership.md#mem-union-pod)、[接口](06-oop-and-interfaces.md#iface-class-ref-self)、[扩展](06-oop-and-interfaces.md#extend-methods) |
| 生命周期协议 | [`__construct__` 与 `__init__` 的声明](04-calls-and-lifecycle.md#init-syntax-scope)、[析构](04-calls-and-lifecycle.md#drop-raii-aggregate)、[拷贝构造与赋值协议](03-memory-and-ownership.md#mem-copy-protocol) |
| 其他协议 | [运算、调用与转换](05-expressions-and-flow.md#op-protocol-table)、[集合字面量](05-expressions-and-flow.md#op-collection-literal)、[迭代](05-expressions-and-flow.md#iter-for-in) |
| 属性和装饰器 | [属性目标与参数](08-comptime-and-metaprog.md#attr-model)、[装饰器目标与输出](08-comptime-and-metaprog.md#meta-decorator-slots) |
| 函数与链接 | [转发形参](04-calls-and-lifecycle.md#call-param-forward)、[函数、局部函数与回调 ABI](09-layout-and-ffi.md#ffi-abi)、[C 变参](09-layout-and-ffi.md#ffi-c-variadic)、[全局链接和不透明声明](09-layout-and-ffi.md#ffi-link-symbol) |

### basic-contextual-self

**上下文隐式类型绑定 `Self`** `[DONE]`

`Self` 在词法层是普通标识符。其隐式类型绑定不属于 `std.builtin`，不进入隐式 Prelude，也不能写作 `std.builtin.Self`。

| 作用域 | 独立类型名 `Self` 的含义 |
| --- | --- |
| `struct`、`class`、`union`、`enum` 的 `BaseClause` 和定义体 | 当前类型，含其模板参数，如 `Wrapper[T]` |
| `extend T` 的定义体 | 扩展目标 `T` |
| `interface` 的 `BaseClause` 和定义体 | 禁止使用。不注入绑定，也不查找外层 `Self` 或用户定义的 `struct Self` |
| 上述作用域之外 | 按普通标识符查找 |

嵌套复合类型的 `Self` 遮蔽外层绑定。接口默认方法体内的局部类型（`LocalTypeDecl`）也按自身的声明种类处理。例如，默认方法中若声明 `struct Node { var next: *Self = nullptr; }`，字段中的 `Self` 指代 `Node`。

在绑定了 `Self` 的复合类型、`extend` 以及 `interface` 作用域内，禁止将 `Self` 重声明为成员、嵌套类型、枚举变体、类型别名、模板参数、方法形参、局部函数、局部变量或闭包捕获项。模块限定路径 `modAlias.Self` 不受影响。

---

## 4. `std.builtin`、`std.core` 与隐式 Prelude

### basic-prelude-builtin

**隐式 Prelude 的来源与名称查找顺序** `[DONE]`

每个模块的最外层都有一个隐式 Prelude 作用域。各层引入的名称及保留级别见 [`basic-prelude-reserved`](#basic-prelude-reserved)。

| 来源 | 自动进入 Prelude 的符号 |
| --- | --- |
| [基础模块 `std.builtin`](../std/builtin.md#基础类型) | 全部公开顶层符号。主定义中的方法通过类型或实例访问 |
| [核心包 `std.core`](../std/core.md) | 公开的核心 Prelude 导出、内置类型核心扩展和[范围族的包含协议扩展](../std/range.md#范围包含) |
| [上层标准库模块](../std/collections.md#映射) | 仅软重导出[字典字面量默认类型](02-types-and-conversions.md#type-stdlib-bridge) |

`std.core` 与用户模块一样受[模块级可见性](#basic-vis-default)约束。显式导入与 Prelude 引用同一份声明。

普通包默认加载核心包。无核心包模式保留 `std.builtin`，不自动引入 `std.core` 的符号和扩展。普通调用按可见成员查找，语法脱糖仅在实际需要缺失的语言项时报错。例如，在没有其他扩展的模块中，`s: slice[i32]` 仍可调用 [`s.len()`](../std/builtin.md#切片)，直接写 [`for (x in s) {}`](05-expressions-and-flow.md#iter-for-in) 会因缺少[迭代方法](../std/core.md#数组与切片迭代)报错。

非限定名称按以下顺序查找，命中即停止。模板中何时能确定查找结果见 [`gen-dependent-lookup`](07-generics.md#gen-dependent-lookup)。

1. **局部词法块与当前函数、方法或闭包的形参**。由内向外查找。外层模板参数的可见性与防遮蔽规则见 [`gen-two-phase`](07-generics.md#gen-two-phase)。
   - `LocalFuncDecl`（含泛型局部函数和局部 `comptime func`）不捕获外层局部状态。外层局部值绑定中只有 `comptime const` 可见，即使只读也不得直接引用外层 `comptime var`。需要捕获时使用[显式闭包](04-calls-and-lifecycle.md#closure-type-anon)。
   - 进入 `LambdaExpr` 的函数体或 `LocalTypeDecl` 的方法体时截断外层运行期局部作用域。
2. **当前复合类型、`interface` 或 `extend` 的上下文作用域**。由内向外查找类型和方法的模板参数，以及本类型及继承链上的嵌套类型、类型别名和 `static` 成员。`Self` 单独按 [`basic-contextual-self`](#basic-contextual-self) 绑定。实例字段和实例方法不进入非限定查找，必须显式写作 `self.member`。
3. **当前模块顶层声明与显式 `import`**（含显式 `import std.builtin;` / `import std.core;`）。
4. **隐式 Prelude**（若函数/块内局部绑定遮蔽了 `std`，须先避开遮蔽再使用 `std.builtin.*` 消歧；模块顶层禁止重定义 `std`）。

下例中，`saved` 在初始化时保存 `n` 的值，`echo(n)` 取得[调用语句展开时的快照](08-comptime-and-metaprog.md#ct-var-scope)。

```ink
func localValues() -> i32 {
    comptime var n: i32 = 1;
    comptime const saved: i32 = n;
    func read() -> i32 { return saved; }
    func echo(value: i32) -> i32 { return value; }
    // func bad() -> i32 { return n; }  // 编译错误，局部函数不能直接读取外层 n
    comptime { n = 2; }
    return read() + echo(n);            // 1 + 2
}
```

### basic-prelude-reserved

**保留名称、软预声明与消歧** `[PARTIAL]`

**硬保留名称**只能由工具链在所属位置定义一次。基础模块中[绑定到内置类型的源码声明](02-types-and-conversions.md#type-builtin-representation)就是该定义。禁止在模块顶层重定义或用作导入别名。成员和局部绑定可遮蔽这些名字。用 `std.builtin.i32`、`#[std.builtin.align(16)]` 等全限定写法消歧。预置的 `std` 根下挂载 `std.builtin`、`std.core` 和显式导入的标准库模块。

| 类别 | 名称 |
| :--- | :--- |
| 标准库根命名空间 | `std`（提供 `std.builtin.*` 与 `std.core.*` 消歧路径） |
| 内置属性 | [内置属性表](08-comptime-and-metaprog.md#attr-model)中的全部非限定名称，如 `abi`、`repr`、`init` |
| 基础与核心类型 | `i8`、`i16`、`i32`、`i64`、`u8`、`u16`、`u32`、`u64`、`isize`、`usize`、`f32`、`f64`、`bool`、`char`、`void`、`string`、`type`、`slice`、`mut_slice`、`array`、`tuple`、`Code` |

**软预声明名称**可被同模块声明或显式 `import` 遮蔽。被遮蔽时，使用所属模块的全限定路径消歧，如 `std.builtin.MetaTarget.Field`、`std.builtin.move(x)`、`std.core.Range[T]`、`std.core.swap`、`std.core.allocArray`。

| 归属 | 类别 | 名称 |
| :--- | :--- | :--- |
| `std.builtin` | [标准库可选值](../std/optional.md#可选值) | `optional` |
| `std.builtin` | 编译期枚举 | `CodeKind`、`AttrRetention`、`MetaTarget`、`DecoratorRole`、`DeclScope` |
| `std.builtin` | 编译期反射与装饰器 | `TypeInfo`、`TemplateParamInfo`、`FieldInfo`、`MethodInfo`、`ParamInfo`、`VariantInfo`、`DiscriminantValue`、`AttrInfo`、`DeclInfo`、`FuncInfo`、`TypeDeclInfo`、`FuncDeclInfo`、`FieldDeclInfo`、`ParamDeclInfo`、`VariantDeclInfo`、`VarDeclInfo`、`WrapFuncInfo`、`TypeAugment`、`InterfaceAugment`、`FuncWrap` |
| `std.builtin` | 运行期反射，见 [`reflect-runtime`](10-reflection.md#reflect-runtime) | [`TypeKind`](10-reflection.md#reflect-type-kind)、`RuntimeTypeInfo`、`RuntimeFieldInfo`、`RuntimeMethodInfo`、`RuntimeVariantInfo`、`RuntimeTagInfo` |
| `std.core` | [范围族](../std/range.md#范围类型) | `Range`、`RangeInclusive`、`RangeFrom`、`RangeTo`、`RangeToInclusive`、`RangeFull` |
| `std.core` | [槽位交换](../std/memory.md#槽位交换)与[动态堆数组](../std/memory.md#动态堆数组) | `swap`、`allocArray`、`freeArray` |
| 上层标准库模块 | 字典字面量的默认类型，见 [`type-stdlib-bridge`](02-types-and-conversions.md#type-stdlib-bridge) | `Map` |

核心包的公开类型不一定有软预声明。例如，[字符迭代器](../std/string.md#字符迭代器)使用全限定名 `std.core.CharIterator`，短名 `CharIterator` 不自动进入 Prelude。

`Map` 在无期望类型字典字面量中的默认桥接规则见 [`op-collection-literal`](05-expressions-and-flow.md#op-collection-literal)；其全限定模块路径尚未确定 `[OPEN]`，不能写成 `std.builtin.Map` 或 `std.core.Map`。

下列原语均为 `std.builtin` 的软预声明。标为 Special Form 的原语只能直接调用，不能作为函数值传递或取地址。

| 类别 | 调用形式 | Special Form | 说明与规则 |
| :--- | :--- | :---: | :--- |
| 编译期查询 | `std.builtin.typeInfo(T)`、`declShape(T)`、`isUnmanaged(T)`、`isMovable(T)` | 是 | 编译期类型/骨架/属性查询（[`meta-reflect-comptime`](10-reflection.md#meta-reflect-comptime)、[`meta-expand-order`](08-comptime-and-metaprog.md#meta-expand-order)、[`mem-unmanaged-def`](03-memory-and-ownership.md#mem-unmanaged-def)、[`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move)） |
| 编译期查询 | `std.builtin.isCopyConstructible(T)`、`isCopyAssignable(T)` | 是 | [拷贝能力查询](03-memory-and-ownership.md#mem-copy-protocol) |
| 编译期查询 | `std.builtin.hasEq(T)`、`hasLt(T)`、`hasLe(T)`、`hasGt(T)`、`hasGe(T)` | 是 | [比较运算查询](05-expressions-and-flow.md#op-comparison-query) |
| 编译期查询 | `std.builtin.packLen(pack)` | 是 | 查询参数包长度 `usize`（[`gen-packs-and-value-params`](07-generics.md#gen-packs-and-value-params)） |
| 编译期查询 | `std.builtin.typeof(expr)` | 是 | 分层不求值上下文提取静态 `type`（[`ct-typeof`](08-comptime-and-metaprog.md#ct-typeof)） |
| 编译期诊断与 IO | `std.builtin.compileError(msg)`、`compileWarning(msg)` | 是 | 自定义编译期错误与告警（[`ct-limits-io`](08-comptime-and-metaprog.md#ct-limits-io)） |
| 编译期诊断与 IO | `std.builtin.readFile(path)`、`readFileBytes(path)` | 否（`comptime func`） | 编译期受控只读文件 IO（[`ct-limits-io`](08-comptime-and-metaprog.md#ct-limits-io)） |
| 所有权 / 底层内存 | `std.builtin.move(expr)`、`addrOf(expr)` | 是 | 破坏性移动（[`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move)）与无视 `type` 构造优先级的强制取址（[`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)） |
| 所有权 / 底层内存 | `std.builtin.allocBuffer[T](cap)`、`freeBuffer[T](buf)`、`ptrTake[T](src)` | 否 | 原始未初始化缓冲管理与槽位搬移读出（[`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete)） |
| 所有权 / 底层内存 | `std.builtin.ptrAddr(p)`、`ptrData(p)` | 是 | [地址提取](02-types-and-conversions.md#type-builtin-compound)与[编译期限制](08-comptime-and-metaprog.md#ct-materialize) |
| 显式转换 | `std.builtin.cast[T](expr)`、`dynCast[T](expr)`、`checkCast[T](expr)`、`constCast[T](expr)`、`ptrCast[T](expr)`、`bitCast[T](expr)` | 是 | 六类显式转换原语（[`conv-explicit-cast`](02-types-and-conversions.md#conv-explicit-cast)） |
| 运行期反射 / 布局 | `std.builtin.runtimeTypeInfo(T)`、`runtimeTypeOf(obj)`、`runtimeSizeOf(obj)`、`runtimeAlignOf(obj)` | 是 | 静态/动态运行期反射与布局查询（[`reflect-runtime`](10-reflection.md#reflect-runtime)） |

[`Self`](#basic-contextual-self) 和[未定型数字的内部类型](08-comptime-and-metaprog.md#ct-only-types)另有名称规则。

---

## 5. 可见性与访问控制

### basic-vis-default

**默认可见性与模块级 `private` 边界** `[DONE]`

- 顶层声明、复合类型成员与 `extend` 成员省略 `public` / `private` 修饰符时，默认可见性均为 **`private`**。显式接口实现的调用限制见 [`iface-class-ref-self`](06-oop-and-interfaces.md#iface-class-ref-self)。
- `private` 的封装边界为**所属模块**：
  - 同一模块内的任意函数、嵌套类型、同模块 `extend` 块以及展开落入同模块的元编程生成代码（见 [`meta-quote-hygiene`](08-comptime-and-metaprog.md#meta-quote-hygiene)），均可访问该模块的 `private` 声明与成员；
  - 跨模块严格不可见，语言不设 `friend` 机制。

### basic-vis-inherited

**`interface` 成员与 `enum` 变体的可见性** `[DONE]`

- `interface` 成员**恒继承**所属 `interface` 的可见性（文法层禁止在接口成员上单独标注 `public` / `private`）。
- `enum` 变体恒继承所属 `enum` 的可见性。

### basic-vis-consistency

**可访问性一致性约束** `[OPEN]`

> `public` 声明的公开签名引用 `private` 类型时，哪些情形报错、哪些情形豁免尚未确定。涉及的位置包括形参类型、返回类型、字段类型、`class` 基类、`interface` 父接口及 `where` 约束。

---

## 6. 签名与重载规则

### basic-overload-dims

**参与重载区分的维度** `[DONE]`

模块顶层函数、复合类型和接口的成员方法、`extend` 方法可以重载。协议方法还须遵守各自的声明限制。局部函数按 [`basic-scope-shadow`](#basic-scope-shadow) 处理。以下维度用于区分重载。

1. 形参个数；
2. 形参静态类型；
3. 命名参数标签（匿名形参 `_` 与不可命名绑定的形参包均不携带命名标签，在命名维度不与具名形参区分）；
4. 模板参数的个数、顺序和种类（类型、值、类型包、值包）。按 α-重命名判等，模板参数名不参与区分。值参数还区分具体类型，如 `N: i32` 与 `N: usize`。
5. 接收者的 `&self` 与 `&const self` 可以区分重载，按[接收者地点](04-calls-and-lifecycle.md#call-overload-ranking)决议。按值 `self` 不能仅凭传递方式与引用接收者重载。

**模板重载的登记条件**

签名冲突时，仅泛型函数和泛型方法可凭约束共存，且所有冲突模板都须显式声明 `where (...)`，否则在登记时报重复定义。扩展成员的登记见 [`extend-methods`](06-oop-and-interfaces.md#extend-methods)。

调用点筛选、分级与歧义判定见 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable)–[`call-overload-tiebreak`](04-calls-and-lifecycle.md#call-overload-tiebreak)。

### basic-overload-excluded

**不参与重载区分的维度** `[DONE]`

只在以下方面不同的声明视为冲突，模板共存条件见 [`basic-overload-dims`](#basic-overload-dims)。

- **返回类型**；
- 非 `self` 形参的传递方式，包括同一底层类型的按值、可写引用、只读引用及 `forward`，形参包同理。接收者的例外见 [`basic-overload-dims`](#basic-overload-dims)。
- 默认实参的有无和内容、`comptime` 修饰、调用约定和[类方法的虚分派属性](06-oop-and-interfaces.md#class-inherit-vdispatch)。
- 同一类型及继承链中的静态方法与实例方法。将实例方法的 `self` 视作首参后，若其余维度相同，则二者冲突。例如 `static func f(x: S)` 与 `func f(&self)` 都能被 `S.f(s)` 调用。
- 同一重载集中，C 变参原型与另一函数不得具有完全等价的固定前缀签名。不同前缀的调用排名见 [`call-overload-ranking`](04-calls-and-lifecycle.md#call-overload-ranking)，外部符号冲突另按 [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol) 判定。

```ink
func f(x: i32) -> void {}
// func f(x: &i32) -> void {}                           // Error: 禁止仅靠按值与引用类型重载

template[T: type] func g(x: T) -> void {}
// template[T: type] func g(forward x: T) -> void {}    // Error: forward 不参与重载区分

// 两个 inspect 模板都声明了 where，且这里的两个条件互补
template[T: type] where (isUnmanaged(T))
func inspect(x: T) -> string { return "pod"; }

template[T: type] where (!isUnmanaged(T))
func inspect(x: &const T) -> string { return "managed"; }

// template[T: type] func badFallback(x: T) -> void {}
// template[T: type] where (T == i32) func badFallback(x: T) -> void {} // Error: 冲突模板须全员显式携带 where
```

---

## 7. 抽象执行顺序与副作用边界

### basic-exec-order

**求值顺序与副作用** `[PARTIAL]`

优先级和结合方向决定表达式分组。编译期和运行期遵循相同的求值顺序。下表所列语法有专门规定时，优先适用该规定。

- **二元运算**先求值左操作数，再求值右操作数。短路时跳过右操作数。运算符脱糖为协议调用时仍按源表达式的操作数顺序求值。例如，[`f() !in g()`](05-expressions-and-flow.md#op-protocol-table) 依次调用 `f()` 和 `g()` 各一次。
- **调用**先求值被调用表达式或方法接收者，再按源码从左到右求值显式实参。命名实参按书写顺序求值，包展开项按展开顺序求值。最后按形参声明顺序求值省略的默认实参。实参的求值顺序不改变[形参的析构顺序](04-calls-and-lifecycle.md#drop-order)。
- **元组字面量**按展开后的书写顺序从左到右求值，每个分量表达式只求值一次。若 `next()` 依次返回 `1`、`2`，则 `(next(), next())` 得到 `(1, 2)`。

调用和元组字面量均逐项完成取值、转换以及传参或分量初始化，再开始下一项。按值时完成拷贝、移动或就地构造，按引用时完成绑定。移出冲突见 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move)。

例如，以下两种写法各自从局部声明 `var x: i32 = 1;` 开始。`(x, move(x))` 先拷贝再移出，得到 `(1, 1)`。`(move(x), x)` 的第二项读取了已移出的 `x`，报编译错误。

| 操作 | 规则 |
| --- | --- |
| 短路 | [逻辑与指针回退](05-expressions-and-flow.md#op-nullable-ops)、[指针判空链](05-expressions-and-flow.md#op-optional-chain) |
| 绑定和写入 | [分配与原地构造](03-memory-and-ownership.md#mem-new-delete)、[多绑定](#basic-scope-shadow)、[普通赋值](03-memory-and-ownership.md#mem-raii-assign)、[解构赋值](03-memory-and-ownership.md#place-category)、[复合赋值](05-expressions-and-flow.md#op-compound-assign) |
| 集合和分支 | [集合字面量](05-expressions-and-flow.md#op-collection-literal)、[分支头初始化](05-expressions-and-flow.md#flow-if-init)、[多路分支](05-expressions-and-flow.md#flow-switch) |
| 循环与清理 | [经典循环](05-expressions-and-flow.md#flow-for-classic)、[迭代](05-expressions-and-flow.md#iter-for-in)、[退出与返回](04-calls-and-lifecycle.md#drop-order)、[析构链](04-calls-and-lifecycle.md#drop-raii-aggregate) |
| 优化 | [运行期常量折叠](02-types-and-conversions.md#arith-comptime-vs-fold) |

`[OPEN]` 并发内存模型尚未确定。
