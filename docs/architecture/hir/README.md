# `ink::hir` 单层高层语义中间表示

- **源码路径**：`src/include/ink/hir/`、`src/lib/hir/`
- **下游消费方**：[`ink::sema::flow`](../sema/flow.md#arch-sema-flow)、[`ink::sema::comptime`](../sema/comptime.md#arch-sema-comptime)、[`ink::inkmeta`](../inkmeta/schema.md#arch-inkmeta-bodies)、[`ink::codegen`](../codegen/README.md#arch-codegen)

| 文档 | 内容与定位 |
| --- | --- |
| [`types.md`](types.md) | 规范类型表 `TypeTable`、类型传染标志 `TypeFlags`、目标布局 `LayoutTable`、类虚表与接口表、[返回槽判定](types.md#返回槽与物理返回方式)、[目标 ABI 分类器](../codegen/abi.md#目标-abi-分类结果)与[装饰参数字节数](types.md#装饰参数字节数) |
| [`nodes.md`](nodes.md) | `HirModule`、`HirFuncBody`、局部槽与清理作用域、[协程体与挂起点](nodes.md#arch-hir-async)、`HirStmt` 结构化语句与 `HirExpr` 表达式/构造计划 |
| [`builder.md`](builder.md) | `HirArena` 分块线性分配器、`MutableHirFuncBody` 预封口视图与 `HirBuilder` 统一构造接口 |

---

### arch-hir

**单层定型与展开语义表示** `[DONE]`

Ink 的语法控制流完全结构化，无 `goto`、无 `switch` 分支贯穿、无异常栈展开，也不需要基于基本块控制流图的借用生命周期区域求解器。因此编译器不设独立的 CFG 级 MIR，仅在 [`AST`](../../../src/include/ink/frontend/parser/parser.h) 与后端 LLVM IR 之间保留**单层定型与展开后的高层语义中间表示（`ink::hir`）**。

同一份函数体在构建期经 [`HirBuilder`](builder.md#arch-hir-builder) 构造并通过 [`MutableHirFuncBody`](builder.md#arch-hir-builder) 可变视图供 [`FlowAnalyzer`](../sema/flow.md#arch-sema-flow) 完成流敏感回填后，封口冻结为只读不可变的 `const HirFuncBody*`，统一服务下游阶段：

1. **流敏感语义校验（[`FlowAnalyzer`](../sema/flow.md#arch-sema-flow)）**：在封口前的 `MutableHirFuncBody` 上执行结构化前向数据流遍历，完成[构造器字段确定性初始化](../../semantic/04-calls-and-lifecycle.md#init-definite)、[局部绑定移动状态](../../semantic/03-memory-and-ownership.md#mem-raii-move)、初始化与条件清理标志 `DropFlag` 分配、[赋值写入模式选择](../../semantic/03-memory-and-ownership.md#mem-raii-assign)、`return` 隐式移动判定与 [`defer` 移动冲突检查](../../semantic/04-calls-and-lifecycle.md#drop-order)，完成后调用 [`HirBuilder::finalizeAfterFlow`](builder.md#arch-hir-builder) 将所有槽位、清理链与语句切片冻结为 `HirArena` 中的只读 `const HirFuncBody*`。
2. **编译期解释执行（[`ComptimeEvaluator`](../sema/comptime.md#arch-sema-comptime)）**：直接在只读 `HirFuncBody` 上解释求值，完整保留静态类型、`union` 活跃字段、指针出处、槽位初始化位图与符号重定位。其中 `HirEvalQuoteExpr` 指向由 [`SemaSession`](../sema/session.md#arch-sema-session) 持有的 `QuoteTemplate` 词法模板池。
3. **跨包元数据持久化（[`CheckedHirEvalBody`](../inkmeta/schema.md#arch-inkmeta-bodies)）**：将可跨包求值的具体函数与方法序列化写入 `.inkmeta` 的 `Bodies` 分区，导入方仅在发生跨包 `comptime` 调用时按需经 [`HirBuilder::finishDeserializedFunction`](builder.md#arch-hir-builder) 反序列化回只读 `HirFuncBody`。
4. **LLVM IR 代码生成（[`ink::codegen`](../codegen/README.md#arch-codegen)）**：将非 [`IsComptimeOnly`](../../semantic/08-comptime-and-metaprog.md#ct-only-types) 的具体函数降低为 LLVM IR，供 AOT 发射。[协程的分段计划](../codegen/emit.md#arch-codegen-async)仅在发射时构建。

## 进入 `ink::hir` 前已消除的语法结构

| 源语法结构 | 进入 HIR 时的状态 | 规范依据 |
| --- | --- | --- |
| `comptime if`、`comptime for`、`SpliceDecl`、`SplicePackStmt`、`$#(name)` | 已按具体实参求值并原位平铺展开，未命中分支不进入 HIR | [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase)、[`ct-for`](../../semantic/08-comptime-and-metaprog.md#ct-for) |
| 语句级 `comptime { ... }` 与局部 `comptime var` / `comptime const` | 展开块不进入运行期 HIR。运行期读取使用 `ConstValId` 快照节点。合成求值体中的捕获见[闭包降低](../sema/check.md#arch-sema-desugar) | [`ct-eval-forms`](../../semantic/08-comptime-and-metaprog.md#ct-eval-forms)、[`ct-var-scope`](../../semantic/08-comptime-and-metaprog.md#ct-var-scope) |
| `@decorator`（含 `Wrap`） | 结构装饰器产物已注入宿主声明列表；`Wrap` 已拆分为外层包装函数与匿名私有原实现函数 | [`meta-expand-order`](../../semantic/08-comptime-and-metaprog.md#meta-expand-order)、[`meta-decorator-slots`](../../semantic/08-comptime-and-metaprog.md#meta-decorator-slots) |
| 命名实参、默认参数表达式、重载与泛型推导 | 已按形参声明槽位对齐，保留[左到右求值顺序](../../semantic/01-basic-concepts.md#basic-exec-order)，绑定到唯一具体 `DefId` 或单态化实例 | [`call-arg-syntax`](../../semantic/04-calls-and-lifecycle.md#call-arg-syntax)、[`call-overload-viable`](../../semantic/04-calls-and-lifecycle.md#call-overload-viable) |
| `for await` | [生成器循环降级](../sema/check.md#arch-sema-generators)产生结构化循环、源槽和取得下一项的调用。隐式等待沿用 [`HirAwaitExpr`](nodes.md#arch-hir-async) | [`async-for-await`](../../semantic/11-coroutines-and-async.md#async-for-await) |
| `for-in`、`0..n`、协议集合字面量、`?.`、`orelse`、运算符重载 | 已通过 [`WellKnownItems`](../sema/session.md#arch-sema-core-items) 与协议方法脱糖为显式临时槽、方法调用与结构化条件或循环 | [`iter-for-in`](../../semantic/05-expressions-and-flow.md#iter-for-in)、[`op-optional-chain`](../../semantic/05-expressions-and-flow.md#op-optional-chain) |
| 透明类型别名 `using` | 所有 HIR 节点仅持有展开透明别名后的规范 `TypeId` | [`type-alias-using`](../../semantic/02-types-and-conversions.md#type-alias-using) |
