# 05. 运算符协议、可空运算、迭代与控制流 `[DONE]`

本册定义用户自定义类型的双下划线运算符重载协议（含解引用 `__deref__`、成员调用 `__call__` 与读写引用下标 `__getitem__`）、`string` 内建运算与结构化 `toString` 拼接脱糖协议、内置类型默认 `==`/`!=`、数组/切片/元组下标越界与 `Range` 切片、可空类型内建运算（`== null` / `?.` / `orelse`）、按值与按引用 `for-in` 结构化迭代脱糖协议、普通 `for` 循环执行序/作用域/条件省略/`continue` 步进、`switch` 多路分支与 `#[noreturn]` 静态发散规则，以及运行期分支表达式统一结果类型规则。

- **前置参考**：[01-basic-concepts.md](01-basic-concepts.md)（抽象执行序）、[02-types-and-conversions.md](02-types-and-conversions.md)（`void` 边界、字面量定型与隐式转换白名单）、[03-memory-and-ownership.md](03-memory-and-ownership.md)（RAII 所有权、地点分类与不保证内存安全契约）、[04-calls-and-lifecycle.md](04-calls-and-lifecycle.md)（`defer` 与 `__deinit__` LIFO 清理及闭包捕获）、[06-oop-and-interfaces.md](06-oop-and-interfaces.md)（`interface` 与 `extend`）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`SimpleStmt`、`NullCoalesceExpr`、`PostfixExpr`、`InitExprHeader`、`StmtInit`、`IfStmt`、`SwitchStmt`、`SwitchArm`、`ForStmt`、`WhileStmt`、`DoWhileStmt`、`LabeledStmt`、`BreakStmt`、`ContinueStmt`、`IfExpr`）

---

## 1. 运算符重载协议（`__*__`）

### op-protocol-table

**双下划线保留协议与脱糖规则** `[DONE]`

内置标量类型（整数、浮点、布尔等）的运算由编译器原生处理（整数规则见 [`arith-int-wrapping`](02-types-and-conversions.md#arith-int-wrapping)–[`arith-int-shift`](02-types-and-conversions.md#arith-int-shift)）；用户自定义类型（含经由 `extend` 扩展的类型）通过实现双下划线保留协议方法支持运算符重载，语义层将其脱糖为常规方法调用：

| 运算符分类 | 语法形式 | 协议方法名 | 约定说明 |
| :--- | :--- | :--- | :--- |
| 二元算术 | `+` `-` `*` `/` `%` | `__add__` `__sub__` `__mul__` `__div__` `__mod__` | 首参 `&const self`（`struct` 与 `class` 统一） |
| 二元位运算 | `&` `\|` `^` `<<` `>>` | `__bitand__` `__bitor__` `__bitxor__` `__shl__` `__shr__` | 同上 |
| 一元运算 | `+a` `-a` `~a` | `__pos__` `__neg__` `__bitnot__` | 单参 `&const self`（`struct` 与 `class` 统一） |
| 解引用与自动解引用 | `*p`（及 `p.member` 单层转发） | `__deref__` | 支持按 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 成对重载 `func __deref__(&self) -> &T` 与 `func __deref__(&const self) -> &const T`（浅只读智能指针亦可返回 `&T`）；`*p` 返回 `&T` 时产出 `MutablePlace`、返回 `&const T` 时产出 `ConstPlace`。实现了 `__deref__` 的类型在成员访问 `p.member` / `p.method(...)` 时若自身无同名成员，自动执行**单层 `.` 自动解引用**转发至 `(*p).member`（自身成员优先，显式访问目标同名成员写作 `(*p).member`，不引入 `p.*` 或 `->` 语法） |
| 复合赋值 | `+=` `-=` `*=` `/=` `%=` `&=` `\|=` `^=` `<<=` `>>=` | `__iadd__` `__isub__` `__imul__` `__idiv__` `__imod__` `__ibitand__` `__ibitor__` `__ibitxor__` `__ishl__` `__ishr__` | 优先查找原地修改版本（`&self`，返回 `void`）；未定义时回退至对应二元 `__op__`，单次求值与读写顺序严格遵循 [`op-compound-assign`](#op-compound-assign) |
| 相等比较 | `==` `!=` | `__eq__` | 首参 `&const self`，返回 `bool`；`!=` 自动脱糖为 `!a.__eq__(b)`；与 `null` 比较为内置规则，不调用 `__eq__` |
| 顺序比较 | `<` `<=` `>` `>=` | `__lt__` `__le__` `__gt__` `__ge__` | 首参 `&const self`，四个独立协议方法，各自返回 `bool` |
| 成员包含 | `x in c` / `x !in c` | `__contains__` | 首参 `&const self`，接收单参 `x`，返回 `bool`；`!in` 自动脱糖为 `!c.__contains__(x)` |
| 下标访问 | `a[k]` / `a[k] = v` | `__getitem__` / `__setitem__` | 支持按 `&self` 与 `&const self` 成对重载：`__getitem__(&self, k) -> &V` 直接产出 `MutablePlace`（支持原地赋值 `a[k] = v`、`a[k].x = 1`、`a[k] += 1`、`&a[k]` 与 `&self` 方法调用），`__getitem__(&const self, k) -> &const V` 产出 `ConstPlace`（零拷贝支持不可拷贝 RAII 元素）；亦支持按值返回 `__getitem__(&const self, k) -> V`（`Rvalue`）配合可选 `__setitem__(&self, k, v) -> void` 表达代理写入或赋值即插入（见 [`place-category`](03-memory-and-ownership.md#place-category) 与 [`op-compound-assign`](#op-compound-assign)） |
| 成员调用（仿函数） | `f(args...)` / `f?.(args...)` | `__call__` | 支持任意用户复合类型（`struct` / `class` / `enum` / `union`）、`interface` 与可见 `extend` 定义的实例方法（禁止顶层、`static` 或局部函数声明）；支持 `&self`、`&const self` 及非可继承类型上的按值 `self`（支持按 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 成对重载 `&self` 与 `&const self`），并完整支持多重载、默认实参、命名实参、参数包、`template[...]` 泛型调用、`comptime func __call__`、`class` 虚分派与存在类型分派；当调用目标表达式为该类型的值或引用（含 `&Interface` / `&const Interface`）时脱糖为 `f.__call__(args...)`（原生指针 `*T` 不自动解引用调用，与 `p[i]` 对称，须写 `(*p)(args...)`；含无法推导模板参数的泛型 `__call__` 须显式写作 `f.__call__[R](args...)`，不与下标 `f[i]` 冲突；实现 `__call__` 的自定义类型**不**经 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable) 隐式装箱转为 `func(...) -> R`，如需擦除须显式用 `lambda` 包装） |

运算符的优先级与结合性见 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf) 中从 `Expr` 到 `PostfixExpr` 的产生式（含 `ComparisonExpr`、`NullCoalesceExpr`、`RangeExpr` 与 `UnaryExpr`）。重载不改变表达式的分组，分组也不决定操作数的运行期求值顺序（见 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order)）。

### op-compound-assign

**复合赋值的单次求值语义与读取/写回顺序** `[DONE]`

复合赋值语句 `lhs op= rhs`（对应 BNF `SimpleStmt` / `AssignOp`）禁止简单复制 `lhs` AST 展开，必须严格遵守单次求值与确定性从左到右执行序（与 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order) 联动）：

