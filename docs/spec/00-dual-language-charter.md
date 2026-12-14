# 00. Ink 双语言顶层宪章 `[DONE]`

本宪章确立 Ink 双语言体系（**Ink-Sys** 与 **Ink-Script**）的总体定位、边界划分、语法与语义分叉原则，以及跨界高性能互操作的顶层不变量。所有后续分册（`common/`、`sys/`、`script/`、`interop/`、`architecture/`）均须严格服从本宪章。

---

### charter-positioning

**双语言分工：值语义系统层（`Ink-Sys`）与引用语义脚本层（`Ink-Script`）** `[DONE]`

Ink 放弃在单一语言内同时背负“底层手管内存”与“高层自动安全”的折中复杂度，将语言拆分为同一技术栈下的两门协同子语言：

| 维度 | **Ink-Sys**（系统语言） | **Ink-Script**（脚本语言） |
| :--- | :--- | :--- |
| **适用场景** | 引擎内核、渲染/物理/音频系统、分配器、SIMD/批处理内核、C FFI | Gameplay 逻辑、UI、状态机、工具脚本、Mod 沙箱、开发期热重载 |
| **内存与值语义** | **纯值语义**、确定性 RAII（`__init__` / `__deinit__`）、简化破坏性 `move`、无 GC | **纯引用语义**、自动内存管理（**非移动精确增量 GC**） |
| **安全边界** | **全权信任、手动管理内存**（无 `unsafe` 关键字） | **100% 内存安全沙箱**（无裸指针、无内存 UB、无 `unsafe` 关键字） |
| **类型与检查** | 静态强类型；前缀指针 `*T` 与前缀引用 `&T` | **静态强类型 + 强局部类型推导**（按需提供显式 `Any` 动态逃生舱） |
| **复合对象模型** | **取消 `struct`，统一为 `class`**；是否含 vptr 由是否声明/继承虚方法决定（与 C++ 一致），另支持 `enum`、`union`、`interface` | **取消 `struct`，统一为 `class`**；单基类继承 + 默认虚分派 + 对象安全 `interface` 存在类型，另支持 `enum` |
| **编译与执行** | LLVM AOT 原生机器码 | 开发期编译至 InkVM 支持热重载；发布期经同一 `ink::ir` 编译为 LLVM AOT 并参与跨语言 LTO |

- **双边移除 `unsafe` 关键字**：职责清晰拆分后，`Ink-Sys` 直接拥有全部底层内存与 FFI 能力（无需 `unsafe` 包裹），`Ink-Script` 在语法与类型层静态杜绝一切非安全内存操作（无需 `unsafe` 逃生）。原单语言时代为隔离边界而设的 `unmanaged` / `isUnmanaged(T)`、`ptr[T]` / `const_ptr[T]`、`ref` / `const ref` 等概念一并取消。

---

### charter-package-mode

**包级模式隔离（Package-Level Mode Isolation）** `[DONE]`

- 每个 Package 在包清单或编译配置中整体声明唯一语言模式：`mode = "sys"`（`Ink-Sys` 包）或 `mode = "script"`（`Ink-Script` 包）。
- 同一 Package 内所有模块共享同一语言模式，禁止在同一包内混写 `Ink-Sys` 与 `Ink-Script` 源码。
- 包级隔离直接构成语义检查、沙箱权限、热重载单元与 `.inkmeta` 产物的清晰边界。

---

### charter-dependency-direction

**单向静态依赖原则（`Ink-Script` → `Ink-Sys`）** `[DONE]`

