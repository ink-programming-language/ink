# 07. 泛型模板、`where` 约束与参数包 `[DONE]`

本册定义 Ink 的两阶段模板检查边界、`comptime` 分支的语义检查时机、`where` 约束求值模型、泛型实参自动推导边界（含 `forward` 转发形参推导与特化）以及参数包与值泛型参数规则。

- **前置参考**：[01-basic-concepts.md](01-basic-concepts.md)（重载维度）、[04-calls-and-lifecycle.md](04-calls-and-lifecycle.md)（`forward` 转发形参模式与 `forward(expr)` 原语）、[06-oop-and-interfaces.md](06-oop-and-interfaces.md)（继承与接口实现关系）、[08-comptime-and-metaprog.md](08-comptime-and-metaprog.md)（`comptime` 求值）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`TemplateHeader`、`WhereClause`、`ParamCore`、`ForwardExpr`、`BaseClause`、`ComptimeBaseIf`、`ComptimeIfStmt`、`ComptimeForStmt`、`GenericArg`）

---

## 1. 两阶段模板检查与编译期分支边界

### gen-two-phase

**模板检查时机与 `comptime` 分支三步边界** `[DONE]`

Ink 在模板定义点和实例化点分两阶段检查模板。模板内外的 `comptime if`（含 `BaseClause` 中的 `ComptimeBaseIf`）和 `comptime for` 都先解析全部分支，再按下述规则决定何时检查分支体。

1. **语法解析（Parser，Layer 2）**：对**所有分支**（命中与未命中）均执行完整文法校验，任何分支内出现语法错误均立即报错。
2. **模板定义点检查（不进入 `comptime` 分支体内部）**：
   - 校验模板参数头约束：每个 `TemplateParamList` 至多 1 个参数包且必须位于末尾、参数包无默认值、无重名参数；纯方法扩展 `extend` 的 `TemplateHeader` 禁止默认模板参数，规范化后的目标类型须按 [`extend-template-params`](06-oop-and-interfaces.md#extend-template-params) 满足纯刚性结构且全部模板参数可由目标类型结构化唯一反推；
   - 校验函数 / 方法 / Lambda 参数包与 `forward` 转发形参约束：每个参数列表最多允许 1 个形参包且不可带默认值，并保证位置实参可唯一分配（形参包之后若存在普通形参，调用点仅允许通过命名实参或默认值绑定）；`forward` 形参仅允许出现在自带 `TemplateHeader` 的非 `#[abi(...)]` 函数 / 方法中（`AttributeDecl` 与 `DecoratorDecl` 禁止），且形参类型标注禁止为顶层引用类型 `&U` / `&const U`（见 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward)）；
   - 校验模板签名与声明上下文合法性（见 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context)）；
   - 校验**位于 `comptime if / for` 分支体之外**的非依赖名（含 `comptime if / for` 与 `ComptimeBaseIf` 条件或迭代表达式本身中的非依赖名）；
   - **不深入 `comptime if / for`（含 `ComptimeBaseIf`）的分支体内部做名称解析**。
