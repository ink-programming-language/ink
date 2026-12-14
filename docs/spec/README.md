# Ink 双语言设计规范（Ink Dual-Language Specification）

本目录是 Ink 双语言重构的全新自包含设计规范根目录，完整覆盖 **Ink-Sys**（值语义系统语言）、**Ink-Script**（引用语义脚本语言）、两者共享的公共核心（`common`）、跨界零开销互操作契约（`interop`）以及统一编译器架构契约（`architecture`）。

- **设计宪章**：先阅读 [00-dual-language-charter.md](00-dual-language-charter.md)，了解两门语言的定位、边界与核心取舍。
- **文法总览**：词法、预处理与双视图文法组织见 [grammar/README.md](grammar/README.md)。

---

## 状态标记约定

| 标记 | 含义 |
| :--- | :--- |
| `[DONE]` | 规则已定稿，可作为后续细化与实现的稳定基线 |
| `[PARTIAL]` | 核心原则已定稿，部分细节或边界案例待补全 |
| `[OPEN]` | 骨架已建立，具体语义细则待按步骤展开设计 |

---

## 目录结构与单向依赖红线

本规范采用**四层星型解耦结构**，通过严格的单向依赖防止文档分裂与循环牵扯：

```text
                ┌───────────────────┐
                │   common/ (共享核)  │
                └─────────▲─────────┘
                 ┌────────┴────────┐
         ┌───────┴──────┐   ┌──────┴────────┐
         │ sys/ (系统层) │   │ script/ (脚本) │
         └───────▲──────┘   └──────▲────────┘
                 └────────┬────────┘
                ┌─────────┴─────────┐
                │  interop/ (交互桥)  │
                └─────────▲─────────┘
                ┌─────────┴─────────┐
                │ architecture/     │
                └───────────────────┘
```

1. **`common/` 不得反向依赖** `sys/`、`script/`、`interop/` 或 `architecture/`，保证公共核心语义绝对纯粹。
2. **`sys/` 与 `script/` 彼此互不依赖**，确保两门语言各自语义模型完全独立自洽。
3. **`interop/` 单向依赖** `common/`、`sys/`、`script/`，集中承载全部跨界投影、ABI 与生命周期协议。
4. **`architecture/` 单向依赖** 全部语言与交互规范，约束前端元数据、统一 IR 降低与运行时边界。

---

## 分册索引与设计路线图

### 总纲与文法

| 文件 | 规则前缀 | 内容 | 状态 |
| :--- | :--- | :--- | :--- |
| [00-dual-language-charter.md](00-dual-language-charter.md) | `charter-` | 双语言定位、包模式隔离、单向依赖、删除 `?T`/`struct`/`unsafe`/`ref` 与核心原则 | `[DONE]` |
| [grammar/README.md](grammar/README.md) | — | 共享词法、预处理文法与 `common + sys` / `common + script` 双视图 BNF 组织说明 | `[PARTIAL]` |
| [grammar/lexical-rules.md](grammar/lexical-rules.md) | — | Layer 0 共享词法规则（UTF-8、Unicode 15.1 标识符、41 关键字、52 符号、转义与诊断） | `[PARTIAL]` |
| [grammar/preprocessor-rules.bnf](grammar/preprocessor-rules.bnf) | — | Layer 1 共享条件预处理文法（`#if` / `#elif` / `#else` / `#endif`） | `[DONE]` |

### 第 1 层：公共核心（`common/`）

| 分册 | 规则前缀 | 内容 | 状态 |
| :--- | :--- | :--- | :--- |
| [common/01-modules-and-scopes.md](common/01-modules-and-scopes.md) | `core-` | 包与模块路径、包模式声明与单向跨包导入、作用域、可见性、Prelude 与求值顺序 | `[OPEN]` |
| [common/02-primitives-and-arith.md](common/02-primitives-and-arith.md) | `core-` `arith-` | 内置标量、`void` 与 `tuple[]`、字面量默认定型、算术溢出与常量折叠 | `[OPEN]` |
| [common/03-expressions-and-flow.md](common/03-expressions-and-flow.md) | `expr-` `flow-` | 运算符优先级、`?.` / `??` 语法糖框架、范围与迭代、控制流、`defer` 与模式匹配 | `[OPEN]` |
| [common/04-generics-and-comptime.md](common/04-generics-and-comptime.md) | `gen-` `ct-` | 共享 `GenericArgs`、`#if` 与 `#[attribute]`，以及 `Ink-Sys` 专属模板、`where`、参数包、`comptime`、`quote` 与 `@decorator` | `[OPEN]` |

