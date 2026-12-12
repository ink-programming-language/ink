# 05. 运算符协议、可空运算、迭代、模式匹配与控制流 `[DONE]`

本册定义用户自定义类型的双下划线运算符重载协议、`string` 内建运算与内置类型默认 `==`/`!=`、数组/切片下标越界与 `Range` 切片、可空类型内建运算（`== null` / `?.` / `??`）、`for-in` 迭代器脱糖协议、模式匹配穷尽性与运行期分支表达式统一结果类型规则，以及控制流类型收窄（Smart Cast）。

- **前置参考**：[01-basic-concepts.md](01-basic-concepts.md)（抽象执行序）、[02-types-and-conversions.md](02-types-and-conversions.md)（`void` 边界、字面量定型与隐式转换白名单）、[03-memory-and-ownership.md](03-memory-and-ownership.md)（地点分类与借用来源传播）、[06-oop-and-interfaces.md](06-oop-and-interfaces.md)（`interface` 与 `extend`）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`SimpleStmt`、`NullCoalesceExpr`、`PostfixExpr`、`ForStmt`、`MatchStmt`、`MatchExpr`、`MatchGuard`、`IfExpr`、`Pattern`）

---

## 1. 运算符重载协议（`__*__`）

### op-protocol-table

**双下划线保留协议与脱糖规则** `[DONE]`

内置标量类型（整数、浮点、布尔等）的运算由编译器原生处理（整数规则见 [`arith-int-wrapping`](02-types-and-conversions.md#arith-int-wrapping)–[`arith-int-shift`](02-types-and-conversions.md#arith-int-shift)）；用户自定义类型（含经由 `extend` 扩展的类型）通过实现双下划线保留协议方法支持运算符重载，语义层将其脱糖为常规方法调用：

| 运算符分类 | 语法形式 | 协议方法名 | 约定说明 |
| :--- | :--- | :--- | :--- |
| 二元算术 | `+` `-` `*` `/` `%` | `__add__` `__sub__` `__mul__` `__div__` `__mod__` | 首参 `const ref self`（`class` 可用 `const ref self` 或 `self`） |
| 二元位运算 | `&` `\|` `^` `<<` `>>` | `__bitand__` `__bitor__` `__bitxor__` `__shl__` `__shr__` | 同上 |
| 一元运算 | `+a` `-a` `~a` | `__pos__` `__neg__` `__bitnot__` | 单参 `const ref self` |
| 复合赋值 | `+=` `-=` `*=` `/=` `%=` `&=` `\|=` `^=` `<<=` `>>=` | `__iadd__` `__isub__` `__imul__` `__idiv__` `__imod__` `__ibitand__` `__ibitor__` `__ibitxor__` `__ishl__` `__ishr__` | 优先查找原地修改版本（`ref self` / `class` 的 `self`，返回 `void`）；未定义时回退至对应二元 `__op__`，单次求值与读写顺序严格遵循 [`op-compound-assign`](#op-compound-assign) |
| 相等比较 | `==` `!=` | `__eq__` | 首参 `const ref self`（`class` 可用 `const ref self` 或 `self`），返回 `bool`；`!=` 自动脱糖为 `!a.__eq__(b)`；与 `null` 比较为内置规则，不调用 `__eq__` |
| 顺序比较 | `<` `<=` `>` `>=` | `__lt__` `__le__` `__gt__` `__ge__` | 首参 `const ref self`（`class` 可用 `const ref self` 或 `self`），四个独立协议方法，各自返回 `bool` |
| 成员包含 | `x in c` / `x !in c` | `__contains__` | 首参 `const ref self`（`class` 可用 `const ref self` 或 `self`），接收单参 `x`，返回 `bool`；`!in` 自动脱糖为 `!c.__contains__(x)` |
| 下标访问 | `a[k]` / `a[k] = v` | `__getitem__` / `__setitem__` | `__getitem__(const ref self, k) -> V`（普通值位置返回 `Rvalue`）；`__setitem__(ref self, k, v) -> void`（`class` 用 `self`；直接位于 `=` / `op=` 顶层左侧时作为特殊的可写回下标目标，见 [`place-category`](03-memory-and-ownership.md#place-category) 与 [`op-compound-assign`](#op-compound-assign)） |

- **优先级与结合方向**：所有内置与重载运算符均遵循 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf) Step 9 的统一优先级与结合性——普通二元运算符（`||`、`&&`、`|`、`^`、`&`、`<<`/`>>`、`+`/`-`、`*`/`/`/`%`）与后缀操作均为**左结合**（例如 `10 - 3 - 2` 分组为 `(10 - 3) - 2`、`16 / 4 / 2` 分组为 `(16 / 4) / 2`、`x << 2 >> 1` 分组为 `(x << 2) >> 1`），`??` 与前缀一元运算符为**右结合**，比较运算符（含 `is`/`!is`/`in`/`!in`）与范围运算符（`..`/`..=`）**不可链式结合**；结合方向仅决定表达式树分组结构，与左右操作数的运行期求值顺序（见 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order)）相互独立。

### op-compound-assign

**复合赋值的单次求值语义与读取/写回顺序** `[DONE]`

复合赋值语句 `lhs op= rhs`（对应 BNF `SimpleStmt` / `AssignOp`）禁止简单复制 `lhs` AST 展开，必须严格遵守单次求值与确定性从左到右执行序（与 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order) 联动）：

