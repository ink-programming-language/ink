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
   - 校验模板参数头约束：每个 `TemplateParamList` 至多 1 个参数包且必须位于末尾、参数包无默认值、无重名参数；`InterfaceAssocTypeDecl` 中 `TemplateHeader` 所带的 `WhereClause` 与 `BaseClause` 之后的 `WhereClause` 至多出现其一；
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

**约束规范化与原子蕴含规则** `[DONE]`

采用对标 C++20 Concepts 的可判定规范化模型，服务于函数重载决议（[`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims)、[`call-overload-tiebreak`](04-calls-and-lifecycle.md#call-overload-tiebreak)）与条件 `extend` 严格偏序特化（[`extend-specialization`](06-oop-and-interfaces.md#extend-specialization)）：

- **规范化**：将 `where (P1, P2, ...)` 规范化为逻辑合取，仅展开顶层逻辑 `&&`、`||` 与具名 `comptime` 布尔谓词，化为原子约束的合取 / 析取范式。
- **原子约束蕴含关系（`A => B`）**支持两条确定性规则：
  1. **同源原子等价**：引用同一原子谓词且归一化实参相同；
  2. **继承与接口蕴含**：若 `Sub : Base`（接口继承链、`class` 单继承链或具体类型对接口的实现关系），则 `T is Sub` 自动蕴含 `T is Base`。
- **与条件 `extend` 头部特化及依赖关联类型的衔接**：
  - 在条件 `extend` 特化比较中，先比较 `(TargetType, IfaceArgs)` 头部模式替换特化度，再结合本规则的 `where` 约束蕴含判定严格偏序（详见 [`extend-specialization`](06-oop-and-interfaces.md#extend-specialization)）；
  - 模板定义点检查（[`gen-two-phase`](#gen-two-phase)）对依赖类型上的关联类型访问 `T.Assoc` 保持抽象，绝不提前折叠为泛化 `extend` 的 `assoc` 绑定，统一在实例化点代入具体类型后由唯一最特化实现解析。
- **可判定边界**：不对任意算术 / 值表达式执行通用 SMT 求解（例如不自动推导 `N > 5` 蕴含 `N > 0`），保证重载决议与条件 `extend` 偏序消歧的可判定性与可预测性。

---

## 3. 泛型实参自动推导

### gen-deduction

**实参自动推导与禁止反向推导边界** `[DONE]`

- 调用泛型函数、方法或构造器省略 `[...]` 时，编译器从实参静态类型自动推导：
  - 类型参数；
  - 参数包；
  - 直接出现在形参类型结构中的值泛型参数（例如从 `array[T, N]` 自动推导出 `T` 与 `N`）。
- 仅出现在返回类型、`where` 子句或函数体内部（且无默认值）的模板参数**不做反向推导**，调用点必须通过 `[...]` 显式指定。