### 第 2 层 A：系统语言专属（`sys/` —— Ink-Sys）

| 分册 | 规则前缀 | 内容 | 状态 |
| :--- | :--- | :--- | :--- |
| [sys/01-types-and-pointers.md](sys/01-types-and-pointers.md) | `sys-` | 值类型体系、前缀 `*T`/`&T`、可空指针与 `Optional[T]`、转换与重载 | `[OPEN]` |
| [sys/02-memory-and-raii.md](sys/02-memory-and-raii.md) | `sys-` | 值语义存储、`__init__`/`__deinit__`、简化破坏性 `move`、析构与 `defer` 顺序、`union` | `[OPEN]` |
| [sys/03-oop-and-polymorphism.md](sys/03-oop-and-polymorphism.md) | `sys-` | 统一 `class`（无 `struct`）、vptr 判定、继承与虚析构、对象切片规则、静态接口与 `extend` | `[OPEN]` |
| [sys/04-layout-and-c-ffi.md](sys/04-layout-and-c-ffi.md) | `sys-` | 默认布局、`#[repr("C")]`、`#[packed]`、`#[tag]`、`#[abi]`、C 变参与外部链接 | `[OPEN]` |

### 第 2 层 B：脚本语言专属（`script/` —— Ink-Script）

| 分册 | 规则前缀 | 内容 | 状态 |
| :--- | :--- | :--- | :--- |
| [script/01-types-and-references.md](script/01-types-and-references.md) | `scr-` | 纯引用对象模型、未装箱标量与纯值、引用可空与 `Optional[T]`、推导与 `Any`、集合与 `Span[T]` 变参 | `[OPEN]` |
| [script/02-memory-and-gc.md](script/02-memory-and-gc.md) | `scr-` | 非移动精确增量 GC、`Disposable` 与 `GcCleanup` 清理队列、`Weak[T]` 与沙箱内存安全 | `[OPEN]` |
| [script/03-oop-interfaces-closures.md](script/03-oop-interfaces-closures.md) | `scr-` | `class` 单继承、运行期 `interface` 存在类型、`extend` 孤儿一致性、一等闭包与集合 | `[OPEN]` |

### 第 3 层：跨界互操作契约（`interop/`）

| 分册 | 规则前缀 | 内容 | 状态 |
| :--- | :--- | :--- | :--- |
| [interop/01-type-projection-and-abi.md](interop/01-type-projection-and-abi.md) | `xop-` | 隐式导出准入、类型投影矩阵、未装箱纯值投影、编译期偏移直读与零拷贝视图 | `[PARTIAL]` |
| [interop/02-call-and-execution-abi.md](interop/02-call-and-execution-abi.md) | `xop-` | 跨界调用约定、AOT ↔ InkVM 穿层桥接、发布期同 IR LTO 合体与跨界错误处理 | `[PARTIAL]` |
| [interop/03-lifetime-and-hot-reload.md](interop/03-lifetime-and-hot-reload.md) | `xop-` | 同步借用、GC 内联托管 RAII、系统侧 Handle、脚本回调句柄与开发期热重载清理 | `[PARTIAL]` |

### 第 4 层：编译器架构契约（`architecture/`）

| 分册 | 规则前缀 | 内容 | 状态 |
| :--- | :--- | :--- | :--- |
| [architecture/frontend-and-metadata.md](architecture/frontend-and-metadata.md) | `arch-` | 双模式共享前端、`.inkmeta` 跨语言布局与签名元数据 Schema、单向包查询引擎 | `[OPEN]` |
| [architecture/ir-lowering-and-runtime.md](architecture/ir-lowering-and-runtime.md) | `arch-` | 双前端降到同一 `ink::ir`、RAII 析构插桩与 GC Hooks、开发期 VM 与发布期 AOT 运行时 | `[OPEN]` |

