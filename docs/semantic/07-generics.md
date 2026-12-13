# 07. 泛型模板、`where` 偏序消歧与参数包 `[DONE]`

本册定义 Ink 的两阶段模板检查边界、`comptime` 分支的语义检查时机、`where` 约束偏序消歧（Subsumption）模型以及泛型实参自动推导边界。

- **前置参考**：[01-basic-concepts.md](01-basic-concepts.md)（重载维度）、[06-oop-and-interfaces.md](06-oop-and-interfaces.md)（继承与接口实现关系）、[08-comptime-and-metaprog.md](08-comptime-and-metaprog.md)（`comptime` 求值）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`TemplateHeader`、`WhereClause`、`ComptimeIfStmt`、`ComptimeMatchStmt`、`ComptimeForStmt`、`GenericArg`）

---

## 1. 两阶段模板检查与编译期分支边界

### gen-two-phase

**模板检查时机与 `comptime` 分支三步边界** `[DONE]`

Ink 在模板定义点和实例化点分两阶段检查模板。模板内外的 `comptime if`、`comptime match` 和 `comptime for` 都先解析全部分支，再按下述规则决定何时检查分支体。

1. **语法解析（Parser，Layer 2）**：对**所有分支**（命中与未命中）均执行完整文法校验，任何分支内出现语法错误均立即报错。
2. **模板定义点检查（不进入 `comptime` 分支体内部）**：
   - 校验模板参数头约束：每个 `TemplateParamList` 至多 1 个参数包且必须位于末尾、参数包无默认值、无重名参数；`InterfaceAssocTypeDecl` 中 `TemplateHeader` 所带的 `WhereClause` 与 `BaseClause` 之后的 `WhereClause` 至多出现其一；`extend` 声明的 `TemplateHeader` 禁止默认模板参数，且全部模板参数须按 [`extend-template-params`](06-oop-and-interfaces.md#extend-template-params) 可由扩展头结构化唯一反推；
   - 校验函数 / 方法 / Lambda 参数包约束：每个参数列表最多允许 1 个形参包且不可带默认值，并保证位置实参可唯一分配（形参包之后若存在普通形参，调用点仅允许通过命名实参或默认值绑定）；
   - 校验模板签名与声明上下文合法性（见 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context)）；
   - 校验**位于 `comptime if / match / for` 分支体之外**的非依赖名（含 `comptime if / match / for` 条件、被匹配或迭代表达式本身中的非依赖名）；
   - **不深入 `comptime if / match / for` 的分支体内部做名称解析**。
