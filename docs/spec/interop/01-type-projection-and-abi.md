# 01. 跨界类型投影与共享 ABI 布局 `[PARTIAL]`

本册属于跨界互操作层（`interop/`），定义 `Ink-Sys` 与 `Ink-Script` 之间**隐式导出准入规则、完整类型投影矩阵、不可变纯值未装箱优化、编译期字段偏移直读**以及**零拷贝共享内存视图**契约。本册是实现双语言交互性能最大化的核心基线。

- **顶层约束**：[00-dual-language-charter.md](../00-dual-language-charter.md)（[`charter-dependency-direction`](../00-dual-language-charter.md#charter-dependency-direction)、[`charter-implicit-export`](../00-dual-language-charter.md#charter-implicit-export)）
- **单向依赖源**：[../common/02-primitives-and-arith.md](../common/02-primitives-and-arith.md)、[../sys/01-types-and-pointers.md](../sys/01-types-and-pointers.md)、[../sys/02-memory-and-raii.md](../sys/02-memory-and-raii.md)、[../sys/03-oop-and-polymorphism.md](../sys/03-oop-and-polymorphism.md)、[../script/01-types-and-references.md](../script/01-types-and-references.md)
- **后续关联**：[02-call-and-execution-abi.md](02-call-and-execution-abi.md)、[03-lifetime-and-hot-reload.md](03-lifetime-and-hot-reload.md)

---

### xop-implicit-export

**隐式跨界导出与不安全符号自动屏蔽** `[DONE]`

- **默认隐式导出（零胶水代码）**：`Ink-Sys` 包编译产出 `.inkmeta` 元数据时，自动检查全部 `public` 声明（类型、字段、方法、自由函数、常量、透明别名）：
  1. 凡完整类型签名满足 [`xop-type-projection-matrix`](#xop-type-projection-matrix) 准入条件者，**自动标记为跨界可见**，无需任何手动绑定代码或强制导出属性；
  2. `Ink-Script` 包通过常规 `import` 导入该 `Ink-Sys` 包后，即可直接以原生语法访问这些类型、字段与函数。
- **不安全/不可投影成分自动屏蔽**：
  - 若 `Ink-Sys` 中某个 `public` 声明（或其个别 `public` 字段、方法重载）包含 [`xop-blocked-types`](#xop-blocked-types) 列出的不可投影底层成分（如裸指针 `*T` / `*const T`、`union`、返回裸引用 `&T`、C 变参 `'...'`），该声明或其对应成员在 `Ink-Script` 侧**自动屏蔽为不可见**；
  - 对外层类型本身（如某 `class` 仅包含少量底层 `public` 指针辅助方法，而其余核心构造与方法均合法）：仅屏蔽该不可投影成员，**不连坐屏蔽整个 `class`**（前提是该 `class` 归入 GC 内联托管 RAII 对象或 Handle，且其不可投影字段仅由 `Ink-Sys` 侧方法操作，不对 `Ink-Script` 暴露直接字段访问）；
  - 当 `Ink-Script` 源码显式引用被屏蔽的符号名时，编译器必须报告明确的跨界屏蔽诊断（指出具体哪个参数/字段类型导致不可跨界），而非模糊的“未定义标识符”。

---

### xop-type-projection-matrix

**`Ink-Sys` → `Ink-Script` 类型投影总矩阵** `[PARTIAL]`

| `Ink-Sys` 侧 `public` 类型 | 跨界准入 | `Ink-Script` 侧投影形态 | 底层物理传递与存储 | 零开销/安全性质 |
| :--- | :---: | :--- | :--- | :--- |
| **基础标量**<br>`i8..u64`, `isize/usize`, `f32/f64`, `bool`, `char`, `void` | 自动导出 | 同名基础标量 | 寄存器 / 栈槽**未装箱原始位模式** | **0 拷贝、0 装箱** |
| **标准库 `Optional[T]`**<br>（`T` 可投影） | 自动导出 | `Optional[Proj(T)]`（支持 `?.` / `??`） | 共享同一 `enum` tag + 载荷布局 | **0 拷贝、0 装箱** |
| **无虚表、无析构纯值 `class`**<br>（无虚方法、无自定义 `__deinit__`/拷贝、全部实例字段可投影，如 `Vec3` / `Transform` / `EntityHandle`） | 自动导出 | **不可变值语义对象**（详见 [`xop-immutable-value-projection`](#xop-immutable-value-projection)） | 小型纯值未装箱直传；读取字段编译期算偏移 `[reg + offset]` | **0 堆分配（小值）、0 胶水、0 哈希查找** |
| **含 RAII `__deinit__` 或带虚表的 `class`**<br>（如 `Texture`、`NativeFile`、`SceneNode`，通过构造或 `move` 返回给 Script） | 自动导出 | **GC 托管引用对象**（默认可空，支持 `?.` / `??`，含 `__deinit__` 时自动支持 `Disposable`） | **GC 堆内联分配** `[GC Header \| Sys Class Bytes]`，对象头绑定 Sys `__deinit__`（[`xop-gc-inline-raii`](03-lifetime-and-hot-reload.md#xop-gc-inline-raii)） | **单层分配（无 Proxy 壳）、编译期偏移直读、0 悬垂** |
| **无载荷 / 含载荷 `enum`**<br>（全部变体载荷可投影） | 自动导出 | 同名 `enum` | 共享物理 tag 与载荷布局 | **0 拷贝** |
| **定长数组 `array[T, N]` 与元组 `tuple[...]`**<br>（元素/分量均为可投影标量或纯值） | 自动导出 | 不可变定长数组 / 元组视图 | 连续内存共享布局 | **0 拷贝（传参借用时）** |
| **函数形参 `&const T` / `&T`**<br>（**仅限函数/方法形参**，`T` 为可投影 `class` 或标量） | 自动导出 | `Script` 直接传入对象或值变量 | 同步非逃逸借用：非移动 GC 直接传内联对象体首地址（[`xop-sync-borrow`](03-lifetime-and-hot-reload.md#xop-sync-borrow)） | **0 拷贝、0 Pin、0 计数** |
| **字符串视图 `StringView` / 切片 `Span[T]` / `MutSpan[T]`**<br>（`T` 为标量或无虚表纯值 `class`） | 自动导出 | 共享 UTF-8 `string` / 连续 `List[T]`，或 **Scoped View**（[`xop-zero-copy-views`](#xop-zero-copy-views)） | 共享 `{ptr, len}` 二槽连续布局 | **批量数据 0 拷贝、编译期偏移直改、静态防悬垂** |
| **跨界回调句柄 `ScriptCallback[Sig]`**<br>（标准库跨界原语） | 自动导出 | 接受 `Script` `lambda` / 函数值 | `{fn_ptr, ctx_ptr, release_fn}`（[`xop-script-callbacks`](03-lifetime-and-hot-reload.md#xop-script-callbacks)） | **热路径直调 `fn_ptr`，0 查表** |
| **裸指针 `*T` / `*const T`**、**返回/字段位 `&T` / `&const T`**、**`union`**、**C 变参 `'...'`** | **自动屏蔽** | 不可见（[`xop-blocked-types`](#xop-blocked-types)） | — | 彻底阻断悬垂与非法位型进入安全脚本层 |

- 待细化：含泛型模板参数的 `Ink-Sys` 类型/函数（如 `Vec[T]`、`Span[T]`）跨界实例化时 `.inkmeta` 的模板体共享与单态化归属策略。

---

### xop-immutable-value-projection

**不可变纯值 `class` 投影语义（Python 式心智 + 未装箱性能）** `[DONE]`

当一个 `Ink-Sys` `class` 满足以下全部条件时，判定为**可投影纯值类**：
1. 无基类且无任何虚方法（零 vptr）；
2. 无自定义 `__deinit__` 与非平凡析构成员（平凡可按位拷贝）；
3. 全部实例字段（含 `private` 字段，或至少其完整存储字节不含裸指针/非法位型；待细化对封装 `u64` Handle 的私有字段放行规则）满足跨界安全约束。

其在 `Ink-Script` 侧的语义与性能契约：
- **不可变语义**：投影至 `Ink-Script` 后，表现为**不可变值对象**（与 Python 的 `int`、`str`、`tuple` 一致）——`Ink-Script` 可自由读取其 `public` 字段、调用其 `&const self` / 按值 `self` 方法、按值拷贝/比较，但**禁止**在 `Ink-Script` 侧对独立值变量执行原地字段写入（如 `v.x = 1.0;` 非法，防止产生值拷贝别名困惑；修改请构造新值，或通过 `MutSpan[T]` 批量视图 / `Sys` `&T` 方法显式原地变更）。
- **底层未装箱优化**：因为不可变且无对象身份地址需求，`Ink-Script` 编译器与 InkVM 可直接将其按未装箱原始字节存放在寄存器/栈槽或特化 `List[T]` 连续数组中，**零 GC 堆分配、零对象头开销**。
- **天然承载 Handle 模式**：`Ink-Sys` 封装为纯值类的 64 位 `EntityHandle`（含 `index` + `generation` 私有整数字段）自动按不可变纯值投影为未装箱 `u64`，享受零堆分配与编译期直调方法。

---

### xop-compile-time-offset

**编译期静态字段偏移直读（消除 Proxy 与动态属性查找）** `[DONE]`

- `Ink-Sys` 编译输出 `.inkmeta` 时，为每个可投影 `class` 记录精确的目标平台布局信息（整体大小、对齐、每个 `public` 可投影字段的精确字节偏移、以及基类子对象偏移）。
- 当 `Ink-Script` 代码访问 `obj.transform.pos.x` 或 `transforms[i].pos.x` 时：
  1. `Ink-Script` 编译器在编译期直接累加静态字节偏移；
  2. 代码生成阶段直接发射内存加载/存储指令（例如 InkVM 的 `[r0 + offset]` 或 LLVM GEP）；
  3. **不生成任何 getter/setter 胶水函数、不查运行期属性哈希表、不分配子对象 Proxy 包装壳**。
- 对 `Ink-Sys` 含私有不变式或需要校验的字段，作者保持字段为 `private` 并仅暴露 `public` 方法，即可在不破坏零开销直读的前提下维持封装。

---

### xop-zero-copy-views

**共享 UTF-8 字符串与作用域零拷贝视图（`Scoped Span` / `MutSpan`）** `[PARTIAL]`

为彻底消除“高频小调用”与“数组/字符串跨界拷贝”两大传统瓶颈：

1. **统一 UTF-8 字符串视图**：
   - `Ink-Sys` 的 `StringView` 与 `Ink-Script` 的 `string` 底层一律采用 UTF-8 字节编码，零转码；
   - `Ink-Script` 将 `string` 传入接收 `StringView` 的 `Ink-Sys` 函数时，非移动 GC 保证字符串缓冲区地址在同步调用期恒定，直接构造 `{data_ptr, byte_len}` 零拷贝传递。
2. **特化连续容器零拷贝传入 `Ink-Sys`**：
   - `Ink-Script` 的 `List[T]`（当 `T` 为标量或不可变纯值类时）采用连续数组存储，传入 `Ink-Sys` 的 `Span[T]` / `MutSpan[T]` 形参时直接传递 `{data_ptr, len}`，**O(1) 零拷贝**。
3. **作用域视图（Scoped View）实现脚本批量原地读写**：
   - 当 `Ink-Sys` 将连续原生内存（如 ECS 组件数组 `MutSpan[Transform]`）暴露给 `Ink-Script` 批量处理时，在 `Ink-Script` 侧投影为**作用域非逃逸视图（Scoped View）**：
     - **允许**：在当前函数栈帧与同步回调体内通过下标 `view[i].pos.x += dt;` 零拷贝、编译期偏移直改原生内存（带边界检查陷阱，零内存 UB）；
     - **静态禁止**：存入任何 GC `class` 字段、存入全局变量、放入动态容器 `List`/`Any`、被逃逸闭包捕获或作为函数返回值逃逸出当前作用域；
   - 借此在不破坏 `Ink-Script` 100% 内存安全与无悬垂保证的前提下，彻底消灭 10 万级循环跨界调用开销。
- 待细化：Scoped View 嵌套子切片（`view[a..b]`）与多参数借用时的简单逃逸校验规则。

---

### xop-blocked-types

**不可跨界类型自动屏蔽清单** `[DONE]`

以下 `Ink-Sys` 类型违反 `Ink-Script` 的内存安全沙箱或有效位型不变量，**一律禁止跨界投影**（出现于 `Ink-Sys` `public` 签名中时触发 [`xop-implicit-export`](#xop-implicit-export) 自动屏蔽）：

1. 全部原生裸指针：`*T`、`*const T`（包括指向不透明 FFI 类型的指针）；
2. 出现在**函数返回值**或**`class` 实例字段**位置的裸引用 `&T` / `&const T`（仅允许出现在同步调用函数形参位，防止悬垂引用进入 GC 堆或逃逸出栈帧）；
3. 无标签 `union`（防止重叠读写破坏类型有效位型）；
4. C ABI 变参函数 `'...'` 与非 Ink `#[abi(...)]` 外部裸函数指针；
5. 含上述任一屏蔽成分的复合聚合（除非封装在 `Ink-Sys` `class` 的 `private` 内部且仅对外暴露安全的 `public` 构造/方法与 `__deinit__`）。
