# 03. Ink-Script 面向对象、接口与闭包 `[OPEN]`

本册属于 `Ink-Script` 脚本语言专属层（`script/`），定义 `class` 单基类继承与默认虚分派、运行期存在类型 `interface` 与对象安全、`extend` 孤儿规则与非重叠检查，以及一等闭包擦除与类型推导。

- **前置参考**：[01-types-and-references.md](01-types-and-references.md)、[02-memory-and-gc.md](02-memory-and-gc.md)

---

### scr-class-inheritance

**`class` 单基类继承、默认虚分派与 `super`** `[OPEN]`

- `Ink-Script` 的 `class` 支持**单基类继承 + 多接口实现**：
  - 主定义内的 `public` 非 `static` 实例方法默认采用虚分派；
  - 覆写基类虚方法必须显式标注 `#[override]`，禁止继续覆写或继承使用 `#[final]`；
  - `super.method(...)` 采用非虚静态直接分派；构造期虚表按就绪层级逐步提升，防止提前发布 `self` 访问未初始化派生字段。
- 待细化：`__init__` 构造委托（`self(...)` / `super(...)`）、默认无参构造器合成与 `private`/`static`/`extend` 静态派发边界。

---

### scr-interface-existential

**`interface` 运行期存在类型与对象安全规则** `[OPEN]`

- 因 `Ink-Script` 中所有 `class` 均为单槽 GC 引用对象，满足对象安全条件（无未绑定普通 `assoc`、非 `Self` 依赖）的 `interface` 可直接作为运行期存在类型 `{data_ptr, vtable_ptr}` 使用（`class` 实例零额外装箱分配，仅 `data_ptr` 参与 GC 追踪），亦可直接作为 [`scr-variadic-span`](01-types-and-references.md#scr-variadic-span) 的异构变参元素类型（如 `items: ToString...`）。
- 标量、未装箱不可变纯值与 `class` 均可通过 `extend` 实现接口：
  - 在具体类型调用或显式接口限定分派点采用静态派发（零装箱，无需用户级 `template` / `where`）；
  - 当标量或未装箱不可变纯值转为运行期 `interface` 存在类型（含传入 `items: ToString...` 变参）时，按需将只读值拷贝装箱至 GC 堆以构成 `{boxed_ptr, vtable_ptr}`；因标量与纯值**完全不可变**且其 `self` 接收者恒只读（[`scr-unboxed-values`](01-types-and-references.md#scr-unboxed-values)），装箱副本与原值语义严格等价，不存在“经接口调用修改装箱副本但原值未变”的陷阱。
- 待细化：`Self` 依赖接口与 `#[final]` 封闭边界、装箱值类型在 `is` / `dynCast` 下的拆箱规则及多接口冲突消歧（`Iface.method(...)` / `implOf[T, Iface].Assoc`）。

---

### scr-extend-orphan

**`extend` 孤儿规则、包级非重叠检查与可见性** `[OPEN]`

- 声明实现接口的 `extend T : Iface` 须满足包级孤儿规则（`T` 或 `Iface` 至少其一定于当前包），并在包级执行无特化偏序的非重叠一致性检查，确保增量编译与热重载下实现表唯一确定。
- **严禁 `extend` 新增实例存储**：`extend` 体仅允许扩展方法（`func` / `static func`）、`static` 静态字段、类型别名（`using`）、接口关联类型（`assoc`）与嵌套类型；**文法层与语义层均禁止在 `extend` 中声明实例字段（如 `extend i32 { extra: i32; }`）与枚举 `case`**，防止破坏已有类型的内存布局及跨语言编译期字段偏移。
- 对标量与未装箱不可变纯值的 `extend` 实例方法，`self` 恒为只读值接收者，编译期静态禁止在方法体内修改 `self` 或其任意字段（如 `self.x = 0`）。
- 待细化：纯方法扩展 `extend T { ... }` 的作用域可见性及与导入 `Ink-Sys` 类型配合的孤儿规则边界。

---

### scr-closures-and-fn

**匿名 `lambda` 闭包、GC 环境擦除与函数值 `func(...) -> R`** `[OPEN]`

- 匿名 `lambda[captures](params) => expr` 拥有唯一匿名静态类型，传给泛型回调时零堆分配、静态内联；支持至多 1 个末尾显式类型变参（如 `lambda(nums: i32...) => ...`，禁止省略类型或 `auto...`，语义见 [`scr-variadic-span`](01-types-and-references.md#scr-variadic-span)）；
- 隐式转换为通用运行期函数值 `func(...) -> R`（含带末尾变参的 `func(..., T...) -> R`，其底层 ABI 与 `func(..., Span[T]) -> R` 同构）时表示为双槽胖指针 `{fn_ptr, env_ptr}`（有捕获时将捕获环境装箱至 GC 堆并由 GC 仅追踪 `env_ptr`；无捕获函数/自由函数/静态方法 `env_ptr` 为 `null`，零堆分配）。
- 待细化：可变外层变量捕获语义（引用语义对象直接按值捕获引用即可修改其字段；捕获外层局部可变绑定槽是否自动提升为 GC 堆 cell 槽以贴近 Python 闭包直觉）、省略参数类型推导规则，以及 `func(..., T...) -> R` 与 `func(..., Span[T]) -> R` 之间的转换边界。