- **静态导入单向**：`Ink-Script` 包可直接 `import` `Ink-Sys` 包并读取其 `.inkmeta` 类型布局与函数签名元数据；**严格禁止 `Ink-Sys` 包静态 `import` `Ink-Script` 包**。
- **反向调用机制**：`Ink-Sys` 需要驱动或回调 `Ink-Script` 逻辑时，统一通过跨界回调句柄（[`xop-script-callbacks`](interop/03-lifetime-and-hot-reload.md#xop-script-callbacks)）、接口注册或事件机制反转控制权。
- **工程收益**：从根源消除跨语言循环编译依赖，并保证开发期 `Ink-Script` 包可在不重新编译、不重启 `Ink-Sys` 引擎主程序的前提下独立完成增量编译与热重载（[`xop-hot-reload-cleanup`](interop/03-lifetime-and-hot-reload.md#xop-hot-reload-cleanup)）。

---

### charter-shared-syntax

**共享花括号基础语法与前缀类型修饰原则** `[DONE]`

- **表层语法同源**：`Ink-Sys` 与 `Ink-Script` 共享同一套 UTF-8 词法体系（[grammar/lexical-rules.md](grammar/lexical-rules.md)）、条件预处理层（[grammar/preprocessor-rules.bnf](grammar/preprocessor-rules.bnf)）以及花括号/分号基础语法（模块导入与重导出、去 `var`/`const` + 类型槽 `auto` 声明、统一 `self` 接收者、泛型实参 `Name[Args]`、表达式与运算符优先级、控制流与条件绑定、模式匹配、以及声明式 `#[attribute]` 元数据框架），仅在包模式对应的专属语法子集上分叉（`Ink-Sys` 独有前缀 `*`/`&`、`template`/`where`/参数包、`comptime`、`quote`/`$(...)`/`@decorator` 代码生成元编程、`union` 与 C FFI；`Ink-Script` 另提供基于只读 `Span[T]` 的零分配类型安全变参 `T...`），以最小化前端维护成本并降低开发者双语言切换心智负担。
- **取消 `struct`，统一 `class`**：两门语言均取消 `struct` 关键字，复合结构体/对象统一使用 `class` 声明。
  - 在 `Ink-Sys` 中，`class` 默认采用值语义：无虚方法且无多态基类时零 vptr，等价于零开销值结构（可标注 `#[repr("C")]` / `#[packed]`）；声明或继承虚方法时自动携带 vptr 与虚表（详见 [`sys-class-unified`](sys/03-oop-and-polymorphism.md#sys-class-unified)）。
  - 在 `Ink-Script` 中，`class` 恒采用 GC 托管引用语义（详见 [`scr-ref-object-model`](script/01-types-and-references.md#scr-ref-object-model)）。
- **`Ink-Sys` 前缀式指针与引用修饰**：为与 Ink“类型即一等编译期 `Expr`”（泛型实参 `Vec[*i32]`、`using P = *T;`、`[&i32, *T]`）完全兼容且避免与二元 `*`/`&`/`&&` 产生语法歧义，`Ink-Sys` 采用**前缀式修饰**（全语言已取消 `const` 修饰符，只读视图统一通过 `Span[T]` / `StringView` 等类型接口封装）：
  - 可空裸指针：`*T`
  - 非空引用：`&T`（仅允许位于类型最外层）
  - 详细组合与解析规则见 [`sys-prefix-ptr-ref`](sys/01-types-and-pointers.md#sys-prefix-ptr-ref)。
- **`Ink-Sys` 简化破坏性移动**：不引入 C++ `T&&` 右值引用、引用折叠与 moved-from 有效态；所有权转移通过内建特殊原语 `move(x)`（非词法关键字）完成，源变量移出后在控制流上静态失效且不再触发 `__deinit__`（见 [`sys-destructive-move`](sys/02-memory-and-raii.md#sys-destructive-move)）。

---

### charter-nullable-sugar

**取消 `?T` 内置可空类型，保留 `?.` 与 `??` 为通用语法糖** `[DONE]`

- **取消 `?T` 类型语法**：全语言移除 `?` 一元类型前缀与内置可空类型构造器 `?T`（不再存在 `?i32`、`?*T`、`?MyClass` 等语法）。
- **两门语言的空值表达方式**：
  1. **`Ink-Sys`**：指针 `*T` 与 C++ 一样**天然可空**（空指针为 `null`，位模式全零）；引用 `&T` 非空；值类型本身不可空，需要表达“有值或无值”时使用标准库泛型 `Optional[T]`（基于带载荷 `enum` 实现，见 [`sys-nullable-ptr-optional`](sys/01-types-and-pointers.md#sys-nullable-ptr-optional)）。
  2. **`Ink-Script`**：托管引用类型（`class`、`interface`、函数值、`Any`）天然可为 `null`；标量与未装箱纯值（含投影自 `Ink-Sys` 的纯值 `class`）如需可空语义则使用标准库 `Optional[T]`（见 [`scr-nullable-and-optional`](script/01-types-and-references.md#scr-nullable-and-optional)）。
- **`?.` 与 `??` 作为语法糖保留**：
  - `?.`（可选链访问/调用/下标）与 `??`（空合并运算符）保留为公共表达层语法糖（[`expr-optional-sugar`](common/03-expressions-and-flow.md#expr-optional-sugar)），统一脱糖作用于：
    - `Ink-Sys` 的可空指针 `*T`；
    - `Ink-Script` 的可空引用类型；
    - 两门语言通用的标准库 `Optional[T]`。

---

### charter-implicit-export

**隐式跨界导出、未装箱纯值投影与零胶水互操作原则** `[DONE]`

为实现 `Ink-Sys` 与 `Ink-Script` 交互性能最大化，全栈设计须满足四条核心性能不变量：

1. **隐式导出与自动屏蔽**：`Ink-Sys` 包的 `public` 符号无需手写绑定胶水或强制导出注解——凡类型签名满足跨界投影准入规则者自动导出至 `.inkmeta` 供 `Ink-Script` 直接导入使用；含裸指针、`union`、返回非纯值裸引用等不可投影成分者自动在 `Ink-Script` 侧屏蔽（[`xop-implicit-export`](interop/01-type-projection-and-abi.md#xop-implicit-export)）。
2. **编译期偏移直读**：`Ink-Script` 编译器直接读取 `Ink-Sys` 的 `.inkmeta` 布局元数据，在编译期计算字段精确字节偏移并生成直接内存访存指令，彻底消除动态属性查找与 getter/setter 胶水开销（[`xop-compile-time-offset`](interop/01-type-projection-and-abi.md#xop-compile-time-offset)）。
3. **未装箱不可变纯值投影（Roblox Luau / Unreal Verse / Java Valhalla 式值语义）**：`Ink-Sys` 无虚表、无析构、全字段可投影的纯值 `class`（如 `Vec3`、`Transform`、`Color`、`EntityHandle`）投影至 `Ink-Script` 时表现为**未装箱不可变值类型**——底层未装箱传递与连续存储、零 GC 堆分配、编译期偏移直读；语义上字段只读、禁止原地改写内部成员（含 `extend` 中的 `self.field = ...` 与修改 `self` 的系统方法），更新通过对局部绑定、对象字段或容器/视图槽位执行整值替换完成（如 `player.pos = player.pos + vel * dt;`、`transforms[i] = transforms[i].translated(dx, 0.0, 0.0);`），从根源消除 `mut self` 分裂、临时右值误改、容器重入失效与接口装箱改副本陷阱（[`xop-unboxed-value-projection`](interop/01-type-projection-and-abi.md#xop-unboxed-value-projection)）。
4. **共享统一 IR 与双态执行**：两门语言前端统一降低至同一套 `ink::ir`。开发期 `Ink-Sys` 跑 AOT、`Ink-Script` 跑 InkVM 共享统一 ABI 与非移动内存地址（零 Pin）；发布期 `Ink-Script` 亦可经由同一 `ink::ir` 编译至 LLVM AOT 并与 `Ink-Sys` 执行跨语言 LTO 内联（[`xop-shipping-lto`](interop/02-call-and-execution-abi.md#xop-shipping-lto)）。