---

## 稳定规则编号约定

每条规则使用全局唯一的 Rule ID，格式为 `<prefix>-<topic>[-<sub>...]`，全小写 ASCII 字母、数字与连字符组成，且前缀必须与所在目录严格匹配：

- `charter-*`：顶层宪章（`00-dual-language-charter.md`）
- `core-*` / `arith-*` / `expr-*` / `flow-*` / `gen-*` / `ct-*`：共享核心（`common/`）
- `sys-*`：系统语言专属（`sys/`）
- `scr-*`：脚本语言专属（`script/`）
- `xop-*`：跨界互操作（`interop/`）
- `arch-*`：编译器内部架构（`architecture/`）

三级规则标题只写 Rule ID，下一段首行写中文标题与状态标记（`[DONE]` / `[PARTIAL]` / `[OPEN]`）；跨文件引用统一使用相对路径与 Rule ID 锚点。

---

## 核心术语表

| 术语 | 简明定义 | 规范主出处 |
| :--- | :--- | :--- |
| `Ink-Sys` | 纯值语义、支持前缀 `*`/`&`、简化破坏性移动与确定性 RAII、无 GC 与无 `unsafe` 边界的系统语言模式 | [`charter-positioning`](00-dual-language-charter.md#charter-positioning) |
| `Ink-Script` | 纯引用语义、静态类型 + 强局部推导、非移动精确增量 GC、100% 内存安全沙箱的脚本语言模式 | [`charter-positioning`](00-dual-language-charter.md#charter-positioning) |
| 包级模式隔离 | 每个 Package 整体声明为 `sys` 或 `script` 模式，作为独立的语义检查、沙箱与热重载边界 | [`charter-package-mode`](00-dual-language-charter.md#charter-package-mode) |
| 隐式跨界导出 | `Ink-Sys` 中满足投影条件的 `public` 符号自动通过 `.inkmeta` 对 `Ink-Script` 可见，不满足者自动屏蔽 | [`xop-implicit-export`](interop/01-type-projection-and-abi.md#xop-implicit-export) |
| 未装箱纯值投影 | `Ink-Sys` 无虚表、无析构的纯值 `class` 投影到 `Ink-Script` 时表现为未装箱不可变值类型（类 Roblox Luau `Vector3` / Unreal Verse `vector3` / Java Valhalla `value class`），字段只读、整值替换更新、零堆分配且编译期偏移直读 | [`xop-unboxed-value-projection`](interop/01-type-projection-and-abi.md#xop-unboxed-value-projection) |
| GC 内联托管 RAII | `Ink-Script` 接管 `Ink-Sys` RAII 对象所有权时，直接将对象字节内嵌在 GC 堆对象体内并挂接 `__deinit__` 指针 | [`xop-gc-inline-raii`](interop/03-lifetime-and-hot-reload.md#xop-gc-inline-raii) |
| 作用域视图（Scoped View） | 跨界共享 `{ptr, len}` 连续内存的只读/可变切片视图，仅限调用栈作用域使用，禁止逃逸入 GC 堆或返回 | [`xop-zero-copy-views`](interop/01-type-projection-and-abi.md#xop-zero-copy-views) |
| 简化破坏性移动 | `Ink-Sys` 不设 `T&&` 与引用折叠，经 `move` 转移所有权后源变量静态失效且不再触发 `__deinit__` | [`sys-destructive-move`](sys/02-memory-and-raii.md#sys-destructive-move) |

---

## 已废弃规则编号（禁止复用）

| 废弃编号 | 原归属 | 替代编号 / 废弃原因 |
| :--- | :--- | :--- |
| `xop-immutable-value-projection` | `interop/01-type-projection-and-abi.md` | 统一收敛至 [`xop-unboxed-value-projection`](interop/01-type-projection-and-abi.md#xop-unboxed-value-projection)（现采用未装箱不可变纯值语义，旧编号保留废弃状态且不再复用） |