- **赋值目标约束**：`lhs` 必须为真实可变地点 `MutablePlace` 或直接处于赋值顶层的自定义下标可写回目标 `c[k]`（不得为 `ConstPlace`、一般 `Rvalue`、匿名忽略位 `_`、元组解构目标，或经自定义下标派生的链式值类型成员 / 嵌套下标如 `c[k].x += v`，见 [`place-category`](03-memory-and-ownership.md#place-category)；若 `c[k]` 返回 `class` 引用，其 `var` 字段 `c[k].field` 本身属堆对象 `MutablePlace`，按真实可变地点处理）；对于自定义下标可写回目标 `c[k] op= v`，容器 `c` 必须同时支持可读 `__getitem__` 与可写 `__setitem__`，且满足 `__setitem__` 的接收者可变性约束（值类型容器 `c` 须为 `MutablePlace`，`class` 容器按浅绑定允许 `ConstPlace` / `MutablePlace` / `Rvalue`）。
- **左值子表达式单次求值保证**：`lhs` 中的基址表达式、成员访问路径、指针解引用及全部下标表达式（例如 `a[next()] += v` 中的 `a` 与 `next()`）**必须且仅求值一次**，绝不因回退二元协议而重复求值或读写不同元素。
- **确定性三步执行顺序（左到右）**：
  1. **定位左值（一次）**：从左到右求值 `lhs` 的基址、成员路径、指针解引用及下标表达式各一次；
  2. **求值右值（一次）**：求值右操作数 `rhs` 一次得到 `rhs_val`；
  3. **执行读取、运算与写回**：
     - **真实可变地点 `MutablePlace`**（局部/全局变量、可变字段、`*ptr`、内置 `array`/`mut_slice` 元素）：定位到目标存储槽 `slot`；若元素为内置标量或定义了对应原地协议 `__iop__`（`ref self` / `class` 的 `self`），直接对 `slot` 原地执行运算；否则从该 `slot` 读取旧值 `old`，计算 `res = old.__op__(rhs_val)`，再写回同一 `slot`；
     - **自定义下标协议（`__getitem__` / `__setitem__`）**：第 1 步仅缓存容器对象引用与下标值 `(base, key)`（不跨 `rhs` 求值保留元素裸地址，避免 `rhs` 副作用引发容器扩容悬垂）；第 3 步依次执行 `var tmp = base.__getitem__(key)` → 若元素类型定义了 `__iop__` 则对 `tmp` 原地调用 `tmp.__iop__(rhs_val)`，否则计算 `tmp = tmp.__op__(rhs_val)` → 调用 `base.__setitem__(key, tmp)` 写回。

```ink
// a[next()] += compute() 等价语义（next() 仅执行一次，且早于 compute()）：
// 1. 内置数组 / mut_slice：缓存基址与 idx = next() -> 求值 r = compute() -> 读/改/写回同一槽位 a[idx]
// 2. 自定义下标容器：缓存 base 与 key = next() -> 求值 r = compute() -> var tmp = base.__getitem__(key); tmp = ...; base.__setitem__(key, tmp);
```

### op-nullable-ops

**可空类型内建运算（`== null`、`?.`、`??`）与布尔条件约束** `[DONE]`

- **嵌套可空不自动合并**：`??T` 保留两层可空包装，`null` 字面量始终代表最外层为空（单层隐式包装见 [`conv-implicit-nullable`](02-types-and-conversions.md#conv-implicit-nullable)）。
- **判空不走 `__eq__`**：`x == null` 与 `x != null` 属于内置语义规则，不要求底层类型 `T` 实现 `__eq__`（见 [`op-protocol-table`](#op-protocol-table)）。
- **禁止隐式判空与逻辑短路**：`if`、`while`、`match` 守卫以及逻辑运算符（`&&`、`||`、`!`）的条件/操作数静态类型必须严格为 `bool`，**禁止** `if (x)` 形式的隐式可空判断；`&&` 与 `||` 严格采用从左到右短路求值。
- **可选链（`?.`）**：完整语法形态、短路传播与括号边界、参数/下标求值时机及 `void` 返回规则见 [`op-optional-chain`](#op-optional-chain)。
- **空合并（`??`）**：
  - 左侧操作数静态类型必须为可空类型 `?T`（对非可空类型使用 `??` 报编译错误；孤立 `null ?? b` 仅在右侧可定型或有上下文期望类型时合法，无期望类型时直接取定型后的 `b` 类型，未定型数字字面量按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型，`null ?? null` 无期望类型时直接报错）；右侧 `b` 不得为 `void`；
  - 对左侧执行短路判空——非空时解包一层返回内层值（不求值 `b`；当整体结果类型为 `?T` 或经双向期望类型需要单层包装时保留该非空值），为空时才求值右侧 `b`；
  - **结果类型规则**：
    - **有上下文期望类型 `E`（双向检查模式）**：将 `E` 下推至解包后内层类型 `T`（按 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 检查能否转为 `E`）与右侧 `b` 检查，整体静态类型为 `E`（例如 `x: ??i32` 时，`const y: ??i32 = x ?? null;` 与 `const z: ?i32 = x ?? null;` 均合法）；
    - **无上下文期望类型（推导模式，按优先级依次匹配）**：
      1. **优先解包为内层类型 `T`**：若 `b` 为 `T` 或可经 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 转为 `T`（含未定型数字字面量按 `T` 定型；对嵌套可空 `??U`，内层 `T = ?U`，故 `b` 为 `?U`、`U` 或 `null` 均优先命中本条，使 `var y = x ?? null;` 推导为 `?U` 以完成单层解包），整体结果类型为 `T`；
      2. **回退链式保层 `?T`**：仅当不满足第 1 条时，若 `b` 静态类型精确为 `?T` 或为 `null`（此时 `T` 必为非可空类型），整体结果类型保持为 `?T` 以支持链式空合并（如需对 `x: ??U` 保留 `??U`，使用显式期望类型标注或 `x ?? cast[??U](null)`）；
      3. **其余异类型**：直接报编译错误；
  - 表达式结果恒为 **`Rvalue`**（禁止作为赋值左值或 `ref` 实参）。
- **借用来源传播**：`T -> ?T` 包装、`?.` 成员 / 下标提取与 `??` 合并均遵循 [`escape-static-checks`](03-memory-and-ownership.md#escape-static-checks) 保留或取较短寿命的借用来源（`null` 本身不携带局部借用来源）。

### op-optional-chain

**可选链（`?.`）形态、短路与括号边界、求值时机及 `void` 返回类型** `[DONE]`

对应 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf) `PostfixExpr` / `PostfixOp` 的全部 5 种可选链形态，统一遵循以下语义契约：

- **操作数前置要求与支持形态**：
  - `?.` 左侧操作数的静态类型**必须为可空类型 `?T`**（含 `?ptr[T]` / `?const_ptr[T]`、可空函数值 `?func(...) -> R`、可空闭包、可空容器与多层 `??U`）；对非可空类型使用 `?.` 直接报编译错误；多层 `??U` 每次 `?.` 仅解包最外一层；
  - 统一覆盖全部 5 种文法形态：可选成员访问（`a?.field`、`a?.$(name)`）、可选元组下标（`a?.0` 及拆分的 `a?.0.1`——其中 `a?.0.1` 按首段可选 `?.0` 接次段普通 `.1` 解析，非 `?.1`）、可选方法调用（`a?.m(args...)`）、可选函数/闭包调用（`fn?.(args...)`）以及可选下标访问（`a?.[idx]`，**仅作可选下标访问**，禁止在 `?.[` 中使用命名 `GenericArg`）。
- **短路传播范围与括号边界**：
  - **同一连续 `PostfixExpr` 链内向后传播**：从首个 `?.` 起，短路保护沿当前连续后缀链向后覆盖紧随的全部普通后缀（`.field`、`.0`、`[idx]`、`(args...)`）与后续 `?.`；链中任意 `?.` 节点处左侧求值为 `null` 时，**立即短路终止整条后缀链，后续所有后缀操作、实参表达式与下标表达式一律跳过求值**；
  - **中间可空步骤须显式 `?.`**：若链中某步的解包后成员/返回值本身已是 `?U`，后续继续访问其成员/调用/下标时仍须使用 `?.`（普通 `.` / `(` / `[` 会因作用于 `?U` 报类型错误）；
  - **括号 `(...)` 终止当前可选链的短路传播**：括号内的可选链独立完成求值并产出完整的 `?U` 类型结果，括号外紧接的后缀操作作用在该 `?U` 上，不再继承内层短路保护。
- **典型形态逐例规范**：

| 语法形态 | 括号是否终止短路 | `a == null` / `fn == null` 时 `arg()` / `idx()` 是否求值 | 语义与类型 |
| :--- | :---: | :---: | :--- |
| `a?.m(arg())` | 无括号，同链传播 | **不求值**（短路跳过） | `m` 返回非 `void` 的 `R` 时，结果为 `?R`（`R` 已为 `?U` 则扁平化为 `?U`）；`m` 返回 `void` 时，结果为 `void` |
| `(a?.m)(arg())` | **是**（括号终止短路） | 不合法（编译期报类型错误） | 括号内 `a?.m` 独立产出可空结果 `?Fn`（若 `m` 是方法而非函数字段则先因方法不可脱离调用取值而报错），外层普通调用 `(arg())` 不能直接作用于 `?Fn`；如需可选调用须显式写作 `(a?.m)?.(arg())` |
| `fn?.(arg())` | 无括号 | **不求值**（短路跳过） | `fn` 须为可空可调用类型；返回非 `void` 的 `R` 时结果为 `?R`（`?U` 扁平化为 `?U`）；返回 `void` 时结果为 `void` |
| `a?.[idx()]` | 无括号 | **不求值**（短路跳过） | `a` 须为支持下标访问的可空类型；元素类型为 `R` 时结果为 `?R`（`?U` 扁平化为 `?U`） |
| `a?.b.c(arg())` | 无括号，同链传播 | **不求值**（`a == null` 时整链短路跳过） | `b` 须为非空类型；`c` 返回 `R` 时整链结果为 `?R`（`?U` 扁平化为 `?U`），返回 `void` 时整链结果为 `void` |

- **结果类型扁平化与 `void` 边界**：
  - **非 `void` 结果扁平化**：无论一条连续可选链包含多少个 `?.`，若最终步产出非 `void` 类型 `R`，当 `R` 本身已是 `?U` 时整条链结果**扁平化为 `?U`**（绝不产出 `??U`），否则单层包装为 `?R`；
  - **返回 `void` 的可选调用**：当可选链最终步为返回 `void` 的方法或函数调用（如 `a?.log(msg())`、`fn?.(arg())`）时，整条可选链表达式的静态类型为 **`void`**（而非被 [`type-void`](02-types-and-conversions.md#type-void) 禁止的 `?void`，亦不转为 `?tuple[]`）；因此可直接用于表达式语句、`-> void` 函数中的 `return expr;` 以及单表达式箭头体 `lambda(...) => expr`，同时天然禁止绑定到变量、接入 `??` 或继续追加后续后缀。
- **地点分类、接收者可变性与借用传播**：
  - 任何包含 `?.` 的可选链表达式**结果**恒为 **`Rvalue`**（见 [`place-category`](03-memory-and-ownership.md#place-category)），**禁止**作为 `=` / 复合赋值左值（如 `a?.b = v;`、`a?.[i] += 1;`）、`ref` 实参或 `&` 取地址目标；
  - **可选调用 `ref self` 方法的接收者要求**：当 `a` 为值类型可空绑定（`?Struct`）并调用 `a?.mutMethod()`（`ref self`）时，仅当 `a` 本身为 **`MutablePlace`**（如 `var a: ?MyStruct`）才允许在非空分支中原地借用内层存储槽执行修改（`a` 为 `ConstPlace` 或 `Rvalue` 时报可变性错误）；`a` 为 `?MyClass` 时按 `class` 浅绑定语义调用 `self` 方法；
  - 借用来源按 [`escape-static-checks`](03-memory-and-ownership.md#escape-static-checks) 从基值传播。

### op-builtin-eq-string

**`string` 内建运算与内置类型默认 `==` / `!=` 语义** `[DONE]`

- **`string` 内建 / `std.core` 核心运算**：
  - **`==` / `!=`**：按 **UTF-8 字节内容值相等**比较（不比较 GC 对象地址）；
  - **`<` / `<=` / `>` / `>=`**：按 UTF-8 / Unicode 码点字典序比较；
  - **`+` / `+=`**：字符串拼接（运行期分配新不可变 `string`；`comptime` 期直接拼接并可物化为单个 `.rodata` 静态串，支撑 `$("async_" + m.name)` 等编译期名称构造）；
  - **禁止直接整数下标 `s[i]`**：为避免字节下标与 Unicode 标量值混淆，禁止对 `string` 直接使用 `s[i]`；按字节访问使用 `s.bytes()[i]`（返回 `u8`，O(1)），按标量值遍历使用 `for (ch in s.chars())`，零拷贝切片视图使用 `s.bytes()` / `s.subslice(...) -> slice[u8]`（`IsStackOnly`，由栈上 GC 托管内部指针保活与随迁，见 [`mem-stack-only`](03-memory-and-ownership.md#mem-stack-only) 与 [`mem-quadrant`](03-memory-and-ownership.md#mem-quadrant)；降格裸指针 `asPtr()` 受 [`escape-slice-raw-ptr`](03-memory-and-ownership.md#escape-slice-raw-ptr) 约束）。
- **内置类型默认 `==` / `!=` 覆盖清单**：
  - **默认内建支持 `==` / `!=`**（`!=` 恒为 `==` 的逻辑非，浮点 `NaN` 遵循 [`arith-float`](02-types-and-conversions.md#arith-float)）：
    1. 全部基础标量（整型、浮点、`bool`、`char`）与不可变 `string`（按内容）；
    2. 纯无载荷 `enum`（按判别值）；
    3. `ptr[T]`、`const_ptr[T]` 与非 Ink `#[abi(...)]` 单槽裸函数指针（按地址相等）；
    4. `?T`：任意 `?T` 恒支持 `x == null` / `x != null`（[`op-nullable-ops`](#op-nullable-ops)）；当底层 `T` 支持 `==` 时，自动支持 `?T == ?T`（双 `null` 为 `true`，单 `null` 为 `false`，双非空比较内层值）；
    5. `tuple[T1, ...]`、`array[T, N]`、`slice[T]` / `mut_slice[T]`：当元素类型均支持 `==` 时自动支持逐元素结构相等（切片同时要求长度相等）；
    6. 编译期一等 `type` 值，以及内置无载荷元枚举（`CodeKind`、`MetaTarget`、`AttrRetention`、`DecoratorMode`）。
  - **默认不提供 `==` / `!=`**：
    - `struct` 与含载荷 `enum`（按需显式实现 `__eq__` 或通过 `@decorator` 派生，避免大值类型意外触发隐式全字段比较）；
    - `union`（无运行期判别位，禁止默认按位盲比）；
    - 默认 Ink ABI `func(...) -> R` 双槽胖指针与运行期 `interface` 存在类型（可空形态仍支持 `== null` / `!= null`）；
    - **`class`**：默认**不隐式提供引用地址相等 `==`**（防止误将引用身份比较当成值相等）；引用身份比较显式使用 `std.builtin` 原语 **`refEq(a, b) -> bool`**（见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)），需要值相等语义的 `class` 显式实现 `__eq__`。
- **内置类型默认顺序比较 `<` / `<=` / `>` / `>=` 覆盖清单**：
  - 仅内置整型、浮点（`NaN` 遵循 [`arith-float`](02-types-and-conversions.md#arith-float) 一律返回 `false`）、`char`（按 Unicode 码点）、`string`（按 UTF-8 / 码点字典序）以及同类型原生指针 `ptr[T]` / `const_ptr[T]` 默认支持 `<` / `<=` / `>` / `>=`；
  - `bool`、`enum`、`tuple`、`array`、`slice`、`mut_slice`、`?T`、`struct`、`class`、`union` 与函数值均**不**默认提供顺序比较（用户自定义类型按需实现 `__lt__`–`__ge__`）。

### op-indexing-slicing

**数组 / 切片下标、越界陷阱与 `Range` 6 族切片语义** `[DONE]`

针对编译器内置连续序列类型（`array[T, N]`、`slice[T]`、`mut_slice[T]`），单元素下标与 `Range` 6 族切片（对应 [`type-builtin-range`](02-types-and-conversions.md#type-builtin-range)）遵循以下确定性规则：

- **单元素下标（`seq[idx]`）**：
  - **下标类型严格仅限 `usize`**：禁止隐式将有符号整型或其他宽度无符号整型用作下标（未定型整数字面量如 `arr[0]` 经 [`conv-implicit-literal`](02-types-and-conversions.md#conv-implicit-literal) 自动定型为 `usize`，负字面量如 `arr[-1]` 在编译期直接报范围错误）；
  - **地点分类**：`MutablePlace` 的 `array[T, N]` 与 `mut_slice[T]` 下标产出 `MutablePlace`，`ConstPlace` 的 `array[T, N]` 与 `slice[T]` 下标产出 `ConstPlace`，**`Rvalue` 的 `array[T, N]` 下标（如 `[1, 2, 3][0]`、`makeArr()[i]`）产出 `Rvalue`**（见 [`place-category`](03-memory-and-ownership.md#place-category)）；
  - **确定性越界检查**：运行期严格校验 `idx < len`，越界触发**确定性运行期陷阱**（InkVM 底层映射见 [`arch-sema-target`](architecture.md#arch-sema-target)）；显式 `comptime` 求值上下文下越界直接报**编译错误**；普通运行期表达式中的常量越界下标遵循 [`arith-comptime-vs-fold`](02-types-and-conversions.md#arith-comptime-vs-fold) 的 as-if 原则（允许发静态告警，保留运行期陷阱，不得误阻断静态不可达分支）。需要绕过边界检查的热路径显式使用 `std.core` 的 `getUnchecked(i)` 或原生指针 `ptr[T]`。
- **`Range` 6 族切片（`seq[range]`）**：
  - **范围端点类型**：6 种 `Range` 形态（`Range[usize]`、`RangeInclusive[usize]`、`RangeFrom[usize]`、`RangeTo[usize]`、`RangeToInclusive[usize]`、`RangeFull`）的端点类型必须为 `usize`（未定型字面量如 `arr[1..3]` 自动定型为 `usize`）；
  - **结果类型随容器可变性决定**：
    - `MutablePlace` 的 `array[T, N]`（排除 `#[packed]` 字段及其内联嵌套成员，见 [`layout-packed`](09-layout-and-ffi.md#layout-packed)）或 `mut_slice[T]` 切片 → 产出 **`mut_slice[T]`**（可按 [`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr) 无缝隐式退化为只读 `slice[T]`）；
    - `ConstPlace` 的 `array[T, N]`（排除 `#[packed]` 字段及其内联嵌套成员）或 `slice[T]` 切片 → 产出只读 **`slice[T]`**；
    - 临时右值 `Rvalue` 的 `array[T, N]` 切片 → 遵循 [`escape-temp-array-slice`](03-memory-and-ownership.md#escape-temp-array-slice)，仅允许在完整调用语句实参位置产出只读 `slice[T]`；
  - **借用来源继承**：切片结果属 `IsStackOnly`（[`mem-stack-only`](03-memory-and-ownership.md#mem-stack-only)），原容器为局部栈存储时按 [`escape-static-checks`](03-memory-and-ownership.md#escape-static-checks) 完整继承其局部借用寿命（原容器为 GC 堆 `class` 字段或 `string` 时由栈上 GC 托管内部指针保活与随迁，见 [`mem-quadrant`](03-memory-and-ownership.md#mem-quadrant)）；
  - **6 族范围边界条件与越界陷阱**（设原容器长度为 `L`）：
    - `a..b`：要求 `a <= b && b <= L`（`a == b == L` 合法，产出空切片）；
    - `a..=b`：要求 `a <= b && b < L`（直接以 `b < L` 判定，避免 `b == usize.MAX` 时 `b + 1` 溢出）；
    - `a..`：等价于 `a..L`，要求 `a <= L`；
    - `..b`：等价于 `0..b`，要求 `b <= L`；
    - `..=b`：等价于 `0..=b`，要求 `b < L`；
    - `..`：等价于 `0..L`，恒合法；
    - 违反任一条件（含 `a > b` 倒置范围）在运行期触发**确定性运行期陷阱**，`comptime` 求值下直接报**编译错误**。

### op-collection-literal

**集合字面量、Builder 构造协议、重复数组 `[v; N]` 与展开合并语义** `[DONE]`

对应 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf) `CollectionLiteral` 的全部 6 种形态（空列表 `[]`、空字典 `[:]`、重复序列 `[v; N]`、明确列表 `[e1, ...]`、明确字典 `["k": v, ...]`、纯展开 `[s1..., s2...]`），采用**内置数组/切片优先 + `std.core` Builder 协议统一脱糖**的确定性规则：

#### 1. `std.core` 集合字面量 Builder 协议

为同时支持可变集合、不可变集合（构造后冻结）以及运行期变长展开 `...`（零中间堆缓冲中转、零上层标准库依赖），零依赖核心包 **`std.core`** 定义以下 4 个公开协议接口（软预声明并经隐式 Prelude 自动可见，见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)；编译器通过 `WellKnownItems` 绑定，见 [`arch-sema-core-items`](architecture.md#arch-sema-core-items)）：

```ink
// 归属 std.core（方法名 __*__ 为全局保留协议名，见 basic-decl-context）
public interface ListLiteralBuilder {
    assoc Elem;
    assoc Output;
    func __list_push__(ref self, value: Self.Elem) -> void;
    func __list_finish__(ref self) -> Self.Output;
}

public interface FromListLiteral {
    assoc Builder : ListLiteralBuilder[Output = Self];
    static func __list_builder__(capacity: usize) -> Self.Builder;
}

public interface MapLiteralBuilder {
    assoc Key;
    assoc Value;
    assoc Output;
    func __map_insert__(ref self, key: Self.Key, value: Self.Value) -> void;
    func __map_finish__(ref self) -> Self.Output;
}

public interface FromMapLiteral {
    assoc Builder : MapLiteralBuilder[Output = Self];
    static func __map_builder__(capacity: usize) -> Self.Builder;
}
```

- **实现与签名契约**：
  - 遵循 [`iface-class-ref-self`](06-oop-and-interfaces.md#iface-class-ref-self)：`struct` 等值类型以 `ref self` 兑现 `__list_push__` / `__list_finish__` / `__map_insert__` / `__map_finish__`，`class` 以 `self` 兑现；所有非 `self` 形参类型、传递方式与命名标签（`capacity`、`value`、`key`）须与接口声明逐项严格一致；实现方法须为 `public`；
  - **可变容器复用自身**：可变集合（如标准库 `List[T]`、`Set[T]`、`Map[K, V]`）可直接同时实现 `From*Literal` 与 `*LiteralBuilder`（关联类型无同名冲突，无需拆块），令 `assoc Builder = Self; assoc Output = Self;`，`__*_finish__` 直接 `return self;` 实现零额外对象开销；
  - **不可变容器独立 Builder**：不可变集合仅实现 `From*Literal`，令 `assoc Builder` 指向独立的可变 Builder 类型（通常为轻量 `struct`），在 `__*_finish__` 中完成冻结并返回不可变目标集合；
  - **接口限定解析**：语义脱糖阶段统一经 `implOf[T, std.core.From*Literal]` 与 `implOf[B, std.core.*LiteralBuilder]` 投影关联类型并调用协议方法，避免与类型实现的其他接口同名 `assoc` 冲突（见 [`iface-disambig`](06-oop-and-interfaces.md#iface-disambig)）；按 [`extend-specialization`](06-oop-and-interfaces.md#extend-specialization) 唯一选定最特化实现；
  - **对象安全与泛型边界**：上述协议仅在上下文提供**具体目标类型**（或受 `where (C is FromListLiteral)` / `where (C is FromMapLiteral)` 约束的模板类型参数 `C`）时激活；不对含未定模板参数的泛型期望类型（如未显式指定 `T` 的 `List[T]`）反向反推协议实现，亦禁止以 `From*Literal` 自身作为运行期存在类型构造字面量。

#### 2. 上下文期望类型分派与空字面量规则

设上下文期望类型经 [`type-alias-using`](02-types-and-conversions.md#type-alias-using) 透明展开后为 `E`：若 `E` 为单层可空 `?U`（`U` 非 `void` 且非再次可空的 `??W`，遵循 [`conv-implicit-nullable`](02-types-and-conversions.md#conv-implicit-nullable) 仅自动包装一层，不解包多层 `??W`），先按目标类型 `U` 构造集合再自动包装一层为 `?U`；否则目标类型即 `T = E`。

- **内置优先**：当目标类型 `T` 为编译器内置 `array[ElemT, N]`、`slice[ElemT]` 或 `mut_slice[ElemT]` 时，恒走内置规则（内置类型不实现 `FromListLiteral`）。
- **空集合字面量 `[]` 与 `[:]`**：
  - **无上下文期望类型**：**直接报编译错误**。对于 `[]` 无法推导元素类型 `T`；对于 `[:]`，**即使语法上对应字典形态且默认容器指向标准库 `Map`，仍因缺少任何键值样本、无法推导泛型参数 `K` 与 `V` 而报编译错误**（例如 `var a = [];` 与 `var m = [:];` 均非法）；
  - **有上下文期望类型 `T`**：
    - `[]`：`T` 为 `array[ElemT, 0]` 时产出空数组（`N != 0` 报长度不匹配）；`T` 为 `slice[ElemT]` 或 `mut_slice[ElemT]` 时直接产出规范空切片 `{null, 0}`（静态寿命、无局部栈借用，见 [`escape-slice-raw-ptr`](03-memory-and-ownership.md#escape-slice-raw-ptr)）；`T` 实现 `FromListLiteral`（令 `B = implOf[T, FromListLiteral].Builder`）时脱糖为 `var __b: B = implOf[T, FromListLiteral].__list_builder__(0); implOf[B, ListLiteralBuilder].__list_finish__(__b)`；其余类型报类型错误；
    - `[:]`：`T` 实现 `FromMapLiteral`（如 `Map[K, V]` 或自定义字典，令 `B = implOf[T, FromMapLiteral].Builder`）时脱糖为 `var __b: B = implOf[T, FromMapLiteral].__map_builder__(0); implOf[B, MapLiteralBuilder].__map_finish__(__b)`；其余类型（含 `array` / `slice`）报类型错误。

#### 3. 重复序列字面量 `[v; N]`

- `N` 必须为编译期 `usize` 常量；`N == 0` 时不对 `v` 执行运行期求值（仍做静态类型检查）；`N > 0` 时 **`v` 严格仅求值一次**并按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 拷贝复用 `N` 次。
- **目标分派**：
  - **无上下文期望类型**：按 `v` 的定型结果 `T`（未定型数字字面量按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型）产出 `array[T, N]`；
  - **期望 `array[ElemT, M]`**：要求 `N == M`（不等报长度不匹配），`v` 按 `ElemT` 双向检查（允许触发 [`conv-implicit`](02-types-and-conversions.md#conv-implicit)）并产出 `array[ElemT, N]`；
  - **期望 `slice[ElemT]`**：先按 `array[ElemT, N]` 构造，再按 [`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr) 转为 `slice[ElemT]`（运行期受 [`escape-temp-array-slice`](03-memory-and-ownership.md#escape-temp-array-slice) 约束，仅限完整调用语句实参位置；`comptime const` 下按 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 提升至 `.rodata`；`mut_slice[ElemT]` 禁止接收非空临时数组）；
  - **期望实现 `FromListLiteral` 的目标类型 `T`**：令 `B = implOf[T, FromListLiteral].Builder`、`Elem = implOf[B, ListLiteralBuilder].Elem`；`v` 按 `Elem` 双向检查（允许触发 `conv-implicit`）；脱糖为 `var __b: B = implOf[T, FromListLiteral].__list_builder__(N);` → 若 `N > 0` 则求值一次 `const __v: Elem = v;` 并循环 `N` 次调用 `implOf[B, ListLiteralBuilder].__list_push__(__b, __v);` → `implOf[B, ListLiteralBuilder].__list_finish__(__b)`。

#### 4. 列表形态、字典形态与展开合并（`...`）

- **内置数组 / 只读切片路径**（无期望类型的明确列表形态与数组纯展开，或期望类型为 `array[ElemT, N]` / `slice[ElemT]` 的列表 / 纯展开形态）：
  - 允许普通元素 `e` 与展开项 `s...` 任意交错出现；每个普通元素贡献编译期长度 `1`，每个展开项要求为定长 `array[U, N_i]`（贡献长度 `N_i`）或编译期值参数包 / 模板值参数包展开（贡献长度 `packLen(...)`，见 [`gen-packs-and-value-params`](07-generics.md#gen-packs-and-value-params)；禁止在内置定长数组 / 切片字面量中展开编译期长度未知的 `slice[T]`、`mut_slice[T]` 或运行期 `Iterable`）；
  - 总长度按编译期 `usize` 精确求和为 **`N = M + sum(N_i)`**（`M` 为普通元素个数），加法溢出或与期望 `array[ElemT, ExpectedN]` 长度不等时直接报编译错误（见 [`arith-comptime-vs-fold`](02-types-and-conversions.md#arith-comptime-vs-fold)）；
  - 全部元素统一至同一元素类型 `ElemT`：有期望类型时每项按 `ElemT` 双向检查（允许触发 [`conv-implicit`](02-types-and-conversions.md#conv-implicit)）；无期望类型时所有具体元素类型须一致，未定型数字字面量按该唯一具体数值类型定型并做范围校验（全为未定型数字字面量时按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型）；若总长度为 `0` 且包含至少一个带具体元素类型的 `array[T, 0]` 展开则产出 `array[T, 0]`，若全部为 `0` 长度参数包且无期望类型则与 `[]` 同样报无法推导元素类型错误；
  - 按源码从左到右顺序依次求值各普通元素与展开项并拷贝拼接至结果数组（`array[T, 0]` 展开表达式的副作用仍按序执行一次）；期望类型为 `slice[ElemT]` 时再按 [`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr) 与 [`escape-temp-array-slice`](03-memory-and-ownership.md#escape-temp-array-slice) 转换为只读切片（`comptime const` 下按 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 提升至 `.rodata`；期望类型为 `mut_slice[ElemT]` 时禁止接收非空列表 / 展开字面量，仅允许上文 `[]` 规范空切片）。
- **自定义列表协议路径**（期望类型 `T` 实现 `FromListLiteral` 的列表 / 纯展开形态）：
  - 令 `B = implOf[T, FromListLiteral].Builder`、`Elem = implOf[B, ListLiteralBuilder].Elem`；
  - **静态容量下界 `cap: usize`**：对全部普通元素（各贡献 `1`）、定长 `array[U, N_i]` 展开（贡献 `N_i`）与参数包展开（贡献 `packLen(...)`）的编译期长度精确求和（运行期变长 `Iterable` 展开贡献 `0`；静态和溢出 `usize` 直接报编译错误）；
  - **脱糖与求值序**：
    1. `var __b: B = implOf[T, FromListLiteral].__list_builder__(cap);`
    2. 按源码从左到右顺序依次处理每一项（每项严格求值一次）：
       - 普通元素 `e`：按 `Elem` 双向检查（允许触发 `conv-implicit`），调用 `implOf[B, ListLiteralBuilder].__list_push__(__b, e);`；
       - 编译期参数包展开：按包序展开为 0 到多个普通元素，逐项按 `Elem` 检查并调用 `__list_push__`；
       - 其他展开项 `s...`：要求 `s` 实现 **`std.core.Iterable`**，且其元素类型 `U = implOf[implOf[S, Iterable].Iter, Iterator].Item` 精确等于 `Elem` 或可经 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 转为 `Elem`；脱糖为 `for (__item in s) { implOf[B, ListLiteralBuilder].__list_push__(__b, __item); }`（见 [`iter-for-in`](#iter-for-in)）；
    3. 返回 `implOf[B, ListLiteralBuilder].__list_finish__(__b)`，整体类型为 `T`，地点分类恒为 `Rvalue`。
- **字典形态与自定义字典协议路径**（明确字典 `["k": v, ...]` 或字典纯展开 `[m1..., m2...]`）：
  - **无上下文期望类型**：默认绑定上层标准库 `Map[K, V]`（经 [`type-stdlib-bridge`](02-types-and-conversions.md#type-stdlib-bridge) 桥接语言项锚定，不受局部同名 `Map` 遮蔽影响）。从全部普通键值对 `k: v` 与全部展开项（须为实现 `std.core.Iterable` 且迭代元素类型为 2 元组 `tuple[K_i, V_i]` 的容器，或元素为 2 元组的编译期参数包）中**分别独立推导 `K` 与 `V`**（各自要求所有具体类型一致，未定型数字字面量按该唯一具体数值类型定型并校验范围，全为未定型数字字面量时按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型），随后统一按 `Map[K, V]` 的 `FromMapLiteral` 协议脱糖；
  - **有上下文期望类型 `T`**：要求 `T` 实现 `FromMapLiteral`，令 `B = implOf[T, FromMapLiteral].Builder`、`Key = implOf[B, MapLiteralBuilder].Key`、`Value = implOf[B, MapLiteralBuilder].Value`；
  - **静态容量下界 `cap: usize`**：普通 `k: v` 各贡献 `1`、定长 `array[tuple[K_i, V_i], N_i]` 展开贡献 `N_i`、参数包展开贡献 `packLen(...)`、其余运行期变长 `Iterable` 展开贡献 `0`（静态和溢出 `usize` 报编译错误）；
  - **脱糖与求值序**：
    1. `var __b: B = implOf[T, FromMapLiteral].__map_builder__(cap);`
    2. 按源码从左到右顺序依次处理每一项（每项严格求值一次）：
       - 普通键值对 `k: v`：先对 `k` 按 `Key` 双向检查并求值一次，再对 `v` 按 `Value` 双向检查并求值一次（均允许触发 `conv-implicit`），调用 `implOf[B, MapLiteralBuilder].__map_insert__(__b, k, v);`；
       - 编译期参数包展开：每项须为 2 元组 `tuple[K_i, V_i]`（`K_i` / `V_i` 分别可转为 `Key` / `Value`），按包序解构并调用 `__map_insert__`；
       - 其他展开项 `m...`：要求 `m` 实现 **`std.core.Iterable`** 且其迭代元素类型 `Item` 为 2 元组 **`tuple[K_i, V_i]`**（`K_i` / `V_i` 分别满足 `Key` / `Value`，允许触发 `conv-implicit`）；脱糖为 `for ((__k, __v) in m) { implOf[B, MapLiteralBuilder].__map_insert__(__b, __k, __v); }`；
    3. 返回 `implOf[B, MapLiteralBuilder].__map_finish__(__b)`，整体类型为 `T`，地点分类恒为 `Rvalue`；
  - **重复键覆盖语义**：按从左到右顺序依次调用 `__map_insert__`，标准库 `Map[K, V]` 及常规字典实现遵守**后出现的重复键覆盖先出现的键**契约。
- **纯展开形态 `[s1..., s2...]` 的列表 / 字典判定规则**：
  - **有上下文期望类型 `T`**：`T` 为 `array` / `slice` 或仅实现 `FromListLiteral` 时按列表路径处理；仅实现 `FromMapLiteral` 时按字典路径处理；若 `T` **同时实现了 `FromListLiteral` 与 `FromMapLiteral`**，纯展开形式因语法无列表/字典区分标记直接报协议歧义错误；
  - **无上下文期望类型**：
    1. 若全部展开项均为定长 `array[U, N_i]` 或编译期参数包展开，且不含实现 `FromMapLiteral` 的类型 → 按**内置定长数组展开合并**推导为 `array[T, N]`（故 `array[tuple[string, i32], 2]` 合并结果仍为 `array`，不误判为 `Map`）；
    2. 否则，若至少一项为实现了 `FromMapLiteral` 且实现了 `Iterable`（`Item` 为 `tuple[K_i, V_i]`）的字典类型，且其余全部展开项均为 `Iterable`（`Item` 为 `tuple[K_j, V_j]`）或 2 元组参数包 → 按**字典展开合并**默认绑定标准库 `Map[K, V]`；
    3. 其余组合（例如无期望类型时直接展开运行期变长 `slice` / `List`，或混排非 2 元组数组与字典）直接报编译错误（需构造 `List` 等动态容器时须提供上下文期望类型）。

#### 5. 编译期求值与常量段优化边界

- 协议脱糖产物为常规静态/实例方法调用与 `for-in` 循环：在运行期表达式中构造动态堆容器（如 `Map[K, V]`、`List[T]`）于运行期执行初始化；在 `comptime` 上下文（如 `comptime const`）中，若目标类型及其 Builder 协议方法满足编译期求值且最终结果满足 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)（如纯值静态查找表 `struct`），可在编译期完成构造并直接物化至 `.rodata`（动态 GC 堆容器允许在编译期求值过程内临时使用，但受 `ct-materialize` 禁止直接物化到运行期）。
- 在不改变可观测副作用顺序与运行期 as-if 语义的前提下，后端 / 降低阶段可将协议脱糖中连续的纯编译期常量元素或键值对合并为 `.rodata` 常量表并以循环调用 `__list_push__` / `__map_insert__`，以控制大字面量的代码体积。

```ink
// 1. 可变集合复用自身作为 Builder（class 按 iface-class-ref-self 以 self 兑现 ref self）
template[T: type]
public class MyList : ListLiteralBuilder, FromListLiteral {
    assoc Elem = T;
    assoc Output = Self;
    assoc Builder = Self;

    public static func __list_builder__(capacity: usize) -> MyList[T] { return MyList[T].withCapacity(capacity); }
    public func __list_push__(self, value: T) -> void { self.push(value); }
    public func __list_finish__(self) -> MyList[T] { return self; }
}

// 2. 不可变集合通过独立轻量 struct Builder 在 __list_finish__ 时冻结
template[T: type]
public struct FrozenListBuilder : ListLiteralBuilder {
    assoc Elem = T;
    assoc Output = FrozenList[T];
    var buf: MyList[T];

    public func __list_push__(ref self, value: T) -> void { self.buf.push(value); }
    public func __list_finish__(ref self) -> FrozenList[T] { return FrozenList[T].freeze(self.buf); }
}

template[T: type]
extend FrozenList[T] : FromListLiteral {
    assoc Builder = FrozenListBuilder[T];
    public static func __list_builder__(capacity: usize) -> FrozenListBuilder[T] {
        return FrozenListBuilder[T](buf = MyList[T].withCapacity(capacity));
    }
}

func literalDemo(xs: slice[i32], extra: Map[string, i32]) -> void {
    const a: MyList[i32] = [1, xs..., 4];             // OK: 经 FromListLiteral 脱糖，零中间堆中转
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
  - **`class` 与运行期存在类型 `interface`**：测试 `expr` 的动态类型是否为 `TargetType`（支持派生 `class` 向下转型、子接口与跨 `interface` 动态测试）；若静态可证明必不可能成立（如对存在类型测值类型、或对 `#[final]` 类测无关类/未实现接口），按静态不可达 / 类型错误诊断（见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)）；
  - **可空类型 `?T`**：当 `expr == null` 且 `TargetType` 为非可空类型时恒返回 `false`；非空时对解包后的内层值 `T` 执行类型测试（故对任意 `?T` 均允许 `opt is T` 作为非空判定并接入 [`flow-smart-cast`](#flow-smart-cast)）。
- **编译期 `type` 值 `T is U`**：
  - 在编译期求值为 `bool`：`T == U` 恒为 `true`（自反性）；`U` 为 `class` 时测试 `T` 是否为 `U` 或其派生类；`U` 为 `interface` 时先测试 `T` 是否实现了目标接口头 `Iface`（去掉命名关联类型绑定后的接口，如 `Iterator`、`Converter[i32]`、`JsonCodec`；未实现时直接返回 `false`）；若已实现且 `U` 带命名关联类型绑定（如 `T is Iterator[Item = i32]`、`User is JsonCodec[Output = string]`），按**接口限定投影**同步校验对应关联类型相等 **`implOf[T, Iface].Assoc == ExpectedType`**（如 `implOf[T, Iterator].Item == i32`、`implOf[User, JsonCodec].Output == string`），而不走无接口限定的裸投影 `T.Assoc`（避免 `T` 同时实现多个含同名 `assoc` 的接口时触发歧义错误，见 [`conv-explicit-cast`](02-types-and-conversions.md#conv-explicit-cast) 与 [`iface-disambig`](06-oop-and-interfaces.md#iface-disambig)）。

---

## 2. `for-in` 迭代协议

### iter-for-in

**基于 `Iterable` / `Iterator` 的脱糖协议** `[DONE]`

- `for (binding in expr)` 统一基于归属 **`std.core`** 的迭代器接口协议（见 [`type-builtin-range`](02-types-and-conversions.md#type-builtin-range)）脱糖（编译器在语义阶段通过内部语言项表绑定 `std.core` 中的 `Iterable` / `Iterator` 并降级为普通方法调用，见 [`arch-sema-core-items`](architecture.md#arch-sema-core-items)）：
  - 被迭代对象实现 `Iterable` 协议：`assoc Iter : Iterator; func __iter__(const ref self) -> Self.Iter;`；
  - 迭代器对象实现 `Iterator` 协议：`assoc Item; func __next__(ref self) -> ?Self.Item;`；
  - 循环每轮调用 `__next__()`：返回 `null` 时正常结束循环，非空时解包并绑定至循环变量。
- 内置 `array[T, N]`、`slice[T]`、`mut_slice[T]` 以及有下界 `Range` 族（`Range[T]`、`RangeInclusive[T]`、`RangeFrom[T]`，见 [`type-builtin-range`](02-types-and-conversions.md#type-builtin-range)）由 **`std.core`** 在包内通过 `extend ... : Iterable` 实现上述协议（因 `Iterable` 定义在 `std.core` 包内，天然满足包级孤儿规则 [`extend-orphan`](06-oop-and-interfaces.md#extend-orphan)，且随默认加载的 `std.core` 全局可见，无需调用点显式 `import`；无下界 `RangeTo[T]` / `RangeToInclusive[T]` / `RangeFull` 不实现 `Iterable`）；后端优化阶段可将已知核心 / 内置类型的迭代循环内联为计数循环。

---

## 3. 模式匹配与分支表达式结果类型

### match-exhaustiveness

**`match` 顺序首个命中与运行期 `MatchExpr` / `MatchStmt` 统一强制穷尽** `[DONE]`

- **按源码顺序首个命中（运行期与编译期通用）**：所有 `match`（含运行期 `MatchExpr` / `MatchStmt` 与编译期 `comptime match`）均按源码顺序自上而下依次试配各分支，首个模式匹配且可选 `MatchGuard` 求值为 `true` 的分支被选中并立即停止后续匹配；因此前置具体模式与后置通配兜底（如 `1 => 10, _ => 20`）天然共存，不要求各分支模式互斥。
- **运行期 `MatchExpr` 与 `MatchStmt` 均强制要求静态穷尽（Exhaustive）**：若静态分析发现存在未覆盖的可能值，一律报编译错误（编译期 `comptime match` 的具体值匹配、分支级拼接先展平及全形态零命中报错规则见 [`ct-match`](08-comptime-and-metaprog.md#ct-match)，不要求对 scrutinee 静态类型全值域做静态穷尽证明）。
  - **有效位型前提**：静态穷尽性建立在被匹配值（及其递归嵌套字段）满足各自类型有效位型不变量的前提下——对封闭 `enum` 而言，覆盖全部已声明变体即视为完整穷尽，不要求额外编写 `_` 兜底分支；若外部代码跨 FFI 或裸指针边界违约传入未声明判别值，直接按 [`layout-ffi-validity`](09-layout-and-ffi.md#layout-ffi-validity) 属未定义行为（UB）。
- 通配兜底分支按语法位置分别书写：
  - **`MatchStmt`**（分支体为 `NonDeclStmt`，支持代码块）：不关心的分支可写作 `_ => {}`；
  - **`MatchExpr`**（分支体仅允许单个 `Expr`，不支持 `Block`）：无论源码直接书写还是经 `$(Expr)` 分支拼接展开后，均要求至少包含 1 个分支（见 [`meta-quote-splice`](08-comptime-and-metaprog.md#meta-quote-splice)）；兜底分支必须给出类型兼容的表达式，例如 `_ => 0`、`_ => null`（结果为 `?T` 时）或 `_ => ()`（结果为零大小占位类型 `tuple[]` 时，见 [`type-void`](02-types-and-conversions.md#type-void)）；对 0 变体空枚举执行零分支消除统一使用语句型 `MatchStmt`。

### match-guard-or-reach

**`MatchGuard`、Or-pattern、剩余解构唯一性与不可达分支** `[DONE]`

- **守卫分支不计静态覆盖（运行期）**：带有 `MatchGuard`（`if (cond)`）的分支在运行期穷尽性分析中视为不保证命中，不可单独承担覆盖证明；守卫求值为 `false` 时释放本次模式绑定并顺延试配下一分支（`comptime match` 的编译期守卫求值与短路规则见 [`ct-match`](08-comptime-and-metaprog.md#ct-match)）。
- **Or-pattern 绑定一致性**：`P1 | P2` 要求所有备选子模式引入**完全相同的绑定变量名集合、可变性与一致的静态类型**。
- **剩余项唯一性约束**：每个 `ArrayPattern`、`ParenOrTuplePattern`、`PathPattern`（`PatternArgList`）以及变量 / 循环解构 `TupleBinding` 中，**最多允许出现 1 个剩余项 `...`**（在数组、元组与位置载荷枚举模式中可位于头、中、尾任意位置，按前后固定元素个数唯一切分）；范围模式（`RangeOrLiteralPattern` / `PathPattern` 范围形态）写出的端点须求值为编译期有序标量常量。
- **不可达分支诊断**：运行期 `match` 中已被前置无守卫模式完全覆盖的分支产生静态诊断（警告或错误，默认告警）；`comptime match` 仅因当前编译期值已被前置分支命中而未选中的后续分支不产生不可达告警（见 [`ct-match`](08-comptime-and-metaprog.md#ct-match)）。

### match-pattern-semantics

**模式绑定方式、解构目标、`rest...` 类型与特殊类型匹配** `[DONE]`

- **按值绑定**：所有模式绑定（`var x`、`const x`、`x: T`、`rest...`）均按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 按值拷贝绑定至分支局部变量，修改 `var` 模式绑定不影响原被匹配变量。
- **`ArrayPattern` 与 `rest...` 类型**：适用于 `array[T, N]`、`slice[T]` 与 `mut_slice[T]`：
  - 匹配定长 `array[T, N]` 时（设模式固定元素个数为 `k`）：无 `...` 时要求 `k == N`，含 `...` 时要求 `k <= N`，且 `rest` 静态类型为定长子数组 **`array[T, N - k]`**（按值拷贝，不引入 `IsStackOnly` 借用）；
  - 匹配 `slice[T]` 时 `rest` 为 `slice[T]`；匹配 `mut_slice[T]` 时 `rest` 为 **`mut_slice[T]`**（均按 [`escape-static-checks`](03-memory-and-ownership.md#escape-static-checks) 继承原切片借用来源）。
- **`TuplePattern` 与 `TupleBinding` 的 `rest...` 类型**：按前后固定元素数唯一切分剩余段——剩余 0 项为 `tuple[]`、1 项为 `tuple[T]`、多项为 `tuple[T1, ...]`。
- **`PathPattern` 枚举与结构体解构范围**：
  - **无载荷 `enum` 变体**（声明不带 `(...)`，如 `case Cancel;`）：仅允许无括号 `EnumName.Variant` 匹配，禁止附加 `(...)`（含 `EnumName.Variant()` 与 `EnumName.Variant(...)`）；
  - **位置载荷 `enum` 变体**（含普通位置载荷、变参展开载荷 `case Invoke(Args...)` 与 0 元位置载荷变体 `case Invoke();`）：必须使用带括号 `EnumName.Variant(...)` 匹配（禁止省略括号写作 `EnumName.Variant`）；0 元位置载荷变体支持 `EnumName.Variant()`、`EnumName.Variant(...)` 与 `EnumName.Variant((var|const)? args...)`；任意位置载荷变体均支持至多 1 个剩余项（匿名 `...` 或具名 `(var | const)? rest...`，标记可选且默认不可变），可位于头、中、尾任意位置并按前后固定模式数唯一切分，具名剩余项 `rest` 的静态类型与 `TuplePattern` 严格一致——剩余 0 项为 `tuple[]`、1 项为 `tuple[T]`、多项为 `tuple[T1, ...]`（按值拷贝绑定至分支局部变量）；
  - **命名载荷 `enum` 变体**：必须使用带括号 `EnumName.Variant(...)` 匹配，支持按 `field = pat` 命名匹配（未列出字段仅允许在末尾使用**匿名** `...` 忽略，禁止使用具名 `rest...`），亦支持全位置顺序匹配（按上述位置载荷规则支持匿名 `...` 或具名 `rest...`）；禁止在同一 `PathPattern` 中混用位置项与命名项；
  - **`struct` / `class` 具名字段解构**：允许通过 `TypeName(field = pat, ...)` 解构可见字段（全部字段须使用 `name = pat` 命名形式，未列出字段须在末尾以**匿名** `...` 显式忽略，禁止使用具名 `rest...`；0 字段 `struct` / `class` 允许 `TypeName()` 或 `TypeName(...)`），遵守 [`basic-vis-default`](01-basic-concepts.md#basic-vis-default) 可见性。
- **浮点与空枚举匹配**：浮点字面量及范围模式按 IEEE 754 有序比较匹配（`NaN` 不匹配任何具体数值或范围），浮点 `match` 永不因范围拼接视为穷尽，须提供通配兜底 `_`；0 变体空枚举 `enum Empty {}` 在**语句型运行期 `MatchStmt`（`match (e) {}`）**中 0 分支即满足穷尽性，且该语句静态不可落出（发散，其后控制流路径视为不可达，无需在非 `void` 函数末尾补充伪 `return`）；表达式型 `MatchExpr` 仍要求至少 1 个分支（见 [`match-exhaustiveness`](#match-exhaustiveness)）。

### branch-result-type

**运行期 `MatchExpr` 与 `IfExpr` 的共同结果类型规则** `[DONE]`

本规则仅适用于运行期 `MatchExpr` 与 `IfExpr`；`ComptimeMatchExpr` / `ComptimeIfExpr` 仅对命中分支做语义检查（各分支可异类型，见 [`gen-two-phase`](07-generics.md#gen-two-phase) 与 [`ct-match`](08-comptime-and-metaprog.md#ct-match)），不适用本规则。

- **有上下文期望类型 `E`（双向检查模式）**：
  - 将 `E` 下推至每个分支表达式；
  - 要求每个分支均满足 `E`（允许触发 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 隐式转换白名单转换为 `E`）；
  - 整体表达式静态类型为 `E`。
- **无上下文期望类型（推导模式）**：按以下四条确定性规则依次统一各分支结果类型 `R`：
  1. **同类型**：全部分支静态类型相同，则 `R` 为该类型（全为 `void` 时结果亦为 `void`，仅可用于 [`type-void`](02-types-and-conversions.md#type-void) 允许的 `void` 表达式上下文）；
  2. **未定型数字字面量定型**：若分支中仅包含未定型数字字面量与唯一具体数值类型 `T`（同属整型或同属浮点型），未定型字面量按 `T` 定型并执行编译期范围 / 溢出校验，结果为 `T`；若全为未定型整数字面量则默认定型为 `i64`，全为未定型浮点字面量则默认定型为 `f64`；不同具体数值类型之间（如 `i32` 与 `i64`、`i64` 与 `f64`）遵循 [`conv-numeric-explicit`](02-types-and-conversions.md#conv-numeric-explicit) 直接报错；
  3. **可空合并（`T` / `?T` / `null`）**：若分支仅由 `null`、类型 `T`（或可经规则 2 定型为 `T` 的未定型字面量）与 `?T` 组成（`T` 非 `void`），则统一提升为 `?T`（仅自动包装一层；若仅含未定型数字字面量与 `null`，字面量先取默认类型 `i64` / `f64` 再包装，如 `if (c) 5 else null` 推导为 `?i64`）；全部分支均为 `null` 且无期望类型时报编译错误；
  4. **其余异类型分支**：类继承多态、接口存在类型向上转型、`array[T, N]` 与 `slice[T]` / `mut_slice[T]`、`ptr[T]` 与 `const_ptr[T]`、不同匿名 `lambda` 闭包等在无上下文期望类型时**不做隐式公共超类型推导或隐式装箱 / 擦除**，直接报分支类型不一致错误，要求通过变量标注、函数签名或显式 `cast[T](...)` 提供期望类型。

---

## 4. 控制流类型收窄（Smart Cast）

### flow-smart-cast

**控制流类型收窄（Smart Cast）** `[DONE]`

编译器通过过程内流敏感状态（内部通道见 [`arch-sema-hir-hooks`](architecture.md#arch-sema-hir-hooks)）对满足条件的可空解包与动态类型测试执行控制流类型收窄，遵循以下确定性规则：

- **可收窄目标边界（仅限当前函数 / 闭包内的独立局部绑定）**：
  - **始终稳定（不发生失效）**：局部 `const` 变量、不可变模式 / 循环绑定、闭包按值捕获 `[x]` / `[x = expr]`（在闭包体内恒为只读 `ConstPlace`），以及 `class` 实例方法的 `self`（浅绑定不可重绑定且运行期动态类型不可变）；
  - **路径内稳定（无持久可写别名，遇直接写或同步 `ref` 调用立即失效）**：在其整个声明作用域内（含嵌套块、循环体、闭包与 `defer`）**从未**被取地址 `&x`（含隐式退化为 `const_ptr`）且**从未**被闭包以 `[ref x]` / `[ref alias = x]` 捕获的局部 `var` 变量、可变模式 / 循环绑定以及按值形参（按 [`place-category`](03-memory-and-ownership.md#place-category) 为 `MutablePlace`）；
  - **禁止直接收窄的目标**：在其声明作用域内任意位置出现 `&x` 或 `[ref x]` / `[ref alias = x]` 持久可写别名的可变局部绑定、`ref` / `const ref` 形参、非 `class` 的 `ref self` / `const ref self`、`[ref]` / `[const ref]` 闭包捕获、模块全局变量、`static var`、成员字段路径（`obj.field`）、数组 / 切片下标（`a[i]`）、指针解引用（`*p`）及其他复合表达式一律**不做控制流自动收窄**（彻底规避预存别名、逃逸指针、循环回边与跨调用间接改写导致的健全性漏洞；如需收窄，先以 `const v = x;` 拍取不可变快照，或使用 `match` / `?.` / `??` / `dynCast` / `checkCast`）。
- **触发谓词与收窄结果**：
  1. **判空谓词（`x != null` / `x == null`）**：对 `?T` 类型局部绑定 `x`，`x != null` 的真路径将 `x` 收窄为解包一层后的内层类型 `T`（对多层 `??U` 收窄为 `?U`）；`x == null` 与之真假路径互补（假路径将 `x` 收窄为 `T`）；
  2. **类型测试谓词（`x is TargetType` / `x !is TargetType`）**：按 [`op-type-test-is`](#op-type-test-is)，`x is TargetType` 的真路径将 `x` 收窄为 `TargetType`（统一覆盖 `class` 向下转型、存在类型 `interface` 向下转型 / 跨接口测试，以及可空 `?T` 的 `opt is T` / `opt is Derived` 同步去空并收窄为非空 `TargetType`）；`x !is TargetType` 与之真假路径互补（假路径将 `x` 收窄为 `TargetType`）；`x is TargetType` 的假路径（及 `x !is TargetType` 的真路径）不做反向否定收窄，保留原有静态类型；
  3. **跨接口与连续收窄**：Ink 不引入交集类型，若 `x` 经 `x is I2` 或多次 `is` 连续收窄，在当前区间内按最新收窄目标类型 `TargetType` 解析成员（如需同时使用多个不相关接口视图，另行绑定局部 `const` 或使用 `match`）。
- **逻辑组合与控制流传播**：
  - **布尔运算符短路传播**：`!cond` 交换 `cond` 的真 / 假路径收窄事实；`lhs && rhs` 将 `lhs` 的真路径事实立即传播至 `rhs`，整体真路径合并两侧真路径事实；`lhs || rhs` 将 `lhs` 的假路径事实立即传播至 `rhs`，整体假路径合并两侧假路径事实；
  - **条件分支与守卫后路径**：
    - `IfStmt` 与 `IfExpr` 的条件真路径事实生效于 `then` 分支，假路径事实生效于 `else` / `else if` 分支；
    - 当 `if (cond)` 的 `then` 分支全部路径静态不可落出（经 `return`、`break`、`continue` 或对空枚举的零分支 `MatchStmt` 终止）时，`cond` 的假路径事实传播至该 `if` 之后的后续语句（对称地，`else` 分支静态不可落出时，真路径事实传播至后续语句）；
    - `while (cond)` 与 `for (...; cond; ...)` 的条件真路径事实生效于循环体入口；`MatchGuard`（`if (cond)`）的真路径事实生效于该匹配分支体；
  - **路径汇合（Join）**：多个可达分支汇合后，仅保留在全部可达前驱路径上同时成立且收窄目标类型一致的事实，其余恢复为原声明静态类型。
- **收窄视图地点约束、借用传播与失效规则**：
  - **收窄视图读取与可变边界**：收窄后的局部绑定仅按收窄类型提供只读视图与成员访问（`class` 实例仍可按 [`place-const-ref-view`](03-memory-and-ownership.md#place-const-ref-view) 修改其 `var` 字段）；**禁止**将收窄后的变量按目标类型直接传入可写 `ref TargetType` 形参、调用值类型 `ref self` 方法或通过 `&x` 取目标类型裸指针（避免破坏 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref) 严格类型不变性及双槽存在类型 / 可空槽位布局；对 `var s: ?MyStruct` 原地调用 `ref self` 见 [`op-optional-chain`](#op-optional-chain) 的 `s?.mutMethod()`）；收窄解包结果均按 [`escape-static-checks`](03-memory-and-ownership.md#escape-static-checks) 保留原绑定的借用来源；
  - **直接修改与同步 `ref` 调用失效**：对已收窄的未取别名可变局部绑定 `var x`（或按值形参），一旦执行直接赋值 / 复合赋值 / 元组解构赋值（赋值右侧先按赋值前的收窄类型检查，左侧目标按原声明静态类型检查），或按原声明类型绑定至可写 `ref` 形参 / `ref self` 方法，该变量的收窄自该点之后**立即失效**并恢复为原声明静态类型（因 [`mem-quadrant`](03-memory-and-ownership.md#mem-quadrant) 第 3 条禁止对 `ref` 形参取 `&`、[`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref) 限定 `[ref]` 闭包为 `IsStackOnly` 且匿名类型不可拼写、[`ffi-abi`](09-layout-and-ffi.md#ffi-abi) 禁止 C ABI 声明 `ref` 形参，同步 `ref` 调用无法带出活过调用期的持久可写别名，调用结束后重新判空 / `is` 可建立新收窄）；
  - **循环体保守预检**：若 `while` / `do-while` / `for` 循环体内任意可达路径对外部已收窄的局部 `var x` 存在上述写操作或同步 `ref` 绑定，则外层带入的收窄在循环条件（`do-while` 尾条件与 `for` 步进 / 条件）及整个循环体内预先失效；
  - **跨闭包捕获与 `defer` 边界**：
    - **闭包**：按值捕获 `[x]` 在闭包构造点按当前已收窄类型拷贝捕获（闭包体内为只读 `ConstPlace`）；按只读引用捕获 `[const ref x]` / `[const ref alias = x]` 始终按原声明静态类型绑定底层槽位、不继承外层收窄（且因 [`mem-quadrant`](03-memory-and-ownership.md#mem-quadrant) 第 3 条禁止对引用捕获取 `&`，不构成可写别名）；按可变引用捕获 `[ref x]` / `[ref alias = x]` 按上述目标边界直接使 `x` 整作用域不参与自动收窄；闭包体内部建立的收窄不向外层泄漏；
    - **`defer`**（见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)）：`defer` 体内读取外层**始终稳定**绑定（局部 `const` 等）时保留该 `defer` 注册点的收窄类型；访问外层可变局部绑定（局部 `var`、可变模式 / 循环绑定、按值形参）时按原声明静态类型访问底层栈槽、不继承外层收窄；因 `defer` 仅在离开所属词法块 `B` 时执行，若 `B` 内任一可达 `defer` 体内对外层可变局部绑定 `x` 存在写操作或同步 `ref` 绑定，则无论 `x` 的收窄是在该 `defer` 之前还是之后（但在离开 `B` 之前）建立的，该 `defer` 在 `B` 内部正常顺序语句路径上不提前触发失效，而在**离开 `B` 之后的全部外层后续控制流路径**上统一使 `x` 的收窄失效；`defer` 体内部建立的收窄不向外层泄漏。
- **补充解包与转型手段**：除控制流自动收窄外，可空解包与运行期类型匹配亦支持 `match` 中带类型的绑定模式 `v: T`、可选链 `?.`、空合并 `??` 以及显式转型原语 `dynCast[T](x)` / `checkCast[T](x)`（见 [`op-nullable-ops`](#op-nullable-ops)、[`op-optional-chain`](#op-optional-chain) 与 [`conv-explicit-cast`](02-types-and-conversions.md#conv-explicit-cast)）。

```ink
func smartCastDemo(opt: ?i32, shape: Shape) -> i32 {
    if (opt != null && opt > 0) {
        const f = lambda[opt]() => opt + 1;   // OK: 按值捕获构造点已收窄的 i32
        _ = f();
    }
    if (shape !is Circle) {
        return 0;
    }
    const r = shape.radius;                   // OK: 提前退出守卫后 shape 收窄为 Circle
    var cur: ?i32 = opt;
    if (cur == null || cur == 0) {
        return cast[i32](r);
    }
    const v: i32 = cur;                       // OK: 短路 || 假路径合并使 cur 收窄为 i32
    cur = null;                               // OK: 赋值目标按原声明类型 ?i32 检查，此后收窄失效
    // const bad: i32 = cur;                  // Error: cur 已恢复为 ?i32
    return v;
}
```