3. **实例化点完整语义检查（名称解析 + 双向类型检查 + 代码生成）**：
   - 代入具体实参（类型、编译期值、参数包以及各 `forward` 形参的调用点传递模式 `MutRef` / `ConstRef` / `OwnedRvalue`，其中若向 `forward` 形参类型位置代入引用类型 `&U` / `&const U` 直接报错），按从左到右短路求值 `where (P1, P2, ...)` 编译期 `bool` 断言合取列表（支持 `T is IDrawable`、`isUnmanaged(T)`、`N > 0`、`T == U`、成员 `using` 类型比较 `T.Item == U.Item` 及任意可复用的 `comptime func(...) -> bool` 结构化谓词配合 `typeInfo(T)`；任一项为 `false` 时在重载筛选阶段淘汰候选或在直接实例化处报约束不满足错误），再按具体实参求值并展开 `ComptimeBaseIf`、`comptime if / for` 与参数包；
   - **仅对命中分支体（及 `ComptimeBaseIf` 命中的 `BaseType`；无 `else` 且条件为 `false` 时贡献 0 项）执行名称解析、声明上下文检查与完整双向类型检查**并生成对应的实例化代码（内部产物表示见 [`arch-sema-hir-hooks`](architecture.md#arch-sema-hir-hooks)）；`where (...)` 为实例化点编译期过滤断言，模板体在代入具体实参后按具体类型完成检查，不构造独立的受限接口视图；
   - **未命中分支体完全跳过名称解析、类型检查与代码生成**（非模板函数 / 类型 / 作用域中的 `comptime if / for` 与 `ComptimeBaseIf` 遵循相同规则）。
   - **不做 `where` 约束偏序消歧**：Ink 不引入 `where` 约束子句的逻辑蕴含求解器——同一函数名下禁止仅靠不同 `where` 约束区分同形参结构的泛型重载（见 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 与 [`call-overload-tiebreak`](04-calls-and-lifecycle.md#call-overload-tiebreak)）；当需要按类型能力分流实现时，统一在单一泛型函数或单一 `extend` 内部使用 `comptime if` 与 `typeInfo(T)` 显式编写。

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

## 2. 泛型实参自动推导

### gen-deduction

**实参自动推导与禁止反向推导边界** `[DONE]`

- 调用泛型函数、方法或构造器省略 `[...]` 时，编译器从实参静态类型自动推导：
  - 类型参数；
  - 参数包；
  - 直接出现在形参类型结构中的值泛型参数（例如从 `array[T, N]` 自动推导出 `T` 与 `N`）；
  - 当实参包含省略参数类型的 `lambda`（如 `arr.map(lambda(x) => x + 1)`）时，按 [`closure-type-inference`](04-calls-and-lifecycle.md#closure-type-inference) 执行两阶段推导：先由显式 `[...]`、`self` 及非未标注 `lambda` 实参推导可确定的模板参数，再将已定型的形参类型下推至 `lambda` 完成体检查，最后由推导出的返回类型反推剩余模板参数；
  - 对带 `forward` 修饰的转发形参（`forward x: T`、`forward args: Ts...` 等），推导时剥离 `forward` 修饰并**仅从实参的非引用值类型推导纯净值类型**（绝不将 `T` 推导为 `&U` 或 `&const U`），同时独立记录调用点各实参的传递模式（`MutRef` / `ConstRef` / `OwnedRvalue`，见 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward)）。
- **泛型类型限定名与构造器推导**：调用泛型类型构造器（如 `Wrapper(v)`、`new Wrapper(v)`）或访问泛型类型的 `static` 方法（如 `Wrapper.from(v)`）时，若外层类型的模板实参可从调用实参唯一推导，允许省略外层 `[...]`；若无法从实参推导（如 `Wrapper[u8].empty()`、`new Wrapper[u8]()`），必须在类型构造器处显式写出 `[...]`，不得将类型自身模板参数后移至方法名之后（前置原生指针类型调用静态方法时须用括号包裹类型，如 `(*u8).fromAddr(addr)`、`(*const u8).fromAddr(addr)`）。
- 仅出现在返回类型、`where` 子句或函数体内部（且无默认值）的模板参数**不做反向推导**，调用点必须通过 `[...]` 显式指定。
- 纯方法扩展 `extend TargetType { ... }` 规范化后的目标类型须为纯刚性结构（禁止依赖模板参数的计算表达式与同列表多包展开，相关关系统一写入 `where`），且全部模板参数必须能从 `TargetType` 唯一反推。定义时按 [`extend-template-params`](06-oop-and-interfaces.md#extend-template-params) 检查，违者立即报编译错误。声明中禁止设置默认模板参数，使用点也不能显式传入 `[...]`。

---

## 3. 参数包、值泛型参数与默认模板参数

### gen-packs-and-value-params

**参数包下标/长度/展开、值泛型合法类型与默认模板参数** `[DONE]`

- **参数包下标、长度与 `comptime for` 展开**：
  - **包下标（`Ts...[i]` / `Ns...[i]` / `args...[i]` / `xs...[i]`）**：索引 `i` 必须为编译期 `usize` 常量且严格满足 `i < len`，越界直接报编译错误；类型参数包下标 `Ts...[i]` 与模板值参数包下标 `Ns...[i]` 为编译期常量；值形参包下标 `args...[i]` 的地点分类随对应形参类型或转发模式决定（按值 `T`、`&T` 与 `MutRef` `forward` 为 `MutablePlace`，`&const T`、`ConstRef` `forward` 与裸访问 `OwnedRvalue` `forward` 为 `ConstPlace`；对 `forward` 形参包执行 `forward(args...[i])` 或 `forward(args)...` 按各元素自身模式独立保类展开并独立跟踪 `OwnedRvalue` 的已移出状态）；闭包参数包捕获 `xs...[i]`（见 [`closure-capture-value`](04-calls-and-lifecycle.md#closure-capture-value) 与 [`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref)）按捕获方式决定（按值 / 移动与 `&const` 捕获为 `ConstPlace`，`&` 捕获为 `MutablePlace`）；
  - **包长度查询**：通过内置原语 **`packLen(Ts)` / `packLen(Ns)` / `packLen(args)` / `packLen(xs) -> usize`**（符号归属见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)）在编译期查询类型参数包、模板值参数包、值形参包或闭包已捕获值包的元素个数；
  - **`comptime for` 遍历参数包**：类型参数包 `Ts` 与模板值参数包 `Ns` 走 [`ct-for`](08-comptime-and-metaprog.md#ct-for) 路径 A（编译期常值源），函数 / 方法 / Lambda 值形参包 `args` 及闭包已捕获值包 `xs` 走 [`ct-for`](08-comptime-and-metaprog.md#ct-for) 路径 B（仅限语句位按位置展开，支持按值拷贝或 `&` / `&const` 别名绑定）；完整展开与绑定规则以 [`ct-for`](08-comptime-and-metaprog.md#ct-for) 为准，亦可配合经典计数循环与下标 `args...[i]` / `xs...[i]` 访问。
- **参数包展开（`...`）**：
  - 同一展开模式内若同时包含多个参数包（如 `foo(combine(xs, ys)...)`），要求所有参与展开的包长度严格相等并按位置同步（lockstep）展开；长度不等时报编译错误；
  - 0 长度参数包展开为空序列（`tuple[Ts...]` 为 `tuple[]`，`(args...)` 为 `()`，1 元素 `(args...)` 为 1 元组 `(a,)`）。
- **值泛型参数合法类型与单态化同一性**：
  - 允许作为值泛型参数（非 `type` 的 `TemplateParam`）的类型限定为具备确定编译期结构相等的类型：全部内置整数、`bool`、`char`、`string`、`enum`（均为纯标量判别值）、`type`、`CodeKind` 等元枚举，以及递归由上述类型构成的 `tuple` / `array` / `struct`；
  - **禁止 `f32` / `f64` 用作值泛型参数**（避免 IEEE 754 `NaN != NaN` 与 `+0.0 == -0.0` 破坏单态化实例缓存同一性）。
- **默认模板参数与递归深度上限**：
  - 默认模板参数表达式允许引用同一 `TemplateParamList` 中更早声明的模板参数（如 `template[T: type, A: type = DefaultAlloc[T]]`）；
  - 带默认值的模板参数可出现在非末尾位置（调用点可通过命名泛型实参绑定后续参数，位置实参仍按顺序依次分配）；**`extend` 声明的 `TemplateHeader` 禁止声明默认模板参数**（见 [`extend-template-params`](06-oop-and-interfaces.md#extend-template-params)）；
  - 模板递归实例化受编译器最大递归深度硬上限约束，超限直接报编译期循环/超深实例化错误。
