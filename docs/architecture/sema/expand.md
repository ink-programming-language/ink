# `ink::sema::expand` 声明展开、属性管线、装饰器与片段拼接

- **源码路径**：`src/include/ink/sema/expand/`（`decl_expander.h`、`attribute_resolver.h`、`builtin_attr_decoder.h`、`decorator_engine.h`、`quote_splice_engine.h`）、`src/lib/sema/expand/`
- **关联规范**：[`basic-decl-context`](../../semantic/01-basic-concepts.md#basic-decl-context)、[`ct-expansion-constant`](../../semantic/08-comptime-and-metaprog.md#ct-expansion-constant)、[`meta-expand-order`](../../semantic/08-comptime-and-metaprog.md#meta-expand-order)、[`meta-instantiation-output`](../../semantic/08-comptime-and-metaprog.md#meta-instantiation-output)、[`meta-decorator-slots`](../../semantic/08-comptime-and-metaprog.md#meta-decorator-slots)、[`meta-decorator-views`](../../semantic/08-comptime-and-metaprog.md#meta-decorator-views)、[`meta-quote-hygiene`](../../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene)、[`meta-quote-splice`](../../semantic/08-comptime-and-metaprog.md#meta-quote-splice)、[`attr-model`](../../semantic/08-comptime-and-metaprog.md#attr-model)、[`attr-meta-enums`](../../semantic/08-comptime-and-metaprog.md#attr-meta-enums)、[`attr-runtime-tag`](../../semantic/08-comptime-and-metaprog.md#attr-runtime-tag)

---

### arch-sema-expand

**第 1 次 AST 声明壳递归、不动点展开与确定性声明序** `[DONE]`

`DeclExpander` 在 Phase 1 对每个模块 SCC 执行**第 1 次有界 AST 递归**（只遍历声明壳，不进入 `FuncDecl::Body` 或非依赖普通类型注解），将所有模块顶层、复合类型、接口和 `extend` 的声明列表展开至不动点，同时响应跨类型的 [`declShape(T)`](../../semantic/08-comptime-and-metaprog.md#meta-expand-order) 按需展开请求。

## 单个声明容器的确定性展开算法

给定容器 `(ContainerDef, InstanceKey)`（模块、`struct`/`class`/`union`/`enum`、`interface` 或 `extend`，含具体泛型实例）及原始声明列表 `RawDecls`：

1. **开启 `QueryGuard(ExpandDeclScope, ContainerDef, InstanceKey)`**：若命中 `InProgress` 立即报告循环展开 [`INK-S0152`](diagnostics.md#模块导入与查询环-ink-s0100)。
2. **第一趟：静态名预登记**：
   - 遍历 `RawDecls`：对所有静态命名的直接声明（`VarDecl`、`FuncDecl`、`CompositeTypeDecl`、`InterfaceDecl`、`TypeAliasDecl`、`AttributeDecl`、`DecoratorDecl`、`EnumCaseDecl`、`ExtendDecl`），分配 `hir::DefId` 并调用 [`NameResolver::declareSymbol`](resolve.md#arch-sema-name-resolve) 入域。
   - 跳过尚未展开的 `ComptimeDeclIf`、`ComptimeDeclFor`、`SpliceDecl` 及带 `DynamicIdentExpr` 名称的声明，但将其静态可预见名或通配标记登记入 `LexicalScopeNode::PendingExpansions`（含装饰器可能追加的项，按[待展开项对查找的影响](resolve.md#arch-sema-pending-lookup)设置可见范围和生产项下标）。
   - 对 `AttributeDecl` 在作用域中登记单一声明实体，并将伴生记录结构体 `DefId` 记录于 `AttributeDef::CompanionRecordStructDef`（二者共用同一词法符号入口而不重复调用 `declareSymbol`，避免触发 [`INK-S0210`](diagnostics.md#名称解析作用域与可见性-ink-s0200)）。
   - **列表拼接**。`QuoteSpliceEngine` 先处理 `TemplateParamList`，再处理 `ParamList` 和 `WhereClause` 中的非依赖 `SpliceItem`。普通形参及约束中仍依赖模板实参的拼接留至代入。[逐项拼接结果](#arch-sema-quote-splice)写入 `ExpandedContainer` 或 `TemplateSkeleton`，保持原 AST 只读。
     - 按[模板头限制](../../semantic/07-generics.md#gen-two-phase)检查决定模板形参列表的拼接和动态名称。依赖本层实参时报 [`INK-S0609`](diagnostics.md#泛型与单态化-ink-s0600)。仅依赖未绑定的外层参数时，将该内层声明留在外层骨架中，待外层实例展开后，再为该实例中的声明建立[内层骨架](generics.md#arch-sema-generics-phase1)。
   - 若容器带有 `BaseClause` 且**不处于泛型模板定义点**：在 Phase 1 展开 `ComptimeBaseIf` 与基类拼接项，将展开后的每一 `BaseType*` 连同其 `HygieneId` 与 `ExpansionChain` 写入 `ExpandedContainer::ExpandedBases`；**若所在容器为泛型模板定义点（`InsideTemplateDef == true`），严禁在定义点展开任何 `ComptimeBaseIf`（即使条件非依赖如 `comptime if (true)`），全部冻结留至 `expandInstantiatedContainer` 展开**（严格遵循 [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase) 与 [`TemplatePhase1Checker`](generics.md#arch-sema-generics-phase1)）。
3. **第二趟：依赖驱动不动点与尾部遍历工作循环**（整体在 [`ExpansionDeferTrap`](query.md#arch-sema-query) 保护下运行并受 `ComptimeMaxSteps` 约束）：
   - 按源码位置依次处理当前队列项，遇到 `LookupOutcomeKind::DependsOnPendingExpansion` 时按[展开等待与复核](#arch-sema-expansion-recheck)处理。各类工作项的操作如下。
     1. **非依赖属性求值与按需元声明登记**：调用 `AttributeResolver::evalDeclAttributes` / `evalSyntaxNodeAttributes` 求值已登记声明及非 `DefId` 语法节点（`ImportDecl`、`ComptimeDeclIf`/`For`/`Block`、`SpliceDecl`）上的非依赖属性（`#[allow(...)]` 立即压入 [`LintScopeStack`](diagnostics.md#arch-sema-lint-allow)）；若属性路径或装饰器路径前向引用同模块/同 SCC 尚未遍历到的 `AttributeDecl` 或 `DecoratorDecl`，立即经 [`QueryEngine`](query.md#arch-sema-query) 按需触发 `AttributeDefRegister` / `DecoratorDefRegister`（循环依赖报 [`INK-S0152`](diagnostics.md#模块导入与查询环-ink-s0100)）。
     2. **声明级 `ComptimeDeclIf`**：若 `InsideTemplateDef == true`，无论条件是否依赖模板参数（包括 `comptime if (true)`），一律冻结为 `PendingExpansion` 不进入分支体；否则仅对条件求值（经 `TypeChecker::checkExpr` + `ComptimeEvaluator`），命中的分支原位展开其 `${ Decl* }` 或 `SpliceDecl` 并向上透传内部 `ExpandDeclControlResult`（支撑嵌套 `comptime if` 内执行 `comptime break`/`comptime continue` 跳出外层 `comptime for`），未命中分支跳过语义检查。
     3. **声明级 `ComptimeDeclFor`**：若 `InsideTemplateDef == true`，无论迭代源是否依赖模板参数，一律冻结为 `PendingExpansion`；否则按 [`ct-for`](../../semantic/08-comptime-and-metaprog.md#ct-for) 路径 A 或经典计数头迭代展开各轮：每轮创建独立的 [`ScopeKind::ComptimeDeclForIter`](resolve.md#arch-sema-name-resolve) 作用域，按[当轮绑定](#arch-sema-decl-iteration)登记循环变量，使本轮展开声明的名称仍登记入 `Record.ContainerScope`、而其 `SemDeclHeader::LexicalScope` 精确指向当轮 `IterScope`；每轮压入 `ExpansionPoint{ComptimeForIter, ..., OutputOrdinal}`，借助本次容器展开的**局部栈帧 `LabelScopeStack`**（而非 `DeclExpander` 跨容器共享成员，防止嵌套容器或重入 `declShape` 污染外层标签）处理带标签的 `ComptimeBreakDecl` / `ComptimeContinueDecl` 并受 `ComptimeMaxSteps` 约束（非法迭代源或越界跳转报 [`INK-S0780`](diagnostics.md#表达式转换调用与控制流-ink-s0700) / [`INK-S0781`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）。
     4. **动态声明名 `$#(Expr)` 与 `SpliceDecl`**：若 `InsideTemplateDef == true` 且表达式依赖模板参数，统一冻结写入 `DeferredPendingDecls` 留待 `expandInstantiatedContainer` 展开；否则调用 `QuoteSpliceEngine` 求值名称或代码片段，验证目标槽位种类（`Decl` / `TypeMember` / `InterfaceMember`）并原位平铺新声明，按每个 `SplicedCodeSlot` 独立保留其 `AppliedHygiene` 并追加 `ExpansionPoint{Splice, ...}`。
     5. **嵌套容器先完整展开（含其自身宿主装饰器）**：若某项是复合类型、接口或 `extend` 容器 `S`，递归进入 `ExpandDeclScope(S)`——在 `S` 自身的 `ExpandDeclScope(S)` 内部先展开 `S` 内部当前可确定的手写/条件/循环/拼接成员，**再于 `S` 标记 `ExpansionCompleted = true` 并分配 `ExpandedOrder` 之前**，在 `ExpandDeclScope(S)` 内部执行挂载在 `S` 自身上的展开期装饰器（`Member` / `Augment` / `TopLevel`）并继续展开 `S` 自追加的成员队列至不动点（顶层片段按[装饰器产物归属](#arch-sema-decorators)另行登记），保证任何时刻调用 `declShape(S)` 均观测到含宿主自身装饰器产物的完整成员集合，严格符合 [`meta-expand-order`](../../semantic/08-comptime-and-metaprog.md#meta-expand-order)。
     6. **泛型模板定义点装饰器与骨架固化**：若声明自带 `TemplateHeader`，在上述列表处理完成后，于定义点执行一次挂载在模板自身上的展开期装饰器（实参须非依赖，依赖则报 [`INK-S0331`](diagnostics.md#展开属性装饰器与片段-ink-s0300)），把定义点注入的成员/基类批次持久化记录于 `TemplateSkeleton` 与 `ExpandedContainer`（**绝不原地修改只读原始 AST**）；模板容器内带有依赖实参的成员装饰器一律暂存至 `DeferredPendingDecls` 留待 `expandInstantiatedContainer` 执行；对模板函数经 `@wrap` 下沉产生的各层泛型 `OriginalImplDef` 同步构建并注册独立 `TemplateSkeleton`；由 [`TemplatePhase1Checker::checkTemplateDefinition`](generics.md#arch-sema-generics-phase1) 在名称和候选集稳定后固化 `TemplateSkeleton`。
     7. **非容器声明展开期装饰器与尾部追加**：对普通函数、字段、变量或外部 `TopLevel` / `Wrap` 装饰器**由内向外（自底向上）**逐一调用 `DecoratorEngine::applyExpansionDecorators`，将每个宿主+装饰器的生成产物以独立 `DecoratorGeneratedBatch`（保留各自 `BatchHygiene` 与 `OriginPoint`）记录在归属缓冲区并**追加到目标容器工作队列末尾**（尾部顺序遍历，不中途抢占同级手写声明序，满足 [`meta-expand-order`](../../semantic/08-comptime-and-metaprog.md#meta-expand-order)），直至工作队列清空。
4. **声明位置合法性检查（[`basic-decl-context`](../../semantic/01-basic-concepts.md#basic-decl-context)）**：
   - `DeclExpander::validateDeclContextRules` 公开复用于顶层/成员展开与 [`TypeChecker`](check.md#arch-sema-typecheck) 局部块（`DeclContainerKind::LocalBlock`）声明检查：`EnumCaseDecl` 仅限 `enum` 主定义（[`INK-S0301`](diagnostics.md#展开属性装饰器与片段-ink-s0300)）；`enum` 禁实例字段（[`INK-S0302`](diagnostics.md#展开属性装饰器与片段-ink-s0300)）；局部类型及其嵌套类型禁运行期 `static var`/`static const`（[`INK-S0303`](diagnostics.md#展开属性装饰器与片段-ink-s0300)；`IsComptimeOnly` 类型的运行期静态字段与非泛型 `#[reflect]` 禁令在 Phase 2 算出 `TypeFlags` 后由 [`NominalChecker`](types.md#arch-sema-nominal-hierarchy) 复核）；`LocalBlock` 允许局部变量、`comptime var`/`comptime const`、局部函数/复合类型/接口/类型别名并拒绝 `extend`、`attribute`、`decorator`、`static` 与 `import`；顶层/成员 `comptime const` 必带初值、`comptime var` 仅限局部与循环头（[`INK-S0304`](diagnostics.md#展开属性装饰器与片段-ink-s0300)、[`INK-S0305`](diagnostics.md#展开属性装饰器与片段-ink-s0300)）；非 `#[linkImport]` 运行期全局/静态变量缺少初始化器报 [`INK-S0307`](diagnostics.md#展开属性装饰器与片段-ink-s0300)；任意声明位置首尾 `__` 且长度 ≥ 5 的标识符须属已知协议名且位于合法宿主（[`INK-S0306`](diagnostics.md#展开属性装饰器与片段-ink-s0300)）。
5. 按[展开后的声明位置](#arch-sema-decl-position)完成容器内编号。

### arch-sema-decl-iteration

**声明循环的当轮绑定**

`DeclExpander` 对每个具名绑定分配当轮 `DefId`。按 [`ct-for`](../../semantic/08-comptime-and-metaprog.md#ct-for) 将循环头的绑定结果接入求值器。

- 经典计数头的只读快照和路径 A 的按值常量用 `SemaSession::registerComptimeConstVal` 登记。步进仍在循环头作用域中执行。
- 路径 A 的 `var` 在[编译期局部槽](comptime.md#arch-sema-materialize)中分配独立的当轮槽。直接展开流按 [`ct-var-scope`](../../semantic/08-comptime-and-metaprog.md#ct-var-scope) 取用该槽。若嵌套条件通过可写引用修改本轮变量，后面的展开项须看到新值。
- 路径 A 的 `&const` 登记指向原项的只读借用，保存来源、位置与借用链。按取项方式保活源和本轮结果，不能为建立绑定而复制元素。可写引用的合法性在取首项前检查。

平铺时保留各声明的词法位置。离开当轮前，为确需延迟处理的使用点保存依规则可跨帧保留的值及其读取位置。按值读取仍检查拷贝资格，生成运行期值另走[物化检查](comptime.md#arch-sema-materialize)。仅保留 `IterScope` 不能延长借用或可写槽的寿命。正常结束及展开期跳转都要清理所离开的各轮，暂挂重试按[复核流程](#arch-sema-expansion-recheck)恢复对应轮次，避免重复执行已提交的修改。

### arch-sema-expansion-recheck

**展开等待与复核**

1. `DeclExpander` 在当前 SCC 内为每个展开工作项分配稳定下标。不同实例、拼接与循环轮次各自登记，重试沿用原下标。根据[查找结果](resolve.md#arch-sema-pending-lookup)记录等待者、使用点和所有可能的生产项。按[暂挂传递](query.md#arch-sema-expansion-wait)从工作项的 `ExpansionDeferTrap` 取回等待记录。生产项完成或导入重绑后撤销已确定的掩码，唤醒相关等待者。
2. 整轮没有进展且仍有本阶段的等待者时，以已登记的候选试算受阻的生成表达式。试算使用临时作用域和独立的查询状态，沿用原使用点的词法链、活动查询栈与资源限制。仅在试算时搁置相关的待展开掩码。找不到候选的项仍可等待其他项的临时产物。保留每次读取的绑定、候选集和实际决议，含间接调用、导入及未命中结果。试算期间隔离声明、诊断、求值状态、实例任务和初始化登记。失败的试算不污染正式缓存，不能把试算当成 SFINAE 来抑制最终的硬错误。
3. 在临时结果上合并新声明、重绑导入，按原使用点重新查找。候选集有变时重做筛选和决议，记录新增依赖。沿实际产物与读取关系核对 [`meta-expand-order`](../../semantic/08-comptime-and-metaprog.md#meta-expand-order) 的循环条件。若其他独立项改变了选择，撤销受影响的产物和下游结果，依新绑定重算。若沿实际依赖回到改变本次决议的产物，或没有初始候选且已知的声明互相等待，报 [`INK-S0152`](diagnostics.md#模块导入与查询环-ink-s0100) 并列出相关使用点与生成位置。仅有通配掩码不能证明有环。若整轮仍无新产物且找不到实际生产者，按原使用点报告查找或决议失败。
4. 对绑定和决议稳定且依赖已就绪的项，一并提交最终产物及其[读依赖](query.md#arch-sema-query-dependencies)，诊断与其他副作用只提交一次。未通过复核的临时项一律丢弃。直接递归查询和资源超限仍按各自规则处理。

回归覆盖只生成 `byteAt` 的拼接、生成同名更优重载的拼接、两个输出互不相关但被通配掩码阻塞的拼接，以及一项调用另一项生成的函数。交换源码顺序后复核绑定，成功项的告警和注册次数均不应因试算而增加。

### arch-sema-decl-position

**容器内的声明位置**

`DeclExpander` 为每个展开后的声明和声明级校验块分配一个会话内地址稳定的 `ExpandedDeclPosition`。工作项首次创建时登记位置，确定最终顺序前 `ExpandedOrder` 为空。父位置取直接宿主的声明位置，模块顶层取空。按 [`meta-expand-order`](../../semantic/08-comptime-and-metaprog.md#meta-expand-order) 归并各宿主和装饰器的产物，在每个容器内从零连续编号。[实例辅助声明](#arch-sema-decorators)在本实例内独立编号。不能将未确定的序号当作零。

`ExpandedContainer::DeclarationPositions` 与 `OrderedDecls` 逐项对应，成员位置由所在实例容器索引；没有 `DefId` 的校验块由校验项引用位置。写回 [`SemDeclHeader::ExpandedOrder`](session.md#arch-sema-session) 时只写该声明所属容器内的序号，不能用某实例的编号覆盖共享模板头。容器内的序号不能直接作为[模块动态初始化序号](emission.md#arch-sema-init-order)。

### arch-sema-validation-items

**展开后的静态校验项**

登记[声明位置](#arch-sema-decl-position)时，将声明级 `ComptimeBlockDecl` 与静态校验型装饰器一起写入 `ExpandedContainer::ValidationItems`。块占据自己的展开位置，装饰器取挂载声明的位置和由内向外的序号。具体实例按实例化后的展开结果登记。保留当轮 `IterScope`、卫生、词法告警掩码和包含轮次、拼接来源的完整展开链。相同 AST 的不同轮次各有一项，各自引用该轮保留的[绑定环境](#arch-sema-decl-iteration)。

只在对应的展开项确认存在后发布一次，校验项由会话分配并保持地址稳定。暂挂重试复用已有结果，丢弃未完成的临时批次。[驱动](driver.md#arch-sema-driver)在排队和执行时以校验项身份和驻留的实例键区分任务，按展开序遍历，不能按指针值或查询完成顺序排序。候选内的登记遵循[候选副作用归属](diagnostics.md#arch-sema-candidate-effects)。

```cpp
namespace ink::sema
{
    enum class DeclContainerKind : std::uint8_t
    {
        ModuleTopLevel,
        StructBody,
        ClassBody,
        UnionBody,
        EnumBody,
        InterfaceBody,
        ExtendBody,
        LocalBlock,
    };

    enum class ExpandControlFlow : std::uint8_t
    {
        Normal = 0,
        Break,
        Continue,
        Deferred,
        Error,
    };

    struct ExpandDeclControlResult
    {
            ExpandControlFlow Flow = ExpandControlFlow::Normal;
            core::Name TargetLabel = core::NAME_None;
            HygieneId LabelHygiene;
    };

    struct ExpandedBaseItem
    {
            const frontend::ast::BaseType* BaseAst = nullptr;
            HygieneId Hygiene;
            std::span<const ExpansionPoint> ExpansionChain; // 底层经 SemaSession::hirArena().copySlice 持久化分配
    };

    struct ExpandedDeclPosition
    {
            const ExpandedDeclPosition* Parent = nullptr;
            std::optional<std::uint32_t> ExpandedOrder;
    };

    struct StaticValidationItem
    {
            const frontend::ast::ComptimeBlockDecl* BlockAst = nullptr;
            const frontend::ast::Decorator* DecoratorAst = nullptr; // 与 BlockAst 恰有一个有效
            hir::DefId TargetDeclDef;
            std::uint32_t DecoratorOrdinal = 0;
            const ExpandedDeclPosition* Position = nullptr;
            ScopeId LexicalScope;
            HygieneId Hygiene;
            std::uint64_t InheritedAllowLintMask = 0;
            std::span<const ExpansionPoint> ExpansionChain;
    };

    struct ExpandedContainer
    {
            hir::DefId ContainerDef;
            const hir::MonomorphKey* InstanceKey = nullptr;
            DeclContainerKind Kind = DeclContainerKind::ModuleTopLevel;
            ScopeId ContainerScope;
            std::vector<hir::DefId> OrderedDecls;
            std::vector<const ExpandedDeclPosition*> DeclarationPositions;
            std::vector<ExpandedBaseItem> ExpandedBases;
            std::vector<const frontend::ast::Param*> ExpandedParams;
            std::vector<const frontend::ast::TemplateParam*> ExpandedTemplateParams;
            std::vector<frontend::ast::WhereItem> ExpandedWhereConstraints;
            std::vector<const frontend::ast::Decl*> DeferredPendingDecls;
            std::vector<const StaticValidationItem*> ValidationItems;
            bool ExpansionCompleted = false;
    };

    class DeclExpander final
    {
        public:
            DeclExpander(SemaSession& Session, const SemaServices& Services);

            bool expandModuleScc(std::span<const ModuleId> SccModules);
            const ExpandedContainer* expandContainerOnDemand(hir::DefId ContainerDef, const hir::MonomorphKey* InstanceKey, core::SourceId TriggerSource, core::SourceRange TriggerSpan);
            // 供实例化阶段对泛型类型/接口/扩展实例展开延迟分支、延迟 BaseClause、参数/where 拼接与成员装饰器。
            bool expandInstantiatedContainer(hir::DefId TemplateDef, const hir::MonomorphKey& InstanceKey, ModuleId RequestorModule, ScopeId InstanceScope, ExpandedContainer& OutRecord);
            // 供 DeclExpander 与 TypeChecker 共用的声明宿主合法性校验。
            bool validateDeclContextRules(DeclContainerKind ContainerKind, bool IsInsideLocalType, hir::DefId MemberDef);

            const ExpandedContainer* findExpandedContainer(hir::DefId ContainerDef, const hir::MonomorphKey* InstanceKey = nullptr) const noexcept; // 委托查询 SemaSession 内存表
            std::expected<const ExpandedContainer*, ModuleLoadError> getExpandedContainer(hir::DefId ContainerDef, const hir::MonomorphKey* InstanceKey = nullptr); // 支持跨包 .inkmeta 懒解码

        private:
            bool preregisterStaticDecls(ExpandedContainer& Record, std::span<frontend::ast::Decl* const> RawDecls, HygieneId BaseHygiene);
            ExpandDeclControlResult expandDeclList(ExpandedContainer& Record, ScopeId EvalScope, std::span<frontend::ast::Decl* const> RawDecls, HygieneId BaseHygiene, std::span<const ExpansionPoint> Chain, bool InsideTemplateDef, LabelScopeStack& LocalLabelStack);
            void assignDeterministicExpandedOrders(ExpandedContainer& Record);

            SemaSession& Session;
            const SemaServices& Services;
    };
} // namespace ink::sema
```

---

### arch-sema-attr-pipeline

**属性注册、元选项解析、实参求值与内建属性解码** `[DONE]`

内置属性与用户 `AttributeDecl` 共享同一 `AttributeDef` 描述与实参匹配管线（规则唯一出处：[`attr-model`](../../semantic/08-comptime-and-metaprog.md#attr-model)、[`attr-meta-enums`](../../semantic/08-comptime-and-metaprog.md#attr-meta-enums)、[`attr-runtime-tag`](../../semantic/08-comptime-and-metaprog.md#attr-runtime-tag)）：

1. **内置属性登记**：`SemaSession::registerBuiltinAttributes` 在 `std.builtin` 自举预登记阶段向会话注册表注入全部 21 个内置属性（`BuiltinAttrKind`：`Abi`、`Repr`、`Packed`、`Align`、`Tag`、`LinkImport`、`LinkExport`、`Virtual`、`Override`、`Final`、`Reflect`、`Inline`、`Cold`、`NoReturn`、`Deprecated`、`Allow`、`Init`、`GlobalAllocator`、`NonCopyable`、`NonMovable`、`Mutable`）。
   - `TargetMaskByScope[3]`（按 `0 = TopLevel`、`1 = Member`、`2 = Local` 分作用域维护 64 位目标掩码，杜绝扁平笛卡尔积放行非法 `(Target, Scope)` 组合）：低 29 位一一对应 `MetaTarget` 枚举变体（已包含 `Import`、`FuncType` 与 `TopLevelVar`），另为 `#[allow(...)]` 独有的声明/语句控制语法节点（`ComptimeDeclIf`、`ComptimeDeclFor`、`ComptimeBlockDecl`、`ComptimeBlockStmt`、`SpliceDecl`）保留高位扩展位。
   - 仅 `#[allow(...)]` 置 `RawIdentifierArgs = true`，解析裸 Lint 标识符而不查词法符号表（未知 Lint 名称经 [`LintRegistry`](diagnostics.md#arch-sema-lint-allow) 发告警 [`INK-S9014`](diagnostics.md#语义告警与-lint-表-ink-s9000)）。
2. **自定义 `AttributeDecl` 解析**：
   - `AttributeResolver::parseCustomAttributeDecl` 校验选项键仅限 `target`（必填）、`scope`、`retention`、`repeatable`，拒绝重复键、未知键、空列表、禁止目标（`MetaTarget.Decorator`、`MetaTarget.FuncType`、`MetaTarget.FuncBody`）及与 `scope` 无交集的组合（按每个合法作用域槽填充 `TargetMaskByScope[ScopeIdx]`；全零则报 [`INK-S0310`](diagnostics.md#展开属性装饰器与片段-ink-s0300)、[`INK-S0315`](diagnostics.md#展开属性装饰器与片段-ink-s0300)）。
   - 校验所有形参具名、非引用、非 `forward`、非参数包（[`INK-S0314`](diagnostics.md#展开属性装饰器与片段-ink-s0300)），建立伴生记录 `CompanionRecordStructDef`。按 [`attr-runtime-tag`](../../semantic/08-comptime-and-metaprog.md#attr-runtime-tag) 合成构造器并传播适用的 `#[reflect]`。
   - 非泛型属性直接登记 `MetaRecordType`。泛型属性在定义点保留无效 `TypeId`，实例化时按具体实例登记。两条路径共用记录类型检查。对 `AttrRetentionKind::Comptime` 设置 `IsComptimeOnly`。仅 `AttrRetentionKind::Runtime` 发起[只读共享物化资格查询](comptime.md#arch-sema-materialize)，非泛型在 Phase 2、泛型在实例化时执行。挂载值检查见下步。
3. **挂载与求值（`AttributeResolver::evalDeclAttributes` / `evalSyntaxNodeAttributes`）**：
   - 跨包重放依赖属性时，先按[属性语法根](../inkmeta/schema.md#arch-inkmeta-attr-root)恢复 `AppliedAttribute::RawAstItem`，再于实例环境中走同一挂载流程。
   - 解析 `MetaPath`：仅允许模块限定路径，拒绝 `using` 别名（[`INK-S0320`](diagnostics.md#展开属性装饰器与片段-ink-s0300)）。
   - 校验按作用域索引的 `TargetMaskByScope[ScopeIdx]` 匹配（[`INK-S0321`](diagnostics.md#展开属性装饰器与片段-ink-s0300)），按解析后 `AttrDefId`（无视导入别名和模板实参）检查 `IsRepeatable`（[`INK-S0322`](diagnostics.md#展开属性装饰器与片段-ink-s0300)）。多变体 `EnumCaseDecl` 将每个属性复制关联至各个变体；无 `DefId` 的语法节点（`ImportDecl`、`ComptimeDeclIf`/`For`/`Block`、`ComptimeBlockStmt`、`SpliceDecl`、`FuncType`、`LambdaExpr`）经 `evalSyntaxNodeAttributes` 求值并按需压入 `AllowScopeGuard`。
   - 对泛型 `AttributeDecl`，即使值实参依赖模板参数而延迟求值，仍须尽可能解析非依赖模板实参写入 `AttrInstanceKey`（满足 [`meta-reflect-attribute`](../../semantic/10-reflection.md#meta-reflect-attribute) 对未求值属性的类型身份查询）。
   - 若实参依赖尚未代入的模板参数且 `AllowDeferDependent == true`：保留 `IsEvaluated = false` 与原始语法节点，推迟至实例化点求值。
   - 否则按 [`OverloadResolver`](check.md#arch-sema-overload) 绑定位置/命名实参与默认实参并经 `ComptimeEvaluator` 求值：
     - 内置属性写入 `EvaluatedArgs`（`#[tag(IntType)]` 仅接受单个位置实参）；
     - 自定义属性完成求值后，以补齐默认值的字段构造记录，通过 [`ConstValPool::allocateAttrRecordSlot`](comptime.md#arch-sema-comptime) 分配只读槽，写入 `AppliedAttribute::ReadonlyRecordSlotId`。挂载按目标声明、实例和 `MountOrdinal` 定位，首次求值成功才分配一次，重查和反射复用原槽。不同挂载即使记录值相同也分槽。未求值项和内置项的槽号保持无效。`AttrRetentionKind::Runtime` 额外经 `ValueMaterializer` 校验实际值可物化并生成只读静态 Tag 常量，不替换挂载槽。导入按[属性记录槽映射](../inkmeta/schema.md#arch-inkmeta-attr-slot)恢复。
4. **内建属性两段式解码与上下文校验（`BuiltinAttrDecoder`）**：
   - **前签名解码（`decodePreSignatureForDecl`）**：经 `QueryGuard(BuiltinAttrDecode, TargetDecl, InstanceKey)` 驱动（供 Phase 1 `@wrap`/同 SCC `#[init]` 过滤与 Phase 2 签名解析前使用），扫描 `BuiltinKind != BuiltinAttrKind::None` 的已求值属性，按 [`attr-model`](../../semantic/08-comptime-and-metaprog.md#attr-model) 及各属性所指规则校验参数值域、互斥关系和不依赖签名的挂载条件（同一声明同时导入与导出报 [`INK-S0962`](diagnostics.md#编译期求值反射与封口-ink-s0900)，其余无专用诊断的违规报 [`INK-S0323`](diagnostics.md#展开属性装饰器与片段-ink-s0300)），并按 `InstantiatedDeclKey{TargetDecl, InstanceKey}` 存入 [`SemaSession::storeDeclAttrSummary`](session.md#arch-sema-session)（托管于 `sema_records.h` 完整定义的稳定 `std::deque<DeclAttrSummary>` 而非 `HirArena`，确保泛型实例的依赖内建属性如 `#[align(N)]` / `#[tag(T)]` 不污染模板定义点）。
   - **后签名语义上下文校验（`validatePostSignatureContext`）**。Phase 2 在目标所需的签名、全局声明类型、字段与继承层级就绪后，按 [`attr-model`](../../semantic/08-comptime-and-metaprog.md#attr-model) 复核属性目标和前置条件，违规报 [`INK-S0323`](diagnostics.md#展开属性装饰器与片段-ink-s0300)。对 `#[abi(...)]` 分开处理函数声明、函数类型和顶层数据符号。对变量声明，结合链接方向按 [`ffi-link-symbol`](../../semantic/09-layout-and-ffi.md#ffi-link-symbol) 校验，将 `DeclAttrSummary::ExplicitAbi` 写入 `HirGlobalVar::LinkAbi` 供数据符号修饰，不改写变量类型内的函数 ABI。

```cpp
namespace ink::sema
{
    enum class BuiltinAttrKind : std::uint8_t
    {
        None = 0,
        Abi,
        Repr,
        Packed,
        Align,
        Tag,
        LinkImport,
        LinkExport,
        Virtual,
        Override,
        Final,
        Reflect,
        Inline,
        Cold,
        NoReturn,
        Deprecated,
        Allow,
        Init,
        GlobalAllocator,
        NonCopyable,
        NonMovable,
        Mutable,
    };

    enum class AttrRetentionKind : std::uint8_t
    {
        Comptime = 0,
        Runtime = 1,
    };

    // InlineHintKind 唯一定义位于 hir/nodes.md（hir::InlineHintKind）。

    struct AttributeDef
    {
            hir::DefId AttrDefId;
            BuiltinAttrKind BuiltinKind = BuiltinAttrKind::None;
            std::array<std::uint64_t, 3> TargetMaskByScope = {}; // [0]=TopLevel, [1]=Member, [2]=Local；精确编码每作用域允许的 MetaTarget 集合
            bool IsRepeatable = false;
            bool RawIdentifierArgs = false;
            AttrRetentionKind Retention = AttrRetentionKind::Comptime;
            hir::DefId CompanionRecordStructDef;
            hir::TypeId MetaRecordType;
    };

    struct AppliedAttribute
    {
            std::uint32_t MountOrdinal = 0;
            hir::DefId AttrDefId;
            const hir::MonomorphKey* AttrInstanceKey = nullptr;
            BuiltinAttrKind BuiltinKind = BuiltinAttrKind::None;
            AttrRetentionKind Retention = AttrRetentionKind::Comptime;
            bool IsEvaluated = false;
            std::span<const hir::ConstValId> EvaluatedArgs; // 经 SemaSession::hirArena().copySlice 持久化分配
            std::span<const core::Name> RawLintIdentifiers; // 经 SemaSession::hirArena().copySlice 持久化分配
            std::uint32_t ReadonlyRecordSlotId = 0xFFFF'FFFFU;
            hir::ConstValId MaterializedRuntimeTagVal;
            const frontend::ast::AttrItem* RawAstItem = nullptr;
            core::SourceId Source;
            core::SourceRange Span;
    };

    // 定义于 sema/session/sema_records.h（纯数据记录头，供 SemaSession 稳定 deque 与 expand 共用）。
    struct DeclAttrSummary
    {
            bool IsReprC = false;
            bool IsPacked = false;
            bool IsVirtual = false;
            bool IsOverride = false;
            bool IsFinal = false;
            bool IsMutableField = false;
            bool IsNonCopyable = false;
            bool IsNonMovable = false;
            bool IsNoReturn = false;
            bool IsReflect = false;
            bool IsCold = false;
            bool IsDeprecated = false;
            bool IsGlobalAllocator = false;
            bool IsLinkImport = false;
            bool IsLinkExport = false;
            bool IsInitHook = false;
            bool HasExplicitAbi = false;
            hir::InlineHintKind InlineHint = hir::InlineHintKind::None;
            std::int64_t InitPriority = 0;
            std::uint64_t ExplicitAlign = 0;
            hir::TypeId ExplicitEnumTagType;
            hir::AbiKind ExplicitAbi = hir::AbiKind::Ink;
            std::optional<std::string> ExplicitLinkSymbol;
            std::string DeprecatedMessage;
    };

    class AttributeResolver final
    {
        public:
            AttributeResolver(SemaSession& Session, const SemaServices& Services);

            bool parseCustomAttributeDecl(hir::DefId AttrDeclDef, const frontend::ast::AttributeDecl& AstDecl, ScopeId Scope);
            std::span<const AppliedAttribute> evalDeclAttributes(hir::DefId TargetDecl, ScopeId LookupScope, std::span<const frontend::ast::Attribute> RawAttrs, std::uint64_t TargetKindBit, std::uint8_t ScopeIndex, bool AllowDeferDependent);
            std::span<const AppliedAttribute> evalSyntaxNodeAttributes(ScopeId LookupScope, std::span<const frontend::ast::Attribute> RawAttrs, std::uint64_t TargetKindBit, std::uint8_t ScopeIndex, bool AllowDeferDependent);
            // 按实例化键深拷贝并求值依赖属性，经 SemaSession::storeInstantiatedAttrs 独立落盘，绝不原地覆写模板定义点 SemDeclHeader::AppliedAttrs。
            std::span<const AppliedAttribute> evaluateDeferredAttributes(hir::DefId InstantiatedDecl, std::span<const AppliedAttribute> TemplateAttrs, ScopeId LookupScope, const hir::MonomorphKey& Subst);

        private:
            SemaSession& Session;
            const SemaServices& Services;
    };

    class BuiltinAttrDecoder final
    {
        public:
            explicit BuiltinAttrDecoder(SemaSession& Session);

            bool decodePreSignatureForDecl(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey, std::span<const AppliedAttribute> Attrs, DeclAttrSummary& OutSummary);
            bool validatePostSignatureContext(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey, const DeclAttrSummary& Summary, const SemaServices& Services);
            bool decodeForFuncType(std::span<const AppliedAttribute> Attrs, bool IsFuncPtrSpelling, hir::AbiKind& OutAbi, bool& OutHasExplicitAbi, core::SourceId Source, core::SourceRange Span);
            bool decodeForLambda(std::span<const AppliedAttribute> Attrs, bool HasCaptures, bool IsComptimeLambda, DeclAttrSummary& OutSummary, core::SourceId Source, core::SourceRange Span);

        private:
            SemaSession& Session;
    };
} // namespace ink::sema
```

---

### arch-sema-decorators

**装饰器四角色执行、`Wrap` 下沉机制与实例化顶层产物登记** `[DONE]`

`DecoratorEngine` 负责 `DecoratorDecl` 校验、展开期角色执行与 Phase 4 静态校验角色执行（规范出处：[`meta-decorator-slots`](../../semantic/08-comptime-and-metaprog.md#meta-decorator-slots)、[`meta-decorator-views`](../../semantic/08-comptime-and-metaprog.md#meta-decorator-views)、[`meta-instantiation-output`](../../semantic/08-comptime-and-metaprog.md#meta-instantiation-output)）：

## 声明期校验规则

1. 按 [`meta-decorator-slots`](../../semantic/08-comptime-and-metaprog.md#meta-decorator-slots) 解析 `MetaOption`，按作用域和角色所选的目标行分别建立 `TargetMaskByScope[ScopeIdx]`。`Member` 的复合类型侧通配项 `TypeMember`、`MemberType` 展开时剔除嵌套接口，接口侧显式指定 `Interface` 与 `DeclScope.Member` 仍可命中。泛型 `DecoratorDecl` 同步冻结 `TemplateSkeleton`，在调用点按模板实参实例化。
2. 按同一规则校验形参模式、首参类型和角色对应的返回类型，选项或声明不合法报 [`INK-S0330`](diagnostics.md#展开属性装饰器与片段-ink-s0300)。
3. 挂载时先匹配作用域和目标，再按实际接收产物的定义体检查成员片段入口，失配或对无体 FFI 不透明类型挂载 `Member` / `Augment` 时在执行前报 [`INK-S0337`](diagnostics.md#展开属性装饰器与片段-ink-s0300)。执行后按 [`meta-quote-splice`](../../semantic/08-comptime-and-metaprog.md#meta-quote-splice) 解析产物并走[声明位置检查](#arch-sema-expand)。挂载掩码不参与筛选生成的声明。例如，向普通结构体写入的 `TypeMember` 片段可含 `interface Inner {}`。

## 展开期执行与 `Wrap` 下沉

- **叠放顺序**：同一声明上多个展开期装饰器按 AST 数组**逆序（从最靠近声明的内层向外层）**执行；前一个 `Member` / `Augment` 注入的成员和基类立即更新骨架，对下一层可见。
- **局部与顶层边界检查**：`TopLevel` 角色挂在局部声明或局部类型（及其嵌套类型）成员上直接报 [`INK-S0332`](diagnostics.md#展开属性装饰器与片段-ink-s0300)；局部目标上的 `Augment` 与 `Wrap` 若返回非空 `topLevel` 片段亦报 [`INK-S0332`](diagnostics.md#展开属性装饰器与片段-ink-s0300)。
- **`Wrap` 下沉转换**：
  1. 校验目标带函数体且非 `__construct__`/`__init__`/`__deinit__`（[`INK-S0335`](diagnostics.md#展开属性装饰器与片段-ink-s0300)）。
  2. 为当前原函数体分配匿名私有 `hir::DefId`（`OriginalImplDef`），保持同作用域、同签名、模板头、`where`、`comptime`、`#[noreturn]` 与 `self`/`super` 上下文，**剥离 `ExplicitInterfaceQualifier` 及 `#[init]`/`#[linkExport]`/`#[virtual]`/`#[override]`/`#[final]` 留在外层**（防止包装显式接口实现时触发 [`INK-S0541`](diagnostics.md#类继承接口与扩展-ink-s0500) 重复显式实现，并确保 `OriginalImplDef` 不进入接口分派表或 `TypeInfo.methods`）。
  3. 构造 `WrapFuncInfo`：
     - `original`：绑定到 `OriginalImplDef`（实例方法自动绑定 `self`）的专用受限 `Code[Expr]`（`SpecialFragmentKind::WrapOriginal`，禁止取址或当值传递，报 [`INK-S0336`](diagnostics.md#展开属性装饰器与片段-ink-s0300)）；
     - `argExprs`：形参包之前的固定非 `self` 形参列表（匿名 `_` 生成卫生占位名，`forward` 自动包 `forward(...)`，在 `CodeFragmentRecord` 中记录 `WrapParamIndex`、`WrapParamName` 与 `WrapParamIsForward`，`SpecialFragmentKind::WrapArgExpr`）；
     - `originalCall`：透传全部已绑定非 `self` 形参槽（含包与包后形参，不重复求值默认实参）的只读完整调用 `Code[Expr]`（`SpecialFragmentKind::WrapOriginalCall`）。
  4. 执行装饰器体，解析返回的 `Code[Stmt]`（或 `FuncWrap.body`）为新的外层函数体并将替换体的展开卫生写入 `SemDeclHeader::BodyHygiene`（使外层裸标识符与原形参、声明名、默认实参的 `Hygiene` 精准分离）；多层 `Wrap` 自底向上记录完整 `LoweredOriginalImplChain` 链并向 `SemFunctionDetail::WrapLayerDepth` 写入层深（供 [`SymbolMangler`](types.md#arch-sema-mangler) 按层号区分各层原实现符号；若宿主为泛型函数，每层 `OriginalImplDef` 同步登记独立 `TemplateSkeleton`）。
  5. 对 [`Wrap`](../../semantic/08-comptime-and-metaprog.md#meta-decorator-slots) 包装的移动赋值方法，检查每层 `WrapOriginal` / `WrapOriginalCall` 时按 [`mem-move-assign`](../../semantic/03-memory-and-ownership.md#mem-move-assign) 核验源实参的绑定来源。以编译器为当前层 `other` 绑定的借用身份为准。改传其他左值或无法证明同源时报 [`INK-S0567`](diagnostics.md#类继承接口与扩展-ink-s0500)。
- **顶层片段归属与实例产物共享**。按 [`meta-instantiation-output`](../../semantic/08-comptime-and-metaprog.md#meta-instantiation-output) 区分定义点和实例化产物。定义点产物追加到定义模块工作队列。实例化期间的顶层片段按以下步骤处理。
  1. `InstanceOutputRegistry` 用驻留的宿主实例键索引 `InstanceOutputPlan`。`OrderedBatches` 按[装饰器访问顺序](../../semantic/08-comptime-and-metaprog.md#meta-expand-order)归并各挂载点的顶层片段，保留各自的卫生与展开路径。首次展开和[缓存命中](generics.md#arch-sema-generics-instantiate)共用计划，不随使用点重新执行装饰器。
  2. 调用 `SemaDriver::enqueueInstanceOutput` 登记 [Phase 4 任务](driver.md#arch-sema-driver)。沿用任务的 `Key` 定位宿主计划。`RequestorModule` 仅用于跟踪触发来源。试探期任务见[候选副作用归属](diagnostics.md#arch-sema-candidate-effects)。
  3. 在宿主定义环境中为计划建立独立的 [`InstanceAuxiliary` 作用域](resolve.md#arch-sema-name-resolve)，以定义模块根为父级。保留各片段的 `BatchHygiene`。上下文经条件、循环、拼接和后续装饰器传递，预登记和追加前检查每个实际顶层项，违规报 [`INK-S0334`](diagnostics.md#展开属性装饰器与片段-ink-s0300) 并定位产物、挂载点与实例化位置。
     - 同次展开的成员或包装体引用辅助声明时，按需展开相关片段并查询声明、签名或求值体，沿用[展开等待与复核](#arch-sema-expansion-recheck)。Phase 4 在该作用域内补齐局部 Phase 1–3 检查，复用按需查询结果。按需读取不得提前提交候选副作用或执行静态校验。
  4. 在同一 `AuxiliaryScope` 内合并所有批次及递归追加的顶层产物，按[容器位置](#arch-sema-decl-position)统一分配 `SemDeclHeader::ExpandedOrder`，嵌套成员在各自容器内编号。`Outputs` 按展开序保存顶层辅助声明的 `DefId`。将宿主信息、`ParentExpansionChain`、`OriginPoint` 及片段内各展开点写入[声明来源](session.md#arch-sema-session)，按[完整声明键](../inkmeta/schema.md#arch-inkmeta-identity)归并。不同装饰器的 `OutputOrdinal` 可相同，不能用它排序或单独去重。
  5. 只有正式出队并通过检查的任务才调用 `commitPlan`，出队按宿主去重。向[启动调度](emission.md#arch-sema-init-order)和[包发布](../inkmeta/schema.md#arch-inkmeta-template)提供 `committedPlans()`，不遍历试探缓存。普通模块的根作用域、重载集、导出表、`HiddenDeclPresence`、扩展索引与待展开名称掩码不接收这些声明。跨包引用见[实例记录](../inkmeta/schema.md#arch-inkmeta-template)。

```cpp
namespace ink::sema
{
    enum class DecoratorRoleKind : std::uint8_t
    {
        StaticValidate = 0, // 省略 role
        Member,
        Augment,
        TopLevel,
        Wrap,
    };

    struct DecoratorDef
    {
            hir::DefId DecoratorDefId;
            DecoratorRoleKind Role = DecoratorRoleKind::StaticValidate;
            bool IsTemplate = false;
            std::array<std::uint64_t, 3> TargetMaskByScope = {}; // [0]=TopLevel, [1]=Member, [2]=Local
            hir::TypeId FirstParamType;
            hir::TypeId ReturnType;
            SemSignatureDetail Signature; // 保存全部装饰器形参（含第 2..N 参命名标签、类型及默认实参 DefaultAst），供调用绑定与 .inkmeta 序列化共用
    };

    // 单个展开期装饰器调用的独立产物批次，确保叠放多个装饰器时各自卫生标记与展开溯源点互不混叠。
    struct DecoratorGeneratedBatch
    {
            HygieneId BatchHygiene;
            ExpansionPoint OriginPoint;
            std::span<const ExpansionPoint> ParentExpansionChain; // 驻留外层位置，含拼接、循环与成员来源
            std::vector<ExpandedBaseItem> AddedBases;
            std::vector<frontend::ast::Decl*> AddedMembers;
            std::vector<frontend::ast::Decl*> AddedTopLevelDecls;
    };

    struct DecoratorExpansionOutput
    {
            std::vector<DecoratorGeneratedBatch> Batches;
            HygieneId WrapBodyHygiene;
            frontend::ast::BlockStmt* ReplacedWrapBody = nullptr;
            std::vector<hir::DefId> LoweredOriginalImplChain;
    };

    struct InstanceOutputPlan
    {
            ModuleId HostDefModule;
            hir::DefId HostDeclDef;
            const hir::MonomorphKey* HostKey = nullptr;
            ScopeId AuxiliaryScope;
            std::vector<DecoratorGeneratedBatch> OrderedBatches;
            std::vector<hir::DefId> Outputs;
    };

    class InstanceOutputRegistry final
    {
        public:
            InstanceOutputPlan& internPlan(const hir::MonomorphKey* HostKey, ModuleId HostDefModule, hir::DefId HostDeclDef);
            const InstanceOutputPlan* findPlan(const hir::MonomorphKey* HostKey) const noexcept;
            void commitPlan(const hir::MonomorphKey* HostKey);
            std::span<const InstanceOutputPlan* const> committedPlans() const noexcept;

        private:
            std::unordered_map<const hir::MonomorphKey*, InstanceOutputPlan> Plans;
            std::vector<const InstanceOutputPlan*> Committed;
    };

    class DecoratorEngine final
    {
        public:
            DecoratorEngine(SemaSession& Session, const SemaServices& Services);

            bool registerDecoratorDecl(hir::DefId DecoDeclDef, const frontend::ast::DecoratorDecl& AstDecl, ScopeId Scope);
            const DecoratorDef* findDecoratorDef(hir::DefId DecoDeclDef) const noexcept; // 委托查询 SemaSession 内存表
            std::expected<const DecoratorDef*, ModuleLoadError> getDecoratorDef(hir::DefId DecoDeclDef); // 支持跨包 .inkmeta 懒解码

            bool applyExpansionDecorators(hir::DefId TargetDecl, ScopeId LookupScope, std::span<const frontend::ast::Decorator> Decorators, bool TargetIsTemplateDef, const hir::MonomorphKey* ActiveHostInstance, ModuleId RequestorModule, DecoratorExpansionOutput& OutOutput);
            bool runStaticValidationDecorator(const StaticValidationItem& Item, const hir::MonomorphKey* ActiveInstance);

        private:
            SemaSession& Session;
            const SemaServices& Services;
    };
} // namespace ink::sema
```

---

### arch-sema-quote-splice

**`quote` 片段构造、多层转义剥离、九类代码槽拼接与动态名解析** `[DONE]`

`QuoteSpliceEngine` 管理全部 `Code[Kind]` 片段记录（持久化存储于 [`SemaSession`](session.md#arch-sema-session) 的 `CodeFragments` 稳定池）及拼接回填流程（规范出处：[`meta-quote-hygiene`](../../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene)、[`meta-quote-splice`](../../semantic/08-comptime-and-metaprog.md#meta-quote-splice)）：

1. **`quote[Kind] { Tokens }` 求值（AST 与无源码 HIR 双入口）**：
   - 若省略 `[Kind]`，必须从期望类型 `Code[Kind]` 唯一推导，缺失报 [`INK-S0350`](diagnostics.md#展开属性装饰器与片段-ink-s0300)。
   - 构造片段时原样保留 `EscapedSpliceGroup`，转义处理交给 [TokenCursor 回放入口](../frontend/parser.md#arch-frontend-cursor)。
   - 按 [`meta-quote-hygiene`](../../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene) 对当前层插值和动态标识符按源码深度优先顺序求值，写入各自 `SubstitutionIndex` 的 `CodeSubstitutionSlot`。两种入口共用下列捕获操作。
     - 对 `$(xs)...` 的片段或类型序列，在构造时读出有序元素并驻留到 `ConstValPool`，保留每个片段的身份与卫生。空序列保留其序列类型。
     - 对普通值 `$(s)`，即使表示为 `SliceView` 也保留其原始存储身份、位置、长度和权限，不读取或提升底层元素。对值中的借用按 [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) 核验寿命和跨帧保存资格，只有在需要运行期值时才执行对应的[物化检查](comptime.md#arch-sema-materialize)。
   - 提供两套入口：① `evaluateQuoteExpr`（源码 AST 路径，同时将词法模板写入 `SemaSession::registerQuoteTemplate`）；② `evaluateQuoteTemplate`（无源码 HIR 路径，供 [`ComptimeEvaluator`](comptime.md#arch-sema-comptime) 执行 [`HirEvalQuoteExpr`](../hir/nodes.md#arch-hir-exprs) 时按 `QuoteTemplateId` + `OrderedArgs` 求值结果直接构造片段，无需回访原始 AST）。
   - 两个入口在发布句柄前共用 `validateQuoteSyntax`。按 [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase) 在活跃求值时对当前层调用 `Parser::parseCodeSlot`，入口由 [`meta-quote-splice`](../../semantic/08-comptime-and-metaprog.md#meta-quote-splice) 选择。用独立的[回放游标](../frontend/parser.md#arch-frontend-cursor)消费模板与已捕获替换槽，仅校验语法，不解析使用点名称，不分配展开标记，也不改写原始 Token 或再次执行插值。无源码求值按[替换所有者映射](../inkmeta/schema.md#arch-inkmeta-quote-owner)恢复所需输入。
   - 通过后记录 `BaseHygiene = HygieneTable::rootHygieneForModule(ConstructModule)` 与当前词法块 `ScopeMark` 链，返回不可变句柄 `CodeFragmentId`。回归覆盖未拼接的 `comptime const broken = quote[CodeKind.Expr] { 1 + };` 在求值时报错，同一片段在未命中分支中不触发本次检查。
2. **拼接解析（`spliceFragmentIntoSlot` / `spliceSequenceIntoSlot`）**：
   - 区分单片 `$(x)` 与序列展开 `$(xs)...`（违约报 [`INK-S0351`](diagnostics.md#展开属性装饰器与片段-ink-s0300) / [`INK-S0352`](diagnostics.md#展开属性装饰器与片段-ink-s0300)），严格遵循 [`meta-quote-splice`](../../semantic/08-comptime-and-metaprog.md#meta-quote-splice) 全部合法非 `Code` 载荷放行规则：除 `Code[ExpectedKind]` 与其序列外，还支持在 `Type`/`Base` 槽中直接插值 `type` 值或 `slice[type]`/`array[type, N]`/类型包序列（如 `tuple[$(Ts)...]`）、在 `Expr` 槽或独立表达式语句 `Stmt` 槽中直接插值编译期常量值、在 `Stmt` 槽中直接插值单个 `Code[Expr]`（如 `$(wrap.originalCall);`），并覆盖 `TemplateParamList`、`ParamList`、`FuncTypeParamList`、`WhereClause`与 `TypeHeadSegment` 中的 `SpliceItem`；`$(xs)...;` 语句包拼接仅记录单个 `ExpansionPointKind::Splice`（不额外叠加 `PackExpansion` 点）。
   - [约束列表拼接](../../semantic/08-comptime-and-metaprog.md#meta-quote-splice)以 [`WhereItem`](../frontend/parser.md#arch-frontend-ast-gaps) 为单位。构造 `fn.whereClause` 时每个谓词片段分别记录 `IsWherePackExpansion`、`WherePackTokenOrdinal` 与 `WherePackSource` / `WherePackSpan`。拼回时将片段解析所得谓词与该项的标记和 `...` 起源（含 `PackExpansionSource`、`PackExpansionSpan`）写回 `ExpandedWhereConstraints`，保留原有顺序、卫生和来源。外层 `IsPackSequence` 只控制片段序列的平铺，空序列不增加项。内层参数包由 [`WhereEvaluator`](generics.md#arch-sema-generics-deduce) 处理。
   - 分配新 `ExpansionMark = HygieneTable::allocateExpansionMark()`，在片段自有 Token 上追加该展开标记；经 [`Parser::parseCodeSlot`](../../../src/include/ink/frontend/parser/parser.h) 按九类 `CodeSlotKind`（`Expr`、`Stmt`、`Decl`、`TypeMember`、`InterfaceMember`、`Param`、`TemplateParam`、`Type`、`Base`）解析为归属 `SemaSession::syntheticAstContext()` 的 AST 子树，使用[回放入口](../frontend/parser.md#arch-frontend-cursor)返回的原始序号与 `SubstitutionOwner` 映射以恢复内嵌的已解析语义值/类型/子片段（子片段保留原 `HygieneId`）。无源码回放先按[替换所有者映射](../inkmeta/schema.md#arch-inkmeta-quote-owner)还原所属片段与槽，`lookupSubstitution` 经[会话登记表](session.md#arch-sema-fragment-owners)同时匹配所有者和下标。
3. **动态标识符解析（`QuoteSpliceEngine::resolveDynamicIdent`）**：
   - 接受 `string`：按[词法标识符规则](../../Ink-Lexical-Rules.md#41-标识符identifier与-nfc-规范化)执行 UTF-8 + `XID_Start`/`XID_Continue` + NFC 校验，拒绝空串、`_` 与关键字（报 [`INK-S0355`](diagnostics.md#展开属性装饰器与片段-ink-s0300)），产出 `CallSite` `core::Name`。
   - [动态成员名](../../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene)取得[带声明身份的记录](reflect.md#arch-sema-reflect-comptime)时，把[隐藏绑定](comptime.md#arch-sema-comptime)传给 `ResolvedDynamicIdent`，置 `IsIdentityMemberRef = true`。对依赖模板宿主的骨架，在当前实例中解析其原声明。仅对字符串走上文的按名路径。
   - 用[成员访问脱糖](check.md#arch-sema-desugar)确定的接收者类型校验宿主，如 `p->$#(info)` 使用解引用后的类型。按 [`meta-quote-hygiene`](../../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene) 比对原声明、宿主及实例键，绑定失败（如 `boxI32.$#(typeInfo(Box[bool]).fields[0])`）报 [`INK-S0356`](diagnostics.md#展开属性装饰器与片段-ink-s0300)。命中后跳过按名查找，交由 [`VisibilityChecker`](resolve.md#arch-sema-name-resolve) 核对模块可见性，同时拦截对显式接口实现的直接调用（[`INK-S0542`](diagnostics.md#类继承接口与扩展-ink-s0500)）以及常规语义禁止的直接生命周期方法调用。

```cpp
namespace ink::sema
{
    // CodeFragmentId 唯一定义位于 sema/session/sema_ids.h（见 session.md#arch-sema-session）。

    enum class SpecialFragmentKind : std::uint8_t
    {
        Normal = 0,
        WrapOriginal,
        WrapOriginalCall,
        WrapArgExpr,
    };

    struct CodeSubstitutionSlot
    {
            std::uint32_t SlotIndex = 0; // 统一深度优先下标，同时覆盖 $(...) 与 $#(...)
            bool IsDynamicIdent = false;
            bool IsPackSequence = false;
            hir::TypeId PayloadType;
            hir::ConstValId CapturedPayload;
    };

    // 定义于 sema/session/sema_records.h（纯数据记录头，供 SemaSession 稳定 deque 与 expand 共用）。
    struct CodeFragmentRecord
    {
            CodeFragmentId Id;
            std::uint32_t SubstitutionOwner = 0;
            frontend::ast::CodeSlotKind Kind = frontend::ast::CodeSlotKind::Expr;
            SpecialFragmentKind SpecialKind = SpecialFragmentKind::Normal;
            bool IsWherePackExpansion = false; // 仅作为 where 项拼回时使用
            std::uint32_t WherePackTokenOrdinal = frontend::tokenizer::Token::InvalidPrePruneOrdinal;
            core::SourceId WherePackSource;
            core::SourceRange WherePackSpan;
            hir::DefId BoundWrapTargetDef; // WrapOriginal / WrapOriginalCall / WrapArgExpr 时有效
            std::uint32_t WrapParamIndex = 0; // 仅 WrapArgExpr 有效
            core::Name WrapParamName = core::NAME_None; // 仅 WrapArgExpr 有效
            bool WrapParamIsForward = false; // 仅 WrapArgExpr 有效
            HygieneId BaseHygiene;
            core::SourceId OriginSource;
            core::SourceRange OriginSpan;
            std::span<const frontend::ast::QuoteToken> Tokens;          // 经 SemaSession::hirArena().copySlice 持久化分配
            std::span<const CodeSubstitutionSlot> Substitutions;        // 经 SemaSession::hirArena().copySlice 持久化分配
    };

    struct SplicedCodeSlot
    {
            frontend::parser::ParsedCodeSlot Slot;
            HygieneId AppliedHygiene;
            CodeFragmentId OriginFragment; // 逐项恢复约束标记和起源
    };

    struct ResolvedDynamicIdent
    {
            bool IsIdentityMemberRef = false;
            core::Name Name = core::NAME_None;
            hir::DefId BoundMemberDef;
            hir::TypeId BoundOwnerType; // 反射信息项绑定的具体宿主类型（用于拦截跨泛型实例错配访问）
            const hir::MonomorphKey* BoundOwnerInstance = nullptr;
            HygieneId ResultHygiene;
    };

    class QuoteSpliceEngine final
    {
        public:
            QuoteSpliceEngine(SemaSession& Session, const SemaServices& Services);

            ExpansionResult<CodeFragmentId> evaluateQuoteExpr(const frontend::ast::QuoteExpr& QuoteAst, std::optional<frontend::ast::CodeSlotKind> ExpectedKind, ScopeId ConstructScope, HygieneId ConstructHygiene);
            std::optional<core::Diagnostic> validateQuoteSyntax(const CodeFragmentRecord& Fragment);
            // 与源码入口共用捕获逻辑。Allocs 供读取待展开的序列和检查普通借用使用。
            ExpansionResult<CodeFragmentId> evaluateQuoteTemplate(std::uint32_t SessionQuoteTemplateId, std::span<const struct ComptimeValue> EvaluatedOrderedArgs, std::span<const hir::TypeId> ArgTypes, const class ComptimeAllocTable& Allocs, core::SourceId EvalSource, core::SourceRange EvalSpan);
            const CodeFragmentRecord& getFragment(CodeFragmentId Id) const noexcept; // 委托读取 SemaSession 持久片段池

            std::expected<SplicedCodeSlot, core::Diagnostic> spliceFragmentIntoSlot(CodeFragmentId Fragment, frontend::ast::CodeSlotKind TargetSlot, ModuleId ExpansionModule, HygieneId ExpansionSiteBase, core::SourceId TriggerSource, core::SourceRange TriggerSpan);
            std::expected<std::vector<SplicedCodeSlot>, core::Diagnostic> spliceSequenceIntoSlot(hir::ConstValId SequenceVal, hir::TypeId SequenceType, frontend::ast::CodeSlotKind TargetSlot, ModuleId ExpansionModule, HygieneId ExpansionSiteBase, core::SourceId TriggerSource, core::SourceRange TriggerSpan);

            // 查找当前 ParsedCodeSlot::SubstitutionOwner 对应的已捕获替换值。
            const CodeSubstitutionSlot* lookupSubstitution(std::uint32_t SubstitutionOwner, std::uint32_t SubstitutionIndex) const noexcept;
            ExpansionResult<ResolvedDynamicIdent> resolveDynamicIdent(const frontend::ast::Expr& NameExpr, bool AllowReflectionInfo, ScopeId UseScope, HygieneId UseHygiene);

        private:
            SemaSession& Session;
            const SemaServices& Services;
    };
} // namespace ink::sema
```
