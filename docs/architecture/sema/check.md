# `ink::sema::check` 双向类型检查、重载决议、转换、脱糖与 HIR 降低

- **源码路径**：`src/include/ink/sema/check/`（`type_checker.h`、`untyped_numeric.h`、`overload_resolver.h`、`conversion_checker.h`、`protocol_desugarer.h`、`switch_checker.h`）、`src/lib/sema/check/`
- **关联规范**：[`type-literal-default`](../../semantic/02-types-and-conversions.md#type-literal-default)、[`conv-numeric-explicit`](../../semantic/02-types-and-conversions.md#conv-numeric-explicit)、[`conv-implicit`](../../semantic/02-types-and-conversions.md#conv-implicit)、[`conv-explicit-cast`](../../semantic/02-types-and-conversions.md#conv-explicit-cast)、[`arith-int-wrapping`](../../semantic/02-types-and-conversions.md#arith-int-wrapping)–[`arith-float`](../../semantic/02-types-and-conversions.md#arith-float)、[`place-category`](../../semantic/03-memory-and-ownership.md#place-category)、[`call-arg-syntax`](../../semantic/04-calls-and-lifecycle.md#call-arg-syntax)、[`call-param-ref`](../../semantic/04-calls-and-lifecycle.md#call-param-ref)、[`call-param-const-ref`](../../semantic/04-calls-and-lifecycle.md#call-param-const-ref)、[`call-param-class-self`](../../semantic/04-calls-and-lifecycle.md#call-param-class-self)–[`call-overload-tiebreak`](../../semantic/04-calls-and-lifecycle.md#call-overload-tiebreak)、[`closure-type-anon`](../../semantic/04-calls-and-lifecycle.md#closure-type-anon)–[`closure-type-inference`](../../semantic/04-calls-and-lifecycle.md#closure-type-inference)、[`op-protocol-table`](../../semantic/05-expressions-and-flow.md#op-protocol-table)、[`flow-if-init`](../../semantic/05-expressions-and-flow.md#flow-if-init)、[`branch-result-type`](../../semantic/05-expressions-and-flow.md#branch-result-type)、[`branch-unify`](../../semantic/05-expressions-and-flow.md#branch-unify)、[`class-dispatch-static`](../../semantic/06-oop-and-interfaces.md#class-dispatch-static)、[`class-super-dispatch`](../../semantic/06-oop-and-interfaces.md#class-super-dispatch)、[`ct-typeof`](../../semantic/08-comptime-and-metaprog.md#ct-typeof)、[`ct-eval-forms`](../../semantic/08-comptime-and-metaprog.md#ct-eval-forms)、[`ct-for`](../../semantic/08-comptime-and-metaprog.md#ct-for)、[`ffi-c-variadic`](../../semantic/09-layout-and-ffi.md#ffi-c-variadic)、[`async-declaration`](../../semantic/11-coroutines-and-async.md#async-declaration)、[`async-generators`](../../semantic/11-coroutines-and-async.md#async-generators)

---

### arch-sema-typecheck

**第 3 次 AST 双向递归遍历、字面量未定型算术与上下文控制** `[DONE]`

`TypeChecker` 在 Phase 3（及 Phase 1/2/4 局部表达式求值切入点）遍历 `ast::Stmt` 与 `ast::Expr`，自顶向下传递可选期望类型 `ExpectedType`，自底向上产出携带规范 `TypeId`、`PlaceCategory`、`IsUnalignedPacked`、静态发散标记 `IsDivergent` 与 `HirExpr*` 的 `CheckedExprResult`。构造函数体时按 [HIR 构建器](../hir/builder.md#arch-hir-builder)的接口将 `sealBeforeFlow` 返回的可变视图借给 [`FlowAnalyzer`](flow.md#arch-sema-flow)，完成流敏感校验与回填后再冻结。

## 表达式检查上下文（`ExprCheckContext`）与阶段标志

`TypeChecker` 以 `Contexts` 持有当前检查栈。进入独立签名、函数体、闭包体或初值时压入新根，按下表设置权限和边界。捕获初始化器留在外层。子表达式压入父帧副本，只改相应字段。`Stage` 或 `OuterStage` 参数仅用于指定本次入口的阶段，不重置其余状态。转换、重载、脱糖等服务通过 `Services.Checker->currentContext()` 借用栈顶，再入时经同一 `TypeChecker` 检查。

入口用作用域守卫记录原栈深和标签环境，独立根隔离外层标签。正常、失败、提前返回及暂挂都恢复到进入前的状态。重试按原调用位置重建帧，不保存已弹出的栈顶引用。用 `typeof` 内的候选查询重入异步函数体，核对返回后仍不求值且不会获得挂起权限。

| 状态字段 | 语义作用 |
| --- | --- |
| `EvalStage` | `Runtime` / `ComptimeFrame`。进入函数或方法体时读取[定型后的函数记录](types.md#arch-sema-type-resolve) `SemFunctionDetail::IsComptimeOnly`，闭包读取闭包类型标志。按 [`ct-eval-forms`](../../semantic/08-comptime-and-metaprog.md#ct-eval-forms) 切换装饰器、编译期表达式与块等求值上下文。本地运行期全局和静态字段的初值从 `Runtime` 开始，显式编译期子式按同一规则切换。[初值分类](query.md#arch-sema-global-init)仅决定已定型结果的落地方式。调用点的阶段检查与[解释器的调用准入](comptime.md#arch-sema-callable)分别执行。 |
| `IsExpansionConstant` | 为 `true` 时处于展开期常量上下文（如 `comptime(x)`、`case x:`、`where`、数组长度），即使身处 `comptime func` 内亦禁止读取外层函数形参或局部运行期/未冻结绑定（违者报 [`INK-S0918`](diagnostics.md#编译期求值反射与封口-ink-s0900)，见 [`ct-expansion-constant`](../../semantic/08-comptime-and-metaprog.md#ct-expansion-constant)） |
| `UnevaluatedDepth` | 在 [`ct-typeof`](../../semantic/08-comptime-and-metaprog.md#ct-typeof) 规定的不求值位置递增。检查其中仍需求值的类型或展开操作时隔离外层 `comptime var` 槽的修改权限，离开时恢复。 |
| `ExpansionBoundary` | 按 [`ct-var-scope`](../../semantic/08-comptime-and-metaprog.md#ct-var-scope) 在普通控制流边界分配新的标识，退出时恢复。每个非引用 `comptime var` 绑定记录声明时的标识，嵌套编译期块和条件、循环展开沿用当前标识。检查修改权限时，仅在允许操作原槽的展开上下文且标识相同时提供 `MutablePlace`。直接修改覆盖原槽及内联投影。求值时把获准的槽交给[解释器复核别名访问](comptime.md#arch-sema-comptime)。跨边界访问只读，运行期读取时使用该语句处的只读 `ConstValId` 快照。 |
| `AllowReturnTypeParamRefs`、`IsInterfaceSignature` | 检查返回类型中的 `typeof` 时，按 [`ct-typeof`](../../semantic/08-comptime-and-metaprog.md#ct-typeof) 把已定型的具名形参和接收者 `self` 一起加入当前签名的不求值环境，普通方法和 `extend` 共用此入口。`IsInterfaceSignature` 为真时，按 [`iface-class-ref-self`](../../semantic/06-oop-and-interfaces.md#iface-class-ref-self) 绑定声明接口的静态视图。接口签名依赖具体实现类型报硬错误 [`INK-S0533`](diagnostics.md#类继承接口与扩展-ink-s0500)。其余越界使用、引用未定型形参或读取形参值报 [`INK-S0760`](diagnostics.md#表达式转换调用与控制流-ink-s0700)。 |
| `InAsyncBody`、`InGeneratorBody`、`InDeferBody` | 进入函数体时从[声明头](#arch-sema-async)的两个标记初始化前两项，重置 `InDeferBody`。进入 `defer` 清理体时置 `InDeferBody`。按 [`async-await`](../../semantic/11-coroutines-and-async.md#async-await) 和 [`async-yield`](../../semantic/11-coroutines-and-async.md#async-yield) 在独立检查上下文清除挂起权限，插入的运行期语句沿用插入点状态。 |
| `ActiveComptimeForLoops` | 配合 [`LabelScopeStack`](resolve.md#arch-sema-name-resolve) 跟踪当前活跃的 `comptime for` 展开栈及是否已跨过运行期分支/循环 |

## 纯未定型数字闭合与期望类型下推（`UntypedNumericEvaluator`）

严格遵循 [`conv-implicit-literal`](../../semantic/02-types-and-conversions.md#conv-implicit-literal) 与 [`type-literal-default`](../../semantic/02-types-and-conversions.md#type-literal-default)：

1. **纯未定型整数 `comptime_int`**：使用 256 位有符号补码精确算术（依赖 [`core::IntegerBits`](../../../src/include/ink/core/numeric/integer_bits.h) 扩展后的 256 位算术/移位/比较接口，见 [`arch-sema-core-items`](session.md#arch-sema-core-items)）。纯 `comptime_int` 子树先完全闭合求值（除零、负移位量报硬错误 [`INK-S0702`](diagnostics.md#表达式转换调用与控制流-ink-s0700)，超 `[-2^255, 2^255 - 1]` 报 [`INK-S0704`](diagnostics.md#表达式转换调用与控制流-ink-s0700)），纯未定型整数比较（如 `(1 << 100) > 0`）直接按 256 位精确比较折叠为 `bool` 不经 `i64` 截断；其余结果保持 `SemTypeKind::ComptimeInt` 直至定型边界（向指定整型定型越界报 [`INK-S0708`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）。具体整型左侧与未定型移位量的组合按 [`conv-implicit-literal`](../../semantic/02-types-and-conversions.md#conv-implicit-literal) 处理，落地越界报 [`INK-S0706`](diagnostics.md#表达式转换调用与控制流-ink-s0700)。对已定型的普通与复合移位，按 [`arith-int-shift`](../../semantic/02-types-and-conversions.md#arith-int-shift) 在类型检查阶段判定 [`INK-S0715`](diagnostics.md#表达式转换调用与控制流-ink-s0700)。向解释器和代码生成传递完整的移位量及其符号信息。
2. **纯未定型浮点 `comptime_float`**：区分**单字面量形态**（保留原始十进制文本 + 符号位，定型为 `f32` 时直接十进制→IEEE 754 binary32 一次舍入，不经 `f64`）与**复合运算形态**（按 IEEE 754 binary64 逐步计算，运算过程产生 `Inf`/`NaN` 如 `1.0 / 0.0` 报硬错误 [`INK-S0703`](diagnostics.md#表达式转换调用与控制流-ink-s0700)，最终定型溢出目标浮点类型报 [`INK-S0705`](diagnostics.md#表达式转换调用与控制流-ink-s0700)；禁止 `%` 与位运算）。
3. **期望类型透传白名单**：仅括号、`comptime(e)`、`IfExpr`（含 `IsComptime = true` 形态）、`orelse`、IIFE 与具期望 `FuncType` 的非 IIFE Lambda 返回体、集合字面量、元组字面量、`RangeExpr`（含 `x in (0..10)` 与 `x !in (0..10)` 剥括号）、显式按值标注的 `for-in`（及 `comptime for`）有下界范围/数组源、以及左侧为 `comptime_int` 且右侧为具体整型的移位表达式向子表达式透传期望类型 `E`；一般含运行期子表达式的一元/二元算术阻断下推。
4. **值落地**。`defaultConcreteTypeFor` 只查询[默认目标](../../semantic/02-types-and-conversions.md#type-literal-default)。数值落地一律把 `UntypedConstVal`、可选的指定目标及使用位置交给 `narrowUntypedToConcrete`，目标缺省时才调用上述查询。整数越界分别返回指定目标的 `INK-S0708` 或默认落地的 [`INK-S0706`](diagnostics.md#表达式转换调用与控制流-ink-s0700)，即使两者都是 `i64` 也按来源区分。浮点使用上一步的路径。孤立 `nullptr` 由检查器单独报 [`INK-S0707`](diagnostics.md#表达式转换调用与控制流-ink-s0700)。[独立定型探测](#arch-sema-overload)保留原值与未决诊断，在最终落地或候选窗口处理，不把默认目标失败当作所有候选失败。

## `typeof(expr)`、语句级 `comptime` 与 `switch` / 分支统一

- **`typeof(expr)`**：直接调用检查（仅 1 位置实参，禁命名/包/取值/取址与 `#[init]` 钩子，报 [`INK-S0760`](diagnostics.md#表达式转换调用与控制流-ink-s0700)），压入 `UnevaluatedDepth += 1` 检查 `expr`，剥离地点与引用外壳返回 `TypeId` 常量（`comptime_int` / `comptime_float` 落地默认类型）。
- **语句级 `ComptimeIfStmt` / `ComptimeForStmt` / `ComptimeBlockStmt`**：
  - `ComptimeIfStmt` 顺序短路求值条件，仅检查并降级唯一命中分支（`${ Stmt* }` 平铺进当前 `CleanupScopeId`，`Block` 新建子作用域）。
  - `ComptimeForStmt` 按 [`ct-for`](../../semantic/08-comptime-and-metaprog.md#ct-for) 选路 A（编译期常量/类型包/模板值包）或路 B（仅语句：值形参包/捕获包/数组/元组）及经典计数头展开各轮（非法源/绑定/跳转报 [`INK-S0780`](diagnostics.md#表达式转换调用与控制流-ink-s0700) / [`INK-S0781`](diagnostics.md#表达式转换调用与控制流-ink-s0700)），正确区分 `comptime break`/`continue`（停展）与执行期 `break`/`continue`（块体展开为外层带 `OuterBreakTargetId`、各轮带独立 `IterContinueTargetId` 的双层 `HirBlockStmt`）。
    - 对 [`ct-for`](../../semantic/08-comptime-and-metaprog.md#ct-for) 的路径 B，平铺时将右值源槽和需保留的借用宿主直接登记到外围 `CleanupScopeId`，不随第一轮清理。普通块为整组轮次建立子作用域。以零轮、交错 `defer` 和外层提前返回检查清理链。
  - `ComptimeBlockStmt` 检查通过后立即在展开期经 `ComptimeEvaluator::executeExpansionComptimeBlock` 执行一次，不进入最终 `HirFuncBody`。
  - 在 [`ct-var-scope`](../../semantic/08-comptime-and-metaprog.md#ct-var-scope) 所定的使用点保存各次读取的物化值。独立定型、候选探测与选中后的上下文重查按同一次展开中的读取位置对应，禁止复用整条语句的首值或重复执行已提交的写入。
  - **运行期活跃 `compileError` / `compileWarning`**：按 [`ct-limits-io`](../../semantic/08-comptime-and-metaprog.md#ct-limits-io) 识别运行期函数体内的活跃调用，按展开期常量求值 `msg`，经 `SemaDiagEmitter` 报告 [`INK-S0970`](diagnostics.md#编译期求值反射与封口-ink-s0900) / [`INK-S9015`](diagnostics.md#语义告警与-lint-表-ink-s9000)（`comptime func` 内部则降低为 `HirCompileDiagExpr` 仅在实际执行路径触发）。
- **运行期分支头**。`if`、`elif` 与 `switch` 的初始化语句按[分支头的构建](../hir/builder.md#分支头的构建)降低，在对应词法作用域解析条件或判别值。
- **`SwitchChecker`（[`flow-switch`](../../semantic/05-expressions-and-flow.md#flow-switch)）**：校验判别类型属 5 类离散类型（整型/`char`/`bool`/`enum`/`string`，报 [`INK-S0770`](diagnostics.md#表达式转换调用与控制流-ink-s0700)，其中 `bool`/`enum`/`string` 禁止范围模式）；`switch` 判别值产生的临时对象一律注册为 `HirSwitchStmt::ScrutineeScope` 中的 `ScopeTemporary`（防止提前 `return`/`break`/`continue` 泄漏）；将所有 `case` 项及 `a..b`/`a..=b` 展开期常量归一化为规范闭区间列表，排序检测空/倒置范围（[`INK-S0771`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）、重复/重叠（[`INK-S0772`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）、重复 `default`（[`INK-S0773`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）、`enum` 强制穷举（[`INK-S0774`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）及全值域覆盖判定（写入 `HirSwitchStmt::CasesCoverFullDomain`，对 `char` 自动跳过 UTF-16 代理间隙 `0xD800..=0xDFFF`，即 `prevScalar(0xE000) == 0xD7FF`；全覆盖后仍有 `default` 发 [`INK-S9006`](diagnostics.md#语义告警与-lint-表-ink-s9000)）。
- **分支统一**。`TypeChecker::unifyBranchTypes` 只按 [`branch-unify`](../../semantic/05-expressions-and-flow.md#branch-unify) 合并类型，失败报 [`INK-S0775`](diagnostics.md#表达式转换调用与控制流-ink-s0700)。数组元素、无标注块体闭包的多个返回值、立即调用闭包的实参与默认值共用该接口。
- **运行期条件表达式**。对 `IfExpr` 先探测无外层期望类型时的分支类型、地点和未对齐标记。按 [`branch-result-type`](../../semantic/05-expressions-and-flow.md#branch-result-type) 和 [`layout-packed`](../../semantic/09-layout-and-ffi.md#layout-packed) 确定结果类型、`Category` 与 `IsUnalignedPacked`，把 `elif` 从后向前组装为嵌套的 [`HirConditionalExpr`](../hir/nodes.md#arch-hir-exprs)。地点路径保留原投影，把外层转换留在合流之后。按值路径在各正常返回的分支内落实转换和结果构造。重载探测与最终降级使用同一分类。
- **构造、解构绑定、内存操作与地点基础校验**：
  - **构造入口**。`T(...)`、`new T(...)`、`new[p] T(...)` 共用 [`init-syntax-scope`](../../semantic/04-calls-and-lifecycle.md#init-syntax-scope) 的分流。在需要时先完成[外层实参推导](generics.md#arch-sema-generics-deduce)。在普通构造器候选筛选前检查展开后的实参个数、位置标签与独立定型后的规范类型。同型入口复用局部初始化和按值形参的 [`ConstructPlan`](../hir/nodes.md#arch-hir-exprs) 构建逻辑，拷贝失败报 [`INK-S0819`](diagnostics.md#所有权构造与流分析-ink-s0800)。若未命中同型入口且目标属于[带声明身份的记录](reflect.md#arch-sema-reflect-comptime)，按 [`meta-reflect-decl-identity`](../../semantic/10-reflection.md#meta-reflect-decl-identity) 报 [`INK-S0947`](diagnostics.md#编译期求值反射与封口-ink-s0900)，不生成字段构造计划。其余路径才比较用户构造器、单字段合成构造器的匹配等级与按值上转。
  - **显式访问赋值方法**。直接调用 [`__assign__`](../../semantic/03-memory-and-ownership.md#mem-copy-assign) 时也核验整对象写入限制。对 [`__move_assign__`](../../semantic/03-memory-and-ownership.md#mem-move-assign)，在名称绑定后核对调用形式、当前方法及源形参身份。合法的 `super` 透传复用[合成体](types.md#arch-sema-nominal-hierarchy)的基类投影，以直接基类的 `MoveAssign` 入口和两个借用生成 `DirectStatic` [`HirCallExpr`](../hir/nodes.md#arch-hir-exprs)。[包装器](expand.md#arch-sema-decorators)在各层核对原实现的实参。禁止的调用、提取或替换源报 [`INK-S0567`](diagnostics.md#类继承接口与扩展-ink-s0500)。
  - **构造和调用诊断**。`T(x)` 与聚合直接初始化、`union` 活跃成员构造、`new` / `new[ptr]` / `delete` / `super`（含 `super.__copy__`；闭包内仅在显式捕获 `self` 时允许使用 `super`，未捕获 `self` 时禁止）严格区分**上下文/结构非法**（如类外使用 `super`、非法 `new`/`delete` 语法上下文，报硬错误 [`INK-S0732`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）与**依赖类型合法性不满足**（如对不可堆分配类型/非指针操作数执行 `new`/`new[ptr]`/`delete`，报可 SFINAE 捕获的 [`INK-S0734`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）；表达式级 `forward(expr)` 误用（非 `forward` 形参或非合法位置）报 [`INK-S0607`](diagnostics.md#泛型与单态化-ink-s0600)；`Type.f(...)` 静态/显式限定调用与 `I.f(...)` 接口限定调用按 [`class-dispatch-static`](../../semantic/06-oop-and-interfaces.md#class-dispatch-static) 与 [`class-super-dispatch`](../../semantic/06-oop-and-interfaces.md#class-super-dispatch) 处理（`I.f` 不可作为函数值）。
  - **局部声明与元组解构**。对 `VarBinding` 中的 `TupleBinding`，按 [`basic-scope-shadow`](../../semantic/01-basic-concepts.md#basic-scope-shadow) 在分解前检查显式标注的规范 `TypeId`。引用类型的位置不合法时，在标注处报 [`INK-S0403`](diagnostics.md#类型布局与-ffi-ink-s0400)。随后逐层匹配分量和剩余项，收集待登记的名字。`_` 不调用 `declareSymbol`。局部引用未带初始化器报 [`INK-S0806`](diagnostics.md#所有权构造与流分析-ink-s0800)。
  - **匿名槽**。将 `VarDecl` 降为 HIR 时，为每个[持有值的 `_`](../../semantic/03-memory-and-ownership.md#place-category) 分配独立的 [`LocalSlotKind::LocalVar`](../hir/nodes.md#arch-hir-containers)，`Name` 置为 `core::NAME_None`。与具名局部槽共用初始化和[作用域清理链](#arch-sema-hir-hooks)，包括头部作用域。解构时按需把已经移出的路径记入源临时槽的 `PartialMoveExclusions`。[持久编译期绑定](comptime.md#arch-sema-persistent-slots)用独立的 `OuterComptimeVarKey` 登记。[无返回值的声明项](../../semantic/02-types-and-conversions.md#type-void)只生成求值语句。匿名剩余项和普通 `ForInHeader` 的临时清理分别按 [`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order) 和 [`iter-for-in`](../../semantic/05-expressions-and-flow.md#iter-for-in) 挂载。
  - **地点操作**。先按 [`place-category`](../../semantic/03-memory-and-ownership.md#place-category) 识别忽略位。普通 `_ = expr` 生成丢弃求值，不构造目标地点或额外的移动。`_` 不进入复合赋值或取址路径。其余写入和可变借用校验可写性。先按 [`type-builtin-compound`](../../semantic/02-types-and-conversions.md#type-builtin-compound) 区分 `&` 的类型构造与地点取址。地点取址与 `addrOf` 共用检查，`ConstPlace` 的地址生成只读指针。非法操作报 [`INK-S0805`](diagnostics.md#所有权构造与流分析-ink-s0800)。裸延迟初始化 `const` 绑定与构造第一阶段直接本级 `self.constField` 的初始化写入留给 [`FlowAnalyzer`](flow.md#arch-sema-flow) 验证，取址仍需检查初始化状态。未对齐 `#[packed]` 字段的取址、引用或切片违反 [`layout-packed`](../../semantic/09-layout-and-ffi.md#layout-packed) 时报 [`INK-S0446`](diagnostics.md#类型布局与-ffi-ink-s0400)；类型成员不存在报 [`INK-S0713`](diagnostics.md#表达式转换调用与控制流-ink-s0700)，类型不匹配报 [`INK-S0701`](diagnostics.md#表达式转换调用与控制流-ink-s0700)。
  - **构造器首部**。复用 `appendExpandedStmts` 的命中结果，保留原位展开与子块的区别，按 [`init-definite`](../../semantic/04-calls-and-lifecycle.md#init-definite) 在展开后的顶层序列中标记首条可执行语句。先据此确定 `IsDelegatingConstructor`，再为派生类的指定构造器补缺失的 `super()`（无法调用报 [`INK-S0833`](diagnostics.md#所有权构造与流分析-ink-s0800)）。将本级行内默认初始化放在可选的基类调用之后、其余体语句之前，初值检查环境不提供 `self`。合成逐字段构造走[调用点降级](types.md#arch-sema-nominal-hierarchy)。

---

### arch-sema-async

**协程签名和等待表达式** `[DONE]`

1. **签名定型**。从 `DeclModifiers` 取 `IsAsync` 和 `IsGenerator` 写入[声明头](session.md#arch-sema-session)，闭包调用入口只取 `LambdaExpr::IsAsync`。有 `IsGenerator` 时走[生成器签名检查](#arch-sema-generators)，否则对异步函数按 [`async-declaration`](../../semantic/11-coroutines-and-async.md#async-declaration) 在声明头和具体签名分别就绪时检查宿主、修饰及阶段，违规在 `AsyncSpan` 报 [`INK-S0790`](diagnostics.md#arch-sema-async-diagnostics)。任务函数从 `SemFuncSig::ReturnType` 取[任务类型实参](session.md#arch-sema-task-items)作为 `BodyResultType`，保留引用修饰。返回类型不匹配报 `INK-S0792`。[重载登记](types.md#arch-sema-nominal-hierarchy)和[符号修饰](types.md#arch-sema-mangler)沿用原有键。
2. **闭包**。`checkLambdaExpr` 在[候选上下文定型](#arch-sema-overload)时依据 [`async-declaration`](../../semantic/11-coroutines-and-async.md#async-declaration) 从返回标注或候选签名中取得可用的体内期望。调用签名需从[闭包推导](../../semantic/04-calls-and-lifecycle.md#closure-type-inference)的结果合成时，用 `TaskType` 创建名义实例。未取得该语言项则报 [`INK-S0753`](diagnostics.md#表达式转换调用与控制流-ink-s0700)，注明缺少 `std.task` 依赖。捕获初始化器在外层求值。直接调用时，以具体闭包调用入口的 `IsAsync` 和展开后的捕获表识别 [`async-closure-env`](../../semantic/11-coroutines-and-async.md#async-closure-env)。仅在普通调用时按[匿名闭包的协议查询](#arch-sema-desugar)核对拷贝能力。缺少拷贝能力报 [`INK-S0751`](diagnostics.md#表达式转换调用与控制流-ink-s0700)，仅在可合法移动时建议 `move(f)()`。显式移动复用[移出检查](#arch-sema-hir-hooks)，保留移出点。
3. **函数体和调用**。对带任一标记的实现向 [`HirBuilder::beginFunction`](../hir/builder.md#arch-hir-builder) 传入 `HirCoroutineInfo`。用[私有构造器](session.md#arch-sema-task-items)的 `DefId` 和返回句柄的实例键组成 `ResolvedMethodRef`，调用 `setHandleCtor` 写入 [`CoroutinePlan`](../hir/nodes.md#arch-hir-async)。此绑定仅供工厂构造返回句柄，不改变源码的访问检查。沿用[普通调用计划](../../semantic/04-calls-and-lifecycle.md#call-arg-syntax)绑定实参，在[协程入口](../../semantic/11-coroutines-and-async.md#async-call)记录帧接管的形参。对可能跨挂起点的接收者、实参、已定位地点、普通 `new` 的原始地址和部分初始化目标，按[协程槽映射](../hir/nodes.md#arch-hir-async)登记节点、求值项、预留槽及其交接位置，供[流分析](flow.md#arch-sema-suspend)追踪。需要稳定地址的参数如何分配见[调用 ABI](../codegen/abi.md#arch-codegen-task-abi)。
4. **等待**。`checkAwaitExpr` 依 [`async-await`](../../semantic/11-coroutines-and-async.md#async-await) 检查当前上下文，以空 `ExpectedType` 检查操作数，再用规范类型和地点类别判定资格。上下文违规在 `KeywordSpan` 报 [`INK-S0793`](diagnostics.md#arch-sema-async-diagnostics)，操作数不符报 `INK-S0794`，操作数自身定型失败时不追加此诊断。具名任务确实可移出时才提示补写 `move`。用任务结果类型复用普通调用的地点分类。对实际进入求值序列的节点只降低一次操作数，建立等待槽并向 `buildAwait` 传入表达式类型和 `Category`。不求值位置只提交类型检查结果，不产生移动、清理或挂起记录。实际执行的编译期限制见[调用准入](comptime.md#arch-sema-callable)。
5. **引用结果**。按[引用结果规则](../../semantic/11-coroutines-and-async.md#async-result-storage)，任务函数的 `return` 以 `BodyResultType` 进入[引用绑定与直接借用检查](#arch-sema-desugar)，检查的清理边界是本次协程退出。`await` 与普通 `run` 调用返回引用时保留目标地点和接口视图，等待槽不作为所借对象的来源。用同一组泛型实例核对 `Task[&T]` 的写回、`Task[&const T]` 的只读访问及返回局部对象时的 `INK-S0850`。将[拥有的闭包环境](../hir/nodes.md#arch-hir-async)纳入直接来源检查。对照按值捕获和引用捕获返回 `&const i32`，分别追踪环境内字段及外部对象。
6. **丢弃检查**。对按 [`async-task`](../../semantic/11-coroutines-and-async.md#async-task) 应告警的已定型表达式，在保留显式忽略信息时由 `LintScopeStack` 处理 [`INK-S9017`](diagnostics.md#语义告警与-lint-表-ink-s9000)。检查结果类型，覆盖普通函数和间接调用。

[其他异步库操作](../../semantic/11-coroutines-and-async.md#async-extensions)均走[普通调用检查](#arch-sema-overload)。用[任务组示例](../../std/task.md#任务组)核对 `prepare` 的挂起表。`group.spawn(load())` 不登记挂起点，后续三处显式 `await` 各登记一项。

---

### arch-sema-generators

**生成器与异步迭代** `[DONE]`

- **签名**。按 [`async-generators`](../../semantic/11-coroutines-and-async.md#async-generators) 在 `GeneratorSpan` 检查声明，宿主、修饰或函数体违规报 [`INK-S0795`](diagnostics.md#arch-sema-async-diagnostics)。`IsAsync` 选择[生成器模板](session.md#arch-sema-task-items)，核对规范返回类型，失配报 `INK-S0796`。对已定型的实例把类型实参填入 `ElementType`，`BodyResultType` 取 `void`，两者分别用于检查产出和结束。
- **语句**。`checkYieldStmt` 按 [`async-yield`](../../semantic/11-coroutines-and-async.md#async-yield) 在 `KeywordSpan` 检查上下文和 `Value` 是否存在，违规报 [`INK-S0797`](diagnostics.md#arch-sema-async-diagnostics)。生成器内的 `return` 也先按[结束规则](../../semantic/11-coroutines-and-async.md#async-generators)检查语句形状，违规同报 `INK-S0797`，不能仅凭表达式类型为 `void` 放行。按[普通按值实参](#arch-sema-overload)检查产出值，以 `ElementType` 为期望类型，复用转换、拷贝和显式移动诊断。把定型后的值、语句临时清理及关键字起源交给 [`buildYield`](../hir/builder.md#arch-hir-builder)。
- **取项适配器**。为[已核验的 `AsyncGeneratorNext`](session.md#arch-sema-task-items) 生成具体方法体时，按实例键绑定 `TaskCtor` 及 [`optional` 的无值和按值构造器](../../std/optional.md#可选值)。把接收者槽、三个 `ResolvedMethodRef` 和方法返回类型交给 [`buildGeneratorNext`](../hir/builder.md#arch-hir-builder)。将返回 [`HirGeneratorNextExpr`](../hir/nodes.md#arch-hir-async) 的 `HirReturnStmt` 作为占位块的实现，沿用普通函数的形参清理和[流分析](flow.md#arch-sema-flow)。显式调用和循环内调用使用同一实例。
- **循环头**。`ForStmt::IsAwait` 为真时，`ProtocolDesugarer::desugarForAwaitStmt` 按 [`async-for-await`](../../semantic/11-coroutines-and-async.md#async-for-await) 检查 `AwaitSpan` 所在的[等待上下文](#arch-sema-async)、绑定及源。上下文违规沿用 `INK-S0793`。绑定方式或源的类型、地点不符分别报 [`INK-S0798`、`INK-S0799`](diagnostics.md#arch-sema-async-diagnostics)。独立定型源表达式，保留源中显式写出的每个等待点，不把返回生成器的任务隐式转为生成器。
- **循环体**。把源的拥有结果放入外围 `ScopeTemporary`，在[源临时](#arch-sema-desugar)之后登记清理。构造结构化循环，以该可写槽为接收者，用 `AsyncGeneratorNext` 和源的实例键发起直接调用。生成的 [`HirAwaitExpr`](../hir/nodes.md#arch-hir-async) 继承 `AwaitSpan` 与 `AwaitTokenOrdinal`。得到的可选值进入[普通按值迭代](#arch-sema-desugar)的判空、提取、绑定与逐轮清理路径。保留原有标签和跳转目标，交给[挂起分析](flow.md#arch-sema-suspend)处理提前退出。

---

### arch-sema-overload

**实参匹配、等级向量比较与决胜** `[DONE]`

`OverloadResolver` 实现 [`call-overload-viable`](../../semantic/04-calls-and-lifecycle.md#call-overload-viable)、[`call-overload-context`](../../semantic/04-calls-and-lifecycle.md#call-overload-context)、[`call-overload-ranking`](../../semantic/04-calls-and-lifecycle.md#call-overload-ranking) 与 [`call-overload-tiebreak`](../../semantic/04-calls-and-lifecycle.md#call-overload-tiebreak)。普通调用和[协议能力查询](query.md#4-协议能力查询缓存protocolquerycache)共享静态筛选与传参检查。探测比较时，以规范类型和地点分类提供已定型的操作数，跳过实参求值、构造及调用 HIR 的生成。

任一步遇到[暂挂](query.md#arch-sema-expansion-wait)，`resolveFunctionOrMethodCall` 返回 `PendingExpansionWait`。尚未完成的候选仍可能改变本层结果，不继续比较等级或回退到下一层。`checkExpr` 通过 `CheckedExprResult::Wait` 传递该状态，保留 `IsError = false`，不使用暂定 HIR。

可选的 `CallBindingObserver` 只读观察本次调用。为每个候选分配本次决议内稳定的序号。在释放候选暂存数据前回传已有的[签名视图](session.md#arch-sema-session)、已确定的源码实参绑定及可确定的待填形参，包括后续被淘汰的候选。每项绑定保存展开前的 `RawArgs` 下标和本候选的形参下标，不能用求值次序代替源码位置。仅选出唯一目标时通知选中序号。回调只在调用期间借用数据，不触发额外推导、求值或诊断提交。

1. **按层分批收集候选**：
   - 调用方传入 `PrimaryCandidates`。需要按成员名查找时另传 `MethodLookup`，不从首个候选猜名。实例、类型限定、`super` 和协议调用分别记录形式，名字取动态名称解析或协议脱糖后的 `ResolvedName`。使用给定静态查找起点和调用作用域，按查询模块及可选模板定义模块取得[可见扩展](resolve.md#arch-sema-visible-extensions)。非成员调用不传该描述。用主定义无方法、扩展同时提供 `f` 和 `g` 的情形验证只检查所请求的名字。
   - 方法调用：第 0 层为主定义 + 基类 + 接口（类虚方法按[查找起点](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch)调用 [`HierarchyBuilder::resolveClassVirtual`](types.md#arch-sema-nominal-hierarchy) 取得候选）；类型限定调用 `Type.f(x, y)` 同时纳入同名静态方法与将首参视为接收者的实例方法候选（[`class-dispatch-static`](../../semantic/06-oop-and-interfaces.md#class-dispatch-static)）。若主层筛选出 ≥ 1 个可行候选，则仅在主层决议（歧义亦不回退）；主层无可行候选时再按类继承层从派生到基类逐层筛选可见 `extend` 候选，首个产生可行候选的层级即止。
   - 接口视图的主候选取自[静态接口的查找集合](types.md#arch-sema-nominal-hierarchy)。主层短路只控制候选试探，不跳过[声明校验](types.md#arch-sema-extend)。
   - 若调用显式给出了 `GenericArgs`（含 `[]`），过滤掉自身不带 `TemplateHeader` 的候选（自定义下标不适用）。
2. **实参独立类型探测（每项一次）**：
   - `resolveFunctionOrMethodCall` 接受可选的 `FixedArgs`。先展开实参包，再检查该表。空表走普通路径，非空表与展开后的显式实参逐项对齐。已有 `CheckedExprResult` 的项跳过推导，直接填入 `CallArgCandidateView::IndependentResult`，所有上下文重查标志为假，`RawArg` 只供对应位置与诊断使用。两种来源共用候选绑定、传递检查和等级比较。
   - 对其余每个位置或命名实参在无期望类型下尝试一次推导，保存 `CallArgCandidateView{RawArg, IndependentResult, IsUntypedInt, IsUntypedFloat, IsBareNullptr, IsFuncName, IsOverloadedFuncName, IsContextualLambda}`（其中 `IsFuncName` 标识裸函数名以正确处理 `reg(tick)` 重载/函数值歧义）。按 [`call-overload-context`](../../semantic/04-calls-and-lifecycle.md#call-overload-context) 把尚需期望类型的结果记为 `std::nullopt`，不在探测处提交缺少上下文或默认落地失败的诊断。表达式自身的错误仍按原阶段报告。
   - `IndependentResult` 的类型信息不授权提前物化值。若前项需要上下文才能确定写入，后项的快照须在该候选到达读取位置时按[入口绑定版本](query.md#arch-sema-candidate-results)取得。例：`f` 首参期待 `Map[i32, i32]`，沿用[快照示例](../../semantic/08-comptime-and-metaprog.md#ct-var-scope)中的 `x` 与 `next`。检查 `f([0: comptime(next(x))], x)` 时核对胜出路径第二实参为 `1`，外部槽也只增加一次。
3. **步骤 3a — 屏障前逐候选筛选**。每个候选持有独立的 [`CandidateDiagnostics`](diagnostics.md#sfinae-可捕获分类与抑制机制)，按[候选副作用归属](diagnostics.md#arch-sema-candidate-effects)打开 `CandidateEffectScope`，在[直接代换窗口](../../semantic/07-generics.md#gen-two-phase)另用 `SfinaeDiagTrap`。
   - 绑定接收者（若有）、位置实参、形参包、命名实参及默认实参（跳过匿名 `_` 与包按名匹配）。
   - 对接收者和包展开后的每项保留 `IsUnalignedPacked`。按 [`layout-packed`](../../semantic/09-layout-and-ffi.md#layout-packed) 在选择 `ForwardMode` 或物化临时之前检查实际传递目标。将该未对齐来源直接传给引用或 `forward` 形参的候选均以 [`INK-S0446`](diagnostics.md#类型布局与-ffi-ink-s0400) 淘汰，普通按值候选独立检查。若实际来源需上下文定型，在定型后、决定传递模式前完成此检查。
   - 通过 [`GenericDeducer::deduceForCall`](generics.md#arch-sema-generics-deduce) 处理无需检查上下文 Lambda 体即可确定的代入、返回类型与 `where` 项。对需补全形参的 Lambda，按 [`closure-type-inference`](../../semantic/04-calls-and-lifecycle.md#closure-type-inference) 将形参数量、显式标注和引用修饰符与候选期望签名逐项核对，排除可确定不匹配者。待补项与尚未确定的期望签名交给下一步，保持函数体未检查。
   - 检查调用阶段（[`INK-S0733`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）及 [C 变参](../../semantic/09-layout-and-ffi.md#ffi-c-variadic)类型（[`INK-S0464`](diagnostics.md#类型布局与-ffi-ink-s0400)）。 对展开后的每个尾部位置，在默认落地与提升前读取 `IsUntypedInt`，已有 `FixedArgs` 时核对原结果的 `SemTypeKind::ComptimeInt`。不能根据独立探测中得到的默认 `i64` 判定其已定型。直接调用将失败记录在该候选，间接调用在相应实参处报告。
   - 对无需等待上下文的实参按 [`call-overload-context`](../../semantic/04-calls-and-lifecycle.md#call-overload-context) 匹配。借助缓存的 `IndependentResult` 和本次匹配路径直接算出 `ConversionPlan::Rank`，写入对应实参位置。重新定型时将基础等级映射到 `Retyped1a` 至 `Retyped3b` 的对应枚举项。
4. **跨候选 Lambda 检查与最终决议**。
   - 对尚需上下文的每个 Lambda，按 [`closure-type-inference`](../../semantic/04-calls-and-lifecycle.md#closure-type-inference) 同时收集全部存活候选提供的待补形参类型与期望返回类型，确定可下推的上下文。待补形参缺少一致的具体类型时报告推导失败或重载歧义。先完成全部 Lambda 的上下文判定，再各检查一次函数体。步骤 3b 用各候选原有的 `CandidateDiagnostics` 恢复该候选的作用域并重新打开试探窗口，将该候选的[续查记录](generics.md#arch-sema-generics-deduce)与按展开实参位置关联的闭包结果交给 `finishDeductionAfterLambdaBarrier`，补齐依赖结果的推导、约束和转换等级。
   - 对同层可行候选的 `ConversionRank` 向量逐对比较，按 [`call-overload-ranking`](../../semantic/04-calls-and-lifecycle.md#call-overload-ranking) 标记被支配项，比较结束后统一剔除。对剩余候选执行 [`call-overload-tiebreak`](../../semantic/04-calls-and-lifecycle.md#call-overload-tiebreak)。将无解、歧义和下述传参失败交给[操作可用性检查的调用方](query.md#4-协议能力查询缓存protocolquerycache)处理。普通调用多解报 [`INK-S0731`](diagnostics.md#表达式转换调用与控制流-ink-s0700)，所有候选层均无解报 [`INK-S0730`](diagnostics.md#表达式转换调用与控制流-ink-s0700)。按[候选副作用归属](diagnostics.md#arch-sema-candidate-effects)处理候选私有告警，调用 [`finishCandidateEffects`](driver.md#arch-sema-candidate-commit) 收尾每个候选，覆盖提前失败路径。
5. **选定后置校验（在 `SfinaeDiagTrap` 之外执行，绝不回退）**：
   - 检查按值传递的可拷贝性/可移动性（[`INK-S0819`](diagnostics.md#所有权构造与流分析-ink-s0800) / [`INK-S0810`](diagnostics.md#所有权构造与流分析-ink-s0800)）、派生类按值上转切片拷贝。同调用表达式内直接借用 vs 后续实参移出冲突（[`INK-S0822`](diagnostics.md#所有权构造与流分析-ink-s0800)）在降级为 `HirCallExpr`/`HirConstructExpr`/`HirHeapNewExpr`/`HirPlacementNewExpr` 后由 [`FlowAnalyzer`](flow.md#arch-sema-move-drop) 统一核验。
   - 对直接与间接调用中通过检查的 [C 变参](../../semantic/09-layout-and-ffi.md#ffi-c-variadic)尾部插入默认提升，填充 `ResolvedCallTarget::VariadicEvalIndices`，按 [HIR 的实参映射](../hir/nodes.md#arch-hir-exprs)传给 `HirCallDesc`。
   - 按[复合下标的共享实参规则](../../semantic/05-expressions-and-flow.md#op-compound-assign)请求 `KeepSourceArgs` 时，在胜者应用 `ConversionPlan` 前，为已完成上下文定型的显式实参按展开顺序建立共享槽，接收者和默认实参不占项。`ResolvedCallTarget::SourceInits` 保存槽初始化语句，在槽访问节点上保留地点、对齐与借用来源，右值宿主接入清理链。`SourceArgs` 保存访问各槽的定型结果。读取与写入调用各自应用所选转换计划，分别写入 `OrderedEvalArgs`。

---

### arch-sema-conversions

**五类隐式转换（单步限）、`is`/`!is` 类型测试与六大显式转换 Special Form** `[DONE]`

`ConversionChecker` 集中实现 [`conv-implicit`](../../semantic/02-types-and-conversions.md#conv-implicit)–[`conv-bitcast`](../../semantic/02-types-and-conversions.md#conv-bitcast) 与 [`op-type-test-is`](../../semantic/05-expressions-and-flow.md#op-type-test-is)：

- **隐式转换（`checkImplicitConversion`）**：仅允许五类单步转换（严禁串联，[`conv-implicit-composition`](../../semantic/02-types-and-conversions.md#conv-implicit-composition)），接收 `IsForwardParam` 与来源实参标志以精确计算 `ConversionPlan{Rank, CastKind, NeedsTempMaterialize, NeedsNullCheckTrap}`：
  1. 未定型数字定型（`comptime_int` → 整型区间校验、`comptime_float` → `f32`/`f64` 舍入溢出校验）；
  2. `nullptr` → 允许的数据指针/接口指针/不透明指针/单槽函数指针；
  3. 类与接口向上转型（[`conv-implicit-polymorphic`](../../semantic/02-types-and-conversions.md#conv-implicit-polymorphic)：`*Derived`/`&Derived` → `*Base`/`&Base`、实现类型 → `*I`/`&I`、子接口 → 父接口、按值 `Derived → Base`）；
  4. 数组→切片与单向只读退化（[`conv-implicit-view-ptr`](../../semantic/02-types-and-conversions.md#conv-implicit-view-ptr)：按 `PlaceCategory` 区分 `mut_slice`/`slice` 且禁未对齐 `#[packed]`；`mut_slice→slice`、`*T→*const T`、`&T→&const T` 均降级为编译期合法的 `HirCastKind::ImplicitAddConst`）；
  5. 函数名 / 闭包 / `func_ptr` → `FuncType`（[`conv-implicit-callable`](../../semantic/02-types-and-conversions.md#conv-implicit-callable)：要求具有运行期入口、校验 ABI/签名一致，支持无捕获未标注或同 ABI Lambda 向任意非 Ink ABI `func` 裸函数指针及 Ink `func_ptr`/`func` 转换，不虚构非 Ink `func_ptr`；函数名转双槽 `func` 降级为无空检零存储的 `FuncNameToFuncValue`，无捕获闭包转单槽目标用 [`ClosureToFuncPtr`](../hir/nodes.md#arch-hir-exprs)，保留[闭包的单槽入口](types.md#闭包的单槽入口)所需的具体闭包类型与目标函数类型，`func_ptr → func` 注入运行期非空检查陷阱）。
      - 对有捕获闭包，按 [`conv-implicit-callable`](../../semantic/02-types-and-conversions.md#conv-implicit-callable) 以原地点分类生成环境的同型初始化。涉及重载的能力检查在[选定后置校验](#arch-sema-overload)完成。把已取得的闭包值作为 `EraseClosureToFuncValue` 的 `Operand`，保留拷贝或显式移出的 HIR，不因擦除隐式移出左值。对异步目标，此时还须验证[擦除后的调用能力](../../semantic/02-types-and-conversions.md#conv-implicit-callable)。即使转换源是右值也要查询，失败报 `INK-S0751`，提示保留匿名类型。在擦除点固定供普通调用桩使用的拷贝操作。
- **`is` / `!is` 类型测试（[`op-type-test-is`](../../semantic/05-expressions-and-flow.md#op-type-test-is)）**：独立于 `dynCast` 检查，严格区分两类形态：
  - **元类型测试 `A is B`**：当左操作数静态类型为 `type` 时，校验右操作数亦为 `type`；若两操作数在编译期已知，直接按子类型/接口实现/同型关系折叠为 `bool` 常量；若含编译期函数动态 `type` 形参（不可在 Phase 3 折叠），降低为 [`HirMetaTypeIsExpr`](../hir/nodes.md#arch-hir-exprs) 交由 `ComptimeEvaluator` 求值；
  - **值和指针测试**。按 [`op-type-test-is`](../../semantic/05-expressions-and-flow.md#op-type-test-is) 区分按值对象、类或接口地点、具体指针与多态指针。先按 [`conv-dyncast`](../../semantic/02-types-and-conversions.md#conv-dyncast) 检查静态可达性和只读限制，非法测试报 [`INK-S0723`](diagnostics.md#表达式转换调用与控制流-ink-s0700)，非泛型处的静态必成立关系可发 [`INK-S9004`](diagnostics.md#语义告警与-lint-表-ink-s9000)。保留一次左侧求值和临时清理。非多态值可用 `HirStmtExpr` 返回静态结果，非多态指针将静态关系与非空判定合并。类和接口的动态测试生成 `HirCastKind::DynamicTypeTestIs`，将目标写入 `HirCastExpr::TestedTargetType`，指针路径先判空再访问对象。`!is` 对最终 `bool` 取反。
- **六大显式转换 Special Form（`checkExplicitCastSpecialForm`）**：统一接收文法解析出的泛型实参表达式 `const frontend::ast::Expr* TargetTypeExpr` 并校验直接调用形态 `` `<name>[TargetType](expr)` ``（恰好 1 个位置 `type` 实参 + 1 个位置值实参，结果恒为 `Rvalue`，违规报 [`INK-S0720`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）：
  - `cast` 先按 [`conv-cast`](../../semantic/02-types-and-conversions.md#conv-cast) 匹配内建转换。需要用户协议时把查找范围限定到目标类型，保留未定型数字实参，以普通静态调用交给 `OverloadResolver`。无匹配报 [`INK-S0721`](diagnostics.md#表达式转换调用与控制流-ink-s0700)，歧义复用 `INK-S0731`。将选中的方法写入 `ConversionPlan::UserCastMethod`，按调用生成 HIR 并透传目标槽。
   - `dynCast` 按 [`conv-dyncast`](../../semantic/02-types-and-conversions.md#conv-dyncast) 校验来源、目标、只读限制和静态可达性（[`INK-S0723`](diagnostics.md#表达式转换调用与控制流-ink-s0700) / [`INK-S9004`](diagnostics.md#语义告警与-lint-表-ink-s9000)）。保留一次来源求值。先分离空指针，再用静态身份直接完成可确定的转换，只有需要动态类型或接口视图时才读取相应表。回归应覆盖指向标量、数组、函数值槽及不透明类型的同型指针与不同型目标，区分指向槽的原生指针和函数入口本身。
  - [`checkCast`](../../semantic/02-types-and-conversions.md#conv-checkcast)：同型指针判空陷阱、多态指针动态转型陷阱、其他同型按值返回。
  - [`constCast`](../../semantic/02-types-and-conversions.md#conv-constcast)：仅原生指针（含接口指针）增删顶层 `const`，降级为 `HirCastKind::ExplicitConstCast`（编译期执行时报硬错误 [`INK-S0901`](diagnostics.md#编译期求值反射与封口-ink-s0900)）。
  - [`ptrCast`](../../semantic/02-types-and-conversions.md#conv-ptrcast)：仅单槽指针（禁接口胖指针、禁去 `const`、禁整指互转、禁 Ink ABI `func_ptr`）；允许数据指针互转、非 Ink 裸函数指针之间互转、在目标满足 `Target.pointerByteWidth() == Target.functionPointerByteWidth()` 时从 `*u8`/`*const u8` 转向非 Ink 裸函数指针，以及从非 Ink 裸函数指针**单向仅转往只读 `*const u8`**（禁止 `ptrCast[*u8](fnPtr)`；数据指针与函数指针位宽不等的目标一律禁止互转）。
  - `bitCast`：仅同宽数值组 `{i8,u8}` / `{i16,u16}` / `{i32,u32,f32}` / `{i64,u64,f64}` 与 `{isize,usize}`（禁未定型数字、`bool`、`char`、`enum`、指针与聚合）。
  - 在接收上下文确定后，按 [`conv-redundant-cast`](../../semantic/02-types-and-conversions.md#conv-redundant-cast) 检查 [`INK-S9003`](diagnostics.md#语义告警与-lint-表-ink-s9000)。保留独立定型信息和转换前的地点分类，删除建议与告警共用判据。用指针非空检查、按引用传递和显式消歧验证不应提示的情形。

---

### arch-sema-desugar

**协议脱糖器：运算符、判空链、集合字面量、范围、`for-in` 与闭包** `[DONE]`

`ProtocolDesugarer` 与 `TypeChecker::checkLambdaExpr` 将高阶语法结构一遍降级为纯 HIR 节点，严格保持 [`basic-exec-order`](../../semantic/01-basic-concepts.md#basic-exec-order)：

1. **运算符与成员访问（`ProtocolDesugarer::desugarUnaryOp` / `desugarBinaryOp`）**：
   - 在剥离分组、分派内建运算或尝试重载之前，用直接嵌套的 `UnaryExpr` 及其原始 `OpSpan` 检查 [`op-prefix-signs`](../../semantic/05-expressions-and-flow.md#op-prefix-signs)。命中时对两符号范围报 [`INK-S0714`](diagnostics.md#表达式转换调用与控制流-ink-s0700)。
   - `UnaryExpr` 前缀 `*`/`*const`/`&`/`&const` 优先判定操作数是否为编译期 `type` 值（构造指针/引用 `type`，否则 `*const`/`&const` 报 [`INK-S0710`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）；`std.builtin.addrOf(expr)` 始终按取址处理；禁止对无符号整型施加一元 `-`（[`INK-S0711`](diagnostics.md#表达式转换调用与控制流-ink-s0700)），不可调用/不可下标/不可解引用报 [`INK-S0712`](diagnostics.md#表达式转换调用与控制流-ink-s0700)。
   - `ProtocolDesugarer::lowerMemberReceiver` 接收已检查的基表达式，按 [`MemberAccessExpr::AccessKind`](../frontend/parser.md#arch-frontend-ast-gaps) 与 [`op-deref`](../../semantic/05-expressions-and-flow.md#op-deref) 确定唯一接收者。`Dot` 保留原接收者，`Arrow` 复用一元 `*` 的值解引用路径，生成 [`HirDerefExpr` 或协议调用 `HirCallExpr`](../hir/nodes.md#arch-hir-exprs)。`QuestionDot` 由 `desugarOptionalChain` 在[非空分支](../../semantic/05-expressions-and-flow.md#op-optional-chain)内传入已保存的指针。保留所得地点的 `Category`、`IsUnalignedPacked` 及接口视图，再进行成员查找、权限检查和重载决议。对内联投影分别记录宿主与字段自身的只读来源，按 [`place-const-value`](../../semantic/03-memory-and-ownership.md#place-const-value) 及[字段初始化检查](flow.md#arch-sema-construction)判定权限，保留解释执行时[实际访问检查](comptime.md#arch-sema-comptime)所需的字段身份。`p->__deinit__()` 对所得地点走[显式析构](../../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate)检查。无法解引用时在 `OperatorSpan` 报 [`INK-S0712`](diagnostics.md#表达式转换调用与控制流-ink-s0700)，找不到成员时在成员名处报 [`INK-S0713`](diagnostics.md#表达式转换调用与控制流-ink-s0700)。
   - 内置比较 `==`/`!=`/`<`..`>=` 使用 [`op-builtin-eq-string`](../../semantic/05-expressions-and-flow.md#op-builtin-eq-string) 与 [`op-pointer-composite`](../../semantic/05-expressions-and-flow.md#op-pointer-composite) 统一指针类型：其中 `tuple`/`array` 降级为逐元素短路比较序列，`slice`/`mut_slice` 降级为长度与逐元素比较循环，全部五种运行期反射句柄（`RuntimeTypeInfo`、`RuntimeFieldInfo`、`RuntimeMethodInfo`、`RuntimeVariantInfo`、`RuntimeTagInfo`）均降级为跨模块规范身份键比较（[`reflect-identity`](../../semantic/10-reflection.md#reflect-identity)）。
   - 按 [`op-builtin-eq-string`](../../semantic/05-expressions-and-flow.md#op-builtin-eq-string) 将左侧定位与取值分为两步。用地点或临时宿主承接左侧，右侧更新同一绑定时检查最终载入的位置，短路路径不生成后续元素的提前读取。
   - `type` 的 `==` / `!=` 在两侧已知且能保留求值效果时折叠为 `bool`。否则保留 [`HirBinaryArithExpr`](../hir/nodes.md#arch-hir-exprs)（`Eq` / `Ne`），交给[解释器](comptime.md#arch-sema-callable)按帧求值。两条路径均按 [`ffi-type-key`](../../semantic/09-layout-and-ffi.md#ffi-type-key) 比较规范身份。
   - 按 [`type-builtin-compound`](../../semantic/02-types-and-conversions.md#type-builtin-compound) 检查指针原语的操作数和结果。`ptrAddr` 与单槽 `addr` 降为 `PtrToAddr`，`ptrData` 降为保留读写权限的 `ExtractPtrData`，均保留输入的原始指针类型供[发射端](../codegen/emit.md#arch-codegen-functions)区分表示。单槽 `fromAddr`、`add` 分别使用 `AddrToPtr`、`HirIntrinsicKind::PtrAdd`。`byteOffset`/`alignUp` 归属 `std.core` 指针扩展（遵循 `--no-core` 隔离）。
   - 对[集合私有入口](../../semantic/03-memory-and-ownership.md#mem-buffer-take)按[标准库绑定](session.md#arch-sema-core-items)核验入口和调用者的定义模块。在函数取值、地址转换及调用检查共用的声明解析处拦截间接使用。按分配点登记元素类型、容量和所有者，跟踪完整切片在局部或私有拥有字段上的转交。跨方法用该字段各初始化、替换、转移及释放路径共同证明持有条件。缩短、改型、暴露可重绑别名或汇合后不能保证该条件时，与入口逸出一样报 [`INK-S0827`](diagnostics.md#所有权构造与流分析-ink-s0800)，拒绝生成 [`TakeBufferElement`](../hir/nodes.md#arch-hir-exprs)。普通视图本身不能充当证明。
   - 字符串 `+`/`+=` 校验右侧为 `string`；`lhs in rhs` / `lhs !in rhs`（[`op-contains`](../../semantic/05-expressions-and-flow.md#op-contains)）通过 [`HirStmtExpr`](../hir/nodes.md#arch-hir-exprs) 严格先求值 `lhs`（按所选 `__contains__` 形参模式落入有序临时槽或直接以 `HirBindRefExpr` 借用 `#[noncopyable, nonmovable]` 左值），再求值接收者 `rhs` 并调用 `rhs.__contains__(lhs)`，严格保持 [`basic-exec-order`](../../semantic/01-basic-concepts.md#basic-exec-order)。其余运算符按 [`op-protocol-table`](../../semantic/05-expressions-and-flow.md#op-protocol-table) 降为方法调用。
   - 依据 [`mem-raii-assign`](../../semantic/03-memory-and-ownership.md#mem-raii-assign) 顺序生成目标定位、右侧求值和更新。内置下标在定位处生成 [`HirArrayOrSliceIndexExpr`](../hir/nodes.md#arch-hir-exprs)，保留地址供写回。
   - 对[自定义下标的普通赋值](../../semantic/05-expressions-and-flow.md#op-index-protocol)，在类型检查时复用 [`OverloadResolver`](#arch-sema-overload) 探测各路径。对可写引用检查所指类型的[更新计划](types.md#arch-sema-nominal-hierarchy)，对写入方法按形参映射检查值和下标。复用实参的独立定型结果，分别传入路径所需的期望类型。路径选定后提交[胜出候选的暂存项](diagnostics.md#arch-sema-candidate-effects)，保留两条路径的[读依赖](query.md#arch-sema-query-dependencies)。无匹配报 [`INK-S0730`](diagnostics.md#表达式转换调用与控制流-ink-s0700)，歧义报 [`INK-S0731`](diagnostics.md#表达式转换调用与控制流-ink-s0700) 并标明相关方法。仅为选中路径生成 HIR。
     - 可写引用路径把 `__getitem__` 的 [`HirCallExpr`](../hir/nodes.md#arch-hir-exprs) 降为目标地点。后续投影、运算和写回共用该次定位得到的地址。保留原接收者的基槽依赖，供[流分析](flow.md#arch-sema-move-drop)核验右侧移出冲突。保存地点不创建被引用值的副本或清理责任。
     - 写入方法路径生成 `__setitem__` 的 `HirCallExpr`。按[调用实参映射](../hir/nodes.md#arch-hir-exprs)组织 `OrderedEvalArgs`，下标实参排在右侧表达式之前，`ParamToEvalOrderMap[0]` 指向右侧表达式。例如 `c[row(), col()] = f()` 的求值表为 `[row(), col(), f()]`，固定形参映射为 `[2, 0, 1]`。
   - [复合赋值](../../semantic/05-expressions-and-flow.md#op-compound-assign)在已定位的原地点或读出的临时槽上降低。下标需要写回时，向[读取决议](#arch-sema-overload)请求 `KeepSourceArgs`，将返回的 `SourceArgs` 按键的位置填入写入调用的 `FixedArgs`，首项另用运算结果槽绑定。原地协议生成 `HirCallExpr`，不追加对该地点的赋值。需要赋值节点时设置 `HirAssignStmt::IsCompoundAssign`。须读出再写回的下标用 `HirStmtExpr` 按序暂存接收者、插入一次 `SourceInits`、暂存右侧，再生成读取、运算和写入调用。检查键的复用性，保留各槽的借用或移出状态，按[实际初始化顺序登记清理](#arch-sema-hir-hooks)。
   - 对照 [`Cell` 的复合赋值反例](../../semantic/05-expressions-and-flow.md#op-compound-assign)检查 `FixedArgs` 中的整数类型。再测 `array[i32, 2]` 左值键，读形参为 `slice[i32]`，写形参为 `&const array[i32, 2]`。确认读取转换单独生成视图，写入仍绑定原数组且键表达式只执行一次。
   - 回归检查在解释执行与运行期逐项核对 [`Selector` 示例](../../semantic/05-expressions-and-flow.md#op-index-protocol)的结果，记录接收者、下标、右侧和方法的调用顺序与次数。另测 `Entry` 的双路径歧义、右侧移出基址、键被重复消费，以及临时接收者与键直到最后一次使用仍有效并按所属边界清理。
   - 逻辑短路与判空链（[`op-nullable-ops`](../../semantic/05-expressions-and-flow.md#op-nullable-ops)、[`op-optional-chain`](../../semantic/05-expressions-and-flow.md#op-optional-chain)）：先完成 `orelse` 两侧的定型与转换检查。剥去分组括号后，若左侧是孤立 `nullptr`，只降低通过定型检查的右侧，以结果类型保留转换并生成右值，不生成成功边，按 [`flow-noreturn`](../../semantic/05-expressions-and-flow.md#flow-noreturn) 传递发散性。其余情况不根据运行期指针的推测值裁剪分支，将接收者存入 `StmtTemporary` 槽，脱糖为 `HirIfStmt` / `HirConditionalExpr` / `HirShortCircuitLogicalExpr` 短路链；按[临时对象的清理条件](../hir/nodes.md#临时对象的清理条件)登记条件分支与短路右操作数内的临时对象。末步为非指针非 `void` 值而未接 `orelse` 报 [`INK-S0742`](diagnostics.md#表达式转换调用与控制流-ink-s0700)。
2. **集合字面量与范围（`ProtocolDesugarer::desugarCollectionLiteral` / `desugarRangeExpr`）**：
   - 范围 `a..b` 等 6 种形式脱糖为 `WellKnownItemKind::RangeType`–`RangeFullType` 构造（含 `x in (0..10)` 与 `x !in (0..10)` 剥括号下推端点类型）。
   - 集合字面量先按 [`op-collection-literal`](../../semantic/05-expressions-and-flow.md#op-collection-literal) 确定构造目标。若[独立定型探测](#arch-sema-overload)因缺少上下文而失败，允许候选传入期望类型重查。最终缺少字典目标或展开不能推导数组时分别报 [`INK-S0745`、`INK-S0746`](diagnostics.md#表达式转换调用与控制流-ink-s0700)，长度或容量溢出报 `INK-S0747`，纯展开协议歧义报 `INK-S0748`。列表与字典协议统一生成 [`HirStmtExpr`](../hir/nodes.md#arch-hir-exprs)。将构造器槽的清理登记到 `Block->Scope`，在 `Block` 内初始化该槽并逐项插入，用 `ResultExpr` 承载 `finish` 调用并转发外围目的地。源表达式的临时槽仍按[清理挂钩](#arch-sema-hir-hooks)登记到各自的清理边界。对 `[v; N]` 先按元素期望类型确定唯一来源，再按[重复序列的 HIR 表示](../hir/nodes.md#重复序列的来源与目标槽)分别生成内置数组构造或列表协议调用。
   - 对按下标展开的定长数组，保存一次源定位或临时槽，保留原地点分类。逐项将 [`HirArrayOrSliceIndexExpr`](../hir/nodes.md#arch-hir-exprs) 对应的投影交给元素初始化或实参绑定。对实际移出的路径生成 `HirMoveSlotExpr` 并计入宿主的[清理排除路径](#arch-sema-hir-hooks)。其他容器展开生成 `for-in`。
   - 回归检查覆盖[定长数组展开示例](../../semantic/05-expressions-and-flow.md#op-collection-literal)中的不可拷贝函数值、零长源的求值次数和清理。另用带拷贝计数的可移动元素，按值推入同类型形参时，持久左值每项拷贝一次，拥有右值不拷贝。直接只读绑定不拷贝。展开临时结构体的数组字段时，核对其他字段仍各清理一次，已移出的元素不重复清理。
   - [容器展开](../../semantic/05-expressions-and-flow.md#op-collection-literal)产生的迭代项按分量保留拥有或引用来源，再交给实参绑定生成隐式移出或拷贝。对照引用键、只可拷贝项和可移动拥有值，核对 `MoveSlot` 数目。
3. **普通 `for-in` 迭代（`ProtocolDesugarer::desugarForInStmt`）**。带 [`await` 的循环](#arch-sema-generators)另行处理。
   - 按绑定形式（值/`&const`/`&`）选择 `__iter__` / `__iter_ref__` / `__iter_mut__`；将源临时对象提升至循环外围 `CleanupScopeId`；循环体展开为 `while` + `__next__()` 判定 + `optional.take()`（可移动）或 `optional.value()` 拷贝（不可移动）或零拷贝 `&const`/`&` 指针解引用，并在进入循环体前显式销毁 `__next__()` 返回的临时 `optional` 槽。
   - 对 [`iter-for-in`](../../semantic/05-expressions-and-flow.md#iter-for-in) 要求保留宿主的转换，将取值目的地设为当轮拥有槽，与 `optional` 临时槽分开。绑定的清理晚登记，回边与跳出边使用相同的作用域前缀。
4. **闭包检查与推导（`TypeChecker::checkLambdaExpr`）**：
   - 在外层作用域与外层 `LintScopeStack` 下求值 `CaptureList`。按 [`closure-type-anon`](../../semantic/04-calls-and-lifecycle.md#closure-type-anon)、[`closure-capture-value`](../../semantic/04-calls-and-lifecycle.md#closure-capture-value) 和 [`closure-capture-ref`](../../semantic/04-calls-and-lifecycle.md#closure-capture-ref) 校验并构造 [`HirMakeClosureExpr::CaptureInits`](../hir/nodes.md#arch-hir-exprs)，非法捕获报 [`INK-S0750`](diagnostics.md#表达式转换调用与控制流-ink-s0700)。只读引用捕获指向[展开期持久槽](comptime.md#arch-sema-persistent-slots)时，用 `OuterComptimeVarKey` 定位借用目标，生成 `HirBindRefExpr`，不调用 `readPersistentComptimeVarSnapshot`。
   - 经 `TypeTable::internClosure(..., IsComptimeLambda)` 驻留唯一匿名闭包 `TypeId` 并完整计算其全局 `TypeFlags`（`IsComptimeOnly` / `IsNonMovable` / `HasInteriorMutability` / `HasTrivialDrop`，拷贝及两种更新能力按模块经 `ProtocolQueryCache` 查询[匿名闭包](../../semantic/04-calls-and-lifecycle.md#closure-type-anon)规则，不能以捕获字段逐项可赋值代替环境更新判定）。
   - 实现 4 种省略形参类型推导路径、IIFE 零装箱直接调用、`#[noreturn]` Lambda 与期望返回 `E == void` 规则及省略返回类型的多 `return` 统一（推导失败报 [`INK-S0753`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）。
5. **直接借用的悬垂检测**（[`escape-lifetime`](../../semantic/03-memory-and-ownership.md#escape-lifetime)）
   - 切片声明、赋值及切片或引用返回共用同一检查。结果定型后、临时槽转交或清理前，复用[借用来源](flow.md#arch-sema-flow-lifetimes)的根槽和内联投影表示，比对实际清理边界。对切片另保留元素存储来源和静态长度或范围。三种用途都递归进入[条件表达式](#arch-sema-typecheck)的每条结果入边，分别记录来源、切片范围与位置，利用 `CheckedExprResult::IsDivergent` 排除发散边。沿各入边检查合流后的投影与转换，避免合并时丢失仅在一支可知的非空长度。赋值处在区分首次初始化和更新前完成检查。确定直接悬垂时，在保存或返回点报 [`INK-S0850`](diagnostics.md#所有权构造与流分析-ink-s0800)，附来源声明或临时对象位置。

#### arch-sema-member-migration

**成员访问的工具支持与迁移检查**

补全使用[访问符选定的接收者](#arch-sema-desugar)，重命名按解析后的声明身份定位。[迁移工具](../toolchain/quality/lint.md#arch-quality-member-migration)按原文件和 [`OperatorSpan`](../frontend/parser.md#arch-frontend-ast-gaps) 汇总[旧版绑定](#arch-sema-migration-input)，同一手写位置只提出一次编辑。旧 `.` 在各已检查实例上都经过隐式解引用时，才试改为 `->`。直接绑定指针成员的 `.` 保留原样。实例间的要求冲突时只提示。

试改时在 [`SemaDriver::services().Checker`](driver.md#arch-sema-driver) 上设置本次检查的 `MemberBindingObserver`，按 [`op-deref`](../../semantic/05-expressions-and-flow.md#op-deref) 和 [`op-optional-chain`](../../semantic/05-expressions-and-flow.md#op-optional-chain) 重新决议。观察器只接收[最终提交](driver.md#arch-sema-candidate-commit)的绑定，在回调期间复制所需信息。将改后位置按编辑前后的字节差映回原文件，逐段核对受影响访问链各实例的接收者、实际解引用步骤、目标、分派和实参绑定。允许旧的隐式步骤由新访问符显式表达。实例缺失、新增或任一段无法确认等价时，整条访问链只提示。判空链换目标时由用户选择，例如旧 `p?.add(1)` 若要保留指针步进，可将接收者求值一次，显式判空再调用 `p.add(1)`。

##### arch-sema-migration-input

**旧版绑定快照与跨版本对应** `[DONE]`

用固定版本的旧分析器在外部检查原始输入，导出版本化 UTF-8 JSON 快照。版本 1 按以下内容交接。导出者从实际决议结果取值，不能用新版语法树猜测旧绑定。

| 数据 | 用于复核的内容 |
| --- | --- |
| `Header` | 格式版本、旧工具构建标识与语义版本、规范包名。分别记录源码、依赖闭包和生效配置的摘要，覆盖包内相对路径与文件内容、依赖身份与输入、目标、特性、预处理配置和编译期读取的外部输入 |
| `Sites` | 原包、规范模块、包内相对路径、访问符及其 UTF-8 字节区间、访问链与段序、展开来源、解析后的成员名。每处列出实际检查的宿主实例及检查是否完整 |
| `Bindings` | 按访问位置和宿主实例记录原始与最终接收者的类型、地点类别、读写权限，按序记录原生解引用或协议调用及其目标。保存目标声明、重载签名、分派方式、源码实参与形参的对应、规范泛型实参和转发模式 |

三份输入摘要由两端复用同一版本的采集器计算。以包名和包内路径标识文件，保留有序配置的先后关系，对无序项按键排序，按[长度定界编码](../inkmeta/format.md#arch-inkmeta-wire)写入名称和值，取 SHA-256 的小写十六进制文本。源码依赖比较原始输入，避免把两次分析各自产生的构建代当作跨版本身份。

导入器按旧工具、语义和格式版本选择适配器。对照定义包、模块、宿主链、声明引入位置与展开来源、种类和名称唯一定位声明，再对照签名与各层实例。类型按结构和所引用声明对应，内建项按语言项及签名对应。仅比较名称、会话 ID 或不同版本的键都无法证明等价。旧记录不作为 [`.inkmeta` 输入](../inkmeta/schema.md#arch-inkmeta-reuse)挂载。不支持的版本、缺失或不完整的记录、输入摘要不匹配、无法唯一对应的声明均只提供人工提示。

---

### arch-sema-hir-hooks

**Sema 到 HIR 降低边界、清理挂钩与调用/存储契约** `[DONE]`

`TypeChecker` 产出 `HirFuncBody` 时遵循以下与 [`FlowAnalyzer`](flow.md#arch-sema-flow)、[`ComptimeEvaluator`](comptime.md#arch-sema-comptime) 及 [`GlobalDataEmitter` / `FunctionEmitter`](../codegen/emit.md#arch-codegen-functions) 约定的 HIR 降低挂钩：

- **清理链统一与语句临时挂载**。根据[实例物理签名](../hir/types.md#arch-hir-types)将拥有型形参与按值 `self` 登记在 `ParamCleanupScope`（`RootBlock->Scope` 的父作用域）。拥有型局部绑定、`StmtTemporary`（挂载到 `StmtTemporaryCleanup`，保留 `PartialMoveExclusions`）、`ScopeTemporary`（延寿临时、循环源、`switch` 判别临时）与 `defer` 登记在对应作用域。清理顺序见 [HIR 清理链](../hir/nodes.md#arch-hir-stmts)，入口和赋值标志见[流分析](flow.md#arch-sema-move-drop)。类析构沿用[名义类型合成入口](types.md#arch-sema-nominal-hierarchy)的回滚计划。地点表达式绑定至 `&T`/`&const T` 统一经 [`HirBindRefExpr`](../hir/nodes.md#arch-hir-exprs) 显式转换类型。为编译期表达式、`ComptimeBlockDecl` 或 `ComptimeBlockStmt` 构造的合成 `HirFuncBody`（`OwningBody`）同样在封口前运行 [`FlowAnalyzer`](flow.md#arch-sema-flow)，保证编译期求值与运行期享受一致的流校验与 `DropFlag` 标注。
- **显式移出**。识别 [`MoveSpecialForm`](session.md#arch-sema-core-items) 后，保留操作数的原始地点和投影路径，按 [`mem-raii-move`](../../semantic/03-memory-and-ownership.md#mem-raii-move) 检查类型和目标资格，再选择 [HIR 表达式](../hir/nodes.md#arch-hir-exprs)。类型不可移动报 [`INK-S0810`](diagnostics.md#所有权构造与流分析-ink-s0800)，不允许移出的地点报 [`INK-S0811`](diagnostics.md#所有权构造与流分析-ink-s0800)，未对齐限制沿用 [`INK-S0446`](diagnostics.md#类型布局与-ffi-ink-s0400)。
  - 手动移出复用取可变地址时的地点检查，不先读取或物化副本。以可写局部数组 `a` 和按值返回同型数组的 `makeArray()` 对照 `move(a[i])` 与 `move(makeArray()[i])`，核对前者生成 `MovePlace`、后者生成带路径的 `MoveSlot`。另测只读切片、返回引用的重载下标和非终类指针解引用，核对诊断位置。移出后的状态更新见[流分析](flow.md#arch-sema-move-drop)。
- **赋值与清理**。按 [`mem-raii-assign`](../../semantic/03-memory-and-ownership.md#mem-raii-assign) 把目标定位和右侧求值各保留一份，记录最外层隐式转换前的 `OriginalSourceType` 和 `OriginalSourceCategory`。以 `Undetermined` 建立 [`HirAssignStmt`](../hir/nodes.md#arch-hir-stmts)，[联合体字段](../../semantic/03-memory-and-ownership.md#mem-union-pod)与其他字段共用投影。只在直接定位字段槽的 `new` 中给取址节点和 `HirPlacementNewExpr` 标记 `IsDirectUnionFieldAddr`，保留字段索引供[解释器](comptime.md#arch-sema-comptime)使用。隐式派生类按值上转保留原对象及其完整寿命，将切片选择交给[流分析](flow.md#arch-sema-move-drop)。临时宿主的投影先按[部分移出规则](../../semantic/03-memory-and-ownership.md#mem-raii-move)取得独立右值，若须拷贝则构造副本，不传原字段的可写借用。为可能借用右值的更新预留独立临时槽和清理位置，封口前由[流分析](flow.md#arch-sema-move-drop)补全所有模式，包括写入点没有正常入边的 `Unreachable`。
- **解构赋值**。按 [`place-category`](../../semantic/03-memory-and-ownership.md#place-category) 在 HIR 中分开生成目标定位、来源暂存及写回。将目标定位放到右侧求值前的有序前缀中。整个绑定保存槽身份，投影保留基址和路径，下标按[所选协议](#arch-sema-desugar)保存返回的可写地点或待调用的接收者和实参。写回不得重放定位表达式。
  - 生成[值叶快照](../../semantic/03-memory-and-ownership.md#place-category)时保留来源原始类型和地点分类，分别记录快照的取得操作、清理和写回的赋值操作。对引用分量保留地点到写回时再读。仅在流分析已证明首次初始化且提前落位不可观察时转发目的地。用交换两叶、只支持赋值的左值、定位带副作用和中途发散核对各阶段的执行及清理顺序。
- [函数值调用](../../semantic/04-calls-and-lifecycle.md#closure-fn-value)按双槽和单槽分别建立 HIR。用最后一个实参改写被调槽，验证双槽的入口和环境在实参就绪后一起读取，单槽保留先前取得的入口。另按[匿名闭包](../../semantic/04-calls-and-lifecycle.md#closure-type-anon)构造整值更新计划，覆盖含引用捕获、自赋和不可拷贝环境。
- 在[转发展开](../../semantic/04-calls-and-lifecycle.md#call-param-forward)后、消去纯右值的 `move` 之前识别[显式移动调用](../../semantic/11-coroutines-and-async.md#async-closure-env)，用于选择直接调用的环境初始化或设置[双槽调用标记](../hir/nodes.md#arch-hir-exprs)。检查 `(move(f))()`、`move(makeFunc())()`、临时闭包直接调用和返回闭包的普通函数调用，不能仅凭结果的 `Rvalue` 分类判断。
- **调用桩与双槽 `func`**。Ink ABI 的静态方法、局部函数和无捕获闭包沿用[普通函数的入口约定](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)。HIR 通过 `HirCallDispatchKind`（`DirectStatic`、`ClassVirtualSlot`、`InterfaceVirtualSlot`、`IndirectTwoSlotFunc`、`IndirectSingleSlotFuncPtr`、`CompilerIntrinsic`）与 `HirCastKind::FuncPtrToFuncValue` / `EraseClosureToFuncValue` 表达擦除与分派，具体符号修饰见 [`SymbolMangler`](types.md#arch-sema-mangler)，AOT 分派表与调用桩发射见 [`arch-codegen-abi`](../codegen/abi.md#arch-codegen-abi) 与 [`arch-codegen-functions`](../codegen/emit.md#arch-codegen-functions)。
- **多态与未对齐访存**。`delete` 降低为 [`HirExprKind::HeapDelete`](../codegen/emit.md#堆对象删除)，`place.__deinit__()` 降低为 `HirExprKind::ExplicitDeinit`。`HirExpr::IsUnalignedPacked` 记录 [`layout-packed`](../../semantic/09-layout-and-ffi.md#layout-packed) 对本次访问的判定。检查内联投影时用所得槽类型的 `Layout.ByteAlign`，不能把宿主的标记直接复制给子字段，也不能用字段在宿主中的有效对齐代替类型要求。
- **语义告警与内部不变量护栏**：
  - 引用或决议到标有 `#[deprecated]` 的声明时，经 `LintScopeStack` 发射 [`INK-S9007`](diagnostics.md#语义告警与-lint-表-ink-s9000)；
  - [丢弃指针运算结果](../../semantic/05-expressions-and-flow.md#op-deref)的检查使用最终选中的内置操作或标准扩展声明身份，排除用户同名方法与显式忽略，按 `LintScopeStack` 发射 [`INK-S9016`](diagnostics.md#语义告警与-lint-表-ink-s9000)。对 `.` 的替换建议只定位 `OperatorSpan`，不改变原决议和求值。
  - 在保留原循环结构的检查点，按[并发模块声明身份](session.md#arch-sema-task-items)和胜出签名定位 `expected` 的实参。结合循环回边上的写入与借用检查 [`basic-cas-retry`](../../semantic/01-basic-concepts.md#basic-cas-retry)，在循环条件处报 [`INK-S9023`](diagnostics.md#语义告警与-lint-表-ink-s9000)。
  - 运行期表达式具备编译期已知常量操作数时，分别检测整型回绕溢出（[`INK-S9008`](diagnostics.md#语义告警与-lint-表-ink-s9000)）、非负移位量达到或超过位宽（[`INK-S9009`](diagnostics.md#语义告警与-lint-表-ink-s9000)）、浮点常量除零（[`INK-S9010`](diagnostics.md#语义告警与-lint-表-ink-s9000)）与定长数组常量下标越界（[`INK-S9011`](diagnostics.md#语义告警与-lint-表-ink-s9000)）；
  - 若未代入模板参数、未定型数字或未展开节点意外泄漏至具体 HIR 构建终点，发射 ICE [`INK-S9902`](diagnostics.md#ice-诊断码表)；若 `TypeTable`/`LayoutTable` 查得非法 `TypeId` 或封口时[需要目标布局](types.md#arch-sema-layout-ffi)的具体类型仍缺失布局，发射 ICE [`INK-S9903`](diagnostics.md#ice-诊断码表)。
- **静态物化与运行期动态全局初值**：对[全局初始化分类](query.md#arch-sema-global-init)中的本地定义，静态项经 `GlobalInitValue` + `ValueMaterializer` 生成的常量保留符号重定位（`StaticGlobal`、`FunctionSym`、静态字符串、`TypeDesc`、`RuntimeTypeInfoVal`），供 AOT 生成 LLVM `ConstantExpr`。动态项复用 `TypeChecker::checkAndLowerGlobalInit` 已生成的初值体，登记为归属 `SynthLifecycleTag::DynamicGlobalInit` 的 `HirFuncBody`（将目标全局槽作为初始化落位目标并经 `FlowAnalyzer` 封口），供后端在三阶段启动序第 2 阶段执行并按需注册逆序退出析构。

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
            bool InAsyncBody = false;
            bool InGeneratorBody = false;
            bool InDeferBody = false;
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
            std::optional<PendingExpansionWait> Wait;
            // 若表达式为纯未定型数字，记录其精确编译期求值载荷供延迟定型。
            std::optional<hir::ConstValId> UntypedConstVal;
    };

    enum class ConversionRank : std::uint8_t
    {
        Rank1a,
        Rank1b,
        Rank1c,
        Rank2,
        Rank3a,
        Rank3b,
        Retyped1a,
        Retyped1b,
        Retyped1c,
        Retyped2,
        Retyped3a,
        Retyped3b,
        Rank5,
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
            std::expected<hir::ConstValId, core::Diagnostic> narrowUntypedToConcrete(hir::ConstValId UntypedVal, std::optional<hir::TypeId> ExplicitTarget, core::SourceId Source, core::SourceRange Span);
            hir::TypeId defaultConcreteTypeFor(hir::TypeId UntypedType) const noexcept;

        private:
            SemaSession& Session;
    };

    class ConversionChecker final
    {
        public:
            ConversionChecker(SemaSession& Session, const SemaServices& Services);

            ExpansionResult<ConversionPlan> checkImplicitConversion(const CheckedExprResult& SourceExpr, hir::TypeId TargetType, bool IsForwardParam, bool IsBareNullptrOrUntyped, core::SourceId Source, core::SourceRange Span);
            ExpansionResult<const hir::HirExpr*> applyConversion(const CheckedExprResult& SourceExpr, const ConversionPlan& Plan, hir::HirBuilder& Builder);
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
            std::vector<const hir::HirStmt*> SourceInits; // 与 SourceArgs 见 arch-sema-overload
            std::vector<CheckedExprResult> SourceArgs;
            std::vector<const hir::HirExpr*> OrderedEvalArgs;
            std::vector<std::uint32_t> ParamToEvalOrderMap;
            std::vector<std::uint32_t> VariadicEvalIndices;
            hir::TypeId ResultType;
            hir::PlaceCategory ResultCategory = hir::PlaceCategory::Rvalue;
            bool IsDivergent = false;
    };

    struct CallArgumentBinding
    {
            std::uint32_t SourceArgument;
            std::uint32_t Parameter;
    };

    class CallBindingObserver
    {
        public:
            virtual ~CallBindingObserver() = default;
            virtual void onCandidate(std::uint32_t Ordinal, hir::DefId Decl, const SemSignatureDetail& Signature, std::span<const CallArgumentBinding> Bindings, std::optional<std::uint32_t> NextParameter) = 0;
            virtual void onSelection(std::uint32_t Ordinal) = 0;
    };

    class MemberBindingObserver
    {
        public:
            virtual ~MemberBindingObserver() = default;
            virtual void onCommittedAccess(const SemaSession& Session, core::SourceId Source, const frontend::ast::MemberAccessExpr& Access, core::Name ResolvedName, const hir::MonomorphKey* HostInstance, const CheckedExprResult& Base, const CheckedExprResult& Receiver, std::optional<hir::DefId> TargetDef, const ResolvedCallTarget* Call, std::optional<hir::HirIntrinsicKind> Intrinsic) = 0;
    };

    enum class MethodLookupForm : std::uint8_t
    {
        Instance,
        TypeQualified,
        Super,
        Protocol,
    };

    struct MethodLookup
    {
            core::Name ResolvedName;
            MethodLookupForm Form;
            hir::TypeId StaticStart;
            ModuleId QueryingModule;
            std::optional<ModuleId> TemplateDefModule;
    };

    class OverloadResolver final
    {
        public:
            OverloadResolver(SemaSession& Session, const SemaServices& Services);

            OperationCheck<ResolvedCallTarget> resolveFunctionOrMethodCall(std::span<const hir::DefId> PrimaryCandidates, std::optional<MethodLookup> Lookup, std::optional<CheckedExprResult> ReceiverExpr, bool HasExplicitGenericArgs, std::span<const frontend::ast::GenericArg> ExplicitGenericArgs, std::span<const frontend::ast::Argument> RawArgs, ScopeId CallScope, EvalStageKind Stage, core::SourceId Source, core::SourceRange Span, hir::HirBuilder& Builder, CallBindingObserver* Observer = nullptr, std::span<const std::optional<CheckedExprResult>> FixedArgs = {}, bool KeepSourceArgs = false);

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
            CheckedExprResult lowerMemberReceiver(const frontend::ast::MemberAccessExpr& Expr, const CheckedExprResult& Base, ScopeId Scope, EvalStageKind Stage, hir::HirBuilder& Builder);
            CheckedExprResult desugarCollectionLiteral(const frontend::ast::Expr& Expr, std::optional<hir::TypeId> ExpectedType, ScopeId Scope, hir::HirBuilder& Builder);
            CheckedExprResult desugarRangeExpr(const frontend::ast::RangeExpr& Expr, std::optional<hir::TypeId> ExpectedType, ScopeId Scope, hir::HirBuilder& Builder);
            CheckedExprResult desugarOptionalChain(const frontend::ast::Expr& ChainRoot, std::optional<hir::TypeId> ExpectedType, ScopeId Scope, hir::HirBuilder& Builder);
            const hir::HirStmt* desugarForAwaitStmt(const frontend::ast::ForStmt& Loop, core::Name OptionalLabel, ScopeId OuterScope, hir::CleanupScopeId ParentCleanup, hir::HirBuilder& Builder);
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
            void setMemberBindingObserver(MemberBindingObserver* Observer) noexcept;
            const ExprCheckContext& currentContext() const noexcept;

            const hir::HirFuncBody* checkAndLowerFunctionBody(hir::DefId FuncDef, const frontend::ast::BlockStmt* BodyAst, const hir::MonomorphKey* ActiveSubst, ModuleId RequestorModule);
            // 用运行期根帧完成本地运行期初值的一次定型与流检查，分类和落地共享结果。
            const hir::HirFuncBody* checkAndLowerGlobalInit(hir::DefId GlobalDef, const frontend::ast::Expr* InitAst, hir::TypeId ExpectedType, const hir::MonomorphKey* HostInstance, ModuleId RequestorModule);
            CheckedExprResult checkExpr(const frontend::ast::Expr* ExprAst, std::optional<hir::TypeId> ExpectedType, ScopeId Scope, EvalStageKind Stage, hir::HirBuilder& Builder);
            CheckedExprResult checkTypeofOperand(const frontend::ast::Expr* ExprAst, ScopeId Scope, EvalStageKind OuterStage);
            ExpansionResult<hir::TypeId> unifyBranchTypes(std::span<const CheckedExprResult> Branches, core::SourceId Source, core::SourceRange Span);

            UntypedNumericEvaluator& untypedNumeric() noexcept;
            ConversionChecker& conversions() noexcept;
            OverloadResolver& overloads() noexcept;
            ProtocolDesugarer& desugarer() noexcept;

        private:
            bool appendExpandedStmts(const frontend::ast::Stmt* StmtAst, ScopeId Scope, hir::CleanupScopeId CleanupScope, hir::HirBuilder& Builder, std::vector<const hir::HirStmt*>& OutStmts);
            const hir::HirStmt* checkAssignStmt(const frontend::ast::AssignStmt& Ast, ScopeId Scope, hir::CleanupScopeId CleanupScope, hir::HirBuilder& Builder);
            CheckedExprResult checkLambdaExpr(const frontend::ast::LambdaExpr& Ast, std::optional<hir::TypeId> ExpectedType, ScopeId Scope, hir::HirBuilder& Builder);
            CheckedExprResult checkAwaitExpr(const frontend::ast::AwaitExpr& Ast, ScopeId Scope, hir::HirBuilder& Builder);
            const hir::HirStmt* checkYieldStmt(const frontend::ast::YieldStmt& Ast, ScopeId Scope, hir::HirBuilder& Builder);

            SemaSession& Session;
            const SemaServices& Services;
            UntypedNumericEvaluator NumericEval;
            ConversionChecker Conversions;
            OverloadResolver Overloads;
            ProtocolDesugarer Desugarer;
            SwitchChecker Switches;
            std::deque<ExprCheckContext> Contexts;
            LabelScopeStack Labels;
            MemberBindingObserver* MemberObserver = nullptr;
    };
} // namespace ink::sema
```
