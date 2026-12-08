# 01. 基础语义概念（Basic Concepts） `[PARTIAL]`

本册定义横向贯穿 Ink 全语言的基础语义地基（对应 C# `basic-concepts` 与 C++ `[basic]` 章节职责）：程序与模块组织、全局初始化顺序、命名空间与声明顺序、隐式 Prelude、可见性边界、签名与重载、以及抽象执行序。

- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`TranslationUnit`、`ImportDecl`、`Visibility`、`DeclName`、`FuncSignature`）
- **配套架构**：跨模块元数据与循环模块组求值细节见 [architecture.md](architecture.md)

---

## 1. 程序与模块模型

### basic-program-entry

**程序入口点与终止** `[OPEN]`

> **暂缓细化**：可执行程序的入口函数（如 `main` 的允许签名、命令行参数与退出码传递）以及进程正常/异常终止时的清理契约待进入完整程序链接阶段前拍板；模块级启动前初始化顺序已由 [`basic-init-hook`](#basic-init-hook) 与 [`basic-init-order`](#basic-init-order) 确定。

### basic-module-path

**模块源码根树形映射与相对导入锚点** `[DONE]`

- **绝对导入**：`import a.b.c;` 从源码根（或配置的包根，如 `std.*`）查找 `<root>/a/b/c.ink` 或 `<root>/a/b/c/mod.ink`。
- **路径歧义**：若同一模块路径同时存在 `<root>/a/b/c.ink` 与 `<root>/a/b/c/mod.ink`，直接报模块路径歧义错误。
- **相对导入锚点**：
  - `from .x import ...`（1 个点）锚定到当前模块所在包目录；
  - `..`（2 个点）锚定到上一级父目录，以此类推；
  - 相对层级越出包根目录直接报编译错误。

### basic-module-import-conflict

**导入命名冲突** `[DONE]`

- 同一作用域内，若导入引入的同名非重载符号（包括 `from m import *`）与本地声明或另一条 `import` 产生重名冲突，**直接报名称冲突错误**。
- 冲突必须通过 `as` 别名或全限定路径显式消歧，不采用静默覆盖规则。

### basic-module-cycle

**跨包依赖 DAG 与同包循环导入边界** `[DONE]`

- **跨包 / 库（Package 级）**：严格禁止循环依赖，包依赖图必须为有向无环图（DAG），以保证包级独立编译、增量编译缓存与确定性链接顺序（内部元数据缓存契约见 [`arch-sema-session`](architecture.md#arch-sema-session)）。
- **同包模块之间**：允许循环 `import`，同包循环模块组由语义引擎联合解析（实现机制见 [`arch-sema-session`](architecture.md#arch-sema-session)）。
- **初始化冲突**：若循环导入双方在同一 `priority` 桶内均含 `#[init]` 钩子，按 [`basic-init-order`](#basic-init-order) 报编译错误。

---

## 2. 模块初始化钩子（`#[init]`）

### basic-init-hook

**`#[init]` / `#[init(priority = N)]` 声明约束** `[DONE]`

- `#[init]` 仅允许标注在同时满足以下条件的函数上：
  1. 位于模块顶层声明；
  2. 非泛型、非 `comptime`；
  3. 带有函数体（非无体外部原型）；
  4. **严格零形参且返回 `void`**（`func() -> void`；即使形参全部带有默认值亦禁止）。
- `#[init]` 禁止与 `#[LinkImport]`（见 [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol)）共存。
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

**全局模块初始化分桶与拓扑执行序** `[DONE]`

程序启动前的全局 `#[init]` 执行顺序按三层确定性规则排序：

1. **按 `priority` 升序分桶**：低数值桶全部执行完毕后才进入高数值桶。
2. **同 `priority` 桶内按跨模块 `import` 依赖拓扑序**：被导入模块先于导入者执行；若循环 `import` 双方在同一 `priority` 桶内均含 `#[init]`，直接报编译错误（参见 [`basic-module-cycle`](#basic-module-cycle)）。
3. **同模块同桶内按源码声明顺序**依次执行。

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
- **编译期求值环**：编译期常量、类型定义或元编程展开形成循环依赖时，由环检测直接报编译错误（参见 [`meta-expand-order`](08-comptime-and-metaprog.md#meta-expand-order) 与 [`arch-sema-session`](architecture.md#arch-sema-session)）。

### basic-scope-shadow

**局部同名遮蔽（Shadowing）** `[DONE]`

- 允许内层词法块中的局部声明遮蔽外层作用域的同名绑定。
- 允许同一词法块内的后续局部声明遮蔽先前声明的同名局部绑定。

---

## 4. `std.builtin` 与隐式 Prelude

### basic-prelude-builtin

**`std.builtin` 归属与词法查找序** `[DONE]`

- 全部编译器内置标量与 `string`、内置复合类型构造器、元类型与编译期内置枚举（`CodeKind`、`AttrRetention`、`MetaTarget`、`DecoratorMode`、`TypeInfo`）、反射元信息族、内置查询与所有权原语（`typeof`、`typeInfo`、`move`）以及编译器内置属性，其真实定义统一归属编译器内建虚拟模块 **`std.builtin`**。
- 每个模块最外层自动挂载**隐式 Prelude 作用域**并导入 `std.builtin` 符号；非限定名称的词法查找顺序固定为：

`局部块作用域（由内向外）` → `当前模块声明与显式 import` → `隐式 Prelude`

### basic-prelude-reserved

**硬保留符号与软预声明逃生路径** `[DONE]`

- **硬保留（禁止模块顶层重定义，不影响成员名与局部绑定）**：
  - 13 个编译器内置属性（见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)，防止劫持内建属性语义）；
  - 编译器内置基础标量、类型构造器与核心元类型：`i8`–`i64`、`u8`–`u64`、`isize`、`usize`、`f32`、`f64`、`bool`、`char`、`void`、`string`、`type`、`slice`、`mut_slice`、`ptr`、`const_ptr`、`array`、`tuple`、`Code`；
  - 成员访问（如 `arr.slice(...)`、`x.type`）不经过词法 Prelude，完全不受硬保留影响。
- **软预声明（允许遮蔽 + 全限定路径逃生）**：
  - 元编程 / 反射枚举与元信息类型（`CodeKind`、`AttrRetention`、`MetaTarget`、`DecoratorMode`、`TypeInfo`、`FieldInfo`、`MethodInfo`、`VariantInfo`、`ParamInfo`、`AttrInfo`、`RuntimeTypeInfo`）、内置原语（`typeof`、`typeInfo`、`move` 等）及标准库预声明桥接类型位于隐式 Prelude，模块内同名声明或显式 `import` 可自然遮蔽之；
  - 被遮蔽后在同一作用域如需引用内置原版，统一通过全限定路径 **`std.builtin.<Name>`** 消歧（如 `std.builtin.MetaTarget.Field`、`std.builtin.DecoratorMode.Replace`、`std.builtin.AttrRetention.Runtime`、`std.builtin.move(x)`）。

---

## 5. 可见性与访问控制

### basic-vis-default

**默认可见性与模块级 `private` 边界** `[DONE]`

- 顶层声明与复合类型成员省略 `public` / `private` 修饰符时，默认可见性均为 **`private`**。
- `private` 的封装边界为**所属模块**：
  - 同一模块内的任意函数、嵌套类型、同模块 `extend` 块以及展开落入同模块的元编程生成代码（见 [`meta-reflect-comptime`](08-comptime-and-metaprog.md#meta-reflect-comptime)），均可访问该模块的 `private` 声明与成员；
  - 跨模块严格不可见，语言不设 `friend` 机制。

### basic-vis-inherited

**`interface` 成员与 `enum` 变体的可见性** `[DONE]`

- `interface` 成员默认对外遵循所属 `interface` 的可见性。
- `enum` 变体继承所属 `enum` 的可见性。

### basic-vis-consistency

**可访问性一致性约束** `[OPEN]`

> **暂缓细化**：待进入 `ink::semantic` 名称与可见性检查阶段细化 `public` 声明的公开签名（形参类型、返回类型、字段类型、`class` 基类、`interface` 父接口及 `where` 约束）引用 `private` 类型时的错误边界与豁免规则（类似 C# Accessibility Domains）。

---

## 6. 签名与重载规则

### basic-overload-dims

**参与重载区分的维度** `[DONE]`

同一作用域或类型内允许函数与方法重载，以下维度共同参与重载区分：

1. 形参个数；
2. 形参静态类型；
3. 命名参数标签；
4. `where` 约束条件（按 [`gen-where-subsumption`](07-generics.md#gen-where-subsumption) 执行偏序消歧）。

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
  - 词法块退出时的 `defer` 与 `struct` 局部对象 `__deinit__` 必须严格遵守 LIFO 执行顺序（见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)）；
  - 覆盖赋值必须先完成右值求值/拷贝/搬移，再析构左值原对象，最后写入新值（见 [`mem-assign-overwrite`](03-memory-and-ownership.md#mem-assign-overwrite)）；
  - 运行期表达式的编译器常量折叠必须遵守运行期 as-if 语义，不得把合法回绕变为编译错误，也不得按 UB 消除可达的除零陷阱（见 [`arith-comptime-vs-fold`](02-types-and-conversions.md#arith-comptime-vs-fold)）。
- **待细化 `[OPEN]`**：一般复合表达式中多个子表达式（如二元运算符左右操作数、函数多个实参）的求值顺序，以及多线程并发内存模型。
