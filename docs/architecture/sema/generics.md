# `ink::sema::generics` 两阶段模板检查、推导、参数包与单态化

- **源码路径**：`src/include/ink/sema/generics/`（`template_skeleton.h`、`template_phase1.h`、`generic_deducer.h`、`pack_expander.h`、`where_evaluator.h`、`template_instantiator.h`）、`src/lib/sema/generics/`
- **关联规范**：[`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase)、[`gen-dependent-lookup`](../../semantic/07-generics.md#gen-dependent-lookup)、[`gen-deduction`](../../semantic/07-generics.md#gen-deduction)、[`gen-packs-and-value-params`](../../semantic/07-generics.md#gen-packs-and-value-params)、[`call-param-forward`](../../semantic/04-calls-and-lifecycle.md#call-param-forward)、[`meta-instantiation-output`](../../semantic/08-comptime-and-metaprog.md#meta-instantiation-output)

---

### arch-sema-generics-phase1

**模板定义点第一阶段检查与三态名称绑定骨架** `[DONE]`

`TemplatePhase1Checker` 在 Phase 1 对带 `TemplateHeader` 的声明执行定义点静态检查。在[列表展开](expand.md#arch-sema-expand)确定本层模板形参后、登记重载和绑定本层实参前，固化不可变的 `TemplateSkeleton`（跨包发行时直接序列化为 `.inkmeta` 的 [`TemplateHeaderRecord` + `Phase1BindingTable` + `TemplateAstBody`](../inkmeta/schema.md#arch-inkmeta-template)）。

## 第一阶段检查清单（确定性顺序）

若内层模板头尚待外层展开，保留原语法和可确定的定义点绑定，暂不加入 `KnownDeductibleMembers`。外层实例展开该声明时复用下述检查，以该实例中新展开声明的 `DefId` 登记骨架，不覆盖其他实例的记录。

1. **模板头合法性**：
   - 拼接 `TemplateParam` 片段后列表非空（[`INK-S0601`](diagnostics.md#泛型与单态化-ink-s0600)）；模板参数名互异且不遮蔽外层模板参数（[`INK-S0215`](diagnostics.md#名称解析作用域与可见性-ink-s0200)）；至多一个参数包且位于末尾、无默认值（[`INK-S0602`](diagnostics.md#泛型与单态化-ink-s0600)）。
   - 按 [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase) 解析标注并将种类写入模板头骨架，重载登记、实参绑定和跨包恢复共用该分类。回归比较透明 `type` 别名与本层依赖标注在两个阶段的种类。
   - 对非依赖的值泛型参数类型，立即调用 `isValidValueGenericParamType` 校验结构相等白名单（[`INK-S0605`](diagnostics.md#泛型与单态化-ink-s0600)）；依赖前序模板参数的类型（如 `V: T`）留至实例化核验。
   - 按 [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase) 检查声明和闭包的形参表，嵌套在泛型宿主内时也复用此检查。拼接结果就绪后扫描一次，记录首个形参包的位置。重复形参包报 [`INK-S0603`](diagnostics.md#泛型与单态化-ink-s0600)，后续无法绑定的必选匿名形参报 `INK-S0608`。签名与 `FuncType` 另按 [`ffi-c-variadic`](../../semantic/09-layout-and-ffi.md#ffi-c-variadic) 检查与 C 变参混用，失败报 [`INK-S0463`](diagnostics.md#类型布局与-ffi-ink-s0400)。
   - 按 [`call-param-forward`](../../semantic/04-calls-and-lifecycle.md#call-param-forward) 检查 `forward` 形参名和声明宿主，定义点违规报 [`INK-S0604`](diagnostics.md#泛型与单态化-ink-s0600)。形参类型交给 [`TypeResolver`](types.md#arch-sema-type-resolve)。对泛型构造器检查每个无默认模板参数与模板参数包均可由调用实参推导（[`INK-S0606`](diagnostics.md#泛型与单态化-ink-s0600)）。
   - 对泛型 `struct`/`class`/`union`/`enum`/`extend` 内的 `static comptime const`，定义点即要求存在初始化器（[`INK-S0304`](diagnostics.md#展开属性装饰器与片段-ink-s0300)）。
2. **检查非依赖项**。
   - 将已解析的非依赖签名部分交给[公开签名校验](resolve.md#公开签名校验)。
   - `walkNonDependentBody` 按 [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase) 访问条件与约束中的非依赖项。静态检查不读取条件的布尔结果，不访问常量初值或值缓存来选择遍历路径。常量本身的校验与环诊断仍走 [`ComptimeConstEval`](query.md#arch-sema-query)。
   - 访问协程声明、`AwaitExpr`、`YieldStmt` 和 `ForStmt` 时复用[协程签名与等待检查](check.md#arch-sema-async)及[生成器检查](check.md#arch-sema-generators)。在定义点校验已确定的上下文与非依赖类型，推迟依赖项。具体实例只在[函数体检查](#arch-sema-generics-instantiate)时建立自己的挂起计划，候选试探不向调用方或模板骨架登记挂起点。
   - 跳过分支体和循环体时，按[模板发布范围](emission.md#arch-sema-template-reachability)保留无具体 HIR 或定义点绑定的代码所需的依赖。
3. **三态名称绑定记录（[`gen-dependent-lookup`](../../semantic/07-generics.md#gen-dependent-lookup)）**：
   - 对定义点需要检查的名称先判定[待展开项对查找的影响](resolve.md#arch-sema-pending-lookup)。尚在等待本 SCC 展开或导入重绑时，暂挂依赖该结果的检查，不缓存暂定候选或失败。待本阶段可确定的绑定稳定后，按[语法根与节点序号](#arch-sema-syntax-root)写入 `Phase1Binding`。
     - `ResolvedEntity`：定义点唯一绑定（含定义模块的 `private` 辅助符号）；实例化时直接复用，不受调用方同名符号干扰；
     - `CandidateSet`：定义点已找到同名重载集，重载决议需待实参类型代入；实例化时仅在该固定候选集内决议；
     - `DeferredLookup`：`WaitForInstantiation` 为真，即使本层已有命中也不保留暂定结果。保存 `{DeferredName, RefHygiene, LexicalScope, UseOrder}`，待实例化时映射到对应实例化展开作用域并按 `UseOrder` 重新查找。
   - 若非依赖名称不属上述任何情形且查找未命中，在定义点立即报 [`INK-S0201`](diagnostics.md#名称解析作用域与可见性-ink-s0200)。
   - 在导入与展开收束后记录 `VisibleExtensionsAtDef`（模板定义模块的可见扩展快照），保证实例化遵守定义点闭合原则。

### arch-sema-syntax-root

**第一阶段绑定的语法根** `[DONE]`

`Phase1BindingTable::Roots` 收录该声明需要保留的每份独立语法正文，包括没有定义点绑定的延迟正文。每份正文用会话内的 `SyntaxRootId` 区分。一个 `TemplateAstBody` 中的多个顶层节点共享一个编号空间。不同[定义点告警环境](diagnostics.md#arch-sema-lint-allow)的语法项分开登记。

1. 构建骨架时，按[正文的节点编号](../inkmeta/format.md#arch-inkmeta-wire)在各根内建立语法节点与局部序号的双向映射。以 `(SyntaxRoot, AstNodeOrdinal)` 作为绑定键，校验根归属和节点种类。不能用模板内的裸序号或跨根共享的 AST 地址查找。
2. 跨包映射由[模板记录](../inkmeta/schema.md#arch-inkmeta-template)定义。实例化按所用正文取得根及[定义点快照](diagnostics.md#arch-sema-lint-allow)，同一原始节点在不同正文中的绑定互不覆盖。
3. 回归覆盖两个独立默认实参正文的 0 号节点分别绑定不同的定义模块私有声明。调用方另有同名声明时，本包实例化与跨包首次实例化均使用各自的原绑定。

```cpp
namespace ink::sema
{
    enum class Phase1BindingKind : std::uint8_t
    {
        ResolvedEntity,
        CandidateSet,
        DeferredLookup,
    };

    // Phase1Binding 与 Phase1BindingTable 归属纯数据记录头 sema/session/sema_records.h（见 session.md#arch-sema-session）。
    struct SyntaxRootId
    {
            std::uint32_t Index = 0;

            constexpr bool operator==(const SyntaxRootId& Other) const noexcept = default;
    };

    struct SyntaxRootRecord
    {
            SyntaxRootId Id;
            std::uint64_t InheritedAllowLintMask = 0;
            std::span<const std::uint32_t> RootOrdinals;
            std::uint32_t NodeCount = 0;
    };

    struct Phase1Binding
    {
            SyntaxRootId SyntaxRoot;
            std::uint32_t AstNodeOrdinal = 0;
            Phase1BindingKind Kind = Phase1BindingKind::ResolvedEntity;
            hir::DefId ResolvedDef;
            std::span<const hir::DefId> Candidates;
            core::Name DeferredName = core::NAME_None;
            HygieneId RefHygiene;
            ScopeId LexicalScope;
            std::uint32_t UseOrder = 0; // 供 DeferredLookup 在实例化展开作用域内精确定位顺序生效声明
    };

    struct TemplateParamDesc
    {
            core::Name Name = core::NAME_None;
            bool IsTypeParam = true;
            bool IsPack = false;
            bool HasDefault = false;
            hir::TypeId ResolvedValueParamType; // 依赖前序参数时为 Invalid，实例化时再解
            const frontend::ast::TypeNode* ValueParamTypeAst = nullptr;
            const frontend::ast::Expr* DefaultArgAst = nullptr;
            core::SourceRange Span;
    };

    struct TemplateSkeleton
    {
            hir::DefId TemplateDef;
            ModuleId OriginModule;
            ScopeId DefinitionScope;
            ScopeId TemplateParamScope;
            std::span<const TemplateParamDesc> Params;
            const frontend::ast::WhereClause* WhereAst = nullptr;
            const frontend::ast::Decl* ExpandedAstRoot = nullptr;
            // 由展开器按声明和实例保存的各个拼接段。
            const struct ExpandedSignatureSyntax* SignatureSyntax = nullptr;
            std::span<const frontend::ast::Decl* const> DefSiteAddedMembers;
            std::span<const struct ExpandedBaseItem> DefSiteAddedBases;
            Phase1BindingTable Phase1Bindings;
            std::span<const hir::DefId> VisibleExtensionsAtDef;
            // 供外层类型实参推导使用的定义点已知直接构造器/方法签名（不含未展开条件分支；deduceOuterTypeArgs 另合并可见 extend 与非依赖基类方法）。
            std::span<const hir::DefId> KnownDeductibleMembers;
    };

    class TemplatePhase1Checker final
    {
        public:
            TemplatePhase1Checker(SemaSession& Session, const SemaServices& Services);

            const TemplateSkeleton* checkTemplateDefinition(hir::DefId TemplateDef, const frontend::ast::Decl* AstDecl, ScopeId DefScope); // 固化并存入 SemaSession::TemplateSkeletons
            const TemplateSkeleton* findSkeleton(hir::DefId TemplateDef) const noexcept;
            static bool isValidValueGenericParamType(const SemaSession& Session, hir::TypeId Type);

        private:
            bool checkTemplateHeader(const frontend::ast::TemplateHeader& Header, ScopeId ParamScope, std::vector<TemplateParamDesc>& OutParams);
            void walkNonDependentBody(const frontend::ast::Decl* AstDecl, ScopeId BodyScope, SyntaxRootId SyntaxRoot, std::vector<Phase1Binding>& OutBindings);

            SemaSession& Session;
            const SemaServices& Services;
    };
} // namespace ink::sema
```

---

### arch-sema-generics-deduce

**五步泛型实参推导、参数包展开与 `where` 约束求值** `[DONE]`

`GenericDeducer`、`PackExpander` 与 `WhereEvaluator` 实现 [`gen-deduction`](../../semantic/07-generics.md#gen-deduction)、[`gen-packs-and-value-params`](../../semantic/07-generics.md#gen-packs-and-value-params) 与 [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase) 的 SFINAE / 硬错误二分。

## 五步实参绑定算法（`GenericDeducer`）

`deduceForCall`、`deduceForExpectedFuncType`、`deduceExplicitOnly` 与 `deduceOuterTypeArgs` 共用同一五步实参绑定引擎；给定模板 `Skeleton`、显式 `GenericArgs`（标明 `HasExplicitGenericArgs`，即使为空 `[]` 也为 `true`）、可选调用实参列表或期望 `FuncType`：

1. **步骤 1 — 绑定显式实参**：位置实参按序绑定，命名实参按名绑定（重复绑定或未知参数名按 SFINAE 淘汰或报 [`INK-S0610`](diagnostics.md#泛型与单态化-ink-s0600)）；尾部参数包仅接受位置实参，**只要至少一个显式位置实参落入包即锁定整包长度**（后续推导不再追加）。
2. **步骤 2 — 结构化推导未绑定参数**：
   - 使用调用实参的独立定型结果（[`call-overload-context`](../../semantic/04-calls-and-lifecycle.md#call-overload-context)）按刚性模式匹配形参类型（期望 `FuncType` 场景亦匹配返回类型）：
     - 仅允许三项调整：① 剥离顶层 `&`/`&const`/`forward`；② 放宽指针顶层只读限定（`*U` 匹配 `*const T`）；③ 指针/引用模式下沿基类链和接口表查找唯一 `Holder[...]` 实例（找到多个实例立即失败）。
     - 按 [`gen-deduction`](../../semantic/07-generics.md#gen-deduction) 透明展开依赖 `using`，保留形参身份，逐位置向同一绑定表追加约束。非推导位置单独留待核验。对照重排、重复且不一致、部分参数丢失和同层多包展开，避免整体丢弃别名或从被折叠的值猜测实参。
     - 孤立 `nullptr` 不提供推导信息，留至绑定完成后按 [`conv-nullptr`](../../semantic/02-types-and-conversions.md#conv-nullptr) 检查；多处推得同一 `T` 遇“唯一具体数值类型 + 同族未定型数字”按该具体类型定型并校验范围，全为同族未定型按默认类型定型，冲突则推导失败。
     - **需要上下文的 Lambda**。`deduceForCall(..., DeferContextualLambdaBody = true, ...)` 将阶段性代入结果和已知的期望签名交给[候选筛选](check.md#arch-sema-overload)。依赖 Lambda 体才能确定的项保留为待推导，步骤 3 至 5 中仅处理当前可决定的部分。`finishDeductionAfterLambdaBarrier` 接收同一候选的 `PartialResult` 与共用的 `CheckedLambdas`，从中补全剩余项，不重复求值已检查的约束。
      - `DeductionResult::Continuation` 由候选独占。`DeductionContinuation` 保存各参数的显式或推导绑定（含包长度锁定）、未决项、展开实参到形参及闭包位置的映射、已知期望签名和约束进度。约束进度包括展开分段、段内项及包元素游标。已完成的返回类型、模式和转换保存在候选记录，不能把未决部分当作空包或 `true`。屏障后按展开位置匹配共用的闭包结果，以移动方式交回续查记录。只在推导完整后驻留实例键。
   - 推导外层类型实参（含构造 `Wrapper(v)`、合成构造器、`new[ptr] Wrapper(v)`、经泛型 `using` 别名构造如 `SamePair(1, 2)`、以及带或不带方法显式泛型实参的成员/静态限定调用如 `Wrapper.make(v)`、`Wrapper.make[U](v)` 与 `Holder.unwrap(h)`）时，由 `deduceOuterTypeArgs` 传入可选目标成员名 `TargetMemberName` 与可选方法显式泛型实参 `ExplicitMethodArgs`：候选集合同时包含 `Skeleton->KnownDeductibleMembers`、目标类型的非依赖直接基类已知成员以及调用处可见且目标匹配 `OwnerType[...]` 的 `extend` 成员（加 `new[ptr]` 的 `ptr` 类型），但绝不试展开未命中或依赖条件分支。
     - 对扩展签名按 [`gen-deduction`](../../semantic/07-generics.md#gen-deduction) 先建从扩展形参身份到宿主模式的代换表，不与方法参数或宿主的同名参数共用下标。宿主解按规范实参键去重，未定宿主前不缓存扩展适用性。回归覆盖仅扩展可推导、不同签名导出相同或不同宿主以及宿主定型后主方法胜出。
3. **步骤 3 — 补空包**：仅当 `HasExplicitGenericArgs == true` 且尾部参数包仍未绑定（且未发生推导冲突）时，绑定为空包 `GenericArg{IsPack = true, PackElements = {}}`。
4. **步骤 4 — 补默认模板实参**：对剩余未绑定普通参数，按声明顺序从左至右在前序已绑定实参环境下求值 `DefaultArgAst`。
   - 在筛选中让 `DefaultArgAst` 复用 [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase) 的直接代换窗口和候选副作用域。进入名义类型定义体照常挂起陷阱。以显式覆盖默认值、不提供且缺失关联类型、默认值触发 `compileError` 以及普通函数形参默认值分别验证诊断。
5. **步骤 5 — 核验、上下文重定型、计算 `ForwardModes`、代入返回类型与 `where` 短路求值**（严格按 [`call-overload-viable`](../../semantic/04-calls-and-lifecycle.md#call-overload-viable) 顺序）：
   - 确认所有参数均已绑定，校验值参数满足代入后 `ParamType` 与值泛型白名单（[`INK-S0605`](diagnostics.md#泛型与单态化-ink-s0600)）。在选择 `ForwardMode` 前，按 [`ForwardParam` 类型位置](types.md#arch-sema-type-resolve)逐项校验代入后的签名，失败原因随候选保留，包含形参名及出错的包元素下标。
   - 在 [`OverloadResolver` 实参筛选](check.md#arch-sema-overload)提供的来源上按 [`call-param-forward`](../../semantic/04-calls-and-lifecycle.md#call-param-forward) 确定 `ForwardMode`。按声明和包展开顺序记录 `ForwardModes`，与 `CanonicalArgs` 一起驻留到实例键。构建[实例签名](../hir/types.md#arch-hir-types)时据此填入 `SemFuncSig::Params`。候选排名仍使用声明的逻辑形参。
   - **在当前 `SfinaeDiagTrap` 窗口内代入并校验返回类型**：若返回类型代入产生非法类型（如 `-> Only[T]` 或 `-> array[void, 1]`），触发 `SfinaeEligible` 淘汰该候选。
   - 调用 `WhereEvaluator::evaluateWhereClause`：遍历[逐项恢复的约束](expand.md#arch-sema-quote-splice)，按 [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase) 从左到右短路。仅在到达相应项时展开尚待代入的片段拼接。普通项直接代换求值；仅 `WhereItem::IsPackExpansion` 为真时调用 `collectParticipatingPacks` 核验包长度，以该项 `...` 为起源逐项代换求值（空合取为 `true`）。校验各断言结果为 `bool`（非 `bool` 报 [`INK-S0621`](diagnostics.md#泛型与单态化-ink-s0600)）。

## SFINAE 与硬错误严格分界（`SfinaeDiagTrap`）

到达的约束或推导步骤尚待展开时，按[展开暂挂](query.md#arch-sema-expansion-wait)返回当前等待记录，不能转为 `DeductionFailureKind` 或推进后续断言。

屏障本身不构成展开等待。跨屏障期间保留同一候选及其诊断，恢复时由 `WhereEvaluator` 从第一个未完成项继续。若中途发生真实暂挂，按[展开复核](expand.md#arch-sema-expansion-recheck)保留已完成前缀及相应的续查位置，撤销重算段，不保存作用域守卫或栈上指针。淘汰时连同候选暂存区释放续查记录。验证两个候选分别映射具名 Lambda 到不同形参，已执行的前置约束在屏障后不重放。

`WhereEvaluator` 与 `GenericDeducer` 复用调用处的[候选诊断窗口](diagnostics.md#sfinae-可捕获分类与抑制机制)。代入失败时按 [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase) 映射到 `DeductionFailureKind`。是否保留查询结果及其失效依赖由 [`QueryEngine`](query.md#1-压栈记忆化sfinae-缓存隔离与环截断) 判定。

## 参数包展开归属（`PackExpander`）

严格遵循 [`gen-packs-and-value-params`](../../semantic/07-generics.md#gen-packs-and-value-params)：
- 对每个 `Pattern...` 扫描内部全部包引用，排除 `packLen(pack)`、`pack...[i]` 的主包和 `comptime for` 直接源包；支持表达式、类型、`where` 项、闭包捕获项及 `Param` / `LambdaParam` 列表的包展开；元组字面量中的单元素包展开 `(args...)`（当 `len == 1`）固定产出 1 元组 `tuple[T]` 而非括号表达式 `T`；
- 每个包引用只归属最内层 `Pattern...`；参与同一模式的全部包须等长（不等长报 [`INK-S0630`](diagnostics.md#泛型与单态化-ink-s0600)）；
- 无任何包引用参与时仅在集合字面量转交容器展开，其他位置报 [`INK-S0631`](diagnostics.md#泛型与单态化-ink-s0600)；
- `checkPackIndex` 对已定型的编译期 `usize` 下标统一检查边界，越界报 [`INK-S0632`](diagnostics.md#泛型与单态化-ink-s0600)。成功返回序号。类型包和模板值包按序号取 `GenericArg::PackElements`。形参包和捕获包按解析后的绑定取得本函数体中的 `ValuePackBinding`，以 `valuePackElement` 读取其元素表，包含物理形参槽或闭包环境槽、捕获字段投影和可选的 `ForwardMode`。`TypeChecker` 据此按普通局部、捕获和引用投影生成地点，复用同一槽和路径的流状态。对同一 `OwnedRvalue` 元素连续两次执行 `forward(args...[i])` 时检测二次移出。

```cpp
namespace ink::sema
{
    enum class DeductionFailureKind : std::uint8_t
    {
        None,
        SfinaeRejected,
        HardError,
    };

    struct DeductionArgumentPosition
    {
            std::uint32_t ExpandedArgument;
            std::uint32_t Parameter;
            std::optional<std::uint32_t> LambdaIndex;
            std::optional<hir::TypeId> ExpectedType;
    };

    struct WhereCursor
    {
            std::size_t Segment = 0;
            std::size_t Item = 0;
            std::size_t PackElement = 0;
    };

    struct DeductionContinuation
    {
            std::vector<std::optional<hir::GenericArg>> Bindings;
            std::vector<bool> ExplicitBindings;
            bool PackLengthLocked = false;
            std::vector<DeductionArgumentPosition> Arguments;
            std::vector<std::uint32_t> PendingParameters;
            std::optional<hir::TypeId> ReturnType;
            WhereCursor NextWhere;
    };

    struct DeductionResult
    {
            std::optional<PendingExpansionWait> Wait;
            DeductionFailureKind Failure = DeductionFailureKind::None;
            std::vector<hir::GenericArg> CanonicalArgs;
            std::vector<hir::ForwardMode> ForwardModes;
            std::optional<core::Diagnostic> Diagnostic;
            std::unique_ptr<DeductionContinuation> Continuation;
    };

    struct ValuePackElement
    {
            hir::LocalSlotId RootSlot;
            std::optional<std::uint32_t> CaptureField;
            std::optional<hir::ForwardMode> Mode;
    };

    struct ValuePackBinding
    {
            ScopeId DeclaringScope;
            std::uint32_t BindingOrdinal;
            std::span<const ValuePackElement> Elements;
    };

    class PackExpander final
    {
        public:
            explicit PackExpander(SemaSession& Session);

            bool collectParticipatingPacks(const frontend::ast::Expr* PatternAst, const hir::MonomorphKey& Subst, std::vector<core::Name>& OutPackNames, std::size_t& OutExpandedLen, core::SourceId Source, core::SourceRange Span) const;
            bool collectParticipatingPacks(const frontend::ast::TypeNode* PatternAst, const hir::MonomorphKey& Subst, std::vector<core::Name>& OutPackNames, std::size_t& OutExpandedLen, core::SourceId Source, core::SourceRange Span) const;
            bool collectParticipatingPacks(const frontend::ast::WhereItem& PatternAst, const hir::MonomorphKey& Subst, std::vector<core::Name>& OutPackNames, std::size_t& OutExpandedLen, core::SourceId Source, core::SourceRange Span) const;
            bool collectParticipatingPacks(const frontend::ast::CaptureItem& PatternAst, const hir::MonomorphKey& Subst, std::vector<core::Name>& OutPackNames, std::size_t& OutExpandedLen, core::SourceId Source, core::SourceRange Span) const;
            bool collectParticipatingPacks(const frontend::ast::Param& PatternAst, const hir::MonomorphKey& Subst, std::vector<core::Name>& OutPackNames, std::size_t& OutExpandedLen, core::SourceId Source, core::SourceRange Span) const;
            bool collectParticipatingPacks(const frontend::ast::LambdaParam& PatternAst, const hir::MonomorphKey& Subst, std::vector<core::Name>& OutPackNames, std::size_t& OutExpandedLen, core::SourceId Source, core::SourceRange Span) const;
            std::expected<std::size_t, core::Diagnostic> checkPackIndex(std::size_t Length, std::uint64_t Index, core::SourceId Source, core::SourceRange Span) const;
            const ValuePackElement& valuePackElement(const ValuePackBinding& Binding, std::size_t CheckedIndex) const noexcept;

        private:
            SemaSession& Session;
    };

    class WhereEvaluator final
    {
        public:
            WhereEvaluator(SemaSession& Session, const SemaServices& Services);

            // 暂挂由 PendingExpansionWait 返回。取得 bool 后，false 且 OutHardError == false 表示候选淘汰。
            std::expected<bool, PendingExpansionWait> evaluateWhereClause(const TemplateSkeleton& Skeleton, const hir::MonomorphKey& Subst, WhereCursor& NextWhere, bool IsSfinaeContext, bool& OutHardError, core::SourceId UseSource, core::SourceRange UseSpan);

        private:
            SemaSession& Session;
            const SemaServices& Services;
    };

    class GenericDeducer final
    {
        public:
            GenericDeducer(SemaSession& Session, const SemaServices& Services);

            DeductionResult deduceForCall(const TemplateSkeleton& Skeleton, bool HasExplicitGenericArgs, std::span<const frontend::ast::GenericArg> ExplicitArgs, std::span<const struct CallArgCandidateView> CallArgs, bool IsSfinaeContext, bool DeferContextualLambdaBody, core::SourceId CallSource, core::SourceRange CallSpan);
            DeductionResult finishDeductionAfterLambdaBarrier(const TemplateSkeleton& Skeleton, DeductionResult&& PartialResult, std::span<const struct CheckedExprResult> CheckedLambdas, bool IsSfinaeContext, core::SourceId CallSource, core::SourceRange CallSpan);
            DeductionResult deduceForExpectedFuncType(const TemplateSkeleton& Skeleton, bool HasExplicitGenericArgs, std::span<const frontend::ast::GenericArg> ExplicitArgs, const hir::SemFuncSig& ExpectedSig, bool IsSfinaeContext, core::SourceId UseSource, core::SourceRange UseSpan);
            DeductionResult deduceExplicitOnly(const TemplateSkeleton& Skeleton, std::span<const frontend::ast::GenericArg> ExplicitArgs, bool IsSfinaeContext, core::SourceId UseSource, core::SourceRange UseSpan);
            DeductionResult deduceOuterTypeArgs(const TemplateSkeleton& OwnerTypeOrAliasSkeleton, core::Name TargetMemberName, bool HasExplicitMethodArgs, std::span<const frontend::ast::GenericArg> ExplicitMethodArgs, std::span<const struct CallArgCandidateView> CallArgs, std::optional<hir::TypeId> PlacementPtrType, core::SourceId CallSource, core::SourceRange CallSpan);

        private:
            SemaSession& Session;
            const SemaServices& Services;
            PackExpander Packs;
            WhereEvaluator Where;
    };
} // namespace ink::sema
```

---

### arch-sema-generics-instantiate

**单态化实例化器、按需检查方法体与实例产物共享** `[DONE]`

`TemplateInstantiator` 负责以规范 [`hir::MonomorphKey`](../hir/types.md#arch-hir-types) 将模板实例化为具体类型或具体 `HirFuncBody`：

## 确定性实例化流程

新实例在相应声明或签名定型时，以声明和实例键调用[公开签名校验](resolve.md#公开签名校验)。命中具体签名缓存前须复验其依赖类型和宿主的可见性。此检查不要求提前实例化方法体。

1. **实例化深度与来源**。按 [`gen-packs-and-value-params`](../../semantic/07-generics.md#gen-packs-and-value-params) 对[首次请求](driver.md#arch-sema-instantiation-order)需要新展开的一层，在递增前检查 `CurrentDepth >= Session.context().limits().TemplateMaxInstantiationDepth`。成立即报硬错误 [`INK-S0640`](diagnostics.md#泛型与单态化-ink-s0600)。否则深度加一，最大配置值处也不会回绕。用 `TraceNodes` 驻留不可变的 `InstantiationTraceNode{TemplateDef, Key, Depth, Parent, UseSource, UseSpan}`，沿 `Parent` 补充调用位置。
   - `MonomorphWorklist` 出队恢复登记的来源链。`pushAliasDepthFrame` 与 `pushDelegationDepthFrame` 共用深度检查与追踪栈，离开或提前失败时由 `popDepthFrame` 恢复。
   - [委托遍历](flow.md#arch-sema-construction)从当前构造器实例所在的深度出发。目标查询命中不代替实例登记检查。跨请求复用遵循[轨迹复验](driver.md#arch-sema-instantiation-order)。
2. **共享缓存命中与任务登记**：
   - 先查 `InstantiatedTypes`（以 `(NominalDef, &InternedKey)` 为键，同时支持多层嵌套泛型与同一泛型函数内的多个非模板局部名义类型）与 `InstantiatedFunctions`（以 [`InstantiatedDeclKey`](session.md#arch-sema-session)`{SpecificFuncDef, &InternedKey}` 为键，区分同一泛型类型实例上的不同非模板成员方法如 `Box[i32].get` 与 `Box[i32].set`）；规范键驻留统一委托 [`SemaSession::internMonomorphKey`](session.md#arch-sema-session)。
   - 按 [`meta-instantiation-output`](../../semantic/08-comptime-and-metaprog.md#meta-instantiation-output) 判断本次请求是否触发生成。首次展开时收集[实例产物计划](expand.md#arch-sema-decorators)。命中已完成的计划时复用结果，按[候选副作用归属](diagnostics.md#arch-sema-candidate-effects)处理待提交内容。跨包先按[实例私有产物](../inkmeta/schema.md#arch-inkmeta-template)的缓存状态恢复或重建计划。淘汰候选仍保留[查询依赖](query.md#arch-sema-query-dependencies)。
3. **跨包懒解码**：若 `TemplateDef` 归属 `.inkmeta` 依赖包，通过 `ModuleInterface::loadTemplateSkeleton` 按需恢复 `TemplateSkeleton` 与 `TemplateAstBody`（保留定义包裁剪结果与定义点三态绑定表；加载失败按[驱动协议](driver.md#arch-sema-load-failure)上交）。
4. **名义类型实例化的解耦按需检查（`instantiateNominalType`）**：
   - 校验 `where`（SFINAE 窗口内失败返回 `SfinaeRejected`；直接实例化失败报硬错误 [`INK-S0620`](diagnostics.md#泛型与单态化-ink-s0600)）。
   - **`where` 一旦通过，立刻构造 [`SfinaeSuspendGuard`](diagnostics.md#arch-sema-diagnostics)** 挂起外层可能存在的 `SfinaeDiagTrap`，保留 `CandidateEffectScope` 的归属。依据 [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase)，名义类型定义体内部（字段、基类、接口、`using` 别名、`static comptime const` 初值与嵌套非模板类型）的任意错误均属硬错误，严禁被外层重载或 `extend` 候选探测吞没。
   - 在 `TypeTable` 经 `internNominalInstance(NominalDef, *InternedKey, ...)` 预留 `NominalInstance` `TypeId` 并立即写入 `InstantiatedTypes`（支持递归与互相引用的泛型类型如 `A[T] { var b: *B[T]; }` 与 `B[T] { var a: A[T]; }`）。
   - 以定义点作用域与 `VisibleExtensionsAtDef` 为环境，调用 `DeclExpander::expandInstantiatedContainer` 展开延迟的 `ComptimeBaseIf`、声明级 `comptime if`/`for`、延迟属性、动态名与成员装饰器。
   - **布局与层级解耦（防互指泛型假环）**：展开容器后，通过 [`QueryEngine`](query.md#arch-sema-query) 按需分离驱动 `NominalInfoBuild`（`NominalChecker::checkNominalDecl` + `LayoutCalculator::populateNominalTypeInfo`）、`ClassOrInterfaceHierarchy`（`HierarchyBuilder`）与 `TypeLayoutCompute`（`LayoutCalculator::computeLayout`）——在解析外层指针字段（如 `*B[T]`）期间遇到嵌套 `instantiateNominalType` 时仅先完成 `B[T]` 的 `TypeId` 预留与声明展开而不立即同步强求外层 `A[T]` 的 `TypeLayoutCompute`，待当前实例展开与字段签名完备后再统一收束 `NominalInfoBuild`、`TypeLayoutCompute` 及活跃分支内的 `using` 别名、`static comptime const` 初值与嵌套非模板类型。
   - 按[成员实例化规则](../../semantic/07-generics.md#gen-member-instantiation)对展开后的成员执行签名和声明校验，复用 [Phase 2](driver.md#arch-sema-driver) 的属性、`DeclSignature`、重载共存、协议及层级查询。对仍有独立模板头的方法保留经检查的模板骨架。用 `enqueueNominalStaticFieldInit` 登记运行期静态字段，按[静态校验项](expand.md#arch-sema-validation-items)登记校验装饰器与声明级 `comptime { ... }`。`InstantiatedTypes` 命中只代表已预留类型身份，完成状态分别查询。
   - **名义类型定义体验证**。自身约束通过且展开确认后，按实例键、成员或[校验项身份](expand.md#arch-sema-validation-items)保留定义体的验证义务。候选内也将其登记为[仅验证任务](driver.md#arch-sema-candidate-commit)，通过 `ValidationOnly` 标记任务，以独立稳定记录保留检查需要的绑定环境、已展开语法和读依赖，不能借用待撤销的候选缓存。检查的硬错误按 [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase) 交付。此登记不授权发布实例私有产物、启动钩子或试探的函数实现。回归用类型自身约束失败、外层落选和随后真实使用三条路径，核对声明级校验、错误与钩子各自次数。
5. **函数与方法实例化（`instantiateFunction`）**
   - 在调用和函数值绑定定案、隐式操作计划确定或具体实现槽及其他必发射入口确定时，按[发射计划的边与根](emission.md#arch-sema-emission)收集所需实现。以 `InstantiatedDeclKey` 区分同一宿主上的方法，方法自带模板头时用指向宿主 `ParentInstance` 的方法实例键。通过 [`SemaDriver::enqueueFunctionInstantiation`](driver.md#arch-sema-driver) 登记并去重，记录本次使用点和实例化栈。需立即解释执行时同步请求 `LowerFuncBody`，与出队路径共用结果。仅探测签名不入队，候选内的任务归入 [`CandidateEffectScope`](diagnostics.md#arch-sema-candidate-effects)。
   - 建立实例化局部作用域，绑定链式 `MonomorphKey::ParentInstance` 各层模板类型/值/包实参与 `ForwardModes`，绑定函数体内的局部名义类型宿主键（使不同 `CanonicalArgs` 或 `ForwardModes` 产生不同名义局部类型，见 [`gen-packs-and-value-params`](../../semantic/07-generics.md#gen-packs-and-value-params)）。
   - 复用已定型的实例签名及属性。首次定型时对依赖属性调用 `AttributeResolver::evaluateDeferredAttributes` 持久化至 `SemaSession::storeInstantiatedAttrs`，并经 `BuiltinAttrDecoder::decodePreSignatureForDecl` 与 `validatePostSignatureContext` 独立解码校验本实例内建属性。实例的函数体检查与 `HirFuncBody::IsComptimeOnly` 均使用[具体签名定型后](types.md#arch-sema-type-resolve)的 `SemFunctionDetail::IsComptimeOnly`。
   - 调用 `TypeChecker::checkAndLowerFunctionBody`（`HirBuilder::sealBeforeFlow` → `FlowAnalyzer::analyzeFunction` → `HirBuilder::finalizeAfterFlow`）产出位于调用方包 `HirArena` 的只读 `const HirFuncBody*`，注册至 `SemaSession::registerLoweredBody`。该函数及其局部声明产生的校验项同样交给 [静态校验项登记流程](expand.md#arch-sema-validation-items)。
6. **泛型 `extend` 条件块实例化（`instantiateExtend`）**：
   - 当 [`ExtendValidator::matchReceiverAgainstExtend`](types.md#arch-sema-extend) 将接收者类型与泛型 `extend` 刚性匹配并反推出模板实参后，经 `instantiateExtend` 查 `InstantiatedExtends` 缓存；未命中时先执行 `WhereEvaluator::evaluateWhereClause`（在调用处 `SfinaeDiagTrap` 内允许 `where` 不满足时安静淘汰，支撑 `std.core` 中如 `template[T: type, N: usize] where (isCopyConstructible(T)) extend array[T, N] {}` 的条件扩展），`where` 通过后立即压入 `SfinaeSuspendGuard` 并调用 `DeclExpander::expandInstantiatedContainer` 展开该 `ExtendBody` 内的条件成员、动态名、静态常量与成员方法签名，缓存并供成员解析与重载决议消费。扩展方法体由第 5 步按需实例化。
   - 同一展开结果也供[扩展冲突校验](types.md#arch-sema-extend)使用。由登记义务触发时，不依赖调用候选的陷阱。为目标代换及约束检查打开 [`SfinaeDiagTrap`](diagnostics.md#sfinae-可捕获分类与抑制机制)，向 `instantiateExtend` 传入 `IsSfinaeContext = true`。只将匹配失败、约束不成立及可淘汰的代换失败作为本对不适用。展开成员时使用上项保护，登记冲突在陷阱外报告。不能将一次命中视为所有可见域均已校验。

```cpp
namespace ink::sema
{
    // 持久化驻留于 TraceNodes（deque）的不可变实例化调用链节点，允许跨 MonomorphWorklist 队列保留深度与完整回溯链。
    struct InstantiationTraceNode
    {
            hir::DefId TemplateDef;
            const hir::MonomorphKey* Key = nullptr;
            std::uint32_t Depth = 0;
            const InstantiationTraceNode* Parent = nullptr;
            core::SourceId UseSource;
            core::SourceRange UseSpan;
    };

    struct NominalInstanceCacheKey
    {
            hir::DefId NominalDef;
            const hir::MonomorphKey* InstanceOrEnclosingKey = nullptr;

            bool operator==(const NominalInstanceCacheKey& Other) const noexcept = default;
    };

    struct NominalInstanceCacheKeyHash
    {
            std::size_t operator()(const NominalInstanceCacheKey& Key) const noexcept;
    };

    class TemplateInstantiator final
    {
        public:
            TemplateInstantiator(SemaSession& Session, const SemaServices& Services);

            // 委托 SemaSession::internMonomorphKey 驻留规范键。
            const hir::MonomorphKey* internMonomorphKey(const hir::MonomorphKey* ParentInstance, hir::DefId TemplateDef, std::span<const hir::GenericArg> CanonicalArgs, std::span<const hir::ForwardMode> ForwardModes);

            // 供 TypeResolver 展开泛型 using 别名时共享 TemplateMaxInstantiationDepth 护栏。
            std::expected<const InstantiationTraceNode*, core::Diagnostic> pushAliasDepthFrame(hir::DefId AliasDef, const hir::MonomorphKey* Key, core::SourceId UseSource, core::SourceRange UseSpan);
            std::expected<const InstantiationTraceNode*, core::Diagnostic> pushDelegationDepthFrame(hir::DefId CtorDef, const hir::MonomorphKey* Key, core::SourceId UseSource, core::SourceRange UseSpan);
            void popDepthFrame(const InstantiationTraceNode* SavedParent) noexcept;

            ExpansionResult<hir::TypeId> instantiateNominalType(hir::DefId NominalDef, const hir::MonomorphKey& Key, ModuleId RequestorModule, core::SourceId UseSource, core::SourceRange UseSpan, bool IsSfinaeContext = false);
            ExpansionResult<const hir::HirFuncBody*> instantiateFunction(hir::DefId FuncDef, const hir::MonomorphKey& Key, ModuleId RequestorModule, std::uint32_t BaseDepth, const InstantiationTraceNode* BaseTrace, core::SourceId UseSource, core::SourceRange UseSpan);
            ExpansionResult<const struct ExpandedContainer*> instantiateExtend(hir::DefId ExtendDef, const hir::MonomorphKey& Key, ModuleId RequestorModule, core::SourceId UseSource, core::SourceRange UseSpan, bool IsSfinaeContext = false);
            void invalidateInstanceCaches(const struct QueryKey& ChangedRoot) noexcept;

            std::uint32_t currentDepth() const noexcept;
            const InstantiationTraceNode* currentTraceNode() const noexcept;
            GenericDeducer& deducer() noexcept;

        private:
            bool ensureInstanceOutput(const hir::MonomorphKey* InternedKey, ModuleId RequestorModule, core::SourceId UseSource, core::SourceRange UseSpan);

            SemaSession& Session;
            const SemaServices& Services;
            GenericDeducer Deducer;
            std::deque<InstantiationTraceNode> TraceNodes;
            const InstantiationTraceNode* ActiveTraceNode = nullptr;
            std::unordered_map<NominalInstanceCacheKey, hir::TypeId, NominalInstanceCacheKeyHash> InstantiatedTypes;
            std::unordered_map<InstantiatedDeclKey, const hir::HirFuncBody*, InstantiatedDeclKeyHash> InstantiatedFunctions;
            std::unordered_map<InstantiatedDeclKey, const struct ExpandedContainer*, InstantiatedDeclKeyHash> InstantiatedExtends;
    };
} // namespace ink::sema
```
