# 01. Ink-Sys 类型体系、前缀指针/引用与重载 `[OPEN]`

本册属于 `Ink-Sys` 系统语言专属层（`sys/`），定义值语义类型分类、前缀式指针（`*T` / `*const T`）与引用（`&T` / `&const T`）、可空指针与标准库 `Optional[T]` 的分工、深度 `const` 不可变性，以及转换与重载决议规则。

- **顶层约束**：[00-dual-language-charter.md](../00-dual-language-charter.md)（[`charter-shared-syntax`](../00-dual-language-charter.md#charter-shared-syntax)、[`charter-nullable-sugar`](../00-dual-language-charter.md#charter-nullable-sugar)）
- **公共基础**：[../common/02-primitives-and-arith.md](../common/02-primitives-and-arith.md)、[../common/03-expressions-and-flow.md](../common/03-expressions-and-flow.md)
- **相关文法**：[../grammar/sys.bnf](../grammar/sys.bnf)

---

### sys-type-categories

**`Ink-Sys` 类型分类与值语义默认契约** `[OPEN]`

- `Ink-Sys` 中所有复合类型（`class`、`enum`、`union`、`array[T, N]`、`tuple[...]`）默认采用**值语义**（栈或宿主内联连续存储，无 GC 堆分配）。
- 全语言不设 `unsafe` 关键字，`Ink-Sys` 允许直接执行指针取址、解引用、指针算术、无标签 `union` 访问与 C FFI 调用，内存合法性由开发者显式负责。
- 待细化：函数指针类型（默认 Ink ABI 函数值 vs 非 Ink `#[abi(...)]` 单槽裸函数指针）、无捕获/有捕获闭包的值语义表示。

---

### sys-prefix-ptr-ref

**前缀式指针（`*T` / `*const T`）与引用（`&T` / `&const T`）** `[OPEN]`

为与 Ink 一等编译期 `type` 表达式无缝兼容且无二元运算符歧义，`Ink-Sys` 统一采用**前缀式修饰**：

| 语法 | 含义 | 可空性 | 可重绑定 |
| :--- | :--- | :---: | :---: |
| `*T` | 指向可变 `T` 的裸指针 | **可空（`null`）** | 取决于指针变量自身 `var`/`const` |
| `*const T` | 指向只读 `T` 的裸指针 | **可空（`null`）** | 取决于指针变量自身 `var`/`const` |
| `&T` | 绑定到可变 `T` 的非空引用 | **非空** | 不可重绑定（绑定目标终身固定） |
| `&const T` | 绑定到只读 `T` 的非空引用（允许绑定临时值） | **非空** | 不可重绑定 |

- **复合组合从左向右读**：例如 `**T`（指向 `*T` 的指针）、`*const *T`（指向只读 `*T` 的指针）、`&*T`（指向可变指针槽位的引用）。
- **表达式位消歧规则**：前缀 `*` / `&` 作用于编译期 `type` 值时构造指针/引用类型，作用于运行期值时执行解引用 / 取地址；`*const` / `&const` 直接开启类型前缀。
- 待细化：`&T` / `&const T` 作为局部变量、形参、返回值与 `class` 字段时的完整语义及悬垂责任边界；指针自动单层解引用（`p.field` / `p.method()`）与指针算术接口。

---

### sys-nullable-ptr-optional

**可空裸指针、`Optional[T]` 与 `?.` / `??` 语法糖脱糖** `[OPEN]`

- 对应 [`charter-nullable-sugar`](../00-dual-language-charter.md#charter-nullable-sugar)：`Ink-Sys` 已取消 `?T` 内置可空类型前缀：
  - **裸指针 `*T` / `*const T`**：与 C++ 一样天然可为 `null`（位模式全零 `0`），直接支持 `p == null`、`p?.field`、`p?.method(...)`、`p ?? fallbackPtr`；
  - **值类型可选表达 `Optional[T]`**：标准库基于带载荷 `enum` 提供 `Optional[T]`（如 `case None; case Some(T);`），同样接入 [`expr-optional-sugar`](../common/03-expressions-and-flow.md#expr-optional-sugar) 支持 `opt?.member` 与 `opt ?? defaultVal`。
- 待细化：`p?.field` 返回值类型规则（返回 `*Field` 还是 `Optional[Field]`）、裸 `null` 字面量定型边界（仅定型至指针或 `Optional[T]`）。

---

### sys-const-mutability

**地点分类与深度 `const` 传递规则** `[OPEN]`

- 待细化：`MutablePlace` / `ConstPlace` / `Rvalue` 地点分类；值类型 `const` 深度不可变性；`*T` → `*const T` 与 `&T` → `&const T` 单向只读资格退化；`constCast` / `ptrCast` 显式转换原语。

---

### sys-conversions-overload

**隐式转换白名单、传参模式与调用点重载决议** `[OPEN]`

- 取消 `ref` / `const ref` 修饰符后，函数形参统一按类型声明：按值 `x: T`、可变引用 `x: &T`、只读引用 `x: &const T`；不设 `T&&` 右值引用重载维度。
- 待细化：调用点隐式转换分级（精确匹配、派生转基类指针/引用、`*T -> *const T`、`&T -> &const T`、字面量定型）、`&const T` 绑定临时值时的生命期延长规则与重载决胜规则。
