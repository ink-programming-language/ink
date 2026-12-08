# 06. 面向对象、值类型接口、`interface` 与 `extend` `[DONE]`

本册定义 `class` 单继承与虚分派机制、值类型（`struct` / `enum` / `union`）的无继承约定与接口实现、`interface` 的运行期存在类型与对象安全条件，以及 `extend` 的孤儿规则与冲突处理。

- **前置参考**：[02-types-and-conversions.md](02-types-and-conversions.md)（多态隐式转换）、[03-memory-and-ownership.md](03-memory-and-ownership.md)（值/引用内存模型）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`StructDecl`、`ClassDecl`、`EnumDecl`、`UnionDecl`、`InterfaceDecl`、`ExtendDecl`、`BaseClause`、`GenericArg`）

---

## 1. `class` 继承与虚分派

### class-inherit-vdispatch

**单基类继承、默认虚分派与 `#[override]` / `#[final]`** `[DONE]`

- `class` 支持**单基类继承 + 多接口实现**。
- `class` 主定义内声明的非 `private`、非 `static` 普通实例方法**默认采用虚分派（动态绑定）**；编译器不设 `#[virtual]` 属性。
- 配套内置属性（见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)）：
  - **`#[override]`**：显式校验该方法确实覆写了基类虚方法（未命中基类虚方法或签名不兼容时报编译错误）；
  - **`#[final]`**：禁止派生类继续覆写该方法（或标注在类上限制继承，具体内置解码见 [`arch-sema-attr-pipeline`](architecture.md#arch-sema-attr-pipeline)）。

### class-dispatch-static

**静态派发边界** `[DONE]`

- `private` 方法、`static` 方法、`__init__` 构造器，以及通过 `extend` 为 `class` 追加的方法一律采用**静态派发**，不改变原有 `class` 的虚表（vtable）布局。

---

## 2. 值类型的无继承约定与多态分工

### value-no-inherit

**值类型无继承与零开销值布局** `[DONE]`

- **禁止值类型继承**：`struct`、`enum`、`union` **均不支持类型继承**，禁止继承任何 `struct` 或 `class`；其 `BaseClause` 仅允许列出所实现的 `interface`（支持多 `interface` 实现）。
- **零开销值布局**：所有 `struct` 均**无隐藏虚表指针（无 vptr）**，天然保持零开销值布局并完全兼容 `#[repr("C")]`（见 [`layout-repr-c`](09-layout-and-ffi.md#layout-repr-c)）。
- **多态与复用分工**：
  1. 开放式继承树与运行期虚分派：使用 `class`（[`class-inherit-vdispatch`](#class-inherit-vdispatch)）；
  2. 封闭集合的高性能零堆分配动态派发：使用带载荷 `enum` + 穷尽 `match`（[`match-exhaustiveness`](05-expressions-and-flow.md#match-exhaustiveness)）；
  3. 开放式跨类型派发：使用 `struct` 实现 `interface`（热路径走泛型 `where (T is Iface)` 零开销静态单态化，运行期异构容器走 `{data_ptr, vtable_ptr}` 存在类型，只读单次借用走 `const ref Iface` 零装箱栈临时胖指针，见 [`iface-polymorphism`](#iface-polymorphism)）；
  4. 零 GC 底层自定义动态派发（如自定义 `Allocator`）：使用 `ptr` + 静态 VTable 结构体组合（可由 `comptime` 反射自动生成）；字段复用通过首字段组合、方法复用通过 `interface` 默认方法或 `@decorator` 委托完成。

---

## 3. `interface` 运行期存在类型与对象安全

### iface-polymorphism

**静态约束单态化与运行期存在类型** `[DONE]`

`interface` **同时支持静态泛型约束与运行期动态类型（存在类型）**：

- **静态泛型约束**：用于 `where (T is Drawable)` 时走零开销单态化静态派发。
- **运行期存在类型**：直接用作变量、形参、字段或容器元素类型（如 `var s: Drawable = Circle();`、`array[Drawable, 4]`）时，运行期表示为胖指针 `{data_ptr, vtable_ptr}`（转换入口见 [`conv-implicit-polymorphic`](02-types-and-conversions.md#conv-implicit-polymorphic)）：
  - `class` 实例转换至 `interface` 直接取其对象指针，零额外装箱分配；
  - `struct` / `enum` / 内置值类型转换至 `interface` 时由 GC 堆装箱（按值拷贝，遵循 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 拷贝规则）；
  - 当目标为只读借用形参 `const ref Interface` 时，编译器可直接在栈上构造临时 `{&val, vtable_ptr}` 实现零装箱派发（参见 [`call-param-const-ref`](04-calls-and-lifecycle.md#call-param-const-ref)）。
- **运行期类型检查与向下转型**：运行期存在类型支持通过 `is` / `!is` 及 `match` 类型模式执行动态类型检查与向下转型。

### iface-object-safety

**对象安全规则（Object Safety）** `[DONE]`

仅满足以下**全部四条条件**的 `interface` 才允许直接作为运行期存在类型使用，否则仅允许用作静态泛型 `where` 约束：

1. **无未绑定关联类型**：不包含未绑定的关联类型 `assoc`；若所有关联类型已在类型实参中通过命名泛型实参绑定（如 `Iterator[Item = i32]`、`Converter[i32, Out = string]`），或接口本身无关联类型，则满足条件（注：普通下标访问处禁止使用命名 `GenericArg`）；
2. **无泛型方法**：不包含带 `template[...]` 的接口方法；
3. **无未屏蔽静态方法**：不包含 `static` 方法（或运行期存在类型屏蔽静态方法，仅暴露实例方法）；
4. **`Self` 大小不裸露**：实例方法的参数与返回值不依赖未擦除的 `Self` 值类型大小。

---

## 4. `extend` 孤儿规则与冲突处理

### extend-orphan

**接口扩展孤儿规则（Orphan Rule）** `[DONE]`

- 声明实现接口的扩展块 `extend T : Iface`（含带 `where` 的条件 `extend`）要求目标类型 `T` 或接口 `Iface` **至少有一个定义在当前模块**。
- 该规则防止互不相关的外部模块对同一 `(T, Iface)` 对提供冲突的接口实现。

### extend-methods

**纯方法扩展的可见域与歧义处理** `[DONE]`

- 不声明 `: Iface` 的纯辅助方法扩展 `extend T { ... }` 允许任意模块定义，且仅在导入了该模块的作用域内可见。
- 同一作用域内若多个可见 `extend` 为同一类型定义了同名且按 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 无法消歧的方法，调用处直接报歧义错误。
