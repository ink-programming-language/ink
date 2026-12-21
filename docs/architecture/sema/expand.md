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
   - 跳过尚未展开的 `ComptimeDeclIf`、`ComptimeDeclFor`、`SpliceDecl` 及带 `DynamicIdentExpr` 名称的声明，但将其静态可预见名或通配标记登记入 `LexicalScopeNode::PendingExpansions`（供模板定义点 [`gen-dependent-lookup`](../../semantic/07-generics.md#gen-dependent-lookup) 判定依赖性）。
   - 对 `AttributeDecl` 在作用域中登记单一声明实体，并将伴生记录结构体 `DefId` 记录于 `AttributeDef::CompanionRecordStructDef`（二者共用同一词法符号入口而不重复调用 `declareSymbol`，避免触发 [`INK-S0210`](diagnostics.md#名称解析作用域与可见性-ink-s0200)）。
   - **参数/模板参数/`where` 拼接前置展开（只读 AST 不变）**：若声明带有 `TemplateParamList`、`ParamList` 或 `WhereClause` 中的 `SpliceItem`（且非依赖模板参数），先在 Phase 1 经 `QuoteSpliceEngine` 展开对应槽位（`TemplateParam`/`Param`/`Expr`），并将展开后的切片持久化记录于 `ExpandedContainer` 或 `TemplateSkeleton`（绝不原地修改只读原始 AST）；若处于泛型模板定义点且拼接表达式依赖模板参数，保留至实例化点再展开。
   - 若容器带有 `BaseClause` 且**不处于泛型模板定义点**：在 Phase 1 展开 `ComptimeBaseIf` 与基类拼接项，将展开后的每一 `BaseType*` 连同其 `HygieneId` 与 `ExpansionChain` 写入 `ExpandedContainer::ExpandedBases`；**若所在容器为泛型模板定义点（`InsideTemplateDef == true`），严禁在定义点展开任何 `ComptimeBaseIf`（即使条件非依赖如 `comptime if (true)`），全部冻结留至 `expandInstantiatedContainer` 展开**（严格遵循 [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase) 与 [`TemplatePhase1Checker`](generics.md#arch-sema-generics-phase1)）。
3. **第二趟：依赖驱动不动点与尾部遍历工作循环**（整体在 [`ExpansionDeferTrap`](query.md#arch-sema-query) 保护下运行并受 `ComptimeMaxSteps` 约束）：
   - 按源码位置依次处理当前队列项；遇到因前向引用尚未展开拼接/生成声明而返回 `LookupOutcomeKind::DependsOnPendingExpansion` 时，向 `QueryEngine` 标记当前查询帧暂挂（不投毒缓存）并延迟至下一轮重扫直至不动点：
     1. **非依赖属性求值与按需元声明登记**：调用 `AttributeResolver::evalDeclAttributes` / `evalSyntaxNodeAttributes` 求值已登记声明及非 `DefId` 语法节点（`ImportDecl`、`ComptimeDeclIf`/`For`/`Block`、`SpliceDecl`）上的非依赖属性（`#[allow(...)]` 立即压入 [`LintScopeStack`](diagnostics.md#arch-sema-lint-allow)）；若属性路径或装饰器路径前向引用同模块/同 SCC 尚未遍历到的 `AttributeDecl` 或 `DecoratorDecl`，立即经 [`QueryEngine`](query.md#arch-sema-query) 按需触发 `AttributeDefRegister` / `DecoratorDefRegister`（循环依赖报 [`INK-S0152`](diagnostics.md#模块导入与查询环-ink-s0100)）。
     2. **声明级 `ComptimeDeclIf`**：若 `InsideTemplateDef == true`，无论条件是否依赖模板参数（包括 `comptime if (true)`），一律冻结为 `PendingExpansion` 不进入分支体；否则仅对条件求值（经 `TypeChecker::checkExpr` + `ComptimeEvaluator`），命中的分支原位展开其 `${ Decl* }` 或 `SpliceDecl` 并向上透传内部 `ExpandDeclControlResult`（支撑嵌套 `comptime if` 内执行 `comptime break`/`comptime continue` 跳出外层 `comptime for`），未命中分支跳过语义检查。
     3. **声明级 `ComptimeDeclFor`**：若 `InsideTemplateDef == true`，无论迭代源是否依赖模板参数，一律冻结为 `PendingExpansion`；否则按 [`ct-for`](../../semantic/08-comptime-and-metaprog.md#ct-for) 路径 A 或经典计数头迭代展开各轮：每轮创建独立的 [`ScopeKind::ComptimeDeclForIter`](resolve.md#arch-sema-name-resolve) 作用域并登记当轮循环变量的合成 `comptime const` 快照 `DefId`（值写入 `SemaSession::registerComptimeConstVal`），使本轮展开声明的名称仍登记入 `Record.ContainerScope`、而其 `SemDeclHeader::LexicalScope` 精确指向当轮 `IterScope`；每轮压入 `ExpansionPoint{ComptimeForIter, ..., OutputOrdinal}`，借助本次容器展开的**局部栈帧 `LabelScopeStack`**（而非 `DeclExpander` 跨容器共享成员，防止嵌套容器或重入 `declShape` 污染外层标签）处理带标签的 `ComptimeBreakDecl` / `ComptimeContinueDecl` 并受 `ComptimeMaxSteps` 约束（非法迭代源或越界跳转报 [`INK-S0780`](diagnostics.md#表达式转换调用与控制流-ink-s0700) / [`INK-S0781`](diagnostics.md#表达式转换调用与控制流-ink-s0700)）。
     4. **动态声明名 `$#(Expr)` 与 `SpliceDecl`**：若 `InsideTemplateDef == true` 且表达式依赖模板参数，统一冻结写入 `DeferredPendingDecls` 留待 `expandInstantiatedContainer` 展开；否则调用 `QuoteSpliceEngine` 求值名称或代码片段，验证目标槽位种类（`Decl` / `TypeMember` / `InterfaceMember`）并原位平铺新声明，按每个 `SplicedCodeSlot` 独立保留其 `AppliedHygiene` 并追加 `ExpansionPoint{Splice, ...}`。
     5. **嵌套容器先完整展开（含其自身宿主装饰器）**：若某项是复合类型、接口或 `extend` 容器 `S`，递归进入 `ExpandDeclScope(S)`——在 `S` 自身的 `ExpandDeclScope(S)` 内部先展开 `S` 内部当前可确定的手写/条件/循环/拼接成员，**再于 `S` 标记 `ExpansionCompleted = true` 并分配 `ExpandedOrder` 之前**，在 `ExpandDeclScope(S)` 内部执行挂载在 `S` 自身上的展开期装饰器（`Member` / `Augment` / `TopLevel`）并继续展开 `S` 自追加的成员队列至不动点（仅将 `S` 产生的 `TopLevel` 产物挂回外层模块工作队列末尾），保证任何时刻调用 `declShape(S)` 均观测到含宿主自身装饰器产物的完整成员集合，严格符合 [`meta-expand-order`](../../semantic/08-comptime-and-metaprog.md#meta-expand-order)。
     6. **泛型模板定义点装饰器与骨架固化**：若声明自带 `TemplateHeader`，先展开非依赖模板参数/`where` 拼接，再在定义点执行一次挂载在模板自身上的展开期装饰器（实参须非依赖，依赖则报 [`INK-S0331`](diagnostics.md#展开属性装饰器与片段-ink-s0300)），把定义点注入的成员/基类批次持久化记录于 `TemplateSkeleton` 与 `ExpandedContainer`（**绝不原地修改只读原始 AST**）；模板容器内带有依赖实参的成员装饰器一律暂存至 `DeferredPendingDecls` 留待 `expandInstantiatedContainer` 执行；对模板函数经 `@wrap` 下沉产生的各层泛型 `OriginalImplDef` 同步构建并注册独立 `TemplateSkeleton`；随后调用 [`TemplatePhase1Checker::checkTemplateDefinition`](generics.md#arch-sema-generics-phase1) 固化 `TemplateSkeleton`。
     7. **非容器声明展开期装饰器与尾部追加**：对普通函数、字段、变量或外部 `TopLevel` / `Wrap` 装饰器**由内向外（自底向上）**逐一调用 `DecoratorEngine::applyExpansionDecorators`，将每个宿主+装饰器的生成产物以独立 `DecoratorGeneratedBatch`（保留各自 `BatchHygiene` 与 `OriginPoint`）记录在归属缓冲区并**追加到目标容器工作队列末尾**（尾部顺序遍历，不中途抢占同级手写声明序，满足 [`meta-expand-order`](../../semantic/08-comptime-and-metaprog.md#meta-expand-order)），直至工作队列清空。
4. **声明位置合法性检查（[`basic-decl-context`](../../semantic/01-basic-concepts.md#basic-decl-context)）**：
   - `DeclExpander::validateDeclContextRules` 公开复用于顶层/成员展开与 [`TypeChecker`](check.md#arch-sema-typecheck) 局部块（`DeclContainerKind::LocalBlock`）声明检查：`EnumCaseDecl` 仅限 `enum` 主定义（[`INK-S0301`](diagnostics.md#展开属性装饰器与片段-ink-s0300)）；`enum` 禁实例字段（[`INK-S0302`](diagnostics.md#展开属性装饰器与片段-ink-s0300)）；局部类型及其嵌套类型禁运行期 `static var`/`static const`（[`INK-S0303`](diagnostics.md#展开属性装饰器与片段-ink-s0300)；`IsComptimeOnly` 类型的运行期静态字段与非泛型 `#[reflect]` 禁令在 Phase 2 算出 `TypeFlags` 后由 [`NominalChecker`](types.md#arch-sema-nominal-hierarchy) 复核）；`LocalBlock` 允许局部变量、`comptime var`/`comptime const`、局部函数/复合类型/接口/类型别名并拒绝 `extend`、`attribute`、`decorator`、`static` 与 `import`；顶层/成员 `comptime const` 必带初值、`comptime var` 仅限局部与循环头（[`INK-S0304`](diagnostics.md#展开属性装饰器与片段-ink-s0300)、[`INK-S0305`](diagnostics.md#展开属性装饰器与片段-ink-s0300)）；非 `#[linkImport]` 运行期全局/静态变量缺少初始化器报 [`INK-S0307`](diagnostics.md#展开属性装饰器与片段-ink-s0300)；任意声明位置首尾 `__` 且长度 ≥ 5 的标识符须属已知协议名且位于合法宿主（[`INK-S0306`](diagnostics.md#展开属性装饰器与片段-ink-s0300)）。
5. **分配确定性 `ExpandedOrder`**：利用每宿主/每装饰器的独立归属缓冲区，严格按 [`meta-expand-order`](../../semantic/08-comptime-and-metaprog.md#meta-expand-order) 规范顺序（手写与原位展开项 → 内层成员先于宿主装饰器 → 按源码宿主序依次归并装饰器追加项）编号 `0, 1, 2, ...`，彻底与跨类型 `declShape(B)` 按需触发顺序解耦。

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

    struct ExpandedContainer
    {
            hir::DefId ContainerDef;
            const hir::MonomorphKey* InstanceKey = nullptr;
            DeclContainerKind Kind = DeclContainerKind::ModuleTopLevel;
            ScopeId ContainerScope;
            std::vector<hir::DefId> OrderedDecls;
            std::vector<ExpandedBaseItem> ExpandedBases;
            std::vector<const frontend::ast::Param*> ExpandedParams;
            std::vector<const frontend::ast::TemplateParam*> ExpandedTemplateParams;
            std::vector<const frontend::ast::Expr*> ExpandedWhereConstraints;
            std::vector<const frontend::ast::Decl*> DeferredPendingDecls;
            std::vector<const frontend::ast::ComptimeBlockDecl*> DeclComptimeBlocks;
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
   - 校验所有形参具名、非引用、非 `forward`、非参数包（[`INK-S0314`](diagnostics.md#展开属性装饰器与片段-ink-s0300)），建立伴生记录 `struct` `CompanionRecordStructDef`：非泛型属性同步驻留 `MetaRecordType`（`AttrRetentionKind::Comptime` 标记 `IsComptimeOnly`、`AttrRetentionKind::Runtime` 标记运行期只读记录并在 Phase 2 核验 [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) 只读共享物化准入）；**泛型 `AttributeDecl` 在定义点置 `MetaRecordType` 为无效 `TypeId`，延迟至每个具体属性实例化时再驻留具体伴生记录类型并校验 `ct-materialize`**（若 `AttributeDecl` 标有 `#[reflect]`，同步传播至其伴生 `struct`）。按 [`attr-runtime-tag`](../../semantic/08-comptime-and-metaprog.md#attr-runtime-tag)，`AttrRetentionKind::Runtime` 与 `AttrRetentionKind::Comptime` 的伴生 `struct` 均合成保留全部形参及默认值的构造器（含带默认值的 `const` 字段，例外于普通 `struct` 的 [`init-default-synth`](../../semantic/04-calls-and-lifecycle.md#init-default-synth) 排除规则；其中 `AttrRetentionKind::Comptime` 的合成构造器为 `comptime func __construct__`）。
3. **挂载与求值（`AttributeResolver::evalDeclAttributes` / `evalSyntaxNodeAttributes`）**：
   - 解析 `MetaPath`：仅允许模块限定路径，拒绝 `using` 别名（[`INK-S0320`](diagnostics.md#展开属性装饰器与片段-ink-s0300)）。
   - 校验按作用域索引的 `TargetMaskByScope[ScopeIdx]` 匹配（[`INK-S0321`](diagnostics.md#展开属性装饰器与片段-ink-s0300)），按解析后 `AttrDefId`（无视导入别名和模板实参）检查 `IsRepeatable`（[`INK-S0322`](diagnostics.md#展开属性装饰器与片段-ink-s0300)）。多变体 `EnumCaseDecl` 将每个属性复制关联至各个变体；无 `DefId` 的语法节点（`ImportDecl`、`ComptimeDeclIf`/`For`/`Block`、`ComptimeBlockStmt`、`SpliceDecl`、`FuncType`、`LambdaExpr`）经 `evalSyntaxNodeAttributes` 求值并按需压入 `AllowScopeGuard`。
   - 对泛型 `AttributeDecl`，即使值实参依赖模板参数而延迟求值，仍须尽可能解析非依赖模板实参写入 `AttrInstanceKey`（满足 [`meta-reflect-attribute`](../../semantic/10-reflection.md#meta-reflect-attribute) 对未求值属性的类型身份查询）。
   - 若实参依赖尚未代入的模板参数且 `AllowDeferDependent == true`：保留 `IsEvaluated = false` 与原始语法节点，推迟至实例化点求值。
   - 否则按 [`OverloadResolver`](check.md#arch-sema-overload) 绑定位置/命名实参与默认实参并经 `ComptimeEvaluator` 求值：
     - 内置属性写入 `EvaluatedArgs`（`#[tag(IntType)]` 仅接受单个位置实参）；
     - 自定义属性按已补齐默认值的字段构造记录值并存入只读记录槽 `ReadonlyRecordSlotId`（供 [`AttrInfo.asRecord[T]`](reflect.md#arch-sema-reflect-comptime) 借用，不从公开字段反拼）；`AttrRetentionKind::Runtime` 额外经 `ValueMaterializer` 校验实际值可物化并生成只读静态 Tag 常量。
4. **内建属性两段式解码与上下文校验（`BuiltinAttrDecoder`）**：
   - **前签名解码（`decodePreSignatureForDecl`）**：经 `QueryGuard(BuiltinAttrDecode, TargetDecl, InstanceKey)` 驱动（供 Phase 1 `@wrap`/同 SCC `#[init]` 过滤与 Phase 2 签名解析前使用），扫描 `BuiltinKind != BuiltinAttrKind::None` 的已求值属性，校验参数值域（如 `"C"`、2 的幂且 `<= Target.maxAlignment()`、`#[inline]` 三值、内置整数 `#[tag]`）、互斥关系（`#[packed]` 类型本身及其实例字段与 `#[align]` 互斥，但 `#[packed]` 类型的 `static` 字段允许标注 `#[align(N)]`；`#[linkImport]` 与 `#[linkExport]`、`#[inline("always")]` 与 `#[cold]`、`#[init]` 与 `#[abi]`/`#[linkImport]`/`#[linkExport]`/`#[noreturn]` 互斥）及声明壳级语法条件（违者报 [`INK-S0323`](diagnostics.md#展开属性装饰器与片段-ink-s0300)），并按 `InstantiatedDeclKey{TargetDecl, InstanceKey}` 存入 [`SemaSession::storeDeclAttrSummary`](session.md#arch-sema-session)（托管于 `sema_records.h` 完整定义的稳定 `std::deque<DeclAttrSummary>` 而非 `HirArena`，确保泛型实例的依赖内建属性如 `#[align(N)]` / `#[tag(T)]` 不污染模板定义点）。
   - **后签名语义上下文校验（`validatePostSignatureContext`）**：在 Phase 2 完成 `DeclSignature`、`ClassOrInterfaceHierarchy` 与 `NominalInfoBuild` 后执行，校验依赖已定型签名或继承层级的规则（如 `#[init]` 必为无参返回 `void` 的非泛型非 `comptime` 顶层函数、`#[mutable]` 仅允许标注非引用值字段、`#[final]` 方法必为类虚方法、`#[abi("C")]` 禁用于变量等，见 [`attr-model`](../../semantic/08-comptime-and-metaprog.md#attr-model)，违者报 [`INK-S0323`](diagnostics.md#展开属性装饰器与片段-ink-s0300)）。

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

1. 解析 `MetaOption`（`target` 必填、可选 `scope`、生成型必填 `role`，禁止 `retention`/`repeatable`），拒绝 `MetaTarget.Decorator`/`FuncType`/`Import`/`EnumCase`/`Lambda`/`Attribute`（通配目标集合亦自动剔除 `Attribute` 与 `EnumCase`）；仅 `Wrap` 允许 `FuncBody`；按每个合法作用域槽独立填充 `TargetMaskByScope[ScopeIdx]`（其中 `DecoratorRoleKind::Member` 在 `Member` 槽中严格剔除嵌套 `Interface`，仅允许复合类型与接口分侧匹配）；声明期同步校验 `DecoratorRoleKind::TopLevel` 不可仅限定局部作用域或仅针对局部目标（违者报 [`INK-S0330`](diagnostics.md#展开属性装饰器与片段-ink-s0300)）。支持泛型 `DecoratorDecl`（`IsTemplate == true` 时同步冻结其 `TemplateSkeleton`，调用点按模板实参实例化后执行）。
2. 校验**全部**装饰器形参均不可为 `forward`，且首参不可有默认值、不可为形参包，类型精确匹配 `DecoratorRole` 与目标集合允许的首参类型（`Wrap` 仅 `WrapFuncInfo`；其他角色按目标类别匹配 `DeclInfo` 或专用 `*DeclInfo` / `*Info`）。
3. 校验返回类型与 `DecoratorRole` 一一匹配（静态校验 `void`、`Member` 按复合类型侧/接口侧分别返回 `Code[TypeMember]`/`Code[InterfaceMember]` 禁止混排且 `TypeMember` 禁止包含嵌套 `interface`、`Augment` 返回 `TypeAugment`/`InterfaceAugment`、`TopLevel` 返回 `Code[Decl]`、`Wrap` 返回 `Code[Stmt]`/`FuncWrap`）。违反报 [`INK-S0330`](diagnostics.md#展开属性装饰器与片段-ink-s0300)（挂载目标或作用域失配，含对 FFI 不透明类型挂载 `Member`/`Augment`，报 [`INK-S0337`](diagnostics.md#展开属性装饰器与片段-ink-s0300)）。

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
- **实例化期顶层产物去重、跨包缓存命中重放与隔离（`ModuleInstantiationRegistry`）**：
  - 按 `(RequestorModule, HostMonomorphKey, DecoratorExpansionPathBytes, OutputOrdinal)` 去重（以完整 `DecoratorExpansionPath` 而非单一序号建键，区分同一实例不同成员或 `comptime for` 不同轮次上的装饰器）。
  - 首次实例化共享泛型类型/函数时，将触发顶层产物生成的全部展开期装饰器描述（`DeferredInstanceTopLevelDecorator`）登记到该共享实例；后续另一请求模块在实例化缓存命中该共享实例时，直接遍历其登记列表为新请求模块重放并补齐专属顶层声明（如 `@register` 生成的 `#[init]` 钩子）。**跨包 `.inkmeta` 缓存命中回源重放**：若本包 `C` 命中上游包 `B` 的 `.inkmeta` 缓存实例 `InstanceTypeRef` 且其标记 `HasDeferredTopLevelOutputs == true`（内存 `InstanceTopLevelDecorators` 中尚无条目），`replayTopLevelDecoratorsForCachedInstance` 复用包 `B` 的布局/虚表缓存，同时经 `SemaSession::getTemplateSkeleton` 从模板定义包 `A` 的 `.inkmeta` 加载 `TemplateHeaderRecord` / `TemplateAstBody` 提取并重放其顶层产物装饰器，以原始 AST 批次登记入 `ModuleInstantiationRegistry` 并推入 `SemaDriver::enqueueRequestorTopLevelOutput` 为 `RequestorModule = C` 生成专属顶层产物（参见 [`inkmeta/schema.md`](../inkmeta/schema.md#arch-inkmeta-reuse)）。
  - 严禁共享泛型实例的成员或函数体反向依赖请求模块专属顶层产物而改变语义（违反报 [`INK-S0333`](diagnostics.md#展开属性装饰器与片段-ink-s0300)，遵循 [`meta-instantiation-output`](../../semantic/08-comptime-and-metaprog.md#meta-instantiation-output)）。
  - 全部实例化顶层产物追加在请求模块定义点展开声明之后，按 `encode(HostDefModulePath) || encode(HostFullDeclPath) || be32(DecoratorVisitOrdinal) || be32(OutputOrdinal)` 的无符号字节字典序升序排列（两项序号均采用**大端 4 字节无符号整数**编码，确保字节字典序与数值全序严格一致，[`meta-instantiation-output`](../../semantic/08-comptime-and-metaprog.md#meta-instantiation-output)）。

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

    class ModuleInstantiationRegistry final
    {
        public:
            struct DeferredInstanceTopLevelDecorator
            {
                    hir::DefId TargetMemberDef;
                    std::vector<std::uint8_t> DecoratorExpansionPathBytes;
                    std::uint32_t DecoratorVisitOrdinal = 0;
                    const frontend::ast::Decorator* AstDecorator = nullptr;
                    ScopeId LookupScope;
            };

            // 暂存等待 Phase 4 按局部 Phase 1-3 管线展开的请求模块顶层原始 AST 批次。
            struct PendingTopLevelAstBatch
            {
                    ModuleId RequestorModule;
                    ModuleId HostDefModule;
                    hir::DefId HostDeclDef;
                    const hir::MonomorphKey* HostInstanceKey = nullptr;
                    std::vector<std::uint8_t> DecoratorExpansionPathBytes;
                    std::uint32_t DecoratorVisitOrdinal = 0;
                    HygieneId BatchHygiene;
                    ExpansionPoint OriginPoint;
                    std::vector<frontend::ast::Decl*> RawTopLevelDecls;
            };

            struct TopLevelOutputRecord
            {
                    ModuleId RequestorModule;
                    ModuleId HostDefModule;
                    hir::DefId HostDeclDef;
                    const hir::MonomorphKey* HostInstanceKey = nullptr;
                    std::vector<std::uint8_t> DecoratorExpansionPathBytes;
                    std::uint32_t DecoratorVisitOrdinal = 0;
                    std::uint32_t OutputOrdinal = 0;
                    hir::DefId GeneratedTopLevelDef;
                    std::vector<std::uint8_t> SortKeyBytes;
            };

            void registerInstanceTopLevelDecorator(const hir::MonomorphKey* HostInstance, DeferredInstanceTopLevelDecorator Entry);
            std::span<const DeferredInstanceTopLevelDecorator> topLevelDecoratorsForInstance(const hir::MonomorphKey* HostInstance) const noexcept;
            bool hasOutputFor(ModuleId RequestorModule, const hir::MonomorphKey& HostInstance, std::span<const std::uint8_t> DecoratorExpansionPathBytes) const noexcept;
            std::uint32_t registerPendingTopLevelBatch(PendingTopLevelAstBatch Batch);
            const PendingTopLevelAstBatch& pendingTopLevelBatch(std::uint32_t BatchIndex) const noexcept;
            bool recordOutput(TopLevelOutputRecord Record);
            std::vector<hir::DefId> sortedOutputsForModule(ModuleId RequestorModule) const;

        private:
            std::unordered_map<const hir::MonomorphKey*, std::vector<DeferredInstanceTopLevelDecorator>> InstanceTopLevelDecorators;
            std::deque<PendingTopLevelAstBatch> PendingTopLevelBatches;
            std::unordered_map<std::uint32_t, std::vector<TopLevelOutputRecord>> OutputsByRequestor;
    };

    class DecoratorEngine final
    {
        public:
            DecoratorEngine(SemaSession& Session, const SemaServices& Services);

            bool registerDecoratorDecl(hir::DefId DecoDeclDef, const frontend::ast::DecoratorDecl& AstDecl, ScopeId Scope);
            const DecoratorDef* findDecoratorDef(hir::DefId DecoDeclDef) const noexcept; // 委托查询 SemaSession 内存表
            std::expected<const DecoratorDef*, ModuleLoadError> getDecoratorDef(hir::DefId DecoDeclDef); // 支持跨包 .inkmeta 懒解码

            bool applyExpansionDecorators(hir::DefId TargetDecl, ScopeId LookupScope, std::span<const frontend::ast::Decorator> Decorators, bool TargetIsTemplateDef, const hir::MonomorphKey* ActiveHostInstance, ModuleId RequestorModule, DecoratorExpansionOutput& OutOutput);
            bool replayTopLevelDecoratorsForCachedInstance(const hir::MonomorphKey* HostInstance, ModuleId RequestorModule);
            bool runStaticValidationDecorators(hir::DefId TargetDecl, const hir::MonomorphKey* ActiveInstance, std::span<const frontend::ast::Decorator> Decorators, ScopeId LookupScope);

        private:
            SemaSession& Session;
            const SemaServices& Services;
    };
} // namespace ink::sema
```

---

### arch-sema-quote-splice

**`quote` 片段构造、多层转义剥离、九类代码槽拼接与动态名解析** `[DONE]`

`QuoteSpliceEngine` 管理全部 `Code[Kind]` 片段记录（持久化存储于 [`SemaSession`](session.md#arch-sema-session) 的 `CodeFragments` 稳定池）及拼接回填流程（规范出处：[`meta-quote-hygiene`](../../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene)、[`meta-quote-splice`](../../semantic/08-comptime-and-metaprog.md#meta-quote-splice)；`QuoteToken` 转义单次剥离单一事实来源见 [`frontend/parser.md`](../frontend/parser.md#arch-frontend-ast-gaps)）：

1. **`quote[Kind] { Tokens }` 求值（AST 与无源码 HIR 双入口）**：
   - 若省略 `[Kind]`，必须从期望类型 `Code[Kind]` 唯一推导，缺失报 [`INK-S0350`](diagnostics.md#展开属性装饰器与片段-ink-s0300)。
   - **严禁重复剥离 `$`**：遵循 [`frontend/parser.md`](../frontend/parser.md#arch-frontend-ast-gaps)，`QuoteTokenKind::EscapedSpliceGroup` 保存原始连续 `$` 总数（`DollarCount >= 2`），且仅在拼接回放阶段由 `TokenCursor::appendQuoteTokens` 执行唯一一次 `DollarCount - 1` 剥离；`QuoteSpliceEngine` 在构造片段时**原样保留 `EscapedSpliceGroup` 不减 1**。
   - 按源码深度优先出现顺序统一求值 `QuoteTokenKind::Splice`（`$(x)` / `$(xs)...`）与 `QuoteTokenKind::DynamicIdent`（`$#(name)`），写入对应 `SubstitutionIndex` 的 `CodeSubstitutionSlot`；其中若捕获值为编译期序列视图（`ComptimeValueKind::SliceView`），必须在构造 `quote` 时立即深拷贝快照其元素到 `ConstValPool` 的不可变 `ComptimeReadonlySlot` 中，防止外层装饰器局部 `List` 或栈帧退栈后序列悬垂。
   - 提供两套入口：① `evaluateQuoteExpr`（源码 AST 路径，同时将词法模板写入 `SemaSession::registerQuoteTemplate`）；② `evaluateQuoteTemplate`（无源码 HIR 路径，供 [`ComptimeEvaluator`](comptime.md#arch-sema-comptime) 执行 [`HirEvalQuoteExpr`](../hir/nodes.md#arch-hir-exprs) 时按 `QuoteTemplateId` + `OrderedArgs` 求值结果直接构造片段，无需回访原始 AST）。
   - 记录 `BaseHygiene = HygieneTable::rootHygieneForModule(ConstructModule)` + 当前词法块 `ScopeMark` 链，返回不可变句柄 `CodeFragmentId`。
2. **拼接解析（`spliceFragmentIntoSlot` / `spliceSequenceIntoSlot`）**：
   - 区分单片 `$(x)` 与序列展开 `$(xs)...`（违约报 [`INK-S0351`](diagnostics.md#展开属性装饰器与片段-ink-s0300) / [`INK-S0352`](diagnostics.md#展开属性装饰器与片段-ink-s0300)），严格遵循 [`meta-quote-splice`](../../semantic/08-comptime-and-metaprog.md#meta-quote-splice) 全部合法非 `Code` 载荷放行规则：除 `Code[ExpectedKind]` 与其序列外，还支持在 `Type`/`Base` 槽中直接插值 `type` 值或 `slice[type]`/`array[type, N]`/类型包序列（如 `tuple[$(Ts)...]`）、在 `Expr` 槽或独立表达式语句 `Stmt` 槽中直接插值编译期常量值、在 `Stmt` 槽中直接插值单个 `Code[Expr]`（如 `$(wrap.originalCall);`），并覆盖 `TemplateParamList`、`ParamList`、`FuncTypeParamList`、`WhereClause`（支持 `IsWherePackExpansion`）与 `TypeHeadSegment` 中的 `SpliceItem`；`$(xs)...;` 语句包拼接仅记录单个 `ExpansionPointKind::Splice`（不额外叠加 `PackExpansion` 点）。
   - 分配新 `ExpansionMark = HygieneTable::allocateExpansionMark()`，在片段自有 Token 上追加该展开标记；经 [`Parser::parseCodeSlot`](../../../src/include/ink/frontend/parser/parser.h) 按九类 `CodeSlotKind`（`Expr`、`Stmt`、`Decl`、`TypeMember`、`InterfaceMember`、`Param`、`TemplateParam`、`Type`、`Base`）解析为归属 `SemaSession::syntheticAstContext()` 的 AST 子树，保留每个 Token 原始 `OpenPrePruneOrdinal`/`ClosePrePruneOrdinal`，并返回 `SubstitutionOwner` 映射表以恢复内嵌的已解析语义值/类型/子片段（子片段保留原 `HygieneId`）。
3. **动态标识符解析（`QuoteSpliceEngine::resolveDynamicIdent`）**：
   - 接受 `string`：按[词法标识符规则](../../Ink-Lexical-Rules.md#41-标识符identifier与-nfc-规范化)执行 UTF-8 + `XID_Start`/`XID_Continue` + NFC 校验，拒绝空串、`_` 与关键字（报 [`INK-S0355`](diagnostics.md#展开属性装饰器与片段-ink-s0300)），产出 `CallSite` `core::Name`。
   - 成员访问位置 `obj.$#(info)` / `obj?.$#(info)` / `super.$#(info)` 另接受 `FieldInfo`、`MethodInfo`、`VariantInfo`、`FieldDeclInfo`、`FuncDeclInfo`、`VariantDeclInfo`：提取隐藏绑定的 `hir::DefId` 及所属具体宿主类型 `BoundOwnerType`（泛型实例同时带 `BoundOwnerInstance`），先校验接收者类型与 `BoundOwnerType` 匹配（精确同实例或为基类成员的派生类，拒绝如 `boxI32.$#(typeInfo(Box[bool]).fields[0])` 的跨实例错配），再按成员身份访问（可越过同模块卫生隔离），随后交由 [`VisibilityChecker`](resolve.md#arch-sema-name-resolve) 核对模块可见性，同时拦截对显式接口实现的直接调用（[`INK-S0542`](diagnostics.md#类继承接口与扩展-ink-s0500)）以及常规语义禁止的直接生命周期方法调用。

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
            bool IsWherePackExpansion = false;
            hir::TypeId PayloadType;
            hir::ConstValId CapturedPayload; // 序列视图已深拷贝快照为 ConstValPool 的不可变 ComptimeReadonlySlot
    };

    // 定义于 sema/session/sema_records.h（纯数据记录头，供 SemaSession 稳定 deque 与 expand 共用）。
    struct CodeFragmentRecord
    {
            CodeFragmentId Id;
            frontend::ast::CodeSlotKind Kind = frontend::ast::CodeSlotKind::Expr;
            SpecialFragmentKind SpecialKind = SpecialFragmentKind::Normal;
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

            std::expected<CodeFragmentId, core::Diagnostic> evaluateQuoteExpr(const frontend::ast::QuoteExpr& QuoteAst, std::optional<frontend::ast::CodeSlotKind> ExpectedKind, ScopeId ConstructScope, HygieneId ConstructHygiene);
            // 供无源码 ComptimeEvaluator 执行 HirEvalQuoteExpr，无需原始 ast::QuoteExpr；传入 Allocs 以便对 SliceView 捕获值立即深拷贝快照至 ConstValPool。
            std::expected<CodeFragmentId, core::Diagnostic> evaluateQuoteTemplate(std::uint32_t SessionQuoteTemplateId, std::span<const struct ComptimeValue> EvaluatedOrderedArgs, std::span<const hir::TypeId> ArgTypes, const class ComptimeAllocTable& Allocs, core::SourceId EvalSource, core::SourceRange EvalSpan);
            const CodeFragmentRecord& getFragment(CodeFragmentId Id) const noexcept; // 委托读取 SemaSession 持久片段池

            std::expected<SplicedCodeSlot, core::Diagnostic> spliceFragmentIntoSlot(CodeFragmentId Fragment, frontend::ast::CodeSlotKind TargetSlot, ModuleId ExpansionModule, HygieneId ExpansionSiteBase, core::SourceId TriggerSource, core::SourceRange TriggerSpan);
            std::expected<std::vector<SplicedCodeSlot>, core::Diagnostic> spliceSequenceIntoSlot(hir::ConstValId SequenceVal, hir::TypeId SequenceType, frontend::ast::CodeSlotKind TargetSlot, ModuleId ExpansionModule, HygieneId ExpansionSiteBase, core::SourceId TriggerSource, core::SourceRange TriggerSpan);

            // 查找当前 ParsedCodeSlot::SubstitutionOwner 对应的已捕获替换值。
            const CodeSubstitutionSlot* lookupSubstitution(std::uint32_t SubstitutionOwner, std::uint32_t SubstitutionIndex) const noexcept;
            std::expected<ResolvedDynamicIdent, core::Diagnostic> resolveDynamicIdent(const frontend::ast::Expr& NameExpr, bool AllowReflectionInfo, ScopeId UseScope, HygieneId UseHygiene);

        private:
            SemaSession& Session;
            const SemaServices& Services;
            std::unordered_map<std::uint32_t, CodeFragmentId> OwnerToFragment;
    };
} // namespace ink::sema
```
