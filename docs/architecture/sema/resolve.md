# `ink::sema::resolve` 模块路径、名称解析、可见性与词法卫生

- **源码路径**：`src/include/ink/sema/resolve/`（`module_graph.h`、`name_resolver.h`、`hygiene_table.h`、`extend_registry.h`、`visibility_checker.h`、`label_scope_stack.h`）、`src/lib/sema/resolve/`
- **关联规范**：[`basic-module-path`](../../semantic/01-basic-concepts.md#basic-module-path)、[`basic-module-import-conflict`](../../semantic/01-basic-concepts.md#basic-module-import-conflict)、[`basic-namespace-single`](../../semantic/01-basic-concepts.md#basic-namespace-single)、[`basic-decl-order`](../../semantic/01-basic-concepts.md#basic-decl-order)、[`basic-scope-shadow`](../../semantic/01-basic-concepts.md#basic-scope-shadow)、[`basic-contextual-self`](../../semantic/01-basic-concepts.md#basic-contextual-self)、[`basic-prelude-builtin`](../../semantic/01-basic-concepts.md#basic-prelude-builtin)、[`basic-prelude-reserved`](../../semantic/01-basic-concepts.md#basic-prelude-reserved)、[`basic-vis-default`](../../semantic/01-basic-concepts.md#basic-vis-default)、[`basic-vis-inherited`](../../semantic/01-basic-concepts.md#basic-vis-inherited)、[`basic-vis-consistency`](../../semantic/01-basic-concepts.md#basic-vis-consistency)、[`extend-methods`](../../semantic/06-oop-and-interfaces.md#extend-methods)、[`meta-quote-hygiene`](../../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene)

---

### arch-sema-module-graph

**模块路径映射、导入绑定与显式依赖图** `[DONE]`

`ModulePathResolver`、`ImportBinder` 与 `ModuleGraph` 在 Phase 0 和 Phase 1 协同完成文件系统到规范模块路径的一一对应校验、导入消歧与依赖图建边。

## 路径映射与消歧确定性步骤

模块路径解析、导入消歧和模块成员查找共用[查询探测记录](query.md#arch-sema-query-dependencies)。目录与同名声明分别记录，成功命中也保留探测。下述 `DisambiguationProbe` 只参与增量失效，不作为初始化依赖。

1. **包根与段校验（`ModulePathResolver`）**：
   - Phase 0 读取 `SemaSessionOptions::SingleFileRootSource`，按[包根映射](../toolchain/driver/inkc.md#arch-driver-package-roots)登记逻辑模块及其物理来源。以下目录项检查针对物理来源，不能再将已映射的单文件按叶模块重复登记。
   - 任意模块路径段若为 `"mod"` 直接报 [`INK-S0101`](diagnostics.md#模块导入与查询环-ink-s0100)。
   - 绝对路径首段必须映射到本包名、已声明依赖包名或预置根 `"std"`，否则报 [`INK-S0102`](diagnostics.md#模块导入与查询环-ink-s0100)。 对标准库路径，按[已注册的完整包前缀](../toolchain/driver/inkc.md#arch-driver-bootstrap-identity)选择模块视图，再解析包内剩余路径。不能把共享命名空间当作磁盘包根。
   - 对每个磁盘路径段读取目录项原名并做 UTF-8 NFC 字节精确比对（区分大小写，即使在 Windows / macOS 不区分大小写或 NFD 文件系统上也须比对实际目录项名，失配报 [`INK-S0103`](diagnostics.md#模块导入与查询环-ink-s0100)）。
   - 若同时存在 `<dir>/<seg>.ink` 与 `<dir>/<seg>/mod.ink`，报 [`INK-S0105`](diagnostics.md#模块导入与查询环-ink-s0100)；若存在叶文件 `<dir>/<seg>.ink`，后续子段禁止穿透进入 `<dir>/<seg>/`，报 [`INK-S0106`](diagnostics.md#模块导入与查询环-ink-s0100)。
   - 物理文件同一性（符号链接解析后唯一文件键）映射到两个不同规范模块路径时，报 [`INK-S0104`](diagnostics.md#模块导入与查询环-ink-s0100)。
   - 对[依赖模块视图](session.md#arch-sema-session)解析路径时，同步核验 [`ModuleInterface::isConcreteModule()`](session.md#arch-sema-session)：无 `mod.ink` 的空中间目录节点产出 `ResolvedModuleTarget{IsConcreteModule = false, Module = DirModId}`，允许 `from dep.a import child` 经 `probeChildModule` 定位子模块，而 `import dep.a;` 与 `from dep.a import *` 直接拒斥非实存目录节点（报 [`INK-S0111`](diagnostics.md#模块导入与查询环-ink-s0100) / [`INK-S0115`](diagnostics.md#模块导入与查询环-ink-s0100)）。
2. **相对路径求值**：
   - 仅 `FromImportDecl` 允许 `RelativePrefix`。设点号总数为 `DotCount`（`.` 计 1、`..` 计 2、`...` 计 3，累计相邻点号 Token）：从当前模块所在目录（`a/b.ink` 与 `a/mod.ink` 均位于 `a/`）向上回退 `DotCount - 1` 级；越出包根时报 [`INK-S0107`](diagnostics.md#模块导入与查询环-ink-s0100)。
3. **直接导入（`DirectImportDecl`）**：
   - 禁止直接导入当前模块自身（[`INK-S0108`](diagnostics.md#模块导入与查询环-ink-s0100)）。
   - 每个模块根创建时即在 `ModuleNamespaces` 下预挂载 `"std"` 根及其子项 `std.builtin`（以及仅在 `BootstrapMode::Normal` 与 `BootstrapMode::BuildingStdConcurrency` 下预挂载 `Session.coreModules()` 对应的 `std.core` 子树；`NoCore`、`BuildingBuiltin`、`BuildingCore` 均不预挂载 `std.core`），保证显式 `import std.collections;` 直接合并入同一 `"std"` 命名空间树而不遮蔽预置 `std.builtin.*`/`std.core.*`。
   - 无 `as Alias` 时，将路径各段逐级合并入本模块的 `NamespaceTreeNode` 前缀树，仅标记末段对应可访问 `ModuleId`（未单独导入的中间节点保持 `BoundModule = std::nullopt`，访问中间模块报 [`INK-S0109`](diagnostics.md#模块导入与查询环-ink-s0100)）；若有 `as Alias`，仅在模块根作用域绑定单个 `Alias -> TargetModule`（在 `NamespaceTreeNode` 上标记 `IsAlias = true` 并保存 `BoundSource`/`BoundSpan`，确保与后续普通包根段冲突时准确报 [`INK-S0210`](diagnostics.md#名称解析作用域与可见性-ink-s0200)）。`import std.*` 产生的根段 `std` 豁免 [`INK-S0212`](diagnostics.md#名称解析作用域与可见性-ink-s0200)，但仍须核对命名空间根段与同模块顶层声明的重名冲突（[`INK-S0210`](diagnostics.md#名称解析作用域与可见性-ink-s0200) / [`INK-S0112`](diagnostics.md#模块导入与查询环-ink-s0100)）。
   - 直接导入具体模块时同步调用 `ExtendRegistry::activateModuleExtensions` 激活目标模块自身的全部公开 `extend`（`BootstrapMode::Normal` 与 `BootstrapMode::BuildingStdConcurrency` 下亦对 `Session.coreModules()` 全部子模块自动激活公开 `extend`）。
   - 同时导入 `a` 与 `a.b`（或 `a.b.c`）时，访问 `a.b` 前检查 `a` 是否亦公开导出符号 `b`，若是则报 [`INK-S0112`](diagnostics.md#模块导入与查询环-ink-s0100)。
4. **`from m import ...` 四态消歧与同 SCC 终审同步（`ImportBinder`）**：
   - 按 [`basic-module-path`](../../semantic/01-basic-concepts.md#basic-module-path) 对 `from m import Name [as Alias]` 取两个输入。`probeSubmodule(m, Name)` 查合法子模块，`Name == "mod"` 或 `m` 为叶模块时直接返回 `std::nullopt`，不报 `INK-S0101` / `INK-S0106`。对实存父模块调用 `ModuleInterface::lookupExportedDecls(Name)` 取 `Exported`，没有 `mod.ink` 的目录视为空集合。分别记录 `Directory` 和 `ExportName` [探测](query.md#arch-sema-query-dependencies)。加载失败按[驱动协议](driver.md#arch-sema-load-failure)传递到包驱动，诊断见 [`INK-M0001`–`INK-M0003`](../inkmeta/format.md#arch-inkmeta-diagnostics)。
   - 依据 [`basic-module-path` 的具名导入分支](../../semantic/01-basic-concepts.md#basic-module-path)，把判定结果映射到以下动作。确定目标后检查自身导入，违规报 [`INK-S0108`](diagnostics.md#模块导入与查询环-ink-s0100)。
     1. 歧义映射到 [`INK-S0113`](diagnostics.md#模块导入与查询环-ink-s0100)。
     2. 声明分支将 `Exported` 逐项送入合并器，边指向 `m`。
     3. 子模块分支按该模块登记别名与[可见扩展](#arch-sema-visible-extensions)。父模块只保留 `DisambiguationProbe` 和名称探测。
     4. 未命中分支，终审时才对实存父模块调用 `probeHiddenDeclPresence(Name)`。`HasInitHook` 报 [`INK-S0114`](diagnostics.md#模块导入与查询环-ink-s0100)，`HasPrivateDecl` 报 [`INK-S0230`](diagnostics.md#名称解析作用域与可见性-ink-s0200)，其余报 [`INK-S0201`](diagnostics.md#名称解析作用域与可见性-ink-s0200)。
   - **同 SCC 重绑**。所有指向同一 SCC 内模块的具名和通配导入均保留在 `PendingSameSccImports`。每轮重新计算候选，移除不再成立的暂定绑定及其扩展激活，合入新展开的声明和重载。尚未完成 `#[init]` 属性解码的声明不能提前导入。待展开和顶层前签名属性解码收敛，由 `rebindDeferredSameSccImports(Scc, /*IsFinalPass=*/true)` 统一诊断并定格精确依赖边。
     - 以导入方、语法节点和项下标记录贡献。每轮从不含导入的本地声明表出发，合并全部有效贡献，包括未变的直接导入、别名和隐式绑定。在临时视图中重建导入符号、命名空间树、扩展来源与边，按[展开复核](expand.md#arch-sema-expansion-recheck)提交或整体丢弃。提交时由 `replaceImportBindings`、`replaceActivatedSources` 和 `replaceDependencies` 一次替换，期间禁止查询。图保留隐式边，终审前使用独立的试算图，不改变 Phase 0 的 SCC 划分。撤销一项后，其他导入仍能保留同一来源。回归覆盖具名导入从命中变为歧义、别名仍在和通配集合缩小。
   - 对 `from m import *`：若 `m == selfMod` 报 [`INK-S0108`](diagnostics.md#模块导入与查询环-ink-s0100)；若 `m` 非实存模块（`!IsConcreteModule`）报 [`INK-S0115`](diagnostics.md#模块导入与查询环-ink-s0100)；否则绑定 `ModuleInterface::allExportedDecls()` 的结果并激活 `m` 自身的全部公开 `extend`，记录 `Wildcard` 探测和对 `m` 的 `ExplicitImport` 边。
5. **去重、冲突与跨模块重载合并（[`basic-module-import-conflict`](../../semantic/01-basic-concepts.md#basic-module-import-conflict)）**：
   - 相同本地名指向同一 `ModuleId` 时幂等去重；函数重载导入按单个 `hir::DefId` 逐项幂等去重合并（而非仅在整桶集合完全相等时去重），从而安全合并跨模块重导入或部分重叠重载；`from std.builtin import string;` 或 `from std.builtin import *` 导入内置硬保留实体自身（无改名冲突）时豁免 [`INK-S0212`](diagnostics.md#名称解析作用域与可见性-ink-s0200)。
   - 其余与硬保留名冲突报 [`INK-S0212`](diagnostics.md#名称解析作用域与可见性-ink-s0200)；非函数实体、模块别名或命名空间根与不同实体冲突报 [`INK-S0210`](diagnostics.md#名称解析作用域与可见性-ink-s0200)；与导入项同一卫生上下文中的同名函数合并，交给 [`OverloadCoexistenceChecker`](types.md#4-保留协议声明期校验隐式合成与重载共存校验)。

```cpp
namespace ink::sema
{
    enum class ModuleDepKind : std::uint8_t
    {
        ConservativeCandidate, // 仅用于 Phase 0 静态保守 SCC 建图；Phase 1 展开定格时由 replaceDependencies 清除
        ExplicitImport,        // 计入 basic-init-order 与跨包 DAG
        ImplicitBuiltin,       // 自动依赖 std.builtin
        ImplicitCore,          // Normal 模式自动依赖 std.core
        DisambiguationProbe,   // 仅计入增量编译缓存失效，不计入启动初始化顺序
    };

    struct ModuleDepEdge
    {
            ModuleId Target;
            ModuleDepKind Kind = ModuleDepKind::ExplicitImport;
            core::SourceId Source;
            core::SourceRange Span;
    };

    class ModuleGraph final
    {
        public:
            void registerModule(ModuleId Id, std::string PackageName);
            void addDependency(ModuleId From, ModuleDepEdge Edge);
            void replaceDependencies(ModuleId From, std::vector<ModuleDepEdge> FinalEdges); // Phase 1 定格时替换 Phase 0 保守边

            std::span<const ModuleDepEdge> dependenciesOf(ModuleId From) const noexcept;
            std::string_view packageOf(ModuleId Id) const noexcept;
            bool hasPackageCycle(std::vector<std::string>& OutCyclePackages) const;

        private:
            std::unordered_map<std::uint32_t, std::string> PackageByModule;
            std::unordered_map<std::uint32_t, std::vector<ModuleDepEdge>> EdgesByModule;
    };

    struct ResolvedModuleTarget
    {
            bool IsConcreteModule = false;
            std::optional<ModuleId> Module;
            std::string CanonicalPath;
            std::string DirectoryPath;
    };

    class ModulePathResolver final
    {
        public:
            explicit ModulePathResolver(SemaSession& Session);

            std::expected<ResolvedModuleTarget, core::Diagnostic> resolveAbsolutePath(std::span<const core::Name> Segments, core::SourceId Source, core::SourceRange Span) const;
            std::expected<ResolvedModuleTarget, core::Diagnostic> resolveRelativePath(ModuleId CurrentModule, std::uint32_t DotCount, std::span<const core::Name> TailSegments, core::SourceId Source, core::SourceRange Span) const;
            // 当 Segment == "mod" 或 Parent 对应叶文件模块时返回 std::nullopt 而不报 INK-S0101 / INK-S0106；元数据异常时返回 ModuleLoadError。
            std::expected<std::optional<ModuleId>, ModuleLoadError> probeSubmodule(const ResolvedModuleTarget& Parent, core::Name Segment, core::SourceId Source, core::SourceRange Span) const;

        private:
            SemaSession& Session;
    };

    struct DeferredSameSccImport
    {
            ModuleId Importer;
            const frontend::ast::FromImportDecl* Decl = nullptr;
    };

    class ImportBinder final
    {
        public:
            ImportBinder(SemaSession& Session, ModulePathResolver& PathResolver);

            // bool 只表示本次绑定是否成功。模块加载失败另按驱动协议保留原始错误。
            bool bindModuleImports(ModuleId Module, std::span<frontend::ast::Decl* const> TopLevelItems);
            // Phase 1 SCC 展开不动点每轮调用：重绑定延迟的同 SCC `from B import X` 与 `from B import *`。
            bool rebindDeferredSameSccImports(const struct ModuleScc& Scc, bool IsFinalPass);

        private:
            bool bindDirectImport(ModuleId Importer, const frontend::ast::DirectImportDecl& Decl);
            bool bindFromImport(ModuleId Importer, const frontend::ast::FromImportDecl& Decl, bool DeferMissingInSameScc);

            SemaSession& Session;
            ModulePathResolver& PathResolver;
            std::vector<DeferredSameSccImport> PendingSameSccImports;
    };
} // namespace ink::sema
```

---

### arch-sema-name-resolve

**词法作用域图、单一命名空间、上下文 `Self`、可见性与扩展表** `[DONE]`

## 作用域树与非限定查找顺序

`NameResolver` 用元素地址稳定的 `std::deque<LexicalScopeNode>` 存储所有 `LexicalScopeNode`，由 `ScopeKind` 精确控制可见性截断、顺序生效、遮蔽和 `Self` 绑定边界：

| `ScopeKind` | 声明顺序语义 | 外层局部值查找边界 | 同层局部遮蔽规则 | `Self` 绑定 |
| --- | --- | --- | --- | --- |
| `Prelude` | 顺序无关 | 根 | 软预声明可被模块层遮蔽；硬保留名模块顶层禁止重声明 | 无 |
| `ModuleRoot` | 顺序无关（前向引用合法） | 根 | 在同一[卫生上下文](#arch-sema-quote-hygiene)内仅合法函数重载可同名。禁止重声明硬保留名（`BootstrapMode::BuildingBuiltin` 构建 `std.builtin` 自身声明 `slice`/`mut_slice`/`string` 时豁免） | 无 |
| `InstanceAuxiliary`（[实例私有产物](expand.md#arch-sema-decorators)） | 同 `ModuleRoot` | 父级为定义模块根 | 同 `ModuleRoot`，按卫生隔离 | 无 |
| `TemplateParams` | 左到右（后续参数与默认值可见前序参数） | 透传 | 严禁被任何内层模板参数、成员、形参或局部声明遮蔽（[`INK-S0215`](diagnostics.md#名称解析作用域与可见性-ink-s0200)） | 透传（允许如 `struct Outer { template[T: type = Self] struct Inner {} }` 中引用外层 `Self`）；若所属宿主声明本身为 `struct`/`class`/`union`/`enum`/`interface`/`extend`（含顶层模板），`ForbidsSelfRedecl = true`，禁止声明名为 `Self` 的模板参数（[`INK-S0220`](diagnostics.md#名称解析作用域与可见性-ink-s0200)） |
| `BaseClause`（类型与接口的基类/父接口子句） | 顺序无关 | 透传外层（不搜索宿主自身成员表与自身基类链，防基类解析环） | 仅委托父级 `TemplateParams` 与外层作用域 | 对复合类型绑定当前类型 `BoundSelfType` 且 `ForbidsSelfRedecl = true`；对接口置 `ForbidsSelfUse = true` 且 `ForbidsSelfRedecl = true`（禁止使用或重声明 `Self`，[`INK-S0220`](diagnostics.md#名称解析作用域与可见性-ink-s0200)） |
| `NominalBody`（`struct`/`class`/`union`/`enum` 成员体） | 顺序无关 | 局部类型在此设置[外层局部值查找边界](../../semantic/01-basic-concepts.md#basic-prelude-builtin) | 按[成员登记](#arch-sema-member-registration)检查 | 绑定当前类型，`ForbidsSelfRedecl = true`（该作用域及所有内层禁止重声明 `Self`，[`INK-S0220`](diagnostics.md#名称解析作用域与可见性-ink-s0200)） |
| `InterfaceBody`（接口成员体） | 顺序无关 | 若为局部接口，同 `NominalBody` | 同 `NominalBody` | `ForbidsSelfUse = true` 且 `ForbidsSelfRedecl = true`，**硬禁止使用或重声明 `Self`**（不查找外层 `Self`，报 [`INK-S0220`](diagnostics.md#名称解析作用域与可见性-ink-s0200)） |
| `ExtendBody` | 顺序无关 | 根 | 按[成员登记](#arch-sema-member-registration)收集，交 `ExtendValidator` 检查 | 绑定 `extend` 目标类型 `T`，`ForbidsSelfRedecl = true`（所有内层禁止重声明 `Self`，[`INK-S0220`](diagnostics.md#名称解析作用域与可见性-ink-s0200)） |
| `ComptimeDeclForIter`（声明级 `comptime for` 单轮迭代） | 顺序无关（持有[当轮绑定](expand.md#arch-sema-decl-iteration)） | 透传外层容器与 `Self` | 本轮循环变量遮蔽外层同名符号；本轮展开声明的名称仍登记至外层容器作用域，但其 `SemDeclHeader::LexicalScope` 指向本迭代作用域 | 透传 |
| `FuncParams` | 顺序无关（同列表无重名） | 局部函数在此设置[外层局部值查找边界](../../semantic/01-basic-concepts.md#basic-prelude-builtin) | 主体块可遮蔽形参 | 透传（处于 `Self` 受限作用域内时禁止重声明 `Self`） |
| `LambdaParams` | 顺序无关（同列表无重名） | 在显式捕获以外设置[外层局部值查找边界](../../semantic/01-basic-concepts.md#basic-prelude-builtin) | 主体块可遮蔽形参 | 透传（处于 `Self` 受限作用域内时禁止重声明 `Self`） |
| `HeaderInit`（`if`/`elif`/`switch`/`for` 头） | 左到右 | 透传 | 后续 `elif` 头与主体块可遮蔽前序头部绑定 | 透传 |
| `LexicalBlock` | 严格源码顺序（按 `OrderOrdinal` 递增，**每次局部声明均同步递增 `CurrentSegmentScopeMark`**） | 透传 | 仅后续局部值绑定可遮蔽先前的局部值绑定；单条 `VarDecl`（含解构与非解构多绑定 `var a = 1, a = 2;`）内禁止重名（[`INK-S0210`](diagnostics.md#名称解析作用域与可见性-ink-s0200)）；局部 `FuncDecl`/`CompositeTypeDecl`/`InterfaceDecl`/`TypeAliasDecl`（AST 以 `DeclSlotKind::Local` 标识）禁止与同块同卫生上下文内的其他声明重名（[`INK-S0210`](diagnostics.md#名称解析作用域与可见性-ink-s0200)）；`VarBinding` 与局部 `TypeAliasDecl` 右侧求值完后才递增 `OrderOrdinal` 入域；局部 `FuncDecl`/`CompositeTypeDecl`/`InterfaceDecl` 自声明头入域 | 透传（处于 `Self` 受限作用域内时禁止局部重声明 `Self`） |

#### arch-sema-default-lookup

**默认实参的定义域查找** `[DONE]`

为 [`call-overload-viable`](../../semantic/04-calls-and-lifecycle.md#call-overload-viable) 的默认表达式创建 [`SemParamDetail::DefinitionScope`](session.md#arch-sema-session) 时，在所属 `FuncParams` 或 `LambdaParams` 上建立过滤视图。该视图隐藏本签名的形参和接收者条目，保留捕获表、父链、模板参数、卫生标记和原有查找边界。`lookupUnqualified` 直接从此 `ScopeId` 查找，将查得的绑定登记到[独立语法根](generics.md#arch-sema-syntax-root)的绑定表。返回类型仍从未过滤的签名作用域查找。

用模块常量 `const x: i32 = 7;` 和 `func read(x: i32 = x) -> (typeof(x)) { return x; }` 核对默认值和[返回类型](../../semantic/08-comptime-and-metaprog.md#ct-typeof)中 `x` 的绑定身份，另测重建语法根后两处身份保持不变。

#### arch-sema-member-registration

**成员登记与使用点查找** `[DONE]`

1. `NameResolver::declareSymbol` 按 [`basic-namespace-single`](../../semantic/01-basic-concepts.md#basic-namespace-single) 将普通成员写入目标 `LexicalScopeNode::Symbols[Name]`。`Name` 是展开后驻留的 `core::Name`。预登记、拼接、装饰器追加以及具体实例展开都使用对应宿主的同一张表。保留每项的 `DefId` 和 `HygieneId`，检查冲突时遍历同名项，不用 `sameExpansionContext` 分组。显式接口实现交给[接口绑定](types.md#arch-sema-nominal-hierarchy)。
2. 同一主定义中两个直接字段重名报 [`INK-S0211`](diagnostics.md#名称解析作用域与可见性-ink-s0200)，其他不允许重载的同名组合报 [`INK-S0210`](diagnostics.md#名称解析作用域与可见性-ink-s0200)。普通方法先保留全部声明，签名就绪后交给[重载共存检查](types.md#4-保留协议声明期校验隐式合成与重载共存校验)。`extend` 的成员由 [`ExtendValidator`](types.md#arch-sema-extend) 核对。诊断同时定位冲突双方及其展开位置。
3. 按名查找时才依据引用位置做[卫生匹配](#arch-sema-quote-hygiene)和访问权限检查，不能直接把登记表中的整组声明当成可见候选。以反射记录[按身份访问](expand.md#arch-sema-quote-splice)时沿用该入口的权限校验。

回归覆盖两次拼接、手写成员与装饰器产物同名、字段与方法同名、嵌套类型与别名同名。另测合法重载、[显式约束的模板](../../semantic/01-basic-concepts.md#basic-overload-dims)、[显式接口实现](../../semantic/06-oop-and-interfaces.md#iface-class-ref-self)与普通方法并存。用独立展开生成同名的局部函数或模块级私有辅助函数，验证引用仍各自绑定。

### arch-sema-pending-lookup

**待展开项对查找的影响** `[DONE]`

模板定义检查与 Phase 1 展开重试共用 [`gen-dependent-lookup`](../../semantic/07-generics.md#gen-dependent-lookup) 的判定。沿实际查找路径，在返回每层结果（包括已有重载集）或进入外层前，先检查该层还有哪些项可能改变这个使用点的绑定。

1. 对尚未展开的直接声明按可见起点、卫生和展开时机建立 `PendingExpansionMask`。从语法收集此层非限定查找可见的静态名到 `KnownStaticNames`，不进入分支做语义检查。不可枚举的动态名、拼接或装饰器输出置 `HasWildcardSpliceOrDynamic`。不匹配该名称且没有通配的掩码直接跳过。[实例辅助声明](expand.md#arch-sema-decorators)的掩码局限于实例私有作用域。
2. 按查找路径、可见性和已知的卫生信息过滤。可能产生 [`BlockedOuterLocalCapture`](../../semantic/01-basic-concepts.md#basic-prelude-builtin) 的局部项也能改变查找结果，不得因跨越边界而提前排除。局部项须满足 `VisibleFromOrder <= UseOrder`，且仍有可能遮蔽已选绑定。类型、扩展和模块的顺序无关声明不按源码先后排除。对类型层的 `HasDependentBaseOrTarget` 另查此次查找是否可能接受其继承或目标成员。内层已确定且阻断外层查找的绑定不受外层影响。
3. 非限定查找和模块限定查找均在未决贡献能改变绑定、增加候选或造成歧义时返回 `DependsOnPendingExpansion`。能在本轮 SCC 收束的项（含模块追加声明和未稳定的导入集合）优先。将本次受阻的名称、原使用作用域、卫生和位置与所有可能产生它的工作项关联，按[暂挂传递](query.md#arch-sema-expansion-wait)交给当前展开工作项。同 SCC 的[导入追踪](#arch-sema-module-graph)本身不构成暂挂理由，须有可能改变当前名字的未决贡献。
4. 仅剩依赖具体实例的影响时，置 `UnqualifiedLookupResult::WaitForInstantiation`，交由[定义点绑定](generics.md#arch-sema-generics-phase1)记录。普通模块展开暂挂不得写成模板的永久延迟项。

**非限定查找确定性算法（`NameResolver::lookupUnqualified`）**

1. **特殊标识符拦截**：若 `Name == "Self"`，沿作用域链定位最近绑定 `BoundSelfType` 或置 `ForbidsSelfUse = true` 的类型或 `extend` 作用域（命中 `ForbidsSelfUse == true` 即 `InterfaceBody` 或接口 `BaseClause` 报 [`INK-S0220`](diagnostics.md#名称解析作用域与可见性-ink-s0200)，而不被外层 `TemplateParams` 的 `ForbidsSelfRedecl` 误拦）；不在任何类型/扩展内时退化为普通标识符查找。在类/结构体/扩展方法体与 `@wrap` 包装体内，上下文接收者 `self`（与 `Self`/`super` 一致）豁免词法卫生失配校验。同时 `declareSymbol` 经 `isInsideSelfRestrictedScope`（沿父链检查 `ForbidsSelfRedecl`）在任意 `BaseClause`/`NominalBody`/`InterfaceBody`/`ExtendBody`、其自身 `TemplateParams` 及所有内层一律禁止重声明名为 `Self` 的符号（[`INK-S0220`](diagnostics.md#名称解析作用域与可见性-ink-s0200)）。
2. **词法链**。从 `UseScope` 沿 `Parent` 逐级查找，按 [`basic-prelude-builtin`](../../semantic/01-basic-concepts.md#basic-prelude-builtin) 处理各级可见项。局部作用域与类型上下文共用一次遍历。[实例私有产物](expand.md#arch-sema-decorators)以 `InstanceAuxiliary` 为顶层作用域。同次展开生成的成员和包装体到达模块根前，以展开标记定位同一个辅助作用域并查找一次。只查卫生匹配的声明，未命中则继续模块查找。
   - **局部块、头部、形参、捕获、模板参数、`ComptimeDeclForIter` 和 `BaseClause`**。按[作用域表](#作用域树与非限定查找顺序)记录沿途的 `IsLocalValueBarrier` 及其所属声明，`BaseClause` 仍按表限定查找路径。每个 `LexicalBlock` 只考虑 `Entry.VisibleFromOrder <= UseOrder` 的条目，按[卫生匹配与最具体选择](#arch-sema-quote-hygiene)取得 `BestBinding`。
     - 按 [`basic-prelude-builtin`](../../semantic/01-basic-concepts.md#basic-prelude-builtin) 判定运行期局部值是否受阻。局部类型在 `NominalBody` 或 `InterfaceBody` 记录边界，检查时区分方法体与字段类型表达式。结果已确定为受阻时立即返回 `BlockedOuterLocalCapture`，将原声明写入 `BlockedOrHintDecl`。在使用点报 [`INK-S0225`](diagnostics.md#名称解析作用域与可见性-ink-s0200)，附原声明位置。`Context` 标明所跨边界，`Description` 对闭包说明缺少捕获，对局部函数或局部类型方法提示显式传参。
     - 局部函数边界排除的外层 `comptime var` 仍只记录为 `BlockedComptimeVarHint` 并继续查找。后续均未命中时才用它返回 `BlockedOuterLocalCapture` 并说明编译期绑定限制。实际命中的编译期绑定另按 [`ct-var-scope`](../../semantic/08-comptime-and-metaprog.md#ct-var-scope) 检查权限。
   - **类型/接口/扩展作用域**：先查本类型/扩展的模板参数、嵌套类型、类型别名与 `static` 成员（不查实例字段与实例方法）；对 `ExtendBody` 同步将本层查找转发至目标类型 `T` 主定义的嵌套类型、类型别名、`static` 成员及其基类链（同样过滤跨模块 `private` 成员）；若 `RefHygiene` 属 `DefinitionSite` 且未命中，同时检查同 `LastExpansionMark` 产出的兄弟 `CallSite` 静态/类型成员；若沿基类链（含从 `.inkmeta` 懒加载的基类）向上查找，须过滤掉跨模块基类中的 `private` 静态成员、嵌套类型与类型别名。若发现同名实例成员，**绝不在此处截断报错**，仅暂记 `HiddenInstanceMemberHint` 并继续查找外层作用域、模块和 Prelude；仅当后续全部返回 `NotFound` 且无 `BlockedComptimeVarHint` 时，才回退报告 [`INK-S0203`](diagnostics.md#名称解析作用域与可见性-ink-s0200)（遵循 [`basic-prelude-builtin`](../../semantic/01-basic-concepts.md#basic-prelude-builtin)）。
3. **模块顶层声明、导入符号与命名空间树**：按卫生规则检查。禁止调用、取值或限定引用同模块或跨模块的 `#[init]` 钩子（命中 `#[init]` 钩子报 [`INK-S0116`](diagnostics.md#模块导入与查询环-ink-s0100)）。若 `RefHygiene` 属 `DefinitionSite`（来自他模块的 `quote` 模板）且局部未命中：先查同次展开生成的兄弟 `CallSite` 声明，再通过 [`ModuleInterface::lookupInModuleRootScope`](session.md#arch-sema-session) 切换至 `RefHygiene.OriginModule` 的模块与 Prelude 查找并消费其 `ModuleRootLookupResult`（同时覆盖顶层声明、`from ... import` 绑定以及模块命名空间根/模块别名；跨模块命中运行期符号须为 `public`，否则报 [`INK-S0230`](diagnostics.md#名称解析作用域与可见性-ink-s0200)）。
4. **隐式 Prelude**：依次查 `std.builtin`、`std.core` 的 **10 项 Prelude 白名单**（[`WellKnownItems::isCorePreludeExport`](session.md#arch-sema-core-items)，仅在 `BootstrapMode::Normal` 与 `BootstrapMode::BuildingStdConcurrency` 下生效，不泄漏 `CharIterator` 等非 Prelude 导出）。

用[同名遮蔽示例](../../semantic/01-basic-concepts.md#basic-prelude-builtin)对照有无模块同名声明时的诊断位置。另测同名形参、内层显式捕获、局部类型方法内的同名静态成员、原使用点之后的局部声明及卫生不匹配的局部名。对[待展开项](#arch-sema-pending-lookup)分别核对内层可改变命中结果时的延迟查找与外层无关项不延迟。

## 独立标签命名空间（`LabelScopeStack`）

循环（`while`、`do-while`、`for`、`comptime for`）与 `switch` 标签归属独立名称空间（[`basic-namespace-single`](../../semantic/01-basic-concepts.md#basic-namespace-single)）：
- 标签同时遵循词法卫生（[`meta-quote-hygiene`](../../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene)）：静态标签携带 `HygieneId` 与展开点手写标签隔离，动态 `$#(str)` 标签属 `CallSite`。压入标签前按名称与**同展开上下文双向等价**（`HygieneTable::sameExpansionContext`，而非单向 `isSubsetCompatible`）检查直至最近 `LabelNamespaceBarrier` 的活跃栈冲突，冲突经 [`SemaDiagEmitter`](diagnostics.md#arch-sema-diagnostics) 报 [`INK-S0240`](diagnostics.md#名称解析作用域与可见性-ink-s0200)。
- 严格区分两类控制栅栏：进入局部函数、Lambda 或局部类型方法体时压入 `LabelNamespaceBarrier`（既阻断跳转又开启独立标签重名空间）；进入 `DeferStmt` 或 `ComptimeBlock` 时压入 `JumpOnlyBarrier`（仅阻断 `break`/`continue` 跨越，但内层新标签仍须与外层检查重名）；进入运行期 `if`/`elif`/`else` 分支时压入 `RuntimeBranch` 帧（阻断跨越运行期分支的 `comptime break`/`comptime continue`，同时允许普通运行期 `break`/`continue` 穿透），越界逃逸报 [`INK-S0860`](diagnostics.md#所有权构造与流分析-ink-s0800) / [`INK-S0861`](diagnostics.md#所有权构造与流分析-ink-s0800)。
- 块体 `comptime for` 的 `ActiveLabelFrame` 同时保存外层跳出目标（`LoopOrSwitchId` / `TargetCleanupScope`，响应 `break`）与当次迭代继续目标（`ContinueLoopOrSwitchId` / `ContinueCleanupScope`，响应 `continue` 跳出当次迭代块并进入下一展开块）。

## 可见性边界（`VisibilityChecker`）

`canAccess` 用 `FromModule`、目标声明及宿主记录落实[模块可见性](../../semantic/01-basic-concepts.md#basic-vis-default)与[继承可见性](../../semantic/01-basic-concepts.md#basic-vis-inherited)。[接口方法](../../semantic/06-oop-and-interfaces.md#iface-class-ref-self)的采纳路径由 `VisibilityAccessContext::IsAdoptedInterfaceDefault` 识别，经宿主普通名称访问显式实现时由诊断入口报 [`INK-S0542`](diagnostics.md#类继承接口与扩展-ink-s0500)。`IgnoreForDeinit` 对应[析构例外](../../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate)。处理跨模块 [`DefinitionSite` 引用](../../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene)时，`IsComptimeDefinitionSiteAccess` 对纯编译期声明和编译期函数、常量使用 `DefinitionSiteOriginModule` 比对目标所属模块。

`VisibilityChecker` 借用可变会话。校验入口先取齐签名与访问路径的声明头，跨包失败按[加载协议](driver.md#arch-sema-load-failure)退出，禁止据此发出不可见诊断。`canAccess` 只比较已取得的记录，`checkAccessOrDiagnose` 和公开签名检查经会话诊断器交付错误。

## 公开签名校验

`VisibilityChecker::checkPublicSignatureConsistency` 按 [`basic-vis-consistency`](../../semantic/01-basic-concepts.md#basic-vis-consistency) 校验每个 [`InstantiatedDeclKey`](session.md#arch-sema-session)。沿 `SemDeclHeader::OwnerDef` 与扩展目标计算访问范围，不把定义点权限、调用点导入或机器链接属性当作外部可见性的依据。用已解析的类型及来源位置检查各签名，按组成边递归访问规范 `TypeId`，保留模板参数代入位置以区分调用方实参和声明引入的类型。[约束检查](generics.md#arch-sema-generics-deduce)解析到类型时，通过 `checkPublicConstraintType` 复用同一遍历，不额外执行断言或提前解析跳过的依赖项。

失败在暴露位置报 [`INK-S0231`](diagnostics.md#名称解析作用域与可见性-ink-s0200)，附私有类型的声明位置。回归覆盖公开别名套私有类型、公开方法返回含私有类型的泛型实例和私有字段。再用公开泛型函数透传调用方私有类型，核对普通调用与公开返回签名的差异。

## 模块可见扩展索引（`ExtendRegistry`）

### arch-sema-visible-extensions

**查询点的可见扩展** `[DONE]`

`ExtendRegistry::visibleExtensionsFor` 按[会话注册表](session.md#arch-sema-session)区分本包源码和依赖。`isLoadedFromMetadata()` 无法区分本包源码与[内存依赖](../toolchain/workspace/scheduler.md#arch-workspace-check)。

1. 对 `registerSourceModule` 登记的查询模块，先按声明序取 `OwnedByModule` 中的自有扩展。再按[导入绑定](#arch-sema-module-graph)的激活顺序遍历 `ActivatedSourcesByModule`，对每个来源调用 `ModuleInterface::ownedPublicExtensions()`，按 [`extend-methods`](../../semantic/06-oop-and-interfaces.md#extend-methods) 限定候选。
2. 本包来源由 `SourceModuleProvider` 过滤自有声明。`attachMetadataModule` 挂载的内存快照和 `.inkmeta` 均通过各自的适配器按需取得消费会话的 `DefId`。读取失败按[懒加载失败](driver.md#arch-sema-load-failure)传递，不能用空集合替代。
3. 模板定义点按上述步骤形成 [`VisibleExtensionsAtDef`](generics.md#arch-sema-generics-phase1)。实例化依赖包中的模板时读取已映射的定义点快照，不能从定义模块公开索引重建，也不追加调用方激活的来源。
4. [扩展冲突复核](types.md#arch-sema-extend)使用扩展所属模块绑定。回归让两个调用模块激活不同来源，互换首次实例化者，核对定义点可见性及冲突定位。

验收时让消费包分别使用内存快照和已发布依赖。在正常自举下，不写显式导入即可解析 [`i32.MIN` 与 `i32.MAX`](../../std/numeric.md#整数上下界) 并完成[切片迭代](../../std/core.md#数组与切片迭代)的协议查找。

另在普通模块 A 中为 `i32` 定义名称互异的公开和私有扩展方法，B 导入 A。消费模块直接导入 A 时只应找到公开方法，改为仅导入 B 后，分别查找两种方法都应失败。此时单独实例化 B 中调用该公开方法的泛型函数，仍应按定义点绑定到 A。

```cpp
namespace ink::sema
{
    enum class ScopeKind : std::uint8_t
    {
        Prelude,
        ModuleRoot,
        TemplateParams,
        BaseClause,
        NominalBody,
        InterfaceBody,
        ExtendBody,
        ComptimeDeclForIter,
        FuncParams,
        LambdaParams,
        HeaderInit,
        LexicalBlock,
        InstanceAuxiliary,
    };

    struct ScopeBindingEntry
    {
            hir::DefId Def;
            HygieneId Hygiene;
            std::uint32_t VisibleFromOrder = 0;
            bool IsImported = false;
            bool IsWildcardImport = false;
            bool IsValueBinding = false;
            bool IsComptimeConst = false;
            bool IsComptimeVar = false;
    };

    struct NamespaceTreeNode
    {
            std::optional<ModuleId> BoundModule;
            bool IsAlias = false; // 区分 `import a.b as alias` 别名节点与普通包根段，防止二者静默覆盖而不报 INK-S0210
            core::SourceId BoundSource;
            core::SourceRange BoundSpan;
            std::unordered_map<core::Name, std::unique_ptr<NamespaceTreeNode>> Children;
    };

    struct PendingExpansionMask
    {
            std::optional<std::uint32_t> ProducerIndex; // 当前展开工作表的稳定下标，实例化时重新登记
            std::uint32_t VisibleFromOrder = 0;
            std::unordered_set<core::Name> KnownStaticNames;
            bool HasWildcardSpliceOrDynamic = false;
            std::optional<HygieneId> KnownHygiene;
            bool WaitForInstantiation = false;
    };

    struct LexicalScopeNode
    {
            ScopeId Id;
            ScopeId Parent;
            ModuleId OwnerModule;
            ScopeKind Kind = ScopeKind::LexicalBlock;
            hir::DefId OwnerDecl;
            bool IsLocalValueBarrier = false;
            bool AllowOuterComptimeConstOnly = false;
            bool AllowOuterComptimeVarRead = false; // LambdaParams 与局部 NominalBody/InterfaceBody 为 true；FuncParams 为 false
            bool ForbidsSelfUse = false;            // 仅 InterfaceBody 与接口 BaseClause 为 true，阻断使用 Self
            bool ForbidsSelfRedecl = false;         // BaseClause/NominalBody/InterfaceBody/ExtendBody 及其自身 TemplateParams 为 true，阻断重声明 Self
            bool HasDependentBaseOrTarget = false;  // 模板类存在依赖基类或泛型 extend 存在依赖目标类型时置 true，按实际查找路径判断影响
            hir::TypeId BoundSelfType;
            std::uint32_t CurrentOrder = 0;
            std::uint32_t CurrentSegmentScopeMark = 0; // LexicalBlock 每次局部声明（含首次声明与遮蔽）均分配新段 ScopeMark，防止前序 quote 误捕获后声明局部绑定
            std::unordered_map<core::Name, std::vector<ScopeBindingEntry>> Symbols;
            std::vector<PendingExpansionMask> PendingExpansions;
    };

    enum class LookupOutcomeKind : std::uint8_t
    {
        NotFound,
        Decls,
        ModuleNamespace,
        SelfType,
        AmbiguousModuleAndSymbol,
        DependsOnPendingExpansion,
        ForbiddenSelfInInterface,
        ForbiddenInitHookRef,
        BlockedOuterLocalCapture,
        HiddenInstanceMemberRequiresSelf,
    };

    struct UnqualifiedLookupResult
    {
            LookupOutcomeKind Kind = LookupOutcomeKind::NotFound;
            std::vector<hir::DefId> Decls;
            const NamespaceTreeNode* ModuleNode = nullptr;
            hir::TypeId SelfType;
            hir::DefId BlockedOrHintDecl;
            bool WaitForInstantiation = false; // 仅 DependsOnPendingExpansion 有效
            std::vector<std::uint32_t> PendingProducers; // 可在本轮收束的生产项
    };

    struct QualifiedModuleLookupResult
    {
            LookupOutcomeKind Kind = LookupOutcomeKind::NotFound;
            std::vector<std::uint32_t> PendingProducers;
            std::vector<hir::DefId> Decls;
            bool WasPrivate = false;
            bool WasInitHook = false;
    };

    class NameResolver final
    {
        public:
            explicit NameResolver(SemaSession& Session);

            ScopeId createScope(ScopeId Parent, ModuleId OwnerModule, ScopeKind Kind, hir::DefId OwnerDecl = {});
            LexicalScopeNode& scope(ScopeId Id) noexcept;
            const LexicalScopeNode& scope(ScopeId Id) const noexcept;

            // 局部块按声明分配分段 ScopeMark。成员登记见 arch-sema-member-registration。
            bool declareSymbol(ScopeId Scope, core::Name Name, ScopeBindingEntry Entry, core::SourceId Source, core::SourceRange Span);
            void registerPendingExpansion(ScopeId Scope, PendingExpansionMask Mask);
            void bindNamespacePath(ModuleId Importer, std::span<const core::Name> PathSegments, ModuleId TargetModule, core::SourceId Source, core::SourceRange Span);
            void bindModuleAlias(ModuleId Importer, core::Name Alias, ModuleId TargetModule, core::SourceId Source, core::SourceRange Span);
            void replaceImportBindings(ModuleId Importer, std::unordered_map<core::Name, std::vector<ScopeBindingEntry>> MergedRootSymbols, std::unique_ptr<NamespaceTreeNode> NewRoot);
            bool isHardReservedTopLevelName(core::Name Name) const noexcept;
            bool isOuterTemplateParamName(ScopeId FromScope, core::Name Name) const noexcept;
            bool isInsideSelfRestrictedScope(ScopeId FromScope) const noexcept;

            // 供 InkMetaSerializer 遵守严格无环 DAG 枚举词法域与模块命名空间树。
            const std::deque<LexicalScopeNode>& scopes() const noexcept;
            const NamespaceTreeNode* moduleNamespaceTree(ModuleId Module) const noexcept;

            // 元数据异常均返回 ModuleLoadError，严禁吞噬为 NotFound；未命中外部模块符号时自动向 QueryEngine 记录 NegativeNameProbe。
            std::expected<UnqualifiedLookupResult, ModuleLoadError> lookupUnqualified(ScopeId UseScope, core::Name Name, HygieneId RefHygiene, std::uint32_t UseOrder, bool IsPhase1TemplateCheck, bool AllowContextualSelf = false, bool AllowDeferPendingExpansion = false);
            std::expected<QualifiedModuleLookupResult, ModuleLoadError> lookupQualifiedInModule(ModuleId TargetModule, core::Name MemberName, const struct VisibilityAccessContext& Access, core::SourceId UseSource, core::SourceRange UseSpan);

        private:
            SemaSession& Session;
            std::deque<LexicalScopeNode> Scopes;
            std::unordered_map<std::uint32_t, std::unique_ptr<NamespaceTreeNode>> ModuleNamespaces;
            std::unordered_set<core::Name> HardReservedNames;
    };

    enum class LabelTargetKind : std::uint8_t
    {
        RuntimeLoop,
        RuntimeSwitch,
        RuntimeBranch,
        ComptimeForBlock,
        ComptimeForSplice,
        LabelNamespaceBarrier, // LocalFunc / Lambda / LocalTypeMethod：阻断跳转且开启独立标签命名空间
        JumpOnlyBarrier,       // DeferStmt / ComptimeBlock：阻断跳转但不重置外层标签重名检查
    };

    struct ActiveLabelFrame
    {
            core::Name Label = core::NAME_None;
            HygieneId LabelHygiene;
            LabelTargetKind Kind = LabelTargetKind::RuntimeLoop;
            std::uint32_t LoopOrSwitchId = 0; // break 目标（块体 comptime for 为外层包装块 ID）
            hir::CleanupScopeId TargetCleanupScope;
            std::uint32_t ContinueLoopOrSwitchId = 0; // continue 目标（块体 comptime for 为当次迭代块 ID）
            hir::CleanupScopeId ContinueCleanupScope;
            core::SourceId Source;
            core::SourceRange Span;
    };

    class LabelScopeStack final
    {
        public:
            bool pushTarget(ActiveLabelFrame Frame, class SemaDiagEmitter& Emitter, const class HygieneTable& Hygiene);
            void pushRuntimeBranch(core::SourceId Source, core::SourceRange Span);
            void pushLabelNamespaceBarrier(core::SourceId Source, core::SourceRange Span);
            void pushJumpOnlyBarrier(core::SourceId Source, core::SourceRange Span);
            void pop() noexcept;

            std::expected<const ActiveLabelFrame*, core::Diagnostic> resolveBreakOrContinue(bool IsComptimeJump, bool IsContinue, core::Name OptionalLabel, HygieneId UseHygiene, core::SourceId UseSource, core::SourceRange UseSpan, const class HygieneTable& Hygiene) const;

        private:
            std::vector<ActiveLabelFrame> Stack;
    };

    struct VisibilityAccessContext
    {
            ModuleId FromModule;
            ModuleId DefinitionSiteOriginModule; // 仅 IsComptimeDefinitionSiteAccess == true 时有效，指明 quote 模板定义模块
            hir::TypeId AccessHostType;
            bool IgnoreForDeinit = false;
            bool IsAdoptedInterfaceDefault = false;
            bool IsComptimeDefinitionSiteAccess = false;
    };

    class VisibilityChecker final
    {
        public:
            explicit VisibilityChecker(SemaSession& Session);

            bool canAccess(hir::DefId TargetDecl, const VisibilityAccessContext& Access) const noexcept;
            bool checkAccessOrDiagnose(hir::DefId TargetDecl, const VisibilityAccessContext& Access, core::SourceId UseSource, core::SourceRange UseSpan) const;

            bool checkPublicSignatureConsistency(InstantiatedDeclKey Decl) const;
            bool checkPublicConstraintType(InstantiatedDeclKey Decl, hir::TypeId Type, core::SourceId Source, core::SourceRange Span) const;

        private:
            SemaSession& Session;
    };

    class ExtendRegistry final
    {
        public:
            explicit ExtendRegistry(SemaSession& Session);

            void registerOwnedExtension(ModuleId OwnerModule, hir::DefId ExtendDef);
            void activateModuleExtensions(ModuleId ImporterModule, ModuleId SourceModule);
            void replaceActivatedSources(ModuleId ImporterModule, std::vector<ModuleId> Sources);
            // 来源与顺序见 arch-sema-visible-extensions。
            std::expected<std::vector<hir::DefId>, ModuleLoadError> visibleExtensionsFor(ModuleId QueryingModule, std::optional<ModuleId> TemplateDefModule);
            // 供 InkMetaSerializer 按模块只读枚举本模块自有 extend 声明。
            std::span<const hir::DefId> ownedExtensionsOf(ModuleId OwnerModule) const noexcept;

        private:
            SemaSession& Session;
            std::unordered_map<std::uint32_t, std::vector<hir::DefId>> OwnedByModule;
            std::unordered_map<std::uint32_t, std::vector<ModuleId>> ActivatedSourcesByModule;
    };
} // namespace ink::sema
```

---

### arch-sema-quote-hygiene

**`quote` 词法卫生标记表与上下文匹配** `[DONE]`

`HygieneTable` 以紧凑只增数组维护每个标识符和声明的词法卫生上下文，零符号表复制开销，严格落实 [`meta-quote-hygiene`](../../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene)：

- **标记模型与模块根隔离**。`HygieneEntry` 以 `Tail` 指向 `MarkArena` 的不可变前缀链。按 `(Parent, Mark)` 驻留节点，同块每次追加至多新增一个节点。索引 0 为哨兵。`marksOf` 仅在[持久化](../inkmeta/schema.md#arch-inkmeta-fragments)等需要完整序列时迭代回溯、反转并返回独立值，保留原标记次序。共享前缀可加速查找，不能用前缀关系代替子集判定。标记号、节点数与深度增长前检查可表示性，禁止环绕或截断。以同块十万次声明和多层遮蔽核对节点数、峰值与序列化往返绑定。`HygieneTable::rootHygieneForModule(Module)` 为每个不同 `ModuleId` 分配并固定附带**唯一模块根 `ScopeMark`**（永不返回空集合 `∅`），确保来自模块 `ModC` 的 `quote` 模板标识符不会因 `∅ ⊆ Ref.Marks` 误匹配模块 `ModA` 的手写声明。`HygieneId` 定义归属轻量头 [`sema_ids.h`](session.md#arch-sema-session)（SSOT）。
- **子集兼容性与最具体选择**：局部查找中，声明 `D` 仅当 `D.Marks ⊆ Ref.Marks` 时对引用 `Ref` 可见；多个满足条件的声明中按 `specificityScore`（匹配标记数，其次较晚局部声明序）选出唯一最具体者。同块每次发生局部声明（包括首次声明与后续遮蔽）均向当前块分配新的分段 `ScopeMark`，确保在局部 `var y = 1;` 之前构造的 `quote { y }` 不含后续段标记，不会误捕获同块内后声明的局部变量或遮蔽变量。
- **`CallSite` vs `DefinitionSite`**：
  - 静态命名的局部声明、标签与默认/`private` 辅助声明保留 `IsCallSite = false` 并将本次 `ExpansionMark` 写入 `Marks` 与 `LastExpansionMark`。局部和模块级私有辅助声明可按各自的展开上下文隔离。类型成员的查找与判重见[成员登记](#arch-sema-member-registration)。
  - 动态名称 `$#(str)`、动态标签、显式 `public` 声明、接口方法、枚举变体、兑现接口的方法与语言协议方法标记 `IsCallSite = true`：**其 `Marks` 完整保留 `ExpansionSiteBase` 既有的全部标记（含外层宏嵌套调用链已带有的 `ExpansionMark`），仅不追加本次新的 `ExpansionMark`**（本次展开溯源由 `LastExpansionMark` 与 `DeclOrigin::ExpansionChain` 独立保留）。因此顶层展开点的手写代码自然满足 `D.Marks ⊆ Ref.Marks`，嵌套宏 `M1` 调用 `M2` 产出的 `CallSite` 声明亦能安全融入 `M1` 的展开域而不被破坏。
- **跨模块 `DefinitionSite` 回退**：模板自有裸标识符在局部或类型上下文未命中时，先查同 `LastExpansionMark` 产出的兄弟 `CallSite` 声明（含类型成员和模块顶层声明），再经 `ModuleInterface::lookupInModuleRootScope` 查 `OriginModule` 的顶层与 Prelude。

```cpp
namespace ink::sema
{
    // HygieneId 定义见 session.md（src/include/ink/sema/session/sema_ids.h）。

    struct HygieneMark
    {
            bool IsExpansionMark = false;
            std::uint32_t MarkValue = 0;

            constexpr bool operator==(const HygieneMark& Other) const noexcept = default;
    };

    struct MarkNode
    {
            std::size_t Parent = 0;
            HygieneMark Mark;
    };

    struct HygieneEntry
    {
            ModuleId OriginModule;
            bool IsCallSite = false;
            std::uint32_t LastExpansionMark = 0;
            std::size_t Tail = 0;
            std::size_t MarksCount = 0;
    };

    class HygieneTable final
    {
        public:
            HygieneTable();

            std::uint32_t allocateScopeMark() noexcept;
            std::uint32_t allocateExpansionMark() noexcept;

            HygieneId rootHygieneForModule(ModuleId Module);
            HygieneId intern(ModuleId OriginModule, std::span<const HygieneMark> Marks, bool IsCallSite, std::uint32_t LastExpansionMark = 0);
            HygieneId appendScopeMark(HygieneId Base, std::uint32_t ScopeMark);
            // ForceCallSite == true 时，完整保留 ExpansionSiteBase 既有标记（含外层宏 ExpansionMark），仅不追加本次 ExpansionMark（仅写入 LastExpansionMark）。
            HygieneId appendExpansionMark(HygieneId Base, HygieneId ExpansionSiteBase, std::uint32_t ExpansionMark, bool ForceCallSite);

            const HygieneEntry& get(HygieneId Id) const noexcept;
            std::vector<HygieneMark> marksOf(HygieneId Id) const;
            bool isSubsetCompatible(HygieneId DeclHygiene, HygieneId RefHygiene) const noexcept;
            bool sameExpansionContext(HygieneId Left, HygieneId Right) const noexcept; // 双向比对 ExpansionMark 集合，供标签和非成员声明判重使用
            std::size_t specificityScore(HygieneId DeclHygiene) const noexcept;
            bool sharesExpansionMark(HygieneId Left, HygieneId Right) const noexcept;

        private:
            std::uint32_t NextScopeMark = 1;
            std::uint32_t NextExpansionMark = 1;
            std::vector<MarkNode> MarkArena{MarkNode{}};
            std::map<std::tuple<std::size_t, bool, std::uint32_t>, std::size_t> PrefixIndex;
            std::deque<HygieneEntry> Entries;
            std::unordered_map<std::uint32_t, HygieneId> ModuleRootHygiene;
    };
} // namespace ink::sema
```
