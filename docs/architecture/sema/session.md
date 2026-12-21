# `ink::sema::session` 编译会话、语言项自举与目标适配

- **源码路径**：`src/include/ink/sema/session/`（`sema_ids.h`、`sema_records.h`、`sema_context.h`、`sema_session.h`、`sema_services.h`、`module_interface.h`、`well_known_items.h`、`sem_decl.h`）、`src/lib/sema/session/`
- **关联规范**：[`basic-module-path`](../../semantic/01-basic-concepts.md#basic-module-path)、[`basic-prelude-builtin`](../../semantic/01-basic-concepts.md#basic-prelude-builtin)、[`basic-prelude-reserved`](../../semantic/01-basic-concepts.md#basic-prelude-reserved)、[`type-string`](../../semantic/02-types-and-conversions.md#type-string)、[`type-builtin-representation`](../../semantic/02-types-and-conversions.md#type-builtin-representation)、[`type-optional`](../../semantic/02-types-and-conversions.md#type-optional)、[`type-builtin-runtime`](../../semantic/02-types-and-conversions.md#type-builtin-runtime)、[`ffi-abi`](../../semantic/09-layout-and-ffi.md#ffi-abi)、[`ffi-aot-vm-boundary`](../../semantic/09-layout-and-ffi.md#ffi-aot-vm-boundary)

---

### arch-sema-session

**编译会话、声明实体表与模块接口抽象** `[DONE]`

`SemaContext` 保存跨包只读服务（前端上下文、资源上限快照 `SemaConfigLimits` 与 Lint 注册表 `LintRegistry`，不持有任何以会话临时 `DefId` 为键的可变状态，也不反向依赖 `expand` 头文件）；`SemaSession` 是单次包编译的全部可变语义状态总管，集中拥有以下子系统：

- **轻量身份头（`sema_ids.h`）、纯数据记录头（`sema_records.h`）与服务聚合视图（`sema_services.h`）**：`sema_ids.h` 独立声明 `ModuleId`、`ScopeId`、`HygieneId` 与 `CodeFragmentId`（与 [`HygieneTable`](resolve.md#arch-sema-quote-hygiene) 及 [`QuoteSpliceEngine`](expand.md#arch-sema-quote-splice) 解耦）；`sema_records.h` 集中定义 `SemaSession` 持久持有的纯数据记录（`DeclAttrSummary`、`CodeFragmentRecord`、`Phase1BindingTable` 等，仅依赖 `core`/`frontend`/`hir`/`sema_ids.h`，无上向包含，彻底避免 MSVC `std::deque<不完整类型>` 编译错误与头文件环）；`sema_services.h` 声明跨阶段回调视图 `SemaServices`（含 [`SymbolMangler`](types.md#arch-sema-mangler)，不含按单函数现建的 [`FlowAnalyzer`](flow.md#arch-sema-flow)），所有阶段服务实例均由 [`SemaDriver`](driver.md#arch-sema-driver) 经 `std::unique_ptr` 独占拥有，仅 `sema_session.cpp` 负责总装配构造与析构会话子系统。
- **模块注册表（`Modules`）**：按[规范化模块路径](../../semantic/01-basic-concepts.md#basic-module-path)分配唯一 `ModuleId`，并用物理文件索引（规范路径 / inode-VolumeId）检测别名冲突（报错 [`INK-S0104`](diagnostics.md#模块导入与查询环-ink-s0100)）。所有模块（本包源码模块与依赖包 `.inkmeta` 模块）统一经 `ModuleInterface` 抽象对外提供查询；所有可失败的懒加载查询均返回 `std::expected<..., ModuleLoadError>`（由 [`InkMetaModuleProvider`](../inkmeta/schema.md#arch-inkmeta-reuse) 完整保留 `inkmeta::MetaError` 的分区、记录索引与字节偏移映射为 `sema::ModuleLoadError`），严禁将元数据损坏吞噬为“名称不存在”或 SFINAE 淘汰。
- **全局声明表与全部持久语义表（`SemaSession` 集中托管）**：每个声明（源码声明、展开生成声明、装饰器产物、`Wrap` 匿名原实现、`AttributeDecl` 伴生记录结构体、导入元数据声明）在会话内分配唯一 `hir::DefId{ModuleIndex, LocalDefIndex}`。除 `SemDeclHeader` 外，`SemaSession` 集中拥有全部跨阶段持久数据表（`SemFunctionDetail`、`SemVarDetail`、`SemTypeAliasDetail`、`SemEnumVariantDetail`、`DeclAttrSummary` 稳定 `std::deque`、`AppliedAttribute`/`ExpansionPoint`、`AttributeDef`、`DecoratorDef`、`TemplateSkeleton`、`QuoteTemplateRecord`、`CodeFragmentRecord`、`ExpandedContainer`、`ValidatedExtend`、`NominalHierarchyInfo`、驻留 `MonomorphKey` 池及当前包 `PreprocEnvDigest`），确保 [`InkMetaSerializer`](../inkmeta/schema.md#arch-inkmeta-reuse) 与 [`ink::codegen`](../codegen/README.md#arch-codegen) 仅凭 `SemaSession&` + `SemaCompileOutput&` 即可读取全部持久化语义数据，无需反向访问阶段服务私有状态。
- **诊断、查询、类型与常量存储**：`SemaSession` 直接拥有 [`SemaDiagEmitter`](diagnostics.md#arch-sema-diagnostics)、[`LintScopeStack`](diagnostics.md#arch-sema-lint-allow)、[`hir::HirArena`](../hir/builder.md#arch-hir-builder)、[`hir::TypeTable`](../hir/types.md#arch-hir-types)、[`hir::LayoutTable`](../hir/types.md#arch-hir-types)、[`ConstValPool`](comptime.md#arch-sema-comptime)、[`SandboxFileReader`](comptime.md#arch-sema-comptime)、[`QueryEngine`](query.md#arch-sema-query)、[`ProtocolQueryCache`](query.md#arch-sema-query)、[`HygieneTable`](resolve.md#arch-sema-quote-hygiene)、[`NameResolver`](resolve.md#arch-sema-name-resolve)、[`ModuleGraph`](resolve.md#arch-sema-module-graph)、[`ExtendRegistry`](resolve.md#arch-sema-name-resolve) 与 [`ModuleInstantiationRegistry`](expand.md#arch-sema-decorators)。
- **`.inkmeta` 损坏回退策略（整会话重建）**：`core::DiagnosticEngine` 与 `SemaSession` 内十余张容器不支持半途部分回滚，因此不提供 `SessionCheckpoint`/`rollbackTo`；依赖 `.inkmeta` 挂载阶段由 [`PackageCompiler`](../codegen/driver.md#arch-codegen-driver) 配合缓冲式 `DiagnosticConsumer` 预校验，若懒加载期间仍遇 [`INK-M0001`–`INK-M0003`](../inkmeta/format.md#arch-inkmeta-diagnostics)，直接释放当前 `SemaSession` 并从源码创建全新的干净 `SemaSession` 重算。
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

    struct DeclOrigin
    {
            core::SourceId Source;
            core::SourceRange Span;
            ModuleId KeywordOriginModule; // 声明关键字来源模块（跨包展开用于 TypeKey v1 的 L(P) 模块前缀）
            std::uint32_t KeywordTokenOrdinal = frontend::tokenizer::Token::InvalidPrePruneOrdinal;
            // 仅保存单层展开点链（底层切片经 HirArena::copySlice 托管）；多层嵌套泛型按 MonomorphKey::ParentInstance 链式遍历。
            std::span<const ExpansionPoint> ExpansionChain;
            // 若为实例化期间生成的请求模块顶层产物，记录完整宿主声明与实例身份（对应 TypeKey 0x0C 层 L(D)）。
            ModuleId HostDefModule;
            hir::DefId HostDeclDef;
            const hir::MonomorphKey* HostInstanceKey = nullptr;
    };

    struct SemDeclHeader
    {
            hir::DefId Def;
            hir::DefId OwnerDef;
            ScopeId LexicalScope;
            SemDeclKind Kind = SemDeclKind::Function;
            core::Name Name = core::NAME_None;
            frontend::ast::VisibilityKind Visibility = frontend::ast::VisibilityKind::Default;
            bool IsStatic = false;
            bool IsComptime = false;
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
            bool HasDefaultExpr = false;
            const frontend::ast::TypeNode* TypeSyntax = nullptr;
            const frontend::ast::Expr* DefaultAst = nullptr;
            ScopeId DefinitionScope;
            const struct Phase1BindingTable* Phase1Bindings = nullptr;
            core::SourceRange Span;
    };

    struct SemSignatureDetail
    {
            hir::SemFuncSig CanonicalSig;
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
            bool IsExternAbi = false;
            std::uint32_t WrapLayerDepth = 0;
            hir::SynthLifecycleTag SynthTag = hir::SynthLifecycleTag::None;
            hir::TypeId ExplicitInterfaceType; // 保存完整具体接口类型（含泛型实参，区分 func M.I[i32].f 与 func M.I[f64].f）
            const frontend::ast::TypeNode* ExplicitInterfaceSyntax = nullptr;
            hir::DefId WrapOriginalImplDef;
    };

    struct SemVarDetail
    {
            hir::TypeId Type;
            bool IsMutable = false;
            bool IsConst = false;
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
    };

    struct ModuleLoadError
    {
            ModuleLoadErrorKind Kind = ModuleLoadErrorKind::ContainerCorrupted;
            std::string Message;
            std::string ArtifactPath;
            std::uint16_t SectionKind = 0;
            std::uint32_t RecordIndex = 0;
            std::uint64_t ByteOffset = 0;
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
            virtual bool isConcreteModule() const noexcept = 0; // false 仅用于无 mod.ink 的 .inkmeta 空中间目录节点（支持 from dep.a import child 并拒斥 import dep.a）
            virtual bool isDirectoryModule() const noexcept = 0;
            virtual bool isLoadedFromMetadata() const noexcept = 0;

            // 以下跨边界集合查询统一返回拥有型 std::vector，彻底消除动态展开扩容或临时过滤引发的悬垂 std::span UB。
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
            // 反序列化 CheckedHirEvalBody / 常量值 / 签名片段时，由 PackageMetadataStore 将磁盘 LocalRef 直接解码并重映射为会话全局 QuoteTemplateId / CodeFragmentId / ComptimeReadonlySlotId，
            // 并注册至 SemaSession / ConstValPool；下游一律仅消费无冲突的会话全局 ID，无需按模块 ID 二次查表。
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
        Normal,                 // 自动加载已验证的 std.builtin 与 std.core（默认）
        NoCore,                 // 仅加载 std.builtin，不自动引入 std.core（--no-core）
        BuildingBuiltin,        // 工具链自举构建 std.builtin 源码本身
        BuildingCore,           // 工具链自举构建 std.core 源码本身（仅挂载 std.builtin）
        BuildingStdConcurrency, // 工具链构建上层标准库并发模块，允许绑定 AtomicOpIntrinsic / MutexNativeIntrinsic
    };

    struct SemaSessionOptions
    {
            std::string CurrentPackageName;
            std::string PackageSemVer = "0.1.0";
            std::string TargetAbiEnv; // 可选显式覆盖目标环境段（如 "msvc"、"gnu"、"musl"），同步持久化至 .inkmeta PackageManifest
            std::string PackageRootDir;
            std::unordered_map<std::string, std::string> PackageResourceRoots; // 依赖包名 -> 映射资源根目录，供 SandboxFileReader 校验
            BootstrapMode Mode = BootstrapMode::Normal;
            bool AllowComptimeAbsolutePathIo = false;
            bool AllowComptimeOutsidePackageIo = false;
            // [OPEN] 上层标准库默认字典类型 Map 的规范模块路径，待 basic-prelude-reserved 定案后固定。
            std::string DefaultMapModulePath;
    };

    // 声明于 sema/session/sema_services.h，供全部子阶段受控回调；各阶段服务实例由 SemaDriver 独占拥有。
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
            explicit SemaContext(frontend::FrontendContext& Frontend); // 内部调用 SemaConfigLimits::loadFromConfig()
            SemaContext(frontend::FrontendContext& Frontend, const struct SemaConfigLimits& Limits);
            ~SemaContext(); // 类外定义，允许头文件对 SemaConfigLimits / LintRegistry 保持前向声明

            frontend::FrontendContext& frontend() noexcept;
            core::SourceManager& sourceManager() noexcept;
            core::DiagnosticEngine& diagnostics() noexcept;
            const struct SemaConfigLimits& limits() const noexcept;
            const class LintRegistry& lintRegistry() const noexcept;

        private:
            frontend::FrontendContext& Frontend;
            std::unique_ptr<struct SemaConfigLimits> Limits;
            std::unique_ptr<class LintRegistry> Lints;
    };

    // 统一按 (DefId, 驻留 MonomorphKey*) 区分非泛型声明/模板定义点（Instance == nullptr）与各单态化实例（Instance != nullptr）。
    struct InstantiatedDeclKey
    {
            hir::DefId Def;
            const hir::MonomorphKey* Instance = nullptr; // 已由 SemaSession 驻留，按指针判等

            bool operator==(const InstantiatedDeclKey& Other) const noexcept = default;
    };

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

            class SemaDiagEmitter& diagEmitter() noexcept;
            class LintScopeStack& lintScopes() noexcept;
            hir::HirArena& hirArena() noexcept;
            hir::TypeTable& typeTable() noexcept;
            hir::LayoutTable& layoutTable() noexcept;
            class QueryEngine& queryEngine() noexcept;
            class ProtocolQueryCache& protocolQueryCache() noexcept;
            class HygieneTable& hygieneTable() noexcept;
            class NameResolver& nameResolver() noexcept;
            class ModuleGraph& moduleGraph() noexcept;
            class ExtendRegistry& extendRegistry() noexcept;
            class ConstValPool& constValPool() noexcept;
            class SandboxFileReader& sandboxFileReader() noexcept;
            const class SandboxFileReader& sandboxFileReader() const noexcept;
            class ModuleInstantiationRegistry& instantiationRegistry() noexcept;
            struct WellKnownItems& wellKnownItems() noexcept;
            frontend::ast::ASTContext& syntheticAstContext() noexcept;

            std::expected<ModuleId, core::Diagnostic> registerSourceModule(std::string PackageName, std::string CanonicalPath, std::string PhysicalFileKey, bool IsDirectoryMod, core::SourceId Source, frontend::ast::TranslationUnit* AstRoot);
            std::expected<ModuleId, core::Diagnostic> attachMetadataModule(std::unique_ptr<ModuleInterface> MetaProvider);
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
            void storeInstantiatedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance, std::span<const struct AppliedAttribute> AppliedAttrs, const DeclAttrSummary* DecodedAttrs);
            const InstantiatedDeclAttrs* findInstantiatedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance) const noexcept;
            std::expected<const InstantiatedDeclAttrs*, ModuleLoadError> getInstantiatedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance);
            void storeFunctionDetail(hir::DefId Def, SemFunctionDetail Detail, const hir::MonomorphKey* Instance = nullptr);
            void storeVarDetail(hir::DefId Def, SemVarDetail Detail, const hir::MonomorphKey* Instance = nullptr);
            void storeTypeAliasDetail(hir::DefId Def, SemTypeAliasDetail Detail, const hir::MonomorphKey* Instance = nullptr);
            void storeEnumVariantDetail(hir::DefId Def, SemEnumVariantDetail Detail, const hir::MonomorphKey* Instance = nullptr);
            std::expected<const SemFunctionDetail*, ModuleLoadError> getFunctionDetail(hir::DefId Def, const hir::MonomorphKey* Instance = nullptr);
            std::expected<const SemVarDetail*, ModuleLoadError> getVarDetail(hir::DefId Def, const hir::MonomorphKey* Instance = nullptr);
            std::expected<const SemTypeAliasDetail*, ModuleLoadError> getTypeAliasDetail(hir::DefId Def, const hir::MonomorphKey* Instance = nullptr);
            std::expected<const SemEnumVariantDetail*, ModuleLoadError> getEnumVariantDetail(hir::DefId Def, const hir::MonomorphKey* Instance = nullptr);

            const hir::MonomorphKey* internMonomorphKey(const hir::MonomorphKey& RawKey);
            // QuoteTemplate / CodeFragment 统一使用会话全局 ID（.inkmeta 解码时由 PackageMetadataStore 实时重映射分配，无跨模块编号碰撞）。
            std::uint32_t registerQuoteTemplate(QuoteTemplateRecord Template);
            const QuoteTemplateRecord* findQuoteTemplate(std::uint32_t SessionTemplateId) const noexcept;
            CodeFragmentId registerCodeFragment(CodeFragmentRecord Fragment);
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
            const std::deque<CodeFragmentRecord>& codeFragments() const noexcept;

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
            std::unique_ptr<ModuleInstantiationRegistry> InstRegistry;
            std::unique_ptr<WellKnownItems> CoreItems;
            std::vector<std::unique_ptr<ModuleInterface>> Modules;
            std::vector<ModuleId> LoadedDependencies;
            std::vector<ModuleId> CoreModules;
            std::unordered_map<std::string, ModuleId> PathToModule;
            std::unordered_map<std::string, ModuleId> PhysicalKeyToModule;
            std::vector<std::deque<SemDeclHeader>> DeclHeadersByModule;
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
            std::deque<CodeFragmentRecord> CodeFragments; // 完整类型由 sema_records.h 提供
            std::unordered_map<InstantiatedDeclKey, std::unique_ptr<struct ExpandedContainer>, InstantiatedDeclKeyHash> ExpandedContainers;
            std::unordered_map<std::uint64_t, std::unique_ptr<struct ValidatedExtend>> ValidatedExtends;
            std::unordered_map<std::uint32_t, std::unique_ptr<struct NominalHierarchyInfo>> NominalHierarchies;
            std::unordered_map<std::uint32_t, bool> FfiSafetyCache;
            std::unordered_map<hir::MonomorphKey, const hir::MonomorphKey*, hir::MonomorphKeyHash> InternedMonomorphKeys;
            std::unordered_map<BodyLookupKey, const hir::HirFuncBody*, BodyLookupKeyHash> LoweredBodies;
            std::unordered_map<InstantiatedDeclKey, hir::ConstValId, InstantiatedDeclKeyHash> ComptimeConstVals;
            std::unordered_map<InstantiatedDeclKey, hir::ConstValId, InstantiatedDeclKeyHash> MaterializedGlobalInits;
            std::unordered_map<std::uint32_t, std::unique_ptr<struct ComptimeValue>> ReflectTypeInfoCache;
            std::unordered_map<InstantiatedDeclKey, std::optional<InstantiatedDeclKey>, InstantiatedDeclKeyHash> CtorDelegationTargets;
    };
} // namespace ink::sema
```

> [!NOTE]
> `SemaSession::syntheticAstContext()` 为当前会话专用的 `frontend::ast::ASTContext`，所有经 [`Parser::parseCodeSlot`](../../../src/include/ink/frontend/parser/parser.h) 解析出的 `quote` / `@decorator` 动态子树均分配于此，与原始 `ParsedUnit::Context` 完全隔离并在会话结束时统一释放。

---

### arch-sema-core-items

**基础模块 `std.builtin`、核心包 `std.core` 的自举与语言项绑定** `[DONE]`

`SemaSession` 通过 `WellKnownItems` 将编译器依赖的语言项枚举 `WellKnownItemKind` 映射到规范声明身份 `hir::DefId`。语言项只在构建或加载工具链指定模块时按所属模块、宿主与声明形状建立绑定，无需引入源码专用属性；后续类型检查、单态化、脱糖与降低一律按 `DefId` 识别语言项，用户模块中的同名同形结构体绝不获得内置语义（[`type-builtin-representation`](../../semantic/02-types-and-conversions.md#type-builtin-representation)）。

**自举验证顺序**

1. **建立 `std.builtin`**（`BootstrapMode::BuildingBuiltin`）：
   - 自举时不导入自身、`std.core` 或上层标准库。为 `std.builtin` 分配唯一 `ModuleId` 与根作用域，预登记所有硬保留基础标量与原生类型构造器（`i8`–`usize`、`f32`、`f64`、`bool`、`char`、`void`、`type`、`array`、`tuple`、`Code`）、全部[内置属性](expand.md#arch-sema-attr-pipeline)与[`basic-prelude-reserved`](../../semantic/01-basic-concepts.md#basic-prelude-reserved) 中的软预声明原语。
   - 对须由源码定义的类型（`slice`、`mut_slice`、`string`、`optional`、`TypeKind`、编译期枚举、编译期反射/装饰器结构、运行期反射五种句柄）预留绑定槽。
2. **绑定与形状校验**：
   - 按 [`basic-decl-order`](../../semantic/01-basic-concepts.md#basic-decl-order) 收集源码声明头，绑定三种内置表示类型（[`slice`、`mut_slice`](../../std/builtin.md#切片)、[`string`](../../std/string.md#字节视图)）、[`optional`](../../std/optional.md#可选值)、[`TypeKind`](../../semantic/10-reflection.md#reflect-type-kind) 及全部元信息声明。先登记 `optional` 以供反射结构体字段（如 `TypeInfo.size: optional[usize]`）解析。
   - `WellKnownItems::verifyBuiltinModuleBindings` 与 `verifyCoreModuleBindings` 逐项核对泛型形参、字段名、字段顺序、可见性、字段类型、[`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi) 槽位对齐及编译器依赖的方法签名。任一必需项缺失、重复或签名/字段不匹配时报告 [`INK-S0001`](diagnostics.md#自举会话与目标平台-ink-s0001)–[`INK-S0004`](diagnostics.md#自举会话与目标平台-ink-s0001)，禁止发布部分绑定或降级为普通结构体。
3. **提供内建宿主操作并检查方法体**：
   - 在检查 `std.builtin` 方法体前，向 `slice` / `mut_slice` 注入内建静态操作 `fromRawParts`（绑定为 `WellKnownItemKind::SliceFromRawParts` / `MutSliceFromRawParts`），通过 `TypeTable::bindBuiltinStringDef` / `bindBuiltinSliceDefs` 关联内建类型身份，并将 `AttrInfo.asRecord[T]`（映射至 `AttrInfoAsRecordIntrinsic`）及五种 `Runtime*Info` 句柄结构体上全部 50 个运行期反射方法（按所属句柄与方法签名映射至 `HirIntrinsicKind::RuntimeReflectOp` + [`HirRuntimeReflectOpKind`](../hir/nodes.md#arch-hir-exprs)）标记为编译器内建原语入口。其余源码方法随后按常规两阶段检查与 HIR 降低处理（如 `string.len` 用目标 `usize` 位宽生成掩码，`string.bytes` 直接调用 `slice[u8].fromRawParts`）。
4. **构建 `std.core`**（`BootstrapMode::BuildingCore`）：
   - 仅加载已验证的 `std.builtin`，关闭外部核心包自动加载。仅在 `std.core` 内部作用域绑定核心内部原语（`indexUnchecked`、`charFromU32`、`swapIntrinsic`、`defaultInitElement`、`copyInitElement`、`floatToString`、`rawAllocArray`、`rawFreeArray`、`ptrByteOffset`、`ptrAlignUp`），不导出同名公开函数。校验并绑定范围族 6 类型（`Range`、`RangeInclusive`、`RangeFrom`、`RangeTo`、`RangeToInclusive`、`RangeFull`）以及 `std.core` Prelude 函数（`swap`、`allocArray` 单参默认构造与双参拷贝构造两个重载、`freeArray`）与指针扩展。第 4 层隐式 Prelude 仅开放 `WellKnownItems::isCorePreludeExport` 白名单中的 10 项（覆盖 `allocArray` 全部两个重载），不泄漏 `std.core.CharIterator` 等非 Prelude 公开声明（见 [`basic-prelude-reserved`](../../semantic/01-basic-concepts.md#basic-prelude-reserved)）。
   - **上层标准库并发模块**（`BootstrapMode::BuildingStdConcurrency`）：依据 [`std/README.md`](../../std/README.md)，`Mutex` / `MutexGuard` / `Atomic[T]` 归属上层标准库而非 `std.core`；`AtomicOpIntrinsic` 与 `MutexNativeIntrinsic` 仅在 `BootstrapMode::BuildingStdConcurrency` 模式下向其私有作用域注入。
5. **发布与按需恢复**：
   - 检查通过后写入 `.inkmeta`，保留已绑定的 `WellKnownItems` 表、私有字段身份与 `CheckedHirEvalBody`。普通包按 `BootstrapMode::Normal` 恢复 `std.builtin` + `std.core`（`BootstrapMode::NoCore` 仅恢复 `std.builtin`），复用前校验目标布局与依赖快照。
   - **上层标准库默认 `Map`（`[OPEN]`）**：`WellKnownItemKind::DefaultMapType` 仅在加载上层标准库时可选绑定；缺失时不报错，仅当源码触发无期望类型的字典字面量（[`type-stdlib-bridge`](../../semantic/02-types-and-conversions.md#type-stdlib-bridge)）时报告 [`INK-S0745`](diagnostics.md#表达式转换调用与控制流-ink-s0700)。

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

        // std.builtin 29 项软预声明 Special Form（按 DefId 识别，支持 from std.builtin import move as mv）
        TypeInfoSpecialForm,
        DeclShapeSpecialForm,
        IsUnmanagedSpecialForm,
        IsMovableSpecialForm,
        IsCopyConstructibleSpecialForm,
        IsCopyAssignableSpecialForm,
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
        PtrTakeFunc,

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

        // 可选上层标准库绑定（[OPEN] 规范路径待定）
        DefaultMapType,

        // 编译器提供的内部操作身份（与 hir::HirIntrinsicKind 协同映射，不暴露为普通 Prelude 函数；Runtime*Info 的 50 个方法由句柄身份与方法签名直接映射至 HirIntrinsicKind::RuntimeReflectOp）
        SliceFromRawParts,
        MutSliceFromRawParts,
        AttrInfoAsRecordIntrinsic,
        IndexUncheckedIntrinsic,
        CharFromU32Intrinsic,
        SwapIntrinsic,
        DefaultInitElementIntrinsic,
        CopyInitElementIntrinsic,
        FloatToStringIntrinsic,
        RawAllocArrayIntrinsic,
        RawFreeArrayIntrinsic,
        PtrByteOffsetIntrinsic,
        PtrAlignUpIntrinsic,
        AtomicOpIntrinsic,
        MutexNativeIntrinsic,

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

**核心语言项降低归属速查**

| 机制 | Sema 降低方式 | 规范出处 |
| --- | --- | --- |
| `slice` / `mut_slice` / `string` 字段访问 | 按已绑定私有字段 `DefId` 映射到 `hir::SemType` 原生槽位，跨模块源码直接访问仍报 [`INK-S0230`](diagnostics.md#名称解析作用域与可见性-ink-s0200) | [`type-builtin-representation`](../../semantic/02-types-and-conversions.md#type-builtin-representation) |
| `getUnchecked` | 调用 `IndexUncheckedIntrinsic`，共用元素定位逻辑保留 `usize` 下标与可写性；`ComptimeEvaluator` 仍执行当前视图长度检查 | [`getUnchecked`](../../std/core.md#无检查借用) |
| `char.fromU32` | 调用 `CharFromU32Intrinsic` 执行 Unicode 标量校验并构造 `optional[char]`，不经 `cast[char](u32)` | [`char.fromU32`](../../std/numeric.md#字符构造) |
| `swap` | 运行期降低为按位槽交换内建，编译期按槽位身份交换 | [`swap`](../../std/memory.md#槽位交换) |
| `allocArray(len)` / `allocArray(len, val)` / `freeArray(arr)` | 底层缓冲经 `RawAllocArrayIntrinsic` / `RawFreeArrayIntrinsic`（`HirIntrinsicKind::RawAllocArray` / `RawFreeArray`）分配与释放，在 [`ComptimeAllocTable`](comptime.md#arch-sema-comptime) 中与 `RawBuffer` 严格区分 `DynamicArray` 种类以校验配对释放；单参循环体调用 `DefaultInitElementIntrinsic` 按元素槽就地递归默认构造（覆盖标量、数组、元组与 `#[nonmovable]` 元素），双参循环体调用 `CopyInitElementIntrinsic` 以元素槽作为返回槽执行拷贝构造 | [`allocArray`](../../std/memory.md#动态堆数组) |
| `f32` / `f64` 的 `toString()` | 调用 `FloatToStringIntrinsic`，运行期与 `ComptimeEvaluator` 共享同一最短精确往返十进制算法（如 Dragonbox/Ryu） | [`浮点数格式`](../../std/formatting.md#浮点数格式) |
| 单槽指针内建方法（`addr`、`fromAddr`、`add`） | `addr()` / `fromAddr` 降低为 `HirCastKind::PtrToAddr` / `AddrToPtr`；`add` 降低为 `HirIntrinsicKind::PtrAdd`（在 `--no-core` 下亦可用） | [`type-builtin-compound`](../../semantic/02-types-and-conversions.md#type-builtin-compound) |
| `std.core` 指针扩展（`byteOffset`、`alignUp`） | 由 `std.core` 公开 `extend` 提供，内部经 `PtrByteOffsetIntrinsic` / `PtrAlignUpIntrinsic` 降低；启用 `--no-core` 时不自动注入 | [`core.md`](../../std/core.md#指针运算) |
| 上层标准库 `Mutex` / `MutexGuard` / `Atomic[T]` | 通过 `MutexNativeIntrinsic` 与 `AtomicOpIntrinsic` 降低为宿主平台锁原语与 LLVM 原子指令（具体并发内存序属 [`basic-exec-order`](../../semantic/01-basic-concepts.md#basic-exec-order) `[OPEN]` 待定项）；编译期调用按规范禁止并报错 | [`互斥锁`](../../std/memory.md#互斥锁)、[`原子值`](../../std/memory.md#原子值) |
| 范围、`for-in`、集合字面量、用户 `cast` | 由 [`ProtocolDesugarer`](check.md#arch-sema-desugar) 经 `WellKnownItems` 脱糖为常规 HIR 构造与调用 | [`type-builtin-range`](../../semantic/02-types-and-conversions.md#type-builtin-range)、[`iter-for-in`](../../semantic/05-expressions-and-flow.md#iter-for-in)、[`op-collection-literal`](../../semantic/05-expressions-and-flow.md#op-collection-literal) |

> [!NOTE]
> **当前仓库基础库前置补齐项**：实施 Sema 前须同步完成两项既有代码前置扩展：① [`src/std/builtin.ink`](../../../src/std/builtin.ink) 目前仅包含 `optional[T]`，需补齐 `slice`/`mut_slice`/`string`、编译期枚举与反射结构体定义以供自举验证；② [`core::IntegerBits`](../../../src/include/ink/core/numeric/integer_bits.h) 当前仅提供私有构造与静态工厂，需补充默认构造及 256 位有符号补码算术、移位、按位与比较接口，供 [`UntypedNumericEvaluator`](check.md#arch-sema-typecheck) 与 [`ComptimeValue`](comptime.md#arch-sema-comptime) 直接复用。

---

### arch-sema-config

**语义与编译期资源上限配置（`config.def` 唯一注册源与可改写 `ConfigManager`）** `[DONE]`

本节是 [`core::ConfigManager`](../../../src/include/ink/core/config/config_manager.h) 扩展与语义资源上限配置的唯一事实来源（SSOT）。在 [`src/include/ink/core/config/config.def`](../../../src/include/ink/core/config/config.def) 注册下表五项上限（当前源码尚未添加），并同步对 `core::ConfigManager` 实施两项基础设施扩展：

1. **支持运行期改写（Override 表）**：在静态 `core::ConfigManager` 中新增进程级可改写覆盖层 `setOverride<Kind>(Value)`、`clearOverride<Kind>()` 与 `clearAllOverrides()`，读取优先级固定为**运行期改写项 > 环境变量 > `config.def` 默认值**，供命令行入口（[`inkc`](../codegen/driver.md#arch-codegen-driver)）写入解析后的 CLI 选项，也便于单元测试覆写上限而无需污染进程环境变量。
2. **补充 64 位无符号读取接口**：新增 `core::ConfigManager::getUInt64<Kind>()`，确保 `ComptimeMaxSteps`、`ComptimeMaxHeapBytes` 与 `ComptimeMaxHeapSlots` 在 32 位宿主上也不会因 `std::size_t` 截断。

| 配置键（`config.def`） | 环境变量 | 建议默认值 | 消费者与计数器 | 超限诊断码 |
| --- | --- | --- | --- | --- |
| `ComptimeMaxSteps` | `INK_COMPTIME_MAX_STEPS` | `1000000` | [`ComptimeEvaluator`](comptime.md#arch-sema-comptime) 执行步数（含 `comptime for` 展开步） | [`INK-S0920`](diagnostics.md#编译期求值反射与封口-ink-s0900) |
| `ComptimeMaxCallDepth` | `INK_COMPTIME_MAX_CALL_DEPTH` | `256` | [`ComptimeEvaluator`](comptime.md#arch-sema-comptime) 活动调用栈帧深度 | [`INK-S0921`](diagnostics.md#编译期求值反射与封口-ink-s0900) |
| `ComptimeMaxHeapBytes` | `INK_COMPTIME_MAX_HEAP_BYTES` | `67108864`（64 MiB） | [`ComptimeAllocTable`](comptime.md#arch-sema-comptime) 存活有布局堆字节数 `LiveHeapBytes` | [`INK-S0922`](diagnostics.md#编译期求值反射与封口-ink-s0900) |
| `ComptimeMaxHeapSlots` | `INK_COMPTIME_MAX_HEAP_SLOTS` | `1048576` | [`ComptimeAllocTable`](comptime.md#arch-sema-comptime) 存活纯编译期逻辑槽数 `LiveHeapSlots` | [`INK-S0923`](diagnostics.md#编译期求值反射与封口-ink-s0900) |
| `TemplateMaxInstantiationDepth` | `INK_TEMPLATE_MAX_INSTANTIATION_DEPTH` | `128`（规范下限 ≥ 128） | [`TemplateInstantiator`](generics.md#arch-sema-generics-instantiate) 模板递归实例化栈深 | [`INK-S0640`](diagnostics.md#泛型与单态化-ink-s0600) |

```cpp
namespace ink::sema
{
    struct SemaConfigLimits
    {
            std::uint64_t ComptimeMaxSteps = 1'000'000ULL;
            std::uint32_t ComptimeMaxCallDepth = 256U;
            std::uint64_t ComptimeMaxHeapBytes = 64ULL * 1024ULL * 1024ULL;
            std::uint64_t ComptimeMaxHeapSlots = 1'048'576ULL;
            std::uint32_t TemplateMaxInstantiationDepth = 128U;

            // 从静态 core::ConfigManager 读取当前生效值（运行期改写 > 环境变量 > config.def 默认值）。
            static SemaConfigLimits loadFromConfig();
    };
} // namespace ink::sema
```

---

### arch-sema-target

**目标平台查询扩展与底层运行期错误映射** `[DONE]`

[预处理目标环境](../../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond)、[前端内存布局](../../semantic/09-layout-and-ffi.md#ffi-aot-vm-boundary)与[外部符号修饰](../../semantic/09-layout-and-ffi.md#ffi-link-symbol)统一查询 [`ink::target::TargetContext`](../../../src/include/ink/target/target_context.h)。本节是 `TargetBackend` 归属与平台外部符号修饰规则的唯一事实来源（SSOT）。

| 用途 | 现有 `TargetContext` 接口 | 计划补充 |
| --- | --- | --- |
| 目标平台与执行后端 | `arch()`、`os()` | 在 `ink::target` 中新增全局唯一的 `TargetBackend`（`AOT` / `InkVM`）枚举（供 `frontend`/`sema`/`inkmeta`/`codegen` 共用）并内嵌于 `TargetContext::backend()`，将执行后端从 `TargetArch` 解耦，同时将 `TargetContext::inkVM(...)` 重构为显式接收 `(TargetOS, TargetArch)` 并置 `TargetBackend::InkVM`；下游 `codegen` 不再另行携带冗余后端标志；`TargetArch` 补齐 `RiscV32`、`RiscV64` |
| 整数与指针宽度 | `pointerWidth()`、`pointerByteWidth()`、`functionPointerByteWidth()`、`cIntBitWidth()`、`cIntByteWidth()` | `pointerWidth()` 直接定型 `isize` / `usize` 位宽 |
| 对齐与填充 | `integerAlignment(...)`、`floatAlignment(...)`、`pointerAlignment()`、`functionPointerAlignment()` | 修正非本机模式下 Windows x86-32（MSVC ABI）与 `RiscV32`（ILP32 psABI）的 64 位整数与 `f64` 对齐为 8 字节（不得钳制为 4 字节指针宽度）；新增 `maxAlignment()` 查询目标支持的最大 `#[align(N)]` 值，新增 `supportsOverAlignedByValCAbi(std::uint64_t Align)` 校验 C ABI 过对齐聚合传值（[`layout-repr-c`](../../semantic/09-layout-and-ffi.md#layout-repr-c)） |
| 调用约定与 C 变参 | `isVariadicCapableCallingConvention(...)`、`supportsCallingConvention(...)`、`supportsCVariadic()`、`supportsVariadicCallingConvention(...)` | 在 `target::CallingConvention` 中补齐 `CallingConvention::Ink`（与 `hir::AbiKind::Ink` 对应）；结合 `backend()` 判定目标支持范围 |
| 外部平台符号修饰 | — | 新增 `decorateExternalSymbol(std::string_view RawName, CallingConvention Conv, bool IsFunction, std::uint32_t Win32ParamStackBytes) const`（`CallingConvention::Ink` 原样返回；Mach-O 加 `_` 前缀，ELF 保留基础名，Windows x86-32 C 变量及 `"C"`/`"cdecl"` 函数加 `_`、`"stdcall"` 用 `_name@N`、`"fastcall"` 用 `@name@N`，Windows x86-64 C 变量及 `"C"`/`"cdecl"` 保留基础名，Windows x86-32/x86-64 `"vectorcall"` 均用 `name@@N`，均不含 LLVM `\01` 前缀；`Win32ParamStackBytes` 由 [`hir::computeWin32ParamStackBytes`](../hir/types.md#arch-hir-types) 计算），供 [`FfiSymbolConflictChecker`](emission.md#arch-sema-emission) 与 [`SymbolMangler`](types.md#arch-sema-mangler) 共同调用，消除跨层依赖反转 |

**调用约定与 C 变参降低边界**

1. Sema 在 [`FfiValidator`](types.md#arch-sema-layout-ffi) 校验调用约定字符串后查询 `TargetContext`；当前目标或后端不支持时报告 [`INK-S0461`](diagnostics.md#类型布局与-ffi-ink-s0400) 或 [`INK-S0463`](diagnostics.md#类型布局与-ffi-ink-s0400)。
2. [`TypeChecker`](check.md#arch-sema-typecheck) 在构建 `HirCallExpr` 前为 [C 变参提升](../../semantic/09-layout-and-ffi.md#ffi-c-variadic)插入显式 `HirCastExpr`（窄于 C `int` 的有符号整型符号扩展至 C `int`、`bool`/窄无符号整型零扩展至 C `int` 或 `unsigned int`、`f32` 无损提升至 `f64`、FFI 安全 `enum` 按其底层整数存储类型执行对应整型提升）。

**InkVM 诊断与指令映射**

| 语言规则 | 降低目标 |
| --- | --- |
| [确定性运行期陷阱](../../semantic/03-memory-and-ownership.md#escape-ub-contract) | [`VMExecutionFailed`](../../../src/include/ink/core/diagnostic/diagnostic_user.def) |
| [浮点到整型饱和转换](../../semantic/02-types-and-conversions.md#conv-cast) | 目标需降级为饱和转换（注意：现行 [`InkVMInstrInfo.td`](../../../src/lib/backend/llvm_inkvm/InkVMInstrInfo.td) 中 `F64tosi64rr` / `F64toui64rr` 仅匹配非饱和 `fp_to_sint` / `fp_to_uint`，需按 [`codegen/README.md`](../codegen/README.md#arch-codegen) 补齐饱和展开或独立饱和操作码，窄目标整型另按 [`conv-cast`](../../semantic/02-types-and-conversions.md#conv-cast) 钳制到对应位宽上下界） |
| [有符号整型除余](../../semantic/02-types-and-conversions.md#arith-int-div-rem) | [`Sdiv64rrr` / `Srem64rrr`](../../../src/include/ink/backend/vm/instruction/opcode.def) |
| [浮点比较](../../semantic/02-types-and-conversions.md#arith-float) | [`Fcmp64o*` / `Fcmp64unerrr`](../../../src/include/ink/backend/vm/instruction/float_compare.def) |
