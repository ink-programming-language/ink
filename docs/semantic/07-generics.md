# 07. 泛型模板、`where` 约束与参数包 `[DONE]`

本册定义 Ink 的两阶段模板检查边界、`comptime` 分支的语义检查时机、`where` 约束求值模型、泛型实参自动推导边界（含 `forward` 转发形参推导与特化）以及参数包与值泛型参数规则。

- **前置参考**：[01-basic-concepts.md](01-basic-concepts.md)（重载维度）、[04-calls-and-lifecycle.md](04-calls-and-lifecycle.md)（`forward` 转发形参模式与 `forward(expr)` 原语）、[06-oop-and-interfaces.md](06-oop-and-interfaces.md)（继承与接口实现关系）、[08-comptime-and-metaprog.md](08-comptime-and-metaprog.md)（`comptime` 求值）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`TemplateHeader`、`TemplateParamList`、`TemplateParam`、`WhereClause`、`ParamCore`、`ForwardExpr`、`BaseClause`、`ComptimeBaseIf`、`ComptimeIfExpr`、`ComptimeIfStmt`、`ComptimeTopLevelIf`、`ComptimeMemberIf`、`ComptimeInterfaceIf`、`ComptimeForStmt`、`ComptimeTopLevelFor`、`ComptimeMemberFor`、`ComptimeInterfaceFor`、`GenericArgs`、`GenericArg`）

---

## 1. 两阶段模板检查与编译期分支边界

### gen-two-phase

**模板检查时机与 `comptime` 分支三步边界** `[DONE]`

Ink 在模板定义点和实例化点分两阶段检查模板。模板内外的 `comptime if`（含 `BaseClause` 中的 `ComptimeBaseIf`）和 `comptime for` 都先解析全部分支，再按下述规则决定何时检查分支体。

