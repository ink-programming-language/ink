# 03. Ink-Script 面向对象、接口与闭包 `[OPEN]`

本册属于 `Ink-Script` 脚本语言专属层（`script/`），定义 `class` 单基类继承与默认虚分派、运行期存在类型 `interface` 与对象安全、`extend` 孤儿规则与非重叠检查，以及一等闭包擦除与类型推导。

- **前置参考**：[01-types-and-references.md](01-types-and-references.md)、[02-memory-and-gc.md](02-memory-and-gc.md)

---

### scr-class-inheritance

**`class` 单基类继承、默认虚分派与 `super`** `[OPEN]`

- `Ink-Script` 的 `class` 支持**单基类继承 + 多接口实现**：
  - 主定义内的 `public` 非 `static` 非泛型非 `comptime` 实例方法默认采用虚分派；
  - 覆写基类虚方法必须显式标注 `#[override]`，禁止继续覆写或继承使用 `#[final]`；
  - `super.method(...)` 采用非虚静态直接分派；构造期虚表按就绪层级逐步提升，防止提前发布 `self` 访问未初始化派生字段。
- 待细化：`__init__` 构造委托（`self(...)` / `super(...)`）、默认无参构造器合成与 `private`/`static`/`extend` 静态派发边界。

---

### scr-interface-existential

**`interface` 运行期存在类型与对象安全规则** `[OPEN]`

- 因 `Ink-Script` 中所有 `class` 均为单槽 GC 引用对象，满足对象安全条件（无未绑定普通 `assoc`、无 GAT、无泛型实例方法、非 `Self` 依赖）的 `interface` 可直接作为运行期存在类型 `{data_ptr, vtable_ptr}` 使用（零额外装箱分配，仅 `data_ptr` 参与 GC 追踪）。
- 同时支持静态泛型约束 `where (T is Iface)`（对标量、不可变纯值与 `class` 统一走零开销单态化静态派发）。
- 待细化：`Self` 依赖接口与 `#[final]` 封闭边界、标量/不可变纯值显式装箱桥接（如 `Box[T]` 或 `Any`）及多接口冲突消歧（`Iface.method(...)` / `implOf[T, Iface].Assoc`）。

---

### scr-extend-orphan

**`extend` 孤儿规则、包级非重叠检查与可见性** `[OPEN]`

- 声明实现接口的 `extend T : Iface` 须满足包级孤儿规则（`T` 或 `Iface` 至少其一定于当前包），并在包级执行无特化偏序的非重叠一致性检查，确保增量编译与热重载下实现表唯一确定。
- 待细化：纯方法扩展 `extend T { ... }` 的作用域可见性及与导入 `Ink-Sys` 类型配合的孤儿规则边界。

---

### scr-closures-and-fn

**匿名 `lambda` 闭包、GC 环境擦除与函数值 `func(...) -> R`** `[OPEN]`

- 匿名 `lambda[captures](params) => expr` 拥有唯一匿名静态类型，传给泛型回调时零堆分配、静态内联；
- 隐式转换为通用运行期函数值 `func(...) -> R` 时表示为双槽胖指针 `{fn_ptr, env_ptr}`（有捕获时将捕获环境装箱至 GC 堆并由 GC 仅追踪 `env_ptr`；无捕获函数/自由函数/静态方法 `env_ptr` 为 `null`，零堆分配）。
- 待细化：可变外层变量捕获语义（引用语义对象直接按值捕获引用即可修改其字段；捕获外层局部 `var` 绑定槽是否自动提升为 GC 堆 cell 槽以贴近 Python 闭包直觉）、省略参数类型推导规则。
