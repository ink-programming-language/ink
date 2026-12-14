# 03. Ink-Sys 面向对象、统一 `class` 与多态 `[OPEN]`

本册属于 `Ink-Sys` 系统语言专属层（`sys/`），定义取消 `struct` 后的唯一复合对象声明 `class`、零开销值类与带 vptr 多态类的自动分界、继承与虚析构、对象切片防护，以及静态 `interface` 与 `extend` 规则。

- **顶层约束**：[00-dual-language-charter.md](../00-dual-language-charter.md)（[`charter-shared-syntax`](../00-dual-language-charter.md#charter-shared-syntax)）
- **前置参考**：[01-types-and-pointers.md](01-types-and-pointers.md)、[02-memory-and-raii.md](02-memory-and-raii.md)

---

### sys-class-unified

**取消 `struct`、统一 `class` 与零 vptr 值类条件** `[OPEN]`

- `Ink-Sys` 不设 `struct` 关键字，全部复合对象（从轻量数学向量到带虚表的层级类）统一使用 `class` 声明。
- **是否含隐藏虚表指针（vptr）由语义自动决定（与 C++ 一致）**：
  - **无虚方法且无多态基类的 `class`**：零隐藏 vptr、零额外对象头，纯字段连续排布，等价于零开销值结构，可直接标注 `#[repr("C")]` 或 `#[packed]`（见 [`sys-layout-repr-c-packed`](04-layout-and-c-ffi.md#sys-layout-repr-c-packed)）；
  - **声明或继承了任意虚方法的 `class`**：自动携带 vptr 并具备运行期虚分派能力（不可标注 `#[repr("C")]` 或 `#[packed]`）。
- **实例方法接收者**：统一写作 `self`（与 C++ `this` 一致，语义为不可重赋的非空对象指针 `*Self`，配合自动单层解引用直接写 `self.field`）；所有权消费类操作通过静态函数或自由函数配合 `move(x)` 表达。
- 待细化：虚方法声明方式（显式 `#[virtual]` 属性 vs 仅在基类显式开放继承，需确保普通值类不会意外带上 vptr）。

---

### sys-inherit-vtable-dtor

**单基类继承、虚方法覆写、虚析构与构造/析构期虚表切换** `[OPEN]`

- 待细化：
  - 单基类继承规则、`#[override]` 与 `#[final]` 属性、`super` 非虚静态直接分派；
  - **虚析构契约**：具备虚方法或允许被继承的基类如何声明虚 `__deinit__`（以及禁止通过非虚析构基类指针删除派生对象的静态检查）；
  - **构造与析构期虚表对称切换**：构造期虚表沿继承链单调提升（基类 → 派生类），析构期沿继承链单调回退（派生类 → 基类），防止在基类构造/析构期虚分派到未就绪或已销毁的派生层。

---

### sys-slicing-and-dispatch

**值语义对象切片（Object Slicing）防护与指针/引用多态** `[OPEN]`

- 在值语义 `class` 体系下，运行期多态统一通过基类指针 `*Base` 与基类引用 `&Base` 承载，不产生隐式堆装箱。
- 待细化：是否**静态禁止**派生类直接按值赋值/传参给多态基类值槽（彻底阻断隐蔽的对象切片 Bug，要求按多态使用时必须传 `&Base`/`*Base` 或显式转换），以及 `dynCast` / `is` 对带 vptr 多态指针/引用的运行期类型检查边界。

---

### sys-interfaces-extend

**`Ink-Sys` 中的 `interface` 与 `extend` 规则** `[OPEN]`

- `interface` 在 `Ink-Sys` 中首要作为**零开销静态泛型约束**（`where (T is Iface)` 单态化静态派发）以及包级非重叠扩展协议（`extend T : Iface`）。
- **严禁 `extend` 新增实例存储**：`extend` 体仅允许声明方法（`func` / `static func`）、`static`（含 `static comptime`）静态成员、类型别名（`using`）、关联类型（`assoc`）与嵌套类型；文法层直接禁止非 `static` 实例字段与 `case` 枚举变体，语义层同时禁止经 `comptime` / `$(...)` 展开向 `extend` 注入实例存储或 `case`，保证已有类型布局、`#[repr("C")]` / `#[packed]` 及 `.inkmeta` 跨语言字段偏移绝对稳定。
- 待细化：是否支持非拥有借用胖指针形式（如 `&Iface` / `*Iface`）作为无堆分配运行期存在类型；多接口冲突消歧（`Iface.method(...)`、`implOf[T, Iface].Assoc`）与孤儿规则。
