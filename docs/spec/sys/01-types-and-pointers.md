# 01. Ink-Sys 类型体系、前缀指针/引用与重载 `[OPEN]`

本册属于 `Ink-Sys` 系统语言专属层（`sys/`），定义值语义类型分类、前缀式指针（`*T`）与引用（`&T`）、可空指针与标准库 `Optional[T]` 的分工、地点分类，以及转换与重载决议规则。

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

**前缀式指针（`*T`）与引用（`&T`）** `[OPEN]`

为与 Ink 一等编译期 `type` 表达式无缝兼容且无二元运算符歧义，`Ink-Sys` 统一采用**前缀式修饰**（已取消 `const` 关键字，只读数据视图统一通过 `Span[T]` / `StringView` 等类型 API 封装）：

| 语法 | 含义 | 可空性 | 可重绑定 |
| :--- | :--- | :---: | :---: |
| `*T` | 指向 `T` 的裸指针 | **可空（`null`）** | 可重指 |
| `&T` | 绑定到 `T` 的非空引用（仅限类型最外层） | **非空** | 不可重绑定（绑定目标终身固定） |

- **复合组合从左向右读**：例如 `**T`（指向 `*T` 的指针）、`&*T`（指向指针槽位的引用）。
- **引用最外层不变量（类型系统统一约束）**：
  - 引用 `&` 仅允许位于指针/引用修饰链的最外层，严格禁止对引用类型再次施加前缀 `*` 或 `&`——即禁止构造**指向引用的指针**（`*&T`）与**引用的引用**（`& &T`）；`Ink-Sys` **不做引用折叠**（参见 [`sys-destructive-move`](02-memory-and-raii.md#sys-destructive-move)）。
  - 由于 Ink 允许 `type` 作为编译期一等表达式，[../grammar/sys.bnf](../grammar/sys.bnf) 中的 `Type` / `AutoType` 产生式仅能在文法层拦截直写形态（如 `p: *&i32;`、`r: & &i32;`），无法覆盖经由括号类型表达式（`p: *(&i32);`）、类型别名定义或展开（`using Bad = *&i32;`、`using R = &i32; p: *R;` / `r: &R;`）、模板实参替换（如 `template[T: type]` 中 `*T` / `&T` 传入 `&i32`）以及 `comptime` 求值产生的间接路径。
  - 因此，本不变量必须在**类型系统构造指针/引用类型时统一检查并报错**（覆盖所有直接与间接构造路径）；该约束仅作用于编译期类型构造，保留运行期普通值表达式 `*&x`（取地址再解引用）的合法性。
- **表达式位消歧规则**：前缀 `*` / `&` 作用于编译期 `type` 值时构造指针/引用类型（并执行上述引用最外层检查），作用于运行期值时执行解引用 / 取地址。
- 待细化：`&T` 作为局部变量、形参、返回值与 `class` 字段时的完整语义、绑定临时值边界与悬垂责任边界；指针自动单层解引用（`p.field` / `p.method()`）与指针算术接口。

---

### sys-nullable-ptr-optional

**可空裸指针、`Optional[T]` 与 `?.` / `??` 语法糖脱糖** `[OPEN]`

- 对应 [`charter-nullable-sugar`](../00-dual-language-charter.md#charter-nullable-sugar)：`Ink-Sys` 已取消 `?T` 内置可空类型前缀：
  - **裸指针 `*T`**：与 C++ 一样天然可为 `null`（位模式全零 `0`），直接支持 `p == null`、`p?.field`、`p?.method(...)`、`p ?? fallbackPtr`；
  - **值类型可选表达 `Optional[T]`**：标准库基于带载荷 `enum` 提供 `Optional[T]`（如 `case None; case Some(T);`），同样接入 [`expr-optional-sugar`](../common/03-expressions-and-flow.md#expr-optional-sugar) 支持 `opt?.member` 与 `opt ?? defaultVal`。
- 待细化：`p?.field` 返回值类型规则（返回 `*Field` 还是 `Optional[Field]`）、裸 `null` 字面量定型边界（仅定型至指针或 `Optional[T]`）。

---

### sys-const-mutability

**地点分类与只读视图约定** `[OPEN]`

- 待细化：`Place` / `Rvalue` 地点分类；全局 `.rodata` 编译期常量（`comptime`）与只读视图类型（`StringView` / `Span[T]`）封装契约；`ptrCast` 显式转换原语。

---

### sys-conversions-overload

**隐式转换白名单、传参模式与调用点重载决议** `[OPEN]`

- 取消 `ref` / `const` 修饰符后，函数形参统一按类型声明：按值 `x: T`、非空引用 `x: &T`、可空指针 `p: *T`；不设 `T&&` 右值引用重载维度。
- 待细化：调用点隐式转换分级（精确匹配、派生转基类指针/引用、字面量定型）、临时值传递/寿命边界与重载决胜规则。
