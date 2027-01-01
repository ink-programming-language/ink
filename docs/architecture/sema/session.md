# `ink::sema::session` 编译会话、语言项自举与目标适配

- **源码路径**：`src/include/ink/sema/session/`（`sema_ids.h`、`sema_records.h`、`sema_context.h`、`sema_session.h`、`sema_services.h`、`module_interface.h`、`well_known_items.h`、`sem_decl.h`）、`src/lib/sema/session/`
- **关联规范**：[`basic-module-path`](../../semantic/01-basic-concepts.md#basic-module-path)、[`basic-prelude-builtin`](../../semantic/01-basic-concepts.md#basic-prelude-builtin)、[`basic-prelude-reserved`](../../semantic/01-basic-concepts.md#basic-prelude-reserved)、[`type-string`](../../semantic/02-types-and-conversions.md#type-string)、[`type-builtin-representation`](../../semantic/02-types-and-conversions.md#type-builtin-representation)、[`type-optional`](../../semantic/02-types-and-conversions.md#type-optional)、[`type-builtin-runtime`](../../semantic/02-types-and-conversions.md#type-builtin-runtime)、[`ffi-abi`](../../semantic/09-layout-and-ffi.md#ffi-abi)

---

### arch-sema-session

**编译会话、声明实体表与模块接口抽象** `[DONE]`

`SemaContext` 保存跨包只读服务（前端上下文、资源上限快照 `SemaConfigLimits` 与 Lint 注册表 `LintRegistry`，不持有任何以会话临时 `DefId` 为键的可变状态，也不反向依赖 `expand` 头文件）；`SemaSession` 是单次包编译的全部可变语义状态总管，集中拥有以下子系统：

- **轻量身份头（`sema_ids.h`）、纯数据记录头（`sema_records.h`）与阶段服务组合**：`sema_ids.h` 独立声明 `ModuleId`、`ScopeId`、`HygieneId`、`StageViewId` 与 `CodeFragmentId`（与 [`HygieneTable`](resolve.md#arch-sema-quote-hygiene) 及 [`QuoteSpliceEngine`](expand.md#arch-sema-quote-splice) 解耦）；`sema_records.h` 集中定义 `SemaSession` 持久持有的纯数据记录（`DeclAttrSummary`、`AttributeDef`、`DecoratorDef`、`TemplateSkeleton`、`ExpandedContainer`、`ValidatedExtend`、`NominalHierarchyInfo`、`CodeFragmentRecord`、`Phase1BindingTable` 等，仅依赖 `core`/`frontend`/`hir`/`sema_ids.h`，无上向包含，彻底避免 MSVC `std::deque<不完整类型>` 编译错误与头文件环）；在当前 Stage 1 标量路径中，[`SemaDriver`](driver.md#arch-sema-driver) 通过私有 `PhaseServices`（`src/lib/sema/driver/phase_services.h`）按值独占拥有全部阶段服务并采用构造函数依赖注入（避免公开 24 个可空服务指针），待后续阶段引入跨阶段循环回调时再按需抽取窄回调视图；仅 `sema_session.cpp` / `session_runtime.cpp` 负责总装配构造与析构会话子系统。
- [语法根表](generics.md#arch-sema-syntax-root)及绑定条目由会话存储，`Phase1BindingTable` 借用两张表。无绑定条目的延迟语法根也必须登记。声明头通过 `InheritedAllowLintMask` 保存[词法抑制上下文](diagnostics.md#arch-sema-lint-allow)。
- **模块注册表（`Modules`）**：按[规范化模块路径](../../semantic/01-basic-concepts.md#basic-module-path)分配唯一 `ModuleId`，并用物理文件索引（规范路径 / inode-VolumeId）检测别名冲突（报错 [`INK-S0104`](diagnostics.md#模块导入与查询环-ink-s0100)）。所有模块（本包源码、依赖包 `.inkmeta` 与[内存检查快照](../toolchain/workspace/scheduler.md#arch-workspace-check)）统一经 `ModuleInterface` 抽象对外提供查询；所有可失败的懒加载查询均返回 `std::expected<..., ModuleLoadError>`（由 [`InkMetaModuleProvider`](../inkmeta/schema.md#arch-inkmeta-reuse) 完整保留 `inkmeta::MetaError` 的分区、记录索引与字节偏移映射为 `sema::ModuleLoadError`），严禁将元数据损坏吞噬为“名称不存在”或 SFINAE 淘汰。跨阶段传递见[依赖加载失败](driver.md#arch-sema-load-failure)。
- **声明来源**。登记时按[声明引入位置](../frontend/parser.md#arch-frontend-decl-origin)将声明来源写入 `DeclOrigin`，逐个保留同一载体上不同绑定的来源。[函数体内起源](../hir/nodes.md#arch-hir-origin)按父链在前的顺序登记到 `HirOrigins`，原始构建和 [`TokenOrigin` 解码](../inkmeta/schema.md#arch-inkmeta-fragments)共用同一接口。
- **全局声明表与全部持久语义表（`SemaSession` 集中托管）**：每个声明（源码声明、展开生成声明、装饰器产物、`Wrap` 匿名原实现、`AttributeDecl` 伴生记录结构体、导入元数据声明）在会话内分配唯一 `hir::DefId{ModuleIndex, LocalDefIndex}`。除 `SemDeclHeader` 外，`SemaSession` 集中拥有全部跨阶段持久数据表（`SemFunctionDetail`、`SemVarDetail`、`SemTypeAliasDetail`、`SemEnumVariantDetail`、`DeclAttrSummary` 稳定 `std::deque`、`AppliedAttribute`/`ExpansionPoint`、`AttributeDef`、`DecoratorDef`、`TemplateSkeleton`、`QuoteTemplateRecord`、`CodeFragmentRecord`、`ExpandedContainer`、`ValidatedExtend`、`NominalHierarchyInfo`、驻留 `MonomorphKey` 池及当前包 `PreprocEnvDigest`），确保 [`InkMetaSerializer`](../inkmeta/schema.md#arch-inkmeta-reuse) 与 [`ink::codegen`](../codegen/README.md#arch-codegen) 仅凭 `SemaSession&` + `SemaCompileOutput&` 即可读取全部持久化语义数据，无需反向访问阶段服务私有状态。
- **诊断、查询、类型与常量存储**：`SemaSession` 直接拥有 [`SemaDiagEmitter`](diagnostics.md#arch-sema-diagnostics)、[`LintScopeStack`](diagnostics.md#arch-sema-lint-allow)、[`hir::HirArena`](../hir/builder.md#arch-hir-builder)、[`hir::TypeTable`](../hir/types.md#arch-hir-types)、[`hir::LayoutTable`](../hir/types.md#arch-hir-types)、[`ConstValPool`](comptime.md#arch-sema-comptime)、[`SandboxFileReader`](comptime.md#arch-sema-comptime)、[`QueryEngine`](query.md#arch-sema-query)、[`ProtocolQueryCache`](query.md#arch-sema-query)、[`HygieneTable`](resolve.md#arch-sema-quote-hygiene)、[`NameResolver`](resolve.md#arch-sema-name-resolve)、[`ModuleGraph`](resolve.md#arch-sema-module-graph)、[`ExtendRegistry`](resolve.md#arch-sema-name-resolve) 与 [`InstanceOutputRegistry`](expand.md#arch-sema-decorators)。
- 查询产生的侧表按[候选版本](query.md#arch-sema-candidate-results)读写。下列具名缓存为已发布视图。`register*`、`store*` 与实例化、协议缓存写入先归入 `currentWriteVersion()` 指定的 `QueryCacheWrites`，用各缓存原有的完整业务键定位值。无活动查询时该接口返回 `0`，常规非查询写入沿用正式表。`find*`、`get*` 只读取 `visibleVersion` 指定的那一层，`0` 对应正式表。确定发布或撤销时由 `QueryEngine` 用 `finishQueryWrites` 提交对应版本或丢弃写集，失败一律丢弃。仍需等待候选收尾或转给父候选时，保留未提交写集。驻留身份可继续共享，枚举和序列化只见正式结果。
- **依赖损坏回退**。`SemaSession` 和诊断容器不支持局部回滚。依赖挂载或懒读取失败时，由[驱动按原始依赖输入重建](../codegen/driver.md#arch-codegen-dependency-fallback)，不复用旧会话的标识和缓存。
- **会话临时编号与跨单元键隔离**：会话内分配的 `ModuleId`、`ScopeId`、`TypeId`、`LocalDefIndex` 与 `HygieneId` 均仅在本次会话内有效，绝不直接写入 [`TypeKey`](types.md#arch-sema-type-key) 或 [`.inkmeta`](../inkmeta/schema.md#arch-inkmeta-identity)。

```cpp
namespace ink::sema
{
    struct ModuleId
    {
            static constexpr std::uint32_t InvalidIndex = 0xFFFF'FFFFU;
            std::uint32_t Index = InvalidIndex;

            constexpr bool valid() const noexcept
            {
                return Index != InvalidIndex;
            }

            constexpr bool operator==(const ModuleId& Other) const noexcept = default;
    };

    struct ScopeId
    {
            static constexpr std::uint32_t InvalidIndex = 0xFFFF'FFFFU;
            std::uint32_t Index = InvalidIndex;

            constexpr bool valid() const noexcept
            {
                return Index != InvalidIndex;
            }

            constexpr bool operator==(const ScopeId& Other) const noexcept = default;
    };

    struct HygieneId
    {
            static constexpr std::uint32_t InvalidIndex = 0xFFFF'FFFFU;
            std::uint32_t Index = InvalidIndex;

            constexpr bool valid() const noexcept
            {
                return Index != InvalidIndex;
            }

            constexpr bool operator==(const HygieneId& Other) const noexcept = default;
    };

    struct StageViewId
    {
            std::uint32_t Index = 0;

            constexpr bool operator==(const StageViewId& Other) const noexcept = default;
    };

    struct ImportedCodeFragmentOrigin
    {
            std::array<std::uint8_t, 16> BuildUuid;
            std::uint32_t RecordIndex = 0;
    };

    struct CodeFragmentId
    {
            static constexpr std::uint32_t InvalidIndex = 0xFFFF'FFFFU;
            std::uint32_t Index = InvalidIndex;

            constexpr bool valid() const noexcept
            {
                return Index != InvalidIndex;
            }

            constexpr bool operator==(const CodeFragmentId& Other) const noexcept = default;
    };

    // 定义于 sema_records.h，封装三态第一阶段绑定切片，供 SemParamDetail/SemVarDetail/SemTypeAliasDetail 与 TemplateSkeleton 共用。
    struct Phase1BindingTable
    {
            std::span<const struct SyntaxRootRecord> Roots;
            std::span<const struct Phase1Binding> Entries;
    };

    // 唯一标识会话内具体可求值/可发射函数体（覆盖普通函数、@wrap 多层内层原实现、合成生命周期体及动态全局初始化体）。
    struct BodyLookupKey
    {
            hir::DefId OwnerDef;
            const hir::MonomorphKey* InstanceKey = nullptr;
            std::uint32_t WrapLayerDepth = 0;
            hir::SynthLifecycleTag SynthTag = hir::SynthLifecycleTag::None;

            constexpr bool operator==(const BodyLookupKey& Other) const noexcept = default;
    };

    struct BodyLookupKeyHash
    {
            std::size_t operator()(const BodyLookupKey& Key) const noexcept;
    };

    enum class SemDeclKind : std::uint8_t
    {
        Module,
        Function,
        Method,
        ExplicitInterfaceImplMethod,
        Constructor,
        InitHookMethod,
        DeinitMethod,
        GlobalVar,
        Field,
        StaticField,
        LocalVar,
        Param,
        TemplateParam,
        Struct,
        Class,
        Union,
        Enum,
        EnumVariant,
        Interface,
        TypeAlias,
        Extend,
        Attribute,
        Decorator,
        Closure,
        BuiltinIntrinsic,
    };

    enum class ExpansionPointKind : std::uint8_t
    {
        Splice,
        DecoratorGen,
        PackExpansion,
        ComptimeForIter,
    };

    // 记录到达该声明或表达式的展开点链（用于 ffi-type-key 编码与跨文件诊断溯源）。
    struct ExpansionPoint
    {
            ExpansionPointKind Kind = ExpansionPointKind::Splice;
            ModuleId OriginModule;
            std::uint32_t PrePruneTokenOrdinal = frontend::tokenizer::Token::InvalidPrePruneOrdinal;
            std::uint32_t OutputOrdinal = 0;
    };

    // 供 HIR 按会话内索引引用，根记录的 Parent 为空。
    struct HirSourceOrigin
    {
            core::SourceId Source;
            core::SourceRange Span;
            ModuleId OriginModule;
            ModuleId KeywordOriginModule;
            HygieneId Hygiene;
            std::uint32_t PrePruneTokenOrdinal = frontend::tokenizer::Token::InvalidPrePruneOrdinal;
            std::optional<ExpansionPointKind> ExpansionKind;
            std::uint32_t OutputOrdinal = 0;
            std::optional<hir::HirOriginId> Parent;
    };

    struct DeclOrigin
    {
            core::SourceId Source;
            core::SourceRange Span;
            ModuleId KeywordOriginModule; // 声明关键字来源模块（跨包展开用于 TypeKey 的 L(P) 模块前缀）
            std::uint32_t KeywordTokenOrdinal = frontend::tokenizer::Token::InvalidPrePruneOrdinal; // 取自对应绑定的声明引入位置，非展开点序号
            // 仅保存单层展开点链（底层切片经 HirArena::copySlice 托管）；多层嵌套泛型按 MonomorphKey::ParentInstance 链式遍历。
            std::span<const ExpansionPoint> ExpansionChain;
            // 实例私有产物保留宿主声明与完整实例身份，对应 TypeKey 的 0C 层。
            ModuleId HostDefModule;
            hir::DefId HostDeclDef;
            const hir::MonomorphKey* HostInstanceKey = nullptr;
    };

    struct SemDeclHeader
    {
            hir::DefId Def;
            hir::DefId OwnerDef;
            ScopeId LexicalScope;
            std::uint64_t InheritedAllowLintMask = 0;
            SemDeclKind Kind = SemDeclKind::Function;
            core::Name Name = core::NAME_None;
            frontend::ast::VisibilityKind Visibility = frontend::ast::VisibilityKind::Default;
            bool IsStatic = false;
            bool IsComptime = false;
            bool IsAsync = false; // 实现体标记，含闭包调用入口
            bool IsGenerator = false;
            bool IsTemplate = false;
            bool IsOpaqueFfi = false;
            bool IsSynthesized = false;
            std::uint32_t ExpandedOrder = 0;
            HygieneId Hygiene;
            HygieneId BodyHygiene; // 有效时区分 @wrap 替换后函数体的起源卫生与声明名/默认实参的 Hygiene
            DeclOrigin Origin;
            // 非泛型声明及模板定义点的属性切片（底层经 HirArena::copySlice 托管）与解码摘要；
            // 具体泛型实例的依赖属性与解码摘要独立存放于 SemaSession::InstantiatedAttrs（按 InstantiatedDeclKey 隔离，严禁覆盖定义点骨架）。
            std::span<const struct AppliedAttribute> AppliedAttrs;
            const struct DeclAttrSummary* DecodedAttrs = nullptr;
            const frontend::ast::Decl* AstDecl = nullptr;
    };

    // 按声明种类及单态化实例键（InstantiatedDeclKey）持久化的详情记录（由 SemaSession 集中托管，供 Phase 2–5 与 InkMetaSerializer 统一读写）。
    struct SemParamDetail
    {
            core::Name Name = core::NAME_None;
            hir::TypeId Type; // 引用由 SemTypeKind::Reference 表达；无已废弃的 PassMode 字段
            bool IsAnonymous = false;
            bool IsForward = false;
            bool IsPack = false;
            const frontend::ast::TypeNode* TypeSyntax = nullptr;
            const frontend::ast::Expr* DefaultAst = nullptr; // 源码形参以非空指针表示存在默认实参
            ScopeId DefinitionScope; // 默认表达式的视图见 resolve.md#arch-sema-default-lookup
            const struct Phase1BindingTable* Phase1Bindings = nullptr;
            core::SourceRange Span;
    };

    struct SemSignatureDetail
    {
            hir::SemFuncSig CanonicalSig; // 函数 ABI 取自 CanonicalSig.Abi
            std::vector<SemParamDetail> Params;
            bool HasReceiver = false;
            bool ReceiverIsMutRef = false;
            bool ReceiverIsConstRef = false;
            bool ReceiverIsByValue = false;
            const frontend::ast::TypeNode* ReturnTypeSyntax = nullptr; // 供 FuncDeclInfo.retTypeCode 跨包恢复返回类型语法片段
            CodeFragmentId ParamsCodeFragmentId; // 会话全局 CodeFragmentId，供展开期装饰器与 declShape 的 FuncDeclInfo.paramsCode 使用
    };

    struct SemFunctionDetail
    {
            SemSignatureDetail Signature;
            bool HasBody = false; // 源码是否存在定义体（供 FuncInfo.hasBody / MethodInfo.hasBody 与 .inkmeta 校验）
            bool IsComptimeOnly = false;
            bool IsVirtual = false;
            bool IsOverride = false;
            bool IsFinal = false;
            bool IsAbstract = false;
            bool IsNoReturn = false;
            std::uint32_t WrapLayerDepth = 0;
            hir::SynthLifecycleTag SynthTag = hir::SynthLifecycleTag::None;
            hir::TypeId ExplicitInterfaceType; // 保存完整具体接口类型（含泛型实参，区分 func M.I[i32].f 与 func M.I[f64].f）
            const frontend::ast::TypeNode* ExplicitInterfaceSyntax = nullptr;
            hir::DefId WrapOriginalImplDef;
    };

    struct SemVarDetail
    {
            hir::TypeId Type;
            frontend::ast::MutabilityKind Mutability = frontend::ast::MutabilityKind::Const;
            bool IsMutableAttr = false; // #[mutable]
            bool HasInitializer = false;
            std::uint64_t ExplicitAlign = 0;
            std::uint32_t DirectFieldOrdinal = hir::HirGlobalVar::InvalidFieldOrdinal;
            const frontend::ast::TypeNode* TypeSyntax = nullptr;
            const frontend::ast::Expr* DefaultExprAst = nullptr;
            ScopeId DefinitionScope;
            const struct Phase1BindingTable* Phase1Bindings = nullptr;
    };

    struct SemTypeAliasDetail
    {
            hir::TypeId ResolvedTargetType;
            const frontend::ast::Expr* TargetExprSyntax = nullptr; // 对应 ast::TypeAliasDecl::AliasedExpr（主文法 using Name = Expr;）
            ScopeId DefinitionScope;
            const struct Phase1BindingTable* Phase1Bindings = nullptr;
    };

    struct SemEnumVariantDetail
    {
            core::IntegerBits Discriminant;
            bool HasExplicitValue = false;
            const frontend::ast::Expr* DiscriminantExprAst = nullptr;
    };

    // quote 词法模板池记录（由 SemaSession 与 .inkmeta 持久化，供无源码 ComptimeEvaluator 执行 HirEvalQuoteExpr）。
    struct QuoteTemplateRecord
    {
            std::uint32_t TemplateId = 0;
            ModuleId OriginModule;
            core::SourceId Source;
            core::SourceRange Span;
            frontend::ast::CodeSlotKind SlotKind = frontend::ast::CodeSlotKind::Expr;
            HygieneId DefinitionHygiene;
            std::vector<frontend::ast::QuoteToken> Tokens;
    };

    enum class ModuleLoadErrorKind : std::uint8_t
    {
        ContainerCorrupted,
        InvalidRecordPayload,
        IncompatibleDependency,
        Io,
    };

    struct ModuleLoadError
    {
            ModuleLoadErrorKind Kind = ModuleLoadErrorKind::ContainerCorrupted;
            std::string Message;
            std::string ArtifactPath;
            std::uint16_t SectionKind = 0;
            std::uint32_t RecordIndex = 0;
            std::uint64_t ByteOffset = 0;
            std::error_code NativeError; // Io 时保留原生错误，Message 含失败阶段
    };

    enum class HiddenDeclPresence : std::uint8_t
    {
        None = 0,
        HasPrivateDecl = 1U << 0,
        HasInitHook = 1U << 1,
    };

    struct ModuleImportEdgeSummary
    {
            ModuleId TargetModule;
            bool IsDisambiguationProbe = false;
    };

    struct GlobalAllocatorRef
    {
            hir::DefId DeclDef;
            const hir::MonomorphKey* InstanceKey = nullptr;
    };

    class ModuleInterface
    {
        public:
            virtual ~ModuleInterface() = default;

            virtual ModuleId moduleId() const noexcept = 0;
            virtual std::string_view packageName() const noexcept = 0;
            virtual std::string_view canonicalPath() const noexcept = 0;
            virtual bool isConcreteModule() const noexcept = 0; // false 表示依赖视图中无 mod.ink 的中间目录，解析见 resolve.md
            virtual bool isDirectoryModule() const noexcept = 0;
            virtual bool isLoadedFromMetadata() const noexcept = 0; // 仅标识是否来自 .inkmeta，不能据此区分本包与依赖包

            // 以下跨边界集合查询统一返回拥有型 std::vector，彻底消除动态展开扩容或临时过滤引发的悬垂 std::span UB。
            // lookupExportedDecls 与 allExportedDecls 均按 basic-module-path 返回本模块可导入的声明，隐藏项另由 probeHiddenDeclPresence 区分。
            virtual std::expected<std::vector<hir::DefId>, ModuleLoadError> lookupExportedDecls(core::Name SymbolName) = 0;
            // 供 DefinitionSite quote 回退查找起源模块根域（含该模块顶层声明、导入别名与模块命名空间树节点，见 meta-quote-hygiene）。
            virtual std::expected<struct ModuleRootLookupResult, ModuleLoadError> lookupInModuleRootScope(core::Name SymbolName) = 0;
            virtual std::expected<std::vector<hir::DefId>, ModuleLoadError> allExportedDecls() = 0;
            virtual std::expected<HiddenDeclPresence, ModuleLoadError> probeHiddenDeclPresence(core::Name SymbolName) = 0;
            virtual std::expected<std::optional<ModuleId>, ModuleLoadError> probeChildModule(core::Name Segment) = 0;
            virtual std::expected<std::vector<hir::DefId>, ModuleLoadError> ownedPublicExtensions() = 0; // 仅返回本模块自身公开 extend（严禁混入传递扩展或私有扩展）
            virtual std::expected<std::vector<ModuleImportEdgeSummary>, ModuleLoadError> moduleImportEdges() = 0;
            // 仅对实际声明 #[globalAllocator] 的归属模块返回非空值（其余同包模块返回 nullopt，避免多模块依赖包误报 INK-S0960）。
            virtual std::expected<std::optional<GlobalAllocatorRef>, ModuleLoadError> globalAllocator() = 0;
            virtual std::expected<std::vector<hir::HirInitHookEntry>, ModuleLoadError> startupInitHooks() = 0;

            virtual std::expected<const SemDeclHeader*, ModuleLoadError> loadDeclHeader(hir::DefId Def) = 0;
            virtual std::expected<const InstantiatedDeclAttrs*, ModuleLoadError> loadInstantiatedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance) = 0;
            virtual std::expected<const SemFunctionDetail*, ModuleLoadError> loadFunctionDetail(hir::DefId FuncDef, const hir::MonomorphKey* Instance = nullptr) = 0;
            virtual std::expected<const SemVarDetail*, ModuleLoadError> loadVarDetail(hir::DefId VarDef, const hir::MonomorphKey* Instance = nullptr) = 0;
            virtual std::expected<const SemTypeAliasDetail*, ModuleLoadError> loadTypeAliasDetail(hir::DefId AliasDef, const hir::MonomorphKey* Instance = nullptr) = 0;
            virtual std::expected<const SemEnumVariantDetail*, ModuleLoadError> loadEnumVariantDetail(hir::DefId VariantDef, const hir::MonomorphKey* Instance = nullptr) = 0;
            virtual std::expected<const hir::NominalTypeInfo*, ModuleLoadError> loadNominalTypeInfo(hir::TypeId Type) = 0;
            virtual std::expected<const hir::TypeLayout*, ModuleLoadError> loadTypeLayout(hir::TypeId Type) = 0;
            virtual std::expected<const hir::VTableLayout*, ModuleLoadError> loadClassVTable(hir::TypeId ClassType) = 0;
            virtual std::expected<const hir::InterfaceTableLayout*, ModuleLoadError> loadInterfaceTable(hir::TypeId ImplType, hir::TypeId InterfaceType) = 0;
            virtual std::expected<const struct ValidatedExtend*, ModuleLoadError> loadExtendDetail(hir::DefId ExtendDef) = 0;
            virtual std::expected<const struct ExpandedContainer*, ModuleLoadError> loadDeclShape(hir::DefId TargetDef, const hir::MonomorphKey* Instance) = 0;
            virtual std::expected<const struct TemplateSkeleton*, ModuleLoadError> loadTemplateSkeleton(hir::DefId TemplateDef) = 0;
            // 各加载入口只交付已映射到消费会话的身份。磁盘引用由 PackageMetadataStore 解码，内存来源见 arch-workspace-check-identity。
            virtual std::expected<const hir::HirFuncBody*, ModuleLoadError> loadEvaluatableBody(const BodyLookupKey& Key) = 0;
            virtual std::expected<std::optional<hir::ConstValId>, ModuleLoadError> loadMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* HostInstance) = 0;
            virtual std::expected<std::optional<hir::ConstValId>, ModuleLoadError> loadComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* HostInstance) = 0;
            virtual std::expected<const struct AttributeDef*, ModuleLoadError> loadAttributeDef(hir::DefId AttrDef) = 0;
            virtual std::expected<const struct DecoratorDef*, ModuleLoadError> loadDecoratorDef(hir::DefId DecDef) = 0;
            virtual std::expected<bool, ModuleLoadError> hydrateWellKnownItems(struct WellKnownItems& OutItems) = 0;
    };

    struct ModuleRootLookupResult
    {
            std::vector<hir::DefId> Decls;
            const struct NamespaceTreeNode* NamespaceNode = nullptr;
            std::optional<ModuleId> AliasTargetModule;
    };

    // 本包源码模块的 ModuleInterface 实现，直接查询当前会话内存表。
    class SourceModuleProvider final : public ModuleInterface
    {
        public:
            SourceModuleProvider(class SemaSession& Session, ModuleId Id, std::string PackageName, std::string CanonicalPath, std::string PhysicalFileKey, bool IsDirectoryMod, core::SourceId Source, frontend::ast::TranslationUnit* AstRoot);

            ModuleId moduleId() const noexcept override;
            std::string_view packageName() const noexcept override;
            std::string_view canonicalPath() const noexcept override;
            bool isConcreteModule() const noexcept override;
            bool isDirectoryModule() const noexcept override;
            bool isLoadedFromMetadata() const noexcept override;

            std::expected<std::vector<hir::DefId>, ModuleLoadError> lookupExportedDecls(core::Name SymbolName) override;
            std::expected<ModuleRootLookupResult, ModuleLoadError> lookupInModuleRootScope(core::Name SymbolName) override;
            std::expected<std::vector<hir::DefId>, ModuleLoadError> allExportedDecls() override;
            std::expected<HiddenDeclPresence, ModuleLoadError> probeHiddenDeclPresence(core::Name SymbolName) override;
            std::expected<std::optional<ModuleId>, ModuleLoadError> probeChildModule(core::Name Segment) override;
            std::expected<std::vector<hir::DefId>, ModuleLoadError> ownedPublicExtensions() override;
            std::expected<std::vector<ModuleImportEdgeSummary>, ModuleLoadError> moduleImportEdges() override;
            std::expected<std::optional<GlobalAllocatorRef>, ModuleLoadError> globalAllocator() override;
            std::expected<std::vector<hir::HirInitHookEntry>, ModuleLoadError> startupInitHooks() override;

            std::expected<const SemDeclHeader*, ModuleLoadError> loadDeclHeader(hir::DefId Def) override;
            std::expected<const InstantiatedDeclAttrs*, ModuleLoadError> loadInstantiatedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance) override;
            std::expected<const SemFunctionDetail*, ModuleLoadError> loadFunctionDetail(hir::DefId FuncDef, const hir::MonomorphKey* Instance = nullptr) override;
            std::expected<const SemVarDetail*, ModuleLoadError> loadVarDetail(hir::DefId VarDef, const hir::MonomorphKey* Instance = nullptr) override;
            std::expected<const SemTypeAliasDetail*, ModuleLoadError> loadTypeAliasDetail(hir::DefId AliasDef, const hir::MonomorphKey* Instance = nullptr) override;
            std::expected<const SemEnumVariantDetail*, ModuleLoadError> loadEnumVariantDetail(hir::DefId VariantDef, const hir::MonomorphKey* Instance = nullptr) override;
            std::expected<const hir::NominalTypeInfo*, ModuleLoadError> loadNominalTypeInfo(hir::TypeId Type) override;
            std::expected<const hir::TypeLayout*, ModuleLoadError> loadTypeLayout(hir::TypeId Type) override;
            std::expected<const hir::VTableLayout*, ModuleLoadError> loadClassVTable(hir::TypeId ClassType) override;
            std::expected<const hir::InterfaceTableLayout*, ModuleLoadError> loadInterfaceTable(hir::TypeId ImplType, hir::TypeId InterfaceType) override;
            std::expected<const struct ValidatedExtend*, ModuleLoadError> loadExtendDetail(hir::DefId ExtendDef) override;
            std::expected<const struct ExpandedContainer*, ModuleLoadError> loadDeclShape(hir::DefId TargetDef, const hir::MonomorphKey* Instance) override;
            std::expected<const struct TemplateSkeleton*, ModuleLoadError> loadTemplateSkeleton(hir::DefId TemplateDef) override;
            std::expected<const hir::HirFuncBody*, ModuleLoadError> loadEvaluatableBody(const BodyLookupKey& Key) override;
            std::expected<std::optional<hir::ConstValId>, ModuleLoadError> loadMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* HostInstance) override;
            std::expected<std::optional<hir::ConstValId>, ModuleLoadError> loadComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* HostInstance) override;
            std::expected<const struct AttributeDef*, ModuleLoadError> loadAttributeDef(hir::DefId AttrDef) override;
            std::expected<const struct DecoratorDef*, ModuleLoadError> loadDecoratorDef(hir::DefId DecDef) override;
            std::expected<bool, ModuleLoadError> hydrateWellKnownItems(struct WellKnownItems& OutItems) override;

            core::SourceId sourceId() const noexcept;
            std::string_view physicalFileKey() const noexcept;
            frontend::ast::TranslationUnit* astRoot() const noexcept;
            ScopeId rootScope() const noexcept;
            void setRootScope(ScopeId Root) noexcept;

        private:
            SemaSession& Session;
            ModuleId Id;
            std::string Package;
            std::string CanonicalModulePath;
            std::string PhysicalKey;
            bool DirectoryModule = false;
            core::SourceId Source;
            frontend::ast::TranslationUnit* Root = nullptr;
            ScopeId RootScope;
    };

    enum class BootstrapMode : std::uint8_t
    {
        Normal,          // 自动加载已验证的 std.builtin 与 std.core（默认）
        NoCore,          // 仅加载 std.builtin，不自动引入 std.core（--no-core）
        BuildingBuiltin, // 工具链自举构建 std.builtin 源码本身
        BuildingCore,    // 工具链自举构建 std.core 源码本身（仅挂载 std.builtin）
    };

    enum class LintOverrideLevel : std::uint8_t
    {
        Allow,
        Warn,
        Deny,
    };

    struct LintOverrideEntry
    {
            std::string LintName;
            LintOverrideLevel Level = LintOverrideLevel::Warn;
    };

    struct UnitTestEntry
    {
            hir::DefId Function;
            hir::DefId ModuleDispatch;
            std::uint32_t Ordinal = 0;
            std::string DispatchSymbol;
    };

    struct PackageFilePermission
    {
            bool AllowComptimeAbsIo = false;
            bool AllowComptimeOutsideIo = false;
    };

    struct SemaSessionOptions
    {
            core::CancellationToken Cancel;
            std::string CurrentPackageName;
            std::string PackageSemVer = "0.1.0";
            std::string PackageRootDir;
            bool IsExecutableRoot = false;
            bool IsUnitTestBuild = false;
            std::optional<std::string> SingleFileRootSource; // 仅单文件便捷模式，保存真实文件路径
            std::unordered_map<std::string, std::string> PackageResourceRoots; // 依赖包名 -> 映射资源根目录，供 SandboxFileReader 校验
            BootstrapMode Mode = BootstrapMode::Normal;
            PackageFilePermission ComptimeFileRequest; // 当前包自身请求，供发布清单使用
            std::unordered_map<std::string, PackageFilePermission> PackageFileAccess; // 规范包名 -> 已合成的生效许可，含本包
            std::vector<LintOverrideEntry> LintOverrides; // 保持命令行出现顺序
    };

    // 阶段服务聚合目标视图（未来 Stage 2+ 跨阶段循环回调时抽取窄视图；当前 Stage 1 由 SemaDriver 私有 PhaseServices 按值组合并构造函数注入，避免可空指针）。
    // FlowAnalyzer 每次按单函数 HirBuilder 临时构建，不作为会话级长期服务指针持有。
    struct SemaServices
    {
            class SemaDriver* Driver = nullptr;
            class SemaSession* Session = nullptr;
            class SemaDiagEmitter* DiagEmitter = nullptr;
            class LintScopeStack* LintScopes = nullptr;
            class VisibilityChecker* Visibility = nullptr;
            class DeclExpander* Expander = nullptr;
            class AttributeResolver* AttrResolver = nullptr;
            class BuiltinAttrDecoder* AttrDecoder = nullptr;
            class DecoratorEngine* Decorators = nullptr;
            class QuoteSpliceEngine* QuoteSplice = nullptr;
            class TypeResolver* Types = nullptr;
            class HierarchyBuilder* Hierarchies = nullptr;
            class NominalChecker* Nominals = nullptr;
            class OverloadCoexistenceChecker* OverloadChecker = nullptr;
            class ExtendValidator* Extends = nullptr;
            class LayoutCalculator* Layouts = nullptr;
            class FfiValidator* Ffi = nullptr;
            class TypeKeyEncoder* TypeKeys = nullptr;
            class SymbolMangler* Mangler = nullptr;
            class TemplatePhase1Checker* Phase1Checker = nullptr;
            class TemplateInstantiator* Instantiator = nullptr;
            class TypeChecker* Checker = nullptr;
            class ComptimeEvaluator* Evaluator = nullptr;
            class ComptimeReflectBuilder* ReflectBuilder = nullptr;
    };

    class SemaContext final
    {
        public:
            // 每个入口都接收请求装配时已校验的资源上限。
            SemaContext(frontend::FrontendContext& Frontend, const struct SemaConfigLimits& Limits);
            SemaContext(frontend::FrontendContext& Frontend, const struct SemaConfigLimits& Limits, std::shared_ptr<const class LintRegistry> ValidatedLints);
            ~SemaContext(); // 类外定义，允许头文件对 SemaConfigLimits / LintRegistry 保持前向声明

            frontend::FrontendContext& frontend() noexcept;
            core::SourceManager& sourceManager() noexcept;
            core::DiagnosticEngine& diagnostics() noexcept;
            const struct SemaConfigLimits& limits() const noexcept;
            const class LintRegistry& lintRegistry() const noexcept;

        private:
            frontend::FrontendContext& Frontend;
            std::unique_ptr<struct SemaConfigLimits> Limits;
            std::shared_ptr<const class LintRegistry> Lints;
    };

    // 统一按 (DefId, 驻留 MonomorphKey*) 区分非泛型声明/模板定义点（Instance == nullptr）与各单态化实例（Instance != nullptr）。
    struct InstantiatedDeclKey
    {
            hir::DefId Def;
            const hir::MonomorphKey* Instance = nullptr; // 已由 SemaSession 驻留，按指针判等

            bool operator==(const InstantiatedDeclKey& Other) const noexcept = default;
    };

    using ExtensionLintSite = std::variant<InstantiatedDeclKey, const hir::HirFuncBody*, const hir::HirStmt*, const hir::HirExpr*>;

    struct InstantiatedDeclKeyHash
    {
            std::size_t operator()(const InstantiatedDeclKey& Key) const noexcept;
    };

    struct InstantiatedDeclAttrs
    {
            std::span<const struct AppliedAttribute> AppliedAttrs; // 经 HirArena::copySlice 托管
            const struct DeclAttrSummary* DecodedAttrs = nullptr;
    };

    class SemaSession final
    {
        public:
            SemaSession(SemaContext& Context, const target::TargetContext& Target, SemaSessionOptions Options);
            ~SemaSession(); // 类外定义，释放所有前向声明子系统的 std::unique_ptr

            SemaContext& context() noexcept;
            const target::TargetContext& target() const noexcept;
            const SemaSessionOptions& options() const noexcept;

            // 首次元数据读取失败跨越 bool 接口、候选事务和查询栈保留至驱动取回。
            void recordModuleLoadFailure(ModuleLoadError Error);
            const ModuleLoadError* firstModuleLoadFailure() const noexcept;

            class SemaDiagEmitter& diagEmitter() noexcept;
            class LintScopeStack& lintScopes() noexcept;
            void recordExtensionLintScope(ExtensionLintSite Site, std::span<const core::Name> Names, bool AllowAll);
            std::optional<bool> isExtensionSuppressed(ExtensionLintSite Site, std::string_view RuleName) const;
            hir::HirArena& hirArena() noexcept;
            hir::HirOriginId registerHirOrigin(const HirSourceOrigin& Origin);
            const HirSourceOrigin* findHirOrigin(hir::HirOriginId Id) const noexcept;
            hir::TypeTable& typeTable() noexcept;
            const hir::TypeTable& typeTable() const noexcept;
            hir::LayoutTable& layoutTable() noexcept;
            const hir::LayoutTable& layoutTable() const noexcept;
            class QueryEngine& queryEngine() noexcept;
            class ProtocolQueryCache& protocolQueryCache() noexcept;
            class HygieneTable& hygieneTable() noexcept;
            const class HygieneTable& hygieneTable() const noexcept;
            class NameResolver& nameResolver() noexcept;
            class ModuleGraph& moduleGraph() noexcept;
            const class ModuleGraph& moduleGraph() const noexcept;
            class ExtendRegistry& extendRegistry() noexcept;
            class ConstValPool& constValPool() noexcept;
            const class ConstValPool& constValPool() const noexcept;
            class SandboxFileReader& sandboxFileReader() noexcept;
            const class SandboxFileReader& sandboxFileReader() const noexcept;
            class InstanceOutputRegistry& instantiationRegistry() noexcept;
            struct WellKnownItems& wellKnownItems() noexcept;
            frontend::ast::ASTContext& syntheticAstContext() noexcept;

            std::expected<ModuleId, core::Diagnostic> registerSourceModule(std::string PackageName, std::string CanonicalPath, std::string PhysicalFileKey, bool IsDirectoryMod, core::SourceId Source, frontend::ast::TranslationUnit* AstRoot);
            // 挂载依赖视图，含内存快照。归属按注册表判定。
            std::expected<ModuleId, core::Diagnostic> attachMetadataModule(std::unique_ptr<ModuleInterface> DependencyProvider);
            ModuleInterface* getModule(ModuleId Id) const noexcept;
            SourceModuleProvider* getSourceModule(ModuleId Id) const noexcept;
            std::optional<ModuleId> findModuleByPath(std::string_view CanonicalPath) const noexcept;
            std::span<const ModuleId> loadedDependencyModules() const noexcept;
            void setCoreModules(std::vector<ModuleId> Modules); // 记录 std.core 包内全部子模块，供多子模块 Prelude 扩展自动激活与依赖建图
            std::span<const ModuleId> coreModules() const noexcept;

            hir::DefId allocateDefId(ModuleId OwnerModule, SemDeclHeader Header);
            const SemDeclHeader* findLoadedDeclHeader(hir::DefId Id) const noexcept;
            std::expected<const SemDeclHeader*, ModuleLoadError> getDeclHeader(hir::DefId Id);
            SemDeclHeader* getMutableDeclHeader(hir::DefId Id) noexcept;

            // 持久化详情与跨阶段表访问（统一按 InstantiatedDeclKey / BodyLookupKey 托管非平凡容器，隔离泛型各单态化实例，提供跨包懒加载桥接与只读枚举视图供 InkMetaSerializer 消费）。
            const DeclAttrSummary* storeDeclAttrSummary(DeclAttrSummary Summary);
            void recordUnitTest(UnitTestEntry Entry);
            std::span<const UnitTestEntry> unitTests() const noexcept;
            void storeInstantiatedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance, std::span<const struct AppliedAttribute> AppliedAttrs, const DeclAttrSummary* DecodedAttrs);
            const InstantiatedDeclAttrs* findInstantiatedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance) const noexcept;
            std::expected<const InstantiatedDeclAttrs*, ModuleLoadError> getInstantiatedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance);
            // 入表时将 Signature.CanonicalSig.Params 复制到会话的 HirArena，调用方只需保证传入切片在调用期间有效。
            void storeFunctionDetail(hir::DefId Def, SemFunctionDetail Detail, const hir::MonomorphKey* Instance = nullptr);
            void storeVarDetail(hir::DefId Def, SemVarDetail Detail, const hir::MonomorphKey* Instance = nullptr);
            void storeTypeAliasDetail(hir::DefId Def, SemTypeAliasDetail Detail, const hir::MonomorphKey* Instance = nullptr);
            void storeEnumVariantDetail(hir::DefId Def, SemEnumVariantDetail Detail, const hir::MonomorphKey* Instance = nullptr);
            std::expected<const SemFunctionDetail*, ModuleLoadError> getFunctionDetail(hir::DefId Def, const hir::MonomorphKey* Instance = nullptr);
            std::expected<const SemVarDetail*, ModuleLoadError> getVarDetail(hir::DefId Def, const hir::MonomorphKey* Instance = nullptr);
            std::expected<const SemTypeAliasDetail*, ModuleLoadError> getTypeAliasDetail(hir::DefId Def, const hir::MonomorphKey* Instance = nullptr);
            std::expected<const SemEnumVariantDetail*, ModuleLoadError> getEnumVariantDetail(hir::DefId Def, const hir::MonomorphKey* Instance = nullptr);

            const hir::MonomorphKey* internMonomorphKey(const hir::MonomorphKey& RawKey);
            // 展开期视图，条目按 reflect.md#arch-sema-stage-views 冻结。
            StageViewId registerStageView(const StageViewRecord& View);
            const StageViewRecord* findStageView(StageViewId Id) const noexcept;

            // QuoteTemplate / CodeFragment 统一使用会话全局 ID（.inkmeta 解码时由 PackageMetadataStore 实时重映射分配，无跨模块编号碰撞）。
            std::uint32_t registerQuoteTemplate(QuoteTemplateRecord Template);
            const QuoteTemplateRecord* findQuoteTemplate(std::uint32_t SessionTemplateId) const noexcept;
            CodeFragmentId reserveCodeFragment(std::optional<ImportedCodeFragmentOrigin> Origin);
            std::uint32_t substitutionOwner(CodeFragmentId Id) const noexcept;
            bool registerReplayOwner(CodeFragmentId Id, std::uint32_t Owner);
            bool finishCodeFragment(CodeFragmentId Id, CodeFragmentRecord Fragment);
            CodeFragmentId findFragmentByOwner(std::uint32_t Owner) const noexcept;
            std::optional<ImportedCodeFragmentOrigin> findFragmentOrigin(CodeFragmentId Id) const noexcept;
            const CodeFragmentRecord* findCodeFragment(CodeFragmentId SessionFragmentId) const noexcept;
            void storeTemplateSkeleton(hir::DefId TemplateDef, struct TemplateSkeleton Skeleton);
            std::expected<const struct TemplateSkeleton*, ModuleLoadError> getTemplateSkeleton(hir::DefId TemplateDef);
            void storeExpandedContainer(hir::DefId TargetDef, const hir::MonomorphKey* Instance, struct ExpandedContainer Container);
            const struct ExpandedContainer* findExpandedContainer(hir::DefId TargetDef, const hir::MonomorphKey* Instance) const noexcept;
            std::expected<const struct ExpandedContainer*, ModuleLoadError> getExpandedContainer(hir::DefId TargetDef, const hir::MonomorphKey* Instance);
            void storeValidatedExtend(hir::DefId ExtendDef, struct ValidatedExtend Extend);
            const struct ValidatedExtend* findValidatedExtend(hir::DefId ExtendDef) const noexcept;
            std::expected<const struct ValidatedExtend*, ModuleLoadError> getValidatedExtend(hir::DefId ExtendDef);
            void storeNominalHierarchy(hir::TypeId Type, struct NominalHierarchyInfo Hierarchy);
            const struct NominalHierarchyInfo* findNominalHierarchy(hir::TypeId Type) const noexcept;
            std::optional<bool> findFfiSafety(hir::TypeId Type) const noexcept;
            void storeFfiSafety(hir::TypeId Type, bool IsSafe);

            void registerBuiltinAttributes(ModuleId BuiltinModule);
            const struct AttributeDef* findAttributeDef(hir::DefId AttrDef) const noexcept;
            std::expected<const struct AttributeDef*, ModuleLoadError> getAttributeDef(hir::DefId AttrDef);
            bool registerCustomAttribute(const struct AttributeDef& Def);
            void registerDecoratorDef(hir::DefId DecDef, struct DecoratorDef Def);
            const struct DecoratorDef* findDecoratorDef(hir::DefId DecDef) const noexcept;
            std::expected<const struct DecoratorDef*, ModuleLoadError> getDecoratorDef(hir::DefId DecDef);

            void setPreprocEnvDigest(std::optional<frontend::preprocessor::PreprocessorEnvDigest> Digest) noexcept;
            const std::optional<frontend::preprocessor::PreprocessorEnvDigest>& preprocEnvDigest() const noexcept;

            // 记录具体函数的已建成 HIR 函数体（按 BodyLookupKey 区分普通/@wrap/合成生命周期/动态全局初值体）、编译期常量、静态全局初值与查询结果缓存。
            void finishQueryWrites(std::size_t Version, bool Publish);

            void registerLoweredBody(const BodyLookupKey& Key, const hir::HirFuncBody* Body);
            const hir::HirFuncBody* findLoweredBody(const BodyLookupKey& Key) const noexcept;
            std::expected<const hir::HirFuncBody*, ModuleLoadError> getLoweredBody(const BodyLookupKey& Key);
            void registerComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* Instance, hir::ConstValId Value);
            std::optional<hir::ConstValId> findComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* Instance) const noexcept;
            std::expected<std::optional<hir::ConstValId>, ModuleLoadError> getComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* Instance);
            void registerMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* Instance, hir::ConstValId Value);
            std::optional<hir::ConstValId> findMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* Instance) const noexcept;
            std::expected<std::optional<hir::ConstValId>, ModuleLoadError> getMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* Instance);
            void storeReflectTypeInfo(hir::TypeId Type, struct ComptimeValue Value);
            const struct ComptimeValue* findReflectTypeInfo(hir::TypeId Type) const noexcept;
            void storeCtorDelegationTarget(const InstantiatedDeclKey& CtorKey, std::optional<InstantiatedDeclKey> Target);
            const std::optional<InstantiatedDeclKey>* findCtorDelegationTarget(const InstantiatedDeclKey& CtorKey) const noexcept;

            // 供 InkMetaSerializer 遵守严格无环 DAG 读取的只读枚举访问器（无需反向 friend inkmeta）。
            const std::deque<SemDeclHeader>& declHeadersInModule(ModuleId Module) const noexcept;
            const std::unordered_map<InstantiatedDeclKey, InstantiatedDeclAttrs, InstantiatedDeclKeyHash>& allInstantiatedAttrs() const noexcept;
            const std::unordered_map<hir::MonomorphKey, const hir::MonomorphKey*, hir::MonomorphKeyHash>& allInternedMonomorphKeys() const noexcept;
            const std::unordered_map<BodyLookupKey, const hir::HirFuncBody*, BodyLookupKeyHash>& allLoweredBodies() const noexcept;
            const std::unordered_map<InstantiatedDeclKey, hir::ConstValId, InstantiatedDeclKeyHash>& allComptimeConstVals() const noexcept;
            const std::unordered_map<InstantiatedDeclKey, hir::ConstValId, InstantiatedDeclKeyHash>& allMaterializedGlobalInits() const noexcept;
            const std::deque<QuoteTemplateRecord>& quoteTemplates() const noexcept;
            std::vector<const CodeFragmentRecord*> codeFragments() const;

            // 供 QueryEngine::invalidateSubgraph 按键清理全部受影响语义侧表缓存。
            void invalidateTypeCaches(hir::TypeId Type) noexcept;
            void invalidateDeclDetails(const InstantiatedDeclKey& Key) noexcept;
            void invalidateInstantiatedAttrs(const InstantiatedDeclKey& Key) noexcept;
            void invalidateValidatedExtend(hir::DefId ExtendDef) noexcept;
            void invalidateAttributeOrDecoratorDef(hir::DefId Def) noexcept;
            void invalidateExpandedContainer(hir::DefId TargetDef, const hir::MonomorphKey* Instance) noexcept;
            void invalidateLoweredBody(const BodyLookupKey& Key) noexcept;
            void invalidateComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* Instance) noexcept;
            void invalidateMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* Instance) noexcept;
            void invalidateReflectTypeInfo(hir::TypeId Type) noexcept;
            void invalidateCtorDelegationTarget(const InstantiatedDeclKey& CtorKey) noexcept;

        private:
            SemaContext& Context;
            const target::TargetContext& Target;
            SemaSessionOptions Options;
            std::optional<ModuleLoadError> FirstModuleLoadFailure;
            std::optional<frontend::preprocessor::PreprocessorEnvDigest> PreprocEnvDigest;
            std::unique_ptr<LintScopeStack> ActiveLintScopes;
            std::unique_ptr<SemaDiagEmitter> DiagEmitter;
            hir::HirArena Arena;
            hir::TypeTable Types;
            hir::LayoutTable Layouts;
            frontend::ast::ASTContext SyntheticAst;
            std::unique_ptr<QueryEngine> Queries;
            std::unique_ptr<ProtocolQueryCache> ProtocolCache;
            std::unique_ptr<HygieneTable> Hygiene;
            std::unique_ptr<NameResolver> Resolver;
            std::unique_ptr<ModuleGraph> ModulesGraph;
            std::unique_ptr<ExtendRegistry> Extensions;
            std::unique_ptr<ConstValPool> ConstPool;
            std::unique_ptr<SandboxFileReader> FileReader;
            std::unique_ptr<InstanceOutputRegistry> InstRegistry;
            std::unique_ptr<WellKnownItems> CoreItems;
            std::vector<std::unique_ptr<ModuleInterface>> Modules;
            std::vector<ModuleId> LoadedDependencies;
            std::vector<ModuleId> CoreModules;
            std::unordered_map<std::string, ModuleId> PathToModule;
            std::unordered_map<std::string, ModuleId> PhysicalKeyToModule;
            std::vector<std::deque<SemDeclHeader>> DeclHeadersByModule;
            std::vector<UnitTestEntry> UnitTests;
            std::deque<DeclAttrSummary> OwnedAttrSummaries; // 完整类型由 sema_records.h 提供
            std::unordered_map<InstantiatedDeclKey, InstantiatedDeclAttrs, InstantiatedDeclKeyHash> InstantiatedAttrs;
            std::unordered_map<InstantiatedDeclKey, std::unique_ptr<SemFunctionDetail>, InstantiatedDeclKeyHash> FunctionDetails;
            std::unordered_map<InstantiatedDeclKey, std::unique_ptr<SemVarDetail>, InstantiatedDeclKeyHash> VarDetails;
            std::unordered_map<InstantiatedDeclKey, std::unique_ptr<SemTypeAliasDetail>, InstantiatedDeclKeyHash> TypeAliasDetails;
            std::unordered_map<InstantiatedDeclKey, std::unique_ptr<SemEnumVariantDetail>, InstantiatedDeclKeyHash> EnumVariantDetails;
            std::unordered_map<std::uint64_t, std::unique_ptr<struct AttributeDef>> RegisteredAttributes;
            std::unordered_map<std::uint64_t, std::unique_ptr<struct DecoratorDef>> RegisteredDecorators;
            std::unordered_map<std::uint64_t, std::unique_ptr<struct TemplateSkeleton>> TemplateSkeletons;
            std::deque<QuoteTemplateRecord> QuoteTemplates;
            std::deque<HirSourceOrigin> HirOrigins;
            std::deque<StageViewRecord> StageViews;
            std::unordered_map<std::uint32_t, CodeFragmentId> OwnerToFragment;
            std::vector<std::optional<ImportedCodeFragmentOrigin>> FragmentOrigins;
            std::vector<bool> CompletedFragments;
            std::deque<CodeFragmentRecord> CodeFragments; // 完整类型由 sema_records.h 提供
            std::unordered_map<InstantiatedDeclKey, std::unique_ptr<struct ExpandedContainer>, InstantiatedDeclKeyHash> ExpandedContainers;
            std::unordered_map<std::uint64_t, std::unique_ptr<struct ValidatedExtend>> ValidatedExtends;
            std::unordered_map<std::uint32_t, std::unique_ptr<struct NominalHierarchyInfo>> NominalHierarchies;
            std::unordered_map<std::uint32_t, bool> FfiSafetyCache;
            std::unordered_map<hir::MonomorphKey, const hir::MonomorphKey*, hir::MonomorphKeyHash> InternedMonomorphKeys;
            std::unordered_map<std::size_t, std::unique_ptr<struct QueryCacheWrites>> PendingWrites; // 在实现文件中按侧表的原键和值类型定义
            std::unordered_map<BodyLookupKey, const hir::HirFuncBody*, BodyLookupKeyHash> LoweredBodies;
            std::unordered_map<InstantiatedDeclKey, hir::ConstValId, InstantiatedDeclKeyHash> ComptimeConstVals;
            std::unordered_map<InstantiatedDeclKey, hir::ConstValId, InstantiatedDeclKeyHash> MaterializedGlobalInits;
            std::unordered_map<std::uint32_t, std::unique_ptr<struct ComptimeValue>> ReflectTypeInfoCache;
            std::unordered_map<InstantiatedDeclKey, std::optional<InstantiatedDeclKey>, InstantiatedDeclKeyHash> CtorDelegationTargets;
    };
} // namespace ink::sema
```

> [!NOTE]
> `SemaSession::syntheticAstContext()` 为当前会话专用的 `frontend::ast::ASTContext`，所有经 [`parser::parseCodeSlot`](../../../src/include/ink/frontend/parser/parser.h) 解析出的 `quote` / `@decorator` 动态子树均分配于此，并在会话结束时统一释放。原始表达式的借用约束见[回放接口](../frontend/parser.md#arch-frontend-cursor)。

---

#### arch-sema-fragment-owners

**替换所有者登记表**

- [片段构造器](expand.md#arch-sema-quote-splice)、[内存适配器](../toolchain/workspace/scheduler.md#arch-workspace-check-identity)与[元数据解码器](../inkmeta/schema.md#arch-inkmeta-quote-owner)都先调用 `reserveCodeFragment`。分配 `CodeFragmentId` 并由 `syntheticAstContext().allocateQuoteSubstitutionOwner()` 取得未使用的非零主所有者，登记 `OwnerToFragment`。`substitutionOwner` 供填槽和恢复引用时读取。`FragmentOrigins` 与片段表同下标，仅对已发布来源保存原包构建 UUID 与 `ConstructedCodeFragment` 的记录下标，分区由该记录类型确定。本地构造和纯内存来源都传 `std::nullopt`，后者由适配器跟踪。
- `finishCodeFragment` 核验主所有者、槽序和捕获信息，冻结 [`CodeFragmentRecord`](expand.md#arch-sema-quote-splice) 并置完成位。预留期间只能查询身份，`findCodeFragment` 及对外枚举只交付完成项，失败项不可见。若有未完成项，保留原下标并逐项过滤，不以删除元素的方式改变身份。
- [回放](../frontend/parser.md#arch-frontend-cursor)产生的本层新所有者经 `registerReplayOwner` 登记为同一片段的别名，不改变主所有者。所有编号取自同一合成 AST 上下文，拒绝无效编号与跨片段重绑。拼接和写出均经 `findFragmentByOwner` 找到片段，按片段内下标和占位种类核对槽。`findFragmentOrigin` 提供写出所需的原包信息。回归覆盖内外层相同的第零槽、动态名称以及同一片段多次回放。

### arch-sema-core-items

**基础模块 `std.builtin`、核心包 `std.core` 的自举与语言项绑定** `[DONE]`

`SemaSession` 通过 `WellKnownItems` 将编译器依赖的语言项枚举 `WellKnownItemKind` 映射到规范声明身份 `hir::DefId`。语言项只在构建或加载工具链指定模块时按所属模块、宿主与声明形状建立绑定，无需引入源码专用属性；后续类型检查、单态化、脱糖与降低一律按 `DefId` 识别语言项，用户模块中的同名同形结构体绝不获得内置语义（[`type-builtin-representation`](../../semantic/02-types-and-conversions.md#type-builtin-representation)）。

**自举绑定与验证**。各模式的加载范围和执行阶段见[驱动校验时机](driver.md#arch-sema-bootstrap-timing)。

1. **建立 `std.builtin`**（`BootstrapMode::BuildingBuiltin`）：
   - 自举时不导入自身、`std.core` 或上层标准库。为 `std.builtin` 分配唯一 `ModuleId` 与根作用域，预登记所有硬保留基础标量与原生类型构造器（`i8`–`usize`、`f32`、`f64`、`bool`、`char`、`void`、`type`、`array`、`tuple`、`Code`）、全部[内置属性](expand.md#arch-sema-attr-pipeline)与[`basic-prelude-reserved`](../../semantic/01-basic-concepts.md#basic-prelude-reserved) 中的软预声明原语。
   - 对须由源码定义的类型（`slice`、`mut_slice`、`string`、`optional`、`TypeKind`、编译期枚举、编译期反射/装饰器结构、运行期反射五种句柄）预留绑定槽。
2. **绑定与形状校验**：
   - 按 [`basic-decl-order`](../../semantic/01-basic-concepts.md#basic-decl-order) 收集源码声明头，绑定三种内置表示类型（[`slice`、`mut_slice`](../../std/builtin.md#切片)、[`string`](../../std/string.md#字节视图)）、[`optional`](../../std/optional.md#可选值)、[`TypeKind`](../../semantic/10-reflection.md#reflect-type-kind) 及全部元信息声明。先登记 `optional` 以供反射结构体字段（如 `TypeInfo.size: optional[usize]`）解析。
   - `WellKnownItems::verifyBuiltinModuleBindings` 与 `verifyCoreModuleBindings` 逐项核对泛型形参、字段名、字段顺序、可见性、字段类型、[`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi) 槽位对齐及编译器依赖的方法签名。任一必需项缺失、重复或签名/字段不匹配时报告 [`INK-S0001`](diagnostics.md#自举会话与目标平台-ink-s0001)–[`INK-S0004`](diagnostics.md#自举会话与目标平台-ink-s0001)，禁止发布部分绑定或降级为普通结构体。
3. **提供内建宿主操作并检查方法体**：
   - 在检查 `std.builtin` 方法体前，向 `slice` / `mut_slice` 注入内建静态操作 `fromRawParts`（绑定为 `WellKnownItemKind::SliceFromRawParts` / `MutSliceFromRawParts`），通过 `TypeTable::bindBuiltinStringDef` / `bindBuiltinSliceDefs` 关联内建类型身份，并绑定[反射内建方法](#arch-sema-builtin-methods)。其余源码方法随后按常规两阶段检查与 HIR 降低处理（如 `string.len` 用目标 `usize` 位宽生成掩码，`string.bytes` 直接调用 `slice[u8].fromRawParts`）。
4. **构建 `std.core`**（`BootstrapMode::BuildingCore`）：
   - 仅加载已验证的 `std.builtin`，关闭外部核心包自动加载。仅在 `std.core` 内部作用域绑定核心内部原语（`indexUnchecked`、`charFromU32`、`swapIntrinsic`、`defaultInitElement`、`copyInitElement`、`floatToString`、`rawAllocArray`、`rawFreeArray`、`ptrByteOffset`、`ptrAlignUp`），不导出同名公开函数。校验并绑定范围族 6 类型（`Range`、`RangeInclusive`、`RangeFrom`、`RangeTo`、`RangeToInclusive`、`RangeFull`）以及 `std.core` Prelude 函数（`swap`、`allocArray` 单参默认构造与双参拷贝构造两个重载、`freeArray`）与指针扩展。隐式 Prelude 仅开放 `WellKnownItems::isCorePreludeExport` 白名单中的 10 项（覆盖 `allocArray` 全部两个重载），不泄漏 `std.core.CharIterator` 等非 Prelude 公开声明（见 [`basic-prelude-reserved`](../../semantic/01-basic-concepts.md#basic-prelude-reserved)）。
   - **上层标准库原子与并发模块**。在 `BootstrapMode::Normal` 下，仅当[保留身份](../toolchain/driver/inkc.md#arch-driver-bootstrap-identity)指明当前包为 `std.atomic` 时，向 [`std.atomic`](../toolchain/ecosystem/debug.md#arch-ecosystem-std-delivery) 私有作用域注入 `AtomicOpIntrinsic`；`std.concurrency` 直接经 `#[abi("C"), linkImport("__ink_mutex_*")]` 绑定互斥锁运行时入口并按保留身份校验锁与守卫语言项（见[上层标准库身份](#arch-sema-task-items)），不再单设并发自举模式。
   - **上层标准库集合模块**。仅在[保留身份](../toolchain/driver/inkc.md#arch-driver-bootstrap-identity)指明的 `std.collections` 定义包内，核验 [`takeBufferElement`](../../semantic/03-memory-and-ownership.md#mem-buffer-take) 的模块私有声明、模板头、完整签名与原语占位体，绑定 `TakeBufferElementIntrinsic`。沿用 `Normal` 构建，与[上层标准库项](#arch-sema-task-items)一同校验和恢复。仅按已验证的声明身份识别，不向其他模块注入，也不加入 Prelude。保留模块缺项、签名不合或声称提供该项的依赖不能恢复身份时按相应的自举或装载失败处理。
5. **交付与按需恢复**：
   - [发布语义包](../inkmeta/schema.md#arch-inkmeta-publication)时保留已绑定的 `WellKnownItems` 表、私有字段身份与[计划内的求值体](emission.md#arch-sema-emission)，[只检查](../toolchain/workspace/scheduler.md#arch-workspace-check)时由内存适配器提供。复用前校验目标布局与依赖快照，按[驱动校验时机](driver.md#arch-sema-bootstrap-timing)经 `ModuleInterface::hydrateWellKnownItems` 在消费会话恢复绑定。

```cpp
namespace ink::sema
{
    enum class WellKnownItemKind : std::uint8_t
    {
        // std.builtin 内置表示类型、私有表示字段与可选值
        SliceType,
        SliceDataField,
        SliceCountField,
        MutSliceType,
        MutSliceDataField,
        MutSliceCountField,
        StringType,
        StringDataField,
        StringTaggedLenField,
        OptionalType,

        // std.builtin 编译期枚举
        CodeKindEnum,
        AttrRetentionEnum,
        MetaTargetEnum,
        DecoratorRoleEnum,
        DeclScopeEnum,

        // std.builtin 编译期反射与装饰器结构体
        TypeKindEnum,
        TypeInfoStruct,
        TemplateParamInfoStruct,
        FieldInfoStruct,
        MethodInfoStruct,
        ParamInfoStruct,
        VariantInfoStruct,
        DiscriminantValueStruct,
        AttrInfoStruct,
        DeclInfoStruct,
        FuncInfoStruct,
        TypeDeclInfoStruct,
        FuncDeclInfoStruct,
        FieldDeclInfoStruct,
        ParamDeclInfoStruct,
        VariantDeclInfoStruct,
        VarDeclInfoStruct,
        WrapFuncInfoStruct,
        TypeAugmentStruct,
        InterfaceAugmentStruct,
        FuncWrapStruct,

        // std.builtin 运行期反射五种句柄
        RuntimeTypeInfoStruct,
        RuntimeFieldInfoStruct,
        RuntimeMethodInfoStruct,
        RuntimeVariantInfoStruct,
        RuntimeTagInfoStruct,

        // std.builtin 30 项软预声明 Special Form（按 DefId 识别，支持 from std.builtin import move as mv）
        TypeInfoSpecialForm,
        DeclShapeSpecialForm,
        IsUnmanagedSpecialForm,
        IsMovableSpecialForm,
        IsCopyConstructibleSpecialForm,
        IsCopyAssignableSpecialForm,
        IsMoveAssignableSpecialForm,
        HasEqSpecialForm,
        HasLtSpecialForm,
        HasLeSpecialForm,
        HasGtSpecialForm,
        HasGeSpecialForm,
        PackLenSpecialForm,
        TypeOfSpecialForm,
        CompileErrorSpecialForm,
        CompileWarningSpecialForm,
        MoveSpecialForm,
        AddrOfSpecialForm,
        PtrAddrSpecialForm,
        PtrDataSpecialForm,
        CastSpecialForm,
        DynCastSpecialForm,
        CheckCastSpecialForm,
        ConstCastSpecialForm,
        PtrCastSpecialForm,
        BitCastSpecialForm,
        RuntimeTypeInfoSpecialForm,
        RuntimeTypeOfSpecialForm,
        RuntimeSizeOfSpecialForm,
        RuntimeAlignOfSpecialForm,

        // std.builtin 软预声明非 Special Form 函数
        ReadFileFunc,
        ReadFileBytesFunc,
        AllocBufferFunc,
        FreeBufferFunc,

        // std.core 隐式 Prelude 10 项白名单（6 种范围族 + swap/allocArray×2/freeArray）
        RangeType,
        RangeInclusiveType,
        RangeFromType,
        RangeToType,
        RangeToInclusiveType,
        RangeFullType,
        SwapFunc,
        AllocArrayDefaultFunc, // std.core.allocArray(len: usize)
        AllocArrayCopyFunc,    // std.core.allocArray(len: usize, initVal: T)
        FreeArrayFunc,

        // 编译器提供的内部操作身份（与 hir::HirIntrinsicKind 协同映射，不暴露为普通 Prelude 函数）
        SliceFromRawParts,
        MutSliceFromRawParts,
        AttrInfoAsRecordIntrinsic,
        IndexUncheckedIntrinsic,
        CharFromU32Intrinsic,
        SwapIntrinsic,
        DefaultInitElementIntrinsic,
        CopyInitElementIntrinsic,
        FloatToStringIntrinsic,
        StringFromUtf8Intrinsic,
        RawAllocArrayIntrinsic,
        RawFreeArrayIntrinsic,
        PtrByteOffsetIntrinsic,
        PtrAlignUpIntrinsic,
        AtomicLoadIntrinsic,
        AtomicStoreIntrinsic,
        AtomicExchangeIntrinsic,
        AtomicCompareExchangeIntrinsic,
        AtomicFenceIntrinsic,

        // 上层标准库的可选绑定
        TaskType,
        TaskCtor,
        MutexGuardType,
        GeneratorType,
        GeneratorCtor,
        AsyncGeneratorType,
        AsyncGeneratorCtor,
        AsyncGeneratorNext,
        MemoryOrderEnum,
        TakeBufferElementIntrinsic,
        RawMutexType,
        RawMutexGuardType,
        RawMutexLock,
        RawMutexTryLock,
        MutexType,
        MutexLock,
        MutexTryLock,
        AtomicType,
        AtomicCompareExchangeOrder,
        AtomicCompareExchangeOrders,

        Count,
    };

    struct WellKnownItems final
    {
            std::array<hir::DefId, static_cast<std::size_t>(WellKnownItemKind::Count)> Bindings{};

            static constexpr bool isCorePreludeExport(WellKnownItemKind Kind) noexcept; // 仅对 Range*（6 种）、SwapFunc、AllocArrayDefaultFunc、AllocArrayCopyFunc、FreeArrayFunc 共 10 项返回 true
            bool bind(WellKnownItemKind Kind, hir::DefId Def) noexcept;
            bool isBound(WellKnownItemKind Kind) const noexcept;
            hir::DefId require(WellKnownItemKind Kind) const noexcept;
            std::optional<hir::DefId> tryGet(WellKnownItemKind Kind) const noexcept;
            std::optional<WellKnownItemKind> identify(hir::DefId Def) const noexcept;

            // 自举期逐项校验已绑定声明的模板头、字段顺序/类型/可见性与必要方法签名（std.core 支持多子模块拆分）。
            bool verifyBuiltinModuleBindings(SemaSession& Session, ModuleId BuiltinModule) const;
            bool verifyCoreModuleBindings(SemaSession& Session, std::span<const ModuleId> CoreModules) const;
    };
} // namespace ink::sema
```

#### arch-sema-task-items

**任务、生成器与并发接口的声明身份**

在[标准库保留身份](../toolchain/driver/inkc.md#arch-driver-bootstrap-identity)对应的构建会话中，按[语言项校验时机](driver.md#arch-sema-bootstrap-timing)登记以下 `WellKnownItemKind`。各行链接给出待核对的模板头、字段、方法和可见性。另查[句柄布局](../../semantic/09-layout-and-ffi.md#layout-task)。源包校验失败使用[自举诊断](diagnostics.md#自举会话与目标平台-ink-s0001)。

| 所属模块与声明 | 类型 | 私有构造器 | 其他入口 |
| --- | --- | --- | --- |
| [`std.task.Task`](../../std/task.md#任务) | `TaskType` | `TaskCtor` | — |
| [`std.iter.Generator`](../../std/generator.md#同步生成器) | `GeneratorType` | `GeneratorCtor` | — |
| [`std.iter.AsyncGenerator`](../../std/generator.md#异步生成器) | `AsyncGeneratorType` | `AsyncGeneratorCtor` | `AsyncGeneratorNext` 绑定 [`for await` 降低](check.md#arch-sema-generators)所调用的 `next` |
| [`std.concurrency.RawMutexGuard`](../../std/memory.md#互斥锁) | `RawMutexGuardType` | — | — |
| [`std.concurrency.RawMutex`](../../std/memory.md#互斥锁) | `RawMutexType` | — | `RawMutexLock`、`RawMutexTryLock` 对应 `lock`、`tryLock` |
| [`std.concurrency.MutexGuard`](../../std/memory.md#互斥锁) | `MutexGuardType` | — | — |
| [`std.concurrency.Mutex`](../../std/memory.md#互斥锁) | `MutexType` | — | `MutexLock`、`MutexTryLock` 对应 `lock`、`tryLock` |
| [`std.atomic.Atomic`](../../std/memory.md#原子值) | `AtomicType` | — | `AtomicCompareExchangeOrder`、`AtomicCompareExchangeOrders` 分别对应 `compareExchange` 的单序与双序重载 |
| [`std.atomic.MemoryOrder`](../../std/memory.md#内存序与线程栅栏) | `MemoryOrderEnum` | — | 按变体声明身份建立[原子操作映射](../codegen/emit.md#arch-codegen-atomics) |

校验 `AsyncGeneratorNext` 时还要核对普通实例方法的接收者、返回类型中 `Task` 与 [`optional`](#arch-sema-core-items) 的模板身份、元素实参和占位空块。完整校验通过才允许按方法 `DefId` [构造适配器](check.md#arch-sema-generators)。保留模块中缺项、签名或占位体不符即拒绝绑定，不将空块发布为实现。用户定义的同名空块按[普通函数末尾可达性](flow.md#arch-sema-divergence)检查，非 `void` 函数落出报 `INK-S0872`。

以 `MemoryOrderEnum` 绑定并发模块的内存序声明，核验枚举形状、变体集合与原语签名。恢复时按声明身份重建变体映射，不按用户同名类型或整数判别值匹配。

[锁守卫检查](../../semantic/04-calls-and-lifecycle.md#drop-guard-checks)和[比较交换重试检查](../../semantic/01-basic-concepts.md#basic-cas-retry)以决议后的方法 `DefId` 匹配。对实例化方法回查所属模板及方法原声明。对可选守卫，按 [`OptionalType`](#arch-sema-core-items) 的已校验成员和具体元素类型识别状态查询、取出与重置。用类型别名、导入别名、同名扩展方法和用户同名类型核对源码检查与依赖恢复的结果。

消费端仅从已挂载的定义包通过 `hydrateWellKnownItems` 恢复上述绑定。[无源码消费](../inkmeta/schema.md#arch-inkmeta-async)时复用同一 `DefId`。在普通模式和 `NoCore` 下，绑定均不改变[自动依赖](driver.md#arch-sema-bootstrap-timing)或 `isCorePreludeExport`。未挂载的可选项用 `tryGet` 查询，缺少某包不影响无关程序。依赖声称提供语言项却无法验证时按[装载失败](driver.md#arch-sema-load-failure)处理。

[类型检查](check.md#arch-sema-async)和[调用 ABI 分类](../codegen/abi.md#arch-codegen-task-abi)共用 [`TypeTable`](../hir/types.md#arch-hir-types) 的 `isTaskInstance` 和 `isGeneratorInstance`。登记或恢复模板时调用 `bindTaskTemplate` 或 `bindGeneratorTemplate`，后者用 `IsAsync` 选择对应的模板。未绑定时查询不命中。对已绑定的模板，取规范类型的 `NominalDef` 对照目标 `DefId`，命中后从 `InstanceKey` 取唯一类型实参。锁守卫检查按 `MutexGuardType` 匹配具体类型。用[类型别名和用户同名类型](../../semantic/11-coroutines-and-async.md#async-task)对照验证。

#### arch-sema-builtin-methods

**反射内建方法的源码与绑定**

工具链的 `std.builtin` 源码按 [`MemberFuncDecl` 和 `InstanceMethodCore`](../../Ink-grammar-Rules.bnf) 写出方法，用空 `Block` 占位。下例仅供解析与 AST 转储测试，完整自举使用全部声明。将方法体换成 API 摘要中的 `;` 应在[解析阶段](../frontend/parser.md#arch-frontend-ast-gaps)被拒绝。

```ink
public struct RuntimeTypeInfo {
    public func size(&const self) -> usize {}
}
```

1. 按[自举绑定](#arch-sema-core-items)核验宿主、模板头、接收者及完整签名后，用方法的 `DefId` 标识原语。[`AttrInfo.asRecord[T]`](../../semantic/10-reflection.md#meta-reflect-attribute) 绑定到 `AttrInfoAsRecordIntrinsic`，对应 `HirIntrinsicKind::AttrInfoAsRecord`。[五种运行期反射句柄](../../semantic/10-reflection.md#reflect-runtime)的全部方法由已绑定的宿主与方法签名确定 `HirIntrinsicKind::RuntimeReflectOp` 及 [`HirRuntimeReflectOpKind`](../hir/nodes.md#arch-hir-exprs)，上例对应 `TypeInfoSize`。依赖恢复后按同一规则核对消费侧身份。
2. 调用经正常解析、模板实参校验和参数绑定后降低为 [`CompilerIntrinsic`](../hir/nodes.md#内建操作的实参)。[函数体检查](driver.md#arch-sema-driver)需要具体实现时，以返回相应原语结果的 HIR 代替占位块，保留[流分析](flow.md#arch-sema-flow)和[发射计划](emission.md#arch-sema-emission)。不得递归调用方法自身或将空块当作求值体发布。[签名反射](../../semantic/10-reflection.md#meta-reflect-signature)仍按源码记录 `HasBody`。
3. 验收时在完整 `std.builtin` 中改错 `size` 的返回类型，应在形状校验时失败。另在普通包中用自定义宿主声明同签名的空块方法，按[函数末尾可达性](flow.md#arch-sema-divergence)报告 `INK-S0872`。

#### 核心语言项降低归属速查

| 机制 | Sema 降低方式 | 规范出处 |
| --- | --- | --- |
| `slice` / `mut_slice` / `string` 字段访问 | 按已绑定私有字段 `DefId` 映射到 `hir::SemType` 原生槽位，跨模块源码直接访问仍报 [`INK-S0230`](diagnostics.md#名称解析作用域与可见性-ink-s0200) | [`type-builtin-representation`](../../semantic/02-types-and-conversions.md#type-builtin-representation) |
| `getUnchecked` | 调用 `IndexUncheckedIntrinsic`，共用元素定位逻辑保留 `usize` 下标与可写性；`ComptimeEvaluator` 仍执行当前视图长度检查 | [`getUnchecked`](../../std/core.md#无检查借用) |
| `char.fromU32` | 调用 `CharFromU32Intrinsic` 执行 Unicode 标量校验并构造 `optional[char]`，不经 `cast[char](u32)` | [`char.fromU32`](../../std/numeric.md#字符构造) |
| `swap` | 运行期降低为按位槽交换内建，编译期按槽位身份交换 | [`swap`](../../std/memory.md#槽位交换) |
| `allocArray(len)` / `allocArray(len, val)` / `freeArray(arr)` | 底层缓冲经 `RawAllocArrayIntrinsic` / `RawFreeArrayIntrinsic`（`HirIntrinsicKind::RawAllocArray` / `RawFreeArray`）分配与释放，在 [`ComptimeAllocTable`](comptime.md#arch-sema-comptime) 中与 `RawBuffer` 严格区分 `DynamicArray` 种类以校验配对释放；单参循环体生成[含初始化子树的 `DefaultInitElementIntrinsic`](../hir/nodes.md#arch-hir-element-init)，双参循环体调用 `CopyInitElementIntrinsic` 以元素槽作为返回槽执行拷贝构造 | [`allocArray`](../../std/memory.md#动态堆数组) |
| `takeBufferElement` | 先核对[分配来源证明](check.md#arch-sema-desugar)，再按[内建操作实参](../hir/nodes.md#内建操作的实参)生成 `HirIntrinsicKind::TakeBufferElement`，不把占位体当作可执行实现。[求值器](comptime.md#arch-sema-comptime)直接核对分配和元素槽 | [`mem-buffer-take`](../../semantic/03-memory-and-ownership.md#mem-buffer-take) |
| `f32` / `f64` 的 `toString()` | 调用 `FloatToStringIntrinsic`，运行期与 `ComptimeEvaluator` 共享同一最短精确往返十进制算法（如 Dragonbox/Ryu） | [`浮点数格式`](../../std/formatting.md#浮点数格式) |
| 单槽指针内建方法（`addr`、`fromAddr`、`add`） | `addr()` / `fromAddr` 降低为 `HirCastKind::PtrToAddr` / `AddrToPtr`；`add` 降低为 `HirIntrinsicKind::PtrAdd`（在 `--no-core` 下亦可用） | [`type-builtin-compound`](../../semantic/02-types-and-conversions.md#type-builtin-compound) |
| `std.core` 指针扩展（`byteOffset`、`alignUp`） | 由 `std.core` 公开 `extend` 提供，内部经 `PtrByteOffsetIntrinsic` / `PtrAlignUpIntrinsic` 降低；启用 `--no-core` 时不自动注入 | [`core.md`](../../std/core.md#指针运算) |
| [并发模块](../toolchain/ecosystem/debug.md#arch-ecosystem-std-delivery) | 私有原语绑定到 [`AtomicOp` / `MutexOp`](../hir/nodes.md#原子操作子码)，编译期执行走[求值器检查](comptime.md#arch-sema-callable) | [互斥锁](../../std/memory.md#互斥锁)、[内存序与线程栅栏](../../std/memory.md#内存序与线程栅栏)、[原子值](../../std/memory.md#原子值) |
| 范围、`for-in`、集合字面量、用户 `cast` | 由 [`ProtocolDesugarer`](check.md#arch-sema-desugar) 经 `WellKnownItems` 脱糖为常规 HIR 构造与调用 | [`type-builtin-range`](../../semantic/02-types-and-conversions.md#type-builtin-range)、[`iter-for-in`](../../semantic/05-expressions-and-flow.md#iter-for-in)、[`op-collection-literal`](../../semantic/05-expressions-and-flow.md#op-collection-literal) |

---

### arch-sema-config

**资源上限与请求隔离** `[DONE]`

下表定义计划在 [`config.def`](../../../src/include/ink/core/config/config.def) 注册的五项语义上限。[`core::ConfigManager`](../../../src/include/ink/core/config/config_manager.h) 只提供只读配置元数据与原始环境变量捕获，类型化解析与 64 位预算校验统一由 [`resolveRequestConfig`](../../../src/include/ink/core/config/request_config.h) 完成，防止 32 位宿主以 `size_t` 截断 64 位预算。

一个编译请求只合并一次配置。优先级从高到低为显式请求覆盖、当前包工程设置、工具初始化时捕获的环境、`config.def` 默认值。逐项保留来源和原始值，先选生效来源再解析预算。环境快照保留原始文本和是否存在，不预先解析可能被覆盖的数值。校验全部生效值后冻结 [前端配置](../frontend/README.md#arch-frontend-boundary) 与 `SemaConfigLimits`，分别传给本次 `FrontendContext` 与 `SemaContext`。试探、回放、[同包复验](../inkmeta/schema.md#arch-inkmeta-reuse)及该包回退重试共用同一份有效值。重建依赖时取依赖包自己的请求。不得写进程全局覆盖表或在退出时恢复进程值。

- 文本预算按非空十进制数字串完整解析，清单按[配置字段类型](../toolchain/workspace/manifest.md#清单节与字段定义)读取。先用足够宽的运算核对非负、可表示为下方 `SemaConfigLimits` 对应字段，再转换。步数和两项深度须为正，显式模板深度可低于默认下限。堆字节和槽数可为零，分别表示该类没有额度。不得把零当作缺省或不限。
- 生效值非法就在装配期失败，指出键、来源与原因。命令行和环境走 [`INK-D0008`](../toolchain/diagnostics.md#驱动与链接诊断码表-ink-d)，工程清单走 [`INK-W0002`](../toolchain/diagnostics.md#工程与工作区诊断码表-ink-w)，不回退、截断或启动语义会话。被遮蔽的预算值不触发范围校验，清单语法和命令行结构仍须合法。
- 回归使用显式模板深度 `16` 检查第 `17` 层的[新展开](driver.md#arch-sema-instantiation-order)，零字节预算配合非空分配与零槽预算配合空缓冲分别验证。各字段另测最大值、最大值加一、负数，以及非法环境值被覆盖和实际生效两种情况。

| 配置键（`config.def`） | 环境变量 | 建议默认值 | 消费者与计数器 | 超限诊断码 |
| --- | --- | --- | --- | --- |
| `ComptimeMaxSteps` | `INK_COMPTIME_MAX_STEPS` | `1000000` | [`ComptimeEvaluator`](comptime.md#arch-sema-eval-budget) 执行步数（含 `comptime for` 展开步） | [`INK-S0920`](diagnostics.md#编译期求值反射与封口-ink-s0900) |
| `ComptimeMaxCallDepth` | `INK_COMPTIME_MAX_CALL_DEPTH` | `256` | [`ComptimeEvaluator`](comptime.md#arch-sema-comptime) 活动调用栈帧深度 | [`INK-S0921`](diagnostics.md#编译期求值反射与封口-ink-s0900) |
| `ComptimeMaxHeapBytes` | `INK_COMPTIME_MAX_HEAP_BYTES` | `67108864`（64 MiB） | [`ComptimeAllocTable`](comptime.md#arch-sema-comptime) 存活有布局堆字节数 `LiveHeapBytes` | [`INK-S0922`](diagnostics.md#编译期求值反射与封口-ink-s0900) |
| `ComptimeMaxHeapSlots` | `INK_COMPTIME_MAX_HEAP_SLOTS` | `1048576` | [`ComptimeAllocTable`](comptime.md#arch-sema-comptime) 存活纯编译期逻辑槽数 `LiveHeapSlots` | [`INK-S0923`](diagnostics.md#编译期求值反射与封口-ink-s0900) |
| `TemplateMaxInstantiationDepth` | `INK_TEMPLATE_MAX_INSTANTIATION_DEPTH` | `128`（[默认下限](../../semantic/07-generics.md#gen-packs-and-value-params)） | [`TemplateInstantiator`](generics.md#arch-sema-generics-instantiate) 的[首次展开深度](driver.md#arch-sema-instantiation-order) | [`INK-S0640`](diagnostics.md#泛型与单态化-ink-s0600) |

```cpp
namespace ink::core
{
    struct SemaConfigLimits
    {
            std::uint64_t ComptimeMaxSteps;
            std::uint32_t ComptimeMaxCallDepth;
            std::uint64_t ComptimeMaxHeapBytes;
            std::uint64_t ComptimeMaxHeapSlots;
            std::uint32_t TemplateMaxInstantiationDepth;
    };
} // namespace ink::core
```

---

### arch-sema-target

**目标平台查询与调用约定检查** `[DONE]`

预处理、语义分析、布局、平台符号修饰与后端共同消费同一份 `ink::target::TargetContext`。在构造 [`PackageBuildOptions`](../codegen/driver.md#arch-codegen-driver) 前，按[目标解析规则](../toolchain/driver/inkc.md#arch-driver-target-sysroot)生成该对象。`SemaSessionOptions` 不覆盖目标。`PackageManifest` 和[产物复验](../inkmeta/schema.md#arch-inkmeta-reuse)读取同一对象的有效值。

| 用途 | 现有 `TargetContext` 接口 | 计划补充 |
| --- | --- | --- |
| 目标平台与执行后端 | `arch()`、`os()` | `TargetArch` 补齐 `RiscV32`、`RiscV64`。在 `ink::target` 中新增 `TargetBackend` 枚举，由 `TargetContext::backend()` 返回 `TargetBackend::AOT`，供[预处理](../../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond)、语义分析、包元数据和代码生成共用。后端与目标架构分别查询，代码生成不另设后端标志 |
| ABI 环境和特性 | — | 新增 `abiEnvironment()` 与 `abiFlags()`，分别给出规范环境段和影响 ABI 的实际目标标志。驱动构造目标机时须核对二者与实际参数一致 |

字段布局的缓存只在同一[有效目标 ABI](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)下复用。经 `TargetContext` 取得布局相关的环境、标志和数据布局，不能以 `os()` 与 `arch()` 相同推断其余参数相同。单纯切换 `backend()` 不改变同一类型的字段布局。
| CPU 和指令集 | — | `cpu()` 返回生效 CPU，`machineFeatures()` 提供含正负号的规范目标机参数，`enabledFeatures()` 提供排序去重的已启用裸名称。三者为同一只读目标的视图，生成见[目标解析](../toolchain/driver/inkc.md#arch-driver-target-sysroot)，配套代码产物的要求见[机器特性核验](../inkmeta/schema.md#arch-inkmeta-machine-compat) |
| 整数与指针宽度 | `pointerWidth()`、`pointerByteWidth()`、`functionPointerByteWidth()`、`cIntBitWidth()`、`cIntByteWidth()` | `pointerWidth()` 直接定型 `isize` / `usize` 位宽 |
| 对齐与填充 | `integerAlignment(...)`、`floatAlignment(...)`、`pointerAlignment()`、`functionPointerAlignment()` | 修正非本机模式下 Windows x86-32（MSVC ABI）与 `RiscV32`（ILP32 psABI）的 64 位整数与 `f64` 对齐为 8 字节（不得钳制为 4 字节指针宽度）；新增 `maxAlignment()` 查询目标支持的最大 `#[align(N)]` 值，新增 `supportsOverAlignedByValCAbi(std::uint64_t Align)` 校验 C ABI 过对齐聚合传值（[`layout-repr-c`](../../semantic/09-layout-and-ffi.md#layout-repr-c)） |
| 调用约定与 C 变参 | `isVariadicCapableCallingConvention(...)`、`supportsCallingConvention(...)`、`supportsCVariadic()`、`supportsVariadicCallingConvention(...)` | 在 `target::CallingConvention` 中补齐 `CallingConvention::Ink`（与 `hir::AbiKind::Ink` 对应）；结合 `backend()` 判定目标支持范围 |
| 外部平台符号修饰 | — | 新增 `decorateExternalSymbol(std::string_view RawName, CallingConvention Conv, bool IsFunction, std::uint64_t Win32ParamStackBytes) const`。按 [`ffi-link-symbol`](../../semantic/09-layout-and-ffi.md#ffi-link-symbol) 生成不带 LLVM `\01` 前缀的最终名称。函数后缀字节数由 [装饰参数字节数](../hir/types.md#装饰参数字节数)预检成功后提供，数据符号不计算参数字节。[封口校验](emission.md#arch-sema-link-symbols)与 [`SymbolMangler`](types.md#arch-sema-mangler) 复用此入口 |

**调用约定与 C 变参降低边界**

1. Sema 在 [`FfiValidator`](types.md#arch-sema-layout-ffi) 校验调用约定字符串后查询 `TargetContext`；当前目标或后端不支持时报告 [`INK-S0461`](diagnostics.md#类型布局与-ffi-ink-s0400) 或 [`INK-S0463`](diagnostics.md#类型布局与-ffi-ink-s0400)。
2. [`TypeChecker`](check.md#arch-sema-typecheck) 在构建 `HirCallExpr` 前按 [`ffi-c-variadic`](../../semantic/09-layout-and-ffi.md#ffi-c-variadic) 逐项检查尾参并插入需要的 `HirCastExpr`。以生效目标的 `cIntBitWidth()` 实例化整型提升，用提升后的类型序列参与 ABI 分类和缓存。