- **赋值目标约束**：`lhs` 必须为真实可变地点 `MutablePlace`（含返回 `&V` 的引用下标 `c[k]` 及经其派生的 `c[k].x`）或直接处于赋值顶层的按值自定义下标可写回目标 `c[k]`（不得为 `ConstPlace`、一般 `Rvalue`、匿名忽略位 `_`、元组解构目标，或经按值 `__getitem__ -> V` 派生的链式成员 / 嵌套下标，见 [`place-category`](03-memory-and-ownership.md#place-category)）；对于未返回 `&V` 的自定义下标可写回目标 `c[k] op= v`，容器 `c` 必须为 `MutablePlace`，并同时支持可读 `__getitem__` 与可写 `__setitem__`。
- **左值子表达式单次求值保证**：`lhs` 中的基址表达式、成员访问路径、指针解引用及全部下标表达式（例如 `a[next()] += v` 中的 `a` 与 `next()`）**必须且仅求值一次**，不因回退二元协议而重复求值或读写不同元素。
- **确定性三步执行顺序（左到右）**：
  1. **定位左值（一次）**：从左到右求值 `lhs` 的基址、成员路径、指针解引用及下标表达式各一次；
  2. **求值右值（一次）**：求值右操作数 `rhs` 一次得到 `rhs_val`；
  3. **执行读取、运算与写回**：
     - **真实可变地点 `MutablePlace`**（局部/全局变量、可变字段、`&T` 可变引用指向的目标、`*ptr`、内置 `array`/`mut_slice` 元素，以及返回 `&V` 的自定义引用下标 `c[k]`）：定位到目标存储槽 `slot`；若元素为内置标量或定义了对应原地协议 `__iop__`（`&self`），直接对 `slot` 原地执行运算；若为 `string` 的 `+=`，则基于该 `slot` 原值按 [`op-builtin-eq-string`](#op-builtin-eq-string) 计算拼接结果，再按 [`mem-raii-assign`](03-memory-and-ownership.md#mem-raii-assign) 析构旧值并写回同一 `slot`；否则基于该 `slot` 计算 `res = slot.__op__(rhs_val)`，再按 `mem-raii-assign` 析构旧值并写回同一 `slot`；
     - **按值自定义下标协议（`__getitem__ -> V` / `__setitem__`）**：第 1 步仅缓存容器引用与下标值 `(base, key)`（不跨 `rhs` 求值保留元素裸地址，避免 `rhs` 副作用引发容器扩容悬垂）；第 3 步依次执行 `var tmp = base.__getitem__(key)` → 若元素类型定义了 `__iop__` 则对 `tmp` 原地调用 `tmp.__iop__(rhs_val)`，否则计算 `tmp = tmp + rhs_val` / `tmp.__op__(rhs_val)`（`string` 的 `+=` 走 [`op-builtin-eq-string`](#op-builtin-eq-string)） → 调用 `base.__setitem__(key, move(tmp))`（可拷贝类型按值拷贝，独占 RAII 类型按右值转移）写回。

```ink
// a[next()] += compute() 等价语义（next() 仅执行一次，且早于 compute()）：
// 1. 内置数组 / mut_slice：缓存基址与 idx = next() -> 求值 r = compute() -> 读/改/写回同一槽位 a[idx]
// 2. 自定义下标容器：缓存 base 与 key = next() -> 求值 r = compute() -> var tmp = base.__getitem__(key); tmp = ...; base.__setitem__(key, tmp);
```

### op-nullable-ops

**可空类型内建运算（`== null`、`?.`、`orelse`）与布尔条件约束** `[DONE]`

- **嵌套可空不自动合并**：`??T` 保留两层可空包装，`null` 字面量始终代表最外层为空（单层隐式包装见 [`conv-implicit-nullable`](02-types-and-conversions.md#conv-implicit-nullable)）。
- **判空不走 `__eq__`**：`x == null` 与 `x != null` 属于内置语义规则，不要求底层类型 `T` 实现 `__eq__`（见 [`op-protocol-table`](#op-protocol-table)）。
- **条件类型与逻辑短路求值**：`if`、`while`、`for` 条件以及逻辑运算符（`&&`、`||`、`!`）的条件/操作数静态类型必须严格为 `bool`，**禁止** `if (x)` 形式的隐式可空判断；`&&` 与 `||` 严格采用从左到右短路求值。
- **可选链（`?.`）**：完整语法形态、短路传播与括号边界、参数/下标求值时机及 `void` 返回规则见 [`op-optional-chain`](#op-optional-chain)。
- **空合并（`orelse`）**：
  - 左侧操作数静态类型必须为可空类型 `?T`（对非可空类型使用 `orelse` 报编译错误；孤立 `null orelse b` 仅在右侧可定型或有上下文期望类型时合法，无期望类型时直接取定型后的 `b` 类型，未定型数字表达式按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型，`null orelse null` 无期望类型时直接报错）；右侧 `b` 不得为 `void`；
  - 对左侧执行短路判空——非空时解包一层产出内层值（不求值 `b`；若 `T` 不可隐式拷贝，要求左侧为右值或显式 `move(x)` 转移所有权，见 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move)；当整体结果类型为 `?T` 或经双向期望类型需要单层包装时保留该非空值），为空时才求值右侧 `b`；
  - **结果类型规则**：
    - **有上下文期望类型 `E`（双向检查模式）**：将 `E` 下推至解包后内层类型 `T`（按 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 检查能否转为 `E`）与右侧 `b` 检查，整体静态类型为 `E`（例如 `x: ??i32` 时，`const y: ??i32 = x orelse null;` 与 `const z: ?i32 = x orelse null;` 均合法）；
    - **无上下文期望类型（推导模式，按优先级依次匹配）**：
      1. **优先解包为内层类型 `T`**：将解包后的内层类型 `T` 作为期望类型下推检查右侧 `b`（由此支持未定型数字表达式按 `T` 定型、无标注形参 `lambda` 按 `T = func(...) -> R` 推导参数类型，见 [`closure-type-inference`](04-calls-and-lifecycle.md#closure-type-inference)）；若 `b` 为 `T` 或可经 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 转为 `T`（对嵌套可空 `??U`，内层 `T = ?U`，故 `b` 为 `?U`、`U` 或 `null` 均优先命中本条，使 `var y = x orelse null;` 推导为 `?U` 以完成单层解包），整体结果类型为 `T`；
      2. **回退链式保层 `?T`**：仅当不满足第 1 条时，若 `b` 静态类型精确为 `?T` 或为 `null`（此时 `T` 必为非可空类型），整体结果类型保持为 `?T` 以支持链式空合并（如需对 `x: ??U` 保留 `??U`，使用显式期望类型标注或 `x orelse cast[??U](null)`）；
      3. **其余异类型**：直接报编译错误；
  - 表达式结果恒为 **`Rvalue`**（禁止作为赋值左值或 `&T` 实参）。

### op-optional-chain

**可选链（`?.`）形态、短路与括号边界、求值时机及 `void` 返回类型** `[DONE]`

对应 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf) `PostfixExpr` / `PostfixOp` 的全部 4 种可选链形态，统一遵循以下语义契约：

- **操作数前置要求与支持形态**：
  - `?.` 左侧操作数的静态类型**必须为可空类型 `?T`**（含 `?*T` / `?*const T`、可空函数值 `?func(...) -> R`、可空闭包、可空容器、可空元组与多层 `??U`）；对非可空类型使用 `?.` 直接报编译错误；多层 `??U` 每次 `?.` 仅解包最外一层；
  - 统一覆盖全部 4 种文法形态：可选成员访问（`a?.field`、`a?.$#(name)`）、可选方法调用（`a?.m(args...)`）、可选函数/闭包调用（`fn?.(args...)`）以及可选下标访问（`a?.[idx]`，涵盖数组、切片、自定义容器与元组下标 `t?.[0]` / `t?.[0][1]`，**仅作可选下标访问**，禁止在 `?.[` 中使用命名 `GenericArg`）。
- **短路传播范围与括号边界**：
  - **同一连续 `PostfixExpr` 链内向后传播**：从首个 `?.` 起，短路保护沿当前连续后缀链向后覆盖紧随的全部普通后缀（`.field`、`[idx]`、`(args...)`）与后续 `?.`；链中任意 `?.` 节点处左侧求值为 `null` 时，**立即短路终止整条后缀链，后续所有后缀操作、实参表达式与下标表达式一律跳过求值**；
  - **中间可空步骤须显式 `?.`**：若链中某步的解包后成员/返回值本身已是 `?U`，后续继续访问其成员/调用/下标时仍须使用 `?.`（普通 `.` / `(` / `[` 会因作用于 `?U` 报类型错误）；
  - **括号 `(...)` 终止当前可选链的短路传播**：括号内的可选链独立完成求值并产出完整的 `?U` 类型结果，括号外紧接的后缀操作作用在该 `?U` 上，不再继承内层短路保护。
- **典型形态逐例规范**：

| 语法形态 | 括号是否终止短路 | `a == null` / `fn == null` 时 `arg()` / `idx()` 是否求值 | 语义与类型 |
| :--- | :---: | :---: | :--- |
| `a?.m(arg())` | 无括号，同链传播 | **不求值**（短路跳过） | `m` 返回非 `void` 的 `R` 时，结果为 `?R`（若 `R` 已是可空类型则保持不变）；`m` 返回 `void` 时，结果为 `void` |
| `(a?.m)(arg())` | **是**（括号终止短路） | 不合法（编译期报类型错误） | 括号内 `a?.m` 独立产出可空结果 `?Fn`（若 `m` 是方法而非函数字段则先因方法不可脱离调用取值而报错），外层普通调用 `(arg())` 不能直接作用于 `?Fn`；如需可选调用须显式写作 `(a?.m)?.(arg())` |
| `fn?.(arg())` | 无括号 | **不求值**（短路跳过） | `fn` 须为可空可调用类型（`?func(...) -> R`、可空匿名闭包，或实现了 [`__call__`](#op-protocol-table) 协议的可空类型 `?F`，接收者地点可变性遵循下方可选链规则）；返回非 `void` 的 `R` 时结果为 `?R`（若 `R` 已是可空类型则保持不变）；返回 `void` 时结果为 `void` |
| `a?.[idx()]` | 无括号 | **不求值**（短路跳过） | `a` 须为支持下标访问的可空类型；元素类型为 `R` 时结果为 `?R`（若 `R` 已是可空类型则保持不变） |
| `a?.b.c(arg())` | 无括号，同链传播 | **不求值**（`a == null` 时整链短路跳过） | `b` 须为非空类型；`c` 返回 `R` 时整链结果为 `?R`（若 `R` 已是可空类型则保持不变），返回 `void` 时整链结果为 `void` |

- **结果类型扁平化与 `void` 边界**：
  - **结果类型映射**：无论一条连续可选链包含多少个 `?.`，整条链的结果类型由最终步的原始结果类型按如下映射决定（其中 `U` 为非可空非 `void` 类型；若最终步原始结果本身已是可空类型，则不再额外包装一层 `?`）：

    | 原始结果类型 | 可选链结果类型 |
    | :--- | :--- |
    | `U` | `?U` |
    | `?U` | `?U` |
    | `??U` | `??U` |
    | `void` | `void` |

  - 若最后一步调用**返回 `void`**（如 `a?.log(msg())`、`fn?.(arg())`），整条链的类型为 `void`，不会生成 [`type-void`](02-types-and-conversions.md#type-void) 禁止的 `?void`，也不会转为 `?tuple[]`。可用于表达式语句、`-> void` 函数中的 `return expr;` 或单表达式箭头体 `lambda(...) => expr`。不得绑定到变量、接入 `orelse` 或追加后缀。

**可选链的地点、解包与原地修改规则**

整条可选链的结果恒为 [`Rvalue`](03-memory-and-ownership.md#place-category)。链内的方法调用与成员访问按解包后目标的地点分类与可变性决定：

| 操作 | 示例与前提 | 判断 |
| :--- | :--- | :--- |
| 给链的结果赋值、传给 `&T` 或取地址 | `a?.b = v;`、`a?.[i] += 1;`、`&a?.b` | 均禁止（整条可选链结果为 `Rvalue`） |
| 通过可空指针自动解引用调用成员或方法 | `p?.mutPos()`、`p?.readX()`、`d?.draw()` | `?*T` / `?*Interface` 解包为 `MutablePlace`（允许 `&self` 与 `&const self`）；`?*const T` / `?*const Interface` 解包为 `ConstPlace`（仅允许 `&const self`） |
| 通过可空切片下标访问元素 | `s?.[i].mutPos()`、`s?.[i].readX()` | `?mut_slice[T]` 下标产出 `MutablePlace`，`?slice[T]` 下标产出 `ConstPlace` |
| 在可变可空值左值上原地调用 `&self` | `p?.mutPos()`、`h.pos?.mutPos()`、`a?.[i].mutPos()` | 接收者为 `MutablePlace` 且未经过 `#[packed]` 字段时允许原地绑定 `&self`；若实参求值或被调方经别名将外围槽位重置为 `null` 导致借用失效，属未定义行为（UB，见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)） |
| 在只读可空值上调用 `&const self` / 读取成员 / 调用可空函数 | `p?.readX()`、`h.pos?.readX()`、`h.onClick?.(arg)` | `MutablePlace`、`ConstPlace` 与 `Rvalue` 均允许（未经过 `#[packed]` 字段时直接零拷贝绑定 `&const self`；经过 `#[packed]` 字段的内联成员禁止直接原地调用 `&const self` 方法，须按 [`layout-packed`](09-layout-and-ffi.md#layout-packed) 先显式按值拷贝到对齐局部临时后再调用） |
| 在可空值上调用按值消费型 `self` 方法 | `opt?.consume()` | 可拷贝类型按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 拷贝内层值传参；不可隐式拷贝的 RAII 类型仅允许接收者为 `Rvalue` 或显式 `move(opt)`（禁止从持久左值静默移空内层对象） |

```ink
struct Point {
    public var x: f32;
    public var y: f32;
    public func mutPos(&self) -> void { self.x = 10.0; }
    public func readX(&const self) -> f32 { return self.x; }
}

class Holder {
    public var pos: ?Point = null;
    public var raw: ?*Point = null;
    public var onClick: ?func() -> void = null;
}

func optionalChainDemo(h: &Holder) -> void {
    var p: ?Point = Point(x = 1.0, y = 2.0);
    p?.mutPos();                                     // OK: MutablePlace 零拷贝原地修改
    _ = p?.readX();                                  // OK: 零拷贝只读绑定

    h.pos?.mutPos();                                 // OK: 可变字段内联解包原地调用 &self
    _ = h.pos?.readX();                              // OK: 只读调用
    h.raw?.mutPos();                                 // OK: ?*Point 单层自动解引用调用
    h.onClick?.();                                   // OK: 判空后直接借用调用可空函数值
    // p?.x = 3.0;                                   // Error: 整条可选链结果为 Rvalue，禁止赋值
}
```

### op-builtin-eq-string

**`string` 内建运算、结构化 `toString` 拼接脱糖与内置类型默认 `==` / `!=` 语义** `[DONE]`

文本格式化采用与运算符重载一致的**结构化方法协议**（无需名义 `interface`；如用户业务需要运行期多态字符串化，可自行定义普通运行期接口 `interface IToString { func toString(&const self) -> string; }`）：

- **结构化 `toString` 协议契约与 `std.core` 内置扩展**：
  - 任意类型 `T` 只要在主定义、继承的 `class` 成员或当前作用域可见（含隐式 Prelude）的纯 `extend T` 中提供可访问的实例方法 `func toString(&const self) -> string`（无必选实参，允许省略带默认值的形参；在 `class` 体系中可正常虚分派与 `#[override]`），即满足 `string + rhs` / `string += rhs` 拼接协议；
  - **`std.core` 内置类型实现与确定性格式契约（运行期与 `comptime` 严格一致）**：`std.core` 通过随隐式 Prelude 自动导入的纯方法扩展（见 [`extend-methods`](06-oop-and-interfaces.md#extend-methods)），为以下内置类型提供全局一致的 `public func toString(&const self) -> string`（其余内置复合类型——包括 `?T`、`*T`、`*const T`、`*Interface`、`array`、`slice` / `mut_slice`、`tuple`、`func(...) -> R` 及 `IsComptimeOnly` 纯编译期类型——**不**默认提供 `toString`；非接口引用 `&T` / `&const T` 在表达式中透明视作底层类型 `T` 的地点，按 `T` 解析 `toString`）：
    1. **全部内置整型**（`i8`–`i64`、`u8`–`u64`、`isize`、`usize`）：规范十进制 ASCII 表示（`0` 为 `"0"`，负数带前导 `'-'`，无前导零、无正号 `'+'` 与分隔符，如 `-42` → `"-42"`、`255` → `"255"`）；
    2. **内置浮点**（`f32`、`f64`）：与区域设置（Locale）无关的确定性 IEEE 754 规范文本表示（`NaN` → `"NaN"`、`+Inf` → `"inf"`、`-Inf` → `"-inf"`，保留 `-0.0` 负号，有限值采用最短可无损往返十进制表示，运行期与 `comptime` 输出严格一致）；
    3. **`bool`**：`true` → `"true"`、`false` → `"false"`；
    4. **`char`**：该单个 Unicode 标量值的合法 UTF-8 字符串；
    5. **`string`**：返回自身拷贝（静态 `.rodata` 字面量串零堆分配，堆串经 `__copy__` 深拷贝）。
- **`string` 内建 / `std.core` 核心运算**：
  - **`==` / `!=`**：按 **UTF-8 字节内容值相等**比较；
  - **`<` / `<=` / `>` / `>=`**：按 UTF-8 / Unicode 码点字典序比较；
  - **`+` / `+=`（字符串拼接与 `toString` 单向脱糖）**：
    - **仅限左操作数为 `string`（严格单向，不引入隐式转换）**：当且仅当左侧 `lhs` 静态类型（展开透明 `using` 别名后）为 `string` 时触发本规则；内置标量 `+` **不**接受右侧 `string`（例如 `i + "_ITEM"` 报类型错误，须显式写作 `i.toString() + "_ITEM"` 或 `"" + i + "_ITEM"`）；本规则专属 `string` 的 `+` / `+=` 运算，**不**在 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 白名单中新增 `T → string` 隐式转换（向期望 `string` 的变量、形参或返回值传入 `i32` 仍直接报类型错误），且禁止通过 `extend string` 定义 `__add__` / `__iadd__` 覆写或劫持内建 `string` 拼接语义；
    - **`string + string` 直连快路径**：当 `rhs` 静态类型为 `string` 时直接执行内建字符串拼接，不调用 `toString()`；
    - **`string + rhs`（`rhs` 非 `string`）结构化脱糖**：不对 `rhs` 下推 `string` 期望类型——若 `rhs` 为未定型数字表达式（如 `"ITEM_" + 1`、`"ITEM_" + (1 + 2)`、`"PI=" + 3.14`），先在该位置按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型落地（`comptime_int` → `i64` 且校验 `[i64.MIN, i64.MAX]` 范围，`comptime_float` → `f64`；孤立 `null` 与 `void` 表达式直接报编译错误）；随后按常规成员方法决议检查 `rhs.toString()` 是否存在唯一可见候选且返回 `string`（接收者绑定遵循 [`call-param-const-ref`](04-calls-and-lifecycle.md#call-param-const-ref) 与 [`layout-packed`](09-layout-and-ffi.md#layout-packed)；泛型模板内遵循 [`gen-two-phase`](07-generics.md#gen-two-phase) 于实例化点检查），脱糖为 `lhs` 与 `rhs.toString()` 的内建字符串拼接；结果类型为 `string`、地点分类为 `Rvalue`；
    - **`+=` 复合赋值**：`string` 内容不可变，对 `MutablePlace` 或自定义下标 `string` 目标执行 `s += rhs` 时按 [`op-compound-assign`](#op-compound-assign) 单次求值左值位置与右值，按上述规则完成拼接后按 [`mem-raii-assign`](03-memory-and-ownership.md#mem-raii-assign) 析构旧串并写回同一槽位；
    - **统一左结合**：遵循 [`op-protocol-table`](#op-protocol-table) 的左结合规则，`"ITEM_" + 1 + 2` 分组为 `("ITEM_" + 1) + 2`（求值为 `"ITEM_12"`），需先执行数值加法时显式加括号写作 `"ITEM_" + (1 + 2)`（求值为 `"ITEM_3"`）；
    - **运行期与 `comptime` 一致性**：运行期分配新 RAII 堆拥有 `string`（离开作用域时经 `__deinit__` 确定性释放）；`comptime` 期由 `ComptimeEvaluator` 统一求值（含 `std.core` 及用户自定义 `toString()`），拼接结果可直接按 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 物化为单个 `.rodata` 静态串，原生支撑 `$#("async_" + m.name)`、`$#("ITEM_" + i)` 等编译期名称构造；
  - **禁止直接整数下标 `s[i]`**：为避免字节下标与 Unicode 标量值混淆，禁止对 `string` 直接使用 `s[i]`；按字节访问使用 `s.bytes()[i]`（返回 `u8`，O(1)），按标量值遍历使用 `for (ch in s.chars())`，零拷贝切片视图使用 `s.bytes()` / `s.subslice(...) -> slice[u8]`（非拥有视图，不延长源 `string` 寿命，源串销毁或覆写后继续读写属 UB，见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）。
- **内置类型默认 `==` / `!=` 覆盖清单**：
  - **默认内建支持 `==` / `!=`**（`!=` 恒为 `==` 的逻辑非，浮点 `NaN` 遵循 [`arith-float`](02-types-and-conversions.md#arith-float)）：
    1. 全部基础标量（整型、浮点、`bool`、`char`）与 `string`（按 UTF-8 内容）；
    2. 全部 `enum`（纯标量判别值相等）；
    3. 原生指针（单槽 `*T` / `*const T` 与双槽 `*Interface` / `*const Interface`）以及非 Ink `#[abi(...)]` 单槽裸函数指针（均按底层数据/代码地址相等比较，双槽 `*Interface` 仅比较 `data_ptr`，不要求 `vtable_ptr` 同一，确保 `UniquePtr[Interface]` 等泛型指针容器与具体指针完全对称；跨指针类型比较底层地址可使用 `ptrAddr(p) == ptrAddr(q)`）；
    4. `?T`：任意 `?T` 恒支持 `x == null` / `x != null`（[`op-nullable-ops`](#op-nullable-ops)）；当底层 `T` 支持 `==` 时，自动支持 `?T == ?T`（含 `?*Interface == ?*Interface`；双 `null` 为 `true`，单 `null` 为 `false`，双非空比较内层值）；
    5. `tuple[T1, ...]`、`array[T, N]`、`slice[T]` / `mut_slice[T]`：当元素类型均支持 `==` 时自动支持逐元素结构相等（切片同时要求长度相等）；
    6. 编译期一等 `type` 值、内置元枚举（`CodeKind`、`MetaTarget`、`AttrRetention`、`DecoratorMode`、`TypeKind`），以及运行期反射句柄 `RuntimeTypeInfo`（按规范类型同一性比较，见 [`reflect-runtime`](08-comptime-and-metaprog.md#reflect-runtime)）。
  - **默认不提供 `==` / `!=`**：
    - `struct` 与 `class`（按需显式实现 `__eq__` 或通过 `@decorator` 派生，避免大对象意外触发隐式全字段比较；如需比较对象存储地址，使用 `&a == &b` 或比较原生指针）；
    - `union`（无运行期判别位，禁止默认按位盲比）；
    - 引用型存在类型 `&Interface` / `&const Interface` 与默认 Ink ABI `func(...) -> R` 双槽胖指针（可空形态 `?func(...)` 仍支持 `== null` / `!= null`，比较存在类型引用的底层对象地址可使用 `&a == &b` 或 `ptrAddr(&a) == ptrAddr(&b)`；非接口引用 `&T` / `&const T` 在表达式中透明视作底层类型 `T` 的地点，其 `==` / `!=` 与顺序比较均按底层类型 `T` 解析）。
- **内置类型默认顺序比较 `<` / `<=` / `>` / `>=` 覆盖清单**：
  - 仅内置整型、浮点（`NaN` 遵循 [`arith-float`](02-types-and-conversions.md#arith-float) 一律返回 `false`）、`char`（按 Unicode 码点）、`string`（按 UTF-8 / 码点字典序）以及同类型单槽原生指针 `*T` / `*const T` 默认支持 `<` / `<=` / `>` / `>=`；
  - `bool`、`enum`、`tuple`、`array`、`slice`、`mut_slice`、`?T`、`*Interface`、`struct`、`class`、`union` 与函数值均**不**默认提供顺序比较（用户自定义类型按需实现 `__lt__`–`__ge__`）。

```ink
struct ItemId {
    public const code: i32;
    public func toString(&const self) -> string {
        return "ID#" + self.code;             // OK: string + i32 经结构化 toString 脱糖
    }
}

func stringConcatDemo(i: i32, opt: ?i32) -> string {
    var s: string = "ITEM_" + i;              // OK: 脱糖为 "ITEM_" + i.toString()
    s += "_";                                 // OK: string + string 直连快路径
    s += ItemId(code = i);                    // OK: 自定义 struct 提供 toString()
    const a: string = "ITEM_" + 1 + 2;        // OK: 左结合 -> ("ITEM_" + 1) + 2 == "ITEM_12"
    const b: string = "ITEM_" + (1 + 2);      // OK: 括号内先求 comptime_int(3)，落地 i64 -> "ITEM_3"
    // const bad1: string = i + "_ITEM";      // Error: 仅单向支持 string + rhs，内置整型 + 不接受 string
    // const bad2: string = "OPT_" + opt;     // Error: ?i32 未默认提供 toString
    // const bad3: string = i;                // Error: conv-implicit 禁止 i32 隐式转换为 string
    _ = (a, b, opt);
    return s;
}
```

### op-indexing-slicing

**数组 / 切片 / 元组下标、越界陷阱与 `Range` 6 族切片语义** `[DONE]`

针对编译器内置序列与元组类型（`array[T, N]`、`slice[T]`、`mut_slice[T]`、`tuple[T0, ...]`），单元素下标与 `Range` 6 族切片（对应 [`type-builtin-range`](02-types-and-conversions.md#type-builtin-range)）遵循以下确定性规则：

- **元组编译期下标（`t[idx]` / `t?.[idx]`）**：
  - **下标必须为编译期 `usize` 常量表达式**：未定型整数表达式（如 `t[0]`、`t[1 + 1]`）自动定型为 `usize`；支持任意编译期求值为 `usize` 的常量或 `comptime for` 迭代变量（如 `t[i]`），禁止运行期变量下标；要求严格满足 `idx < tupleLen`，负值或越界一律直接报**编译错误**；
  - **结果类型与地点分类**：第 `idx` 项的元素类型静态确定为 `T_idx`（异构元组不同下标返回各自具体类型）；`MutablePlace` 元组产出 `MutablePlace`（允许原地赋值 `t[0] = v;`），`ConstPlace` 元组产出 `ConstPlace`，`Rvalue` 元组产出 `Rvalue`；沿 `#[packed]` 宿主继承未对齐左值状态（见 [`layout-packed`](09-layout-and-ffi.md#layout-packed)）；可空元组支持可选下标 `t?.[idx]` 与嵌套链式访问 `t[0][1]` / `t?.[0][1]`（见 [`op-optional-chain`](#op-optional-chain)）；元组不支持 `Range` 切片。

- **单元素下标（`seq[idx]`）**：
  - **下标类型严格仅限 `usize`**：禁止隐式将有符号整型或其他宽度无符号整型用作下标（未定型整数表达式如 `arr[0]`、`arr[1 + 2]` 经 [`conv-implicit-literal`](02-types-and-conversions.md#conv-implicit-literal) 自动定型为 `usize`，负值或超界表达式如 `arr[-1]`、`arr[1 - 2]` 在编译期直接报范围错误）；
  - **地点分类**：`MutablePlace` 的 `array[T, N]` 与 `mut_slice[T]` 下标产出 `MutablePlace`，`ConstPlace` 的 `array[T, N]` 与 `slice[T]` 下标产出 `ConstPlace`，**`Rvalue` 的 `array[T, N]` 下标（如 `[1, 2, 3][0]`、`makeArr()[i]`）产出 `Rvalue`**（见 [`place-category`](03-memory-and-ownership.md#place-category)）；
  - **确定性越界检查**：运行期校验 `idx < len`，越界触发**确定性运行期陷阱**（底层映射见 [`arch-sema-target`](architecture.md#arch-sema-target)）；显式 `comptime` 求值上下文下越界报**编译错误**；普通运行期表达式中的常量越界下标遵循 [`arith-comptime-vs-fold`](02-types-and-conversions.md#arith-comptime-vs-fold) 的 as-if 原则（允许发静态告警，保留运行期陷阱，不得阻断静态不可达分支）。需要绕过边界检查时，可显式调用 `std.core` 的 `getUnchecked(i)` 方法或通过原生指针 `*T` 访问（越界访问属 UB，见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）。
- **`Range` 6 族切片（`seq[range]`）**：
  - **范围端点类型**：6 种 `Range` 形态（`Range[usize]`、`RangeInclusive[usize]`、`RangeFrom[usize]`、`RangeTo[usize]`、`RangeToInclusive[usize]`、`RangeFull`）的端点类型必须为 `usize`（对直接位于下标内的 `RangeExpr` 如 `arr[1..3]`、`arr[0..(1 + 2)]`，下标上下文按 [`type-builtin-range`](02-types-and-conversions.md#type-builtin-range) 下推期望端点 `usize` 自动定型；若先将 `1..3` 提取为无类型标注局部变量 `const range = 1..3;`，该绑定已按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 落地为 `Range[i64]`，直接用于 `arr[range]` 报类型不匹配错误，须显式标注 `const range: Range[usize] = 1..3;`）；
  - **结果类型随容器可变性决定**：
    - `MutablePlace` 的 `array[T, N]`（排除 `#[packed]` 字段及其内联嵌套成员，见 [`layout-packed`](09-layout-and-ffi.md#layout-packed)）以及 `mut_slice[T]` 切片 → 产出 **`mut_slice[T]`**（可按 [`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr) 无缝隐式退化为只读 `slice[T]`）；
    - `ConstPlace` 或 `Rvalue` 的 `array[T, N]`（排除 `#[packed]` 字段及其内联嵌套成员）以及 `slice[T]` 切片 → 产出只读 **`slice[T]`**（对临时右值数组切片不延长临时数组寿命，跨语句访问属悬垂 UB，见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）；
  - **6 族范围边界条件与越界陷阱**（设原容器长度为 `L`）：
    - `a..b`：要求 `a <= b && b <= L`（`a == b == L` 合法，产出空切片）；
    - `a..=b`：要求 `a <= b && b < L`（直接以 `b < L` 判定，避免 `b == usize.MAX` 时 `b + 1` 溢出）；
    - `a..`：等价于 `a..L`，要求 `a <= L`；
    - `..b`：等价于 `0..b`，要求 `b <= L`；
    - `..=b`：等价于 `0..=b`，要求 `b < L`；
    - `..`：等价于 `0..L`，恒合法；
    - 违反任一条件（含 `a > b` 倒置范围）在运行期触发**确定性运行期陷阱**，`comptime` 求值下直接报**编译错误**。

### op-collection-literal

**集合字面量、结构化 Builder 构造协议、重复数组 `[v; N]` 与展开合并语义** `[DONE]`

对应 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf) `CollectionLiteral` 的全部 6 种形态（空列表 `[]`、空字典 `[:]`、重复序列 `[v; N]`、明确列表 `[e1, ...]`、明确字典 `["k": v, ...]`、纯展开 `[s1..., s2...]`），采用**内置数组/切片优先 + 结构化 Builder 协议统一脱糖**的确定性规则：

#### 1. 结构化集合字面量 Builder 协议

为同时支持可变集合、不可变集合（构造后冻结）以及运行期变长展开 `...`，集合字面量脱糖采用与运算符重载一致的**结构化双下划线保留协议方法**（方法名 `__*__` 为全局保留协议名，见 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context)，无需名义 `interface`；脱糖管线见 [`arch-sema-core-items`](architecture.md#arch-sema-core-items)）：

- **列表字面量协议**：目标类型 `T`（及其对应的构造器类型 `B`）提供以下可访问方法（支持主定义或当前作用域可见的 `extend`）：
  - 在目标类型 `T` 上：`static func __list_builder__(capacity: usize) -> B`；
  - 在构造器类型 `B` 上：`func __list_push__(&self, value: Elem) -> void` 与 `func __list_finish__(&self) -> T`（元素类型 `Elem` 直接由唯一匹配 `__list_push__` 的 `value` 形参类型确定，要求 `__list_finish__` 返回目标类型 `T`）。
- **字典字面量协议**：目标类型 `T`（及其对应的构造器类型 `B`）提供以下可访问方法：
  - 在目标类型 `T` 上：`static func __map_builder__(capacity: usize) -> B`；
  - 在构造器类型 `B` 上：`func __map_insert__(&self, key: K, value: V) -> void` 与 `func __map_finish__(&self) -> T`（键值类型 `K`、`V` 直接由唯一匹配 `__map_insert__` 的 `key`、`value` 形参类型确定，要求 `__map_finish__` 返回目标类型 `T`）。
- **实现与签名契约**：
  - `struct` 与 `class`（**包括非 `#[final]` 的普通可继承 `class`**）均统一以 `&self` 兑现 `__list_push__` / `__list_finish__` / `__map_insert__` / `__map_finish__`；
  - **可变容器复用自身**：可变集合（如标准库 `List[T]`、`Set[T]`、`Map[K, V]`）可直接令 `B = Self`，在 `__*_finish__(&self)` 中经 `std.core.swap` 换出所有权返回（零多余堆拷贝）；
  - **不可变容器独立 Builder**：不可变集合令 `__*_builder__` 返回独立的可变轻量 `struct` Builder，在 `__*_finish__` 中完成冻结并返回不可变目标集合；
  - **泛型与目标边界**：上述协议仅在上下文提供**具体目标类型**（或在泛型模板实例化点代入具体类型 `C` 后）激活；不对含未定模板参数的泛型期望类型（如未显式指定 `T` 的 `List[T]`）反向反推协议实现。

#### 2. 上下文期望类型分派与空字面量规则

设上下文期望类型经 [`type-alias-using`](02-types-and-conversions.md#type-alias-using) 透明展开后为 `E`：若 `E` 为单层可空 `?U`（`U` 非 `void` 且非再次可空的 `??W`，遵循 [`conv-implicit-nullable`](02-types-and-conversions.md#conv-implicit-nullable) 仅自动包装一层，不解包多层 `??W`），先按目标类型 `U` 构造集合再自动包装一层为 `?U`；否则目标类型即 `T = E`。

- **内置优先**：当目标类型 `T` 为编译器内置 `array[ElemT, N]`、`slice[ElemT]` 或 `mut_slice[ElemT]` 时，恒走内置规则。
- **空集合字面量 `[]` 与 `[:]`**：
  - **无上下文期望类型**：**直接报编译错误**。对于 `[]` 无法推导元素类型 `T`；对于 `[:]`，**即使语法上对应字典形态且默认容器指向标准库 `Map`，仍因缺少任何键值样本、无法推导泛型参数 `K` 与 `V` 而报编译错误**（例如 `var a = [];` 与 `var m = [:];` 均非法）；
  - **有上下文期望类型 `T`**：
    - `[]`：`T` 为 `array[ElemT, 0]` 时产出空数组（`N != 0` 报长度不匹配）；`T` 为 `slice[ElemT]` 或 `mut_slice[ElemT]` 时直接产出规范空切片 `{null, 0}`（见 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)）；`T` 满足列表字面量协议时脱糖为 `var __b = T.__list_builder__(0); __b.__list_finish__()`；其余类型报类型错误；
    - `[:]`：`T` 满足字典字面量协议（如 `Map[K, V]` 或自定义字典）时脱糖为 `var __b = T.__map_builder__(0); __b.__map_finish__()`；其余类型（含 `array` / `slice`）报类型错误。

#### 3. 重复序列字面量 `[v; N]`

- `N` 必须为编译期 `usize` 常量；无论 `N` 是否为 `0`，**`v` 均严格求值一次**（即使 `N == 0` 仍求值一次以保留副作用并丢弃结果；`N > 0` 时按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 拷贝复用 `N` 次）。
- **目标分派**：
  - **无上下文期望类型**：按 `v` 的定型结果 `T`（未定型数字表达式按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型）产出 `array[T, N]`；
  - **期望 `array[ElemT, M]`**：要求 `N == M`（不等报长度不匹配），`v` 按 `ElemT` 双向检查（允许触发 [`conv-implicit`](02-types-and-conversions.md#conv-implicit)）并产出 `array[ElemT, N]`；
  - **期望 `slice[ElemT]`**：先按 `array[ElemT, N]` 构造，再按 [`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr) 转为 `slice[ElemT]`（运行期临时数组寿命止于当前完整语句结束，`comptime const` 下按 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 提升至 `.rodata`；`mut_slice[ElemT]` 禁止接收非空临时数组）；
  - **期望满足列表字面量协议的目标类型 `T`**：取构造器类型 `B` 与 `__list_push__` 元素类型 `Elem`；`v` 按 `Elem` 双向检查（允许触发 `conv-implicit`）；脱糖为 `var __b = T.__list_builder__(N);` → 求值一次 `const __v: Elem = v;`（即使 `N == 0` 仍求值一次以保留副作用并丢弃结果）→ 循环 `N` 次调用 `__b.__list_push__(__v);` → `__b.__list_finish__()`。

#### 4. 列表形态、字典形态与展开合并（`...`）

- **内置数组 / 只读切片路径**（无期望类型的明确列表形态与数组纯展开，或期望类型为 `array[ElemT, N]` / `slice[ElemT]` 的列表 / 纯展开形态）：
  - 允许普通元素 `e` 与展开项 `s...` 任意交错出现；每个普通元素贡献编译期长度 `1`，每个展开项要求为定长 `array[U, N_i]`（贡献长度 `N_i`）或编译期值参数包 / 模板值参数包展开（贡献长度 `packLen(...)`，见 [`gen-packs-and-value-params`](07-generics.md#gen-packs-and-value-params)；禁止在内置定长数组 / 切片字面量中展开编译期长度未知的 `slice[T]`、`mut_slice[T]` 或运行期可迭代容器）；
  - 总长度按编译期 `usize` 精确求和为 **`N = M + sum(N_i)`**（`M` 为普通元素个数），加法溢出或与期望 `array[ElemT, ExpectedN]` 长度不等时直接报编译错误（见 [`arith-comptime-vs-fold`](02-types-and-conversions.md#arith-comptime-vs-fold)）；
  - 全部元素统一至同一元素类型 `ElemT`：有期望类型时每项按 `ElemT` 双向检查（允许触发 [`conv-implicit`](02-types-and-conversions.md#conv-implicit)）；无期望类型时所有具体元素类型须一致，未定型数字表达式按该唯一具体数值类型定型并做范围校验（全为未定型数字表达式时按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型）；若总长度为 `0` 且包含至少一个带具体元素类型的 `array[T, 0]` 展开则产出 `array[T, 0]`，若全部为 `0` 长度参数包且无期望类型则与 `[]` 同样报无法推导元素类型错误；
  - 按源码从左到右顺序依次求值各普通元素与展开项并拷贝拼接至结果数组（`array[T, 0]` 展开表达式的副作用仍按序执行一次）；期望类型为 `slice[ElemT]` 时再按 [`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr) 转换为只读切片（`comptime const` 下按 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 提升至 `.rodata`；期望类型为 `mut_slice[ElemT]` 时禁止接收非空列表 / 展开字面量，仅允许上文 `[]` 规范空切片）。
- **自定义列表协议路径**（期望类型 `T` 满足列表字面量协议的列表 / 纯展开形态）：
  - 取 `T.__list_builder__` 产出的构造器类型 `B` 与 `__list_push__` 元素类型 `Elem`；
  - **静态容量下界 `cap: usize`**：对全部普通元素（各贡献 `1`）、定长 `array[U, N_i]` 展开（贡献 `N_i`）与参数包展开（贡献 `packLen(...)`）的编译期长度精确求和（其余运行期变长可迭代展开贡献 `0`；静态和溢出 `usize` 直接报编译错误）；
  - **脱糖与求值序**：
    1. `var __b = T.__list_builder__(cap);`
    2. 按源码从左到右顺序依次处理每一项（每项严格求值一次）：
       - 普通元素 `e`：按 `Elem` 双向检查（允许触发 `conv-implicit`），调用 `__b.__list_push__(e);`；
       - 编译期参数包展开：按包序展开为 0 到多个普通元素，逐项按 `Elem` 检查并调用 `__list_push__`；
       - 其他展开项 `s...`：要求 `s` 满足 [`iter-for-in`](#iter-for-in) 的按值迭代协议（`__iter__` / `__next__`），且其元素类型 `U` 精确等于 `Elem` 或可经 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 转为 `Elem`；脱糖为 `for (__item in s) { __b.__list_push__(move(__item)); }`；
    3. 返回 `__b.__list_finish__()`，整体类型为 `T`，地点分类恒为 `Rvalue`。
- **字典形态与自定义字典协议路径**（明确字典 `["k": v, ...]` 或字典纯展开 `[m1..., m2...]`）：
  - **无上下文期望类型**：默认绑定上层标准库 `Map[K, V]`（经 [`type-stdlib-bridge`](02-types-and-conversions.md#type-stdlib-bridge) 桥接语言项锚定，不受局部同名 `Map` 遮蔽影响）。从全部普通键值对 `k: v` 与全部展开项（须满足按值迭代协议且迭代元素类型为 2 元组 `tuple[K_i, V_i]` 的容器，或元素为 2 元组的编译期参数包）中**分别独立推导 `K` 与 `V`**（各自要求所有具体类型一致，未定型数字表达式按该唯一具体数值类型定型并校验范围，全为未定型数字表达式时按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型），随后统一按 `Map[K, V]` 的字典字面量协议脱糖；
  - **有上下文期望类型 `T`**：要求 `T` 满足字典字面量协议，取构造器类型 `B` 与 `__map_insert__` 的键值形参类型 `Key`、`Value`；
  - **静态容量下界 `cap: usize`**：普通 `k: v` 各贡献 `1`、定长 `array[tuple[K_i, V_i], N_i]` 展开贡献 `N_i`、参数包展开贡献 `packLen(...)`、其余运行期变长可迭代展开贡献 `0`（静态和溢出 `usize` 报编译错误）；
  - **脱糖与求值序**：
    1. `var __b = T.__map_builder__(cap);`
    2. 按源码从左到右顺序依次处理每一项（每项严格求值一次）：
       - 普通键值对 `k: v`：先对 `k` 按 `Key` 双向检查并求值一次，再对 `v` 按 `Value` 双向检查并求值一次（均允许触发 `conv-implicit`），调用 `__b.__map_insert__(k, v);`；
       - 编译期参数包展开：每项须为 2 元组 `tuple[K_i, V_i]`（`K_i` / `V_i` 分别可转为 `Key` / `Value`），按包序解构并调用 `__map_insert__`；
       - 其他展开项 `m...`：要求 `m` 满足按值迭代协议且其迭代元素类型为 2 元组 **`tuple[K_i, V_i]`**（`K_i` / `V_i` 分别满足 `Key` / `Value`，允许触发 `conv-implicit`）；脱糖为 `for ((__k, __v) in m) { __b.__map_insert__(move(__k), move(__v)); }`；
    3. 返回 `__b.__map_finish__()`，整体类型为 `T`，地点分类恒为 `Rvalue`；
  - **重复键覆盖语义**：按从左到右顺序依次调用 `__map_insert__`，标准库 `Map[K, V]` 及常规字典实现遵守**后出现的重复键覆盖先出现的键**契约。
- **纯展开形态 `[s1..., s2...]` 的列表 / 字典判定规则**：
  - **有上下文期望类型 `T`**：`T` 为 `array` / `slice` 或仅满足列表字面量协议时按列表路径处理；仅满足字典字面量协议时按字典路径处理；若 `T` **同时满足列表与字典字面量协议**，纯展开形式因语法无列表/字典区分标记直接报协议歧义错误；
  - **无上下文期望类型**：
    1. 若全部展开项均为定长 `array[U, N_i]` 或编译期参数包展开，且不含满足字典字面量协议的类型 → 按**内置定长数组展开合并**推导为 `array[T, N]`（故 `array[tuple[string, i32], 2]` 合并结果仍为 `array`，不误判为 `Map`）；
    2. 否则，若至少一项为同时满足字典字面量协议与按值迭代协议（元素类型为 `tuple[K_i, V_i]`）的字典类型，且其余全部展开项均满足按值迭代协议（元素类型为 `tuple[K_j, V_j]`）或为 2 元组参数包 → 按**字典展开合并**默认绑定标准库 `Map[K, V]`；
    3. 其余组合（例如无期望类型时直接展开运行期变长 `slice` / `List`，或混排非 2 元组数组与字典）直接报编译错误（需构造 `List` 等动态容器时须提供上下文期望类型）。

#### 5. 编译期求值与跨期物化边界

- 协议脱糖产物为常规静态/实例方法调用与 `for-in` 循环：在运行期表达式中构造动态堆容器（如 `Map[K, V]`、`List[T]`）于运行期执行初始化；在 `comptime` 上下文（如 `comptime const`）中，若目标类型及其 Builder 协议方法满足编译期求值且最终结果满足 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)（如纯值静态查找表 `struct`），可在编译期完成构造并物化至 `.rodata`（动态堆分配容器如 `List[T]`、`Map[K, V]` 允许在编译期求值过程内临时构造并确定性析构，但受 `ct-materialize` 禁止直接物化到运行期；常量段合并优化见 [`arch-sema-core-items`](architecture.md#arch-sema-core-items)）。

```ink
// 1. 可变集合复用自身作为 Builder（结构化协议，不限制 class 是否 #[final]）
template[T: type]
public class MyList {
    public static func __list_builder__(capacity: usize) -> MyList[T] { return MyList[T].withCapacity(capacity); }
    public func __list_push__(&self, value: T) -> void { self.push(move(value)); }
    public func __list_finish__(&self) -> MyList[T] {
        var out = MyList[T].withCapacity(0);
        std.core.swap(self, out);
        return out;
    }
}

// 2. 不可变集合通过独立轻量 struct Builder 在 __list_finish__ 时换出缓冲并冻结
template[T: type]
public struct FrozenListBuilder {
    var buf: MyList[T];

    public func __list_push__(&self, value: T) -> void { self.buf.push(move(value)); }
    public func __list_finish__(&self) -> FrozenList[T] {
        var owned = MyList[T].withCapacity(0);
        std.core.swap(self.buf, owned);
        return FrozenList[T].freeze(move(owned));
    }
}

template[T: type]
public struct FrozenList {
    public static func __list_builder__(capacity: usize) -> FrozenListBuilder[T] {
        return FrozenListBuilder[T](buf = MyList[T].withCapacity(capacity));
    }
}

func literalDemo(xs: slice[i32], extra: Map[string, i32]) -> void {
    const a: MyList[i32] = [1, xs..., 4];             // OK: 经结构化列表协议脱糖，零中间堆中转
    const b: FrozenList[i32] = [10, 20];              // OK: 经 FrozenListBuilder 构造并冻结
    const m1 = ["a": 1, "b": 2];                      // OK: 无期望类型默认推导为 Map[string, i64]
    const m2: Map[string, i32] = [:];                 // OK: 有期望类型，调用 __map_builder__(0) + __map_finish__()
    const m3 = ["a": 1, extra...];                    // OK: 未定型 1 按 extra 的 i32 定型，默认绑定 Map[string, i32]
    // var bad1 = [];                                 // Error: 无上下文期望类型，无法推导元素类型 T
    // var bad2 = [:];                                // Error: 即使默认容器为 Map，仍无法推导 K 与 V
    _ = (a, b, m1, m2, m3);
}
```

### op-type-test-is

**类型测试运算符 `is` / `!is`（运行期与编译期双模语义）** `[DONE]`

`expr is TargetType`（`!is` 恒为其逻辑非）结果恒为 `bool`，按左侧操作数静态类型分流：

- **运行期值 `expr is TargetType`**：
  - **多态 `class` 引用 / 指针与运行期接口存在类型**：
    1. **多态 `class` 引用（`&Base` / `&const Base`）**：测试所指对象的运行期动态类型是否为派生 `TargetClass` 或运行期 `Interface`（经 `vptr` 查询；非引用按值 `class` 左值的动态类型恒等于静态类型）；
    2. **多态原生指针 `*Base` / `*const Base`**：测试指向对象的动态类型或运行期接口，写作 `p is *Derived` / `p is *const Derived` / `p is *Interface` / `p is *const Interface`（`*const Base` 禁止测试去只读的 `*Derived` / `*Interface`）；
    3. **指针型存在类型 `*Interface` / `*const Interface`**：测试底层 `{data_ptr, vtable_ptr}` 的具体实现类型（涵盖任意主定义实现 `Interface` 的 `struct` / `class` / `enum` / `union`）或子接口 / 跨接口，写作 `p is *ConcreteImpl` / `p is *const ConcreteImpl` / `p is *SubIface` / `p is *OtherIface`（基于各具体类型的封闭静态接口表确定性判定；`*const Interface` 禁止测试去只读的可变指针目标）；
    4. **引用型存在类型 `&Interface` / `&const Interface`**：测试底层 `{data_ptr, vtable_ptr}` 的具体实现类型或子接口 / 跨接口；
    5. **静态可达性**：所有具体或已实例化运行期 `interface` 均天然支持运行期 `is` 测试；若静态可证明必不可能成立（如对 `#[final]` 类测无关类 / 未实现接口），按静态不可达 / 类型错误诊断（见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)）；
  - **可空类型 `?T`**：当 `expr == null` 且 `TargetType` 为非可空类型时恒返回 `false`；非空时对解包后的内层值 `T` 执行类型测试（故对任意 `?T` 均允许 `opt is T`、`optPtr is *Derived`、`optPtr is *const Derived` 或 `optIface is *ConcreteImpl` 作为非空兼动态类型判定；如需向下转型并获得目标类型指针，使用 `dynCast` 或 `checkCast`）。
- **编译期 `type` 值 `T is U`**：
  - 在编译期求值为 `bool`：`T == U` 恒为 `true`（自反性）；`U` 为 `class` 时测试 `T` 是否为 `U` 或其派生类；`U` 为具体或已实例化运行期 `interface` 时测试 `T` 是否为在主定义中实现了 `U` 的复合类型（含沿 `class` 单继承链与 `interface` 继承链传递的实现），或 `T` 本身为 `U` 或其子接口（见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)）；其余情况返回 `false`。
  - 编译期结构化能力约束（如检查类型是否支持 `<`、是否拥有某个方法或成员类型别名等），统一在 `where (...)` 中直接编写可复用的 `comptime func` 谓词配合 `typeInfo(T)` 表达（见 [`gen-two-phase`](07-generics.md#gen-two-phase)）。

---

## 2. 循环控制流与 `for-in` 迭代协议

### iter-for-in

**结构化 `for-in` 迭代脱糖协议与循环绑定类型推导顺序** `[DONE]`

- `for (binding in expr)` 采用与运算符重载一致的**结构化双下划线方法协议**（无需名义 `interface`；按循环头是否声明引用绑定分流至按值迭代或零拷贝引用迭代协议，底层引用迭代器通过可空原生指针 `?*const Item` / `?*Item` 交付元素地址以保持语言禁止 `?&T` / `?&const T`，脱糖管线见 [`arch-sema-core-items`](architecture.md#arch-sema-core-items)）：
  - **按值迭代（`for (x in expr)` / `for (var x in expr)` / `for (const x in expr)` / 元组解构）**：
    - 被迭代对象提供可访问方法 `func __iter__(&const self) -> Iter`（主定义、继承方法或当前作用域可见 / Prelude `extend`）；
    - 迭代器 `Iter` 提供可访问方法 `func __next__(&self) -> ?Item`（迭代元素类型 `Item` 直接由 `__next__` 的返回类型 `?Item` 确定）；
    - 循环开始前先将 `expr` 绑定至跨越整个 `for-in` 生命周期的隐式只读引用槽（`const __src: &const SourceTy = expr;`，对临时右值如 `[1, 2, 3]` 与 `makeArray()` 自动延长寿命至整个循环退出后逆序析构），再调用 `__src.__iter__()` 构造迭代器 `var __it`；每轮调用 `__it.__next__()`：返回 `null` 时正常结束循环，非空时将解包后的右值按移动（对不可隐式拷贝 RAII 类型）或拷贝（[`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy)）绑定至当轮独立的局部循环变量，并于当轮迭代退出时按 [`drop-order`](04-calls-and-lifecycle.md#drop-order) 确定性析构。
  - **只读引用迭代（`for (&const x in expr)` / `for (x: &const T in expr)` / `for (const x: &const T in expr)`）**：
    - 仅允许单绑定名 `BindingName`（禁止元组解构与 `var`）；
    - 被迭代对象提供可访问方法 `func __iter_ref__(&const self) -> RefIter`；
    - 迭代器 `RefIter` 提供可访问方法 `func __next__(&self) -> ?*const Item`；
    - 循环开始前将 `expr` 绑定至跨越整循环的 `const __src: &const SourceTy = expr;`，调用 `__src.__iter_ref__()` 构造 `var __it`；每轮调用 `__it.__next__()` 得到 `?*const Item`：返回 `null` 结束循环，非空时自动解引用绑定为当轮只读引用 `const x: &const Item = *__p;`（零拷贝、不要求 `Item` 可拷贝，天然支持 `array[File, N]` / `slice[File]` / `List[File]` 等不可拷贝 RAII 容器）。
  - **可变引用迭代（`for (&x in expr)` / `for (x: &T in expr)` / `for (const x: &T in expr)`）**：
    - 仅允许单绑定名 `BindingName`（禁止元组解构与 `var`），且要求 `expr` 为 **`MutablePlace`**（或本身为 `mut_slice[T]` 视图值）；
    - 被迭代对象提供可访问方法 `func __iter_mut__(&self) -> MutIter`（对浅可变视图 `mut_slice[T]` 直接由其 `&const self` / `&self` 实现）；
    - 迭代器 `MutIter` 提供可访问方法 `func __next__(&self) -> ?*Item`；
    - 循环开始前绑定可变源引用调用 `__iter_mut__()` 构造 `var __it`；每轮调用 `__it.__next__()` 得到 `?*Item`：返回 `null` 结束循环，非空时自动解引用绑定为当轮可变引用 `const x: &Item = *__p;`（`MutablePlace`，允许直接原地修改 `x` 或调用 `&self` 方法；迭代期间容器发生扩容或释放导致底层缓冲失效属悬垂 UB，见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）。
- **内置类型标准实现**：
  - `array[T, N]`、`slice[T]`、`mut_slice[T]`（通过 `std.core` 随隐式 Prelude 导出的纯 `extend`）以及有下界 `Range` 族（`Range[T]`、`RangeInclusive[T]`、`RangeFrom[T]`）均提供按值迭代协议 `__iter__`（其中数组 / 切片按值迭代要求元素类型 `T` 可隐式拷贝；无下界 `RangeTo[T]` / `RangeToInclusive[T]` / `RangeFull` 不提供 `__iter__`）；
  - `array[T, N]`、`slice[T]` 与 `mut_slice[T]` 对**任意合法元素类型 `T`（含不可隐式拷贝的 RAII 类型）**均由 `std.core` 提供 `__iter_ref__`；`array[T, N]` 与 `mut_slice[T]` 对任意合法元素类型 `T` 均提供 `__iter_mut__`。
- **循环绑定类型标注与迭代源推导顺序（运行期 `for-in` 与 `comptime for` 统一）**：
  - **省略类型标注的循环绑定**（如 `for (i in expr)`、`for ((a, b) in expr)`）：先按无期望类型正向推导 `expr`，从 `__iter__` / `__iter_ref__` / `__iter_mut__` 返回迭代器的 `__next__` 返回类型确定元素类型 `Item`（例如 `for (i in 0..10)` 中 `0..10` 落地为 `Range[i64]`，`i` 推导为 `i64`），再按 `Item` 检查并绑定各循环变量；
  - **显式标注循环绑定类型 `ElemE`**（统一采用外置整体标注 `BindingTarget : ElemE`，含单绑定 `for (i: T in expr)` / `for (var i: T in expr)` / `for (const i: T in expr)` 与元组解构 `for ((a, b): tuple[i32, u8] in expr)` / `for (var (a, rest...): tuple[i32, u8, bool] in expr)`；`TupleBinding` 内部不接受分量级 `: Type` 标注，与 `VarBinding` 保持一致）：
    1. **对内置透明字面量迭代源执行受限期望元素类型下推**：
       - **有下界 `RangeExpr`**（剥离括号后直接为 `a..b`、`a..=b` 或 `a..`）：令 `Target = U`（若 `ElemE` 经透明 `using` 展开后为单层可空 `?U` 且 `U` 非再次可空）或 `Target = ElemE`；若 `Target` 为可迭代内置整型或 `char`（见 [`type-builtin-range`](02-types-and-conversions.md#type-builtin-range)），将 `Target` 下推作为该 `RangeExpr` 的期望端点类型（两端点按 `Target` 定型并执行编译期范围校验；若任一端点已为不同具体数值类型则仍按 [`conv-numeric-explicit`](02-types-and-conversions.md#conv-numeric-explicit) 报编译错误）；
       - **列表 / 重复数组字面量**（剥离括号后直接为 `[]`、`[e1, ...]` 或 `[v; N]`，排除明确字典 `["k": v]` 与 `[:]`）：将 `ElemE` 下推作为元素期望类型按 [`op-collection-literal`](#op-collection-literal) 构造定长 `array[ElemE, N]`（`[]` 构造 `array[ElemE, 0]`，执行 0 轮）；
    2. **其余所有迭代源一律正向推导（不做泛型反推）**：当 `expr` 为局部变量、切片、函数 / 方法调用、自定义可迭代容器或其他一般表达式时，先独立推导 `expr` 的 `Item` 类型，再按 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 校验 `Item → ElemE`（故 `for (p: *const Base in derivedPtrs)`、`for (x: ?i32 in intSlice)` 均合法，而 `const r = 0..10; for (i: i32 in r)` 因 `r` 已落地为 `Range[i64]` 仍报禁止隐式窄化错误）。

```ink
func forInTypingDemo(arr: mut_slice[i32], derivedPtrs: slice[*const Derived]) -> void {
    for (i: i32 in 0..10) { _ = i; }                   // OK: 下推 i32，0..10 定型为 Range[i32]
    for (i: usize in 0..5) { arr[i] = 0; }             // OK: 下推 usize，0..5 定型为 Range[usize]，可直接下标
    for (i: ?i32 in 0..4) { _ = i; }                   // OK: 剥离单层 ? 下推 i32，产出 Range[i32] 后单层包装为 ?i32
    for (i: u8 in 0..=255) { _ = i; }                  // OK: RangeInclusive[u8] 安全遍历至 u8.MAX
    for (x: i32 in [1, 2, 3]) { _ = x; }               // OK: 下推 i32 构造 array[i32, 3]
    for ((a, b): tuple[i32, u8] in [(1, 2), (3, 4)]) { _ = (a, b); } // OK: 下推 tuple[i32, u8]
    for (p: *const Base in derivedPtrs) { _ = p; }     // OK: 非字面量源正向推导 Item = *const Derived，按 conv-implicit 向上转型为 *const Base

    // for (i: u8 in 0..256) {}                        // Error: 256 超出 u8 范围（应写作 0..=255）
    // for (i: i32 in cast[i64](0)..10) {}             // Error: 端点已有具体类型 i64，禁止隐式窄化为 i32
    const r = 0..10;                                   // 无期望类型，于本语句落地为 Range[i64]
    // for (i: i32 in r) {}                            // Error: r 为变量源，正向得 Item = i64，禁止隐式窄化为 i32
    _ = r;
}
```

### flow-for-classic

**普通 `for` 循环执行顺序、循环头作用域、条件省略、`continue` 步进与运行期循环静态发散** `[DONE]`

对应 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf) `ForStmt` / `ForClassicHeader ::= ForClassicInit Expr? ';' SimpleStmtList?`（编译期对称展开见 [`ct-for`](08-comptime-and-metaprog.md#ct-for)），运行期普通 `for` 循环及循环控制流统一遵循以下确定性语义：

- **完整四步执行顺序（`Init -> Cond -> Body -> Step -> Cond`）与 `defer` 交错边界**：
  1. **初始化（`ForClassicInit`，仅执行 1 次）**：建立独立于外层的**循环头作用域**，按源码从左到右执行初始化部分 1 次——为 `VarDecl`（`var` 或 `const`，支持省略类型推导、多绑定项及 `TupleBinding` 解构）时，各绑定项按源码从左到右依次求值初始化并登记入循环头作用域，后项可引用前项（如 `var i = 0, j = i + 1;`）；为 `SimpleStmtList? ';'` 时，按源码从左到右依次执行每条 `SimpleStmt`（空 `;` 无操作）；每项初始化器或每条 `SimpleStmt` 产生的临时右值寿命止于该项 / 该语句结束（见 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)）；
  2. **条件判定（`Expr?`，每轮进入循环体前）**：在循环头作用域求值可选条件表达式 `Expr?`（写出时静态类型必须严格为 `bool`，见 [`op-nullable-ops`](#op-nullable-ops)；省略时恒等价于 `true`）；求值为 `false` 时**立即终止循环（不进入 `Body`，亦不执行 `Step`）**并退出循环头作用域；求值为 `true` 时进入第 3 步；
  3. **循环体执行（`Block`，每轮独立词法块）与跳转退出**：进入本轮独立的循环体词法块作用域顺序执行 `Block` 内语句；退出本轮时按路径与 [`drop-order`](04-calls-and-lifecycle.md#drop-order) 及 [`drop-defer-control`](04-calls-and-lifecycle.md#drop-defer-control)（禁止跨越 `LocalFuncDecl`、`LambdaExpr` 或 `DeferStmt` 边界跳转）联动：
     - **正常落出（Fallthrough）或靶向本循环的 `continue`**（含无标签 `continue;` 及从内层块 / 内层循环执行靶向本循环的带标签 `continue label;`）：先由内向外按 LIFO 执行从退出点直至目标 `for` 当轮 `Block`（含沿途全部内层块与目标 `Block`）的全部已激活 `defer` 与未移出局部变量的 `__deinit__`，**跳过**任何被跳出的内层循环的 `Step`，销毁本轮 `Block` 局部栈槽并退出循环体作用域，随后进入第 4 步执行本循环 `Step`；
     - **靶向本循环的 `break`、靶向外层循环的 `break` / `continue` 或 `return`**：由内向外按 LIFO 执行沿途全部已激活 `defer` 与未移出局部变量的 `__deinit__`（含本轮 `Block` 与退出时的循环头作用域），**跳过本循环 `Step`**，退出循环体作用域与循环头作用域并转至目标位置；
  4. **步进执行（`SimpleStmtList?`，当轮体结束或靶向本循环的 `continue` 之后、下一轮 `Cond` 之前）**：此时本轮循环体 `Block` 已退出且其全部已激活 `defer` 与局部变量 `__deinit__` 已先于步进执行完毕；回到循环头作用域，按源码从左到右依次执行 `SimpleStmtList` 中的每条 `SimpleStmt`（省略时无操作；每条 `SimpleStmt` 产生的临时右值寿命止于该条语句结束），随后无条件跳回第 2 步 `Cond` 开始下一轮判定（降低实现约束见 [`arch-sema-hir-hooks`](architecture.md#arch-sema-hir-hooks)）。
- **循环头作用域、整循环单槽位与初始化边界**：
  - **两层嵌套词法作用域（循环头作用域 ⊃ 每轮 `Block` 作用域）**：
    - 循环头 `VarDecl` 声明的变量仅在 `Init` 后续项、`Cond`、`Step` 与循环体 `Block` 内可见，离开 `ForStmt` 后即销毁，不泄漏至循环外作用域；
    - 循环体 `Block` 是循环头作用域的子作用域，每轮迭代独立进出，**`Cond` 与 `Step` 均不可访问 `Block` 内部声明的任何局部变量**；
    - 遵循 [`basic-scope-shadow`](01-basic-concepts.md#basic-scope-shadow)，`Block` 内允许声明与循环头同名的 `LocalVarDecl`，该内层绑定仅在当轮 `Block` 后续范围内遮蔽循环头绑定，**不影响** `Cond` 与 `Step` 所访问的原循环头变量（编译器可选发出遮蔽告警）。
  - **整循环单一存储槽（无隐式每轮堆提升）**：
    - 与 [`iter-for-in`](#iter-for-in) 每轮按值解包至独立局部绑定不同，经典 `for` 循环头 `VarDecl` 声明的变量在整个循环生命周期内占用**单一存储槽**，其寿命自 `Init` 完成起止于整个 `ForStmt` 退出时（[`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)）；
    - `Block` 内对循环头 `var` 变量的修改直接作用于该槽位，并对当轮 `Step` 与后续轮次可见；循环头非引用 `const` 绑定在整个循环生命周期内不可重赋值；
    - 显式按值捕获 `lambda[i]` 按 [`closure-capture-value`](04-calls-and-lifecycle.md#closure-capture-value) 在当轮构造点拷贝 `i` 的当前值（无隐式引用共享陷阱）；按引用捕获 `lambda[&i]` / `lambda[&const i]` 引用该单一循环头槽位，离开循环后继续调用属悬垂 UB（见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）；
    - 循环头变量在寿命上严格长于循环体 `Block` 内声明的局部变量。
  - **无初值绑定与 `const` 保护**：
    - 循环头允许无初值 `var`（如 `for (var x: i32; ...)`），须在任何可达读取点（含 `Cond`、`Body`、`Step`）前静态证明已完成确定性初始化（[`basic-decl-context`](01-basic-concepts.md#basic-decl-context)）；
    - 循环头或更外层作用域声明的无初值 `const`，**禁止**在可重复执行的循环体 `Block` 或 `Step` 中赋值；`Block` 内部声明的无初值 `const` 因每轮独立进入新块，允许每轮单次确定性初始化。
- **条件省略与运行期循环静态发散（不可落出）规则**：
  - **条件类型与省略**：写出条件表达式 `Cond` 时静态类型必须严格为 `bool`（禁止隐式判空或整型转布尔）；省略条件（如 `for (;;)`、`for (var i = 0; ; i += 1)`）恒等价于 `true`。
  - **静态不可落出（发散）判定**：满足以下任一语法形态的运行期循环，若循环体内**不存在任何可达的、靶向本循环的 `break` 语句**（含无标签 `break;` 与带标签 `break label;`），则编译器判定该循环语句**静态不可落出（发散）**：
    1. 省略条件的经典 `for` 循环：`for (...; ; ...) { ... }`；
    2. 条件直接为布尔字面量 `true`（含括号包裹的 `(true)`）的运行期循环：`for (...; true; ...) { ... }`、`while (true) { ... }` 与 `do { ... } while (true);`（仅识别布尔字面量 `true`，不对一般表达式如 `while (1 == 1)` 或 `while (flag)` 执行常量折叠判定，避免控制流可达性分析与通用常量求值耦合）。
    - **发散效果**：非 `void` 函数与无标注 `lambda`（见 [`type-void`](02-types-and-conversions.md#type-void) 与 [`closure-type-inference`](04-calls-and-lifecycle.md#closure-type-inference)）中，此类循环（以及穷举且全分支发散的 [`flow-switch`](#flow-switch) 与 [`flow-noreturn`](#flow-noreturn) 直接调用）之后无需补充伪 `return`；其后同块语句视为静态不可达（可发告警）。
  - **无副作用无限循环非 UB**：无运行期可观测副作用的无限循环（如 `for (;;) {}`、`while (true) {}`）语义为确定性不终止，**不构成未定义行为（UB）**，优化器不得静默删除或假定其必然终止。

```ink
func classicForOrderDemo() -> i32 {
    var trace: i32 = 0;
    outer: for (var i: i32 = 0, j: i32 = 10; i < 3; i += 1, j -= 1) {
        defer trace += i * 10;             // 每轮离开 Block 时先于步进 (i += 1, j -= 1) 按 LIFO 执行
        if (i == 1) {
            continue;                      // 先执行 defer (此时 i 仍为 1)，再执行步进 (i = 2, j = 8)
        }
        for (var k: i32 = 0; k < 2; k += 1) {
            if (i == 2 && k == 0) {
                continue outer;            // 跳过内层 k += 1，先清理外层 defer (i == 2)，再执行外层步进 (i = 3, j = 7)
            }
            trace += j;
        }
    }
    // _ = i;                              // Error: flow-for-classic（循环头变量 i 不泄漏至循环外）
    return trace;                          // i=0: 10+10+0=20；i=1: +10=30；i=2: +20=50
}

func findFirstPositive(xs: slice[i32]) -> i32 {
    for (var i: usize = 0; ; i += 1) {     // 省略条件且无靶向 break：静态发散，末尾无需伪 return
        if (xs[i] > 0) {
            return xs[i];
        }
    }
}

func waitUntilReady(opt: ?i32) -> i32 {
    if (opt == null) {
        while (true) {                     // 字面量 true 且无靶向 break：静态发散，不计入隐式 void 落出
            if (hasFallback()) {
                return 0;
            }
        }
    }
    return checkCast[i32](opt) + 1;        // OK: 显式 checkCast 解包可空值
}
```

### flow-if-init

**`if` 与 `switch` 前置初始化语句的作用域、求值序与 RAII 析构** `[DONE]`

对应 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf) `InitExprHeader ::= StmtInit? Expr` 与 `StmtInit ::= VarDecl | SimpleStmtList ';'`（同时适用于 `IfStmt` 与 `SwitchStmt`，与 `ForClassicHeader` 的初始化语义严格对称）：

- **执行顺序与临时寿命**：
  1. 进入独立于外层的**分支头词法作用域**，按源码从左到右执行 `StmtInit` 一次（为 `VarDecl` 时逐项求值并登记入分支头作用域，支持省略类型推导、多绑定与 `TupleBinding` 解构；为 `SimpleStmtList ';'` 时按序执行各简单语句）；
  2. 在该分支头作用域内求值条件表达式 `Expr`（`IfStmt` 要求严格为 `bool`）或判别表达式 `Expr`（`SwitchStmt` 按 [`flow-switch`](#flow-switch) 检查）；
  3. 按结果进入对应分支 `Block`（或后续 `elif` / `else` 分支）；
  4. 离开整个 `IfStmt`（含整个 `elif` / `else` 链）或整个 `SwitchStmt`（含通过 `break` / `continue` / `return` 提前退出）时，先按 LIFO 清理当前激活分支 `Block` 的 `defer` 与局部变量，随后按声明逆序销毁分支头作用域中的全部未移出局部拥有绑定（[`drop-order`](04-calls-and-lifecycle.md#drop-order)）。
- **作用域覆盖与遮蔽**：
  - `IfStmt` 的 `StmtInit` 绑定同时在 `then` 块以及后续整个 `elif` / `else` 链中可见，不泄漏至 `IfStmt` 之外；后续 `elif (StmtInit; cond)` 可在自身嵌套分支头作用域内继续引入新绑定并按 [`basic-scope-shadow`](01-basic-concepts.md#basic-scope-shadow) 遮蔽前序分支头同名绑定；
  - `SwitchStmt` 的 `StmtInit` 绑定在判别表达式与全部 `case` / `default` 分支 `Block` 中可见，不泄漏至 `SwitchStmt` 之外；
  - 分支头绑定在寿命上严格长于各分支 `Block` 内的局部变量；无初值 `const` / `var` 绑定与确定性初始化规则同普通局部绑定（[`basic-decl-context`](01-basic-concepts.md#basic-decl-context)）。

```ink
func ifSwitchInitDemo(shape: *const Shape) -> i32 {
    if (const c = dynCast[*const Circle](shape); c != null) {
        return c.radius;                     // c 仅存活于本 if/elif/else 链，不污染外层作用域
    } elif (const r = dynCast[*const Rect](shape); r != null) {
        return r.width;                      // 后续 elif 可独立声明前置绑定
    } else {
        _ = c;                               // OK: 前序 c 在后续 elif/else 链中可见
    }

    switch (const code = readCode(); code) {
        case 0: { return 100; }
        default: { return code; }            // OK: code 在所有分支中可见，退出 switch 时析构
    }
}
```

### flow-switch

**`switch` 编译期常量多路分支、范围匹配、无隐式贯穿与穷举性** `[DONE]`

对应 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf) `SwitchStmt ::= 'switch' '(' InitExprHeader ')' '{' SwitchArm* '}'` 与 `LabeledStmt`（支持 `label: switch (...) { ... }` 及前置初始化语句 [`flow-if-init`](#flow-if-init)；运行期与 `comptime func` / `comptime { ... }` 统一适用）：

- **判别表达式（Scrutinee）单次求值与允许类型**：
  - `switch (expr)` 对 `expr` **严格求值一次**（临时右值寿命止于整个 `switch` 退出，见 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)）；
  - `expr` 经透明 `using` 别名与引用剥离后的静态类型 `T` 仅允许以下 5 类离散类型（未定型整数表达式按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型为 `i64`；禁止浮点 `f32`/`f64`、原生指针、`?T`、`struct`/`class`/`union` 与数组/切片）：
    1. 全部内置整数类型（`i8`–`i64`、`u8`–`u64`、`isize`、`usize`）；
    2. `char`；
    3. `bool`；
    4. 全部纯标量 `enum`；
    5. `string`（按 UTF-8 字节内容精确常量匹配）。
- **`case` 常量项、范围匹配与无重叠约束**：
  - 每个 `SwitchCaseItem` 必须是**编译期常量表达式**（遵循 [`arith-comptime-vs-fold`](02-types-and-conversions.md#arith-comptime-vs-fold)）：
    - **单值常量 `Expr`**：以 `T` 为期望类型做双向检查（允许未定型整数表达式按 `T` 定型并做范围校验，如 `u8` 下的 `case 0, 255:`）；
    - **双端有界范围 `a..b` 与 `a..=b`**（**仅限 `T` 为内置整数类型或 `char`**；禁止 `bool`、`enum`、`string` 使用范围，亦禁止半开/无界范围 `a..`、`..b`、`..=b`、`..`）：两端点以 `T` 双向定型并要求为**非空范围**（`a..b` 要求 `a < b`，`a..=b` 要求 `a <= b`，空范围或倒置范围直接报编译错误）；
  - **严格禁止重复与重叠**：同一 `switch` 内任意两个 `case` 项（含单值与范围，跨同一分支或不同分支）不得覆盖相同值，违者报重复/重叠 `case` 编译错误；
  - **至多 1 条 `default:` 分支**：同一 `switch` 出现多条 `default:` 报编译错误；`default:` 可出现于任意位置（推荐置于末尾），语义上仅在所有 `case` 均未命中时进入。
- **无隐式贯穿、独立块作用域与 `break` / `continue` 靶向**：
  - 每个 `case` / `default` 分支体为独立词法 `Block`，**无 C 风格隐式贯穿（No Fallthrough）**；执行至分支体末尾正常落出时，按 LIFO 执行该分支块的已激活 `defer` 与局部 `__deinit__` 后直接退出整个 `switch`；
  - **无标签 `break;`**：退出最内层封闭的循环或 `switch`（先执行沿途 `defer` 与局部 `__deinit__`）；
  - **无标签 `continue;`**：**跳过 `switch`**，继续最内层封闭循环（若无封闭循环则报编译错误）；
  - **带标签 `break label;` / `continue label;`**：`break label;` 允许跳出外层循环或带标签的外层 `switch`（`label: switch (...)`）；`continue label;` **禁止**靶向 `switch` 标签（须靶向循环标签）；
  - 离开 `switch` 或其分支体时的跨 `LocalFuncDecl` / `LambdaExpr` / `DeferStmt` 限制同 [`drop-defer-control`](04-calls-and-lifecycle.md#drop-defer-control)，与 `comptime for` 的交互见 [`ct-for`](08-comptime-and-metaprog.md#ct-for)。
- **穷举性检查与静态发散（不可落出）**：
  - **`enum` 强制穷举**：当 `T` 为 `enum` 且未写出 `default:` 时，所有 `case` 必须覆盖该 `enum` 的**全部已声明变体**（漏列任意变体直接报非穷举编译错误；0 变体空枚举 `enum Empty {}` 的 `switch (e) {}` 天然穷举；若仅需处理部分变体，显式写出 `default: {}`）；其他类型（整数、`char`、`bool`、`string`）允许省略 `default:`（未命中任何 `case` 时跳过整个 `switch`）；
  - **静态不可落出判定**：一个 `SwitchStmt` 静态发散（不可落出至后续语句），当且仅当同时满足：
    1. 该 `switch` **静态穷举**——即存在 `default:` 分支，或所有 `case` 覆盖了 `T` 的完整有限值域（`enum` 全部变体、`bool` 的 `true` 与 `false`、内置整型的完整 `[T.MIN, T.MAX]`、或 `char` 的完整 Unicode 标量值域 `0..=0xD7FF` 与 `0xE000..=0x10FFFF`）；
    2. 每一条分支的 `Block` 均静态不可落出（以 `return`、静态发散循环、静态发散嵌套 `switch`、外层 `break`/`continue` 或 [`flow-noreturn`](#flow-noreturn) 调用终止），且整个 `switch` 内**不存在任何可达的、靶向本 `switch` 的 `break`**。

```ink
enum Op { case Add, Sub, Mul; }

func evalOp(op: Op, a: i32, b: i32) -> i32 {
    switch (op) {                           // enum 无 default 须穷举，全分支 return -> 静态发散
        case Op.Add: { return a + b; }
        case Op.Sub: { return a - b; }
        case Op.Mul: { return a * b; }
    }
}

func classifyChar(ch: char) -> i32 {
    switch (ch) {
        case '0'..='9': { return 1; }       // OK: 闭区间范围匹配，零隐式贯穿
        case 'a'..='z', 'A'..='Z': { return 2; }
        case '_', '$': { return 3; }
        default: { return 0; }
    }
}
```

### flow-noreturn

**`#[noreturn]` 不返回函数契约与静态发散判定** `[DONE]`

`#[noreturn]`（硬保留的内置属性，对应 C++ `[[noreturn]]`，见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)）声明函数、方法或 `lambda` 永不向调用方正常返回（如 `panic`、`abort`、`exit` 或 `comptime` 下的致命报错封装）：

- **声明与签名约束**：
  - 允许标注在 `MetaTarget.AnyFunc`（含模块顶层带体函数与 `#[linkImport]` 无体外部原型、类型 `static` / 实例方法、`extend` 方法、`interface` 方法与 `LocalFuncDecl`，并允许用于 `comptime func`）及 `MetaTarget.Lambda` 上；
  - **返回类型必须为 `void`**（省略 `-> Type` 的 `#[noreturn] lambda` 强制推导返回类型为 `void`）；
  - **禁止**标注在 `__init__`、`__deinit__`、`__copy__`、`#[init]` 模块初始化钩子以及 `FuncType` 函数类型上（`#[noreturn]` 不改变 `FuncType` 类型身份，故可正常赋值给签名兼容的 `func(...) -> void` 或 `#[abi("C")] func(...) -> void`，但经由擦除后的函数值间接调用时按普通 `void` 调用处理，不触发静态发散）；
  - **继承与接口覆写协变**：若 `class` 基类虚方法或 `interface` 方法标注了 `#[noreturn]`，派生类 `#[override]` 覆写方法或类型实现方法**必须同样标注 `#[noreturn]`**；反之，未标注 `#[noreturn]` 的基类/接口方法允许由标注了 `#[noreturn]` 的具体实现覆写。
- **函数体静态校验与外部 UB 边界**：
  - 带函数体的 `#[noreturn]` 函数 / 方法 / `lambda` 体内**禁止出现任何可达的 `return` 语句**（含裸 `return;` 与 `return voidExpr;`），且**函数体末尾不得可达落出**（每条可达路径须终止于静态发散循环 [`flow-for-classic`](#flow-for-classic)、静态发散 `switch` [`flow-switch`](#flow-switch)、另一 `#[noreturn]` 直接调用或 `comptime` 中的 `compileError(...)`）；
  - 无函数体的 `#[linkImport] #[noreturn]` 外部函数（如 C `abort` / `exit`）由外部实现保证不返回；若外部函数在运行期违约返回，属未定义行为（UB，见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）。
- **静态发散判定规则**：
  - 直接调用静态已知标注了 `#[noreturn]` 的函数、方法、局部函数、匿名 `lambda`（含 IIFE），以及在 `comptime` 上下文中直接调用 `std.builtin.compileError(...)`，作为独立语句或子表达式所在完整语句求值完成后**判定为静态不可落出（发散）**——与 [`flow-for-classic`](#flow-for-classic) 的发散循环同级，非 `void` 函数与无标注 `lambda` 末尾无需补伪 `return`，其后同块语句视作静态不可达；
  - 经由可选链 `?.` 发起的调用（如 `handler?.fatal()`）因左侧可能为 `null` 短路跳过调用，**不**判定为静态发散；经由普通 `func(...) -> void` 函数值间接调用同样不判定为静态发散。

```ink
#[abi("C")]
#[linkImport("abort")]
#[noreturn]
func cAbort() -> void;

#[noreturn]
func panic(msg: string) -> void {
    _ = msg;
    cAbort();                               // OK: 直接调用 #[noreturn] 函数，函数体不可落出
}

func unwrapOrPanic(opt: ?i32) -> i32 {
    if (opt == null) {
        panic("unexpected null");           // OK: 静态发散，无需伪 return
    }
    return checkCast[i32](opt);
}
```

---

## 3. 分支表达式结果类型

### branch-result-type

**运行期 `IfExpr` 的结果类型规则** `[DONE]`

本规则仅适用于运行期 `IfExpr`；`ComptimeIfExpr` 仅对命中分支做语义检查（各分支可异类型，见 [`gen-two-phase`](07-generics.md#gen-two-phase)），不适用本规则。

- **有上下文期望类型 `E`（双向检查模式）**：
  - 将 `E` 下推至每个分支表达式；
  - 要求每个分支均满足 `E`（允许触发 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 隐式转换白名单转换为 `E`）；
  - 整体表达式静态类型为 `E`。
- **无上下文期望类型（推导模式）**：按以下四条确定性规则依次统一各分支结果类型 `R`：
  1. **同类型**：全部分支静态类型相同，则 `R` 为该类型（全为 `void` 时结果亦为 `void`，仅可用于 [`type-void`](02-types-and-conversions.md#type-void) 允许的 `void` 表达式上下文）；
  2. **未定型数字表达式定型**：若分支中仅包含未定型数字表达式（`comptime_int` / `comptime_float`）与唯一具体数值类型 `T`（同属整型或同属浮点型），未定型表达式按 `T` 定型并执行编译期范围 / 溢出校验，结果为 `T`；若全为未定型整数表达式则默认定型为 `i64`，全为未定型浮点表达式则默认定型为 `f64`；不同具体数值类型之间（如 `i32` 与 `i64`、`i64` 与 `f64`）遵循 [`conv-numeric-explicit`](02-types-and-conversions.md#conv-numeric-explicit) 直接报错；
  3. **可空合并（`T` / `?T` / `null`）**：若分支仅由 `null`、类型 `T`（或可经规则 2 定型为 `T` 的未定型数字表达式）与 `?T` 组成（`T` 非 `void`），则统一提升为 `?T`（仅自动包装一层；若仅含未定型数字表达式与 `null`，未定型表达式先取默认类型 `i64` / `f64` 再包装，如 `if (c) 5 else null` 推导为 `?i64`）；全部分支均为 `null` 且无期望类型时报编译错误；
  4. **其余异类型分支**：`*Derived` 与 `*Base`、`*T` 与 `*Interface`、`array[T, N]` 与 `slice[T]` / `mut_slice[T]`、`*T` 与 `*const T`、不同匿名 `lambda` 闭包等在无上下文期望类型时**不做隐式公共超类型推导或隐式擦除**，直接报分支类型不一致错误，要求通过变量标注、函数签名或显式 `cast[T](...)` 提供期望类型。
