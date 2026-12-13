# 05. 运算符协议、可空运算、迭代、模式匹配与控制流 `[DONE]`

本册定义用户自定义类型的双下划线运算符重载协议、`string` 内建运算与 `std.core.ToString` 拼接脱糖协议、内置类型默认 `==`/`!=`、数组/切片下标越界与 `Range` 切片、可空类型内建运算（`== null` / `?.` / `??`）、`for-in` 迭代器脱糖协议、普通 `for` 循环执行序/作用域/条件省略/`continue` 步进与运行期循环静态发散规则、模式匹配穷尽性/求值快照一致性与运行期分支表达式统一结果类型规则，以及控制流类型收窄（Smart Cast）。

- **前置参考**：[01-basic-concepts.md](01-basic-concepts.md)（抽象执行序）、[02-types-and-conversions.md](02-types-and-conversions.md)（`void` 边界、字面量定型与隐式转换白名单）、[03-memory-and-ownership.md](03-memory-and-ownership.md)（地点分类与借用来源传播）、[04-calls-and-lifecycle.md](04-calls-and-lifecycle.md)（`defer` LIFO 清理与闭包捕获）、[06-oop-and-interfaces.md](06-oop-and-interfaces.md)（`interface` 与 `extend`）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`SimpleStmt`、`NullCoalesceExpr`、`PostfixExpr`、`ForStmt`、`WhileStmt`、`DoWhileStmt`、`LabeledLoopStmt`、`BreakStmt`、`ContinueStmt`、`MatchStmt`、`MatchExpr`、`MatchGuard`、`IfExpr`、`Pattern`）

---

## 1. 运算符重载协议（`__*__`）

### op-protocol-table

**双下划线保留协议与脱糖规则** `[DONE]`

内置标量类型（整数、浮点、布尔等）的运算由编译器原生处理（整数规则见 [`arith-int-wrapping`](02-types-and-conversions.md#arith-int-wrapping)–[`arith-int-shift`](02-types-and-conversions.md#arith-int-shift)）；用户自定义类型（含经由 `extend` 扩展的类型）通过实现双下划线保留协议方法支持运算符重载，语义层将其脱糖为常规方法调用：

| 运算符分类 | 语法形式 | 协议方法名 | 约定说明 |
| :--- | :--- | :--- | :--- |
| 二元算术 | `+` `-` `*` `/` `%` | `__add__` `__sub__` `__mul__` `__div__` `__mod__` | 首参 `const ref self`（`class` 须用 `self`） |
| 二元位运算 | `&` `\|` `^` `<<` `>>` | `__bitand__` `__bitor__` `__bitxor__` `__shl__` `__shr__` | 同上 |
| 一元运算 | `+a` `-a` `~a` | `__pos__` `__neg__` `__bitnot__` | 单参 `const ref self`（`class` 须用 `self`） |
| 复合赋值 | `+=` `-=` `*=` `/=` `%=` `&=` `\|=` `^=` `<<=` `>>=` | `__iadd__` `__isub__` `__imul__` `__idiv__` `__imod__` `__ibitand__` `__ibitor__` `__ibitxor__` `__ishl__` `__ishr__` | 优先查找原地修改版本（`ref self` / `class` 的 `self`，返回 `void`）；未定义时回退至对应二元 `__op__`，单次求值与读写顺序严格遵循 [`op-compound-assign`](#op-compound-assign) |
| 相等比较 | `==` `!=` | `__eq__` | 首参 `const ref self`（`class` 须用 `self`），返回 `bool`；`!=` 自动脱糖为 `!a.__eq__(b)`；与 `null` 比较为内置规则，不调用 `__eq__` |
| 顺序比较 | `<` `<=` `>` `>=` | `__lt__` `__le__` `__gt__` `__ge__` | 首参 `const ref self`（`class` 须用 `self`），四个独立协议方法，各自返回 `bool` |
| 成员包含 | `x in c` / `x !in c` | `__contains__` | 首参 `const ref self`（`class` 须用 `self`），接收单参 `x`，返回 `bool`；`!in` 自动脱糖为 `!c.__contains__(x)` |
| 下标访问 | `a[k]` / `a[k] = v` | `__getitem__` / `__setitem__` | `__getitem__(const ref self, k) -> V`（`class` 须用 `self`；普通值位置返回 `Rvalue`）；`__setitem__(ref self, k, v) -> void`（`class` 须用 `self`；直接位于 `=` / `op=` 顶层左侧时作为特殊的可写回下标目标，见 [`place-category`](03-memory-and-ownership.md#place-category) 与 [`op-compound-assign`](#op-compound-assign)） |

- **优先级与结合方向**：所有内置与重载运算符均遵循 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf) Step 9 的统一优先级与结合性——普通二元运算符（`||`、`&&`、`|`、`^`、`&`、`<<`/`>>`、`+`/`-`、`*`/`/`/`%`）与后缀操作均为**左结合**（例如 `10 - 3 - 2` 分组为 `(10 - 3) - 2`、`16 / 4 / 2` 分组为 `(16 / 4) / 2`、`x << 2 >> 1` 分组为 `(x << 2) >> 1`），`??` 与前缀一元运算符为**右结合**，比较运算符（含 `is`/`!is`/`in`/`!in`）与范围运算符（`..`/`..=`）**不可链式结合**；结合方向仅决定表达式树分组结构，与左右操作数的运行期求值顺序（见 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order)）相互独立。

### op-compound-assign

**复合赋值的单次求值语义与读取/写回顺序** `[DONE]`

复合赋值语句 `lhs op= rhs`（对应 BNF `SimpleStmt` / `AssignOp`）禁止简单复制 `lhs` AST 展开，必须严格遵守单次求值与确定性从左到右执行序（与 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order) 联动）：