3. **实例化点完整语义检查（名称解析 + 双向类型检查 + 代码生成）**：
   - 代入具体实参（类型、编译期值与参数包），求值 `where` 约束，按具体实参求值并展开 `comptime if / match / for` 与参数包（`comptime match` 的分支级拼接先按序展平、自上而下首个命中、短路停止及全形态零命中报错规则见 [`ct-match`](08-comptime-and-metaprog.md#ct-match)）；
   - **仅对命中分支体执行名称解析、声明上下文检查与完整双向类型检查**并生成对应的实例化代码（内部产物表示见 [`arch-sema-hir-hooks`](architecture.md#arch-sema-hir-hooks)）；
   - **未命中分支体（以及 `comptime match` 命中分支之后的全部后续分支）完全跳过名称解析、类型检查与代码生成**（非模板函数 / 作用域中的 `comptime if / match / for` 遵循相同规则）。

**标准验收用例**：

```ink
// OK: missing() 位于未命中编译期分支体内，跳过名称解析与类型检查
template[T: type]
func f() -> void {
    comptime if (false) { missing(); }
}

// Error（定义点立即报错）: 非依赖名 missing 位于 comptime 分支体之外
template[T: type]
func g() -> void {
    missing();
}

// Error（语法解析期立即报错）: 未命中分支仍须语法合法
template[T: type]
func h() -> void {
    comptime if (false) { 1 + ; }
}
```

---

## 2. `where` 约束偏序消歧（Subsumption）

### gen-where-subsumption

**约束规范化、比较时机与原子蕴含规则** `[DONE]`

函数重载和条件 `extend` 都比较规范化后的 `where` 约束，但代入实参的时机不同。两者都只使用下列可判定的蕴含规则，不做通用算术或值表达式求解。例如，编译器不会从 `N > 5` 推导出 `N > 0`。

**规范化与蕴含**

在模板定义中，将 `where (P1, P2, ...)` 视为逻辑合取。只展开顶层 `&&`、`||` 和具名 `comptime` 布尔谓词体，将约束化为原子约束的合取或析取范式。此时不代入调用点实参。

1. **同源原子等价**要求两个约束引用同一原子谓词（如 `isUnmanaged(T)` 或具名 `comptime` 布尔谓词），且在模板参数 α-重命名或条件 `extend` 头部替换 `θ` 后，规范化实参相同。
2. **继承与接口蕴含**按 [`iface-self-inheritance`](06-oop-and-interfaces.md#iface-self-inheritance) 判断。若 `Base` 指定关联类型绑定，如 `Iface[Item = i32]`，还须满足 `implOf[Sub, Iface].Item == i32`。

   | `Sub` 与 `Base` 的关系 | `T is Sub` 是否蕴含 `T is Base` |
   | --- | --- |
   | 接口 `Sub` 直接或间接继承接口 `Base` | 是。`T` 本身未变，`Base` 可以依赖 `Self` |
   | 类 `Sub` 直接或间接继承类 `Base` | 是 |
   | `struct`、`enum`、`union`、内置值类型或 `#[final] class` 实现接口 `Base` | 是，`Base` 可以依赖 `Self` |
   | 非 `#[final]` 的类 `Sub` 实现接口 `Base` | 仅当 `Base` 不依赖 `Self` 时成立。派生类不会自动继承 `Clone` 等依赖 `Self` 的接口 |

3. **地面约束化简仅用于条件 `extend` 的特化与交集检查**。地面原子约束指替换后不再含模板参数的原子约束。只有两类头部替换 `θ` 可以触发化简。

   | 替换来源 | 示例 | 替换后可化简的原子约束示例 |
   | --- | --- | --- |
   | 头部模式的单向真替换 | `Box[i32]` 匹配 `Box[T]`，`θ = { T -> i32 }` | `i32 is Comparable`、`isUnmanaged(i32)` |
   | 不含参数包的头部做一阶最一般合一 | `Pair[i32, T]` 与 `Pair[U, string]` | `string is A`、`isUnmanaged(string)`、`i32 is B` |

   在包编译边界，依据完整的接口实现表、包级孤儿规则与包依赖 DAG 的封闭性，将这些原子约束化简为 `true` 或 `false`。如果交集约束的某个合取项为 `false`，则该合取为 `false`。整个交集约束为 `false` 时，重叠域为空。

   若基类实现了依赖 `Self` 的接口，而派生类未显式实现，`Derived is SelfDepIface` 化简为 `false`。遇到跨接口循环约束时，按 [`arch-sema-session`](architecture.md#arch-sema-session) 报编译错误。

**函数与方法重载**

| 阶段 | 如何使用 `where` |
| --- | --- |
| [声明登记](01-basic-concepts.md#basic-overload-dims) | 在未实例化的模板上检查。仅当模板参数种类、形参结构、命名标签及规范化约束在 α-重命名下都等价时，报重复定义错误。允许 `T is Read` 与 `T is Write` 等互不蕴含的重载共存 |
| [调用点筛选](04-calls-and-lifecycle.md#call-overload-viable) | 代入显式和推导得到的调用实参 `σ`，淘汰不满足约束的候选。为各可行候选保留原模板签名和未代入的规范化约束 |
| [调用点决胜](04-calls-and-lifecycle.md#call-overload-tiebreak) | 依次应用非泛型优先、默认实参更少优先和非形参包优先。仍需比较时，只对同构模板签名比较原约束的严格蕴含，禁止用 `σ` 触发规则 3 |

两个模板签名同构，要求模板参数列表间存在 α-重命名双射 `θ`，且展开透明 `using` 后，参与本次实参绑定的形参静态类型序列在 `θ` 下完全一致。此时，`C2` 严格强于 `C1` 的条件为 `C2 => θ(C1)` 且 `!(θ(C1) => C2)`。形参结构不等价时，不比较形参模式偏序，也不跨结构比较 `where`，直接报重载歧义。

**条件 `extend` 与关联类型**

- [`extend-specialization`](06-oop-and-interfaces.md#extend-specialization) 在包内所有模块与已加载依赖包的实现汇总后，先比较 `(TargetType, IfaceArgs)` 头部，再用上述规则判定严格偏序与精确交集覆盖。含参数包且头部互不偏序时，必须能证明结构互斥，禁止交叉重叠。
- 在[模板定义点](#gen-two-phase)，依赖类型上的 `T.Assoc` 保持抽象，不能提前采用泛化 `extend` 的 `assoc` 绑定。实例化时才代入具体类型，由唯一最特化实现解析。

---

## 3. 泛型实参自动推导

### gen-deduction

**实参自动推导与禁止反向推导边界** `[DONE]`

- 调用泛型函数、方法或构造器省略 `[...]` 时，编译器从实参静态类型自动推导：
  - 类型参数；
  - 参数包；
  - 直接出现在形参类型结构中的值泛型参数（例如从 `array[T, N]` 自动推导出 `T` 与 `N`）；
  - 当实参包含省略参数类型的 `lambda`（如 `arr.map(lambda(x) => x + 1)`）时，按 [`closure-type-inference`](04-calls-and-lifecycle.md#closure-type-inference) 执行两阶段推导：先由显式 `[...]`、`self` 及非未标注 `lambda` 实参推导可确定的模板参数，再将已定型的形参类型下推至 `lambda` 完成体检查，最后由推导出的返回类型反推剩余模板参数。
- **泛型类型限定名推导**：访问泛型类型的 `static` 方法（如 `GcRoot.alloc(obj)`）或泛型 `enum` 变体（如 `Option.Some(v)` 及 `match` 中的 `Option.Some(const v)`）时，若外层类型的模板实参可从调用实参或被匹配值唯一推导，允许省略外层 `[...]`；若无法从实参推导（如 `ptr[u8].fromAddr(addr)`、`const_ptr[u8].fromAddr(addr)`），必须在类型构造器处显式写出 `[...]`，不得将类型自身模板参数后移至方法名之后。
- 仅出现在返回类型、`where` 子句或函数体内部（且无默认值）的模板参数**不做反向推导**，调用点必须通过 `[...]` 显式指定。
- `extend` 的模板参数必须能从扩展头唯一反推。定义时按 [`extend-template-params`](06-oop-and-interfaces.md#extend-template-params) 检查，无法推导即报编译错误。声明中禁止设置默认模板参数，使用点也不能显式传入 `[...]`。

---

## 4. 参数包、值泛型参数与默认模板参数

### gen-packs-and-value-params

**参数包下标/长度/展开、值泛型合法类型与默认模板参数** `[DONE]`

- **参数包下标、长度与 `comptime for` 展开**：
  - **包下标（`Ts...[i]` / `Ns...[i]` / `args...[i]`）**：索引 `i` 必须为编译期 `usize` 常量且严格满足 `i < len`，越界直接报编译错误；类型参数包下标 `Ts...[i]` 与模板值参数包下标 `Ns...[i]` 为编译期常量；值形参包下标 `args...[i]` 的地点分类随形参包修饰符决定（按值与 `ref` 为 `MutablePlace`，`const ref` 为 `ConstPlace`）；
  - **包长度查询**：通过内置原语 **`packLen(Ts)` / `packLen(Ns)` / `packLen(args) -> usize`**（符号归属见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)）在编译期查询类型参数包、模板值参数包或值形参包的元素个数；
  - **`comptime for` 遍历参数包**：类型参数包 `Ts` 与模板值参数包 `Ns` 走 [`ct-for`](08-comptime-and-metaprog.md#ct-for) 路径 A（编译期常值源），函数 / 方法 / Lambda 值形参包 `args` 走 [`ct-for`](08-comptime-and-metaprog.md#ct-for) 路径 B（仅限语句位按位置展开，支持按值拷贝或 `ref` / `const ref` 别名绑定）；完整展开、绑定与 Smart Cast 规则以 [`ct-for`](08-comptime-and-metaprog.md#ct-for) 为准，亦可配合经典计数循环与下标 `args...[i]` 访问。
- **参数包展开（`...`）**：
  - 同一展开模式内若同时包含多个参数包（如 `foo(combine(xs, ys)...)`），要求所有参与展开的包长度严格相等并按位置同步（lockstep）展开；长度不等时报编译错误；
  - `enum` 位置载荷列表允许包含参数包展开 `Type...`（展开后按声明顺序平铺为连续位置载荷，可与前后固定位置载荷组合，如 `case Event(Args..., i32);`，禁止与命名载荷字段混排）；
  - 0 长度参数包展开为空序列（`tuple[Ts...]` 为 `tuple[]`，`(args...)` 为 `()`，1 元素 `(args...)` 为 1 元组 `(a,)`；`enum` 的 `case Invoke(Args...)` 实例化为 **0 元位置载荷变体 `case Invoke();`**——仍属带括号的载荷列表变体而非无载荷变体，不改变该 `enum` 的含载荷分类，见 [`type-enum-discriminant`](02-types-and-conversions.md#type-enum-discriminant)；在泛型中通过 `Command.Invoke(args...)` 自然展开为 `Command.Invoke()` 构造，并通过 `Command.Invoke(const args...)` / `Command.Invoke(...)` / `Command.Invoke()` 统一匹配，见 [`init-syntax-scope`](04-calls-and-lifecycle.md#init-syntax-scope) 与 [`match-pattern-semantics`](05-expressions-and-flow.md#match-pattern-semantics)）。
- **值泛型参数合法类型与单态化同一性**：
  - 允许作为值泛型参数（非 `type` 的 `TemplateParam`）的类型限定为具备确定编译期结构相等的类型：全部内置整数、`bool`、`char`、`string`、纯无载荷 `enum`、`type`、`CodeKind` 等元枚举，以及递归由上述类型构成的 `tuple` / `array` / `struct`；
  - **禁止 `f32` / `f64` 用作值泛型参数**（避免 IEEE 754 `NaN != NaN` 与 `+0.0 == -0.0` 破坏单态化实例缓存同一性）。
- **默认模板参数与递归深度上限**：
  - 默认模板参数表达式允许引用同一 `TemplateParamList` 中更早声明的模板参数（如 `template[T: type, A: type = DefaultAlloc[T]]`）；
  - 带默认值的模板参数可出现在非末尾位置（调用点可通过命名泛型实参绑定后续参数，位置实参仍按顺序依次分配）；**`extend` 声明的 `TemplateHeader` 禁止声明默认模板参数**（见 [`extend-template-params`](06-oop-and-interfaces.md#extend-template-params)）；
  - 模板递归实例化受编译器最大递归深度硬上限约束，超限直接报编译期循环/超深实例化错误。
