# `ink::sema::check` 双向类型检查、重载决议、转换、脱糖与 HIR 降低

- **源码路径**：`src/include/ink/sema/check/`（`type_checker.h`、`untyped_numeric.h`、`overload_resolver.h`、`conversion_checker.h`、`protocol_desugarer.h`、`switch_checker.h`）、`src/lib/sema/check/`
- **关联规范**：[`type-literal-default`](../../semantic/02-types-and-conversions.md#type-literal-default)、[`conv-numeric-explicit`](../../semantic/02-types-and-conversions.md#conv-numeric-explicit)、[`conv-implicit`](../../semantic/02-types-and-conversions.md#conv-implicit)、[`conv-explicit-cast`](../../semantic/02-types-and-conversions.md#conv-explicit-cast)、[`arith-int-wrapping`](../../semantic/02-types-and-conversions.md#arith-int-wrapping)–[`arith-float`](../../semantic/02-types-and-conversions.md#arith-float)、[`place-category`](../../semantic/03-memory-and-ownership.md#place-category)、[`call-arg-syntax`](../../semantic/04-calls-and-lifecycle.md#call-arg-syntax)、[`call-param-ref`](../../semantic/04-calls-and-lifecycle.md#call-param-ref)、[`call-param-const-ref`](../../semantic/04-calls-and-lifecycle.md#call-param-const-ref)、[`call-param-class-self`](../../semantic/04-calls-and-lifecycle.md#call-param-class-self)–[`call-overload-tiebreak`](../../semantic/04-calls-and-lifecycle.md#call-overload-tiebreak)、[`closure-type-anon`](../../semantic/04-calls-and-lifecycle.md#closure-type-anon)–[`closure-type-inference`](../../semantic/04-calls-and-lifecycle.md#closure-type-inference)、[`op-protocol-table`](../../semantic/05-expressions-and-flow.md#op-protocol-table)、[`flow-if-init`](../../semantic/05-expressions-and-flow.md#flow-if-init)、[`branch-result-type`](../../semantic/05-expressions-and-flow.md#branch-result-type)、[`branch-unify`](../../semantic/05-expressions-and-flow.md#branch-unify)、[`class-dispatch-static`](../../semantic/06-oop-and-interfaces.md#class-dispatch-static)、[`class-super-dispatch`](../../semantic/06-oop-and-interfaces.md#class-super-dispatch)、[`ct-typeof`](../../semantic/08-comptime-and-metaprog.md#ct-typeof)、[`ct-eval-forms`](../../semantic/08-comptime-and-metaprog.md#ct-eval-forms)、[`ct-for`](../../semantic/08-comptime-and-metaprog.md#ct-for)、[`ffi-c-variadic`](../../semantic/09-layout-and-ffi.md#ffi-c-variadic)、[`reserved-try`](../../semantic/README.md#reserved-try)、[`reserved-yield`](../../semantic/README.md#reserved-yield)

---

### arch-sema-typecheck

**第 3 次 AST 双向递归遍历、字面量未定型算术与上下文控制** `[DONE]`

`TypeChecker` 在 Phase 3（及 Phase 1/2/4 局部表达式求值切入点）遍历 `ast::Stmt` 与 `ast::Expr`，自顶向下传递可选期望类型 `ExpectedType`，自底向上产出携带规范 `TypeId`、`PlaceCategory`、`IsUnalignedPacked`、静态发散标记 `IsDivergent` 与 `HirExpr*` 的 `CheckedExprResult`，经 [`hir::HirBuilder::sealBeforeFlow`](../hir/builder.md#arch-hir-builder) 产出可变 `HirFuncBody*` 交由 [`FlowAnalyzer`](flow.md#arch-sema-flow) 完成流敏感校验与回填后再冻结为只读 `const HirFuncBody*`。

## 表达式检查上下文（`ExprCheckContext`）与阶段标志

`TypeChecker` 维护栈式上下文 `ExprCheckContext`，在递归下降中严格区分六项状态，杜绝阶段混用：

| 状态字段 | 语义作用 |
| --- | --- |
| `EvalStage` | `Runtime` / `ComptimeFrame`（`comptime func`、`decorator`、因签名涉及 `IsComptimeOnly` 或隶属 `IsComptimeOnly` 类型非静态实例方法而自动提升的泛型函数/方法实例与非泛型方法、`IsComptimeOnly` 普通 Lambda、`comptime { ... }`、`comptime const`、满足静态初始化条件的全局初值求值帧，以及内联 `comptime(expr)`、`where`、`comptime if` 条件与属性实参；普通运行期全局变量与静态字段初值默认处于 `Runtime`，按 [`basic-global-init`](../../semantic/01-basic-concepts.md#basic-global-init) 降级为运行期初始化体）。决定仅编译期函数/闭包/局部 `IsComptimeOnly` 变量是否可用（[`ct-eval-forms`](../../semantic/08-comptime-and-metaprog.md#ct-eval-forms)） |
| `IsExpansionConstant` | 为 `true` 时处于展开期常量上下文（如 `comptime(x)`、`case x:`、`where`、数组长度），即使身处 `comptime func` 内亦禁止读取外层函数形参或局部运行期/未冻结绑定（违者报 [`INK-S0918`](diagnostics.md#编译期求值反射与封口-ink-s0900)，见 [`ct-expansion-constant`](../../semantic/08-comptime-and-metaprog.md#ct-expansion-constant)） |
| `UnevaluatedDepth` | 在 [`ct-typeof`](../../semantic/08-comptime-and-metaprog.md#ct-typeof) 规定的不求值位置递增。检查其中仍需求值的类型或展开操作时隔离外层 `comptime var` 槽的修改权限，离开时恢复。 |
| `ExpansionBoundary` | 按 [`ct-var-scope`](../../semantic/08-comptime-and-metaprog.md#ct-var-scope) 在普通控制流边界分配新的标识，退出时恢复。每个非引用 `comptime var` 绑定记录声明时的标识，嵌套编译期块和条件、循环展开沿用当前标识。检查修改权限时，仅在允许操作原槽的展开上下文且标识相同时提供 `MutablePlace`。跨边界读取以及运行期表达式取使用语句处的只读 `ConstValId` 快照。 |
| `AllowReturnTypeParamRefs`、`IsInterfaceSignature` | 返回类型内检查 `typeof` 时，按 [`ct-typeof`](../../semantic/08-comptime-and-metaprog.md#ct-typeof) 从当前签名建立仅含已定型非 `self` 形参的不求值环境（接口方法返回类型如 `func bar(&self, x: i32) -> (typeof(x + 1))` 同样允许引用其他非 `self` 具名形参）。当 `IsInterfaceSignature == true` 时，按 [`iface-class-ref-self`](../../semantic/06-oop-and-interfaces.md#iface-class-ref-self) 严禁在签名任何位置引用 `self` 或 `typeof(self)`，命中直接报**硬错误** [`INK-S0533`](diagnostics.md#类继承接口与扩展-ink-s0500)（绝不降级为 SFINAE 软错误）；其余越界使用或访问形参值报 [`INK-S0760`](diagnostics.md#表达式转换调用与控制流-ink-s0700)。 |
| `ActiveComptimeForLoops` | 配合 [`LabelScopeStack`](resolve.md#arch-sema-name-resolve) 跟踪当前活跃的 `comptime for` 展开栈及是否已跨过运行期分支/循环 |

## 纯未定型数字闭合与期望类型下推（`UntypedNumericEvaluator`）

严格遵循 [`conv-implicit-literal`](../../semantic/02-types-and-conversions.md#conv-implicit-literal) 与 [`type-literal-default`](../../semantic/02-types-and-conversions.md#type-literal-default)：

1. **纯未定型整数 `comptime_int`**：使用 256 位有符号补码精确算术（依赖 [`core::IntegerBits`](../../../src/include/ink/core/numeric/integer_bits.h) 扩展后的 256 位算术/移位/比较接口，见 [`arch-sema-core-items`](session.md#arch-sema-core-items)）。纯 `comptime_int` 子树先完全闭合求值（除零、负移位量报硬错误 [`INK-S0702`](diagnostics.md#表达式转换调用与控制流-ink-s0700)，超 `[-2^255, 2^255 - 1]` 报 [`INK-S0704`](diagnostics.md#表达式转换调用与控制流-ink-s0700)），纯未定型整数比较（如 `(1 << 100) > 0`）直接按 256 位精确比较折叠为 `bool` 不经 `i64` 截断；其余结果保持 `SemTypeKind::ComptimeInt` 直至定型边界（向显式非 `i64` 整型定型越界报 [`INK-S0708`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）；当左侧为具体整型、右侧为纯 `comptime_int` 的移位表达式落地时，右侧默认定型为 `i64`（超 `i64` 范围报 [`INK-S0706`](diagnostics.md#表达式转换调用与控制流-ink-s0700)，负移位量或超左操作数位宽仅发可抑制告警 [`INK-S9009`](diagnostics.md#语义告警与-lint-表-ink-s9000) 而非编译错误）。
2. **纯未定型浮点 `comptime_float`**：区分**单字面量形态**（保留原始十进制文本 + 符号位，定型为 `f32` 时直接十进制→IEEE 754 binary32 一次舍入，不经 `f64`）与**复合运算形态**（按 IEEE 754 binary64 逐步计算，运算过程产生 `Inf`/`NaN` 如 `1.0 / 0.0` 报硬错误 [`INK-S0703`](diagnostics.md#表达式转换调用与控制流-ink-s0700)，最终定型溢出目标浮点类型报 [`INK-S0705`](diagnostics.md#表达式转换调用与控制流-ink-s0700)；禁止 `%` 与位运算）。
3. **期望类型透传白名单**：仅括号、`comptime(e)`、`IfExpr`（含 `IsComptime = true` 形态）、`orelse`、IIFE 与具期望 `FuncType` 的非 IIFE Lambda 返回体、集合字面量、元组字面量、`RangeExpr`（含 `x in (0..10)` 与 `x !in (0..10)` 剥括号）、显式按值标注的 `for-in`（及 `comptime for`）有下界范围/数组源、以及左侧为 `comptime_int` 且右侧为具体整型的移位表达式向子表达式透传期望类型 `E`；一般含运行期子表达式的一元/二元算术阻断下推。
4. **落地默认定型（`defaultConcreteTypeFor`）**：到达无期望类型落地边界时，`comptime_int` 校验并落地为 `i64`（超界报 [`INK-S0706`](diagnostics.md#表达式转换调用与控制流-ink-s0700)），`comptime_float` 落地为 `f64`，孤立 `nullptr` 报 [`INK-S0707`](diagnostics.md#表达式转换调用与控制流-ink-s0700)。

## `typeof(expr)`、语句级 `comptime` 与 `switch` / 分支统一

- **`typeof(expr)`**：直接调用检查（仅 1 位置实参，禁命名/包/取值/取址与 `#[init]` 钩子，报 [`INK-S0760`](diagnostics.md#表达式转换调用与控制流-ink-s0700)），压入 `UnevaluatedDepth += 1` 检查 `expr`，剥离地点与引用外壳返回 `TypeId` 常量（`comptime_int` / `comptime_float` 落地默认类型）。
- **语句级 `ComptimeIfStmt` / `ComptimeForStmt` / `ComptimeBlockStmt`**：
  - `ComptimeIfStmt` 顺序短路求值条件，仅检查并降级唯一命中分支（`${ Stmt* }` 平铺进当前 `CleanupScopeId`，`Block` 新建子作用域）。
  - `ComptimeForStmt` 按 [`ct-for`](../../semantic/08-comptime-and-metaprog.md#ct-for) 选路 A（编译期常量/类型包/模板值包）或路 B（仅语句：值形参包/捕获包/数组/元组）及经典计数头展开各轮（非法源/绑定/跳转报 [`INK-S0780`](diagnostics.md#表达式转换调用与控制流-ink-s0700) / [`INK-S0781`](diagnostics.md#表达式转换调用与控制流-ink-s0700)），正确区分 `comptime break`/`continue`（停展）与执行期 `break`/`continue`（块体展开为外层带 `OuterBreakTargetId`、各轮带独立 `IterContinueTargetId` 的双层 `HirBlockStmt`）。
  - `ComptimeBlockStmt` 检查通过后立即在展开期经 `ComptimeEvaluator::executeExpansionComptimeBlock` 执行一次，不进入最终 `HirFuncBody`。
  - **运行期活跃 `compileError` / `compileWarning`**：在运行期函数体活跃分支中遇到 `compileError(msg)` / `compileWarning(msg)` 时立即按展开期常量求值 `msg` 并报告 [`INK-S0970`](diagnostics.md#编译期求值反射与封口-ink-s0900) / [`INK-S9015`](diagnostics.md#语义告警与-lint-表-ink-s9000)（`comptime func` 内部则降低为 `HirCompileDiagExpr` 仅在实际执行路径触发）。
- **`SwitchChecker`（[`flow-switch`](../../semantic/05-expressions-and-flow.md#flow-switch)）**：校验判别类型属 5 类离散类型（整型/`char`/`bool`/`enum`/`string`，报 [`INK-S0770`](diagnostics.md#表达式转换调用与控制流-ink-s0700)，其中 `bool`/`enum`/`string` 禁止范围模式）；`switch` 判别值产生的临时对象一律注册为 `HirSwitchStmt::ScrutineeScope` 中的 `ScopeTemporary`（防止提前 `return`/`break`/`continue` 泄漏）；将所有 `case` 项及 `a..b`/`a..=b` 展开期常量归一化为规范闭区间列表，排序检测空/倒置范围（[`INK-S0771`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）、重复/重叠（[`INK-S0772`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）、重复 `default`（[`INK-S0773`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）、`enum` 强制穷举（[`INK-S0774`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）及全值域覆盖判定（写入 `HirSwitchStmt::CasesCoverFullDomain`，对 `char` 自动跳过 UTF-16 代理间隙 `0xD800..=0xDFFF`，即 `prevScalar(0xE000) == 0xD7FF`；全覆盖后仍有 `default` 发 [`INK-S9006`](diagnostics.md#语义告警与-lint-表-ink-s9000)）。
- **分支统一**。`TypeChecker::unifyBranchTypes` 只按 [`branch-unify`](../../semantic/05-expressions-and-flow.md#branch-unify) 合并类型，失败报 [`INK-S0775`](diagnostics.md#表达式转换调用与控制流-ink-s0700)。数组与字典元素、无标注块体闭包的多个返回值、立即调用闭包的实参与默认值共用该接口。
- **运行期条件表达式**。对 `IfExpr` 先探测无外层期望类型时的分支类型、地点和未对齐标记。按 [`branch-result-type`](../../semantic/05-expressions-and-flow.md#branch-result-type) 和 [`layout-packed`](../../semantic/09-layout-and-ffi.md#layout-packed) 确定结果类型、`Category` 与 `IsUnalignedPacked`，把 `elif` 从后向前组装为嵌套的 [`HirConditionalExpr`](../hir/nodes.md#arch-hir-exprs)。地点路径保留原投影，把外层转换留在合流之后。按值路径在各正常返回的分支内落实转换和结果构造。重载探测与最终降级使用同一分类。
- **构造、解构绑定、内存操作与地点基础校验**：
  - **构造器 vs 直接初始化优先级**：按 [`init-default-synth`](../../semantic/04-calls-and-lifecycle.md#init-default-synth) 核对，单字段合成构造器仅在实参以 `Rank1a`/`Rank1b` 匹配时才胜过直接拷贝/移动/上转；`T(x)` 与聚合直接初始化、`union` 活跃成员构造、`new` / `new[ptr]` / `delete` / `super`（含 `super.__copy__`；闭包内仅在显式捕获 `self` 时允许使用 `super`，未捕获 `self` 时禁止）严格区分**上下文/结构非法**（如类外使用 `super`、非法 `new`/`delete` 语法上下文，报硬错误 [`INK-S0732`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）与**依赖类型合法性不满足**（如对不可堆分配类型/非指针操作数执行 `new`/`new[ptr]`/`delete`，报可 SFINAE 捕获的 [`INK-S0734`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）；表达式级 `forward(expr)` 误用（非 `forward` 形参或非合法位置）报 [`INK-S0607`](diagnostics.md#泛型与单态化-ink-s0600)；`p.__deinit__()` 显式析构禁止指针自动解引用（须写 `(*p).__deinit__()`）；`Type.f(...)` 静态/显式限定调用与 `I.f(...)` 接口限定调用按 [`class-dispatch-static`](../../semantic/06-oop-and-interfaces.md#class-dispatch-static) 与 [`class-super-dispatch`](../../semantic/06-oop-and-interfaces.md#class-super-dispatch) 处理（`I.f` 不可作为函数值）；
  - **局部声明与元组解构**。按 [`basic-scope-shadow`](../../semantic/01-basic-concepts.md#basic-scope-shadow) 逐层匹配剩余项、保留引用分量并收集待登记的名字。`_` 不调用 `declareSymbol`。局部引用未带初始化器报 [`INK-S0806`](diagnostics.md#所有权构造与流分析-ink-s0800)。
  - **匿名槽**。将 `VarDecl` 降为 HIR 时，为每个[持有值的 `_`](../../semantic/03-memory-and-ownership.md#place-category) 分配独立的 [`LocalSlotKind::LocalVar`](../hir/nodes.md#arch-hir-containers)，`Name` 置为 `core::NAME_None`。与具名局部槽共用初始化和[作用域清理链](#arch-sema-hir-hooks)，包括头部作用域。解构时按需把已经移出的路径记入源临时槽的 `PartialMoveExclusions`。持久 [`comptime var`](comptime.md#arch-sema-materialize) 用独立的 `OuterComptimeVarKey` 登记。[无返回值的声明项](../../semantic/02-types-and-conversions.md#type-void)只生成求值语句。匿名剩余项和普通 `ForInHeader` 的临时清理分别按 [`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order) 和 [`iter-for-in`](../../semantic/05-expressions-and-flow.md#iter-for-in) 挂载。
  - **地点操作**。先按 [`place-category`](../../semantic/03-memory-and-ownership.md#place-category) 识别忽略位。普通 `_ = expr` 生成丢弃求值，不构造目标地点或额外的移动。`_` 不进入复合赋值或取址路径。其余写入和可变借用校验可写性。先按 [`type-builtin-compound`](../../semantic/02-types-and-conversions.md#type-builtin-compound) 区分 `&` 的类型构造与地点取址。地点取址与 `addrOf` 共用检查，`ConstPlace` 的地址生成只读指针。非法操作报 [`INK-S0805`](diagnostics.md#所有权构造与流分析-ink-s0800)。裸延迟初始化 `const` 绑定与构造第一阶段直接本级 `self.constField` 的初始化写入留给 [`FlowAnalyzer`](flow.md#arch-sema-flow) 验证，取址仍需检查初始化状态。未对齐 `#[packed]` 字段的取址、引用或切片违反 [`layout-packed`](../../semantic/09-layout-and-ffi.md#layout-packed) 时报 [`INK-S0446`](diagnostics.md#类型布局与-ffi-ink-s0400)；类型成员不存在报 [`INK-S0713`](diagnostics.md#表达式转换调用与控制流-ink-s0700)，类型不匹配报 [`INK-S0701`](diagnostics.md#表达式转换调用与控制流-ink-s0700)。
  - **构造器首部**。复用 `appendExpandedStmts` 的命中结果，保留原位展开与子块的区别，按 [`init-definite`](../../semantic/04-calls-and-lifecycle.md#init-definite) 在展开后的顶层序列中标记首条可执行语句。先据此确定 `IsDelegatingConstructor`，再为派生类的指定构造器补缺失的 `super()`（无法调用报 [`INK-S0833`](diagnostics.md#所有权构造与流分析-ink-s0800)）。将本级行内默认初始化放在可选的基类调用之后、其余体语句之前，初值检查环境不提供 `self`。合成逐字段构造走[调用点降级](types.md#arch-sema-nominal-hierarchy)。
- **预留特性拦截**：遇到 `UnaryOpKind::Try`（[`reserved-try`](../../semantic/README.md#reserved-try)）或 `YieldStmt`（[`reserved-yield`](../../semantic/README.md#reserved-yield)）进入实际语义检查时，经独立钩子 `checkTryExpr` / `checkYieldStmt` 报 [`INK-S0950`](diagnostics.md#编译期求值反射与封口-ink-s0900)。

---

### arch-sema-overload

**独立定型优先、集合 `D(A)` 支配、分级表与三步决胜** `[DONE]`

`OverloadResolver` 实现 [`call-overload-viable`](../../semantic/04-calls-and-lifecycle.md#call-overload-viable)、[`call-overload-context`](../../semantic/04-calls-and-lifecycle.md#call-overload-context)、[`call-overload-ranking`](../../semantic/04-calls-and-lifecycle.md#call-overload-ranking) 与 [`call-overload-tiebreak`](../../semantic/04-calls-and-lifecycle.md#call-overload-tiebreak) 的零二义性算法：

1. **按层分批收集候选**：
   - 方法调用：第 0 层为主定义 + 基类 + 接口（类虚方法按[查找起点](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch)调用 [`HierarchyBuilder::resolveClassVirtual`](types.md#arch-sema-nominal-hierarchy) 取得候选）；类型限定调用 `Type.f(x, y)` 同时纳入同名静态方法与将首参视为接收者的实例方法候选（[`class-dispatch-static`](../../semantic/06-oop-and-interfaces.md#class-dispatch-static)）。若主层筛选出 ≥ 1 个可行候选，则仅在主层决议（歧义亦不回退）；主层为空时再按类继承层从派生到基类逐层筛选可见 `extend` 候选，首个产生可行候选的层级即止。
   - 若调用显式给出了 `GenericArgs`（含 `[]`），过滤掉自身不带 `TemplateHeader` 的候选（自定义下标不适用）。
2. **实参独立定型预计算（只算一次）**：
   - 展开实参包，对每个位置/命名实参在无期望类型下尝试一次推导，保存 `CallArgCandidateView{RawArg, IndependentResult, IsUntypedInt, IsUntypedFloat, IsBareNullptr, IsFuncName, IsOverloadedFuncName, IsContextualLambda}`（其中 `IsFuncName` 标识裸函数名以正确处理 `reg(tick)` 重载/函数值歧义）。按 [`call-overload-context`](../../semantic/04-calls-and-lifecycle.md#call-overload-context) 把尚需期望类型的结果记为 `std::nullopt`，不在探测处提交缺少上下文或默认落地失败的诊断。表达式自身的错误仍按原阶段报告。
3. **步骤 3a — 屏障前逐候选筛选**。每个候选持有独立的 [`CandidateDiagnostics`](diagnostics.md#sfinae-可捕获分类与抑制机制)，在签名试探窗口使用 `SfinaeDiagTrap`。
   - 绑定接收者（若有）、位置实参、形参包、命名实参及默认实参（跳过匿名 `_` 与包按名匹配）。
   - 对接收者和包展开后的每项保留 `IsUnalignedPacked`。按 [`layout-packed`](../../semantic/09-layout-and-ffi.md#layout-packed) 在选择 `ForwardMode` 或物化临时之前检查实际传递目标。将该未对齐来源直接传给引用或 `forward` 形参的候选均以 [`INK-S0446`](diagnostics.md#类型布局与-ffi-ink-s0400) 淘汰，普通按值候选独立检查。若实际来源需上下文定型，在定型后、决定传递模式前完成此检查。
   - 通过 [`GenericDeducer::deduceForCall`](generics.md#arch-sema-generics-deduce) 处理无需检查上下文 Lambda 体即可确定的代入、返回类型与 `where` 项。对需补全形参的 Lambda，按 [`closure-type-inference`](../../semantic/04-calls-and-lifecycle.md#closure-type-inference) 将形参数量、显式标注和引用修饰符与候选期望签名逐项核对，排除可确定不匹配者。待补项与尚未确定的期望签名交给下一步，保持函数体未检查。
   - 检查调用阶段（[`INK-S0733`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）及 [C 变参](../../semantic/09-layout-and-ffi.md#ffi-c-variadic)类型（[`INK-S0464`](diagnostics.md#类型布局与-ffi-ink-s0400)）。
   - 对每个非上下文 Lambda 实参：优先用 `IndependentResult` 匹配；仅当无独立结果或无法直接传递时，下推剥离传递方式后的具体形参类型重新检查——**按 [`call-overload-context`](../../semantic/04-calls-and-lifecycle.md#call-overload-context)，仅当 `IndependentResult.has_value() == true` 且经上下文重定型匹配时才置位 `RetypedArgMask`（即集合 `D(A)`）**（无独立结果的 `[]`、`9223372036854775808` 等不计入 `D(A)`），同时记录单实参转换等级 `ConversionRank`（`Rank1a < Rank1b < Rank1c < Rank2 < Rank3a < Rank3b < Rank5`）。
4. **跨候选 Lambda 屏障 → 步骤 3b → `D(A)` 真子集筛选 → 转换等级严格支配 → 三步决胜**：
   - 对尚需上下文的每个 Lambda，按 [`closure-type-inference`](../../semantic/04-calls-and-lifecycle.md#closure-type-inference) 同时收集全部存活候选提供的待补形参类型与期望返回类型，确定可下推的上下文。待补形参缺少一致的具体类型时报告推导失败或重载歧义。先完成全部 Lambda 的上下文判定，再各检查一次函数体。步骤 3b 重新打开各候选自己的试探窗口，用 `finishDeductionAfterLambdaBarrier` 补齐依赖结果的推导、约束和转换等级。
   - 若存在可行候选 `A` 满足 `D(A) ⊂ D(B)`（真子集），淘汰 `B`；若全部存活候选的 `D` 集合不完全相同，立即报重载歧义 [`INK-S0731`](diagnostics.md#表达式转换调用与控制流-ink-s0700)；
   - 比较等级向量：若 `A` 逐位 `<= B` 且至少一位 `< B`，淘汰 `B`；若剩余候选等级向量不完全相同（互有胜负），报 [`INK-S0731`](diagnostics.md#表达式转换调用与控制流-ink-s0700)；
   - 若等级向量全相同，执行 [`call-overload-tiebreak`](../../semantic/04-calls-and-lifecycle.md#call-overload-tiebreak)。多解报 [`INK-S0731`](diagnostics.md#表达式转换调用与控制流-ink-s0700)，所有候选层均无解报 [`INK-S0730`](diagnostics.md#表达式转换调用与控制流-ink-s0700)。候选告警按[诊断归属](diagnostics.md#sfinae-可捕获分类与抑制机制)提交。
5. **选定后置校验（在 `SfinaeDiagTrap` 之外执行，绝不回退）**：
   - 检查按值传递的可拷贝性/可移动性（[`INK-S0819`](diagnostics.md#所有权构造与流分析-ink-s0800) / [`INK-S0810`](diagnostics.md#所有权构造与流分析-ink-s0800)）、派生类按值上转切片拷贝。同调用表达式内直接借用 vs 后续实参移出冲突（[`INK-S0822`](diagnostics.md#所有权构造与流分析-ink-s0800)）在降级为 `HirCallExpr`/`HirConstructExpr`/`HirHeapNewExpr`/`HirPlacementNewExpr` 后由 [`FlowAnalyzer`](flow.md#arch-sema-move-drop) 统一核验。
   - 对直接与间接调用的 [C 变参](../../semantic/09-layout-and-ffi.md#ffi-c-variadic)尾部插入默认提升，填充 `ResolvedCallTarget::VariadicEvalIndices`，按 [HIR 的实参映射](../hir/nodes.md#arch-hir-exprs)传给 `HirCallDesc`。

---

### arch-sema-conversions

**五类隐式转换（单步限）、`is`/`!is` 类型测试与六大显式转换 Special Form** `[DONE]`

`ConversionChecker` 集中实现 [`conv-implicit`](../../semantic/02-types-and-conversions.md#conv-implicit)–[`conv-bitcast`](../../semantic/02-types-and-conversions.md#conv-bitcast) 与 [`op-type-test-is`](../../semantic/05-expressions-and-flow.md#op-type-test-is)：

- **隐式转换（`checkImplicitConversion`）**：仅允许五类单步转换（严禁串联，[`conv-implicit-composition`](../../semantic/02-types-and-conversions.md#conv-implicit-composition)），接收 `IsForwardParam` 与来源实参标志以精确计算 `ConversionPlan{Rank, CastKind, NeedsTempMaterialize, NeedsNullCheckTrap}`：
  1. 未定型数字定型（`comptime_int` → 整型区间校验、`comptime_float` → `f32`/`f64` 舍入溢出校验）；
  2. `nullptr` → 允许的数据指针/接口指针/不透明指针/单槽函数指针；
  3. 类与接口向上转型（[`conv-implicit-polymorphic`](../../semantic/02-types-and-conversions.md#conv-implicit-polymorphic)：`*Derived`/`&Derived` → `*Base`/`&Base`、实现类型 → `*I`/`&I`、子接口 → 父接口、按值 `Derived → Base`）；
  4. 数组→切片与单向只读退化（[`conv-implicit-view-ptr`](../../semantic/02-types-and-conversions.md#conv-implicit-view-ptr)：按 `PlaceCategory` 区分 `mut_slice`/`slice` 且禁未对齐 `#[packed]`；`mut_slice→slice`、`*T→*const T`、`&T→&const T` 均降级为编译期合法的 `HirCastKind::ImplicitAddConst`）；
  5. 函数名 / 无捕获或可移动闭包 / `func_ptr` → `FuncType`（[`conv-implicit-callable`](../../semantic/02-types-and-conversions.md#conv-implicit-callable)：要求具有运行期入口、校验 ABI/签名一致，支持无捕获未标注或同 ABI Lambda 向任意非 Ink ABI `func` 裸函数指针及 Ink `func_ptr`/`func` 转换，不虚构非 Ink `func_ptr`；函数名转双槽 `func` 降级为无空检零存储的 `FuncNameToFuncValue`，无捕获闭包转 `func_ptr` 降级为 `ClosureToFuncPtr`，`func_ptr → func` 注入运行期非空检查陷阱）。
- **`is` / `!is` 类型测试（[`op-type-test-is`](../../semantic/05-expressions-and-flow.md#op-type-test-is)）**：独立于 `dynCast` 检查，严格区分两类形态：
  - **元类型测试 `A is B`**：当左操作数静态类型为 `type` 时，校验右操作数亦为 `type`；若两操作数在编译期已知，直接按子类型/接口实现/同型关系折叠为 `bool` 常量；若含编译期函数动态 `type` 形参（不可在 Phase 3 折叠），降低为 [`HirMetaTypeIsExpr`](../hir/nodes.md#arch-hir-exprs) 交由 `ComptimeEvaluator` 求值；
  - **值和指针测试**。按 [`op-type-test-is`](../../semantic/05-expressions-and-flow.md#op-type-test-is) 区分按值对象、类或接口地点、具体指针与多态指针。先按 [`conv-dyncast`](../../semantic/02-types-and-conversions.md#conv-dyncast) 检查静态可达性和只读限制，非法测试报 [`INK-S0723`](diagnostics.md#表达式转换调用与控制流-ink-s0700)，非泛型处的静态必成立关系可发 [`INK-S9004`](diagnostics.md#语义告警与-lint-表-ink-s9000)。保留一次左侧求值和临时清理。非多态值可用 `HirStmtExpr` 返回静态结果，非多态指针将静态关系与非空判定合并。类和接口的动态测试生成 `HirCastKind::DynamicTypeTestIs`，将目标写入 `HirCastExpr::TestedTargetType`，指针路径先判空再访问对象。`!is` 对最终 `bool` 取反。
- **六大显式转换 Special Form（`checkExplicitCastSpecialForm`）**：统一接收文法解析出的泛型实参表达式 `const frontend::ast::Expr* TargetTypeExpr` 并校验直接调用形态 `` `<name>[TargetType](expr)` ``（恰好 1 个位置 `type` 实参 + 1 个位置值实参，结果恒为 `Rvalue`，违规报 [`INK-S0720`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）：
  - `cast`：先匹配内建规则（含纯 `comptime_int` 截断不经 `i64`、跨族未定型数字转换如 `cast[f64](1)`/`cast[i32](1.5)`、浮点饱和向零截断、`bool→Int`、单向 `u8→char` 与 `char→Int`、`enum→Int`、同型与隐式白名单），未命中时再双向查找源侧 `expr.__cast__[Target]()`（沿类继承链自派生向基类逐层查找，命中首层即止）与目标侧 `Target.__cast_from__(expr)`（不沿基类继承，见 [`op-cast-protocol`](../../semantic/05-expressions-and-flow.md#op-cast-protocol)，两侧均可行报歧义 [`INK-S0722`](diagnostics.md#表达式转换调用与控制流-ink-s0700)，均不可行报 [`INK-S0721`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）。
  - `dynCast`：接受具体类型原生指针与多态源指针（具体 `class`/`struct`/`enum`/`union` 指针或接口指针，非裸 `nullptr`），并允许任意合法原生指针目标（含指向实现该接口的 `struct`/`enum`/`union` 指针如 `dynCast[*Record](r)` 及由具体指针转向接口指针）、不剥离只读、校验静态可达性（[`INK-S0723`](diagnostics.md#表达式转换调用与控制流-ink-s0700) / [`INK-S9004`](diagnostics.md#语义告警与-lint-表-ink-s9000)）。
  - `checkCast`：同型指针判空陷阱、多态指针动态转型陷阱、其他同型按值返回（非泛型处发冗余告警 [`INK-S9003`](diagnostics.md#语义告警与-lint-表-ink-s9000)）。
  - [`constCast`](../../semantic/02-types-and-conversions.md#conv-constcast)：仅原生指针（含接口指针）增删顶层 `const`，降级为 `HirCastKind::ExplicitConstCast`（编译期执行时报硬错误 [`INK-S0901`](diagnostics.md#编译期求值反射与封口-ink-s0900)；非泛型处同型发 [`INK-S9003`](diagnostics.md#语义告警与-lint-表-ink-s9000)）。
  - [`ptrCast`](../../semantic/02-types-and-conversions.md#conv-ptrcast)：仅单槽指针（禁接口胖指针、禁去 `const`、禁整指互转、禁 Ink ABI `func_ptr`）；允许数据指针互转、非 Ink 裸函数指针之间互转、在目标满足 `Target.pointerByteWidth() == Target.functionPointerByteWidth()` 时从 `*u8`/`*const u8` 转向非 Ink 裸函数指针，以及从非 Ink 裸函数指针**单向仅转往只读 `*const u8`**（禁止 `ptrCast[*u8](fnPtr)`；数据指针与函数指针位宽不等的目标一律禁止互转）。
  - `bitCast`：仅同宽数值组 `{i8,u8}` / `{i16,u16}` / `{i32,u32,f32}` / `{i64,u64,f64}` 与 `{isize,usize}`（禁未定型数字、`bool`、`char`、`enum`、指针与聚合；非泛型处同型发 [`INK-S9003`](diagnostics.md#语义告警与-lint-表-ink-s9000)）。

---

### arch-sema-desugar

**协议脱糖器：运算符、判空链、集合字面量、范围、`for-in` 与闭包** `[DONE]`

`ProtocolDesugarer` 与 `TypeChecker::checkLambdaExpr` 将高阶语法结构一遍降级为纯 HIR 节点，严格保持 [`basic-exec-order`](../../semantic/01-basic-concepts.md#basic-exec-order)：

1. **运算符与成员访问（`ProtocolDesugarer::desugarUnaryOp` / `desugarBinaryOp`）**：
   - `UnaryExpr` 前缀 `*`/`*const`/`&`/`&const` 优先判定操作数是否为编译期 `type` 值（构造指针/引用 `type`，否则 `*const`/`&const` 报 [`INK-S0710`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）；`std.builtin.addrOf(expr)` 始终按取址处理；禁止对无符号整型施加一元 `-`（[`INK-S0711`](diagnostics.md#表达式转换调用与控制流-ink-s0700)），不可调用/不可下标/不可解引用报 [`INK-S0712`](diagnostics.md#表达式转换调用与控制流-ink-s0700)。
   - `p.member` 单层自动解引用（[`op-deref`](../../semantic/05-expressions-and-flow.md#op-deref)）：先查指针/智能指针自身成员与扩展，有任一可访问同名成员即止（重载失败亦不转发），未命中时仅解引用一层至 `(*p).member`。
   - 内置比较 `==`/`!=`/`<`..`>=` 使用 [`op-builtin-eq-string`](../../semantic/05-expressions-and-flow.md#op-builtin-eq-string) 与 [`op-pointer-composite`](../../semantic/05-expressions-and-flow.md#op-pointer-composite) 统一指针类型：其中 `tuple`/`array` 降级为逐元素短路比较序列，`slice`/`mut_slice` 降级为长度与逐元素比较循环，全部五种运行期反射句柄（`RuntimeTypeInfo`、`RuntimeFieldInfo`、`RuntimeMethodInfo`、`RuntimeVariantInfo`、`RuntimeTagInfo`）均降级为跨模块规范身份键比较（[`reflect-identity`](../../semantic/10-reflection.md#reflect-identity)），`type` 在编译期直接按规范 `TypeKey` 折叠为 `bool` 常量；`std.builtin.ptrAddr(p)` / `ptrData(p)` 与单槽指针内建方法 `addr`/`fromAddr`/`add` 分别降级为 `PtrToAddr`/`ExtractPtrData`/`AddrToPtr`/`HirIntrinsicKind::PtrAdd`，`byteOffset`/`alignUp` 归属 `std.core` 指针扩展（遵循 `--no-core` 隔离）；字符串 `+`/`+=` 校验右侧为 `string`；`lhs in rhs` / `lhs !in rhs`（[`op-contains`](../../semantic/05-expressions-and-flow.md#op-contains)）通过 [`HirStmtExpr`](../hir/nodes.md#arch-hir-exprs) 严格先求值 `lhs`（按所选 `__contains__` 形参模式落入有序临时槽或直接以 `HirBindRefExpr` 借用 `#[noncopyable, nonmovable]` 左值），再求值接收者 `rhs` 并调用 `rhs.__contains__(lhs)`，严格保持 [`basic-exec-order`](../../semantic/01-basic-concepts.md#basic-exec-order)；下标/切片按 [`op-indexing-slicing`](../../semantic/05-expressions-and-flow.md#op-indexing-slicing) 与 [`op-index-protocol`](../../semantic/05-expressions-and-flow.md#op-index-protocol) 处理（区分 `c[k] = v` 优先 `__setitem__` 而 `c[k] += v` 优先返回 `&T` 的 `__getitem__` 的优先级反转）；未命中内置规则时脱糖为 `__add__`..`__contains__` / `__getitem__` / `__setitem__` / [`__call__`](../../semantic/05-expressions-and-flow.md#op-call)（`self(...)` 与 `(self)(...)` 报 [`INK-S0740`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）。
   - 复合赋值 `lhs op= rhs`：先定位 `lhs`（顶层内建数组/切片下标置 `HirAssignStmt::DeferTopLevelIndexBoundsCheck = true` 延后越界检查），求值 `rhs`，按 `__iop__` → `__op__` 回退并置 `HirAssignStmt::IsCompoundAssign = true`；按值/只读引用下标读入临时槽再以 `move(tmp)` 调 `__setitem__` 并校验键可复用性（[`op-compound-assign`](../../semantic/05-expressions-and-flow.md#op-compound-assign)）。
   - 逻辑短路与判空链（[`op-nullable-ops`](../../semantic/05-expressions-and-flow.md#op-nullable-ops)、[`op-optional-chain`](../../semantic/05-expressions-and-flow.md#op-optional-chain)）：将接收者存入 `StmtTemporary` 槽，脱糖为 `HirIfStmt` / `HirConditionalExpr` / `HirShortCircuitLogicalExpr` 短路链；凡在条件分支或短路右操作数内构造的语句临时对象，均在构造后紧跟 [`HirStmtExpr`](../hir/nodes.md#arch-hir-exprs) 中的 [`HirSetDropFlagStmt`](../hir/nodes.md#arch-hir-stmts)`(ConditionFlag, true)` 置位对应的 `StmtTemporaryCleanup::ConditionFlag`；末步为非指针非 `void` 值而未接 `orelse` 报 [`INK-S0742`](diagnostics.md#表达式转换调用与控制流-ink-s0700)。
2. **集合字面量与范围（`ProtocolDesugarer::desugarCollectionLiteral` / `desugarRangeExpr`）**：
   - 范围 `a..b` 等 6 种形式脱糖为 `WellKnownItemKind::RangeType`–`RangeFullType` 构造（含 `x in (0..10)` 与 `x !in (0..10)` 剥括号下推端点类型）。
   - 集合字面量按 [`op-collection-literal`](../../semantic/05-expressions-and-flow.md#op-collection-literal) 处理 6 种形态 × 有/无期望类型：无期望类型的纯展开 `[s1..., s2...]` 在所有源均为定长数组/包时推导出 `array[Elem, N]`，在含映射协议源且全产二元组时推导出 `Map[K, V]`（当任意未定型字典字面量或展开桥接至 `WellKnownItemKind::DefaultMapType` 时，同步向 [`ModuleGraph`](resolve.md#arch-sema-module-graph) 追加 `ModuleDepKind::ImplicitDefaultMap` 边），仅当无法按规则 3 确定默认类型时才报 [`INK-S0746`](diagnostics.md#表达式转换调用与控制流-ink-s0700)；目标同时实现列表与字典协议致纯展开字面量 `[s...]` 歧义报 [`INK-S0748`](diagnostics.md#表达式转换调用与控制流-ink-s0700)（`[]` 固定走列表协议、`[:]` 固定走字典协议，无歧义）；校验 `usize` 长度/容量累加溢出（[`INK-S0747`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）；对协议目标脱糖为 `var __b = T.__list_builder__(cap)` / `__map_builder__(cap)` + 逐项推入（容器展开内嵌 `for-in`）+ `__list_finish__()` / `__map_finish__()`。对 `[v; N]` 先按元素期望类型确定唯一来源，再按[重复序列的 HIR 表示](../hir/nodes.md#arch-hir-exprs)分别生成内置数组构造或列表协议调用。
3. **`for-in` 迭代（`ProtocolDesugarer::desugarForInStmt`）**：
   - 按绑定形式（值/`&const`/`&`）选择 `__iter__` / `__iter_ref__` / `__iter_mut__`；将源临时对象提升至循环外围 `CleanupScopeId`；循环体展开为 `while` + `__next__()` 判定 + `optional.take()`（可移动）或 `optional.value()` 拷贝（不可移动）或零拷贝 `&const`/`&` 指针解引用，并在进入循环体前显式销毁 `__next__()` 返回的临时 `optional` 槽。
4. **闭包检查与推导（`TypeChecker::checkLambdaExpr`）**：
   - 求值 `CaptureList`（在外层作用域与外层 `LintScopeStack` 下检查重复名、与形参重名、`[self]` 捕获限制、运行期闭包禁按引用捕获 `comptime var` 及任意闭包禁按可变引用 `[&x]` 捕获 `comptime var`——但允许 `comptime lambda` 按只读引用 `[&const x]` 捕获 `comptime var`，遵循 [`closure-capture-ref`](../../semantic/04-calls-and-lifecycle.md#closure-capture-ref)、引用捕获对齐/初始化、`comptime lambda` 禁捕运行期局部，报 [`INK-S0750`](diagnostics.md#表达式转换调用与控制流-ink-s0700)），经 `TypeTable::internClosure(..., IsComptimeLambda)` 驻留唯一匿名闭包 `TypeId` 并完整计算其全局 `TypeFlags`（`IsComptimeOnly` / `IsNonMovable` / `HasInteriorMutability` / `HasTrivialDrop`；可拷贝性按模块经 `ProtocolQueryCache` 判定）。
   - 实现 4 种省略形参类型推导路径、IIFE 零装箱直接调用、`#[noreturn]` Lambda 与期望返回 `E == void` 规则及省略返回类型的多 `return` 统一（推导失败报 [`INK-S0753`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）。
5. **临时数组切片悬垂检测（[`escape-lifetime`](../../semantic/03-memory-and-ownership.md#escape-lifetime)）**：
   - 检查具名局部、全局与运行期静态 `VarBinding`（含分支头与循环头）初值是否为静态已知非空的临时数组转切片或临时数组常量范围切片，命中报 [`INK-S0850`](diagnostics.md#所有权构造与流分析-ink-s0800)。

---

### arch-sema-hir-hooks

**Sema 到 HIR 降低边界、清理挂钩与调用/存储契约** `[DONE]`

`TypeChecker` 产出 `HirFuncBody` 时遵循以下与 [`FlowAnalyzer`](flow.md#arch-sema-flow)、[`ComptimeEvaluator`](comptime.md#arch-sema-comptime) 及 [`GlobalDataEmitter` / `FunctionEmitter`](../codegen/emit.md#arch-codegen-functions) 约定的 HIR 降低挂钩：

- **清理链统一与语句临时挂载**。根据[实例物理签名](../hir/types.md#arch-hir-types)将拥有型形参与按值 `self` 登记在 `ParamCleanupScope`（`RootBlock->Scope` 的父作用域）。拥有型局部绑定、`StmtTemporary`（挂载到 `StmtTemporaryCleanup`，保留 `PartialMoveExclusions`）、`ScopeTemporary`（延寿临时、循环源、`switch` 判别临时）与 `defer` 登记在对应作用域。清理顺序见 [HIR 清理链](../hir/nodes.md#arch-hir-stmts)，入口和赋值标志见[流分析](flow.md#arch-sema-move-drop)。用户 `__deinit__` 自身不附带虚表回滚动作；派生类合成 `drop_in_place` 入口严格按序发射：调用本层 `__deinit__` → [`HirStmtKind::RollbackClassVptr`](../hir/nodes.md#arch-hir-stmts) 回滚至直接基类虚表 → 逆序析构本层非平凡字段 → 尾调用直接基类 `drop_in_place`（见 [`drop-raii-aggregate`](../../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate)）。地点表达式绑定至 `&T`/`&const T` 统一经 [`HirBindRefExpr`](../hir/nodes.md#arch-hir-exprs) 显式转换类型。为编译期表达式、`ComptimeBlockDecl` 或 `ComptimeBlockStmt` 构造的合成 `HirFuncBody`（`OwningBody`）同样在封口前运行 [`FlowAnalyzer`](flow.md#arch-sema-flow)，保证编译期求值与运行期享受一致的流校验与 `DropFlag` 标注。
- **条件清理标志与赋值模式**：`TypeChecker` 对 `union` 直接成员赋值 `u.f = expr` 直接写入 `AssignmentMode::UnionFieldInit`（与普通解引用 `*addrOf(u.f) = expr` 严格区分），对解构赋值 `(a, b) = pair` 降级为有序求值临时槽与逐分量 `HirAssignStmt` 序列（保留右侧来源元组引用分量的延后读取语义，并将每个源分量的原始 `PlaceCategory` 写入 `HirAssignStmt::OriginalSourceCategory`）；对隐式 `Derived -> Base` 值赋值**暂缓插入 `HirCastKind::ClassValueSliceCopy`**，其余一般赋值先以 `AssignmentMode::Undetermined` 构建，在 `HirBuilder::sealBeforeFlow` 后交由 [`FlowAnalyzer`](flow.md#arch-sema-flow) 回填精确 `AssignmentMode`（按需回补 `ClassValueSliceCopy`）、`ReturnTransferKind` 与条件清理 `DropFlagId`。
- **调用桩与双槽 `func`**：Ink ABI 普通函数、静态方法、局部函数、无捕获闭包与 `func_ptr` 不附加隐藏环境形参；HIR 通过 `HirCallDispatchKind`（`DirectStatic`、`ClassVirtualSlot`、`InterfaceVirtualSlot`、`IndirectTwoSlotFunc`、`IndirectSingleSlotFuncPtr`、`CompilerIntrinsic`）与 `HirCastKind::FuncPtrToFuncValue` / `EraseClosureToFuncValue` 表达擦除与分派，具体符号修饰见 [`SymbolMangler`](types.md#arch-sema-mangler)，AOT 分派表与调用桩发射见 [`arch-codegen-abi`](../codegen/abi.md#arch-codegen-abi) 与 [`arch-codegen-functions`](../codegen/emit.md#arch-codegen-functions)。
- **多态与未对齐访存**：`delete` 降低为 `HirExprKind::HeapDelete`（对 `*Interface` 经接口表 `delete_thunk`、对 `*Class` 经活 `vptr` `delete_thunk`、对其他具体非类 `*T` 经静态析构与 `__ink_heap_free` 释放），`place.__deinit__()` 降低为 `HirExprKind::ExplicitDeinit`；所有源自 `#[packed]` 字段且未经独立指针/引用/切片重置的访问在 `HirExpr::IsUnalignedPacked` 标为 `true`，供代码生成强制使用 1 字节对齐访存。
- **语义告警与内部不变量护栏**：
  - 引用或决议到标有 `#[deprecated]` 的声明时，经 `LintScopeStack` 发射 [`INK-S9007`](diagnostics.md#语义告警与-lint-表-ink-s9000)；
  - 运行期表达式具备编译期已知常量操作数时，分别检测整型回绕溢出（[`INK-S9008`](diagnostics.md#语义告警与-lint-表-ink-s9000)）、移位量越界（[`INK-S9009`](diagnostics.md#语义告警与-lint-表-ink-s9000)）、浮点常量除零（[`INK-S9010`](diagnostics.md#语义告警与-lint-表-ink-s9000)）与定长数组常量下标越界（[`INK-S9011`](diagnostics.md#语义告警与-lint-表-ink-s9000)）；
  - 若未代入模板参数、未定型数字或未展开节点意外泄漏至具体 HIR 构建终点，发射 ICE [`INK-S9902`](diagnostics.md#ice-诊断码表)；若 `TypeTable`/`LayoutTable` 查得非法 `TypeId` 或非 `IsComptimeOnly` 运行期类型缺失布局，发射 ICE [`INK-S9903`](diagnostics.md#ice-诊断码表)。
- **静态物化与运行期动态全局初值**：满足静态初始化条件的全局/静态变量经 `GlobalInitValue` + `ValueMaterializer` 生成的常量保留符号重定位（`StaticGlobal`、`FunctionSym`、静态字符串、`TypeDesc`、`RuntimeTypeInfoVal`），供 AOT LLVM `ConstantExpr` 与 InkVM `MachineGlobalRelocation` 共用；其余运行期动态初始化全局/静态变量经 `TypeChecker::checkAndLowerDynamicGlobalInit` 降级为归属 `SynthLifecycleTag::DynamicGlobalInit` 的 `HirFuncBody`（将目标全局槽作为初始化落位目标并经 `FlowAnalyzer` 封口），供后端在三阶段启动序第 2 阶段执行并按需注册逆序退出析构。

## 核心类、字段与接口

```cpp
namespace ink::sema
{
    enum class EvalStageKind : std::uint8_t
    {
        Runtime,
        ComptimeFrame,
    };

    struct ExprCheckContext
    {
            EvalStageKind EvalStage = EvalStageKind::Runtime;
            bool IsExpansionConstant = false;
            std::uint32_t UnevaluatedDepth = 0;
            std::uint64_t ExpansionBoundary = 0;
            bool AllowReturnTypeParamRefs = false;
            bool IsInterfaceSignature = false;
            std::uint32_t ActiveComptimeForLoops = 0;
    };

    struct CheckedExprResult
    {
            const hir::HirExpr* Expr = nullptr;
            hir::TypeId Type;
            hir::PlaceCategory Category = hir::PlaceCategory::Rvalue;
            bool IsUnalignedPacked = false;
            bool IsDivergent = false;
            bool IsError = false;
            // 若表达式为纯未定型数字，记录其精确编译期求值载荷供延迟定型。
            std::optional<hir::ConstValId> UntypedConstVal;
    };

    enum class ConversionRank : std::uint8_t
    {
        Rank1a = 0, // 同型零转换：MutablePlace -> &T / &self，或 Const/Rvalue -> T / &const T / forward
        Rank1b = 1, // 同型零转换：MutablePlace -> T / &const T / &const self / forward
        Rank1c = 2, // 指针或切片仅加只读（*T -> *const T、mut_slice -> slice）
        Rank2 = 3,  // 仅未定型数字定型
        Rank3a = 4, // 其余单步转换且不加只读（多态上转、数组->切片、函数值转换、nullptr）
        Rank3b = 5, // 单步多态上转或数组->切片同时加只读
        Rank5 = 6,  // #[linkImport] C 变参尾部 ...
        Invalid = 255,
    };

    struct ConversionPlan
    {
            ConversionRank Rank = ConversionRank::Invalid;
            std::optional<hir::HirCastKind> CastKind;
            hir::TypeId TargetType;
            bool NeedsNullCheckTrap = false;
            bool NeedsTempMaterialize = false;
            bool UsesUserCastProtocol = false;
            hir::ResolvedMethodRef UserCastMethod;
    };

    class UntypedNumericEvaluator final
    {
        public:
            explicit UntypedNumericEvaluator(SemaSession& Session);

            std::expected<hir::ConstValId, core::Diagnostic> evalPureUntypedInt(const frontend::ast::Expr* Expr);
            std::expected<hir::ConstValId, core::Diagnostic> evalPureUntypedFloat(const frontend::ast::Expr* Expr, bool IsSingleLiteral);
            std::expected<hir::ConstValId, core::Diagnostic> narrowUntypedToConcrete(hir::ConstValId UntypedVal, hir::TypeId ConcreteTarget, core::SourceId Source, core::SourceRange Span);
            hir::TypeId defaultConcreteTypeFor(hir::TypeId UntypedType) const noexcept;

        private:
            SemaSession& Session;
    };

    class ConversionChecker final
    {
        public:
            ConversionChecker(SemaSession& Session, const SemaServices& Services);

            std::expected<ConversionPlan, core::Diagnostic> checkImplicitConversion(const CheckedExprResult& SourceExpr, hir::TypeId TargetType, bool IsForwardParam, bool IsBareNullptrOrUntyped, core::SourceId Source, core::SourceRange Span);
            std::expected<const hir::HirExpr*, core::Diagnostic> applyConversion(const CheckedExprResult& SourceExpr, const ConversionPlan& Plan, hir::HirBuilder& Builder);
            // 文法中 cast[T](e) 的 [T] 解析为 GenericArgs 中的 Expr*（而非 TypeNode*）。
            CheckedExprResult checkExplicitCastSpecialForm(core::Name CastPrimitiveName, const frontend::ast::Expr* TargetTypeExpr, const frontend::ast::Expr* OperandAst, ScopeId Scope, hir::HirBuilder& Builder);
            CheckedExprResult checkTypeTestIs(const frontend::ast::TypeTestExpr& Expr, ScopeId Scope, hir::HirBuilder& Builder);

        private:
            SemaSession& Session;
            const SemaServices& Services;
    };

    struct CallArgCandidateView
    {
            const frontend::ast::Argument* RawArg = nullptr;
            std::optional<CheckedExprResult> IndependentResult;
            bool IsUntypedInt = false;
            bool IsUntypedFloat = false;
            bool IsBareNullptr = false;
            bool IsFuncName = false;
            bool IsOverloadedFuncName = false;
            bool IsContextualLambda = false;
    };

    struct ResolvedCallTarget
    {
            hir::DefId CalleeDef;
            const hir::MonomorphKey* InstanceKey = nullptr;
            hir::HirCallDispatchKind Dispatch = hir::HirCallDispatchKind::DirectStatic;
            std::uint32_t VirtualSlot = 0;
            hir::TypeId TargetInterfaceType;
            std::vector<const hir::HirExpr*> OrderedEvalArgs;
            std::vector<std::uint32_t> ParamToEvalOrderMap;
            std::vector<std::uint32_t> VariadicEvalIndices;
            hir::TypeId ResultType;
            hir::PlaceCategory ResultCategory = hir::PlaceCategory::Rvalue;
            bool IsDivergent = false;
    };

    class OverloadResolver final
    {
        public:
            OverloadResolver(SemaSession& Session, const SemaServices& Services);

            std::expected<ResolvedCallTarget, core::Diagnostic> resolveFunctionOrMethodCall(std::span<const hir::DefId> PrimaryCandidates, std::optional<hir::TypeId> ReceiverType, std::optional<CheckedExprResult> ReceiverExpr, bool HasExplicitGenericArgs, std::span<const frontend::ast::GenericArg> ExplicitGenericArgs, std::span<const frontend::ast::Argument> RawArgs, ScopeId CallScope, EvalStageKind Stage, core::SourceId Source, core::SourceRange Span, hir::HirBuilder& Builder);

        private:
            SemaSession& Session;
            const SemaServices& Services;
    };

    class ProtocolDesugarer final
    {
        public:
            ProtocolDesugarer(SemaSession& Session, const SemaServices& Services);

            CheckedExprResult desugarUnaryOp(const frontend::ast::UnaryExpr& Expr, std::optional<hir::TypeId> ExpectedType, ScopeId Scope, hir::HirBuilder& Builder);
            CheckedExprResult desugarBinaryOp(const frontend::ast::BinaryExpr& Expr, std::optional<hir::TypeId> ExpectedType, ScopeId Scope, hir::HirBuilder& Builder);
            CheckedExprResult desugarCollectionLiteral(const frontend::ast::Expr& Expr, std::optional<hir::TypeId> ExpectedType, ScopeId Scope, hir::HirBuilder& Builder);
            CheckedExprResult desugarRangeExpr(const frontend::ast::RangeExpr& Expr, std::optional<hir::TypeId> ExpectedType, ScopeId Scope, hir::HirBuilder& Builder);
            CheckedExprResult desugarOptionalChain(const frontend::ast::Expr& ChainRoot, std::optional<hir::TypeId> ExpectedType, ScopeId Scope, hir::HirBuilder& Builder);
            const hir::HirStmt* desugarForInStmt(const frontend::ast::ForInHeader& Header, const frontend::ast::BlockStmt* BodyAst, core::Name OptionalLabel, ScopeId OuterScope, hir::CleanupScopeId ParentCleanup, hir::HirBuilder& Builder);

        private:
            SemaSession& Session;
            const SemaServices& Services;
    };

    class SwitchChecker final
    {
        public:
            SwitchChecker(SemaSession& Session, const SemaServices& Services);

            const hir::HirStmt* checkAndLowerSwitch(const frontend::ast::SwitchStmt& Ast, core::Name OptionalLabel, ScopeId OuterScope, hir::CleanupScopeId ParentCleanup, hir::HirBuilder& Builder);

        private:
            SemaSession& Session;
            const SemaServices& Services;
    };

    class TypeChecker final
    {
        public:
            TypeChecker(SemaSession& Session, const SemaServices& Services);

            const hir::HirFuncBody* checkAndLowerFunctionBody(hir::DefId FuncDef, const frontend::ast::BlockStmt* BodyAst, const hir::MonomorphKey* ActiveSubst, ModuleId RequestorModule);
            // 将运行期动态初始化全局变量/静态字段的初值表达式降级为 SynthLifecycleTag::DynamicGlobalInit 函数体并经 FlowAnalyzer 封口。
            const hir::HirFuncBody* checkAndLowerDynamicGlobalInit(hir::DefId GlobalDef, const frontend::ast::Expr* InitAst, hir::TypeId ExpectedType, const hir::MonomorphKey* HostInstance, ModuleId RequestorModule);
            CheckedExprResult checkExpr(const frontend::ast::Expr* ExprAst, std::optional<hir::TypeId> ExpectedType, ScopeId Scope, EvalStageKind Stage, hir::HirBuilder& Builder);
            CheckedExprResult checkTypeofOperand(const frontend::ast::Expr* ExprAst, ScopeId Scope, EvalStageKind OuterStage);
            std::expected<hir::TypeId, core::Diagnostic> unifyBranchTypes(std::span<const CheckedExprResult> Branches, core::SourceId Source, core::SourceRange Span);

            UntypedNumericEvaluator& untypedNumeric() noexcept;
            ConversionChecker& conversions() noexcept;
            OverloadResolver& overloads() noexcept;
            ProtocolDesugarer& desugarer() noexcept;

        private:
            bool appendExpandedStmts(const frontend::ast::Stmt* StmtAst, ScopeId Scope, hir::CleanupScopeId CleanupScope, hir::HirBuilder& Builder, std::vector<const hir::HirStmt*>& OutStmts);
            const hir::HirStmt* checkAssignStmt(const frontend::ast::AssignStmt& Ast, ScopeId Scope, hir::CleanupScopeId CleanupScope, hir::HirBuilder& Builder);
            CheckedExprResult checkLambdaExpr(const frontend::ast::LambdaExpr& Ast, std::optional<hir::TypeId> ExpectedType, ScopeId Scope, hir::HirBuilder& Builder);
            CheckedExprResult checkTryExpr(const frontend::ast::UnaryExpr& Ast);
            const hir::HirStmt* checkYieldStmt(const frontend::ast::YieldStmt& Ast);

            SemaSession& Session;
            const SemaServices& Services;
            UntypedNumericEvaluator NumericEval;
            ConversionChecker Conversions;
            OverloadResolver Overloads;
            ProtocolDesugarer Desugarer;
            SwitchChecker Switches;
            LabelScopeStack Labels;
    };
} // namespace ink::sema
```