- **赋值目标约束**：`lhs` 必须为真实可变地点 `MutablePlace` 或直接处于赋值顶层的自定义下标可写回目标 `c[k]`（不得为 `ConstPlace`、一般 `Rvalue`、匿名忽略位 `_`、元组解构目标，或经自定义下标派生的链式值类型成员 / 嵌套下标如 `c[k].x += v`，见 [`place-category`](03-memory-and-ownership.md#place-category)；若 `c[k]` 返回 `class` 引用，其 `var` 字段 `c[k].field` 本身属堆对象 `MutablePlace`，按真实可变地点处理）；对于自定义下标可写回目标 `c[k] op= v`，容器 `c` 必须同时支持可读 `__getitem__` 与可写 `__setitem__`，且满足 `__setitem__` 的接收者可变性约束（值类型容器 `c` 须为 `MutablePlace`，`class` 容器按浅绑定允许 `ConstPlace` / `MutablePlace` / `Rvalue`）。
- **左值子表达式单次求值保证**：`lhs` 中的基址表达式、成员访问路径、指针解引用及全部下标表达式（例如 `a[next()] += v` 中的 `a` 与 `next()`）**必须且仅求值一次**，不因回退二元协议而重复求值或读写不同元素。
- **确定性三步执行顺序（左到右）**：
  1. **定位左值（一次）**：从左到右求值 `lhs` 的基址、成员路径、指针解引用及下标表达式各一次；
  2. **求值右值（一次）**：求值右操作数 `rhs` 一次得到 `rhs_val`；
  3. **执行读取、运算与写回**：
     - **真实可变地点 `MutablePlace`**（局部/全局变量、可变字段、`*ptr`、内置 `array`/`mut_slice` 元素）：定位到目标存储槽 `slot`；若元素为内置标量或定义了对应原地协议 `__iop__`（`ref self` / `class` 的 `self`），直接对 `slot` 原地执行运算；若为 `string` 的 `+=`，则从该 `slot` 读取旧值 `old`，按 [`op-builtin-eq-string`](#op-builtin-eq-string) 计算拼接结果并写回同一 `slot`；否则从该 `slot` 读取旧值 `old`，计算 `res = old.__op__(rhs_val)`，再写回同一 `slot`；
     - **自定义下标协议（`__getitem__` / `__setitem__`）**：第 1 步仅缓存容器对象引用与下标值 `(base, key)`（不跨 `rhs` 求值保留元素裸地址，避免 `rhs` 副作用引发容器扩容悬垂）；第 3 步依次执行 `var tmp = base.__getitem__(key)` → 若元素类型定义了 `__iop__` 则对 `tmp` 原地调用 `tmp.__iop__(rhs_val)`，否则计算 `tmp = tmp + rhs_val` / `tmp.__op__(rhs_val)`（`string` 的 `+=` 走 [`op-builtin-eq-string`](#op-builtin-eq-string)） → 调用 `base.__setitem__(key, tmp)` 写回。

```ink
// a[next()] += compute() 等价语义（next() 仅执行一次，且早于 compute()）：
// 1. 内置数组 / mut_slice：缓存基址与 idx = next() -> 求值 r = compute() -> 读/改/写回同一槽位 a[idx]
// 2. 自定义下标容器：缓存 base 与 key = next() -> 求值 r = compute() -> var tmp = base.__getitem__(key); tmp = ...; base.__setitem__(key, tmp);
```

### op-nullable-ops

**可空类型内建运算（`== null`、`?.`、`??`）与布尔条件约束** `[DONE]`

- **嵌套可空不自动合并**：`??T` 保留两层可空包装，`null` 字面量始终代表最外层为空（单层隐式包装见 [`conv-implicit-nullable`](02-types-and-conversions.md#conv-implicit-nullable)）。
- **判空不走 `__eq__`**：`x == null` 与 `x != null` 属于内置语义规则，不要求底层类型 `T` 实现 `__eq__`（见 [`op-protocol-table`](#op-protocol-table)）。
- **条件类型与逻辑短路求值**：`if`、`while`、`match` 守卫以及逻辑运算符（`&&`、`||`、`!`）的条件/操作数静态类型必须严格为 `bool`，**禁止** `if (x)` 形式的隐式可空判断；`&&` 与 `||` 严格采用从左到右短路求值。
- **可选链（`?.`）**：完整语法形态、短路传播与括号边界、参数/下标求值时机及 `void` 返回规则见 [`op-optional-chain`](#op-optional-chain)。
- **空合并（`??`）**：
  - 左侧操作数静态类型必须为可空类型 `?T`（对非可空类型使用 `??` 报编译错误；孤立 `null ?? b` 仅在右侧可定型或有上下文期望类型时合法，无期望类型时直接取定型后的 `b` 类型，未定型数字表达式按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型，`null ?? null` 无期望类型时直接报错）；右侧 `b` 不得为 `void`；
  - 对左侧执行短路判空——非空时解包一层返回内层值（不求值 `b`；当整体结果类型为 `?T` 或经双向期望类型需要单层包装时保留该非空值），为空时才求值右侧 `b`；
  - **结果类型规则**：
    - **有上下文期望类型 `E`（双向检查模式）**：将 `E` 下推至解包后内层类型 `T`（按 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 检查能否转为 `E`）与右侧 `b` 检查，整体静态类型为 `E`（例如 `x: ??i32` 时，`const y: ??i32 = x ?? null;` 与 `const z: ?i32 = x ?? null;` 均合法）；
    - **无上下文期望类型（推导模式，按优先级依次匹配）**：
      1. **优先解包为内层类型 `T`**：将解包后的内层类型 `T` 作为期望类型下推检查右侧 `b`（由此支持未定型数字表达式按 `T` 定型、无标注形参 `lambda` 按 `T = func(...) -> R` 推导参数类型，见 [`closure-type-inference`](04-calls-and-lifecycle.md#closure-type-inference)）；若 `b` 为 `T` 或可经 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 转为 `T`（对嵌套可空 `??U`，内层 `T = ?U`，故 `b` 为 `?U`、`U` 或 `null` 均优先命中本条，使 `var y = x ?? null;` 推导为 `?U` 以完成单层解包），整体结果类型为 `T`；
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
| `a?.m(arg())` | 无括号，同链传播 | **不求值**（短路跳过） | `m` 返回非 `void` 的 `R` 时，结果为 `?R`（若 `R` 已是可空类型则保持不变）；`m` 返回 `void` 时，结果为 `void` |
| `(a?.m)(arg())` | **是**（括号终止短路） | 不合法（编译期报类型错误） | 括号内 `a?.m` 独立产出可空结果 `?Fn`（若 `m` 是方法而非函数字段则先因方法不可脱离调用取值而报错），外层普通调用 `(arg())` 不能直接作用于 `?Fn`；如需可选调用须显式写作 `(a?.m)?.(arg())` |
| `fn?.(arg())` | 无括号 | **不求值**（短路跳过） | `fn` 须为可空可调用类型；返回非 `void` 的 `R` 时结果为 `?R`（若 `R` 已是可空类型则保持不变）；返回 `void` 时结果为 `void` |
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

  - **返回 `void` 的可选调用**：当可选链最终步为返回 `void` 的方法或函数调用（如 `a?.log(msg())`、`fn?.(arg())`）时，整条可选链表达式的静态类型为 **`void`**（而非被 [`type-void`](02-types-and-conversions.md#type-void) 禁止的 `?void`，亦不转为 `?tuple[]`）；因此可直接用于表达式语句、`-> void` 函数中的 `return expr;` 以及单表达式箭头体 `lambda(...) => expr`，同时天然禁止绑定到变量、接入 `??` 或继续追加后续后缀。
- **地点分类、接收者隔离、防重叠借用与借用传播**：
  - 任何包含 `?.` 的可选链表达式**结果**恒为 **`Rvalue`**（见 [`place-category`](03-memory-and-ownership.md#place-category)），**禁止**作为 `=` / 复合赋值左值（如 `a?.b = v;`、`a?.[i] += 1;`）、`ref` 实参或 `&` 取地址目标；
  - **非内联间接目标的先快照后求值语义**：当 `?.` 解包可空间接引用、原生指针、胖指针或可调用值（`?MyClass`、`?string`、`?ptr[T]`、`?const_ptr[T]`、`?Interface`、`?func(...) -> R`、可空闭包，以及用于下标 `s?.[idx]` 的 `?slice[T]` / `?mut_slice[T]`）时，在判非空后、**早于后续下标与实参求值**，先将解包后的对象引用、裸指针或胖指针按值快照至独立栈临时槽位（其中 `class` / `string` 的 `obj_ptr`、`interface` 的 `data_ptr`、闭包的 `env_ptr` 与切片 `ptr` 均按 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi) 由 StackMap 保活与随迁），再执行后续求值与调用：
    - `?MyClass` 按 `class` 浅绑定语义调用 `self` 方法（经快照后的 `MyClass` 引用继续访问其非空 `var` 字段并调用 `ref self`，如 `h?.pos.mutPos()`，指向 GC 堆对象的非可空内联槽位，合法且零拷贝）；
    - `?ptr[T]` 按单层自动解引用对快照指针指向的非空目标 `*raw` 调用 `ref self` / `const ref self` / `self`（外围 `p = null` 不影响目标原生内存；原生内存自身寿命仍遵循 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）；`?const_ptr[T]` 目标为 `ConstPlace`，禁止 `ref self`；
    - `?Interface` 调用接口 `ref self` 方法时遵循 [`iface-class-ref-self`](06-oop-and-interfaces.md#iface-class-ref-self) 要求外围可空接收者为 `MutablePlace`，非空分支先按值快照 `{data_ptr, vtable_ptr}` 至栈槽再经虚表以 `data_ptr` 分派（底层恒为 GC `class` 且接口默认实现禁止 `self = ...` 重绑定，不受外围置 `null` 影响）；
    - `?slice[T]` / `?mut_slice[T]` 仅在执行下标访问（如 `s?.[idx]`、`s?.[idx].mutMethod()`）时属间接缓冲跳转；若调用定义于 `slice` / `mut_slice` 自身上的 `ref self` 扩展方法原地改写 `{ptr, len}` 槽位，则按下方可空值类型内联借用规则约束。
  - **可空值类型原地调用 `ref self` 的无别名静态边界**：当 `?.` 解包可空**值类型** `?T`（`?Struct`、`?Enum`、`?Union`、`?Array`、`?Tuple`、标量 `?T`、多层 `??U`、调用自身 `ref self` 扩展方法的 `?slice` / `?mut_slice`，以及未静态限定为 `class` / 存在类型 / 原生指针的泛型 `?T`）并**直接或仅沿非可空内联投影**（内嵌 `var` 字段 `.field`、元组元素 `.0`、定长数组下标 `[idx]`、编译期成员投影 `.$(name)`）原地借用该 `?T` 槽位内部载荷调用 `ref self` 方法时（如 `a?.mutPos()`、`a?.nested.mutPos()`、`a?.[i].mutPos()`），必须同时满足以下全部三条静态条件，否则报编译错误：
    1. **独立无持久可写别名的可变局部绑定**：该 `?.` 的直接左操作数 `a` 必须是当前函数 / 闭包内的独立可变局部绑定（局部 `var` 变量、按值形参、按值拷贝产出的 `match` / 循环 `var` 绑定，含 [`ct-for`](08-comptime-and-metaprog.md#ct-for) 路径 B 的 `var` 绑定），且在其整个声明作用域内（含嵌套块、循环体、闭包与 `defer`）**从未**被取地址 `&a`（含隐式退化为 `const_ptr`）且**从未**被闭包以 `[ref a]` / `[ref alias = a]` 捕获；因此，**`class` 字段（`h.opt?.mutPos()`）、结构体 / 元组字段（`s.opt?.mutPos()`）、嵌套可选链内层（`a?.b?.mutPos()`）、数组 / 切片元素（`arr[i]?.mutPos()`）、指针解引用（`(*p)?.mutPos()`）、模块全局变量 / `static var`、`ref` / `const ref` 形参、引用捕获、`ct-for` 引用别名、`ConstPlace` 与 `Rvalue` 一律禁止**借此原地调用 `ref self`；
    2. **无同链及同表达式重叠可变绑定**：当前可选链内部任意后续下标或实参子表达式中（如 `a?.bad(a)`、`a?.mutPos(reset(a))`、`a?.[reset(a)].mutPos()`），以及在 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order) 尚未固定一般子表达式求值序前提下所在同一非短路复合表达式中任何未受短路定序保护的同级子表达式内（如 `take2(reset(a), a?.mutPos())`），均**禁止**将 `a` 绑定至可写 `ref` 形参或 `ref self`；
    3. **非未对齐投影**：若内联投影链经过 `#[packed]` 字段（如 `optPacked?.inner.mutPos()`），继续受 [`layout-packed`](09-layout-and-ffi.md#layout-packed) 禁止原地借用。
    - 满足上述全部条件时，在非空分支中**零拷贝直接原地借用** `a` 的内层载荷槽位调用 `ref self`（不产生隐式拷贝）；不满足时须由调用方显式通过 `match` 拷贝解包修改后回写（`match (h.opt) { var v: S => { v.mutPos(); h.opt = v; } null => {} }`），或对需跨引用共享原地修改的可变状态改用 `class` / `?ptr[T]`；
    - 若可选链先从可空值类型 `?Outer` 的载荷中读出独立间接句柄（`class` 引用、`ptr[T]` 或 `mut_slice[T]`）再对跳转后的非可空目标调用 `ref self`（如 `h.opt?.owner.pos.mutPos()`、`h.opt?.raw.mutPos()`、`h.opt?.buf[0].mutPos()`），该 `ref self` 借用的并非 `h.opt` 的内联载荷槽位，按下方只读 / 按值快照规则提取独立句柄后正常合法。
  - **可空值类型 `?.` 的只读与按值操作（`const ref self`、按值 `self`、成员读取与定长数组下标）**：
    - 当左侧操作数 `a` 静态可证明在本次求值与调用期间不可被改写——即 `a` 属于 [`flow-smart-cast`](#flow-smart-cast) 的独立不可变局部绑定（局部 `const` 等），或满足上方第 1–2 条的无持久可写别名且无同表达式重叠 `ref` 绑定的局部可变绑定——且未经过 `#[packed]` 字段投影（[`layout-packed`](09-layout-and-ffi.md#layout-packed) 仍禁止对 `#[packed]` 字段直接调用 `const ref self`）时，允许**零拷贝直接绑定**内层载荷调用 `const ref self`；
    - 对其余可能被外围别名改写的可空值类型接收者（如 `h.opt?.read()`、`GlobalOpt?.read()`、`a?.read(reset(a))`、`a?.read(a)` 或临时右值 `(makeOpt())?.read()`，仍受 `layout-packed` 约束），判非空后**先于后续下标与实参求值**将解包后的值 `T` 按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 按值拷贝至独立栈临时槽位（由 StackMap 追踪其内部 GC 引用），再求值实参并绑定 `self` / `const ref self` 或读取成员，防止外围槽位被实参或回调置 `null` 导致载荷失效；
  - 借用来源按 [`escape-static-checks`](03-memory-and-ownership.md#escape-static-checks) 从基值传播。

```ink
struct Point {
    public var x: f32;
    public var y: f32;
    public func mutPos(ref self) -> void { self.x = 10.0; }
    public func setX(ref self, v: f32) -> void { self.x = v; }
    public func readX(const ref self) -> f32 { return self.x; }
    public func bad(ref self, ref slot: ?Point) -> void { slot = null; self.x = 1.0; }
}

class Holder {
    public var pos: ?Point = null;
    public var raw: ?ptr[Point] = null;
}

func resetPoint(ref slot: ?Point) -> f32 {
    slot = null;
    return 0.0;
}

func optionalChainRefSelfDemo(h: Holder) -> void {
    var p: ?Point = Point(x = 1.0, y = 2.0);
    p?.mutPos();                                     // OK: 无持久可写别名的独立局部 var，零拷贝原地修改
    _ = p?.readX();                                  // OK: 无别名局部 var，零拷贝只读绑定
    // p?.bad(p);                                    // Error: op-optional-chain（同链实参重叠 ref 绑定 p）
    // p?.setX(resetPoint(p));                       // Error: op-optional-chain（实参求值期重叠 ref 绑定 p）

    var aliased: ?Point = Point(x = 1.0, y = 2.0);
    const aliasPtr: ptr[?Point] = &aliased;
    // aliased?.mutPos();                            // Error: op-optional-chain（作用域内存在 &aliased 持久别名）

    _ = h.pos?.readX();                              // OK: 可能被别名的字段只读调用，先拷贝 Point 至独立栈临时再调用
    h.raw?.mutPos();                                 // OK: ?ptr[Point] 先快照裸指针再自动解引用调用，零拷贝
    // h.pos?.mutPos();                              // Error: op-optional-chain（class 字段非独立局部绑定，禁止原地 ref self）
    match (h.pos) {                                  // OK: 显式拷出修改后回写
        var v: Point => { v.mutPos(); h.pos = v; }
        null => {}
    }
    _ = (aliasPtr, resetPoint(h.pos));
}
```

### op-builtin-eq-string

**`string` 内建运算、`std.core.ToString` 拼接脱糖与内置类型默认 `==` / `!=` 语义** `[DONE]`

`std.core` 定义零依赖公开文本格式化协议接口 **`ToString`** 并随隐式 Prelude 软预声明可见（符号归属与消歧见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)，已知语言项锚定与脱糖管线见 [`arch-sema-core-items`](architecture.md#arch-sema-core-items)）：

```ink
// 归属 std.core（软预声明进隐式 Prelude）
public interface ToString {
    func toString(const ref self) -> string;
}
```

- **`std.core.ToString` 协议契约与内置实现**：
  - **对象安全与继承传递**：`ToString` 不含关联类型、不含泛型方法且不含独立 `Self`，同时满足 [`iface-object-safety`](06-oop-and-interfaces.md#iface-object-safety) 与 [`iface-self-inheritance`](06-oop-and-interfaces.md#iface-self-inheritance) 的非 `Self` 依赖条件——既可用于静态泛型约束 `where (T is ToString)`，亦可用作运行期存在类型；按 [`iface-class-ref-self`](06-oop-and-interfaces.md#iface-class-ref-self)，值类型与内置类型以 `public func toString(const ref self) -> string` 兑现，`class` 以 `public func toString(self) -> string` 兑现并自动沿 `class` 单继承链传递给派生类（派生类可通过 `#[override]` 覆写）；
  - **`std.core` 内置类型实现与确定性格式契约（运行期与 `comptime` 严格一致）**：因 `ToString` 定义于 `std.core` 包内，按包级孤儿规则（[`extend-orphan`](06-oop-and-interfaces.md#extend-orphan)），`std.core` 为以下内置类型提供全局一致的 `ToString` 实现（其余类型——包括 `?T`、`ptr[T]`、`const_ptr[T]`、`array`、`slice` / `mut_slice`、`tuple`、`func(...) -> R`、未显式实现 `ToString` 的用户自定义类型及 `IsComptimeOnly` 纯编译期类型——**不**默认实现 `ToString`）：
    1. **全部内置整型**（`i8`–`i64`、`u8`–`u64`、`isize`、`usize`）：规范十进制 ASCII 表示（`0` 为 `"0"`，负数带前导 `'-'`，无前导零、无正号 `'+'` 与分隔符，如 `-42` → `"-42"`、`255` → `"255"`）；
    2. **内置浮点**（`f32`、`f64`）：与区域设置（Locale）无关的确定性 IEEE 754 规范文本表示（`NaN` → `"NaN"`、`+Inf` → `"inf"`、`-Inf` → `"-inf"`，保留 `-0.0` 负号，有限值采用最短可无损往返十进制表示，运行期与 `comptime` 输出严格一致）；
    3. **`bool`**：`true` → `"true"`、`false` → `"false"`；
    4. **`char`**：该单个 Unicode 标量值的合法 UTF-8 字符串；
    5. **`string`**：恒等返回自身（不产生额外堆分配）。
- **`string` 内建 / `std.core` 核心运算**：
  - **`==` / `!=`**：按 **UTF-8 字节内容值相等**比较（不比较 GC 对象地址）；
  - **`<` / `<=` / `>` / `>=`**：按 UTF-8 / Unicode 码点字典序比较；
  - **`+` / `+=`（字符串拼接与 `ToString` 单向脱糖）**：
    - **仅限左操作数为 `string`（严格单向，不引入隐式转换）**：当且仅当左侧 `lhs` 静态类型（展开透明 `using` 别名后）为 `string` 时触发本规则；内置标量 `+` **不**接受右侧 `string`（例如 `i + "_ITEM"` 报类型错误，须显式写作 `i.toString() + "_ITEM"` 或 `"" + i + "_ITEM"`）；本规则专属 `string` 的 `+` / `+=` 运算，**不**在 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 白名单中新增 `T → string` 隐式转换（向期望 `string` 的变量、形参或返回值传入 `i32` 仍直接报类型错误），且禁止通过 `extend string` 定义 `__add__` / `__iadd__` 覆写或劫持内建 `string` 拼接语义；
    - **`string + string` 直连快路径**：当 `rhs` 静态类型为 `string` 时直接执行内建字符串拼接，不调用 `ToString.toString`；
    - **`string + rhs`（`rhs` 非 `string`）协议脱糖**：不对 `rhs` 下推 `string` 期望类型——若 `rhs` 为未定型数字表达式（如 `"ITEM_" + 1`、`"ITEM_" + (1 + 2)`、`"PI=" + 3.14`），先在该位置按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型落地（`comptime_int` → `i64` 且校验 `[i64.MIN, i64.MAX]` 范围，`comptime_float` → `f64`；孤立 `null` 与 `void` 表达式直接报编译错误）；令 `rhs` 的静态类型为 `T`，要求静态满足 `T is std.core.ToString`（经 [`arch-sema-core-items`](architecture.md#arch-sema-core-items) 的 `WellKnownItems` 锚定，不受局部同名 `ToString` 遮蔽影响；泛型模板内遵循 [`gen-two-phase`](07-generics.md#gen-two-phase) 于实例化点校验），随后脱糖为 `lhs` 与 **`implOf[T, std.core.ToString].toString(rhs)`** 的内建字符串拼接（使用接口限定投影避免多接口同名 `toString` 歧义，实参绑定遵循 [`iface-class-ref-self`](06-oop-and-interfaces.md#iface-class-ref-self)、[`call-param-const-ref`](04-calls-and-lifecycle.md#call-param-const-ref) 与 [`layout-packed`](09-layout-and-ffi.md#layout-packed)）；结果类型为 `string`、地点分类为 `Rvalue`；
    - **`+=` 复合赋值**：`string` 为不可变对象且无原地 `__iadd__`，对 `MutablePlace` 或自定义下标 `string` 目标执行 `s += rhs` 时按 [`op-compound-assign`](#op-compound-assign) 单次求值左值位置与右值，按上述规则完成拼接后写回同一槽位；
    - **统一左结合**：遵循 [`op-protocol-table`](#op-protocol-table) 的左结合规则，`"ITEM_" + 1 + 2` 分组为 `("ITEM_" + 1) + 2`（求值为 `"ITEM_12"`），需先执行数值加法时显式加括号写作 `"ITEM_" + (1 + 2)`（求值为 `"ITEM_3"`）；
    - **运行期与 `comptime` 一致性**：运行期分配新不可变 GC `string`；`comptime` 期由 `ComptimeEvaluator` 统一求值（含 `std.core` 及用户自定义 `ToString` 实现），拼接结果可直接按 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 物化为单个 `.rodata` 静态串，原生支撑 `$("async_" + m.name)`、`$("ITEM_" + i)` 等编译期名称构造；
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

```ink
struct ItemId : ToString {
    public const code: i32;
    public func toString(const ref self) -> string {
        return "ID#" + self.code;             // OK: string + i32 经 std.core.ToString 脱糖
    }
}

func stringConcatDemo(i: i32, opt: ?i32) -> string {
    var s: string = "ITEM_" + i;              // OK: 脱糖为 "ITEM_" + implOf[i32, std.core.ToString].toString(i)
    s += "_";                                 // OK: string + string 直连快路径
    s += ItemId(code = i);                    // OK: 自定义 struct 实现 ToString
    const a: string = "ITEM_" + 1 + 2;        // OK: 左结合 -> ("ITEM_" + 1) + 2 == "ITEM_12"
    const b: string = "ITEM_" + (1 + 2);      // OK: 括号内先求 comptime_int(3)，落地 i64 -> "ITEM_3"
    // const bad1: string = i + "_ITEM";      // Error: 仅单向支持 string + rhs，内置整型 + 不接受 string
    // const bad2: string = "OPT_" + opt;     // Error: ?i32 未默认实现 ToString
    // const bad3: string = i;                // Error: conv-implicit 禁止 i32 隐式转换为 string
    _ = (a, b, opt);
    return s;
}
```

### op-indexing-slicing

**数组 / 切片下标、越界陷阱与 `Range` 6 族切片语义** `[DONE]`

针对编译器内置连续序列类型（`array[T, N]`、`slice[T]`、`mut_slice[T]`），单元素下标与 `Range` 6 族切片（对应 [`type-builtin-range`](02-types-and-conversions.md#type-builtin-range)）遵循以下确定性规则：

- **单元素下标（`seq[idx]`）**：
  - **下标类型严格仅限 `usize`**：禁止隐式将有符号整型或其他宽度无符号整型用作下标（未定型整数表达式如 `arr[0]`、`arr[1 + 2]` 经 [`conv-implicit-literal`](02-types-and-conversions.md#conv-implicit-literal) 自动定型为 `usize`，负值或超界表达式如 `arr[-1]`、`arr[1 - 2]` 在编译期直接报范围错误）；
  - **地点分类**：`MutablePlace` 的 `array[T, N]` 与 `mut_slice[T]` 下标产出 `MutablePlace`，`ConstPlace` 的 `array[T, N]` 与 `slice[T]` 下标产出 `ConstPlace`，**`Rvalue` 的 `array[T, N]` 下标（如 `[1, 2, 3][0]`、`makeArr()[i]`）产出 `Rvalue`**（见 [`place-category`](03-memory-and-ownership.md#place-category)）；
  - **确定性越界检查**：运行期校验 `idx < len`，越界触发**确定性运行期陷阱**（底层映射见 [`arch-sema-target`](architecture.md#arch-sema-target)）；显式 `comptime` 求值上下文下越界报**编译错误**；普通运行期表达式中的常量越界下标遵循 [`arith-comptime-vs-fold`](02-types-and-conversions.md#arith-comptime-vs-fold) 的 as-if 原则（允许发静态告警，保留运行期陷阱，不得阻断静态不可达分支）。需要绕过边界检查时显式使用 `std.core` 的 `getUnchecked(i)` 或原生指针 `ptr[T]`。
- **`Range` 6 族切片（`seq[range]`）**：
  - **范围端点类型**：6 种 `Range` 形态（`Range[usize]`、`RangeInclusive[usize]`、`RangeFrom[usize]`、`RangeTo[usize]`、`RangeToInclusive[usize]`、`RangeFull`）的端点类型必须为 `usize`（对直接位于下标内的 `RangeExpr` 如 `arr[1..3]`、`arr[0..(1 + 2)]`，下标上下文按 [`type-builtin-range`](02-types-and-conversions.md#type-builtin-range) 下推期望端点 `usize` 自动定型；若先将 `1..3` 提取为无类型标注局部变量 `const range = 1..3;`，该绑定已按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 落地为 `Range[i64]`，直接用于 `arr[range]` 报类型不匹配错误，须显式标注 `const range: Range[usize] = 1..3;`）；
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

为同时支持可变集合、不可变集合（构造后冻结）以及运行期变长展开 `...`，`std.core` 定义以下 4 个公开协议接口（符号归属见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)，绑定与脱糖管线见 [`arch-sema-core-items`](architecture.md#arch-sema-core-items)）：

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
  - **对象安全、`Self` 依赖继承边界与泛型限制**：上述协议仅在上下文提供**具体目标类型**（或受 `where (C is FromListLiteral)` / `where (C is FromMapLiteral)` 约束的模板类型参数 `C`）时激活；不对含未定模板参数的泛型期望类型（如未显式指定 `T` 的 `List[T]`）反向反推协议实现，亦禁止以 `From*Literal` 自身作为运行期存在类型构造字面量。因 `FromListLiteral` / `FromMapLiteral` 在关联类型上界 `ListLiteralBuilder[Output = Self]` / `MapLiteralBuilder[Output = Self]` 中引用独立 `Self`，二者均属于 [`iface-self-inheritance`](06-oop-and-interfaces.md#iface-self-inheritance) 定义的 **`Self` 依赖接口**，**不随 `class` 继承自动传递给派生集合类**（派生集合类如需支持集合字面量构造，须为自身显式实现对应 `From*Literal` 协议并返回派生类实例）。

#### 2. 上下文期望类型分派与空字面量规则

设上下文期望类型经 [`type-alias-using`](02-types-and-conversions.md#type-alias-using) 透明展开后为 `E`：若 `E` 为单层可空 `?U`（`U` 非 `void` 且非再次可空的 `??W`，遵循 [`conv-implicit-nullable`](02-types-and-conversions.md#conv-implicit-nullable) 仅自动包装一层，不解包多层 `??W`），先按目标类型 `U` 构造集合再自动包装一层为 `?U`；否则目标类型即 `T = E`。

- **内置优先**：当目标类型 `T` 为编译器内置 `array[ElemT, N]`、`slice[ElemT]` 或 `mut_slice[ElemT]` 时，恒走内置规则（内置类型不实现 `FromListLiteral`）。
- **空集合字面量 `[]` 与 `[:]`**：
  - **无上下文期望类型**：**直接报编译错误**。对于 `[]` 无法推导元素类型 `T`；对于 `[:]`，**即使语法上对应字典形态且默认容器指向标准库 `Map`，仍因缺少任何键值样本、无法推导泛型参数 `K` 与 `V` 而报编译错误**（例如 `var a = [];` 与 `var m = [:];` 均非法）；
  - **有上下文期望类型 `T`**：
    - `[]`：`T` 为 `array[ElemT, 0]` 时产出空数组（`N != 0` 报长度不匹配）；`T` 为 `slice[ElemT]` 或 `mut_slice[ElemT]` 时直接产出规范空切片 `{null, 0}`（静态寿命、无局部栈借用，见 [`escape-slice-raw-ptr`](03-memory-and-ownership.md#escape-slice-raw-ptr)）；`T` 实现 `FromListLiteral`（令 `B = implOf[T, FromListLiteral].Builder`）时脱糖为 `var __b: B = implOf[T, FromListLiteral].__list_builder__(0); implOf[B, ListLiteralBuilder].__list_finish__(__b)`；其余类型报类型错误；
    - `[:]`：`T` 实现 `FromMapLiteral`（如 `Map[K, V]` 或自定义字典，令 `B = implOf[T, FromMapLiteral].Builder`）时脱糖为 `var __b: B = implOf[T, FromMapLiteral].__map_builder__(0); implOf[B, MapLiteralBuilder].__map_finish__(__b)`；其余类型（含 `array` / `slice`）报类型错误。

#### 3. 重复序列字面量 `[v; N]`

- `N` 必须为编译期 `usize` 常量；无论 `N` 是否为 `0`，**`v` 均严格求值一次**（即使 `N == 0` 仍求值一次以保留副作用并丢弃结果；`N > 0` 时按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 拷贝复用 `N` 次）。
- **目标分派**：
  - **无上下文期望类型**：按 `v` 的定型结果 `T`（未定型数字表达式按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型）产出 `array[T, N]`；
  - **期望 `array[ElemT, M]`**：要求 `N == M`（不等报长度不匹配），`v` 按 `ElemT` 双向检查（允许触发 [`conv-implicit`](02-types-and-conversions.md#conv-implicit)）并产出 `array[ElemT, N]`；
  - **期望 `slice[ElemT]`**：先按 `array[ElemT, N]` 构造，再按 [`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr) 转为 `slice[ElemT]`（运行期受 [`escape-temp-array-slice`](03-memory-and-ownership.md#escape-temp-array-slice) 约束，仅限完整调用语句实参位置；`comptime const` 下按 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 提升至 `.rodata`；`mut_slice[ElemT]` 禁止接收非空临时数组）；
  - **期望实现 `FromListLiteral` 的目标类型 `T`**：令 `B = implOf[T, FromListLiteral].Builder`、`Elem = implOf[B, ListLiteralBuilder].Elem`；`v` 按 `Elem` 双向检查（允许触发 `conv-implicit`）；脱糖为 `var __b: B = implOf[T, FromListLiteral].__list_builder__(N);` → 求值一次 `const __v: Elem = v;`（即使 `N == 0` 仍求值一次以保留副作用并丢弃结果）→ 循环 `N` 次调用 `implOf[B, ListLiteralBuilder].__list_push__(__b, __v);` → `implOf[B, ListLiteralBuilder].__list_finish__(__b)`。

#### 4. 列表形态、字典形态与展开合并（`...`）

- **内置数组 / 只读切片路径**（无期望类型的明确列表形态与数组纯展开，或期望类型为 `array[ElemT, N]` / `slice[ElemT]` 的列表 / 纯展开形态）：
  - 允许普通元素 `e` 与展开项 `s...` 任意交错出现；每个普通元素贡献编译期长度 `1`，每个展开项要求为定长 `array[U, N_i]`（贡献长度 `N_i`）或编译期值参数包 / 模板值参数包展开（贡献长度 `packLen(...)`，见 [`gen-packs-and-value-params`](07-generics.md#gen-packs-and-value-params)；禁止在内置定长数组 / 切片字面量中展开编译期长度未知的 `slice[T]`、`mut_slice[T]` 或运行期 `Iterable`）；
  - 总长度按编译期 `usize` 精确求和为 **`N = M + sum(N_i)`**（`M` 为普通元素个数），加法溢出或与期望 `array[ElemT, ExpectedN]` 长度不等时直接报编译错误（见 [`arith-comptime-vs-fold`](02-types-and-conversions.md#arith-comptime-vs-fold)）；
  - 全部元素统一至同一元素类型 `ElemT`：有期望类型时每项按 `ElemT` 双向检查（允许触发 [`conv-implicit`](02-types-and-conversions.md#conv-implicit)）；无期望类型时所有具体元素类型须一致，未定型数字表达式按该唯一具体数值类型定型并做范围校验（全为未定型数字表达式时按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型）；若总长度为 `0` 且包含至少一个带具体元素类型的 `array[T, 0]` 展开则产出 `array[T, 0]`，若全部为 `0` 长度参数包且无期望类型则与 `[]` 同样报无法推导元素类型错误；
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
  - **无上下文期望类型**：默认绑定上层标准库 `Map[K, V]`（经 [`type-stdlib-bridge`](02-types-and-conversions.md#type-stdlib-bridge) 桥接语言项锚定，不受局部同名 `Map` 遮蔽影响）。从全部普通键值对 `k: v` 与全部展开项（须为实现 `std.core.Iterable` 且迭代元素类型为 2 元组 `tuple[K_i, V_i]` 的容器，或元素为 2 元组的编译期参数包）中**分别独立推导 `K` 与 `V`**（各自要求所有具体类型一致，未定型数字表达式按该唯一具体数值类型定型并校验范围，全为未定型数字表达式时按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型），随后统一按 `Map[K, V]` 的 `FromMapLiteral` 协议脱糖；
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

#### 5. 编译期求值与跨期物化边界

- 协议脱糖产物为常规静态/实例方法调用与 `for-in` 循环：在运行期表达式中构造动态堆容器（如 `Map[K, V]`、`List[T]`）于运行期执行初始化；在 `comptime` 上下文（如 `comptime const`）中，若目标类型及其 Builder 协议方法满足编译期求值且最终结果满足 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)（如纯值静态查找表 `struct`），可在编译期完成构造并物化至 `.rodata`（动态 GC 堆容器允许在编译期求值过程内临时使用，但受 `ct-materialize` 禁止直接物化到运行期；常量段合并优化见 [`arch-sema-core-items`](architecture.md#arch-sema-core-items)）。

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
  - **`class` 与运行期存在类型 `interface`**：测试 `expr` 的动态类型是否为 `TargetType`（支持派生 `class` 向下转型、子接口与跨 `interface` 动态测试；当 `TargetType` 为 `interface` 时，须满足对象安全条件 [`iface-object-safety`](06-oop-and-interfaces.md#iface-object-safety)，禁止对非对象安全接口及 [`iface-self-inheritance`](06-oop-and-interfaces.md#iface-self-inheritance) 定义的 `Self` 依赖接口执行运行期 `is` 测试）；若静态可证明必不可能成立（如对存在类型测值类型、或对 `#[final]` 类测无关类/未实现接口），按静态不可达 / 类型错误诊断（见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)）；
  - **可空类型 `?T`**：当 `expr == null` 且 `TargetType` 为非可空类型时恒返回 `false`；非空时对解包后的内层值 `T` 执行类型测试（故对任意 `?T` 均允许 `opt is T` 作为非空判定并接入 [`flow-smart-cast`](#flow-smart-cast)）。
- **编译期 `type` 值 `T is U`**：
  - 在编译期求值为 `bool`：`T == U` 恒为 `true`（自反性）；`U` 为 `class` 时测试 `T` 是否为 `U` 或其派生类；`U` 为 `interface` 时先按 [`iface-self-inheritance`](06-oop-and-interfaces.md#iface-self-inheritance) 测试 `T` 是否实现了目标接口头 `Iface`（去掉命名关联类型绑定后的接口，如 `Iterator`、`Converter[i32]`、`JsonCodec`；对派生 `class`，基类实现的非 `Self` 依赖接口自动满足，而基类实现的 `Self` 依赖接口不随继承传递，除非 `T` 自身显式实现；未实现时直接返回 `false`）；若已实现且 `U` 带命名关联类型绑定（如 `T is Iterator[Item = i32]`、`User is JsonCodec[Output = string]`），按**接口限定投影**同步校验对应关联类型相等 **`implOf[T, Iface].Assoc == ExpectedType`**（如 `implOf[T, Iterator].Item == i32`、`implOf[User, JsonCodec].Output == string`），而不走无接口限定的裸投影 `T.Assoc`（避免 `T` 同时实现多个含同名 `assoc` 的接口时触发歧义错误，见 [`conv-explicit-cast`](02-types-and-conversions.md#conv-explicit-cast) 与 [`iface-disambig`](06-oop-and-interfaces.md#iface-disambig)）。

---

## 2. 循环控制流与 `for-in` 迭代协议

### iter-for-in

**基于 `Iterable` / `Iterator` 的脱糖协议与循环绑定类型推导顺序** `[DONE]`

- `for (binding in expr)` 基于 `std.core` 的 `Iterable` / `Iterator` 协议（见 [`type-builtin-range`](02-types-and-conversions.md#type-builtin-range)，脱糖管线见 [`arch-sema-core-items`](architecture.md#arch-sema-core-items)）执行迭代：
  - 被迭代对象实现 `Iterable` 协议：`assoc Iter : Iterator; func __iter__(const ref self) -> Self.Iter;`；
  - 迭代器对象实现 `Iterator` 协议：`assoc Item; func __next__(ref self) -> ?Self.Item;`；
  - 循环每轮调用 `__next__()`：返回 `null` 时正常结束循环，非空时按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 按值拷贝解包并绑定至当轮独立的局部循环变量（普通运行期 `for-in` 文法层不接受 `ref` / `const ref`，显式零拷贝别名绑定仅限语句级 `comptime for` 路径 B，见 [`ct-for`](08-comptime-and-metaprog.md#ct-for)）。
- 内置 `array[T, N]`、`slice[T]`、`mut_slice[T]` 以及有下界 `Range` 族（`Range[T]`、`RangeInclusive[T]`、`RangeFrom[T]`）由 `std.core` 提供 `Iterable` 实现（无下界 `RangeTo[T]` / `RangeToInclusive[T]` / `RangeFull` 不实现 `Iterable`，详见 [`type-builtin-range`](02-types-and-conversions.md#type-builtin-range)）。
- **循环绑定类型标注与迭代源推导顺序（运行期 `for-in` 与 `comptime for` 统一）**：
  - **省略类型标注或仅部分标注的解构绑定**（如 `for (i in expr)`、`for ((a: i32, b) in expr)`）：先按无期望类型正向推导 `expr` 得到 `Item = implOf[implOf[SourceTy, Iterable].Iter, Iterator].Item`（例如 `for (i in 0..10)` 中 `0..10` 落地为 `Range[i64]`，`i` 推导为 `i64`），再按 `Item` 检查并绑定各循环变量；
  - **显式标注完整循环绑定类型 `ElemE`**（含单绑定 `for (i: T in expr)` / `for (var i: T in expr)` / `for (const i: T in expr)`，以及各分量均显式标注类型且不含未标注剩余项的元组解构如 `for ((a: i32, b: u8) in expr)`，对应 `ElemE = tuple[i32, u8]`）：
    1. **对内置透明字面量迭代源执行受限期望元素类型下推**：
       - **有下界 `RangeExpr`**（剥离括号后直接为 `a..b`、`a..=b` 或 `a..`）：令 `Target = U`（若 `ElemE` 经透明 `using` 展开后为单层可空 `?U` 且 `U` 非再次可空）或 `Target = ElemE`；若 `Target` 为可迭代内置整型或 `char`（见 [`type-builtin-range`](02-types-and-conversions.md#type-builtin-range)），将 `Target` 下推作为该 `RangeExpr` 的期望端点类型（两端点按 `Target` 定型并执行编译期范围校验；若任一端点已为不同具体数值类型则仍按 [`conv-numeric-explicit`](02-types-and-conversions.md#conv-numeric-explicit) 报编译错误）；
       - **列表 / 重复数组字面量**（剥离括号后直接为 `[]`、`[e1, ...]` 或 `[v; N]`，排除明确字典 `["k": v]` 与 `[:]`）：将 `ElemE` 下推作为元素期望类型按 [`op-collection-literal`](#op-collection-literal) 构造定长 `array[ElemE, N]`（`[]` 构造 `array[ElemE, 0]`，执行 0 轮）；
    2. **其余所有迭代源一律正向推导（不做泛型或接口反推）**：当 `expr` 为局部变量、切片、函数 / 方法调用、自定义 `Iterable` 容器或其他一般表达式时，先独立推导 `expr` 的 `Item` 类型，再按 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 校验 `Item → ElemE`（故 `for (b: Base in derivedSlice)`、`for (x: ?i32 in intSlice)` 均合法，而 `const r = 0..10; for (i: i32 in r)` 因 `r` 已落地为 `Range[i64]` 仍报禁止隐式窄化错误）。

```ink
func forInTypingDemo(arr: mut_slice[i32], deriveds: slice[Derived]) -> void {
    for (i: i32 in 0..10) { _ = i; }                   // OK: 下推 i32，0..10 定型为 Range[i32]
    for (i: usize in 0..5) { arr[i] = 0; }             // OK: 下推 usize，0..5 定型为 Range[usize]，可直接下标
    for (i: ?i32 in 0..4) { _ = i; }                   // OK: 剥离单层 ? 下推 i32，产出 Range[i32] 后单层包装为 ?i32
    for (i: u8 in 0..=255) { _ = i; }                  // OK: RangeInclusive[u8] 安全遍历至 u8.MAX
    for (x: i32 in [1, 2, 3]) { _ = x; }               // OK: 下推 i32 构造 array[i32, 3]
    for ((a: i32, b: u8) in [(1, 2), (3, 4)]) { _ = (a, b); } // OK: 下推 tuple[i32, u8]
    for (b: Base in deriveds) { _ = b; }               // OK: 非字面量源正向推导 Item = Derived，按 conv-implicit 向上转型为 Base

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
     - **正常落出（Fallthrough）或靶向本循环的 `continue`**（含无标签 `continue;` 及从内层块 / 内层循环执行靶向本循环的带标签 `continue label;`）：先由内向外按 LIFO 执行从退出点直至目标 `for` 当轮 `Block`（含沿途全部内层块与目标 `Block`）的全部已激活 `defer`，**跳过**任何被跳出的内层循环的 `Step`，销毁本轮 `Block` 局部栈槽并退出循环体作用域，随后进入第 4 步执行本循环 `Step`；
     - **靶向本循环的 `break`、靶向外层循环的 `break` / `continue` 或 `return`**：由内向外按 LIFO 执行沿途全部已激活 `defer`（含本轮 `Block`），**跳过本循环 `Step`**，退出循环体作用域与循环头作用域并转至目标位置；
  4. **步进执行（`SimpleStmtList?`，当轮体结束或靶向本循环的 `continue` 之后、下一轮 `Cond` 之前）**：此时本轮循环体 `Block` 已退出且其全部已激活 `defer` 已先于步进执行完毕；回到循环头作用域，按源码从左到右依次执行 `SimpleStmtList` 中的每条 `SimpleStmt`（省略时无操作；每条 `SimpleStmt` 产生的临时右值寿命止于该条语句结束），随后无条件跳回第 2 步 `Cond` 开始下一轮判定（降低实现约束见 [`arch-sema-hir-hooks`](architecture.md#arch-sema-hir-hooks)）。
- **循环头作用域、整循环单槽位与初始化边界**：
  - **两层嵌套词法作用域（循环头作用域 ⊃ 每轮 `Block` 作用域）**：
    - 循环头 `VarDecl` 声明的变量仅在 `Init` 后续项、`Cond`、`Step` 与循环体 `Block` 内可见，离开 `ForStmt` 后即销毁，不泄漏至循环外作用域；
    - 循环体 `Block` 是循环头作用域的子作用域，每轮迭代独立进出，**`Cond` 与 `Step` 均不可访问 `Block` 内部声明的任何局部变量**；
    - 遵循 [`basic-scope-shadow`](01-basic-concepts.md#basic-scope-shadow)，`Block` 内允许声明与循环头同名的 `LocalVarDecl`，该内层绑定仅在当轮 `Block` 后续范围内遮蔽循环头绑定，**不影响** `Cond` 与 `Step` 所访问的原循环头变量（编译器可选发出遮蔽告警）。
  - **整循环单一存储槽（无隐式每轮堆提升）**：
    - 与 [`iter-for-in`](#iter-for-in) 每轮按值解包至独立局部绑定不同，经典 `for` 循环头 `VarDecl` 声明的变量在整个循环生命周期内占用**单一存储槽**，其寿命自 `Init` 完成起止于整个 `ForStmt` 退出时（[`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)）；
    - `Block` 内对循环头 `var` 变量的修改直接作用于该槽位，并对当轮 `Step` 与后续轮次可见；循环头 `const` 绑定因整循环不可重赋值而归属独立不可变局部存储槽，可按 [`flow-smart-cast`](#flow-smart-cast) 在循环体内直接参与控制流类型收窄；
    - 显式按值捕获 `lambda[i]` 按 [`closure-capture-value`](04-calls-and-lifecycle.md#closure-capture-value) 在当轮构造点拷贝 `i` 的当前值（无隐式引用共享陷阱）；按引用捕获 `lambda[ref i]` / `lambda[const ref i]` 属 `IsStackOnly`（[`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref)），且 `&i` 与引用捕获均受 [`escape-outer-slot`](03-memory-and-ownership.md#escape-outer-slot) 静态拦截，禁止逃逸出循环头作用域；
    - 循环头变量在静态寿命序上**严格长寿于**循环体 `Block` 内声明的局部变量（禁止将指向 `Block` 内局部栈变量的切片、指针或引用捕获赋给循环头变量，由 `escape-outer-slot` 拦截）。
  - **无初值绑定与 `const` 保护**：
    - 循环头允许无初值 `var`（如 `for (var x: i32; ...)`），须在任何可达读取点（含 `Cond`、`Body`、`Step`）前静态证明已完成确定性初始化（[`basic-decl-context`](01-basic-concepts.md#basic-decl-context)）；
    - 循环头或更外层作用域声明的无初值 `const`，**禁止**在可重复执行的循环体 `Block` 或 `Step` 中赋值；`Block` 内部声明的无初值 `const` 因每轮独立进入新块，允许每轮单次确定性初始化。
- **条件省略与运行期循环静态发散（不可落出）规则**：
  - **条件类型与 Smart Cast**：写出条件表达式 `Cond` 时静态类型必须严格为 `bool`（禁止隐式判空或整型转布尔），其真路径收窄事实按 [`flow-smart-cast`](#flow-smart-cast) 生效于循环体入口；省略条件（如 `for (;;)`、`for (var i = 0; ; i += 1)`）恒等价于 `true`。
  - **静态不可落出（发散）判定**：满足以下任一语法形态的运行期循环，若循环体内**不存在任何可达的、靶向本循环的 `break` 语句**（含无标签 `break;` 与带标签 `break label;`），则编译器判定该循环语句**静态不可落出（发散）**：
    1. 省略条件的经典 `for` 循环：`for (...; ; ...) { ... }`；
    2. 条件直接为布尔字面量 `true`（含括号包裹的 `(true)`）的运行期循环：`for (...; true; ...) { ... }`、`while (true) { ... }` 与 `do { ... } while (true);`（仅识别布尔字面量 `true`，不对一般表达式如 `while (1 == 1)` 或 `while (flag)` 执行常量折叠判定，避免控制流可达性分析与通用常量求值耦合）。
    - **发散效果**：非 `void` 函数与无标注 `lambda`（见 [`type-void`](02-types-and-conversions.md#type-void) 与 [`closure-type-inference`](04-calls-and-lifecycle.md#closure-type-inference)）中，此类循环之后无需补充伪 `return`；其后同块语句视为静态不可达（可发告警）；作为 `if (cond)` 分支体时可正常触发 [`flow-smart-cast`](#flow-smart-cast) 的提前退出后续路径收窄。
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
    const v: ?i32 = opt;
    if (v == null) {
        while (true) {                     // 字面量 true 且无靶向 break：静态发散，触发后续 Smart Cast
            if (hasFallback()) {
                return 0;
            }
        }
    }
    return v + 1;                          // OK: v 已收窄为 i32
}
```

---

## 3. 模式匹配与分支表达式结果类型

### match-exhaustiveness

**`match` 顺序首个命中与运行期 `MatchExpr` / `MatchStmt` 统一强制递归穷尽** `[DONE]`

- **按源码顺序首个命中（运行期与编译期通用）**：所有 `match`（含运行期 `MatchExpr` / `MatchStmt` 与编译期 `comptime match`）均按源码顺序自上而下依次试配各分支，首个模式匹配且可选 `MatchGuard` 求值为 `true` 的分支被选中并立即停止后续匹配；因此前置具体模式与后置通配兜底（如 `1 => 10, _ => 20`）天然共存，不要求各分支模式互斥。
- **运行期 `MatchExpr` 与 `MatchStmt` 均强制要求静态穷尽（Exhaustive）**：编译器仅将**不带 `MatchGuard`** 的分支纳入静态覆盖证明（见 [`match-guard-or-reach`](#match-guard-or-reach)），把所有无守卫分支的模式（含嵌套 Or-pattern `P1 | P2` 的并集）合并后，相对被匹配表达式（scrutinee）静态类型的**完整递归合法值域**执行静态穷尽性检查；若静态分析发现存在任意未被覆盖的合法可能值（含任意嵌套载荷、字段或元素组合），一律报编译错误（编译期 `comptime match` 的具体值匹配、分支级拼接先展平及全形态零命中报错规则见 [`ct-match`](08-comptime-and-metaprog.md#ct-match)，不要求对 scrutinee 静态类型全值域做静态穷尽证明）。
  - **有效位型与快照一致性前提**：静态穷尽性建立在被匹配值（及其递归嵌套字段）满足各自类型有效位型不变量（封闭 `enum` 不存在未声明的未知判别值，`bool` 仅取 `true` / `false`，`char` 仅取合法 Unicode 标量值）以及运行期匹配遵守 [`match-eval-snapshot`](#match-eval-snapshot) 单次读取快照一致性的前提下；只要所有无守卫分支已按下方规则递归覆盖完整合法值域，就不要求额外编写 `_` 兜底分支，且在单线程无并发数据竞争的合法执行中严格保证运行期必有分支命中。若外部代码跨 FFI 或裸指针边界违约传入未声明判别值或非法载荷位型，直接按 [`layout-ffi-validity`](09-layout-and-ffi.md#layout-ffi-validity) 属未定义行为（UB）。
- **递归值域覆盖规则**（全部分支模式在各层级按集合并集联合判定，而非逐分支或逐字段孤立判定）：
  1. **不可反驳模式与 Or-pattern**：通配 `_`、无类型收窄约束的纯绑定（`var x` / `const x`），以及目标类型与当前位置静态类型相同或为其静态超类型（如基类、已实现接口）的类型模式（`Type` / `_: Type` / `x: Type`），覆盖当前位置的完整值域；`P1 | P2` 覆盖 `P1` 与 `P2` 所覆盖子空间的并集；
  2. **封闭 `enum`（必须递归检查每个变体的载荷取值空间）**：必须覆盖该 `enum` 的全部**可构造已声明变体**，且对每个含载荷变体，所有匹配该变体的无守卫分支的载荷子模式合并后，必须**递归覆盖其载荷（及多字段载荷的联合笛卡尔积）的完整取值空间**——仅覆盖全部变体名称而不穷尽载荷取值空间**不构成穷尽**（例如 `enum E { case A(bool), B; }` 仅写 `E.A(true)` 与 `E.B` 仍遗漏 `E.A(false)`，必须报非穷尽错误；须同时覆盖 `E.A(false)` 或使用 `E.A(_)` / `E.A(const b)` / 尾置 `_` 兜底）；无载荷变体（`E.B`）与 0 元位置载荷变体（`E.Invoke()` / `E.Invoke(...)`）无载荷维度，出现即覆盖该变体；
  3. **其他封闭和类型（`bool` 与可空 `?T`）**：
     - `bool`：须覆盖 `{true, false}`；
     - `?T`：按单层封闭二选一值域 `{null, non-null(T)}` 判定（遵循 [`op-nullable-ops`](#op-nullable-ops)，`null` 仅匹配最外层为空，不跨层合并 `??U`）——须同时覆盖 `null` 与非空内层类型 `T` 的完整递归值域（非空分支可通过 `v: T` / `_: T` / `T` 整体覆盖，或当 `T` 本身为非可空类型时由匹配 `T` 的各子模式联合递归覆盖，如对 `?bool` 写出 `null`、`true`、`false`；对多层 `??U` 须以 `null` 与覆盖内层 `?U` 的模式如 `v: ?U` 共同覆盖）；
  4. **积类型（多字段 `enum` 载荷、`tuple`、`struct`、`class` 具名解构、定长 `array[T, N]`）**：按全部字段 / 元素位置的**联合笛卡尔积**递归判定（不得对各字段分别独立判穷尽；例如 `tuple[bool, bool]` 仅写 `(true, _)` 与 `(_, true)` 仍遗漏 `(false, false)`）；`...` 或 `rest...` 对被省略的字段 / 元素位置等价于不可反驳通配 `_`（`struct` / `class` 存在当前作用域不可见的私有字段时，外部通过末尾 `...` 忽略的私有字段按通配 `_` 计入覆盖；对 `class` 具名解构仅当解构目标类型为 scrutinee 静态类型或其静态超类型时可覆盖全类实例，真子类型解构受下方开放类型规则约束）；0 元组 `tuple[]` 与 0 长数组 `array[T, 0]` 仅含单一值，匹配 `()` / `[]` / `[...]` 即穷尽；
  5. **有限离散有序标量（整型与 `char`）**：无守卫字面量、编译期常量路径与范围模式（`..` / `..=`）取并集后无缝覆盖该类型的完整有效值域时视为穷尽（各定宽整型覆盖 `[T.MIN, T.MAX]`；`char` 覆盖全部合法 Unicode 标量值 `0x0000..=0xD7FF` 与 `0xE000..=0x10FFFF`），否则须提供不可反驳兜底模式；
  6. **动态长度切片（`slice[T]` / `mut_slice[T]`）**：值域视为全部非负长度 `L >= 0` 上 `array[T, L]` 的不相交并集——仅当无守卫分支通过至少一条含 `...` 的模式覆盖所有 `L >= k_min`、同时覆盖全部短长度 `0 <= L < k_min`，且对每一长度分段内的各固定元素位置递归穷尽 `T` 的值域时（如对 `slice[bool]` 写出 `[]`、`[true, ...]`、`[false, ...]`），才无需外层 `_` 兜底；
  7. **开放或不可有限穷举类型**：浮点型（含 `NaN`，见 [`match-pattern-semantics`](#match-pattern-semantics)）、`string`、原生指针 `ptr[T]` / `const_ptr[T]`、函数 / 闭包值，以及针对 `class` / 运行期存在类型 `interface` 的真子类型动态匹配（`Derived`、`Circle` 等，因类继承与接口实现体系开放，即使当前模块内可见子类或实现类型有限，亦不靠列举子类型 / 实现类型判穷尽），均不可仅凭有限具体模式穷尽，必须提供不可反驳模式兜底；
  8. **不可构造空值域（Uninhabited）**：0 变体空枚举 `enum Empty {}`、至少含一个空值域字段 / 元素的积类型（`tuple`、`struct`、非空定长 `array[T, N]` 其中 `N > 0`），以及全部已声明变体载荷均含空值域字段的 `enum`，其合法运行期值域为空集 `∅`（`tuple[]`、`array[Empty, 0]`、`slice[Empty]` / `mut_slice[Empty]` 与 `?Empty` 分别存在 `()`、`[]`、`null` 合法值，不属空值域）。若封闭 `enum` 中某变体的载荷值域为空集 `∅`（如 `case Never(Empty)`），静态上不存在该变体的合法运行期值，穷尽性检查不要求为其编写分支（若仍显式编写则按不可达分支诊断）；若整个 scrutinee 静态类型的递归值域为空集 `∅`，则在**语句型运行期 `MatchStmt`（`match (e) {}`）**中 0 分支即满足穷尽性且该语句静态不可落出（发散，其后控制流路径视为不可达）。
- 通配兜底分支按语法位置分别书写：
  - **`MatchStmt`**（分支体为 `NonDeclStmt`，支持代码块）：不关心的分支可写作 `_ => {}`；
  - **`MatchExpr`**（分支体仅允许单个 `Expr`，不支持 `Block`）：无论源码直接书写还是经 `$(Expr)` 分支拼接展开后，均要求至少包含 1 个分支（见 [`meta-quote-splice`](08-comptime-and-metaprog.md#meta-quote-splice)）；兜底分支必须给出类型兼容的表达式，例如 `_ => 0`、`_ => null`（结果为 `?T` 时）或 `_ => ()`（结果为零大小占位类型 `tuple[]` 时，见 [`type-void`](02-types-and-conversions.md#type-void)）；对空值域类型（如 0 变体空枚举）执行零分支消除统一使用语句型 `MatchStmt`。

```ink
enum E {
    case A(bool), B;
}

enum Pair {
    case Both(bool, bool), None;
}

func exhaustivenessDemo(v: E, p: Pair, opt: ?bool) -> i64 {
    // Error: 虽然 E.A 与 E.B 均已出现，但遗漏 E.A(false)
    // const bad1 = match (v) { E.A(true) => 1, E.B => 2 };

    // OK: 多条无守卫分支合并后递归覆盖 E.A 的 bool 载荷全值域与 E.B
    const r1 = match (v) {
        E.A(true) => 1,
        E.A(false) => 0,
        E.B => 2,
    };

    // OK: 载荷位使用 Or-pattern 或不可反驳模式同样完整覆盖 E.A
    const r2 = match (v) {
        E.A(true | false) => 1,
        E.B => 2,
    };

    // Error: 多字段载荷须按联合笛卡尔积判定，遗漏 Pair.Both(false, false)
    // const bad2 = match (p) { Pair.Both(true, _) => 1, Pair.Both(_, true) => 2, Pair.None => 0 };

    // OK: 联合覆盖 Pair.Both 全部 4 种组合与 Pair.None
    const r3 = match (p) {
        Pair.Both(true, _) => 1,
        Pair.Both(false, true) => 2,
        Pair.Both(false, false) => 3,
        Pair.None => 0,
    };

    // OK: ?bool 覆盖 null 与非空 bool 全值域
    const r4 = match (opt) {
        null => 0,
        true => 1,
        false => 2,
    };
    return r1 + r2 + r3 + r4;
}
```

### match-guard-or-reach

**`MatchGuard`、Or-pattern、剩余解构唯一性与不可达模式** `[DONE]`

- **守卫分支不计静态覆盖与不回溯原则（运行期）**：带有 `MatchGuard`（`if (cond)`）的分支在运行期穷尽性分析中视为不保证命中，不可单独承担覆盖证明；每条分支的 `MatchGuard` 在模式匹配成功后至多求值一次，若守卫求值为 `false`，释放本次模式绑定（**保留**本次 `match` 已建立的 scrutinee 与间接路径快照槽，见 [`match-eval-snapshot`](#match-eval-snapshot)）并顺延试配下一分支，**不回溯**试配当前分支 `Or-pattern` 的右侧备选（`comptime match` 的编译期守卫求值与不回溯短路规则见 [`ct-match`](08-comptime-and-metaprog.md#ct-match)）。
- **Or-pattern 绑定一致性、最左优先定值与短路不回溯**：
  - **静态绑定一致性**：`P1 | P2` 要求所有备选子模式引入**完全相同的绑定变量名集合、可变性与一致的静态类型**；
  - **重叠备选的最左优先定值**：允许同一 `Or-pattern` 的多个备选子模式在值域上重叠（含对同一输入值绑定出不同运行期值的情形，例如 `(const x, 1) | (2, const x)` 匹配 `(2, 1)`）；无论运行期 `match`（见 [`match-eval-snapshot`](#match-eval-snapshot)）还是编译期 `comptime match`（见 [`ct-match`](08-comptime-and-metaprog.md#ct-match)），所有 `Or-pattern`（含嵌套 `Or-pattern`）均严格按源码**自左向右**依次试配，**以首个命中的备选子模式唯一确定全部变量的绑定值**，并立即短路跳过右侧其余备选；
  - **严格不回溯**：一旦某 `Or-pattern` 已有左侧备选命中，后续即使同一模式右侧的兄弟子模式失配，或该分支的 `MatchGuard` 求值为 `false`，均**不回溯**试配该 `Or-pattern` 的右侧备选（若需对不同备选分别应用守卫并在首项守卫失败后继续尝试后续模式，须拆分为多条独立分支）。
- **剩余项唯一性约束**：每个 `ArrayPattern`、`ParenOrTuplePattern`、`PathPattern`（`PatternArgList`）以及变量 / 循环解构 `TupleBinding` 中，**最多允许出现 1 个剩余项 `...`**（在数组、元组与位置载荷枚举模式中可位于头、中、尾任意位置，按前后固定元素个数唯一切分）；范围模式（`RangeOrLiteralPattern` / `PathPattern` 范围形态）写出的端点须求值为编译期有序标量常量。
- **不可达分支与不可达 Or-pattern 备选诊断**：
  - 运行期 `match` 中，以下两类已被静态完全覆盖的模式均产生静态诊断（警告或错误，默认告警）：
    1. 已被前置无守卫分支模式完全覆盖的后续分支；
    2. 同一 `Or-pattern`（含嵌套 `Or-pattern`）中，已被前置无守卫分支模式与本 `Or-pattern` 左侧备选并集完全覆盖的右侧备选子模式（例如 `(const x, _) | (_, const x)` 中的 `(_, const x)`）。
  - `comptime match` 仅因当前具体编译期值已被前置分支或左侧备选命中而未选中的后续分支 / 备选，不产生不可达告警（见 [`ct-match`](08-comptime-and-metaprog.md#ct-match)）。

```ink
func orPatternOrderDemo() -> i64 {
    // OK: (2, 1) 同时满足左右备选；自左向右首个命中 (const x, 1)，确定绑定 x = 2 并短路跳过 (2, const x)
    const r1 = match ((2, 1)) {
        (const x, 1) | (2, const x) => x,
        _ => 0,
    }; // r1 == 2

    // OK: 守卫失败不回溯到同一分支的右备选 (2, const x)；(2, 1) 命中左备选得 x = 2，守卫 x == 1 为 false 后直接转入下一分支
    const r2 = match ((2, 1)) {
        (const x, 1) | (2, const x) if (x == 1) => x,
        _ => 0,
    }; // r2 == 0

    // Warning: (_, const x) 已被左侧 (const x, _) 完全覆盖，产生不可达 Or-pattern 备选告警；运行期仍确定性绑定 x = 1
    const r3 = match ((1, 2)) {
        (const x, _) | (_, const x) => x,
    }; // r3 == 1

    return r1 + r2 + r3;
}
```

### match-eval-snapshot

**运行期 `match` 求值序、Scrutinee 快照与间接解构单次读取一致性** `[DONE]`

为保证运行期 `match` 的确定性求值顺序、防止 `MatchGuard` 副作用经别名改写底层可变内存导致静态穷尽 `match` 运行期落空或引发 `enum` / `?T` 载荷撕裂，所有运行期 `MatchExpr` 与 `MatchStmt` 统一遵循以下确定性快照模型（`comptime match` 的纯编译期值求值见 [`ct-match`](08-comptime-and-metaprog.md#ct-match)）：

- **Scrutinee 单次求值快照**：
  - 进入运行期 `match (expr)` 时，先求值被匹配表达式 `expr` **恰好一次**，并按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 按值拷贝存入本次 `match` 专属的不可变匿名栈槽位 `__scrutinee`（寿命止于整个 `match` 结束；其中的 GC 引用槽与 `IsStackOnly` 托管内部指针由栈帧 StackMap 正常追踪保活，见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)）；
  - 纯值类型变量（局部 / 全局 `var`、`ref` 形参、`struct`、`enum`、`tuple`、`array`、`?T` 等）以及 `slice[T]` / `mut_slice[T]` 的 `{ptr, len}` 长度头均固定于 `__scrutinee` 栈快照中，`MatchGuard` 对原变量的改写不影响本次匹配。
- **模式试配顺序与短路规则**：
  - 各分支按源码顺序自上而下依次试配；同一分支的模式内部严格按**外层优先、源码从左到右**顺序试配：
    - 先检验外层判别条件（`enum` 变体判别值、`?T` 非空、`class` / `interface` 动态类型 `is TargetType`、切片长度约束）；外层失败即**短路跳过**全部内层子模式；
    - 外层成功后，按模式中**源码从左到右**的书写顺序依次试配各子模式（含 `Or-pattern` `P1 | P2` 自左向右试配，左备选命中即短路跳过右备选并以该首个命中备选唯一确定绑定值；积类型、具名解构与数组 / 切片任一项不匹配即短路跳过同模式右侧剩余项，且**不回溯**试配已命中左侧嵌套 `Or-pattern` 的右侧备选）；
  - 全部模式子项均匹配后，才在包含该分支全部模式绑定的词法作用域中求值可选 `MatchGuard`（`if (cond)`）**至多一次**；若 `cond == false`，释放本次模式绑定（保留本次 `match` 已建立的 `__scrutinee` 与间接路径快照槽）并直接顺延试配下一分支（**不回溯**试配当前分支 `Or-pattern` 的后续备选）。
- **间接解构槽位的首次整槽快照与同路径复用（Read-Once Snapshot）**：
  - 仅以下两类模式解构会穿透栈快照访问可能被别名改写的间接内存：
    1. **穿透 `class` 引用访问实例字段**（`obj.field`，含经基类、派生类或存在类型动态向下转型后访问的实例字段，以及嵌套于任意复合类型内的 `class` 字段）；
    2. **穿透 `slice[T]` / `mut_slice[T]` 访问元素**（含只读 `slice[T]`，因其底层缓冲区仍可能存在其他可写别名）。
  - **首次整槽快照触发条件**：当且仅当上述间接位置上的子模式**需要检验值或建立具名绑定**（即并非纯忽略不可反驳模式——匿名通配 `_`、未列出的 `...` 忽略字段 / 元素，或静态恒成立的无绑定类型通配 `_: SuperType` / `SuperType`）且该规范路径在本 `match` 中尚未快照时，按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 将该**完整字段或完整元素的值**读取并拷贝至本次 `match` 专属的不可变匿名栈快照槽位（以完整字段 / 元素为原子单元，保证内嵌 `enum`、`?T` 与多字段 `struct` 的判别位与载荷一致）；纯忽略位置与被短路跳过的右侧子模式均不触发内存读取与快照。
  - **规范路径归一化与复用规则**：同一 `match` 中后续任意试配（含同一分支 `Or-pattern` 后续备选、`MatchGuard` 返回 `false` 后的后续分支，以及后续分支对该路径的模式绑定）再次访问**同一规范路径**时，**复用已缓存的栈快照值，不重新读取底层 `class` 字段或切片内存**：
    - **`class` 字段规范化**：以目标对象引用所在规范路径及**字段的声明归属**唯一标识（通过基类模式 `Base(flag = ...)` 与派生类模式 `Derived(flag = ...)` 访问同一实例的同一继承字段归属同一规范路径）；多层 `class` 嵌套（如 `Outer(child = Inner(flag = ...))`）逐层独立快照（先快照 `child` 引用槽，再基于该快照引用路径快照 `.flag`）；
    - **切片元素物理下标归一化**：同一切片快照路径上的元素访问一律按该切片快照的固定长度 `len` 归一化为物理下标 `0 <= idx < len`（头部第 `i` 项对应 `idx = i`，尾部倒数第 `k` 项对应 `idx = len - k`）；当短切片头尾下标重叠（例如 `len == 1` 时 `[false, ...]` 与 `[..., false]` 均对应 `idx = 0`）时，二者归属同一规范路径并共享同一快照槽；
    - **不同投影路径独立**：若 scrutinee 自身经由不同投影路径持有指向同一对象的多个别名引用（如 `match ((b, b))`），不同投影路径（`.0.flag` 与 `.1.flag`）各自独立按首次访问快照（静态穷尽覆盖完整笛卡尔积，仍保证必有分支命中）；
    - **分支体读取边界**：快照仅作用于本次 `match` 的模式匹配与模式绑定；进入命中分支体后，通过原 `class` 引用或原可变容器执行成员读取（如 `b.flag`）或下标读取仍按常规引用 / 内存语义读取当前最新内存（通过模式绑定变量如 `Box(flag = const f)` 则读取已快照的 `f`）。
- **静态穷尽运行期完备性与 as-if 优化边界**：
  - **运行期必命中保证**：在满足 [`layout-ffi-validity`](09-layout-and-ffi.md#layout-ffi-validity) 有效位型前提且无并发数据竞争（并发内存模型见 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order)）的单线程安全执行下，凡通过 [`match-exhaustiveness`](#match-exhaustiveness) 的运行期 `match` **保证必有分支命中，不落空，也不引入运行期未命中陷阱**；
  - **as-if 决策树优化自由**：当 `match` 不含任何 `MatchGuard`，或编译器静态证明相关 `MatchGuard` 不可能改写涉及的可变间接路径（含不可变的 `class` `const` 字段）时，编译器在保持可观测行为一致的前提下，可自由编译为任意最优决策树、重排测试顺序、消除多余栈快照拷贝并依据静态穷尽省略末尾冗余检查（当 `Or-pattern` 存在重叠备选且绑定值不同时，重排测试顺序后仍须严格保证最终绑定值与“源码自左向右首个命中备选”完全一致）；存在可能改写共享状态的 `MatchGuard` 时，须严守上述短路与单次整槽快照语义（禁止越过 `MatchGuard` 提前读取尚未触及的可变间接槽位，亦禁止对已快照路径重新读取底层内存）。

```ink
class Box {
    public var flag: bool = false;
}

class PairBox {
    public var flag: bool = false;
    public var other: bool = false;
}

func changeFlag(b: Box) -> bool {
    b.flag = true;
    return false;
}

func changeOther(b: PairBox) -> bool {
    b.other = true;
    return false;
}

func snapshotClassDemo(b: Box) -> i32 {
    // Arm 1 首次读取 b.flag 快照为 false；Arm 2 复用快照 false 并执行 changeFlag(b) 将堆上 b.flag 改为 true；
    // Arm 3 复用同一路径 b.flag 的快照 false，确定性命中并返回 3（不会运行期落空）。
    return match (b) {
        Box(flag = true) => 1,
        Box(flag = false) if (changeFlag(b)) => 2,
        Box(flag = false) => 3,
    };
}

func ignoreDoesNotSnapshotDemo(b: PairBox) -> i32 {
    // Arm 1 中 other = _ 属纯忽略位置，不触发读取；changeOther(b) 将 b.other 改为 true；
    // Arm 2 首次读取 b.other 得到 true，确定性命中并返回 2。
    return match (b) {
        PairBox(flag = false, other = _) if (changeOther(b)) => 1,
        PairBox(flag = false, other = true) => 2,
        PairBox(flag = false, other = false) => 3,
        PairBox(flag = true, ...) => 4,
    };
}

func flipFirst(p: ptr[bool]) -> bool {
    *p = true;
    return false;
}

func snapshotSliceOverlapDemo() -> i32 {
    var arr: array[bool, 1] = [false];
    const s: slice[bool] = arr;
    // len == 1 时，[true, ...] / [false, ...] 与 [..., false] 归一化为同一物理下标 idx = 0；
    // Arm 1 首次读取 s[0] 快照为 false，Arm 2 守卫改写 arr[0] = true 后返回 false，
    // Arm 3 复用 idx = 0 的快照 false，确定性命中并返回 3。
    return match (s) {
        [] => 0,
        [true, ...] => 1,
        [false, ...] if (flipFirst(&arr[0])) => 2,
        [..., false] => 3,
        [_, ..., true] => 4,
    };
}
```

### match-pattern-semantics

**模式绑定方式、解构目标、`rest...` 类型与特殊类型匹配** `[DONE]`

- **按值绑定**：所有模式绑定（`var x`、`const x`、`x: T`、`rest...`）均按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 从对应路径的匹配快照值（见 [`match-eval-snapshot`](#match-eval-snapshot)）按值拷贝绑定至分支局部变量，修改 `var` 模式绑定不影响原被匹配变量或原快照槽。
- **`ArrayPattern` 与 `rest...` 类型**：适用于 `array[T, N]`、`slice[T]` 与 `mut_slice[T]`：
  - 匹配定长 `array[T, N]` 时（设模式固定元素个数为 `k`）：无 `...` 时要求 `k == N`，含 `...` 时要求 `k <= N`，且 `rest` 静态类型为定长子数组 **`array[T, N - k]`**（按值拷贝，不引入 `IsStackOnly` 借用）；
  - 匹配 `slice[T]` 时 `rest` 为 `slice[T]`；匹配 `mut_slice[T]` 时 `rest` 为 **`mut_slice[T]`**（均按 [`escape-static-checks`](03-memory-and-ownership.md#escape-static-checks) 继承原切片借用来源）。
- **`TuplePattern` 与 `TupleBinding` 的 `rest...` 类型**：按前后固定元素数唯一切分剩余段——剩余 0 项为 `tuple[]`、1 项为 `tuple[T]`、多项为 `tuple[T1, ...]`。
- **`PathPattern` 枚举与结构体解构范围**：
  - **无载荷 `enum` 变体**（声明不带 `(...)`，如 `case Cancel;`）：仅允许无括号 `EnumName.Variant` 匹配，禁止附加 `(...)`（含 `EnumName.Variant()` 与 `EnumName.Variant(...)`）；
  - **位置载荷 `enum` 变体**（含普通位置载荷、变参展开载荷 `case Invoke(Args...)` 与 0 元位置载荷变体 `case Invoke();`）：必须使用带括号 `EnumName.Variant(...)` 匹配（禁止省略括号写作 `EnumName.Variant`）；0 元位置载荷变体支持 `EnumName.Variant()`、`EnumName.Variant(...)` 与 `EnumName.Variant((var|const)? args...)`；任意位置载荷变体均支持至多 1 个剩余项（匿名 `...` 或具名 `(var | const)? rest...`，标记可选且默认不可变），可位于头、中、尾任意位置并按前后固定模式数唯一切分，具名剩余项 `rest` 的静态类型与 `TuplePattern` 严格一致——剩余 0 项为 `tuple[]`、1 项为 `tuple[T]`、多项为 `tuple[T1, ...]`（按值拷贝绑定至分支局部变量）；
  - **命名载荷 `enum` 变体**：必须使用带括号 `EnumName.Variant(...)` 匹配，支持按 `field = pat` 命名匹配（未列出字段仅允许在末尾使用**匿名** `...` 忽略，禁止使用具名 `rest...`），亦支持全位置顺序匹配（按上述位置载荷规则支持匿名 `...` 或具名 `rest...`）；禁止在同一 `PathPattern` 中混用位置项与命名项；
  - **`struct` / `class` 具名字段解构**：允许通过 `TypeName(field = pat, ...)` 解构可见字段（全部字段须使用 `name = pat` 命名形式，未列出字段须在末尾以**匿名** `...` 显式忽略，禁止使用具名 `rest...`；0 字段 `struct` / `class` 允许 `TypeName()` 或 `TypeName(...)`），遵守 [`basic-vis-default`](01-basic-concepts.md#basic-vis-default) 可见性。
- **浮点与空值域匹配**：浮点字面量及范围模式按 IEEE 754 有序比较匹配（`NaN` 不匹配任何具体数值或范围），浮点 `match` 不因范围拼接视为穷尽，须提供通配兜底 `_`；0 变体空枚举 `enum Empty {}` 及其他递归合法值域为空集的类型在**语句型运行期 `MatchStmt`（`match (e) {}`）**中 0 分支即满足穷尽性，且该语句静态不可落出（发散，其后控制流路径视为不可达，无需在非 `void` 函数末尾补充伪 `return`）；表达式型 `MatchExpr` 仍要求至少 1 个分支（见 [`match-exhaustiveness`](#match-exhaustiveness)）。

### branch-result-type

**运行期 `MatchExpr` 与 `IfExpr` 的共同结果类型规则** `[DONE]`

本规则仅适用于运行期 `MatchExpr` 与 `IfExpr`；`ComptimeMatchExpr` / `ComptimeIfExpr` 仅对命中分支做语义检查（各分支可异类型，见 [`gen-two-phase`](07-generics.md#gen-two-phase) 与 [`ct-match`](08-comptime-and-metaprog.md#ct-match)），不适用本规则。

- **有上下文期望类型 `E`（双向检查模式）**：
  - 将 `E` 下推至每个分支表达式；
  - 要求每个分支均满足 `E`（允许触发 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 隐式转换白名单转换为 `E`）；
  - 整体表达式静态类型为 `E`。
- **无上下文期望类型（推导模式）**：按以下四条确定性规则依次统一各分支结果类型 `R`：
  1. **同类型**：全部分支静态类型相同，则 `R` 为该类型（全为 `void` 时结果亦为 `void`，仅可用于 [`type-void`](02-types-and-conversions.md#type-void) 允许的 `void` 表达式上下文）；
  2. **未定型数字表达式定型**：若分支中仅包含未定型数字表达式（`comptime_int` / `comptime_float`）与唯一具体数值类型 `T`（同属整型或同属浮点型），未定型表达式按 `T` 定型并执行编译期范围 / 溢出校验，结果为 `T`；若全为未定型整数表达式则默认定型为 `i64`，全为未定型浮点表达式则默认定型为 `f64`；不同具体数值类型之间（如 `i32` 与 `i64`、`i64` 与 `f64`）遵循 [`conv-numeric-explicit`](02-types-and-conversions.md#conv-numeric-explicit) 直接报错；
  3. **可空合并（`T` / `?T` / `null`）**：若分支仅由 `null`、类型 `T`（或可经规则 2 定型为 `T` 的未定型数字表达式）与 `?T` 组成（`T` 非 `void`），则统一提升为 `?T`（仅自动包装一层；若仅含未定型数字表达式与 `null`，未定型表达式先取默认类型 `i64` / `f64` 再包装，如 `if (c) 5 else null` 推导为 `?i64`）；全部分支均为 `null` 且无期望类型时报编译错误；
  4. **其余异类型分支**：类继承多态、接口存在类型向上转型、`array[T, N]` 与 `slice[T]` / `mut_slice[T]`、`ptr[T]` 与 `const_ptr[T]`、不同匿名 `lambda` 闭包等在无上下文期望类型时**不做隐式公共超类型推导或隐式装箱 / 擦除**，直接报分支类型不一致错误，要求通过变量标注、函数签名或显式 `cast[T](...)` 提供期望类型。

---

## 4. 控制流类型收窄（Smart Cast）

### flow-smart-cast

**控制流类型收窄（Smart Cast）** `[DONE]`

编译器通过过程内流敏感状态（内部通道见 [`arch-sema-hir-hooks`](architecture.md#arch-sema-hir-hooks)）对满足条件的可空解包与动态类型测试执行控制流类型收窄，遵循以下确定性规则：

- **可收窄目标边界（仅限当前函数 / 闭包内拥有独立不可变存储槽的局部绑定）**：
  - **允许直接收窄的目标（独立不可变局部存储槽，初始化后不可改写）**：
    1. 局部 `const` 变量（延后单次初始化的 `const` 须按 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context) 先完成确定性初始化后才可读取，读取点之后恒不可改写）；
    2. 按值拷贝产出的不可变模式绑定（`match` 中的 `const x` / `x: T`）；
    3. 按值拷贝产出的不可变循环绑定（普通运行期 `for-in` 默认 / `const` 绑定、`ForClassicHeader` `const`、[`ct-for`](08-comptime-and-metaprog.md#ct-for) 路径 A 的 `comptime const` 快照，以及 `ct-for` 路径 B 不带 `ref` 的 `x` / `const x` 按值拷贝绑定）；
    4. 闭包按值捕获 `[x]` / `[x = expr]`（在闭包体内恒为只读 `ConstPlace`）；
    5. 具体 `class` 实例方法的 `self`（按 [`call-param-class-self`](04-calls-and-lifecycle.md#call-param-class-self) 仅允许按值传入单槽 `obj_ptr` 至独立不可重绑定浅绑定槽位，不别名调用方变量，运行期动态类型不可变）。
  - **禁止直接收窄的目标（一切可变绑定、别名绑定与间接路径）**：局部 `var` 变量、可变模式 / 循环绑定（含 `ct-for` 路径 B 的 `var x`）、按值形参（按 [`place-category`](03-memory-and-ownership.md#place-category) 为 `MutablePlace`）、`ref` / `const ref` 形参、所有 `ref self` / `const ref self`（含值类型实例方法以及 `interface` 默认实现 / 泛化 `extend T` 中的 `ref self` / `const ref self`）、`[ref]` / `[const ref]` 闭包捕获、[`ct-for`](08-comptime-and-metaprog.md#ct-for) 路径 B 的 `ref` / `const ref` 别名绑定、模块全局变量与类型静态变量、成员字段路径（`obj.field`）、数组 / 切片下标（`a[i]`）、指针解引用（`*p`）及其他复合表达式一律**不做控制流自动收窄**（对可变绑定或间接路径需要收窄时，先以 `const v = x;` 拍取不可变快照，或使用 `match` / `?.` / `??` / `dynCast` / `checkCast`）。
- **触发谓词与收窄结果**：
  1. **判空谓词（`x != null` / `x == null`）**：对 `?T` 类型可收窄绑定 `x`，`x != null` 的真路径将 `x` 收窄为解包一层后的内层类型 `T`（对多层 `??U` 收窄为 `?U`）；`x == null` 与之真假路径互补（假路径将 `x` 收窄为 `T`）；
  2. **类型测试谓词（`x is TargetType` / `x !is TargetType`）**：按 [`op-type-test-is`](#op-type-test-is)，`x is TargetType` 的真路径将 `x` 收窄为 `TargetType`（统一覆盖 `class` 向下转型、存在类型 `interface` 向下转型 / 跨接口测试，以及可空 `?T` 的 `opt is T` / `opt is Derived` 同步去空并收窄为非空 `TargetType`）；`x !is TargetType` 与之真假路径互补（假路径将 `x` 收窄为 `TargetType`）；`x is TargetType` 的假路径（及 `x !is TargetType` 的真路径）不做反向否定收窄，保留原有静态类型；
  3. **跨接口与连续收窄**：Ink 不引入交集类型，若 `x` 经 `x is I2` 或多次 `is` 连续收窄，在当前区间内按最新收窄目标类型 `TargetType` 解析成员（如需同时使用多个不相关接口视图，另行绑定局部 `const` 或使用 `match`）。
- **逻辑组合与控制流传播**：
  - **布尔运算符短路传播**：`!cond` 交换 `cond` 的真 / 假路径收窄事实；`lhs && rhs` 将 `lhs` 的真路径事实立即传播至 `rhs`，整体真路径合并两侧真路径事实；`lhs || rhs` 将 `lhs` 的假路径事实立即传播至 `rhs`，整体假路径合并两侧假路径事实；
  - **条件分支与守卫后路径**：
    - `IfStmt` 与 `IfExpr` 的条件真路径事实生效于 `then` 分支，假路径事实生效于 `else` / `else if` 分支；
    - 当 `if (cond)` 的 `then` 分支全部路径静态不可落出（经 `return`、`break`、`continue`、无可达靶向 `break` 的静态发散循环 [`flow-for-classic`](#flow-for-classic) 或对空值域类型如空枚举的零分支 `MatchStmt` 终止）时，`cond` 的假路径事实传播至该 `if` 之后的后续语句（对称地，`else` 分支静态不可落出时，真路径事实传播至后续语句）；
    - `while (cond)` 与 `for (...; cond; ...)` 的条件真路径事实生效于循环体入口；`MatchGuard`（`if (cond)`）的真路径事实生效于该匹配分支体；
  - **路径汇合（Join）**：多个可达分支汇合后，仅保留在全部可达前驱路径上同时成立且收窄目标类型一致的事实，其余恢复为原声明静态类型（同作用域后续同名遮蔽声明引入新绑定，自然按新绑定声明类型独立跟踪）。
- **收窄视图地点约束、借用传播与跨闭包 / `defer` 边界**：
  - **收窄视图读取与可变边界**：收窄后的不可变局部绑定恒按收窄类型提供只读视图与成员访问（`class` 实例仍可按 [`place-const-ref-view`](03-memory-and-ownership.md#place-const-ref-view) 修改其 `var` 字段）；**禁止**通过 `&x` 取收窄目标类型裸指针（避免破坏双槽存在类型 / 可空槽位布局；对无持久可写别名的独立可变局部绑定 `var s: ?MyStruct` 原地调用 `ref self` 见 [`op-optional-chain`](#op-optional-chain) 的 `s?.mutMethod()`）；收窄解包结果均按 [`escape-static-checks`](03-memory-and-ownership.md#escape-static-checks) 保留原绑定的借用来源；
  - **闭包捕获**：按值捕获 `[x]` 在闭包构造点按当前已收窄类型拷贝捕获（闭包体内为只读 `ConstPlace`）；按只读引用捕获 `[const ref x]` / `[const ref alias = x]` 始终按原声明静态类型绑定底层槽位、不继承外层收窄；闭包体内部建立的收窄不向外层泄漏；
  - **`defer`**（见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)）：由于全部可收窄目标均不可改写，`defer` 体内读取外层已收窄绑定时直接保留该 `defer` 注册点的收窄类型；`defer` 体内部建立的收窄不向外层泄漏。
- **补充解包与转型手段**：除控制流自动收窄外，可空解包与运行期类型匹配亦支持 `match` 中带类型的绑定模式 `v: T`、可选链 `?.`、空合并 `??` 以及显式转型原语 `dynCast[T](x)` / `checkCast[T](x)`（见 [`op-nullable-ops`](#op-nullable-ops)、[`op-optional-chain`](#op-optional-chain) 与 [`conv-explicit-cast`](02-types-and-conversions.md#conv-explicit-cast)）。

```ink
func smartCastDemo(opt: ?i32, shape: Shape) -> i32 {
    const o: ?i32 = opt;                      // 局部 const 快照（按值形参 opt 为可变局部，不直接收窄）
    if (o != null && o > 0) {
        const f = lambda[o]() => o + 1;       // OK: 按值捕获构造点已收窄的 i32
        defer _ = o + 1;                      // OK: defer 保留注册点对不可变绑定 o 的收窄
        _ = f();
    }
    const s: Shape = shape;
    if (s !is Circle) {
        return 0;
    }
    const r = s.radius;                       // OK: 提前退出守卫后不可变绑定 s 收窄为 Circle
    const cur: ?i32 = opt;
    if (cur == null || cur == 0) {
        return cast[i32](r);
    }
    const v: i32 = cur;                       // OK: 短路 || 假路径合并使 cur 收窄为 i32
    var mutOpt: ?i32 = opt;
    if (mutOpt != null) {
        // const bad: i32 = mutOpt;           // Error: flow-smart-cast（可变 var 不参与直接自动收窄）
        const snap = mutOpt;                  // OK: 需收窄时先拍取局部 const 快照，或使用 match / ??
        if (snap != null) {
            _ = snap + 1;
        }
    }
    return v;
}
```