1. **语法解析（Parser，Layer 2）**：对**所有分支**（命中与未命中）均执行完整文法校验，任何分支内出现语法错误均立即报错（其中 `quote` 体在 Layer 2 按括号配平采集，其按 `CodeKind` 的内部语法校验推迟至该 `quote` 所在活跃分支求值期）。
2. **模板定义点检查（不进入 `comptime` 分支体内部）**：
   - 校验模板参数头约束：每个 `TemplateParamList` 至多 1 个参数包且必须位于末尾、参数包无默认值、无重名参数；纯方法扩展 `extend` 须在定义点通过 [`extend-template-params`](06-oop-and-interfaces.md#extend-template-params) 校验；
   - 校验函数 / 方法 / Lambda 参数包与 `forward` 转发形参约束：每个参数列表最多允许 1 个形参包且不可带默认值，并保证位置实参可唯一分配（形参包之后若存在普通形参，调用点仅允许通过命名实参或默认值绑定）；`forward` 形参仅允许出现在自带 `TemplateHeader` 的非 `#[abi(...)]` 函数 / 方法中（`AttributeDecl` 与 `DecoratorDecl` 禁止），且形参类型标注禁止为顶层引用类型 `&U` / `&const U`（见 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward)）；
   - 校验模板签名与声明上下文合法性（见 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context)）；贴附在泛型模板自身声明上的 `@decorator` 在**模板定义点单次展开**（见 [`meta-decorator-slots`](08-comptime-and-metaprog.md#meta-decorator-slots)），而携带依赖实参的 `#[attribute]` 推迟至实例化点求值；
   - **依赖名与非依赖名划分**：依赖当前外层模板参数的类型、表达式或成员访问称为依赖名，其余称为非依赖名；校验**位于 `comptime if / for`（含 `ComptimeBaseIf`）分支体之外**的全部非依赖名与非依赖表达式（含分支体外的非依赖 `ComptimeBlock`，以及 `comptime if / for` 与 `ComptimeBaseIf` 条件/迭代表达式本身中的非依赖名）；
   - **不深入 `comptime if / for`（含 `ComptimeBaseIf`）的分支体内部做名称解析**。
3. **实例化点完整语义检查（名称解析 + 双向类型检查 + 代码生成）**：
   - **实参代入与 `where` 短路求值**：代入具体实参（类型、编译期值、参数包以及各 `forward` 形参的调用点传递模式 `MutRef` / `ConstRef` / `OwnedRvalue`），按从左到右**短路求值** `where (P1, P2, ...)` 编译期 `bool` 断言合取列表——支持 `T is IDrawable`、`isUnmanaged(T)`、`N > 0`、`T == U`、成员 `using` 类型比较 `T.Item == U.Item` 及任意 `comptime func(...) -> bool` 结构化谓词配合 `typeInfo(T)`；前置谓词 `P_k` 求值为 `false` 时跳过后续 `P_{k+1}...` 的名称解析与类型检查（单个谓词内部的 `&&` / `||` 当左操作数为展开期已知 `false` / `true` 时同理短路跳过右侧检查）；
   - **重载候选淘汰（SFINAE）与硬错误边界**：在函数/方法重载筛选阶段，若候选模板在签名类型代换中失败（如 `T.Item` 不存在、数组长度非法）或 `where` 断言求值为 `false`，静默淘汰该候选并继续检查其余重载；但以下情形构成**硬编译错误**而不静默淘汰：调用 `compileError(...)`、超出 `comptime` 资源或模板递归深度上限、向 `forward` 形参类型位置显式代入顶层引用类型 `&U` / `&const U`，以及候选胜出后进入函数体内部发生的任何语义错误；直接实例化泛型类型或单候选模板时 `where` 为 `false` 直接报约束不满足错误；
   - **模板内 `extend` 可见性（定义点闭合原则）**：实例化点在模板体内解析 `extend` 方法与结构化协议（`toString`、`__iter__`、`__add__` 等）时，严格遵循 [`extend-methods`](06-oop-and-interfaces.md#extend-methods)——仅检索模板定义所在模块（及其模块导入）、隐式 Prelude（`std.core`）以及实参类型 `T` 自身主定义与基类成员，绝不引入调用点模块额外导入的 `extend`；
   - **分支展开与未命中跳过**：按具体实参求值并展开 `ComptimeBaseIf`、`comptime if / for` 与参数包，**仅对命中分支体（及 `ComptimeBaseIf` 命中的 `BaseType`；无 `else` 且条件为 `false` 时贡献 0 项）执行名称解析、声明上下文检查与完整双向类型检查**并生成对应的实例化代码（内部产物表示见 [`arch-sema-hir-hooks`](architecture.md#arch-sema-hir-hooks)）；**未命中分支体完全跳过名称解析、类型检查与代码生成**（非模板上下文中的 `comptime if / for` 与 `ComptimeBaseIf` 遵循相同规则）；
   - **不做 `where` 约束偏序消歧**：同一函数名下禁止仅靠不同 `where` 约束区分同形参结构的泛型重载（见 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 与 [`call-overload-tiebreak`](04-calls-and-lifecycle.md#call-overload-tiebreak)）；按类型能力分流实现统一在单一泛型函数或单一 `extend` 内部使用 `comptime if` 与 `typeInfo(T)` 显式编写。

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

- **显式泛型实参绑定（`GenericArgs`）**：显式写出 `[...]` 时，所有位置泛型实参必须位于命名泛型实参（`Name = Arg`）之前，禁止重复绑定同一模板参数；模板参数包（`Ts: type...` / `Ns: T...`）仅允许由尾部位置实参匹配，禁止按命名实参绑定。
- **自动推导规则（省略全部或部分 `[...]`）**：调用泛型函数、方法或构造器省略全部或部分 `[...]` 时，编译器先展开透明 `using` 类型别名，再从显式传入实参的静态类型自动推导剩余模板参数：
  - 类型参数；
  - 参数包；
  - 直接出现在形参类型结构中的值泛型参数（例如从 `array[T, N]` 自动推导出 `T` 与 `N`）；
  - **未定型字面量统一与不触发隐式转换**：推导阶段**不执行**隐式类型转换（同一模板参数 `T` 的多个推导来源若产生不同具体类型如 `*Derived` 与 `*Base` 直接推导失败，不求公共超类型）；若同一 `T` 同时面对具体数值类型与未定型数字表达式（如 `same(cast[i32](1), 2)`），未定型表达式按该唯一具体数值类型定型并做范围校验（得 `T = i32`）；若全部来源均为未定型数字表达式（如 `same(1, 2)`），按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型（`i64` / `f64`）；调用处被省略的默认函数实参不参与模板参数推导；
  - 当实参包含省略参数类型的 `lambda`（如 `arr.map(lambda(x) => x + 1)`）时，按 [`closure-type-inference`](04-calls-and-lifecycle.md#closure-type-inference) 执行两阶段推导：先由显式 `[...]`、`self` 及非未标注 `lambda` 实参推导可确定的模板参数，再将已定型的形参类型下推至 `lambda` 完成体检查，最后由推导出的返回类型反推剩余模板参数；
  - 对带 `forward` 修饰的转发形参（`forward x: T`、`forward args: Ts...` 等），推导时剥离 `forward` 修饰并**仅从实参的非引用值类型推导纯净值类型**（绝不将 `T` 推导为 `&U` 或 `&const U`），同时独立记录调用点各实参的传递模式（`MutRef` / `ConstRef` / `OwnedRvalue`，见 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward)）。
- **泛型类型限定名与构造器推导**：调用泛型类型构造器（如 `Wrapper(v)`、`new Wrapper(v)`）或访问泛型类型的 `static` 方法（如 `Wrapper.from(v)`）时，若外层类型的模板实参可从调用实参唯一推导，允许省略外层 `[...]`；若无法从实参推导（如 `Wrapper[u8].empty()`、`new Wrapper[u8]()`），必须在类型构造器处显式写出 `[...]`，不得将类型自身模板参数后移至方法名之后（前置原生指针类型调用静态方法时须用括号包裹类型，如 `(*u8).fromAddr(addr)`、`(*const u8).fromAddr(addr)`）。
- 仅出现在返回类型、`where` 子句或函数体内部（且无默认值）的模板参数**不做反向推导**，调用点必须通过 `[...]` 显式指定。
- 纯方法扩展 `extend TargetType { ... }` 的模板参数由接收者静态类型结构化反推，其刚性目标约束与定义点校验见 [`extend-template-params`](06-oop-and-interfaces.md#extend-template-params)。

---

## 3. 参数包、值泛型参数与默认模板参数

### gen-packs-and-value-params

**参数包下标/长度/展开、值泛型合法类型与默认模板参数** `[DONE]`

- **参数包下标、长度与 `comptime for` 展开**：
  - **包下标（`Ts...[i]` / `Ns...[i]` / `args...[i]` / `xs...[i]`）**：索引 `i` 必须为编译期 `usize` 常量且严格满足 `i < len`，越界直接报编译错误；类型参数包下标 `Ts...[i]` 与模板值参数包下标 `Ns...[i]` 为编译期常量；值形参包下标 `args...[i]` 的地点分类随对应形参类型或转发模式决定（按值 `T`、`&T` 与 `MutRef` `forward` 为 `MutablePlace`，`&const T`、`ConstRef` `forward` 与裸访问 `OwnedRvalue` `forward` 为 `ConstPlace`；对 `forward` 形参包执行 `forward(args...[i])` 或 `forward(args)...` 按各元素自身模式独立保类展开并独立跟踪 `OwnedRvalue` 的已移出状态）；闭包参数包捕获 `xs...[i]`（见 [`closure-capture-value`](04-calls-and-lifecycle.md#closure-capture-value) 与 [`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref)）按捕获方式决定（按值 / 移动与 `&const` 捕获为 `ConstPlace`，`&` 捕获为 `MutablePlace`）；
  - **包长度查询**：通过编译器特殊原语（Special Form，不可脱离调用作为一等函数值，符号归属见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)）**`packLen(Ts)` / `packLen(Ns)` / `packLen(args)` / `packLen(xs) -> usize`** 在编译期查询类型参数包、模板值参数包、值形参包或闭包已捕获值包的元素个数；
  - **`comptime for` 遍历参数包**：类型参数包 `Ts` 与模板值参数包 `Ns` 走 [`ct-for`](08-comptime-and-metaprog.md#ct-for) 路径 A（编译期常值源），函数 / 方法 / Lambda 值形参包 `args` 及闭包已捕获值包 `xs` 走 [`ct-for`](08-comptime-and-metaprog.md#ct-for) 路径 B（仅限语句位按位置展开，支持按值拷贝或 `&` / `&const` 别名绑定）；完整展开与绑定规则以 [`ct-for`](08-comptime-and-metaprog.md#ct-for) 为准，亦可配合经典计数循环与下标 `args...[i]` / `xs...[i]` 访问。
- **参数包展开（`...`）**：
  - 同一展开模式内若同时包含多个参数包（如 `foo(combine(xs, ys)...)`），要求所有参与展开的包长度严格相等并按位置同步（lockstep）展开；长度不等时报编译错误；
  - 0 长度参数包展开为空序列（`tuple[Ts...]` 为 `tuple[]`，`(args...)` 为 `()`，1 元素 `(args...)` 为 1 元组 `(a,)`）。
- **值泛型参数合法类型与单态化同一性**：
  - 独立类型模板参数写作 `T: type`（或 `Ts: type...`）；值泛型参数写作 `V: ParamType`（`ParamType` 允许依赖同一 `TemplateParamList` 中更早声明的类型模板参数，例如 `template[T: type, DefaultVal: T]`，在实例化点校验代入后的具体 `ParamType`）；
  - 允许作为值泛型参数类型的范围限定为具备确定编译期结构相等的类型：全部内置整数、`bool`、`char`、`string`、`enum`（纯标量判别值）、一等 `type`（可嵌于复合值参数如 `tuple[type, usize]` 中）、内置元枚举（`CodeKind`、`MetaTarget`、`AttrRetention`、`DecoratorMode`、`TypeKind`、`RuntimeTypeKind`），以及递归由上述类型构成的 **`?T`**、`tuple`、`array` 与 **`struct`**（作为值泛型参数的 `struct` 须满足 `HasInteriorMut == false`、非 `IsNonMovable`、无用户自定义 `__deinit__`，且全部实例字段类型递归合法；单态化同一性按**逐字段结构相等**判定，忽略用户自定义 `__eq__`）；
  - **禁止 `f32` / `f64` 用作值泛型参数**（避免 IEEE 754 `NaN != NaN` 与 `+0.0 == -0.0` 破坏单态化实例缓存同一性）。
- **默认模板参数与递归深度上限**：
  - 默认模板参数表达式允许引用同一 `TemplateParamList` 中更早声明的模板参数（如 `template[T: type, A: type = DefaultAlloc[T]]`）；
  - 带默认值的模板参数可出现在非末尾位置（调用点可通过命名泛型实参绑定后续参数，位置实参仍按顺序依次分配）；**`extend` 声明的 `TemplateHeader` 禁止声明默认模板参数**（见 [`extend-template-params`](06-oop-and-interfaces.md#extend-template-params)）；
  - 模板递归实例化受编译器最大递归深度硬上限约束，超限直接报编译期循环/超深实例化错误。
