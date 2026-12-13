# 01. 基础语义概念（Basic Concepts） `[PARTIAL]`

本册定义横向贯穿 Ink 全语言的基础语义地基（对应 C# `basic-concepts` 与 C++ `[basic]` 章节职责）：程序与模块组织、全局初始化顺序、命名空间与声明顺序、隐式 Prelude、可见性边界、签名与重载、以及抽象执行序。

- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`TranslationUnit`、`ImportDecl`、`Visibility`、`DeclName`、`FuncSignature`）
- **配套架构**：跨模块元数据与循环模块组求值细节见 [architecture.md](architecture.md)

---

## 1. 程序与模块模型

### basic-program-entry

**程序入口点与终止** `[OPEN]`

> **暂缓细化**：可执行程序的入口函数（如 `main` 的允许签名、命令行参数与退出码传递）以及进程正常/异常终止时的清理契约待进入完整程序链接阶段前拍板；运行期全局变量静态初始化与模块级启动前初始化顺序已由 [`basic-global-init`](#basic-global-init)、[`basic-init-hook`](#basic-init-hook) 与 [`basic-init-order`](#basic-init-order) 确定。

### basic-module-path

**模块源码根树形映射与相对导入锚点** `[DONE]`

- **绝对导入与模块命名空间绑定**：
  - `import a.b.c;` 从源码根（或配置的包根，如 `std.*`）查找 `<root>/a/b/c.ink` 或 `<root>/a/b/c/mod.ink`，在当前模块作用域建立限定模块路径 `a.b.c`（访问其公开导出写作 `a.b.c.Sym`）；同一作用域内共享公共父路径前缀的多条 `import`（如 `import a.b.c;` 与 `import a.b.d;`）自动合并入同一模块命名空间树，不构成名称冲突；
  - `import a.b.c as alias;` 仅将模块直接绑定为单段别名 `alias`（访问写作 `alias.Sym`）。
- **路径双向唯一性（模块路径 ↔ 源文件一一对应）**：
  - **正向唯一（路径歧义）**：若同一规范化模块路径同时存在 `<root>/a/b/c.ink` 与 `<root>/a/b/c/mod.ink`，直接报模块路径歧义错误。
  - **反向唯一（保留 `mod` 路径段与物理身份唯一性）**：
    - `mod` 在词法层仍为普通 `IDENTIFIER`（可用于变量、函数、类型等常规声明名），但在模块路径系统中**保留专用于目录入口文件名 `mod.ink`**，**禁止作为任何模块路径段或子模块名**：绝对或相对模块路径中任意一段为 `mod`（如 `import mod;`、`import a.mod;`、`import a.mod.b;`、`from .mod import x;`）均直接报保留模块路径段错误；源码树中的 `<root>/a/mod.ink` 唯一对应规范化路径 `a`（包根目录 `<pkg_root>/mod.ink` 唯一对应包根模块自身），不得同时以 `a.mod` 等路径导入；
    - 模块路径各段与磁盘目录名、源文件名执行**大小写精确匹配**（即便在大小写不敏感文件系统上，大小写不一致亦直接报错，避免 `import A` 与 `import a` 将同一文件映射为两个模块，并保证跨平台一致性）；
    - 经由绝对导入、相对导入（`.` / `..`）或本地别名 `as` 引用的同一模块统一归一至其唯一规范化全限定模块路径；若两条不同规范化模块路径经符号链接或包根重叠指向同一规范物理文件，直接报模块路径别名冲突错误，确保单个物理源文件在一次编译中仅拥有唯一模块身份、绝不重复加载或实例化。
- **相对导入锚点与 `from ... import` 解析**：
  - `from .x import ...`（1 个点）锚定到当前模块所在目录（`a/b.ink` 与 `a/mod.ink` 均锚定至 `<root>/a/`）；`..`（2 个点）锚定到上一级父目录，以此类推；相对层级越出包根目录直接报编译错误；
  - `from m import Name;` 优先在目标模块 `m` 中查找公开导出符号 `Name`（对 `from . import Name;` 先查找当前目录 `mod.ink` 的公开导出符号 `Name`）；若不存在同名导出符号但存在对应子模块 `<m_dir>/Name.ink` 或 `<m_dir>/Name/mod.ink`，则将该子模块作为单段名 `Name` 导入；若两者同时存在则直接报路径歧义错误。当 `Name` 为保留路径段 `mod` 时，仅允许解析目标模块 `m` 显式导出的同名符号 `mod`，**不得**回退将 `<m_dir>/mod.ink` 或 `<m_dir>/mod/mod.ink` 作为子模块导入。

### basic-module-import-conflict

**导入命名冲突与跨模块重载合并** `[DONE]`

- 同一作用域内，若导入引入的同名**非重载**符号（包括 `from m import *`、类型、变量、常量或模块别名）与本地声明或另一条 `import` 产生重名冲突，**直接报名称冲突错误**（须通过 `as` 别名或全限定路径显式消歧，不采用静默覆盖规则）。
- 若 `from m1 import f;` 与 `from m2 import f;`（或 `from m import *` 与本地顶层 `func f`）引入同名函数，则并入当前模块同一函数重载集，按 [`basic-overload-dims`](#basic-overload-dims) 校验签名共存（出现不可区分的重复签名时在模块登记期报重复定义错误）。

### basic-module-cycle

**跨包依赖 DAG 与同包循环导入边界** `[DONE]`

- **跨包 / 库（Package 级）**：严格禁止循环依赖，包依赖图必须为有向无环图（DAG）；**包（Package）**是跨库语义独立编译、包级接口扩展一致性（[`extend-orphan`](06-oop-and-interfaces.md#extend-orphan)）、增量元数据缓存与确定性链接顺序的归属边界（内部元数据与包级汇总契约见 [`arch-sema-session`](architecture.md#arch-sema-session)）。
- **同包模块之间**：允许循环 `import`，同包循环模块组（SCC）由语义分析联合解析（增量元数据与代码生成粒度见 [`arch-sema-session`](architecture.md#arch-sema-session)）。
- **初始化冲突**：若同一循环导入模块组（SCC）内存在两个或以上不同模块在同一 `priority` 桶中定义了 `#[init]` 钩子（含经由不含该桶 `#[init]` 的中间模块间接成环），按 [`basic-init-order`](#basic-init-order) 报编译错误。

---

## 2. 全局变量初始化与模块初始化钩子（`#[init]`）

### basic-global-init

**运行期全局变量与类型静态字段的静态初始化契约** `[DONE]`

为避免静态初始化顺序灾难（SIOF）、同包循环导入初始化死锁以及非空引用类型在初始化前被观测到无效零值，所有运行期全局变量（模块顶层非 `comptime` 的 `var` / `const`）与复合类型静态字段（非 `comptime` 的 `static var` / `static const`）遵循统一的纯静态初始化模型：

- **必须显式初始化（除 `#[linkImport]` 外）**：
  - 除标注 `#[linkImport]` 的外部导入全局变量（须省略初始化器，见 [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol)）外，所有模块顶层 `var` / `const` 与类型 `static var` / `static const` **均必须提供显式初始化器 `= Expr`**；禁止省略初始化器的裸声明（如 `var x: i32;`）。
- **仅允许编译期可物化静态初始化**：
  - 类型本身必须满足运行期全局存储约束（`IsComptimeOnly = false` 且 `IsStackOnly = false`，见 [`ct-only-types`](08-comptime-and-metaprog.md#ct-only-types) 与 [`mem-stack-only`](03-memory-and-ownership.md#mem-stack-only)，因此 `?type = null`、`?slice[T] = null` 与 `?mut_slice[T] = null` 仍禁止作为运行期全局变量 / 静态字段）；
  - 初始化器 `Expr` 必须在编译期求值，且求值结果满足 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 值级跨期物化规则（直接静态写入镜像 `.data` / `.bss` / `.rodata` 与符号重定位表；允许读取其他模块顶层或静态 `const` / `comptime const` 的静态初值，以及取得具静态存储期的全局符号地址或 `runtimeTypeInfo(T)` 作为静态重定位项；需要复杂静态计算时可直接调用任意合法 `func` 或配合 `comptime(...)`）；
  - **禁止**在全局变量或静态字段初始化器中执行运行期动态初始化（例如读取其他运行期 `var` 的值、调用不可编译期求值的外部 FFI 函数，或将非空 GC `class` 实例 / 动态 `interface` 值 / 非静态符号来源的非空数据裸指针 / 带捕获闭包直接作为初始值）；
  - 需要运行期动态初始化的状态（如 `load()`、堆上 GC `class` 实例、运行期存在类型 `interface` 或外部 FFI 句柄），统一声明为可空静态初值（按 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 第 4 条仅静态生成空表示，其中托管引用槽位登记为初始为空的 GC 静态根）并交由 `#[init]` 钩子初始化（例如 `var g: ?MyClass = null;` + `#[init] func initG() -> void { g = MyClass(); }`，或 `var fp: ?ptr[FILE] = null;`）。
- **早于一切 `#[init]` 就绪**：
  - 全部运行期全局变量与静态字段的静态初值在程序镜像加载阶段即已就绪，严格早于任何 `priority` 桶（负 / 0 / 正）的 `#[init]` 钩子执行；任意 `#[init]` 读取任意全局变量均保证看到确定的已初始化状态。
- **前向引用、地址互指与初始化环**：
  - 全局变量初始化器支持按 [`basic-decl-order`](#basic-decl-order) 引用模块顶层或跨模块的编译期常量、静态符号地址等；
  - **值依赖环与声明类型求值环报错**：顶层全局变量与复合类型成员字段在文法层已由 `TypedVarBinding` 强制要求显式标注 `: Type`（省略 `: Type` 如 `const A = B;` 在语法解析期直接报错，不存在无标注全局类型推导路径）；若初始化器之间因按值读取形成直接或间接循环（如 `const A: i32 = B + 1; const B: i32 = A + 1;`），或 `: Type` 中的编译期类型表达式 / 值泛型实参形成声明类型求值环或类型与初值交叉依赖环（如 `const A: (typeof(B)) = 1; const B: (typeof(A)) = 2;`、`const A: (typeof(&B)) = &B; const B: (typeof(&A)) = &A;`），在编译期直接报循环依赖错误（环检测查询分层见 [`arch-sema-session`](architecture.md#arch-sema-session)）；
  - **纯地址互指合法**：仅对其他运行期全局变量 / 静态字段取静态符号地址（如 `&StateB` / `&StateA`，不触发编译期解引用）时，仅依赖目标的声明类型与静态符号身份、不触发目标初值求值；只要声明类型本身的求值不成环，即允许合法互相引用并直接以静态符号重定位落盘（不生成运行期初始化代码，亦不构成初始化环）。

```ink
struct State {
    const id: i32;
    const next: const_ptr[State];
}

const Table: array[i32, 3] = [1, 2, 3];             // OK: 编译期可物化静态初值
var Counter: i32 = 0;                               // OK: 编译期可物化静态初值
const CounterPtr: ptr[i32] = &Counter;              // OK: 静态符号地址重定位（不读取 Counter 的值，无运行期初始化代码）
const StateA: State = State(id = 1, next = &StateB); // OK: 声明类型无环的纯地址互指合法
const StateB: State = State(id = 2, next = &StateA); // OK: 静态重定位打破循环
const Registry: array[const_ptr[RuntimeTypeInfo], 2] = [runtimeTypeInfo(A), runtimeTypeInfo(B)]; // OK: .rodata 静态元数据重定位
var GlobalCfg: ?Config = null;                      // OK: 静态初值为 null，运行期在 #[init] 中填充

#[init]
func initConfig() -> void {
    GlobalCfg = loadConfig();                       // OK: 动态初始化统一归属 #[init]
}

// var BadUninit: i32;                              // Error: 非 #[linkImport] 全局变量禁止省略初始化器
// var BadReadVar: i32 = Counter + 1;               // Error: 禁止读取运行期 var 的值（须放入 #[init]）
// var BadDynamic: i32 = loadRuntimeValue();        // Error: 全局变量禁止运行期动态初始化
// const BadCycleA: i32 = BadCycleB + 1;            // Error: 初始化值循环依赖
// const BadCycleB: i32 = BadCycleA + 1;
// const BadTypeCycleA: (typeof(BadTypeCycleB)) = 1; // Error: 声明类型表达式循环依赖
// const BadTypeCycleB: (typeof(BadTypeCycleA)) = 2;
```

### basic-init-hook

**`#[init]` / `#[init(priority = N)]` 声明约束** `[DONE]`

- `#[init]` 仅允许标注在同时满足以下条件的函数上：
  1. 位于模块顶层声明；
  2. 非泛型、非 `comptime`；
  3. 带有函数体（非无体外部原型）；
  4. **严格零形参且返回 `void`**（`func() -> void`；即使形参全部带有默认值亦禁止）。
- `#[init]` 禁止与 `#[linkImport]`（见 [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol)）共存。
- `priority` 为 `#[init]` 属性自身的编译期整数配置参数，未显式写出时默认 `priority = 0`；整数值**越小越先执行**（负数早于默认初始化，正数晚于默认初始化）。

```ink
#[init]
func initDefault() -> void {}                // OK: priority = 0

#[init(priority = -100)]
func initEarly() -> void {}                  // OK: 早于默认优先级执行

#[init]
func badInit(x: i32 = 0) -> void {}          // Error: 必须严格零形参
```

### basic-init-order

**全局模块初始化分桶、诱导依赖拓扑与模块路径决胜序** `[DONE]`

程序启动前，全部运行期全局变量与类型静态字段先按 [`basic-global-init`](#basic-global-init) 完成静态加载就绪；随后全局 `#[init]` 钩子按以下三层确定性全序规则排序执行（与编译器命令行输入顺序、宿主文件系统目录枚举顺序及 `import` 语句书写顺序无关）：

1. **按 `priority` 升序分桶**：低数值桶全部执行完毕后才进入高数值桶。
2. **同 `priority` 桶内按诱导传递依赖图执行规范化模块路径最小字典序拓扑排序**：
   - **构建单桶诱导传递依赖图 `G_P = (V_P, E_P)`**：
     - 顶点集 `V_P` **仅包含**在当前 `priority == P` 桶内实际定义了至少 1 个 `#[init]` 钩子的模块（新增或重构不含本桶 `#[init]` 的纯辅助模块不影响既有初始化顺序）；
     - 对任意两个不同模块 `u, v`（均属于 `V_P`），当且仅当模块 `v` **直接或传递**依赖模块 `u`（涵盖显式 `import` / `from ... import` 链，以及所有非 `std.core` 模块对零依赖核心包 `std.core` 的隐式 Prelude 依赖，见 [`basic-prelude-builtin`](#basic-prelude-builtin)）时，建立有向边 `u -> v`（`u` 必须先于 `v` 执行）。
   - **传递循环冲突报错**：若 `G_P` 存在有向环（即同一 `import` 强连通分量 SCC 内有两个或以上不同模块在同一 `priority == P` 桶中定义了 `#[init]`，含经由不含本桶 `#[init]` 的中间模块间接成环），直接报编译错误（参见 [`basic-module-cycle`](#basic-module-cycle)）。
   - **规范化模块路径最小字典序决胜（基于最小堆的 Kahn 算法）**：每一步在 `G_P` 当前所有入度为 `0` 的就绪模块中，唯一选取**规范化全限定模块路径**（消除相对导入与本地别名后的绝对路径段序列 `[pkg, sub, leaf]`，见 [`basic-module-path`](#basic-module-path)）**按路径段逐段 UTF-8 字节字典序最小**的模块先执行（若某路径段序列为另一序列的严格前缀则较短者优先；逐段比较避免分隔符 `.` 与标识符字符 `_` 的码位顺序干扰层级序），执行完毕后从 `G_P` 移除该模块并更新后继入度，循环直至 `V_P` 为空。两个无依赖模块若存在语义先后要求，应通过显式 `priority` 或显式 `import` 表达。
3. **同模块同桶内按展开后源码声明顺序**：同一模块在当前 `priority == P` 桶内的多个 `#[init]` 钩子（含 `@decorator`、`comptime if / match / for` 与 `$(Expr);` 展开产物，展开序见 [`meta-expand-order`](08-comptime-and-metaprog.md#meta-expand-order)），按展开后的源码声明顺序依次执行。

---

## 3. 命名空间、声明顺序与作用域

### basic-namespace-single

**单一命名空间** `[DONE]`

- 因为 `type` 在 Ink 中为一等编译期值（见 [`type-builtin-scalar`](02-types-and-conversions.md#type-builtin-scalar)），类型名、变量名、常量名、函数名与模块别名在同一声明空间内共享**单一命名空间**。
- 除符合 [`basic-overload-dims`](#basic-overload-dims) 的合法函数 / 方法重载外，同一声明空间内不允许不同实体重名（例如同作用域下类型名与变量名不可同名）。

### basic-decl-order

**声明顺序与前向引用** `[DONE]`

- **模块顶层声明与复合类型 / 接口成员**：顺序无关，支持任意前向引用与互相引用。
- **函数体与局部词法块内的声明**：按源码先后顺序生效（必须先声明后使用）。
- **编译期求值、静态初始化与无限尺寸类型布局环**：编译期常量、运行期全局变量 / 静态字段（见 [`basic-global-init`](#basic-global-init)）按值依赖、声明类型表达式求值或类型与初值交叉成环、类型别名 `using` 循环、按值无限尺寸布局环（如 `struct` / `enum` / `union` / `array` / `tuple` 未经间接引用直接或间接按值包含自身）或元编程展开形成循环依赖时，由环检测直接报编译错误（参见 [`meta-expand-order`](08-comptime-and-metaprog.md#meta-expand-order) 与 [`arch-sema-session`](architecture.md#arch-sema-session)）；经由间接引用打破尺寸循环的递归类型（如 `class Node { var next: ?Node = null; }`、`struct Node { var next: ?ptr[Node]; }`、`struct Node { var cb: func(Node) -> void; }`）以及声明类型无环的全局变量纯静态符号地址互指（见 [`basic-global-init`](#basic-global-init)）均完全合法。

### basic-scope-shadow

**局部同名遮蔽（Shadowing）与名称绑定时机** `[DONE]`

- **内层遮蔽外层**：允许内层词法块中的局部声明（`LocalVarDecl`、`LocalFuncDecl`、`LocalTypeDecl`、`LocalTypeAliasDecl` 以及 `for-in` / `match` 模式绑定）遮蔽外层作用域的同名符号；当内层存在同名声明时，**完全遮蔽外层作用域的同名绑定或函数重载集**（遵循 [`basic-prelude-builtin`](#basic-prelude-builtin) 由内向外命中即停的词法查找序，不跨词法层合并重载集）。
- **同块遮蔽边界**：
  - 允许同一词法块内的后续局部值绑定（`LocalVarDecl`）遮蔽先前声明的同名局部绑定；
  - **禁止**在同一词法块内声明两个同名 `LocalFuncDecl`（局部函数不支持重载，亦不允许同块重名遮蔽），直接报重复定义错误；
  - **禁止**在同一词法块内重声明同名 `LocalTypeDecl` 或 `LocalTypeAliasDecl`，直接报重复定义错误；
  - 同一词法块内，后续 `LocalVarDecl` 不得与先前已声明的局部函数或局部类型同名，反之亦然（保持 [`basic-namespace-single`](#basic-namespace-single) 单一命名空间约束）。
- **局部值绑定的名称绑定时机（先求值后生效，统一适用于同块与跨层遮蔽）**：
  - **单 `VarBinding` 项边界**：对 `LocalVarDecl` 与经典 `for` 循环头 `VarDecl` 中的每个 `VarBinding` 项（含单绑定 `BindingName` 与元组解构 `TupleBinding`），其显式类型标注 `: Type`（若有）与初始化表达式 `= Expr`（若有）**一律在该项引入的新绑定进入作用域之前、于当前既有作用域中解析与求值**；直到该 `VarBinding` 项完整结束后，其引入的全部具名绑定才正式进入当前作用域并遮蔽同名既有绑定（匿名忽略位 `_` 与匿名剩余项 `...` 不引入作用域绑定名）；
  - **同条声明的多绑定项与元组解构**：
    - 同一 `VarDecl` 中逗号分隔的多个 `VarBinding` 项（如 `var x = x + 1, y = x * 2;`）按源码从左到右逐项依次完成“在既有作用域解析求值 → 登记该项新绑定”，因此后项可见前项刚生效的新绑定（与 [`flow-for-classic`](05-expressions-and-flow.md#flow-for-classic) 一致），且允许后项继续遮蔽前项；
    - 单个 `TupleBinding` 项（如 `var (a, b) = (b, a);`、`var (x, y) = (x + 1, x + 2);`）右侧完整求值后，其全部具名绑定同时生效；同一 `TupleBinding` 项内**禁止**出现重复绑定名（如 `var (x, x) = (1, 2);` 直接报重复绑定错误）；
  - **无初始化器声明**：对无 `= Expr` 的局部声明（如 `var x = 1; var x: i32;`），先在旧作用域解析 `: Type`，该项结束后新绑定立即以**未初始化状态**进入作用域并遮蔽旧绑定；在完成确定性初始化前任何后续读取（包括下一句 `x = x + 1;` 或同条语句后续项 `var x: i32, y = x;`）均按 [`basic-decl-context`](#basic-decl-context) 报读取未初始化变量错误；
  - **独立存储槽、寿命与收窄解耦**：遮蔽声明始终分配**新的独立局部存储槽**，既不覆盖亦不提前销毁被遮蔽的旧绑定——旧绑定仍存活至所属词法块结束，并在静态寿命序上严格长寿于新绑定（见 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)）；遮蔽前已注册的 `defer`（[`drop-order`](04-calls-and-lifecycle.md#drop-order)）、已取得的 `&x` / 切片借用或闭包捕获继续引用旧绑定，遮蔽后新出现的引用解析至新绑定；控制流收窄事实亦按绑定实体独立跟踪（见 [`flow-smart-cast`](05-expressions-and-flow.md#flow-smart-cast)）；
  - **同类绑定语法对称原则**：`for-in` 的被迭代表达式（`for (x in x)`）、`match` 的被匹配表达式（`match (x) { const x: T => ... }`）以及闭包初始化捕获表达式（`lambda[x = x + 1]() => x`），均在各自新绑定进入内层作用域之前于外层旧作用域中解析与求值。

```ink
func shadowBindingTimingDemo(opt: ?i32) -> i32 {
    var x: i32 = 1;
    const p: const_ptr[i32] = &x;      // 指向旧 x₁（= 1），持续存活至函数块结束
    defer _ = x;                       // 注册点绑定旧 x₁
    var x = x + 1;                     // OK: 右侧 x 绑定旧 x₁，新 x₂（= 2）在语句结束后生效
    const x = x * 10;                  // OK: 冻结新绑定 x₃（= 20），右侧 x 绑定 x₂

    var (a, b): tuple[i32, i32] = (1, 2);
    var (a, b) = (b, a);               // OK: 右侧在旧作用域完整求值后，新 (a, b) = (2, 1) 同时生效
    // var (dup, dup) = (1, 2);        // Error: 同一 TupleBinding 内禁止重复绑定名

    var y = 10;                        // 旧 y₁ 为 i64
    var y: i32;                        // OK: 声明结束后新 y₂（i32）以未初始化状态遮蔽旧 y₁
    // y = y + 1;                      // Error: 读取未初始化的新 y₂（不再指向旧 y₁）
    y = 3;

    var cur: ?i32 = opt;
    const cur = cur;                   // OK: 同名冻结为不可变局部快照，可直接参与 Smart Cast
    if (cur != null) {
        return x + a + b + y + *p + cur;
    }
    return x + a + b + y + *p;
}
```

### basic-decl-context

**声明上下文合法性表与双下划线保留协议名** `[DONE]`

文法层（[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)）为复用产生式而放行的跨上下文声明组合，由语义层按以下总表统一校验：

| 语法形态 | 顶层 | `struct`/`class`/`union`/`enum` | `extend` | `interface` | 局部块内 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| 无体类型声明 `struct Name;` / `union Name;` | 仅 `struct` / `union` 且带 `#[linkImport]` / `#[repr("C")]` 允许（FFI 不透明类型，`class` / `enum` 禁止，见 [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol)） | 禁止 | — | — | 禁止 |
| `comptime var` | 禁止（仅允许 `comptime const`） | 禁止（仅允许 `static comptime const`） | 禁止 | — | 允许（单次求值帧内隔离，见 [`ct-var-scope`](08-comptime-and-metaprog.md#ct-var-scope)） |
| 无初始化器 `const` 声明 | 仅带 `#[linkImport]` 允许（且须无初值） | 仅 `struct` / `class` 实例字段允许（须由 `__init__` 或 `struct` 合成构造器确定性初始化，见 [`init-definite`](04-calls-and-lifecycle.md#init-definite)；`union` 禁止 `const` 字段；`enum` 禁止字段；`static const` 须显式静态初始化，见 [`basic-global-init`](#basic-global-init)） | 禁止 | — | 仅运行期 `const` 允许延后单次确定性初始化（读取与到达引用该绑定的 `defer` 注册点前须静态证明已初始化，见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)，禁止循环中重复赋值；`comptime const` 须有初值） |
| 无初始化器 `var` 声明 | 仅带 `#[linkImport]` 允许（非导入顶层 `var` 须显式静态初始化，见 [`basic-global-init`](#basic-global-init)） | 仅 `struct` / `class` / `union` 实例字段允许（`struct` / `class` 须由 `__init__` 或合成构造器初始化；`union` 通过单具名字段构造初始化；`enum` 禁止字段；`static var` 须显式静态初始化） | 禁止 | — | 允许（读取与到达引用该绑定的 `defer` 注册点前必须静态证明已初始化，见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)） |
| 枚举变体 `case ...;` | — | 仅 `enum` 允许 | 禁止 | — | — |
| 元组解构变量 | 文法禁止 | 文法禁止 | 文法禁止 | — | 允许 |
| `#[linkImport] var/const` | 允许（须无初始化器，FFI 导入外部全局变量） | 禁止 | 禁止 | — | 禁止 |
| `#[linkExport]` 函数 / 全局变量 | 允许（仅非泛型、非 `comptime` 带体函数与运行期全局变量，与 `#[linkImport]` 互斥，见 [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol)） | 禁止 | 禁止 | 禁止 | 禁止 |
| 实例字段 `var/const` | — | 允许（`enum` 禁止；`union` 禁止 `const` 字段） | 禁止（不得改变已有类型布局） | — | — |
| 静态字段 `static var/const` | — | 允许（须显式给出编译期可物化初值，见 [`basic-global-init`](#basic-global-init)） | 仅允许 `static comptime const`（不占运行期存储）；运行期 `static var/const` 禁止 | — | — |
| 类型别名 `using Name = Expr;` | 允许（见 [`type-alias-using`](02-types-and-conversions.md#type-alias-using)） | 允许 | 允许（纯辅助扩展中随模块导入可见） | 禁止（接口使用 `assoc`） | 允许（`LocalTypeAliasDecl`） |
| 嵌套类型声明 `struct`/`class`/`union`/`enum`/`interface` | 允许 | 允许（无隐式外层实例捕获） | 禁止（不得向已有类型追加嵌套类型定义） | 禁止 | 允许（`LocalTypeDecl`，禁止捕获外层运行期局部变量） |
| 关联类型绑定 `assoc Name = Expr;` | 禁止 | 仅当实现声明了该 `assoc` 的接口时允许 | 仅 `extend T : Iface` 允许（纯 `extend T` 禁止） | 使用 `InterfaceAssocTypeDecl` | 禁止 |
| 构造函数 `func __init__` | 禁止 | 仅 `struct` / `class` 允许（非 `static`、带 `Block`、`-> void`；`enum` / `union` 禁止，见 [`init-syntax-scope`](04-calls-and-lifecycle.md#init-syntax-scope)） | 禁止（仅允许主定义声明） | 禁止 | 禁止 |
| 无函数体原型 `func ...;` | 仅带 `#[linkImport]` 允许（非泛型非 `comptime` FFI 导入） | 禁止 | 禁止 | 允许（抽象方法） | 文法禁止（强制 `Block`） |
| `#[abi(...)]` 带体函数 / 回调 | 允许（本模块指定 ABI 定义 / 回调，见 [`ffi-abi`](09-layout-and-ffi.md#ffi-abi)） | 仅 `static` 方法允许 | 仅 `static` 方法允许 | 禁止 | 允许（局部函数恒禁止捕获外层运行期局部变量；`lambda` 须无捕获） |
| 裸 `'...'`（C ABI 变参） | 仅带支持变参的 C 系 `#[abi(...)]`（`"C"` / `"cdecl"` 且当前目标支持；`stdcall` / `fastcall` / `vectorcall` 一律禁止，见 [`ffi-c-variadic`](09-layout-and-ffi.md#ffi-c-variadic)）的函数允许 | 禁止 | 禁止 | 禁止 | 禁止 |
| `#[init]` 初始化钩子函数 | 允许（非泛型非 `comptime` 带体 `func() -> void`，见 [`basic-init-hook`](#basic-init-hook)） | 禁止 | 禁止 | 禁止 | 禁止 |
| `attribute` / `decorator` 声明 | 允许（禁止前置 `comptime`，见 [`attr-model`](08-comptime-and-metaprog.md#attr-model) / [`meta-decorator-slots`](08-comptime-and-metaprog.md#meta-decorator-slots)） | 文法禁止 | 文法禁止 | 文法禁止 | 文法禁止 |
| 声明级 `comptime break` / `comptime continue` | 仅封闭 `ComptimeTopLevelFor` 展开体内允许（含嵌套 `comptime if`/`match` 与拼接片段；非循环顶层报无封闭循环错误；裸 `break` / `continue` 在声明位由文法层直接拒绝，见 [`ct-for`](08-comptime-and-metaprog.md#ct-for)） | 仅封闭 `ComptimeMemberFor` 展开体内允许（非循环类型体报无封闭循环错误） | 仅封闭 `ComptimeMemberFor` 展开体内允许（非循环 `extend` 体报无封闭循环错误） | 仅封闭 `ComptimeInterfaceFor` 展开体内允许（非循环接口体报无封闭循环错误） | 走语句级 `ComptimeBreakStmt` / `ComptimeContinueStmt`（执行期跳转走 `BreakStmt` / `ContinueStmt`） |

- **双下划线保留标识符（`__*__`）**：所有形如 `__*__`（双下划线起止）的标识符在词法层归属普通 `IDENTIFIER`（非关键字），但在语义层**全局保留给语言协议专用**（构造协议 `__init__`、运算符协议 [`op-protocol-table`](05-expressions-and-flow.md#op-protocol-table)、集合字面量协议 [`op-collection-literal`](05-expressions-and-flow.md#op-collection-literal)、迭代协议 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in)）；**禁止**在非约定位置声明或通过 `$(Expr)` 动态拼接生成此类保留标识符。

### basic-contextual-self

**上下文隐式类型绑定 `Self`** `[DONE]`

- `Self` 在词法层保持为普通标识符（非关键字），在语义层为**上下文隐式类型绑定**，**不归属 `std.builtin` 虚拟模块，不进入隐式 Prelude，亦不可写作 `std.builtin.Self`**。
- **生效作用域与绑定语义**：`Self` 在 `struct` / `class` / `union` / `enum` / `interface` / `extend` 的 `BaseClause` 与定义体作用域（含字段、方法签名与函数体、关联类型及 `InterfaceAssocTypeDecl` 的 `WhereClause`）内自动注入：
  - 在 `struct` / `class` / `union` / `enum` 内指代当前被定义类型本身（泛型类型包含其模板参数，如 `Box[T]`）；
  - 在 `extend T` 内指代目标类型 `T`；
  - 在 `interface` 内指代抽象实现类型。
- **嵌套与重声明边界**：
  - 嵌套复合类型或接口中，内层 `Self` 自动遮蔽外层 `Self`；
  - 在绑定了 `Self` 的类型、接口或 `extend` 作用域内，禁止将 `Self` 重声明为成员、关联类型或模板参数名；成员访问（如 `obj.Self`）不受影响；
  - 离开上述类型 / 接口 / `extend` 作用域后，`Self` 无任何内建含义，按普通标识符处理。

---

## 4. `std.builtin`、`std.core` 与隐式 Prelude（符号归属单一真源）

本节是全语言内建符号、核心包符号与 Prelude 归属的**唯一权威总表**；语法注释及其他语义分册不再重复维护符号归属清单，统一引用本节规则。

### basic-prelude-builtin

**`std.builtin`、`std.core` 与上层标准库三层划界、隐式 Prelude 及词法查找序** `[DONE]`

- **三层划界原则**（具体符号清单见下方 [`basic-prelude-reserved`](#basic-prelude-reserved) 总表）：
  - **编译器内建虚拟模块 `std.builtin`**：仅收归涉及编译器原生语义、布局或 ABI 特判的实体（基础标量、`string`、原生复合类型、元编程/反射类型、GC 句柄、内置属性与内置原语）。
  - **编译器随附零依赖核心包 `std.core`**：采用纯标准 Ink 源码实现、零 OS / 外部 IO / 动态堆集合依赖（仅依赖 `std.builtin`），随编译器默认加载。凡语言语法脱糖直接依赖但可用 Ink 源码表达的核心类型、协议接口与内置类型核心扩展实现均归属 `std.core`（内部绑定机制见 [`arch-sema-core-items`](architecture.md#arch-sema-core-items)）。
  - **上层标准库模块（`std.*`，非 `std.builtin` / 非 `std.core`）**：凡依赖动态集合算法或 OS / 运行时能力的设施（如 `Map[K, V]`、`List[T]`、`Set[T]`、IO、并发等）归属对应标准库模块，不进入 `std.builtin` 或 `std.core`。
- **隐式 Prelude 三层来源**：每个模块最外层自动挂载**隐式 Prelude 作用域**，其符号来源于以下三层（具体符号见 [`basic-prelude-reserved`](#basic-prelude-reserved)）：
  1. 编译器内建虚拟模块 **`std.builtin`** 的全部公开符号；
  2. 零依赖核心包 **`std.core`** 的公开核心 Prelude 导出及内置类型核心基础扩展方法；
  3. 编译器字面量桥接所需的少量上层标准库类型软重导出（当前仅含 `Map`，见 [`type-stdlib-bridge`](02-types-and-conversions.md#type-stdlib-bridge)）。
- **非限定名称词法查找顺序**固定为：

`局部块作用域（由内向外）` → `当前类型 / 接口 / extend 上下文作用域（含隐式 Self）` → `当前模块声明与显式 import` → `隐式 Prelude`

### basic-prelude-reserved

**符号归属、硬保留与软预声明消歧总表** `[PARTIAL]`

| 分类 | 真实归属模块 / 包 | 符号清单 | 遮蔽规则与全限定消歧路径 |
| :--- | :--- | :--- | :--- |
| **硬保留内置属性** | `std.builtin` | `abi`、`repr`、`packed`、`tag`、`linkImport`、`linkExport`、`override`、`final`、`reflect`、`inline`、`cold`、`deprecated`、`allow`、`init`（共 14 个，全部采用 `lowerCamelCase`，见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)） | **禁止模块顶层重定义**（防止劫持内建属性语义）；不影响成员名与局部绑定。 |
| **硬保留基础与核心类型** | `std.builtin` | `i8`、`i16`、`i32`、`i64`、`u8`、`u16`、`u32`、`u64`、`isize`、`usize`、`f32`、`f64`、`bool`、`char`、`void`、`string`、`type`、`slice`、`mut_slice`、`ptr`、`const_ptr`、`array`、`tuple`、`Code` | **禁止模块顶层重定义**；成员访问（如 `arr.slice(...)`、`x.type`）不经过词法 Prelude，完全不受硬保留影响。 |
| **软预声明元编程与反射族** | `std.builtin` | 编译期枚举：`CodeKind`、`AttrRetention`、`MetaTarget`、`DecoratorMode`<br>编译期反射族：`TypeInfo`、`FieldInfo`、`MethodInfo`、`VariantInfo`、`DiscriminantValue`、`ParamInfo`、`AttrInfo`<br>运行期反射元数据：`RuntimeTypeInfo`（见 [`type-builtin-runtime`](02-types-and-conversions.md#type-builtin-runtime)） | 允许同模块声明或显式 `import` 自然遮蔽；被遮蔽后统一通过 **`std.builtin.<Name>`** 消歧（如 `std.builtin.MetaTarget.Field`、`std.builtin.RuntimeTypeInfo`）。 |
| **软预声明 GC 跨界句柄** | `std.builtin` | `Weak`、`GcRoot`（见 [`type-builtin-runtime`](02-types-and-conversions.md#type-builtin-runtime)） | 允许遮蔽；被遮蔽后统一通过 **`std.builtin.<Name>`** 消歧（如 `std.builtin.Weak[T]`、`std.builtin.GcRoot[T]`）。 |
| **软预声明内置原语** | `std.builtin` | 编译期原语：`typeInfo`（编译期反射查询，见 [`meta-reflect-comptime`](08-comptime-and-metaprog.md#meta-reflect-comptime)）、`isUnmanaged`（编译期 `unmanaged` 类型判定谓词 `isUnmanaged(T) -> bool`，见 [`mem-unmanaged-def`](03-memory-and-ownership.md#mem-unmanaged-def)）、`callSiteIdent`（显式构造带展开点 `CallSite` 卫生标记的标识符 `Code[CodeKind.Expr]`，见 [`meta-quote-hygiene`](08-comptime-and-metaprog.md#meta-quote-hygiene)）、`packLen`（编译期查询参数包长度，见 [`gen-packs-and-value-params`](07-generics.md#gen-packs-and-value-params)）、`typeof`（**编译器特殊原语 / Special Form**，仅限直接调用形态，禁止作独立值传递或取地址，详见 [`ct-typeof`](08-comptime-and-metaprog.md#ct-typeof)）、`implOf`（**编译期特殊原语 / Special Form**，`implOf[T, Iface].Member` 接口限定投影，须紧接成员投影消费且禁止孤立使用，详见 [`conv-explicit-cast`](02-types-and-conversions.md#conv-explicit-cast) 与 [`iface-disambig`](06-oop-and-interfaces.md#iface-disambig)）<br>显式转换特殊原语（**Special Form**，仅限直接带 1 个类型实参与 1 个位置值实参调用，禁止作独立函数值传递或取地址，详见 [`conv-explicit-cast`](02-types-and-conversions.md#conv-explicit-cast)）：`cast`、`dynCast`、`checkCast`、`constCast`、`ptrCast`<br>运行期 / 通用原语：`refEq`（`class` 引用对象身份相等比较，见 [`op-builtin-eq-string`](05-expressions-and-flow.md#op-builtin-eq-string)）、`runtimeTypeInfo` / `runtimeTypeOf`（查询标注 `#[reflect]` 类型的静态 / 多态动态 `RuntimeTypeInfo`，见 [`reflect-runtime`](08-comptime-and-metaprog.md#reflect-runtime)） | 允许遮蔽；被遮蔽后通过 **`std.builtin.<Name>(...)`** 或 **`std.builtin.<Name>[...]`** 消歧（如 `std.builtin.typeInfo(T)`、`std.builtin.isUnmanaged(T)`、`std.builtin.callSiteIdent(name)`、`std.builtin.packLen(Ts)`、`std.builtin.typeof(expr)`、`std.builtin.implOf[T, Iface].Assoc`、`std.builtin.cast[T](expr)`、`std.builtin.dynCast[T](expr)`、`std.builtin.checkCast[T](expr)`、`std.builtin.constCast[T](expr)`、`std.builtin.ptrCast[T](expr)`、`std.builtin.refEq(a, b)`、`std.builtin.runtimeTypeInfo(T)`、`std.builtin.runtimeTypeOf(obj)`）。 |
| **软预声明核心范围族与语法脱糖协议** | `std.core`（零依赖核心包，Ink 源码定义） | 范围族：`Range`、`RangeInclusive`、`RangeFrom`、`RangeTo`、`RangeToInclusive`、`RangeFull`<br>迭代协议：`Iterable`、`Iterator`（含内置类型 `Iterable` 实现，见 [`type-builtin-range`](02-types-and-conversions.md#type-builtin-range) 与 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in)）<br>集合字面量协议：`FromListLiteral`、`ListLiteralBuilder`、`FromMapLiteral`、`MapLiteralBuilder`（见 [`type-stdlib-bridge`](02-types-and-conversions.md#type-stdlib-bridge) 与 [`op-collection-literal`](05-expressions-and-flow.md#op-collection-literal)）<br>文本格式化协议：`ToString`（含内置标量与 `string` 的 `ToString` 实现，见 [`op-builtin-eq-string`](05-expressions-and-flow.md#op-builtin-eq-string)） | 允许遮蔽；被遮蔽后统一通过 **`std.core.<Name>`** 消歧（如 `std.core.Range[T]`、`std.core.Iterable`、`std.core.FromListLiteral`、`std.core.FromMapLiteral`、`std.core.ToString`；不可写作 `std.builtin.*`）。 |
| **软预声明上层标准库桥接类型** | 上层标准库模块（**非 `std.builtin` / 非 `std.core`**） | `Map`（无上下文非空 `["k": v]` 与字典纯展开默认绑定的字典类型；空 `[:]` 无上下文时仍因无法推导 `K`、`V` 报编译错误，见 [`type-stdlib-bridge`](02-types-and-conversions.md#type-stdlib-bridge) 与 [`op-collection-literal`](05-expressions-and-flow.md#op-collection-literal)） | 允许遮蔽；被遮蔽后须通过**其所属标准库模块的全限定路径**消歧（不可写作 `std.builtin.Map` 或 `std.core.Map`；具体标准库子模块路径待标准库目录树专题敲定 `[OPEN]`）。 |

> **注**：
> 1. `Self` 为上下文隐式类型绑定（见 [`basic-contextual-self`](#basic-contextual-self)），不属于上表中的任何 Prelude 分类；未定型数字表达式的内部类型（`comptime_int` / `comptime_float`，见 [`ct-only-types`](08-comptime-and-metaprog.md#ct-only-types)）为编译器内部不可拼写类型，不进入 Prelude 命名空间。
> 2. **内置符号命名划界**：底层基础标量与原生复合类型构造器（`i8`–`usize`、`f32`、`f64`、`bool`、`char`、`void`、`string`、`type`、`array`、`tuple`、`slice`、`mut_slice`、`ptr`、`const_ptr`）采用全小写 / 蛇形风格；其余元编程、反射、GC 句柄与核心/标准库泛型结构体及枚举（`Code`、`Weak`、`GcRoot`、`RuntimeTypeInfo`、`TypeInfo`、`Range`、`Map` 等）统一采用 `UpperCamelCase`；全部内置属性与内置原语函数统一采用 `lowerCamelCase`。

---

## 5. 可见性与访问控制

### basic-vis-default

**默认可见性与模块级 `private` 边界** `[DONE]`

- 顶层声明与复合类型成员省略 `public` / `private` 修饰符时，默认可见性均为 **`private`**。
- `private` 的封装边界为**所属模块**：
  - 同一模块内的任意函数、嵌套类型、同模块 `extend` 块以及展开落入同模块的元编程生成代码（见 [`meta-quote-hygiene`](08-comptime-and-metaprog.md#meta-quote-hygiene)），均可访问该模块的 `private` 声明与成员；
  - 跨模块严格不可见，语言不设 `friend` 机制。

### basic-vis-inherited

**`interface` 成员与 `enum` 变体的可见性** `[DONE]`

- `interface` 成员**恒继承**所属 `interface` 的可见性（文法层禁止在接口成员上单独标注 `public` / `private`）。
- `enum` 变体恒继承所属 `enum` 的可见性。

### basic-vis-consistency

**可访问性一致性约束** `[OPEN]`

> **暂缓细化**：待进入 `ink::semantic` 名称与可见性检查阶段细化 `public` 声明的公开签名（形参类型、返回类型、字段类型、`class` 基类、`interface` 父接口及 `where` 约束）引用 `private` 类型时的错误边界与豁免规则（类似 C# Accessibility Domains）。

---

## 6. 签名与重载规则

### basic-overload-dims

**参与重载区分的维度** `[DONE]`

- **适用范围**：函数与方法重载**仅适用于模块顶层函数、复合类型 / 接口成员方法及 `extend` 方法**；词法块内的局部函数（`LocalFuncDecl`）**不支持重载**（同块禁止重名，内层块重名遵循 [`basic-scope-shadow`](#basic-scope-shadow) 完全遮蔽外层符号）。
- 在上述允许重载的作用域或类型内，以下维度共同参与重载区分：

1. 形参个数；
2. 形参静态类型；
3. 命名参数标签；
4. `where` 约束条件（声明登记期按未实例化模板级规范化签名与 `where` 约束校验共存——仅当模板参数种类、形参结构、命名标签及规范化 `where` 约束在 α-重命名下完全等价时报重复定义错误，允许 `where (T is Read)` 与 `where (T is Write)` 等互不蕴含的泛型重载共存；调用点仅对同构模板签名在未代入调用实参的模板级按 [`gen-where-subsumption`](07-generics.md#gen-where-subsumption) 与 [`call-overload-tiebreak`](04-calls-and-lifecycle.md#call-overload-tiebreak) 执行偏序消歧）。

调用点如何从上述重载候选中筛选、分级排序并判定歧义，详见 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable)–[`call-overload-tiebreak`](04-calls-and-lifecycle.md#call-overload-tiebreak)。

### basic-overload-excluded

**不参与重载区分的维度** `[DONE]`

- **返回类型不参与重载区分**；
- **禁止仅靠参数传递修饰符（按值 / `ref` / `const ref`）区分两个重载**，以避免在调用点不写 `ref` 标注（见 [`call-arg-syntax`](04-calls-and-lifecycle.md#call-arg-syntax)）时产生不可解二义性。

```ink
func f(x: i32) -> void {}
func f(ref x: i32) -> void {}   // Error: 禁止仅靠按值与 ref 修饰符重载
```

---

## 7. 抽象执行顺序与副作用边界

### basic-exec-order

**求值序、关键副作用点与 as-if 边界** `[PARTIAL]`

- **已确定规则**：
  - `defer` 语句在到达注册点时不求值内部表达式，离开所属词法块时按已激活注册的严格逆序（LIFO）原地求值执行；`return expr;` 先完整求值 `expr` 写入返回值槽位，再由内向外按 LIFO 执行沿途已激活的 `defer`（见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)）；
  - 复合赋值左值基址与下标严格仅求值一次并按“定位左值 → 求值右值 → 读/算/写回”执行（见 [`op-compound-assign`](05-expressions-and-flow.md#op-compound-assign)）；
  - 可选链 `?.` 在同一连续后缀链内短路跳过后续参数、下标与后缀求值，括号终止短路传播（见 [`op-optional-chain`](05-expressions-and-flow.md#op-optional-chain)）；
  - 集合字面量的重复元素（含 `N == 0`）、普通元素、键值对（先键后值）与展开项均按源码从左到右顺序单次求值（见 [`op-collection-literal`](05-expressions-and-flow.md#op-collection-literal)）；
  - 普通 `for` 循环的 `Init -> Cond -> Body -> Step -> Cond` 求值序、当轮 `defer` 时机与 `continue` / `break` 跳转规则见 [`flow-for-classic`](05-expressions-and-flow.md#flow-for-classic)；
  - 运行期 `match` 对 scrutinee 单次求值快照，按分支自上而下、模式外层优先且从左到右短路试配；穿透 `class` 实例字段与 `slice` / `mut_slice` 元素的首次非忽略解构执行整槽快照并在同规范路径（含切片物理下标归一化）上复用，确保 `MatchGuard` 副作用不破坏静态穷尽完备性（见 [`match-eval-snapshot`](05-expressions-and-flow.md#match-eval-snapshot)）；
  - 运行期表达式的编译器常量折叠必须遵守运行期 as-if 语义，不得把合法回绕变为编译错误，也不得按 UB 消除可达的除零陷阱（见 [`arith-comptime-vs-fold`](02-types-and-conversions.md#arith-comptime-vs-fold)）。
- **待细化 `[OPEN]`**：一般复合表达式中多个子表达式（如二元运算符左右操作数、函数多个实参）的求值顺序，以及多线程并发内存模型（注：二元运算符的结合方向/表达式树分组已由 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf) Step 9 与 [`op-protocol-table`](05-expressions-and-flow.md#op-protocol-table) 明确规定，独立于本项求值顺序）。
