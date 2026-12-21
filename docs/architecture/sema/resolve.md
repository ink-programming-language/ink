# `ink::sema::resolve` 模块路径、名称解析、可见性与词法卫生

- **源码路径**：`src/include/ink/sema/resolve/`（`module_graph.h`、`name_resolver.h`、`hygiene_table.h`、`extend_registry.h`、`visibility_checker.h`、`label_scope_stack.h`）、`src/lib/sema/resolve/`
- **关联规范**：[`basic-module-path`](../../semantic/01-basic-concepts.md#basic-module-path)、[`basic-module-import-conflict`](../../semantic/01-basic-concepts.md#basic-module-import-conflict)、[`basic-namespace-single`](../../semantic/01-basic-concepts.md#basic-namespace-single)、[`basic-decl-order`](../../semantic/01-basic-concepts.md#basic-decl-order)、[`basic-scope-shadow`](../../semantic/01-basic-concepts.md#basic-scope-shadow)、[`basic-contextual-self`](../../semantic/01-basic-concepts.md#basic-contextual-self)、[`basic-prelude-builtin`](../../semantic/01-basic-concepts.md#basic-prelude-builtin)、[`basic-prelude-reserved`](../../semantic/01-basic-concepts.md#basic-prelude-reserved)、[`basic-vis-default`](../../semantic/01-basic-concepts.md#basic-vis-default)、[`basic-vis-inherited`](../../semantic/01-basic-concepts.md#basic-vis-inherited)、[`basic-vis-consistency`](../../semantic/01-basic-concepts.md#basic-vis-consistency)、[`extend-methods`](../../semantic/06-oop-and-interfaces.md#extend-methods)、[`meta-quote-hygiene`](../../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene)

---

### arch-sema-module-graph

**模块路径映射、导入绑定与显式依赖图** `[DONE]`

`ModulePathResolver`、`ImportBinder` 与 `ModuleGraph` 在 Phase 0 和 Phase 1 协同完成文件系统到规范模块路径的一一对应校验、导入消歧与依赖图建边。

## 路径映射与消歧确定性步骤

1. **包根与段校验（`ModulePathResolver`）**：
   - 任意模块路径段若为 `"mod"` 直接报 [`INK-S0101`](diagnostics.md#模块导入与查询环-ink-s0100)。
   - 绝对路径首段必须映射到本包名、已声明依赖包名或预置根 `"std"`，否则报 [`INK-S0102`](diagnostics.md#模块导入与查询环-ink-s0100)。
   - 对每个磁盘路径段读取目录项原名并做 UTF-8 NFC 字节精确比对（区分大小写，即使在 Windows / macOS 不区分大小写或 NFD 文件系统上也须比对实际目录项名，失配报 [`INK-S0103`](diagnostics.md#模块导入与查询环-ink-s0100)）。
   - 若同时存在 `<dir>/<seg>.ink` 与 `<dir>/<seg>/mod.ink`，报 [`INK-S0105`](diagnostics.md#模块导入与查询环-ink-s0100)；若存在叶文件 `<dir>/<seg>.ink`，后续子段禁止穿透进入 `<dir>/<seg>/`，报 [`INK-S0106`](diagnostics.md#模块导入与查询环-ink-s0100)。
   - 物理文件同一性（符号链接解析后唯一文件键）映射到两个不同规范模块路径时，报 [`INK-S0104`](diagnostics.md#模块导入与查询环-ink-s0100)。
   - 对依赖包 `.inkmeta` 路径解析时，同步核验 [`ModuleInterface::isConcreteModule()`](session.md#arch-sema-session)：无 `mod.ink` 的空中间目录节点产出 `ResolvedModuleTarget{IsConcreteModule = false, Module = DirModId}`，允许 `from dep.a import child` 经 `probeChildModule` 定位子模块，而 `import dep.a;` 与 `from dep.a import *` 直接拒斥非实存目录节点（报 [`INK-S0111`](diagnostics.md#模块导入与查询环-ink-s0100) / [`INK-S0115`](diagnostics.md#模块导入与查询环-ink-s0100)）。
2. **相对路径求值**：
   - 仅 `FromImportDecl` 允许 `RelativePrefix`。设点号总数为 `DotCount`（`.` 计 1、`..` 计 2、`...` 计 3，累计相邻点号 Token）：从当前模块所在目录（`a/b.ink` 与 `a/mod.ink` 均位于 `a/`）向上回退 `DotCount - 1` 级；越出包根时报 [`INK-S0107`](diagnostics.md#模块导入与查询环-ink-s0100)。
3. **直接导入（`DirectImportDecl`）**：
   - 禁止直接导入当前模块自身（[`INK-S0108`](diagnostics.md#模块导入与查询环-ink-s0100)）。
   - 每个模块根创建时即在 `ModuleNamespaces` 下预挂载 `"std"` 根及其子项 `std.builtin`（以及仅在 `BootstrapMode::Normal` 与 `BootstrapMode::BuildingStdConcurrency` 下预挂载 `Session.coreModules()` 对应的 `std.core` 子树；`NoCore`、`BuildingBuiltin`、`BuildingCore` 均不预挂载 `std.core`），保证显式 `import std.collections;` 直接合并入同一 `"std"` 命名空间树而不遮蔽预置 `std.builtin.*`/`std.core.*`。
   - 无 `as Alias` 时，将路径各段逐级合并入本模块的 `NamespaceTreeNode` 前缀树，仅标记末段对应可访问 `ModuleId`（未单独导入的中间节点保持 `BoundModule = std::nullopt`，访问中间模块报 [`INK-S0109`](diagnostics.md#模块导入与查询环-ink-s0100)）；若有 `as Alias`，仅在模块根作用域绑定单个 `Alias -> TargetModule`（在 `NamespaceTreeNode` 上标记 `IsAlias = true` 并保存 `BoundSource`/`BoundSpan`，确保与后续普通包根段冲突时准确报 [`INK-S0210`](diagnostics.md#名称解析作用域与可见性-ink-s0200)）。`import std.*` 产生的根段 `std` 豁免 [`INK-S0212`](diagnostics.md#名称解析作用域与可见性-ink-s0200)，但仍须核对命名空间根段与同模块顶层声明的重名冲突（[`INK-S0210`](diagnostics.md#名称解析作用域与可见性-ink-s0200) / [`INK-S0112`](diagnostics.md#模块导入与查询环-ink-s0100)）。
   - 直接导入具体模块时同步调用 `ExtendRegistry::activateModuleExtensions` 激活目标模块自身的全部公开 `extend`（`BootstrapMode::Normal` 与 `BootstrapMode::BuildingStdConcurrency` 下亦对 `Session.coreModules()` 全部子模块自动激活公开 `extend`）。
   - 同时导入 `a` 与 `a.b`（或 `a.b.c`）时，访问 `a.b` 前检查 `a` 是否亦公开导出符号 `b`，若是则报 [`INK-S0112`](diagnostics.md#模块导入与查询环-ink-s0100)。
4. **`from m import ...` 四态消歧与同 SCC 终审同步（`ImportBinder`）**：
   - 允许 `m == selfMod` 进入 `from m import Name [as Alias]` 四态消歧（使目录模块 `pkg/a/mod.ink` 中的 `from . import child;` 正常绑定子模块 `pkg.a.child`）；仅当 `Name` 落入 `selfMod` 自身声明（或与子模块产生歧义）时，以及任意 `from selfMod import *` 时，报 [`INK-S0108`](diagnostics.md#模块导入与查询环-ink-s0100)。
   - **同 SCC 持续追踪不变量**：在 Phase 1 模块 SCC 展开不动点收敛且完成同 SCC 顶层声明的 `#[init]` 前签名属性解码之前，**凡指向仍在展开中的同 SCC 模块 `m` 的任意 `from m import Name [as Alias]`（无论本轮初步命中情况 2、情况 3 还是情况 4）以及任意 `from m import *`，均必须保留在 `PendingSameSccImports` 中**：非终审轮次中暂不提前终结 `INK-S0113` / `INK-S0114` / `INK-S0201` / `INK-S0230`、不提前导入尚未完成 `#[init]` 属性解码的声明，并在每轮不动点持续增量合入新展开的公开声明与重载集；待 SCC 展开与顶层 `#[init]` 前签名解码全部收敛后，由 `rebindDeferredSameSccImports(Scc, /*IsFinalPass=*/true)` 统一终审全部歧义/可见性/`#[init]`/未定义诊断并定格精确的 `ExplicitImport` 与 `DisambiguationProbe` 边。
   - 对 `from m import Name [as Alias]`：先调用 `probeSubmodule(m, Name)` 探测是否存在合法子模块 `m.Name`（当 `Name == "mod"` 或 `m` 本身是叶文件模块 `<seg>.ink` 时，`probeSubmodule` 直接返回 `std::nullopt` 而不发射 `INK-S0101` / `INK-S0106`，使 `from m import mod;` 与叶模块符号导入正常工作，遵守 [`basic-module-path`](../../semantic/01-basic-concepts.md#basic-module-path)），同时经 `ModuleInterface` 查询模块 `m`（若 `m` 对应 `isConcreteModule() == true` 的实存模块）中名为 `Name` 的导出桶 `Exported` 与 `probeHiddenDeclPresence(Name)`（若任一调用返回 `ModuleLoadError`，立即中止并上报 [`INK-M0001`–`INK-M0003`](../inkmeta/format.md#arch-inkmeta-diagnostics)，绝不吞噬为未定义）：
     1. 子模块与同名声明（不限可见性）同时存在 → 若 `m == selfMod` 报 [`INK-S0108`](diagnostics.md#模块导入与查询环-ink-s0100)，否则报歧义 [`INK-S0113`](diagnostics.md#模块导入与查询环-ink-s0100)；
     2. 仅存在声明 → 若 `m == selfMod` 报 [`INK-S0108`](diagnostics.md#模块导入与查询环-ink-s0100)；否则先查 `HiddenDeclPresence` 含 `HasInitHook` 报 [`INK-S0114`](diagnostics.md#模块导入与查询环-ink-s0100)，再仅当 `Exported.empty() && HasPrivateDecl` 时报 [`INK-S0230`](diagnostics.md#名称解析作用域与可见性-ink-s0200)，否则导入全部公开重载或单个公开声明（公开重载与同名私有重载共存时正常导入公开集合）并记录对 `m` 的显式导入边；
     3. 仅存在子模块 → 若探测到的 `TargetSubmodule == selfMod`（如在 `pkg/a/b.ink` 中写 `from . import b;`）报 [`INK-S0108`](diagnostics.md#模块导入与查询环-ink-s0100)；否则绑定子模块并记录对子模块的显式导入边（对父模块 `m` 仅记 `DisambiguationProbe` 增量探针依赖与 `QueryKind::NegativeNameProbe`，不记显式导入边！），同时激活该子模块自身的全部公开 `extend`；
     4. 均不存在 → 记录 `QueryKind::NegativeNameProbe`（若 `IsFinalPass == true` 报未定义 [`INK-S0201`](diagnostics.md#名称解析作用域与可见性-ink-s0200)）。
   - 对 `from m import *`：若 `m == selfMod` 报 [`INK-S0108`](diagnostics.md#模块导入与查询环-ink-s0100)；若 `m` 非实存模块（`!IsConcreteModule`）报 [`INK-S0115`](diagnostics.md#模块导入与查询环-ink-s0100)；否则经 `ModuleInterface::allExportedDecls()` 跳过 `#[init]` 钩子、子模块与 `m` 自身导入，引入全部公开顶层声明并激活 `m` 自身的全部公开 `extend`，始终记录对 `m` 的显式导入边（同 SCC 目标在每轮展开不动点及 `IsFinalPass` 终审中同步新增导出并剔除已解码为 `#[init]` 的声明）。
5. **去重、冲突与跨模块重载合并（[`basic-module-import-conflict`](../../semantic/01-basic-concepts.md#basic-module-import-conflict)）**：
   - 相同本地名指向同一 `ModuleId` 时幂等去重；函数重载导入按单个 `hir::DefId` 逐项幂等去重合并（而非仅在整桶集合完全相等时去重），从而安全合并跨模块重导入或部分重叠重载；`from std.builtin import string;` 或 `from std.builtin import *` 导入内置硬保留实体自身（无改名冲突）时豁免 [`INK-S0212`](diagnostics.md#名称解析作用域与可见性-ink-s0200)。
   - 其余与硬保留名冲突报 [`INK-S0212`](diagnostics.md#名称解析作用域与可见性-ink-s0200)；非函数实体、模块别名或命名空间根与不同实体冲突报 [`INK-S0210`](diagnostics.md#名称解析作用域与可见性-ink-s0200)；多个函数声明（本地 + 导入）并入同一重载集，按 [`basic-overload-dims`](../../semantic/01-basic-concepts.md#basic-overload-dims)、[`basic-overload-excluded`](../../semantic/01-basic-concepts.md#basic-overload-excluded) 与 [`basic-init-hook`](../../semantic/01-basic-concepts.md#basic-init-hook) 在 Phase 2 由 [`OverloadCoexistenceChecker`](types.md#arch-sema-nominal-hierarchy) 核验签名共存性（含禁止任何 `#[init]` 钩子参与重载）。

```cpp
namespace ink::sema
{
    enum class ModuleDepKind : std::uint8_t
    {
        ConservativeCandidate, // 仅用于 Phase 0 静态保守 SCC 建图；Phase 1 展开定格时由 replaceDependencies 清除
        ExplicitImport,        // 计入 basic-init-order 与跨包 DAG
        ImplicitBuiltin,       // 自动依赖 std.builtin
        ImplicitCore,          // Normal 模式自动依赖 std.core
        ImplicitDefaultMap,    // 实际使用默认 Map（字面量桥接或 Prelude 直接查名）时追加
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

## 作用域树与四层非限定查找顺序

`NameResolver` 用元素地址稳定的 `std::deque<LexicalScopeNode>` 存储所有 `LexicalScopeNode`，由 `ScopeKind` 精确控制可见性截断、顺序生效、遮蔽和 `Self` 绑定边界：

| `ScopeKind` | 声明顺序语义 | 外层局部截断 | 同层局部遮蔽规则 | `Self` 绑定 |
| --- | --- | --- | --- | --- |
| `Prelude` | 顺序无关 | 根 | 软预声明可被模块层遮蔽；硬保留名模块顶层禁止重声明 | 无 |
| `ModuleRoot` | 顺序无关（前向引用合法） | 根 | 仅合法函数重载可同名；禁止重声明硬保留名（`BootstrapMode::BuildingBuiltin` 构建 `std.builtin` 自身声明 `slice`/`mut_slice`/`string` 时豁免） | 无 |
| `TemplateParams` | 左到右（后续参数与默认值可见前序参数） | 透传 | 严禁被任何内层模板参数、成员、形参或局部声明遮蔽（[`INK-S0215`](diagnostics.md#名称解析作用域与可见性-ink-s0200)） | 透传（允许如 `struct Outer { template[T: type = Self] struct Inner {} }` 中引用外层 `Self`）；若所属宿主声明本身为 `struct`/`class`/`union`/`enum`/`interface`/`extend`（含顶层模板），`ForbidsSelfRedecl = true`，禁止声明名为 `Self` 的模板参数（[`INK-S0220`](diagnostics.md#名称解析作用域与可见性-ink-s0200)） |
| `BaseClause`（类型与接口的基类/父接口子句） | 顺序无关 | 透传外层（不搜索宿主自身成员表与自身基类链，防基类解析环） | 仅委托父级 `TemplateParams` 与外层作用域 | 对复合类型绑定当前类型 `BoundSelfType` 且 `ForbidsSelfRedecl = true`；对接口置 `ForbidsSelfUse = true` 且 `ForbidsSelfRedecl = true`（禁止使用或重声明 `Self`，[`INK-S0220`](diagnostics.md#名称解析作用域与可见性-ink-s0200)） |
| `NominalBody`（`struct`/`class`/`union`/`enum` 成员体） | 顺序无关 | 若为局部类型，截断外层运行期局部值绑定，**允许只读访问外层可见 `comptime const` 与 `comptime var`** | 直接字段按展开后名字判重（无视卫生标记，[`INK-S0211`](diagnostics.md#名称解析作用域与可见性-ink-s0200)） | 绑定当前类型，`ForbidsSelfRedecl = true`（该作用域及所有内层禁止重声明 `Self`，[`INK-S0220`](diagnostics.md#名称解析作用域与可见性-ink-s0200)） |
| `InterfaceBody`（接口成员体） | 顺序无关 | 若为局部接口，同 `NominalBody` | 同 `NominalBody` | `ForbidsSelfUse = true` 且 `ForbidsSelfRedecl = true`，**硬禁止使用或重声明 `Self`**（不查找外层 `Self`，报 [`INK-S0220`](diagnostics.md#名称解析作用域与可见性-ink-s0200)） |
| `ExtendBody` | 顺序无关 | 根 | 扩展成员登记冲突在 `ExtendValidator` 检查 | 绑定 `extend` 目标类型 `T`，`ForbidsSelfRedecl = true`（所有内层禁止重声明 `Self`，[`INK-S0220`](diagnostics.md#名称解析作用域与可见性-ink-s0200)） |
| `ComptimeDeclForIter`（声明级 `comptime for` 单轮迭代） | 顺序无关（仅持有本轮循环变量的合成 `comptime const` 快照绑定） | 透传外层容器与 `Self` | 本轮循环变量遮蔽外层同名符号；本轮展开声明的名称仍登记至外层容器作用域，但其 `SemDeclHeader::LexicalScope` 指向本迭代作用域 | 透传 |
| `FuncParams` | 顺序无关（同列表无重名） | 局部函数截断外层局部值绑定，仅允许继续访问外层局部类型、类型别名、局部函数与 `comptime const`（禁读外层运行期局部与 `comptime var`，报 [`INK-S0225`](diagnostics.md#名称解析作用域与可见性-ink-s0200)） | 主体块可遮蔽形参 | 透传（处于 `Self` 受限作用域内时禁止重声明 `Self`） |
| `LambdaParams` | 顺序无关（同列表无重名） | 截断未捕获的外层运行期局部值绑定，但**允许只读访问外层可见 `comptime const` 与 `comptime var`**（遵循 [`ct-var-scope`](../../semantic/08-comptime-and-metaprog.md#ct-var-scope)） | 主体块可遮蔽形参 | 透传（处于 `Self` 受限作用域内时禁止重声明 `Self`） |
| `HeaderInit`（`if`/`elif`/`switch`/`for` 头） | 左到右 | 透传 | 后续 `elif` 头与主体块可遮蔽前序头部绑定 | 透传 |
| `LexicalBlock` | 严格源码顺序（按 `OrderOrdinal` 递增，**每次局部声明均同步递增 `CurrentSegmentScopeMark`**） | 透传 | 仅后续局部值绑定可遮蔽先前的局部值绑定；单条 `VarDecl`（含解构与非解构多绑定 `var a = 1, a = 2;`）内禁止重名（[`INK-S0210`](diagnostics.md#名称解析作用域与可见性-ink-s0200)）；局部 `FuncDecl`/`CompositeTypeDecl`/`InterfaceDecl`/`TypeAliasDecl`（AST 以 `DeclSlotKind::Local` 标识）禁止与同块同卫生上下文内的其他声明重名（[`INK-S0210`](diagnostics.md#名称解析作用域与可见性-ink-s0200)）；`VarBinding` 与局部 `TypeAliasDecl` 右侧求值完后才递增 `OrderOrdinal` 入域；局部 `FuncDecl`/`CompositeTypeDecl`/`InterfaceDecl` 自声明头入域 | 透传（处于 `Self` 受限作用域内时禁止局部重声明 `Self`） |

**非限定查找确定性算法（`NameResolver::lookupUnqualified`）**

1. **特殊标识符拦截**：若 `Name == "Self"`，沿作用域链定位最近绑定 `BoundSelfType` 或置 `ForbidsSelfUse = true` 的类型或 `extend` 作用域（命中 `ForbidsSelfUse == true` 即 `InterfaceBody` 或接口 `BaseClause` 报 [`INK-S0220`](diagnostics.md#名称解析作用域与可见性-ink-s0200)，而不被外层 `TemplateParams` 的 `ForbidsSelfRedecl` 误拦）；不在任何类型/扩展内时退化为普通标识符查找。在类/结构体/扩展方法体与 `@wrap` 包装体内，上下文接收者 `self`（与 `Self`/`super` 一致）豁免词法卫生失配校验。同时 `declareSymbol` 经 `isInsideSelfRestrictedScope`（沿父链检查 `ForbidsSelfRedecl`）在任意 `BaseClause`/`NominalBody`/`InterfaceBody`/`ExtendBody`、其自身 `TemplateParams` 及所有内层一律禁止重声明名为 `Self` 的符号（[`INK-S0220`](diagnostics.md#名称解析作用域与可见性-ink-s0200)）。
2. **第 1–2 层由内向外词法链统一遍历（局部作用域与内嵌类型/扩展交错保序）**：沿 `UseScope` 父链逐级向上遍历，确保内层局部类型的静态成员优先于外层块的 `comptime const`：
   - **局部块/头部/形参/捕获/模板参数/`ComptimeDeclForIter`/`BaseClause`**：遵守截断边界（局部函数截断运行期局部与 `comptime var`；Lambda 与局部类型截断运行期局部，放行外层 `comptime var` 只读访问；`BaseClause` 仅处理 `Self` 语义并直接透传父级 `TemplateParams` 与外层作用域，不检索宿主成员与基类）。若某外层局部绑定被截断，**绝不立即中止报错**，仅暂记 `BlockedOuterLocalHint` 并继续穿透查找外层与 Prelude；仅当所有外层均返回 `NotFound` 且存在 `BlockedOuterLocalHint` 时，才回退报告 `BlockedOuterLocalCapture`（[`INK-S0225`](diagnostics.md#名称解析作用域与可见性-ink-s0200)）。在每个 `LexicalBlock` 中仅考虑 `Entry.VisibleFromOrder <= UseOrder` 且 `HygieneTable::isSubsetCompatible(Entry.Hygiene, RefHygiene)` 的绑定，选取卫生最具体且最晚生效者 `BestBinding`；在模板定义点（Phase 1）或 Phase 1 展开不动点（`AllowDeferPendingExpansion == true`）仅当存在待展开掩码满足 `Mask.VisibleFromOrder <= UseOrder`、且（无 `BestBinding` 或 `Mask.VisibleFromOrder > BestBinding.VisibleFromOrder`）且可能引入同名绑定时，才返回 `LookupOutcomeKind::DependsOnPendingExpansion`。
   - **类型/接口/扩展作用域**：先查本类型/扩展的模板参数、嵌套类型、类型别名与 `static` 成员（不查实例字段与实例方法）；对 `ExtendBody` 同步将第 2 层查找转发至目标类型 `T` 主定义的嵌套类型、类型别名、`static` 成员及其基类链（同样过滤跨模块 `private` 成员）；若 `RefHygiene` 属 `DefinitionSite` 且未命中，同时检查同 `LastExpansionMark` 产出的兄弟 `CallSite` 静态/类型成员；若沿基类链（含从 `.inkmeta` 懒加载的基类）向上查找，须过滤掉跨模块基类中的 `private` 静态成员、嵌套类型与类型别名。若在模板定义点（Phase 1）或 Phase 1 展开不动点（`AllowDeferPendingExpansion == true`）当前容器存在待展开 `PendingExpansions` 或 `HasDependentBaseOrTarget == true`（覆盖模板类依赖基类与泛型 `extend` 依赖目标类型），返回 `LookupOutcomeKind::DependsOnPendingExpansion`。若发现同名实例成员，**绝不在此处截断报错**，仅暂记 `HiddenInstanceMemberHint` 并继续穿透查找外层、第 3 层与第 4 层；仅当后续全部返回 `NotFound` 且无 `BlockedOuterLocalHint` 时，才回退报告 [`INK-S0203`](diagnostics.md#名称解析作用域与可见性-ink-s0200)（遵循 [`basic-prelude-builtin`](../../semantic/01-basic-concepts.md#basic-prelude-builtin)）。
3. **第 3 层（模块顶层声明、导入符号与命名空间树）**：按卫生规则检查。若在 Phase 1 展开不动点（`AllowDeferPendingExpansion == true`）未命中已登记声明，且 `ModuleRoot` 存在可能引入同名声明的 `PendingExpansions`，返回 `LookupOutcomeKind::DependsOnPendingExpansion` 供外层在 `ExpansionDeferTrap` 下暂挂重试。禁止调用、取值或限定引用同模块或跨模块的 `#[init]` 钩子（命中 `#[init]` 钩子报 [`INK-S0116`](diagnostics.md#模块导入与查询环-ink-s0100)）。若 `RefHygiene` 属 `DefinitionSite`（来自他模块的 `quote` 模板）且局部未命中：先查同次展开生成的兄弟 `CallSite` 声明，再通过 [`ModuleInterface::lookupInModuleRootScope`](session.md#arch-sema-session) 切换至 `RefHygiene.OriginModule` 的第 3、4 层查找并消费其 `ModuleRootLookupResult`（同时覆盖顶层声明、`from ... import` 绑定以及模块命名空间根/模块别名；跨模块命中运行期符号须为 `public`，否则报 [`INK-S0230`](diagnostics.md#名称解析作用域与可见性-ink-s0200)）。
4. **第 4 层（隐式 Prelude）**：依次查 `std.builtin`、`std.core` 的 **10 项 Prelude 白名单**（[`WellKnownItems::isCorePreludeExport`](session.md#arch-sema-core-items)，仅在 `BootstrapMode::Normal` 与 `BootstrapMode::BuildingStdConcurrency` 下生效，不泄漏 `CharIterator` 等非 Prelude 导出）与软重导出 `Map`（直接命中 `Map` 时同步向 `ModuleGraph` 登记 `ModuleDepKind::ImplicitDefaultMap` 边）。

## 独立标签命名空间（`LabelScopeStack`）

循环（`while`、`do-while`、`for`、`comptime for`）与 `switch` 标签归属独立名称空间（[`basic-namespace-single`](../../semantic/01-basic-concepts.md#basic-namespace-single)）：
- 标签同时遵循词法卫生（[`meta-quote-hygiene`](../../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene)）：静态标签携带 `HygieneId` 与展开点手写标签隔离，动态 `$#(str)` 标签属 `CallSite`。压入标签前按名称与**同展开上下文双向等价**（`HygieneTable::sameExpansionContext`，而非单向 `isSubsetCompatible`）检查直至最近 `LabelNamespaceBarrier` 的活跃栈冲突，冲突经 [`SemaDiagEmitter`](diagnostics.md#arch-sema-diagnostics) 报 [`INK-S0240`](diagnostics.md#名称解析作用域与可见性-ink-s0200)。
- 严格区分两类控制栅栏：进入局部函数、Lambda 或局部类型方法体时压入 `LabelNamespaceBarrier`（既阻断跳转又开启独立标签重名空间）；进入 `DeferStmt` 或 `ComptimeBlock` 时压入 `JumpOnlyBarrier`（仅阻断 `break`/`continue` 跨越，但内层新标签仍须与外层检查重名）；进入运行期 `if`/`elif`/`else` 分支时压入 `RuntimeBranch` 帧（阻断跨越运行期分支的 `comptime break`/`comptime continue`，同时允许普通运行期 `break`/`continue` 穿透），越界逃逸报 [`INK-S0860`](diagnostics.md#所有权构造与流分析-ink-s0800) / [`INK-S0861`](diagnostics.md#所有权构造与流分析-ink-s0800)。
- 块体 `comptime for` 的 `ActiveLabelFrame` 同时保存外层跳出目标（`LoopOrSwitchId` / `TargetCleanupScope`，响应 `break`）与当次迭代继续目标（`ContinueLoopOrSwitchId` / `ContinueCleanupScope`，响应 `continue` 跳出当次迭代块并进入下一展开块）。

## 可见性边界（`VisibilityChecker`）

- 遵循模块级私有封装（[`basic-vis-default`](../../semantic/01-basic-concepts.md#basic-vis-default)）与继承可见性（[`basic-vis-inherited`](../../semantic/01-basic-concepts.md#basic-vis-inherited)）：接口方法与枚举变体继承宿主类型的可见性；类/值类型采纳的接口默认方法在宿主上对外恒为 `public`（经 `VisibilityAccessContext::IsAdoptedInterfaceDefault` 识别，[`iface-class-ref-self`](../../semantic/06-oop-and-interfaces.md#iface-class-ref-self)）；跨模块 `DefinitionSite` 编译期访问经 `VisibilityAccessContext::IsComptimeDefinitionSiteAccess` 与 `VisibilityAccessContext::DefinitionSiteOriginModule` 按起源模块放行（对 `TargetOwnerModule == DefinitionSiteOriginModule` 的纯编译期声明与编译期函数/常量放行）；其余声明当且仅当有效可见性为 `Public` 或 `FromModule == TargetOwnerModule` 时允许访问；`__deinit__` 例外免检（[`drop-raii-aggregate`](../../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate)）；显式接口实现禁止经宿主普通名称访问（[`INK-S0542`](diagnostics.md#类继承接口与扩展-ink-s0500)）。
- **未决钩子 `[OPEN]`**：`VisibilityChecker::checkPublicSignatureConsistency` 预留给 [`basic-vis-consistency`](../../semantic/01-basic-concepts.md#basic-vis-consistency)，规范定稿前默认放行且不擅增限制。

## 模块可见扩展索引（`ExtendRegistry`）

- `ExtendRegistry` 持有 `SemaSession&`，对源码模块读取 `OwnedByModule`，对 `.inkmeta` 依赖模块经 [`ModuleInterface::ownedPublicExtensions()`](session.md#arch-sema-session) 懒加载源模块**自身公开的 `extend`**（按 [`extend-methods`](../../semantic/06-oop-and-interfaces.md#extend-methods)，间接导入绝不传递扩展，源模块的私有扩展绝不泄漏）。
- 泛型模板内部查找扩展时，使用**模板定义模块**的可见扩展表（定义点闭合原则），绝不混入调用方模块额外导入的扩展。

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
            std::uint32_t VisibleFromOrder = 0;
            std::unordered_set<core::Name> KnownStaticNames;
            bool HasWildcardSpliceOrDynamic = false;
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
            bool HasDependentBaseOrTarget = false;  // 模板类存在依赖基类或泛型 extend 存在依赖目标类型时置 true，使 Phase 1 第 2 层延迟查找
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
    };

    struct QualifiedModuleLookupResult
    {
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

            // 局部块每次新声明（含首次声明与遮蔽）均分配新段 ScopeMark；同作用域不同 ExpansionMark 的私有非字段声明允许卫生共存。
            bool declareSymbol(ScopeId Scope, core::Name Name, ScopeBindingEntry Entry, core::SourceId Source, core::SourceRange Span);
            void registerPendingExpansion(ScopeId Scope, PendingExpansionMask Mask);
            void bindNamespacePath(ModuleId Importer, std::span<const core::Name> PathSegments, ModuleId TargetModule, core::SourceId Source, core::SourceRange Span);
            void bindModuleAlias(ModuleId Importer, core::Name Alias, ModuleId TargetModule, core::SourceId Source, core::SourceRange Span);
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
            explicit VisibilityChecker(const SemaSession& Session);

            bool canAccess(hir::DefId TargetDecl, const VisibilityAccessContext& Access) const noexcept;
            bool checkAccessOrDiagnose(hir::DefId TargetDecl, const VisibilityAccessContext& Access, core::SourceId UseSource, core::SourceRange UseSpan) const;

            // [OPEN] 预留 basic-vis-consistency 校验钩子，规范确定前固定返回 true。
            bool checkPublicSignatureConsistency(hir::DefId PublicDecl) const noexcept;

        private:
            const SemaSession& Session;
    };

    class ExtendRegistry final
    {
        public:
            explicit ExtendRegistry(SemaSession& Session);

            void registerOwnedExtension(ModuleId OwnerModule, hir::DefId ExtendDef);
            void activateModuleExtensions(ModuleId ImporterModule, ModuleId SourceModule);
            // 按本模块声明序与源模块导入序确定性返回，对 .inkmeta 模块经 ModuleInterface::ownedPublicExtensions() 懒加载。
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

- **标记模型与模块根隔离**：每个 `HygieneEntry` 保存 `{OriginModule, IsCallSite, LastExpansionMark, MarksOffset, MarksCount}`，通过偏移区间索引 `MarkArena` 中的有序 `HygieneMark` 序列（含词法层级/同块遮蔽段 `ScopeMark` 与每次 `quote` / `@decorator` 展开分配的唯一 `ExpansionMark`），并经 `HygieneTable::marksOf(Id)` 按需切片读取，避免容器扩容导致悬垂 `std::span`。`HygieneTable::rootHygieneForModule(Module)` 为每个不同 `ModuleId` 分配并固定附带**唯一模块根 `ScopeMark`**（永不返回空集合 `∅`），确保来自模块 `ModC` 的 `quote` 模板标识符不会因 `∅ ⊆ Ref.Marks` 误匹配模块 `ModA` 的手写声明。`HygieneId` 定义归属轻量头 [`sema_ids.h`](session.md#arch-sema-session)（SSOT）。
- **子集兼容性与最具体选择**：局部查找中，声明 `D` 仅当 `D.Marks ⊆ Ref.Marks` 时对引用 `Ref` 可见；多个满足条件的声明中按 `specificityScore`（匹配标记数，其次较晚局部声明序）选出唯一最具体者。同块每次发生局部声明（包括首次声明与后续遮蔽）均向当前块分配新的分段 `ScopeMark`，确保在局部 `var y = 1;` 之前构造的 `quote { y }` 不含后续段标记，不会误捕获同块内后声明的局部变量或遮蔽变量。
- **`CallSite` vs `DefinitionSite`**：
  - 静态命名的局部声明、标签与默认/`private` 辅助声明保留 `IsCallSite = false` 并将本次 `ExpansionMark` 写入 `Marks` 与 `LastExpansionMark`，从而严格隔离于展开点手写名称（同一类型直接字段按展开后名字判重除外；同作用域不同 `ExpansionMark` 下的私有非字段辅助声明可卫生共存）。
  - 动态名称 `$#(str)`、动态标签、显式 `public` 声明、接口方法、枚举变体、兑现接口的方法与语言协议方法标记 `IsCallSite = true`：**其 `Marks` 完整保留 `ExpansionSiteBase` 既有的全部标记（含外层宏嵌套调用链已带有的 `ExpansionMark`），仅不追加本次新的 `ExpansionMark`**（本次展开溯源由 `LastExpansionMark` 与 `DeclOrigin::ExpansionChain` 独立保留）。因此顶层展开点的手写代码自然满足 `D.Marks ⊆ Ref.Marks`，嵌套宏 `M1` 调用 `M2` 产出的 `CallSite` 声明亦能安全融入 `M1` 的展开域而不被破坏。
- **跨模块 `DefinitionSite` 回退**：模板自有裸标识符在局部或类型上下文未命中时，先查同 `LastExpansionMark` 产出的兄弟 `CallSite` 声明（覆盖第 2 层与第 3 层），再经 `ModuleInterface::lookupInModuleRootScope` 查 `OriginModule` 的顶层与 Prelude。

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

    struct HygieneEntry
    {
            ModuleId OriginModule;
            bool IsCallSite = false;
            std::uint32_t LastExpansionMark = 0;
            std::uint32_t MarksOffset = 0;
            std::uint32_t MarksCount = 0;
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
            std::span<const HygieneMark> marksOf(HygieneId Id) const noexcept;
            bool isSubsetCompatible(HygieneId DeclHygiene, HygieneId RefHygiene) const noexcept;
            bool sameExpansionContext(HygieneId Left, HygieneId Right) const noexcept; // 双向比对 ExpansionMark 集合是否等价，供标签冲突与局部私有声明判重使用
            std::size_t specificityScore(HygieneId DeclHygiene) const noexcept;
            bool sharesExpansionMark(HygieneId Left, HygieneId Right) const noexcept;

        private:
            std::uint32_t NextScopeMark = 1;
            std::uint32_t NextExpansionMark = 1;
            std::vector<HygieneMark> MarkArena;
            std::deque<HygieneEntry> Entries;
            std::unordered_map<std::uint32_t, HygieneId> ModuleRootHygiene;
    };
} // namespace ink::sema
```
