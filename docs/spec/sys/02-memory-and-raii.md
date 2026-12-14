# 02. Ink-Sys 内存模型、RAII 与简化破坏性移动 `[OPEN]`

本册属于 `Ink-Sys` 系统语言专属层（`sys/`），定义值语义存储、确定性 RAII 构造与析构协议（`__init__` / `__deinit__`）、**简化破坏性移动（`move`）**、全控制流析构插桩与 `defer` 交错顺序，以及底层无标签 `union`。

- **顶层约束**：[00-dual-language-charter.md](../00-dual-language-charter.md)（[`charter-positioning`](../00-dual-language-charter.md#charter-positioning)、[`charter-shared-syntax`](../00-dual-language-charter.md#charter-shared-syntax)）
- **前置参考**：[01-types-and-pointers.md](01-types-and-pointers.md)、[../common/03-expressions-and-flow.md](../common/03-expressions-and-flow.md)

---

### sys-value-semantics

**值语义存储、平凡拷贝与非平凡资源类型划界** `[OPEN]`

- `Ink-Sys` 不存在 GC，对象默认存储在调用栈、静态存储区、宿主对象内联槽或显式手动分配的原生堆内存中。
- 按是否持有需要自定义清理的资源，将类型静态划分为：
  - **平凡可按位拷贝类型（Trivially Copyable）**：无自定义 `__deinit__` / 拷贝协议、无虚表且全部成员递归平凡（如标量、指针、纯值 `class`），允许隐式按位拷贝且析构为空操作；
  - **非平凡 RAII 资源类型**：定义了 `__deinit__` 或内嵌非平凡成员的 `class` / `enum` / `array` / `tuple`，离开作用域时确定性执行析构。
- 待细化：非平凡类型默认禁止隐式拷贝还是自动合成逐成员拷贝、显式克隆/拷贝协议约定。

---

### sys-raii-init-deinit

**`__init__` 构造器、`__deinit__` 析构器与默认合成规则** `[OPEN]`

- **构造器 `__init__`**：支持位置/命名/默认实参、成员级默认构造合成与确定性初始化校验（确保进入正常使用前所有必需字段已初始化）。
- **析构器 `__deinit__(self) -> void`**：
  - 每个 `class` 至多声明 1 个无参 `__deinit__`；
  - 对象生命周期结束时先执行本级 `__deinit__` 函数体，再按实例字段声明的**严格逆序**递归析构各字段，最后析构直接基类（若存在）；
  - 多态基类析构通过虚析构分派保证按动态类型完整析构（见 [`sys-inherit-vtable-dtor`](03-oop-and-polymorphism.md#sys-inherit-vtable-dtor)）。
- 待细化：禁止显式重复调用 `__deinit__`（除显式低层 placement/销毁原语外）、`comptime` 构造与析构边界。

---

### sys-destructive-move

**简化破坏性移动（内建原语 `move(expr)`）：无 `T&&`、无 moved-from 态** `[OPEN]`

`Ink-Sys` 明确**不采用** C++ 的 `T&&` 右值引用、引用折叠与 moved-from 僵尸状态，采用更简洁确定的**破坏性移动**（由编译器内建特殊原语 `move(x)` 表达，不占词法关键字）：

- **核心语义**：`move(x)` 按位将对象所有权从源存储槽转移至目标位置；移动完成后，源绑定 `x` 在当前控制流路径上立即变为**未初始化/已移出状态（Moved-Out）**：
  - 静态禁止再次读取、借用或二次 `move(x)` 已移出的绑定（直至对其重新完整赋值初始化）；
  - 离开作用域时，编译器**不再**对已移出的绑定调用 `__deinit__`（条件分支中部分路径移出时由编译器生成的局部 drop flag 决定是否析构）。
- **可移动地点限制**：仅允许对完整拥有所有权的局部绑定或右值执行破坏性 `move(x)`；禁止通过 `*T` 或 `&T` 借用直接破坏性移出（需原地置换时使用标准库 `swap` / `replace`）；不可对 `move` 取地址或作为普通函数值传递。
- 待细化：按值传参时的隐式右值移动与左值显式 `move(x)`、NRVO / 强制拷贝消除（Guaranteed Copy Elision）、移动赋值覆盖旧值时先析构左值旧对象的精确顺序。

---

### sys-drop-and-defer-order

**全控制流析构点与 `defer` 的严格 LIFO 交错顺序** `[OPEN]`

- 作用域内声明的局部 RAII 变量与注册的 `defer` 语句归入**同一词法块清理栈**，离开块时（正常落出、`return`、无标签或带标签 `break` / `continue`）严格按声明/激活的**统一逆序（LIFO）**交错执行。
- 执行 `return expr;` 时：先完整求值 `expr` 并构造/移入返回值槽，再由内向外按 LIFO 执行各活跃词法块的 `defer` 与局部对象 `__deinit__`。
- 带载荷 `enum` 覆盖赋值切换变体时，先析构原活跃变体的非平凡载荷，再构造写入新变体。
- 待细化：临时对象生命周期（语句末尾析构）、循环迭代内每轮独立析构、字段部分初始化中途退出时的已初始化字段逆序回滚规则。

---

### sys-union-pod

**无标签 `union` 与非平凡类型边界** `[OPEN]`

- 无标签 `union` 专用于底层重叠内存布局与 C FFI 互操作，所有字段位于偏移 `0` 且无运行期判别位。
- 待细化：默认仅允许平凡类型（POD）直接作为 `union` 字段（或非平凡类型须手动调用构造/析构原语）、构造清零规则、`comptime` 活跃字段追踪与受限有效位型契约。
