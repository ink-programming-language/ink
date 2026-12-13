# 07. 泛型模板、`where` 偏序消歧与参数包 `[DONE]`

本册定义 Ink 的两阶段模板检查边界、`comptime` 分支的语义检查时机、`where` 约束偏序消歧（Subsumption）模型以及泛型实参自动推导边界。

- **前置参考**：[01-basic-concepts.md](01-basic-concepts.md)（重载维度）、[06-oop-and-interfaces.md](06-oop-and-interfaces.md)（继承与接口实现关系）、[08-comptime-and-metaprog.md](08-comptime-and-metaprog.md)（`comptime` 求值）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`TemplateHeader`、`WhereClause`、`ComptimeIfStmt`、`ComptimeMatchStmt`、`ComptimeForStmt`、`GenericArg`）

---

## 1. 两阶段模板检查与编译期分支边界

### gen-two-phase

**模板检查时机与 `comptime` 分支三步边界** `[DONE]`

Ink 采用两阶段模板检查，并与 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf) 中编译期分支“仅对命中分支做语义检查”的约定严格对齐。模板内与非模板内的 `comptime if / match / for` 遵循一致的三步检查边界：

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

采用对标 C++20 Concepts 的可判定规范化模型，服务于函数重载决议（[`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims)、[`call-overload-tiebreak`](04-calls-and-lifecycle.md#call-overload-tiebreak)）与条件 `extend` 严格偏序特化（[`extend-specialization`](06-oop-and-interfaces.md#extend-specialization)）：

- **模板级规范化（不先代入调用实参折叠为 `true`）**：将 `where (P1, P2, ...)` 在**未代入调用点具体实参的模板符号级**规范化为逻辑合取，仅展开顶层逻辑 `&&`、`||` 与具名 `comptime` 布尔谓词体，化为原子约束的合取 / 析取范式。
- **原子约束蕴含关系（`A => B`）**支持三条确定性规则：
  1. **同源原子等价**：引用同一原子谓词（如内置 `isUnmanaged(T)` 或具名 `comptime` 布尔谓词），且在模板参数 α-重命名对齐（或条件 `extend` 头部相对替换 `θ`）后归一化实参相同；
  2. **继承与接口蕴含**：遵循 [`iface-self-inheritance`](06-oop-and-interfaces.md#iface-self-inheritance) 的传递边界，当满足以下情形之一时，`T is Sub` 自动蕴含 `T is Base`（若 `Base` 带命名关联类型绑定如 `Iface[Item = i32]`，则须同步满足对应 `implOf[Sub, Iface].Item == i32`）：
     - **接口继承链**：`Sub`、`Base` 均为 `interface` 且 `Sub` 直接或间接继承 `Base`（`T` 自身未变更，无论 `Base` 是否为 `Self` 依赖接口均恒成立）；
     - **`class` 单继承链**：`Sub`、`Base` 均为 `class` 且 `Sub` 直接或间接继承 `Base`；
     - **具体类型对接口的实现关系**（`Sub` 为具体类型、`Base` 为 `interface` 且 `Sub` 实现了 `Base`）：若 `Sub` 为无继承类型（`struct` / `enum` / `union` / 内置值类型，或 `#[final] class`），无论 `Base` 是否为 `Self` 依赖接口均成立；若 `Sub` 为**非 `#[final]` 的 `class`**，则**仅当 `Base` 为非 `Self` 依赖接口时**成立——若 `Base` 为 `Self` 依赖接口（如 `Clone`），因 `Sub` 的派生类不自动继承 `Base`，`T is Sub` **不**蕴含 `T is Base`；
  3. **头部替换后的地面约束化简（仅限条件 `extend` 特化与交集校验）**：仅在 [`extend-specialization`](06-oop-and-interfaces.md#extend-specialization) 的包编译边界全量校验中，当头部模式单向真替换或无参数包头部的一阶最一般合一 `θ`（如 `extend Box[i32] : I` 通过 `θ = { T -> i32 }` 匹配 `extend Box[T] : I` 得到的 `i32 is Comparable` 或 `isUnmanaged(i32)`，或 `Pair[i32, T]` 与 `Pair[U, string]` 合一得到的 `string is A`、`isUnmanaged(string)`、`i32 is B`）产生不含模板参数的地面原子约束时，才基于全量汇总表与包级孤儿 / DAG 封闭性将其规范化简为恒真 `true`（静态成立）或恒假 `false`（静态不成立，使合取交集约束坍缩为 `false` 从而判定重叠域为空；其中派生 `class` 对基类所实现 `Self` 依赖接口的地面查询 `Derived is SelfDepIface` 在 `Derived` 自身未显式实现时按 [`iface-self-inheritance`](06-oop-and-interfaces.md#iface-self-inheritance) 静态化简为 `false`；求值遇跨接口循环约束时按 [`arch-sema-session`](architecture.md#arch-sema-session) 报编译错误）。**函数 / 方法重载的模板级 `where` 比较禁止对调用点具体实参替换 `σ` 执行地面约束化简**。
- **函数重载决议中的比较时机边界（仅限同构模板签名）**：
  - **声明登记期（[`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims)）**：在未实例化模板级校验重载共存——仅当两个泛型声明的模板参数种类、形参结构、命名标签及规范化 `where` 约束在 α-重命名下完全等价时报重复定义错误，允许互不蕴含的 `where` 重载（如 `where (T is Read)` 与 `where (T is Write)`）共存；
  - **调用点筛选期（[`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable)）**：代入调用点具体实参 `σ`（含显式 `[...]` 与推导实参）求值 `where` 约束并淘汰不满足者，同时**保留各可行候选原始未代入的模板签名与规范化 `where` 约束**；
  - **调用点决胜期（[`call-overload-tiebreak`](04-calls-and-lifecycle.md#call-overload-tiebreak)）**：仅在非泛型优先、更少默认实参优先与非形参包优先之后，且两个可行泛型候选满足**同构模板签名**（存在模板参数列表间的一一对应 α-重命名双射 `θ`，且经透明 `using` 展开后参与本次调用实参绑定的形参静态类型序列在 `θ` 下完全一致）时，才在**未代入调用实参 `σ` 的模板级**执行 `where` 严格蕴含比较（`C2 => θ(C1)` 且 `!(θ(C1) => C2)`，不触发规则 3）；对形参结构不等价的多个泛型候选不做形参模式偏序，亦不跨结构比较 `where`，直接报重载歧义错误。
- **与条件 `extend` 头部特化及依赖关联类型的衔接**：
  - 在条件 `extend` 特化比较与交集闭合校验中，于包编译边界全量汇总完成全部模块及依赖包实现后静态构建偏序表时，先比较 `(TargetType, IfaceArgs)` 头部单向模式替换 / 无参数包一阶最一般合一 `θ`（含参数包且头部互不偏序时按结构互斥校验、禁止交叉重叠），再结合本规则（含规则 3 对 `θ` 的地面化简）判定严格偏序与精确交集覆盖（详见 [`extend-specialization`](06-oop-and-interfaces.md#extend-specialization)）；
  - 模板定义点检查（[`gen-two-phase`](#gen-two-phase)）对依赖类型上的关联类型访问 `T.Assoc` 保持抽象，不提前折叠为泛化 `extend` 的 `assoc` 绑定，统一在实例化点代入具体类型后由唯一最特化实现解析。
- **可判定边界**：不对任意算术 / 值表达式执行通用 SMT 求解（例如不自动推导 `N > 5` 蕴含 `N > 0`），保证重载决议与条件 `extend` 偏序消歧的可判定性与可预测性。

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
- **`extend` 声明模板参数推导边界**：`extend` 声明不存在使用点显式传入 `[...]` 的语法；其全部模板参数均须在模板定义点满足 [`extend-template-params`](06-oop-and-interfaces.md#extend-template-params) 的扩展头结构化唯一反推要求（仅出现在 `where`、`extend` 定义体 / `assoc` 绑定、关联类型投影、非裸值表达式或透明 `using` 展开后被丢弃位置的参数均不予反向推导，且禁止以默认模板参数兜底，定义点直接报编译错误）。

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
