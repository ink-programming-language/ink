# `.inkmeta` 逻辑记录模式、序列化与按需加载

- **源码路径**：`src/include/ink/inkmeta/`（`entity_ref.h`、`package_metadata_store.h`、`inkmeta_module_provider.h`、`inkmeta_serializer.h`、`dependency_verifier.h`）、`src/lib/inkmeta/`
- **二进制容器格式**：见 [`format.md`](format.md#arch-inkmeta-format)

---

### arch-inkmeta-container

**逻辑分区与核心记录模式** `[DONE]`

每个包的记录按 [标准分区注册表](format.md#arch-inkmeta-format)组织：

| 分区 | 主要记录 | 读取入口 |
| --- | --- | --- |
| `Manifest` | 包规范名、构建快照 UUID、工具链与语义版本、预处理目标环境输入、依赖包列表、资源根基准和配套代码产物哈希 | 打开包、校验目标与依赖适用性 |
| `Modules` | 模块路径树、叶文件/目录属性、导入边、`LexicalScope` 树与各模块索引根 | 解析导入路径与子模块消歧 |
| `Names` | 去重 UTF-8 字符串、原始字节块、各作用域同名候选桶 `NameBucket`、模块可见 `extend` 索引 | 名称查找、扩展方法发现 |
| `Decls`、`Types` | 声明头、函数/变量详情、签名、规范类型、名义类型成员表、`InstanceTypeRef` 实例引用与闭包捕获槽 | 名称绑定、类型检查、编译期反射 |
| `Layouts`、`Symbols` | 具体字节布局、类虚表、静态接口表、接口二分索引、外部/跨模块机器符号、ODR 校验摘要和 `#[init]` 启动钩子 | 字段寻址、代码生成与链接检查 |
| `Templates`、`Bodies` | 模板参数与约束、模板展开骨架、第一阶段名称绑定表、模板 AST 子树 `TemplateAstBody` 与具体可求值函数体 `CheckedHirEvalBody` | 泛型单态化、默认实参代换、跨包 `comptime` 求值 |
| `Fragments`、`Origins` | `QuoteTemplate`、已构造 `Code[Kind]`、插值槽、条件裁剪前 Token 起源、文件行起始偏移表与 `HygieneContext` | 代码片段拼接、卫生还原、跨文件诊断 |
| `Attributes`、`Values` | 属性定义、已挂载属性状态、驻留常量图 `ConstVal`、静态物化初值与纯编译期只读槽 | 属性反射查询、常量折叠、全局变量物化 |
| `Dependencies` | 声明/签名/函数体/布局的内容版本号、查询依赖图、沙箱外部文件 SHA-256 记录和目标产物符号依赖 | 增量编译缓存复验与失效传播 |

下列字段表描述架构投影及其唯一落盘顺序，发布和读取须先满足[必需特性与发布](format.md#必需特性登记)的条件。组合符号按[正文编码](format.md#arch-inkmeta-wire)解释。名称桶只返回候选，重载决议按需解码签名，胜出后再读取链接信息或求值体。`Str`、`Blob`、`Ty`、`Inst`、`Val`、`Syn`、`Src` 和 `Scope` 为引用别名，`Ent` 为[跨包声明引用](#arch-inkmeta-identity)。

```text
Str = @Utf8String
Blob = @ByteStorage
ByteStorage = RawByteBlob / ChunkedByteBlob
Ty = @CanonicalType
Inst = @InstanceTypeRef
Val = @Value
Syn = @StandaloneSyntaxExpr
FragmentRef = (Id,@ConstructedCodeFragment)
AttrSlotRef = (Id,@AttrRecordSlot)
Src = @TokenOrigin
Scope = @LexicalScope
Ent = EntityRef
Method = (Ent,?Inst)
Detail = FunctionDetail / VarDetail / ExtendDetail / TypeAliasDetail / EnumVariantDetail / NominalTypeDetail / AttributeDefRecord / DecoratorDefRecord / ParamDetail
Value = ConstScalarOrString / ConstAggregateOrUnion / ConstMetaHandle / ConstSymbolicPtrOrSlice
PackageManifest { PackageNameStr:Str PackageSemVer:S BuildUuid:Id ToolchainVer:S SemanticsVer:S TypeKeyVer:N TableAbiVer:N InkCallAbiVersion:N BootstrapMode:E TargetArch:E TargetOS:E TargetBackend:E AbiEnvironment:S AbiFlags:[S] PointerBits:N CIntBitWidth:N SupportsCVariadic:B MaxAlignment:U ByteOrder:E PreprocEnvDigest:?H EffectiveFeatures:[(S,B)] ComptimeFileRequest:(B,B) ResourceRootBaseStr:Str ModuleHeaderRefs:[@ModuleHeader] DepPackageRefs:[@DependentPackage] ArtifactRefs:[@CompanionArtifact] GlobalAllocatorRef:?(@ModuleHeader,Ent,?Inst) WellKnownItemsRef:?@WellKnownItemsRecord Coverage:DefinitionCoverage }
DefinitionCoverage { SharedKeys:[(E,X)] StartupHosts:[(X,N)] }
DependentPackage { PackageNameStr:Str PackageSemVer:S BuildUuid:Id IsDirect:B ResourceRootRelPathStr:?Str }
CompanionArtifact { ArtifactPathStr:Str ArtifactKind:E ContentSha256:H RequiredMachineFeatures:[S] RelocModel:S RequiredCompilerSupport:[(Str,X)] NativeImports:[NativeProviderBinding] }
NativeProviderBinding { FinalSymbolName:S Kind:E Library:S }
WellKnownItemsRecord { BoundItemPairs:[(E,Ent)] }
ModuleHeader { CanonicalPathStr:Str IsConcreteModule:B IsDirectoryMod:B RootScopeRef:?Scope RootScopeMark:?N ChildModuleRefs:[@ModuleHeader] ImportEdgeRefs:[@ModuleImportEdge] ExportNameBuckets:[@NameBucket] ExtensionIndexRef:?@ModuleExtensionIndex StartupHookRefs:[@StartupInitHook] DynamicGlobalInitRef:?@ModuleDynamicGlobalInit SourceFileRefs:[@SourceFileLineTable] }
ModuleImportEdge { TargetModulePathStr:Str ModuleDepKind:E OriginRef:Src }
LexicalScope { ParentScopeRef:?Scope OwnerModulePathStr:Str ScopeKind:E OwnerDeclRef:?Ent IsLocalValueBarrier:B AllowOuterComptimeConstOnly:B AllowOuterComptimeVarRead:B ForbidsSelfUse:B ForbidsSelfRedecl:B HasDependentBaseOrTarget:B BoundSelfTypeRef:?Ty CurrentOrder:N CurrentSegmentScopeMark:?(Id,N) ImportedAliases:[(Str,Str,Src)] NamespaceTreeNodes:[(Str,?N,?Str,B,?Src)] SymbolEntries:[(Str,Ent,N,@HygieneContext,F8)] PendingExpansionRefs:[@PendingExpansion] }
Utf8String = S
RawByteBlob = X
ChunkedByteBlob { ByteLength:U Chunks:[@RawByteBlob] }
NameBucket { ScopeRef:Scope NameStr:Str CandidateDeclRefs:[Ent] HiddenDeclPresenceFlags:F8 }
ModuleExtensionIndex { OwnerModuleRef:@ModuleHeader OwnedPublicExtendDeclRefs:[Ent] }
DeclHeader { StableDeclKeyBytes:X OwnerDeclRef:?Ent LexicalScopeRef:Scope Kind:E NameStr:?Str Visibility:E IsStatic:B IsComptime:B IsAsync:B IsGenerator:B IsTemplate:B IsOpaqueFfi:B IsSynthesized:B ExpandedOrder:N InheritedAllowLintMask:F64 HygieneRef:@HygieneContext BodyHygieneRef:?@HygieneContext OriginRef:Src InstantiationHostInfo:?(Str,Ent,Inst) AppliedAttrRefs:[@AppliedAttrRecord] DetailRef:?@Detail TemplateRef:?@TemplateHeaderRecord SymbolRef:?@RuntimeSymbol ContentVersion:F64 }
FunctionDetail { SignatureRef:@SignatureDetail ExplicitInterfaceTypeRef:?Ty ExplicitInterfaceSyntaxRef:?Syn HasBody:B IsVirtual:B IsOverride:B IsFinal:B IsAbstract:B IsComptimeOnly:B IsNoReturn:B IsExternAbi:B WrapLayerDepth:N SynthLifecycleTag:E EvalBodyRef:?@CheckedHirEvalBody WrapperOriginalDefRef:?Ent NestedLocalEvalBodyRefs:[(Ent,?Inst,N,E,@CheckedHirEvalBody)] }
SignatureDetail { ReceiverMode:E SelfParamTypeRef:?Ty ParamRefs:[@ParamDetail] ParamsCodeFragmentRef:?FragmentRef ReturnTypeRef:?Ty ReturnTypeSyntaxRef:?Syn Abi:E Spelling:E IsCVariadic:B CanonicalSigRef:?@CanonicalFuncSig }
ParamDetail { NameStr:?Str IsAnonymous:B IsForward:B IsPack:B TypeRef:?Ty TypeSyntaxRef:?Syn DefaultExprBodyRef:?Syn DefinitionScopeRef:Scope Phase1BindingTableRef:?@Phase1BindingTable OriginRef:Src }
VarDetail { TypeRef:?Ty TypeSyntaxRef:?Syn DirectFieldOrdinal:?N ExplicitAlign:U IsConst:B IsMutable:B IsMutableAttr:B IsStatic:B IsComptime:B HasInteriorMutability:B InitKind:?E NeedsExitDestructor:?B DefaultExprBodyRef:?Syn DefinitionScopeRef:Scope Phase1BindingTableRef:?@Phase1BindingTable MaterializedValueRef:?Val ComptimeConstValueRef:?Val DynamicInitBodyRef:?@CheckedHirEvalBody }
ExtendDetail { OwnerModulePathStr:Str TargetPatternNodes:[Pattern] TargetTypeSyntaxRef:Syn ConcreteTargetTypeRef:?Ty StructuralTargetKeyBytes:X TemplateHeaderRef:?@TemplateHeaderRecord MemberDeclRefs:[Ent] }
Pattern { HeadKind:E BitWidth:N IsConstQual:B Abi:E FuncSpelling:E IsCVariadic:B CodeKind:E TargetNominalEntityRef:?Ent ParentNodeIndex:?N TemplateParamIndex:?N IsPackElement:B FoldedArrayOrValueConstRef:?Val ChildStart:N ChildCount:N }
TypeAliasDetail { AliasedExprBodyRef:Syn DefinitionScopeRef:Scope Phase1BindingTableRef:?@Phase1BindingTable ResolvedTargetTypeRef:?Ty }
EnumVariantDetail { EnumTypeRef:Ty HasExplicitExpr:B DiscriminantExprBodyRef:?Syn IsSigned:B SignedOrUnsignedBits:X }
CanonicalType { SemKind:E Flags:[E] BitWidth:N IsConstQual:B IsComptimeLambda:B CodeKind:E ElemTypeRef:?Ty ArrayLen:U TupleElemRefs:[Ty] CanonicalFuncSigRef:?@CanonicalFuncSig NominalDeclEntity:?Ent InstanceRef:?Inst ClosureCaptureDetailRef:?@ClosureCaptureDetail LayoutRef:?@ConcreteTypeLayout }
CanonicalFuncSig { Abi:E Spelling:E IsCVariadic:B ReceiverTypeRef:?Ty ParamTypeRefs:[Ty] ReturnTypeRef:Ty }
NominalTypeDetail { NominalKind:E MemberScopeRef:Scope DirectBaseTypeRef:?Ty DirectParentInterfaceRefs:[Ty] AllInterfaceRefs:[Ty] EnumTagTypeRef:?Ty DirectFieldStartIndex:N FieldMetaEntries:[FieldMeta] StaticMemberDeclRefs:[Ent] NestedTypeDeclRefs:[Ent] MemberTypeAliasDeclRefs:[Ent] VariantDeclRefs:[Ent] MethodDeclRefs:[Ent] CompleteInitHookRefs:[Method] CopyCtorRef:?Method CopyAssignRef:?Method MoveAssignRef:?Method LayerDeinitRef:?Method DropInPlaceRef:?Method VTableRef:?@ClassVTable InterfaceTableRefs:[@StaticInterfaceTable] InterfaceIndexRef:?@InterfaceIndex LifecycleFlags:[E] ExpandedBaseSyntaxRefs:[Syn] }
FieldMeta { FieldDef:Ent OwnerType:Ty Name:Str FieldType:Ty ExplicitAlign:U IsConst:B IsRef:B IsMutableAttr:B }
ClosureCaptureDetail { CaptureFieldEntries:[(Str,Ty,B,B,B)] }
ConcreteTypeLayout { LayoutState:E ByteSize:U ByteAlign:U RequiredAlign:U IsPacked:B IsReprC:B EnumStorageTypeRef:?Ty FieldLayoutEntries:[FieldLayoutEntry] }
FieldLayoutEntry { FieldDef:?Ent OwnerType:?Ty Name:Str DirectFieldOrdinal:N FieldType:Ty ByteOffset:U ByteSize:U EffectiveAlign:U IsConst:B IsRef:B IsMutableAttr:B }
ClassVTable { ClassTypeRef:Ty VirtualIntroRefs:[Method] MethodSlots:[Method] ImplementedInterfaceRefs:[Ty] }
StaticInterfaceTable { ImplTypeRef:Ty InterfaceTypeRef:Ty DirectParentInterfaceRefs:[Ty] MethodSlotEntries:[(Ent,?Inst,B,?Ty)] }
InterfaceIndex { TargetTypeRef:Ty SortedEntries:[(Ty,F64,X,@StaticInterfaceTable)] }
RuntimeSymbol { EntityRef:Ent OptionalInstanceRef:?Inst SymbolKind:E MachineLinkageKind:E FfiDirection:E RawSymbolNameStr:?Str MangledSymbolNameStr:Str SymbolTypeRef:Ty ClosureTypeRef:?Ty IsReadonly:?B IsReadonlySection:B IsGlobalAllocator:B }
GeneratedLinkSymbol { FinalSymbolNameStr:Str DefinitionKey:X ProviderRole:E SymbolKind:E PhysicalContract:X OriginRef:Src }
CompactSymbol { MangledSymbolNameStr:Str CanonicalPayload:Blob OriginRef:Src }
OdrVerificationDigest { EntityKind:E CanonicalTargetKeyBytes:X ContentDigest:H StructuralSummaryBytes:X OriginRef:Src }
StartupInitHook { CanonicalModulePathStr:Str HookEntityRef:Ent MangledHookSymbolStr:Str Priority:I ExpandedOrder:N }
ModuleDynamicGlobalInit { CanonicalModulePathStr:Str MangledModuleDynamicInitSymbolStr:Str Entries:[DynamicInitEntry] }
DynamicInitEntry { TargetDeclRef:Ent InstanceKey:?Inst ExpandedOrder:N TargetPath:[N] }
StaticExitRegistration { TargetDeclRef:Ent InstanceKey:?Inst CanonicalModulePathStr:Str OrderGroup:E OwnerPath:X Ordinal:N StorageSymbolStr:Str DropSymbolStr:Str }
InstanceStartup { CanonicalModulePathStr:Str HostPathBytes:X Actions:[InstanceAction] }
InstanceAction { TargetDeclRef:Ent ExpandedOrder:N MangledActionSymbolStr:Str Priority:?I }
AttributeDefRecord { OwnerDeclRef:Ent BuiltinKind:E TargetMaskByScope:[[E]] IsRepeatable:B RawIdentifierArgs:B Retention:E TemplateHeaderRef:?@TemplateHeaderRecord CompanionRecordStructEntityRef:?Ent MetaRecordTypeRef:?Ty }
AppliedAttrRecord { AttrEntityRef:Ent OptionalAttrInstanceRef:?Inst BuiltinKind:E Retention:E IsEvaluated:B MountOrdinal:N RawAstItemRef:?Syn EvaluatedArgValueRefs:[Val] RawLintNameStrs:[Str] AttrRecordSlotRef:?AttrSlotRef MaterializedRuntimeTagValRef:?Val OriginRef:Src }
DecoratorDefRecord { OwnerDeclRef:Ent Role:E IsTemplate:B TargetMaskByScope:[[E]] TemplateHeaderRef:?@TemplateHeaderRecord FirstParamTypeRef:?Ty ReturnTypeRef:?Ty SignatureRef:@SignatureDetail EvalBodyRef:?@CheckedHirEvalBody NestedLocalEvalBodyRefs:[(Ent,?Inst,N,E,@CheckedHirEvalBody)] }
PendingExpansion { ContainerDeclRef:Ent ExpansionKind:E SyntaxBodyRef:@SyntaxBody AstNodeOrdinal:N VisibleFromOrder:N OriginRef:Src HygieneRef:?@HygieneContext }
ItemContentVersion { TargetEntityRef:Ent HeaderHash64:F64 SignatureHash64:F64 BodyHash64:F64 TemplateHash64:F64 LayoutHash64:F64 }
QueryResultDepRecord { ConsumerQueryKey:Key Edges:[(Key,F64)] Probes:[(Str,?Str,E,B,F64)] FileDeps:[@ExternalFileDepRecord] Complete:B }
Key { Kind:E TargetDef:?Ent TargetType:?Ty InstanceKey:?Inst QueryingModule:?Str TemplateDefModule:?Str SubOpCode:?E Body:?(Ent,?Inst,N,E) }
ExternalFileDepRecord { BaseModulePathStr:Str ConsumingModulePathStr:Str SourcePackageStr:Str ExecutingPackageStr:Str RawPathStr:Str ReadKind:E BaseDirRelStr:Str ResolvedCanonicalPathStr:?Str ReadSucceeded:B ContentSize:U ContentSha256:?H }
ArtifactSymbolDepRecord { TargetArtifactPathStr:Str MangledSymbolStr:Str ExpectedContentHash64:F64 }
BuildInputs { SourceFiles:[(Str,H)] PackageRoots:[(Str,Str)] SessionOptions:[(S,S)] PackageFileAccess:[(S,B,B)] LintOverrides:[(S,E)] Limits:[(S,U)] Backend:BackendBuildKey Warnings:?[SemanticWarning] Complete:B }
SemanticWarning { Kind:E Site:?WarningSite Arguments:[WarningArg] Related:[(E,?WarningSite,[WarningArg])] }
WarningSite = (@SourceFileLineTable,U,U)
WarningArg = (E,WarningValue)
WarningValue = Boolean(B) | Signed(I) | Unsigned(U) | Character(N) | Text(Blob) | Context(E)
BackendBuildKey { OptLevel:S DebugInfo:E RelocModel:S CodeModel:S BackendVersion:S Cpu:S Features:[S] NativeProviders:[NativeProviderBinding] }
```

**内嵌字段约定**

- `LexicalScope` 三组元组依次是别名/模块路径/起源、路径段/父节点下标/终点模块路径/`IsAlias`/绑定起源、名称/声明/`VisibleFromOrder`/卫生上下文/绑定标志（位 0–4 依次为 `IsImported`、`IsWildcardImport`、`IsValueBinding`、`IsComptimeConst`、`IsComptimeVar`，其余位为 0）。`ModuleHeader.IsConcreteModule == false` 表示无 `mod.ink` 的空中间目录节点（此时 `RootScopeRef` 与 `ExtensionIndexRef` 为空）。`HiddenDeclPresenceFlags` 的位 0、1 分别表示 `HasPrivateDecl` 与 `HasInitHook`，其他位为 0。`WellKnownItemsRecord` 的标签取 [`WellKnownItemKind`](../sema/session.md#arch-sema-core-items)。`AttributeDefRecord` 与 `DecoratorDefRecord` 的 `TargetMaskByScope` 固定含 3 项，依次对应 `TopLevel`、`Member`、`Local` 作用域的允许目标列表。
- `ParamDetail.TypeRef` 保存[逻辑形参](../sema/session.md#arch-sema-session)。每份定型的 `SignatureDetail` 必须引用 `CanonicalFuncSig`，后者逐项保存 [`SemFuncSig::Params` 的物理类型](../hir/types.md#arch-hir-types)。按[实例键](#arch-inkmeta-template)逐项交叉验证。接收者独立保存，`ReceiverMode` 取 `None`、`ByValue`、`MutRef` 或 `ConstRef`。独立函数类型也只引用 `CanonicalFuncSig`。运行期调用按[目标 ABI 分类结果](../codegen/abi.md#目标-abi-分类结果)恢复约定，无需解码求值体。
- `LayoutState` 取 `NoAbiLayout`、`DependentPending` 或 `Computed`。`RequiredAlign` 随 [`TypeLayout`](../hir/types.md#arch-hir-types) 原值写入并按目标复核，不能从 `ByteAlign` 或某一字段的 `EffectiveAlign` 反推。`FieldLayoutEntry` 完整保留字段声明（元组元素与闭包捕获可为空）、声明宿主类型、字段名、直接序号、字段类型、偏移、尺寸、有效对齐与 `IsConst`/`IsRef`/`IsMutableAttr`，以无损恢复 [`hir::FieldLayout`](../hir/types.md#arch-hir-types)。非泛型具体名义类型的虚表、静态接口表、二分接口索引与 `DropInPlace` 直接挂接在 `NominalTypeDetail`（泛型实例挂接在 `InstanceTypeRef`）。捕获元组为名称、类型、`IsConst`、`IsRef`、`IsMutableAttr`。`VariantDeclRefs` 对齐 `EnumVariants`。按[枚举定型与布局](../sema/types.md#arch-sema-layout-ffi)分别核对 `EnumTagTypeRef` 和 `EnumStorageTypeRef`。`EnumVariantDetail` 的有符号标记和小端位模式宽度取前者，后者仅在具有目标存储类型时填写。`LifecycleFlags` 为 [`NominalTypeInfo`](../hir/types.md#arch-hir-types) 为真的 `Has…` 字段名。协议入口和用户或合成标志须与[名义类型的实际方法](../sema/types.md#arch-sema-nominal-hierarchy)一致，只有拷贝回退时 `MoveAssignRef` 留空。`ClassVTable` 的 `VirtualIntroRefs` 与 `MethodSlots` 同下标，分别还原 [`hir::VTableLayout`](../hir/types.md#arch-hir-types) 的 `VirtualIntroDecls` 与 `MethodSlots`，`MethodSlotEntries` 依次保存 [`InterfaceMethodSlotEntry`](../hir/types.md#arch-hir-types) 的最终实现声明及实例键、采纳默认实现标志和来源接口。恢复时按[接口消歧](../../semantic/06-oop-and-interfaces.md#iface-disambig)复核共享实现组的最终入口和来源，不按可见候选删减父接口的物理槽或反射列项。`SortedEntries` 为接口类型、键哈希、完整键和表引用。
- `Dependencies` 的 `BuildInputs` 存在时占该区第 0 项且仅一条。`QueryResultDepRecord` 的采集结果按[依赖映射](#arch-inkmeta-dep-mapping)写入，适用范围见[增量缓存](#arch-inkmeta-reuse)。

**字段所属标签域**。每个 `E` 仅接受所选域的稳定项名。字段内已列明的封闭域和专用映射优先，其他字段按下表绑定。节点及内嵌成员用[字段表](format.md#arch-inkmeta-wire)记录的声明枚举。生成读写器时逐项检查单一归属、序列类型和可选性，未知标签、错误域或未定义的组合均拒绝。下表与所引定义只约束编码映射，不另行分配枚举值。

| 字段 | 域 |
| --- | --- |
| `PackageManifest` 中的枚举 | [`BootstrapMode`](../sema/session.md#arch-sema-config) 及[目标环境](../sema/session.md#arch-sema-target)的同名枚举，含 `ByteOrder` |
| `ArtifactKind`、`NativeProviderBinding.Kind` | [`CompanionArtifactKind` 与 `target::NativeProviderKind`](#核心类字段与接口) |
| `ModuleDepKind`、`ScopeKind` | [模块依赖](../sema/resolve.md#arch-sema-module-graph)和[词法作用域](../sema/resolve.md#arch-sema-name-resolve)的同名枚举 |
| `DeclHeader.Kind`、`NominalKind`、`Visibility`、`ExpansionPointKind` | [`SemDeclHeader` 与展开起源](../sema/session.md#arch-sema-session)中的 `SemDeclKind`（名义项取对应声明种类）、`frontend::ast::VisibilityKind` 和 `ExpansionPointKind` |
| 各处 `SynthLifecycleTag`、函数体键中同一分量、`InlineHint`、`InitKind` | [HIR 容器](../hir/nodes.md#arch-hir-containers)中的 `SynthLifecycleTag`、`InlineHintKind`、`GlobalInitKind`，包括嵌套体与缓存体引用 |
| `Pattern.HeadKind`、`SemKind`、`CanonicalType.Flags`、`Abi`、`Spelling` 或 `FuncSpelling`、`CodeKind` 或 `CodeSlotKind` | [类型与签名](../hir/types.md#arch-hir-types)的 `SemTypeKind`、`TypeFlags`、`AbiKind`、`frontend::ast::FuncTypeSpelling`、`frontend::ast::CodeSlotKind`。模式与[目标结构](../sema/types.md#arch-sema-extend)同域 |
| `RuntimeSymbol.SymbolKind`、`MachineLinkageKind` | 普通实体用[生成符号](#核心类字段与接口)的函数或数据种类，转发桩见[链接核验](#arch-inkmeta-link)。链接性取[发射计划](../sema/emission.md#arch-sema-emission)的同名枚举 |
| `BuiltinKind`、`Retention`、`TargetMaskByScope`、`DecoratorDefRecord.Role` | [属性定义](../sema/expand.md#arch-sema-attr-pipeline)的 `BuiltinAttrKind`、`AttrRetentionKind`、`MetaTarget` 项名及仅限内置项的语法扩展名，角色取 [`DecoratorRoleKind`](../sema/expand.md#arch-sema-decorators) |
| `PendingExpansion.ExpansionKind`、`SpecialFragmentKind`、`RawToken` 与分组中的标签 | [待展开项](#arch-inkmeta-template)指向的直接语法节点的稳定种类名、[片段](../sema/expand.md#arch-sema-quote-splice)的同名枚举、[原始 Token](#arch-inkmeta-fragments) 的各成员声明类型及 `QuoteDelimiterKind` |
| `Key.Kind`、`SubOpCode`、`Probes` 的种类、`LintOverrides` 的等级 | [查询](../sema/query.md#arch-sema-query)的 `QueryKind`、该行规定的操作枚举、`LookupProbeKind`，以及[告警配置](../sema/session.md#arch-sema-config)的 `LintOverrideLevel` |

### arch-inkmeta-dep-mapping

**查询依赖的磁盘映射** `[DONE]`

- 对[查询引擎转交后的依赖](../sema/query.md#arch-sema-query-dependencies)，`ConsumerQueryKey` 和 `Edges` 只编码普通查询键，后者逐项附所依赖的结果版本。`Key` 按[查询种类](../sema/query.md#查询种类与键定义)选取字段，模块写规范路径，`SubOpCode` 转回所属操作枚举名。适用时 `Body` 的四项依序投影 [`BodyLookupKey`](../sema/session.md#arch-sema-session) 的 `OwnerDef`、`InstanceKey`、`WrapLayerDepth` 与 `SynthTag`，存在[求值体](#arch-inkmeta-bodies)时与其键逐项核对。`NegativeNameProbe` 只能写入 `Probes`，不得在通用 `Key` 中省去名称后写出。
- [`ExtendValidate`](../sema/query.md#查询种类与键定义) 按该行区分声明校验与具体宿主校验。后者完整保存并复验 `TargetDef`、`TargetType`、`InstanceKey` 和 `QueryingModule` 中适用的分量及定义环境依赖。不能用声明已经校验或另一宿主的缓存代替本次结果。
- `Probes` 逐项对应 `LookupProbe` 的 `TargetModule`、`ProbedName`、`Kind`、`Found`、`ResultHash`。`Name` 和 `ExportName` 必须有名称，`Wildcard` 无名称，`Directory` 有名称时定位子项，否则指整个目录。名称按原拼写驻留，`NAME_None` 写空引用。负名称边须与目标路径、名称相同且未命中的 `Name` 或 `ExportName` 探测对应，写一次即可。读回按同一映射恢复探测，并由未命中的名称重建内存反向索引。禁止按模块或命中状态合并不同名称或不同种类的探测。
- `FileDeps` 引用各次实际执行的 [`ExternalFileDepEntry`](../sema/comptime.md#arch-sema-file-reads)，`ReadKind` 按 `FileReadKind` 编码，`SourcePackageStr` 和 `ExecutingPackageStr` 保存 `SourcePackage` 与 `ExecutingPackage` 的规范包名。按[权限映射](#arch-inkmeta-reuse)恢复对应的 `SourceAccess` 与 `ExecutionAccess`，不以消费模块代换实际执行包。同路径的不同调用来源、执行包与读取模式独立保留。缺失任一必要探测、版本或文件依赖证据时，不得置 `Complete`。采集时不能归属到查询的依赖按[复验规则](#arch-inkmeta-reuse)扩大失效范围。

**跨构建的结果版本**。只取已提交结果。用[规范字段映射](format.md#arch-inkmeta-wire)分别投影下列内容，以类别、完整键和相应内容组成确定性比较串。将声明、实例与类型的文件内引用替换为[完整键](#arch-inkmeta-identity)，模块用规范路径。局部节点、槽和引用图按规范遍历首次出现重新编号，保留共用关系。位置保留影响声明身份、查找、内建位置值或诊断的原文件、范围、裁剪前序号与展开链。排除版本字段自身、缓存状态、会话序号和分配地址。

- `ItemContentVersion` 按声明头及其有效属性与生成身份、签名及默认表达式与绑定、各具体体、模板参数与骨架及延迟语法、目标布局及分派表分项投影。同项多份结果按完整键排序。声明头的 `ContentVersion` 汇集这些分项的规范内容。关联声明按身份止步，读取其内容另记依赖。
- 每条查询边按 [`QueryKind`](../sema/query.md#arch-sema-query) 取实际输入分项、完整查询键和该种类的结果，包括生成的声明及次序、选中的重载、初始化分类与常量等。每个 `BodyLookupKey` 独立取体，不以宿主的汇总版本代替该边。探测按[采集的集合](../sema/query.md#arch-sema-query-dependencies)比较。代码符号按该实体的[完整契约与定义内容](#arch-inkmeta-link)比较。
- 上述 `F64` 是比较串的快速筛选值，沿用[类型键哈希](../sema/types.md#arch-sema-type-key)算法。与旧值相等时仍逐字节核对可还原的完整投影，或证明所用输入和依赖均来自同一已验证的不可变快照。对无法取回旧内容、缺少来源或缺少映射的结果保守重算，并传播失效。不得把内存候选版本序号写成持久版本。

---

### arch-inkmeta-identity

**记录引用与跨包身份恢复** `[DONE]`

| 范围 | 定位与恢复机制 |
| --- | --- |
| 文件内记录 | 按 [`LocalRef`](format.md#物理文件布局与定长表结构) 定位。解码缓存以 `(PackageFileId, LocalRef)` 为键 |
| 原包限定引用 | 按[所属文件校验](format.md#校验顺序)先解析 UUID 后检查原文件索引，本地转发记录不取得目标的所有权 |
| 跨包声明 | `EntityRef = (F16, @DeclHeader)` 或 `(F16, Str, Blob)`。首项 `DepPackageOrdinal` 为 0 时使用前式，本包直接寻址。非零时使用后式，按序号减一索引 `PackageManifest.DepPackageRefs`，核对构建代，再以定义模块规范路径和 `StableDeclKeyBytes` 查原包声明索引 |
| 具体泛型实例 | 分别解析原模板 `EntityRef` 和每个规范实参 `GenericArg`，按 [`InstanceTypeRef`](#arch-inkmeta-template) 恢复。**实例的类型身份始终归属模板定义包**，即使该实例记录存放在调用方包 B 的 `.inkmeta` 中 |
| 当前编译会话 | `PackageMetadataStore` 将不同 `.inkmeta` 文件解码出的同一声明或同一规范类型映射到同一个会话级 `hir::DefId` 与 `hir::TypeId` |

`DeclHeader.StableDeclKeyBytes` 由 [`TypeKeyEncoder::encodeStableDeclKey`](../sema/types.md#arch-sema-type-key) 生成。写 `V S L(D) S S L(P) N`。首字节 `V` 与[实例键](../sema/types.md#arch-sema-type-key)共用当前类型键版本。其余组件的格式、模块路径、宿主选择与展开点取自 [`ffi-type-key`](../../semantic/09-layout-and-ffi.md#ffi-type-key)。此处只补充声明索引需要的字段，不能把声明键当作 `TypeKey`。

1. 前两项写定义模块及从外到内的词法宿主，不含目标本身。声明索引定位模板原声明，各普通宿主层省略特化信息（实参和模式序列均为空）。[实例私有产物](../../semantic/08-comptime-and-metaprog.md#meta-instantiation-output)及其成员保留固有的 `0C` 和完整生成宿主实例层。使用声明的具体实例另以 [`InstanceTypeRef`](#arch-inkmeta-template) 表达。
2. 后两串分别写 [`SemDeclKind`](../sema/session.md#arch-sema-session) 的枚举项名及展开名，无名写空。`L(P)` 写该目标的 `DeclOrigin.ExpansionChain`，再追加引入关键字的原始位置（产物序号为 0）。无关键字的声明取引入名称或表达式的首 Token。无源码的合成项沿用生成源的定位，没有生成源时只保留展开链。`DeclHeader.OriginRef` 按[前端声明引入位置](../frontend/parser.md#arch-frontend-decl-origin)填入原模块、文件和 `PrePruneTokenOrdinal`，保留展开链。源码引入项缺少有效序号时不得发布或恢复。
3. `N` 为前述字节相同的直接产物内从 0 起的序号，依定义方展开后顺序分配。合成项按合成角色名称、包装层深和目标层内序号排序。必须在筛选可达项前分配，不能按实例请求、加载、散列表或机器码发射顺序分配。普通同组唯一项为 0。序列化前检查模块内键唯一。
4. 例如模块 `m` 的 `var a`、`var b` 即使宿主链都为空，`GlobalVar` 后的名称段仍分别是 `01 61` 与 `01 62`。未定型的位置只保存 `StandaloneSyntaxExpr` 和第一阶段绑定。

转发[属性记录](#arch-inkmeta-attr-slot)、[代码片段](#arch-inkmeta-quote-owner)或[只读存储](#arch-inkmeta-values)时按各自引用恢复原产物的身份。定义方重新编译后不得盲目沿用旧文件内的 `RecordIndex`。当内容版本或完整逻辑宿主路径无法确认一一对应时，触发[失效重算](#arch-inkmeta-reuse)。

`.inkmeta` 文件严禁写入任何宿主内存指针、C++ 对象虚表/内存转储或上次编译会话的临时编号。

---

### arch-inkmeta-interface

**模块接口、类型布局与链接符号记录** `[DONE]`

模块分别索引公开可导入名称、定义方词法环境和机器链接符号，三者指向同一批 `DeclHeader`。对[可达性收集](../sema/emission.md#arch-sema-emission)保留的私有依赖保存类型身份、可见性和引用关系。解码不授予源码访问权限。按需定型的跨包实例与源码实例共用[公开签名校验](../sema/resolve.md#公开签名校验)。

| 记录种类 | 持久化字段 | 消费方依据 |
| --- | --- | --- |
| `ModuleHeader` / `LexicalScope` | 规范模块路径、叶文件或 `mod.ink` 标记、子模块树（含无源码空中间目录）、导入边（含 `ModuleDepKind`）、作用域父链、绑定生效序号、卫生标记、导入别名和命名空间前缀树。`NameBucket` 通过 `HiddenDeclPresenceFlags`（独立比特 `HasPrivateDecl` 与 `HasInitHook`）精确区分公开声明、私有声明、`#[init]` 钩子与名称不存在 | [`basic-module-path`](../../semantic/01-basic-concepts.md#basic-module-path)、[`basic-module-import-conflict`](../../semantic/01-basic-concepts.md#basic-module-import-conflict) |
| `DeclHeader` | 稳定路径键、种类、宿主、可见性、`IsStatic`/`IsComptime`/[`IsAsync` 和 `IsGenerator`](#arch-inkmeta-async)/`IsOpaqueFfi`/`IsSynthesized`、展开后声明顺序、`HygieneRef`、`OriginRef`、`AppliedAttrRefs`、详情引用及 `ContentVersion` | [`basic-decl-order`](../../semantic/01-basic-concepts.md#basic-decl-order)、[`basic-vis-default`](../../semantic/01-basic-concepts.md#basic-vis-default) |
| `SignatureDetail` / `ParamDetail` / `TypeAliasDetail` / `EnumVariantDetail` | 接收者修饰、形参顺序与名称、匿名 `_` 标记、规范类型、传递模式、参数包标记、默认表达式 `StandaloneSyntaxExpr` 引用、[形参默认值的过滤视图](../sema/resolve.md#arch-sema-default-lookup)对应的 `ParamDetail.DefinitionScopeRef` 与非泛型 `Phase1BindingTableRef`（保证跨包调用默认实参可安全解析定义模块私有辅助函数）、返回类型、ABI、C 变参标志，以及透明 `using` 别名与枚举变体判别值详情 | [`call-overload-viable`](../../semantic/04-calls-and-lifecycle.md#call-overload-viable)、[`ffi-abi`](../../semantic/09-layout-and-ffi.md#ffi-abi) |
| `NominalTypeDetail` | 复合类型种类、基类与实现接口列表、枚举 `EnumTagType`（含纯编译期枚举）、实例字段与静态成员引用、枚举变体列表、方法、完整对象 `__init__` 钩子链、拷贝构造、拷贝赋值、移动赋值与析构入口引用、匿名闭包捕获槽列表及可供反射的声明顺序 | [`mem-copy-protocol`](../../semantic/03-memory-and-ownership.md#mem-copy-protocol)、[`meta-reflect-comptime`](../../semantic/10-reflection.md#meta-reflect-comptime)、[`meta-reflect-signature`](../../semantic/10-reflection.md#meta-reflect-signature)、[`closure-type-anon`](../../semantic/04-calls-and-lifecycle.md#closure-type-anon) |
| `ExtendDetail` / `ModuleExtensionIndex` | `extend` 定义模块、规范化目标类型模式、`where` 约束、成员桶以及本模块自身公开 `extend` 列表（`ModuleExtensionIndex` 仅记录本模块自身公开扩展，严禁混入传递扩展或私有扩展；自举 [`WellKnownItems`](../sema/session.md#arch-sema-core-items) 统一归属 `Manifest` 分区 `WellKnownItemsRecord`） | [`extend-methods`](../../semantic/06-oop-and-interfaces.md#extend-methods)、[`arch-sema-core-items`](../sema/session.md#arch-sema-core-items) |
| `ConcreteTypeLayout` / `ClassVTable` / `StaticInterfaceTable` | 字节尺寸、对齐、各字段偏移、有效对齐、打包/C 布局标记、枚举存储类型、类虚表槽（含纯编译期类继承的槽位，声明与实现均以 `(EntityRef, OptionalInstanceTypeRef)` 保留泛型实例键）、静态接口表父表与方法槽、二分接口索引。显式区分 `NoAbiLayout`（纯编译期类型）、`DependentPending` 与 `Computed` | [`layout-struct-default`](../../semantic/09-layout-and-ffi.md#layout-struct-default)、[`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)、[`layout-type-desc`](../../semantic/09-layout-and-ffi.md#layout-type-desc)、[`arch-sema-construction`](../sema/flow.md#arch-sema-construction) |
| `RuntimeSymbol` / `CompactSymbol` / `OdrVerificationDigest` / `StartupInitHook` / `InstanceStartup` / `StaticExitRegistration` / `GeneratedLinkSymbol` | 按[链接记录范围](#arch-inkmeta-link)保存[修饰名](../sema/types.md#arch-sema-mangler)，不透明类型无符号记录。共享定义另存[完整比较载荷](#arch-inkmeta-link)，钩子关联 `ModuleImportEdge` 供[全局调度](../sema/emission.md#arch-sema-init-order) | [`ffi-link-symbol`](../../semantic/09-layout-and-ffi.md#ffi-link-symbol)、[`mem-new-delete`](../../semantic/03-memory-and-ownership.md#mem-new-delete)、[`basic-init-hook`](../../semantic/01-basic-concepts.md#basic-init-hook) |

`ModuleHeader.ExportNameBuckets` 中每个 `NameBucket.CandidateDeclRefs` 对应 [`lookupExportedDecls`](../sema/resolve.md#arch-sema-module-graph) 的结果。即使结果为空，有隐藏项时也保留名称桶。消歧时以可导入列表是否为空判定声明命中，不能以名称桶是否存在判定。仅在需要失败诊断时读取 `HiddenDeclPresenceFlags`，无需解码私有声明正文。

---

### arch-inkmeta-bodies

**发布范围与双形态函数体编码（`TemplateAstBody` vs `CheckedHirEvalBody`）** `[DONE]`

`InkMetaSerializer` 和机器码发射共用 [`ReachabilityCollector` 的计划](../sema/emission.md#arch-sema-emission)。预留记录前核对[延迟模板保留集](../sema/emission.md#arch-sema-template-reachability)中的模板语法、定义环境与绑定记录，以及具体依赖的符号和求值体计划。缺少应保留的记录或跨包机器入口时停止发布。

`Bodies` 分区按语义阶段分别保存模板语法与定型函数。`Node`、`Field`、`Atom` 见[节点载荷生成](format.md#arch-inkmeta-wire)。

```text
TemplateAstBody { OwnerModulePathStr:Str InheritedAllowLintMask:F64 Roots:[N] FlatAstNodes:[Node] OriginRef:Src }
StandaloneSyntaxExpr { OwnerModulePathStr:Str InheritedAllowLintMask:F64 RootKind:E Root:N FlatAstNodes:[Node] OriginRef:Src }
CheckedHirEvalBody { OwnerDef:Ent InstanceKey:?Inst CanonicalFuncSigRef:@CanonicalFuncSig SourceFileRef:@SourceFileLineTable OriginRef:Src WrapLayerDepth:N SynthLifecycleTag:E InlineHint:E IsCold:B IsComptimeOnly:B IsNoReturn:B IsDelegatingConstructor:B HasClosureEnvParam:B InheritedAllowLintMask:F64 DropFlagCount:N ParamCleanupScopeId:N LocalSlots:[[Field]] Nodes:[Node] RootBlock:N CleanupScopes:[[Field]] }
```

语法根按源码顺序，`RootKind` 取 `Expr`、`TypeNode`、`BaseItem`、`Decl` 或 [`AttrItem`](#arch-inkmeta-attr-root)。HIR 按 `RootBlock`、随后各作用域动作引用的 `DeferBody` 的顺序遍历根。`LocalSlots` 与 `CleanupScopes` 分别采用 [`HirLocalSlot` 和 `HirCleanupScope`](../hir/nodes.md#arch-hir-containers) 的内嵌字段映射（其中 `HirLocalSlot` 保留 `uint64_t OuterComptimeVarKey`）。

1. **`TemplateAstBody`（面向[可重放的模板与成员](../sema/emission.md#arch-sema-template-reachability)、延迟分支与语法骨架表达式）**
   - 用于泛型类型/函数定义体、可省略形参的默认实参语法（当含调用点或模板依赖时）以及 [`meta-decorator-views`](../../semantic/08-comptime-and-metaprog.md#meta-decorator-views) 要求可取回原片段的签名骨架（形参列表、返回类型语法、字段默认值、枚举判别值表达式及基列表）。
   - `AstNodeOrdinal` 在各自 `FlatAstNodes` 内编号。[第一阶段绑定表](#arch-inkmeta-template)以 `(SyntaxBodyRef, AstNodeOrdinal)` 定位，防止不同独立语法根的同序号节点互相覆盖。节点种类用[正文映射](format.md#arch-inkmeta-wire)的稳定节点名，标识符、数值拼写和 `FragmentSubstitution` 都可脱离原源文件恢复。
   - `TemplateAstBody` 和 `StandaloneSyntaxExpr` 中的 [`MemberAccessExpr`](../frontend/parser.md#arch-frontend-ast-gaps) 按[正文编码](format.md#arch-inkmeta-wire)与[必需特性](format.md#必需特性登记)保留 `AccessKind` 及 `OperatorSpan` 的起源信息。禁止从旧 `IsOptional` 推断访问符，以免在导入方实例化时改变成员绑定。
   - 对 [`UnaryExpr`](../frontend/parser.md#arch-frontend-parser) 的 `OpSpan` 按[位置编码](format.md#arch-inkmeta-wire)保留原始文件、范围及起源。用同一泛型中的 `- -x`、`-(-x)` 和裁剪后才连续的两个符号验证无源码实例化与源码检查的[相邻性判定](../../semantic/05-expressions-and-flow.md#op-prefix-signs)一致。
2. **`CheckedHirEvalBody`（面向具体函数、方法、`comptime func`、`@decorator` 与动态全局初值体的 `EvalBodyRef`）**
   - **发布边界**。按[求值体发射计划](../sema/emission.md#arch-sema-emission)为标记 `ExportInInkMetaEvalBody` 的具体定义写出 `CheckedHirEvalBody`。对[不具编译期调用资格](../sema/comptime.md#arch-sema-callable)的定义或声明（含[协程实现](#arch-inkmeta-async)），`EvalBodyRef` 留空，保留签名、链接信息与真实 `HasBody`。不得从 `HasBody` 推断可执行或要求求值体。动态全局初值体另由 [`VarDetail`](#arch-inkmeta-var-init) 引用。
   - **两阶段解码与重映射**。定型函数来自 [`FlowAnalyzer`](../sema/flow.md#arch-sema-flow) 完成标注的 [`hir::HirFuncBody`](../hir/nodes.md#arch-hir-containers)：
     1. 从 `CanonicalFuncSigRef` 恢复物理签名，将 `SourceFileRef` 和 `OriginRef` 转为会话源码编号及范围，先调用 [`HirBuilder::beginDeserializedFunction`](../hir/builder.md#arch-hir-builder) 预注册全部槽位、清理作用域总数（`CleanupScopes.size()`）与 `DropFlagCount`；
     2. 逐项恢复 `HirLocalSlot[]` 槽位表（含 `DropFlagId` 与 `OuterComptimeVarKey`），经 `HirBuilder::setDeserializedDropFlagCount` 与 `bindDeserializedSlotDropFlag` 原样还原；
     3. `Nodes` 共用一张后序表，可表达语句引用表达式以及 `HirStmtExpr` 反向引用语句块。保留 `RollbackClassVptr`、`StmtTemporaries` 和调用点的 `VariadicEvalIndices` 与 [`IsExplicitCalleeMove`](../hir/nodes.md#arch-hir-exprs)（`01` 布尔编码）。恢复时核对分派种类与拥有值来源，不从移出节点反推该位。按[赋值与返回节点](../hir/nodes.md#arch-hir-stmts)恢复来源信息、`AssignmentPlan`、`TransferKind` 与拷贝入口，递归重映射方法声明和实例键，保留函数内的槽和标志编号。按[必需特性](format.md#必需特性登记)恢复类型查询的原模块，`TemplateDefModuleIndex` 沿用 `QueryingModuleIndex` 的模块路径编码，缺失写 `00`。从同一依赖闭包恢复两项，按[协议查询键](../sema/query.md#arch-sema-query)核对，禁止沿用生产会话的模块序号。`HirEvalQuoteExpr` 中的 `QuoteTemplate` 引用映射到会话全局 `SessionQuoteTemplateId`。按[各使用点](../../semantic/08-comptime-and-metaprog.md#ct-var-scope)冻结的 `comptime var` 快照、字面量和通过[取得与物化检查](../../semantic/08-comptime-and-metaprog.md#ct-eval-forms)的 `comptime(expr)` 结果引用 `Values`，保持各自取值时刻的结果，序列化不读当前可写槽或再次执行拷贝，已执行的语句级 `comptime` 块不进入节点表；
     4. 全部节点重建完毕后，调用 `HirBuilder::defineDeserializedCleanupScope` 按 [HIR 注册顺序](../hir/nodes.md#arch-hir-stmts) 原样回填每个清理作用域的父级及 `Actions`（保留 `Inactive` 占位、`DeferBody` 与动作下标，不在编解码时反转），最后调用 `HirBuilder::finishDeserializedFunction` 冻结返回只读 `const HirFuncBody*`。按[临时对象的清理条件](../hir/nodes.md#临时对象的清理条件)同时保留和核对 `ConditionFlag` 与 `PartialMoveExclusions`，其中 `ConstArrayIndex` 以完整 `uint64_t` 编解码，字段或元组序号按 `uint32_t` 验宽。
   - **按需读取**。仅运行期调用且无需展开默认语法时跳过求值体。跨包求值通过[结构校验](#arch-inkmeta-validate)后复用只读函数，不能重新执行定义点已完成的语句级展开。

### arch-inkmeta-async

**协程声明、模板重放和链接** `[DONE]`

- **声明**。`DeclHeader.IsAsync` 与 `IsGenerator` 持久化[声明检查](../sema/check.md#arch-sema-async)写入的本层标记。非函数项均写假。[包装链](../../semantic/08-comptime-and-metaprog.md#meta-decorator-slots)逐层记录。按声明种类核对标记组合、`HasBody` 与调用资格，两位均参与声明内容版本和调用资格依赖。已定型的签名和[反射视图](../sema/reflect.md#arch-sema-reflect-comptime)沿用 `CanonicalFuncSig`，不能按返回类型反推标记。
- **求值体**。按[发布边界](#arch-inkmeta-bodies)过滤 `NestedLocalEvalBodyRefs`。`CheckedHirEvalBody` 禁止 `HirAwaitExpr`、`HirYieldStmt` 和 `HirGeneratorNextExpr`，恢复时 `CoroutinePlan` 为空。
- **语法**。按[节点编码](format.md#arch-inkmeta-wire)保留[前端字段](../frontend/parser.md#arch-frontend-ast-gaps)。`DeclModifiers` 的两项标记、`LambdaExpr.IsAsync`、`ForStmt.IsAwait` 用 `01`。修饰符的 `AsyncSpan` 和 `GeneratorSpan` 在有标记时用 `07`，否则用 `00`。`AwaitExpr.Operand` 和 `YieldStmt.Value` 用 `08`，后者缺失时用 `00`。两节点的 `KeywordSpan` 和 `KeywordTokenOrdinal` 分别合并为 `AwaitKeywordOrigin` 和 `YieldKeywordOrigin`，使用带裁剪前序号的 `07`。`ForStmt` 将 `AwaitSpan` 和 `AwaitTokenOrdinal` 合并为同格式的 `AwaitKeywordOrigin`，普通循环写 `00`。只在[重放后的具体实例](#arch-inkmeta-template)中创建挂起记录。
- **语言项**。从定义包的 `WellKnownItemsRecord` 按[语言项身份](../sema/session.md#arch-sema-task-items)恢复已用的绑定。保留 `AsyncGeneratorNext` 的原始模板体。重放时按[取项适配器检查](../sema/check.md#arch-sema-generators)复核所属声明、实例签名和占位体，再构造 HIR。缺项、错绑或占位体被替换时拒绝装载。
- **物理契约**。[无后端核验](#arch-inkmeta-link)重建物理签名前，将已用任务和生成器模板装入[类型表](../hir/types.md#arch-hir-types)。对经跨包别名或传递依赖取得的句柄仍须识别[可转交参数角色](../codegen/abi.md#arch-codegen-task-abi)。工厂使用原声明的 `RuntimeSymbol`。[本地入口](../codegen/emit.md#arch-codegen-async)不单列外链提供者。对[双槽分派表](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)校验接管桩的目标、[标签与载荷](../sema/types.md#arch-sema-mangler)及物理签名。核对闭包入口的声明标记、具体捕获表和隐藏环境角色，不能按相同的指针宽度合并借用与拥有入口。
- **共享定义**。在[完整比较内容](#arch-inkmeta-link)中包含两项标记、[逻辑结果、元素类型与挂起记录](../hir/nodes.md#arch-hir-async)，以及句柄和取项适配器使用的构造入口完整身份。按等待与产出节点首次出现的顺序统一重编号。对[异步闭包](../hir/nodes.md#arch-hir-async)保留环境槽的拥有属性、接收者初始化及清理计划。比较调用节点的显式移动标记，分派表按槽序比较各桩身份及拷贝操作的目标。将 `LiveSlots`、`LiveFlags`、`SavedPlaces` 的引用分别转换为槽、标志与表达式的规范编号并升序编码。[预留槽](../hir/nodes.md#arch-hir-async)的 `Reservations` 将 `Owner` 和 `Slot` 分别换成规范表达式号和槽号，按前者、`Kind` 的标签字节及可选 `EvalIndex` 排序，逐项复核唯一性和使用处。`PendingArgs` 和 `Cleanup` 保留原顺序。上述三种运行期 HIR 节点仅在此比较投影中编码。机器状态编号、私有帧布局、运行中实例与本地入口地址不进入元数据。

移走提供包源码，通过同一 `func_ptr` 分别调用普通实现与同签名的协程工厂，检查保址实参的构造、访问和释放地址相同。另测跨包异步模板与两种生成器模板首次实例化、`yield await`、`for await`、接口引用结果、匿名闭包、同名普通类型和无挂起点的协程。对照从依赖包取得的双槽函数值，分别装入有内联捕获、有堆捕获的异步闭包及普通任务工厂。跨包调用 `f()`、`move(f)()`，核对两条路径的资源计数。用不含挂起点的模板闭包验证跨包实例化后仍检查拷贝能力。

#### 协程记录的分层校验

每轮从同一有效输入出发，只改变被测关系。按改动更新索引并重算容器校验值，确认样本能通过前序检查，记录首次拒绝的位置。

| 检查入口 | 反例 |
| --- | --- |
| [语义包准入](#arch-inkmeta-reuse) | 保留可读目录，移除当前必需位 |
| [结构校验](#arch-inkmeta-validate) | 分别构造与声明种类不符的标记、无效关键字起源、被替换的取项适配器占位体和不具发布资格的求值体 |
| [链接核验](#arch-inkmeta-link) | 让跨包别名仍指向同一任务模板实例，保持声明、签名和布局可读。把物理契约中应交接的形参角色换成另一种合法指针角色，核对从签名重建的契约能检出差异 |

### arch-inkmeta-validate

**语义记录结构校验** [DONE]

`PackageMetadataStore` 先在私有暂存区按[正文格式](format.md#arch-inkmeta-wire)解码，再校验当前记录和使用所需的闭包。未发布的占位项不能作为查询命中返回。

- **键校验顺序**。先通过[快照准入](#arch-inkmeta-reuse)，检查长度、前缀、记录种类和引用索引。结构体值实参将 `SingleValue(Ty,Val)` 的结构化内容和同一名义实例的字段表交给[类型键读回](../sema/types.md#arch-sema-type-key)复验。仅在完整核对通过后才可对外发布索引及缓存并报告键验证成功。
- **有向边**。按下表对当前读取闭包使用显式遍历栈并记录访问中与已完成状态，拒绝非法回边时保留原引用所在记录及偏移。根表或全局索引发布前还须核对其覆盖的全部项。

  | 边 | 检查 |
  | --- | --- |
  | 模块子项、命名空间子项与父下标 | 逐层核对路径、父项唯一性和根可达性，禁止自环、祖先回边或孤立分量。模块导入另按[模块图](../sema/resolve.md#arch-sema-module-graph)处理，允许导入 SCC |
  | 词法父级、声明宿主、外层实例与父展开起源 | 各链须在该类允许的根终止，不得循环。实例辅助作用域按[模板传递](#arch-inkmeta-template)的原模块根接回后再查。包装层沿原实现逐级终止 |
  | 继承、结构模式和按值组成 | 继承按[名义层次](../sema/types.md#arch-sema-nominal-hierarchy)校验，模式核对父子区间、归属和无环性。按值组成边不能通过递归引用避开下述检查 |
  | 双向登记和交叉引用 | 反向引用只核对归属，不作为组成边展开，包括声明与详情、[片段与槽](#arch-inkmeta-quote-owner)。指针间接引用也不构成按值包含边 |


- 语法树检查根、子节点、词法作用域、起源、插值及绑定表下标。仅核对结构与类别，不提前展开或检查未命中的语法分支。
- 函数体核对 `EvalBodyRef` 发布资格、所属声明、实例、签名、槽表、标志范围、后序子引用和操作数类型。逐类对照 [HIR 节点](../hir/nodes.md#arch-hir-exprs)检查调用目标、固定参数映射、变参求值序号及[逐元素初始化子表达式](../hir/nodes.md#arch-hir-element-init)。[受限搬出](../hir/nodes.md#arch-hir-exprs)须与当前标准库绑定和对应类型实参一致，拒绝把同签名普通函数或基类元素视图读成该原语。若该私有入口出现在普通调用、函数值、函数指针或可导出的原生符号中，拒绝该包。按[赋值计划的字段约束](../hir/nodes.md#arch-hir-assignment-plan)复核各模式，包括 `Unreachable` 的写入点可达性、操作与前缀求值路径，核验[动态选址](../hir/nodes.md#arch-hir-assign-result)的独立槽、目标标志与结果节点目的地是否一致，递归验证逐项操作与类型结构、方法签名、临时槽与清理标志的归属。`BorrowsOwnedSubobject` 仅允许用于合成移动赋值体内通过源参数取得的内联投影。`ImplicitMove` 不得携带拷贝入口。核对根块、可达跳转目标、清理作用域父子关系与无环性、`DeferBody` 类别、`DeferReg` 与动作下标是否对应以及能否按[词法前缀](../hir/nodes.md#arch-hir-stmts)还原每条退出边。校验完成后才交给 [`HirBuilder::finishDeserializedFunction`](../hir/builder.md#arch-hir-builder)。
- 常量按类型核对[标量位宽](#arch-inkmeta-values)、子值类型与数量、活动成员、只读槽、视图边界及符号位置。沿按值包含边进行未访问/访问中/已完成三态遍历，回到访问中项即拒绝。指向静态符号的地址只核对符号与子偏移，不展开初值。合法指针递归按[两阶段类型恢复](#arch-inkmeta-reuse)处理。
- 对[有声明身份的编译期记录](../../semantic/10-reflection.md#meta-reflect-decl-identity)另校验[隐藏绑定](#arch-inkmeta-values)，包括聚合子项、只读序列和插值捕获。对[阶段视图](#arch-inkmeta-stage-view)另核对冻结时的骨架。定型求值体中以此类记录为目标的 `ConstructPlan` 须符合[同型初始化分流](../sema/check.md#arch-sema-typecheck)，拒绝逐字段造值的 `AggregateFieldList` 和伪造的构造入口。不得误拒外层普通聚合用现有记录初始化成员。
- 失败时不缓存部分结果。缺少应发布的求值体、畸形引用或上述结构错误返回 [`INK-M0002`](format.md#arch-inkmeta-diagnostics)，进入[整会话重建](#arch-inkmeta-reuse)。不得让解释器将外部记录错误当成内部断言失败。

### arch-inkmeta-attr-root

**依赖属性的独立语法根** `[DONE]`

尚需代入的 `AppliedAttrRecord.RawAstItemRef` 必须指向 `StandaloneSyntaxExpr`，其 `RootKind` 为 `AttrItem`。将这一个挂载项作为根节点，按[节点映射](format.md#arch-inkmeta-wire)编码 `AttrItem`，源范围放入节点起源，`Path` 采用[目标 `MetaPath`](../frontend/parser.md#arch-frontend-ast-gaps)，`HasArgs` 与 `Args` 保留实参列表是否出现和书写顺序。泛型与普通实参逐项保存标签、表达式、包展开信息和起源。省略的默认项不补入。`Root` 须指向同一正文中该种类的有效节点，其子表达式与其他 `FlatAstNodes` 共用编号空间。

有声明身份的挂载在恢复时以所属声明和 `MountOrdinal` 定位，校验原模块、挂载位置与属性声明引用，按[第一阶段绑定](#arch-inkmeta-template)恢复本根对应的定义点绑定，重建 [`AppliedAttribute::RawAstItem`](../sema/expand.md#arch-sema-attr-pipeline)，由代入流程生成实例自己的求值结果。不得借用其他挂载项或把实例结果写回模板。无声明身份的语法挂载由所属 `SyntaxBody` 与根内节点序号定位，结合宿主实例与展开链按[语法挂载目标](../sema/expand.md#arch-sema-attr-pipeline)重建，不创建占位声明。

---

### arch-inkmeta-template

**模板定义、第一阶段绑定表与调用方单态化实例记录** `[DONE]`

`Templates` 分区记录泛型模板头、定义点展开骨架与三态绑定表；`Types` 分区用 `InstanceTypeRef` 记录任意具体单态化实例的规范引用。跨文件类型身份与 [`ffi-type-key`](../../semantic/09-layout-and-ffi.md#ffi-type-key) 严格同构。

```text
InstanceTypeRef { EnclosingInstanceRef:?Inst TemplateEntityRef:Ent CanonicalGenericArgs:[GenericArgRecord] ForwardModes:[F8] CachedOutputDeclRefs:?[Ent] CachedNominalDetailRef:?@NominalTypeDetail CachedLayoutRef:?@ConcreteTypeLayout CachedVTableRef:?@ClassVTable CachedInterfaceTableRefs:[@StaticInterfaceTable] CachedInterfaceIndexRef:?@InterfaceIndex CachedMemberSymbolRefs:[@RuntimeSymbol] CachedEvalBodyRefs:[(Ent,?Inst,N,E,@CheckedHirEvalBody)] CachedStaticMaterializedRefs:[(Ent,Val)] CachedStaticComptimeConstRefs:[(Ent,Val)] CachedInstantiatedDetailRefs:[(Ent,@Detail)] CachedInstantiatedAttrRefs:[(Ent,[@AppliedAttrRecord])] QueryDepRef:?@QueryResultDepRecord }
GenericArgRecord = SingleType(Ty) | SingleValue(Ty,Val) | ArgPack([GenericArgRecord])
TemplateHeaderRecord { OwnerDeclRef:Ent TemplateParamScopeRef:Scope TemplateParams:[TemplateParam] DefaultArgBodyRefs:[?Syn] WhereItems:[(Syn,B,?Src)] DefinitionScopeRef:Scope Phase1BindingTableRef:@Phase1BindingTable VisibleExtendEntityRefs:[Ent] KnownDeductibleMemberRefs:[Ent] DefSiteAddedMemberRefs:[Syn] DefSiteAddedBaseRefs:[Syn] ShapeRef:?@TemplateShape AstBodyRef:?@TemplateAstBody }
TemplateParam { NameStr:Str IsTypeParam:B IsPack:B ResolvedValueParamType:?Ty ValueParamTypeAst:?Syn OriginRef:Src }
TemplateShape { OrderedMemberDeclRefs:[Ent] BaseSyntaxRefs:[Syn] CompletedExpansionRefs:[Syn] PendingExpansionRefs:[@PendingExpansion] }
Phase1BindingTable { OwnerDeclRef:Ent SyntaxRootRefs:[@SyntaxBody] Entries:[Phase1BindingEntry] }
SyntaxBody = TemplateAstBody / StandaloneSyntaxExpr
Phase1BindingEntry { SyntaxBodyRef:@SyntaxBody AstNodeOrdinal:N BindingStateKind:Binding }
Binding = ResolvedEntity(Ent) | CandidateSet([Ent]) | DeferredLookup(Str,@HygieneContext,Scope,N,?@PendingExpansion)
```

`SyntaxRootRefs` 按[定义点语法根](../sema/generics.md#arch-sema-syntax-root)的登记顺序保存表内所有正文，包括没有绑定项的根。每个 `SyntaxRootId` 对应唯一正文引用，多个顶层节点共用同一正文的局部编号。读回时先按正文引用重建根表。`RootOrdinals` 取 `Roots` 或单项 `[Root]`，`NodeCount` 取 `FlatAstNodes` 的长度。再由每个 `Phase1BindingEntry.SyntaxBodyRef` 恢复 `Phase1Binding::SyntaxRoot`。拒绝重复登记、未登记的引用、越界的序号或重复的绑定键。会话编号不落盘。

`DeclHeader` 和两种 `SyntaxBody` 的 `InheritedAllowLintMask` 分别取 [`SemDeclHeader`](../sema/session.md#arch-sema-session) 和 [`SyntaxRootRecord`](../sema/generics.md#arch-sema-syntax-root) 的同名字段。不同外层环境不能共享同一正文。恢复延迟检查时沿用[定义点的告警环境](../sema/diagnostics.md#arch-sema-lint-allow)，不能从展开后剩余的父声明或已定型函数体倒推。

`CheckedHirEvalBody.InheritedAllowLintMask` 与 [`HirFuncBody`](../hir/nodes.md#arch-hir-containers) 的同名字段双向映射。读写和跨包恢复保持[独立求值体的边界](../sema/diagnostics.md#arch-sema-lint-allow)，不复用调用方的词法环境。

读写时对三类来源中的每个掩码按[内置 Lint 位号登记](../sema/diagnostics.md#arch-sema-lint-allow)逐位核对，未分配或已退役的位必须为零。恢复不得按宿主枚举顺序或本地扩展的登记顺序解释位号。

`TemplateHeaderRecord.TemplateParams` 保存[定义点检查](../sema/generics.md#arch-sema-generics-phase1)后的完整列表。`IsTypeParam` 和 `ResolvedValueParamType` 按[定义点分类](../../semantic/07-generics.md#gen-two-phase)核验，保留类型别名展开后的分类和依赖状态，不按消费方本次代换结果重分类。仍待外层实例确定的内层模板头随外层 `TemplateAstBody` 保存，消费方在相应外层实例中重建，不写入形参不全的 `TemplateHeaderRecord`。

模板在无源码依赖中重放时，保留 `VisibleExtendEntityRefs` 对应的定义点环境、未抹平的类型语法和各默认实参的独立语法引用。按[候选推导](../../semantic/07-generics.md#gen-deduction)重建扩展映射和可反推位置，只在实际使用时对默认项执行相应代换。验收覆盖扩展目标实参调序、别名省略一项、已明确提供实参避开无效默认项三例，核对与源码路径一致。

`ForwardModes` 的编码按 [`ffi-type-key` 的 `M`](../../semantic/09-layout-and-ffi.md#ffi-type-key)。`DefaultArgBodyRefs` 与形参逐项对应，`WhereItems` 逐项写谓词语法、`IsPackExpansion` 和 `...` 的 `TokenOrigin`，还原[约束项](../frontend/parser.md#arch-frontend-ast-gaps)的源文件、范围及裁剪前序号。展开项必须有该起源，普通项写空。`DeferredLookup` 的后两项为 `UseOrder` 与可选诊断用前置展开记录（恢复为 [`sema::Phase1Binding`](../sema/generics.md#arch-sema-generics-phase1) 时保留 `UseOrder` 即可满足实例化重查）。`QueryDepRef` 只关联[可复验缓存](#arch-inkmeta-reuse)，写出时若省略 `Dependencies`，此引用必须为空。

**待展开项**。`PendingExpansion` 用 `(SyntaxBodyRef, AstNodeOrdinal)` 定位原直接语法节点，按所属容器和作用域的原始顺序列在 `PendingExpansionRefs`。核对语法种类、来源、定义点根表与所属容器，`TemplateShape` 和 `LexicalScope` 引用同一项时必须一致。恢复 `VisibleFromOrder` 和已知的 `KnownHygiene`，未知卫生保持空。按[待展开查找](../sema/resolve.md#arch-sema-pending-lookup)从节点重算 `KnownStaticNames` 和 `HasWildcardSpliceOrDynamic`，只保留须等实例的项，按该规则恢复 `WaitForInstantiation`。实例化时向当次工作表重新登记生产项并建立 `ProducerIndex`，不持久化工作表下标。`DeferredLookup` 的可选引用只供诊断，不能用单个前置项代替该层全部掩码。

## 调用方本地单态化与跨包传递规则

假设包 A 的模块 `a` 定义公开模板 `Box[T]`，包 B 的模块 `b` 定义了公开类型 `User`，实例化了 `a.Box[i32]` 与 `a.Box[b.User]`，并在公开函数 `make` 的返回类型中暴露 `a.Box[b.User]`，包 C 只导入 B：

1. **身份归属定义方，代码生成在调用方**：B 在编译期按 `a.inkmeta` 中的 `TemplateHeaderRecord` + `TemplateAstBody` 在 B 本地实例化 `a.Box[i32]` 和 `a.Box[b.User]`，将用到的方法、虚表和运行期静态字段以 **`linkonce_odr` 符号**发射进 B 的目标码产物（见 [`arch-sema-emission`](../sema/emission.md#arch-sema-emission)）。在 `b.inkmeta` 中，这两个类型**绝不写为归属 `b` 的普通 `NominalTypeDetail`**，而是写为 `InstanceTypeRef(TemplateEntity = a.Box, Args = ...)`。A 的 `.inkmeta` 完全不需要修改。
2. **下游按需复用与复验**：C 读取 `b.make` 的返回类型时，通过 `b.inkmeta` 的依赖表定位 `a.Box` 模板身份并在 `b` 中解析 `b.User`，不会因此使 C 的源码获得 `a` 的导入绑定。仅识别类型身份或传透指针时不触发代码生成；当 C 需要访问字段布局或调用方法时，若 `b.inkmeta` 随附的 `CachedLayoutRef` 等缓存通过了[传递依赖版本复验](#arch-inkmeta-reuse)，可直接复用布局并在 C 需要本地发射代码时生成一致的 `linkonce_odr` 候选定义，否则 C 从 `a.inkmeta` 的模板体重新单态化。
   - `CachedLayoutRef` 和 `CachedNominalDetailRef` 不保证所有方法都有具体实现。对[实际请求的方法](../sema/generics.md#arch-sema-generics-instantiate)按声明和实例键复验对应缓存。B 没有实例化该方法时，允许缺少它的 `CachedMemberSymbolRefs` 和 `CachedEvalBodyRefs` 条目。C 从 A 的 `TemplateAstBody` 和绑定表实例化，所需私有依赖见[模板发布范围](../sema/emission.md#arch-sema-template-reachability)。
3. **实例私有产物**。B 把[实例产物计划](../sema/expand.md#arch-sema-decorators)中已提交的辅助声明存为 `DeclHeader`。`InstantiationHostInfo` 依次为宿主定义模块规范路径、宿主模板和实例。记录可在 B 本地保存，恢复身份时按[完整声明键](#arch-inkmeta-identity)归并，不能向 B 或 A 的普通名称索引添加这些声明。`CachedOutputDeclRefs` 按计划的 `Outputs` 顺序保存全部顶层辅助声明，空列表与未提供缓存区分。C 在[触发实例化](../../semantic/08-comptime-and-metaprog.md#meta-instantiation-output)时复验并恢复同一私有作用域，缺少可用缓存则用 A 的模板和定义环境重建。布局命中本身不代表产物已恢复。只有[实际提交](../sema/diagnostics.md#arch-sema-candidate-effects)的计划参与[启动清单](#arch-inkmeta-module-init)。
   - `LexicalScope`、`ExtendDetail` 和语法正文中的 `OwnerModulePathStr` 及 `QuoteTemplate.OriginModulePathStr` 按[已核验的依赖图](#arch-inkmeta-reuse)解析为实际所属模块。[实例辅助作用域](../sema/expand.md#arch-sema-decorators)的定义模块为 A，`ParentScopeRef` 留空，恢复时依 `InstantiationHostInfo` 接回 A 的模块根。子作用域仍用本地引用。B 不为此复制 A 的 `ModuleHeader`。

## 恢复模板定义的三态名称绑定（[`gen-dependent-lookup`](../../semantic/07-generics.md#gen-dependent-lookup)）

| `BindingStateKind` | 序列化内容与实例化恢复行为 |
| --- | --- |
| `ResolvedEntity` | 直接保存定义点已锁定的 `EntityRef`（含 A 内部的私有辅助函数或静态存储），实例化时直接使用，不受调用方同名符号干扰 |
| `CandidateSet` | 查找在定义点已完成、重载因依赖类型尚未决议。保存定义点捕获的 `CandidateEntityRefs[]`（如 `f(i32)` 与 `f(bool)`），代入实参后仅在该固定集合内做重载决议 |
| `DeferredLookup` | 查找结果依赖尚未展开的平铺 `${ ... }` 声明或依赖基类。保存标识符、`HygieneRef`、原词法 `ScopeRef` 及前置 `PendingExpansion` 引用，待实例化展开相应项后在原定义点环境中完成查找 |

---

### arch-inkmeta-fragments

**代码片段、词法卫生与跨文件诊断起源** `[DONE]`

`Fragments` 分区区分尚未求值的 `QuoteTemplate`（对应源码 `quote[Kind] { ... }`）与编译期已构造出的 `ConstructedCodeFragment`（对应 `Code[Kind]` 值）；`Origins` 分区持久化无源码发行时仍可精确定位行号和字节列的源文件行表与卫生标记链。

```text
QuoteTemplate { OriginModulePathStr:Str CodeSlotKind:?E KindSyntaxBodyRef:?Syn DefinitionHygieneRef:@HygieneContext FlatQuoteTokens:[QuotePart] InterpolationExprBodyRefs:[Syn] OriginRef:Src }
ConstructedCodeFragment { CodeSlotKind:E SpecialFragmentKind:E BaseHygieneRef:@HygieneContext IsWherePackExpansion:B WherePackOriginRef:?Src BoundWrapTargetEntityRef:?Ent WrapParamIndex:?N WrapParamNameStr:?Str WrapParamIsForward:B FlatQuoteTokens:[QuotePart] Substitutions:[@FragmentSubstitution] OriginRef:Src }
QuotePart { OriginRef:Src Payload:QuoteBranch }
QuoteBranch = RawToken(E,?Str,?E,?Blob,?E,?Blob,?N,?B) | Group(E,Src,Src,[QuotePart]) | SpliceBraceGroup(Src,Src,[QuotePart]) | EscapedSpliceGroup(E,Src,Src,N,B,[QuotePart]) | Splice(N) | DynamicIdent(N) | Substitution(Id,@FragmentSubstitution)
FragmentSubstitution { OwnerFragmentRef:@ConstructedCodeFragment SlotIndex:N IsDynamicIdent:B IsPackSequence:B PayloadTypeRef:?Ty CapturedValueOrCodeRef:Capture }
Capture = Value(Val) | Code(FragmentRef) | Sequence([Capture])
SourceFileLineTable { OriginPackageNameStr:Str PackageRelPathStr:Str ByteLength:U ContentSha256:H LineStartByteOffsets:[U] }
TokenOrigin { OriginPackageOrdinal:F16 ModulePathStr:Str KeywordOriginModulePathStr:Str SourceFileRef:@SourceFileLineTable StartByteOffset:U EndByteOffset:U PrePruneTokenOrdinal:?N ExpansionPointKind:?E OutputOrdinal:N HygieneRef:?@HygieneContext ParentExpansionOriginRef:?Src }
HygieneContext { OriginModulePath:Str IsCallSite:B LastExpansionMark:?(Id,N) ScopeAndExpansionMarks:[(Id,B,N)] }
```

`RawToken` 依次写 [`QuoteRawToken`](../../../src/include/ink/frontend/ast/ast_quote.h) 的种类、标识符、数值进制与原拼写、字符串模式与解码字节、字符标量与原始字符标志。`Group` 写定界符、开闭起源和子项，`SpliceBraceGroup` 单独保留 `${` 与 `}` 的起源及子项，转义组在子项前加 `DollarCount` 与动态名标志。`LastExpansionMark` 写原包 UUID 与标记，标记链在两者间另写 `IsExpansionMark`。`OriginPackageOrdinal` 与 [`EntityRef`](#arch-inkmeta-identity) 使用相同的包编号。

**卫生标记重映射**。写出时为本包每个具体模块保留 `ModuleHeader.RootScopeMark`，取该模块[根卫生上下文](../sema/resolve.md#arch-sema-quote-hygiene)的唯一作用域标记。空目录写空。写出计划按规范遍历的首次出现顺序在原包内分种类登记非零编号，根与局部段共用作用域标记空间。不能原样写入会话序号。`CurrentSegmentScopeMark` 为零时写空，非零时写原包 UUID 和原段号。转发标记链、当前段及最后展开标记都经会话反向表取得原始来源，仅新分配的标记归本代。

接线后先验证原包各根唯一。按 `(OriginBuildUuid, IsExpansionMark, OriginMarkValue)` 查同一注册表，模块根映射到消费会话为该规范模块取得的 `rootHygieneForModule` 根标记。其余作用域标记和展开标记分别按需分配并登记双向映射，已经登记时复用。不得将根作为局部段，拒绝无来源、零号实标记或映射冲突。按原序重建链，独立恢复 `LastExpansionMark`，不得强求它出现在 `CallSite` 的链内。[内存快照](../toolchain/workspace/scheduler.md#arch-workspace-check-identity)转发已发布项时沿用这套映射。

**原文件与行表**。以原包固定代、规范包内路径、内容摘要和字节长度辨认文件。沿 `OriginPackageOrdinal` 核对 Token 原文件归属，转发时重编码相对当前清单的依赖序号。原文件、关键字来源模块和父展开位置分别恢复，不能以展开点覆盖原文件。同一代同一路径的长度、摘要和行表须一致。对原始未裁剪文本按 [Core 行表算法](../../../src/lib/core/source/source_manager.cpp) 构造，首项为 0，其后严格递增且不超过 `ByteLength`，空文件只有首项。CRLF 算一次换行，单独 CR 或 LF 也换行，末尾换行保留起点等于文件长度的空行。所有位置在各自文件中满足 `0 ≤ Start ≤ End ≤ ByteLength`。有内容一致的原文时重算逐项核对，无原文时只验证结构和转发一致性，不能断言行起点与实际字符相符。

### arch-inkmeta-quote-owner

**嵌套插值与替换归属** `[DONE]`

1. `QuoteTemplate` 的 `Splice(N)`、`DynamicIdent(N)` 只索引本层 `InterpolationExprBodyRefs`。解码 `HirEvalQuoteExpr` 时按[前端回放下标](../frontend/parser.md#arch-frontend-cursor)核对 `OrderedArgs` 的项数、位置和占位种类。保留分组及后缀 Token，供[捕获入口](../sema/expand.md#arch-sema-quote-splice)还原槽用途。`ConstructedCodeFragment` 中不再使用上述索引，已捕获的位置写成 `Substitution`。已有的外层替换始终保留原引用，不进入本层实参表。转义组保留原计数。
2. `FragmentRef` 指向片段初次写出的构建代及该代的片段记录。签名、常量和嵌套捕获转发已有片段时均沿用原引用。写入时用[会话所有者登记表](../sema/session.md#arch-sema-fragment-owners)由 `SubstitutionOwner` 反查片段和来源。对本包构造的片段按 `CodeFragmentId` 预留片段和所有槽，按 `SubstitutionIndex` 取该槽的引用。对已加载的片段，通过 `findFragmentOrigin` 在原包的 `OwnerFragmentRef.Substitutions` 中取同下标的槽。模板和片段中的 `Substitution` 都直接引用原构建代中的 `FragmentSubstitution`，同包也写本代 UUID。独立 AST 中预解析占位符的 `SubstitutionOwner` 与 `SubstitutionIndex` 合并成 `Substitution` 字段，采用 [`Atom` 的 `12` 标签](format.md#arch-inkmeta-wire)，未绑定写 `00`。不序列化会话内所有者编号。
3. 解码按[原包限定引用](format.md#校验顺序)定位所属存储，在该包内校验 `OwnerFragmentRef`、`SlotIndex` 与 `OwnerFragmentRef.Substitutions[SlotIndex]` 确实回指同一记录，使用 `IsDynamicIdent` 恢复占位种类，若已有 AST 则须与该节点种类一致。`decodeOrGetCodeFragmentId` 按 `(BuildUuid, OwnerFragmentRef)` 在原包存储去重。用原包 UUID 及片段下标调用 `reserveCodeFragment`，再填槽并经 `finishCodeFragment` 冻结。将引用映射为 `(SubstitutionOwner, SlotIndex)` 交给[拼接器](../sema/expand.md#arch-sema-quote-splice)。所有者回指不作为按值递归边。拒绝缺失、越界、相互冒用的槽以及捕获载荷按值成环。
4. `Capture` 按[捕获用途](../sema/expand.md#arch-sema-quote-splice)编码。`IsPackSequence` 与 `Sequence` 分支一致，保留元素次序及空序列的 `PayloadTypeRef`。普通切片使用 `Value` 中的[符号视图](#arch-inkmeta-values)。`fn.whereClause` 的每个 `Code` 元素在自己的 `ConstructedCodeFragment` 中携带展开标志与 `WherePackOriginRef`，与 [`WhereItems`](#arch-inkmeta-template) 使用相同的起源约定，不能在整组替换上共用标志。

| 记录 | 持久化细节 |
| --- | --- |
| `QuoteTemplate` | 种类表达式（或上下文推断标记）、分组 [`QuoteToken`](../../../src/include/ink/frontend/ast/ast_quote.h) 树、定界符、相邻性位置、原始数值拼写或已解码字符串载荷、插值表达式及每层 `$` 计数，完整保留 [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase) 的延迟解析边界 |
| `ConstructedCodeFragment` | 确定的 `CodeSlotKind`、Token 树、嵌套子片段与已求值捕获的 `FragmentSubstitution[]`。按[替换归属](#arch-inkmeta-quote-owner)区分字符串动态名称 `$#(str)` 与按[声明身份](#arch-inkmeta-values)绑定的成员插值，后者以 `Value` 保留整条记录，匹配规则见 [`meta-quote-hygiene`](../../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene) |
| `HygieneContext` | 起源模块、词法 `ScopeMark` 链、每次宏/装饰器展开的 `ExpansionMark` 链及 `IsCallSite` 标记。读入会话时由 [`HygieneTable`](../sema/resolve.md#arch-sema-quote-hygiene) 映射为本次会话的紧凑 `HygieneId`，严格保持 [`meta-quote-hygiene`](../../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene) |
| `SourceFileLineTable` & `TokenOrigin` | 实例化或拼接跨包模板报错时，将 `SourceFileRef` 经 [`core::SourceManager::addSourcelessLineTableBuffer`](../sema/diagnostics.md#arch-sema-diagnostics) 映射至当前 `SourceManager` 中的无源码虚拟或物理 `SourceId`。删除包 A 的 `.ink` 源码后，仍根据 `PackageRelPathStr`、`ByteLength`、`LineStartByteOffsets[]` 和字节区间输出原文件名、行号和字节列。行表不含行内字符信息，不能单独换算 UTF-16 列或回显原文。IDE 位置见[无源码签名预览](../toolchain/ide/analysis.md#无源码签名预览) |

无源码路径按[片段求值与拼接](../sema/expand.md#arch-sema-quote-splice)恢复 `QuoteToken`。活跃 `QuoteTemplate` 在求值构造时即按种类检查语法。拼接已构造的 `ConstructedCodeFragment` 时复用已捕获的替换项，在目标位置绑定。未执行分支不因读取记录触发求值。多层转义交给[游标回放](../frontend/parser.md#arch-frontend-cursor)。

---

### arch-inkmeta-reflection

**装饰器、属性挂载与编译期/运行期反射记录** `[DONE]`

同一声明在不同展开阶段共用 `DeclHeader`。查询和已捕获的视图分别使用下列记录。

| 查询或机制 | `.inkmeta` 持久化依据 |
| --- | --- |
| [`declShape(T)`](../../semantic/08-comptime-and-metaprog.md#meta-expand-order) 与装饰器 `*DeclInfo` 视图 | 查询按 `TemplateShape` 或具体类型的当前展开骨架生成。已捕获的值按[阶段视图](#arch-inkmeta-stage-view)恢复 |
| 装饰器跨包执行 | `DeclHeader` 关联角色、目标掩码、作用域掩码与 `CheckedHirEvalBody`；`Wrap` 装饰器通过 `FunctionDetail.WrapperOriginalDefRef` 关联各层匿名私有原实现，保留 `wrap.originalCall` 与显式改参调用的区别（见 [`meta-decorator-slots`](../../semantic/08-comptime-and-metaprog.md#meta-decorator-slots)） |
| 属性挂载 `AppliedAttrRecord` | 按 [`arch-sema-attr-pipeline`](../sema/expand.md#arch-sema-attr-pipeline) 记录原属性声明 `EntityRef`、挂载目标、挂载次序、保留策略与求值状态；未求值的依赖属性通过[独立属性语法根](#arch-inkmeta-attr-root)恢复，已求值属性存 `Values` 分区的规范实参引用。仅有 `ReadonlyRecordSlotId` 的挂载写 `AttrRecordSlotRef`，本包每个挂载槽分配一条记录，同值的 `RecordValRef` 可共享。多目标枚举项按[各目标独立挂载](../../semantic/08-comptime-and-metaprog.md#attr-model)，不能因共享语法或相同实参而共享槽 |
| `AttrInfo.asRecord` | 按[跨包原槽映射](#arch-inkmeta-attr-slot)恢复 [`meta-reflect-attribute`](../../semantic/10-reflection.md#meta-reflect-attribute) 所需的挂载身份。运行期 Tag 另按 [`attr-runtime-tag`](../../semantic/08-comptime-and-metaprog.md#attr-runtime-tag) 引用只读静态符号 |
| `typeInfo(T)` | `NominalTypeDetail` 完整保留私有字段、私有方法、声明宿主、继承来源、类虚方法槽与展开后顺序（见 [`arch-sema-reflect-comptime`](../sema/reflect.md#arch-sema-reflect-comptime)）；反射枚举与普通名称查找各自从完整声明关系构建视图，不能只遍历公开导出桶 |
| 运行期反射句柄 | 消费 [`RuntimeReflectPlan`](../sema/reflect.md#arch-sema-reflect-runtime)，按 [`reflect-runtime`](../../semantic/10-reflection.md#reflect-runtime) 与 [`reflect-identity`](../../semantic/10-reflection.md#reflect-identity) 在 `Values` 与 `Symbols` 中只记录反射实体身份与只读元数据符号名，运行期物理地址由目标代码产物重定位提供。具体化后从有序挂载重建 `TypeOccurrence`，保留定义语法的 `MountOrdinal`。[静态记录](../codegen/abi.md#arch-codegen-reflection-records)与[共享比较](#arch-inkmeta-link)均取该具体计划 |

---

### arch-inkmeta-attr-slot

**属性记录槽映射** `[DONE]`

`AttrSlotRef` 的两项为原槽的构建 UUID 与该文件内的槽引用。挂载的 `AttrRecordSlotRef` 与[常量图](#arch-inkmeta-values)中的同类引用均经 `PackageStoreRegistry::resolveOrDecodeAttrRecordSlot` 恢复。首次解码分配只读槽，同时登记 `(OriginBuildUuid, OriginLocalRef) ↔ ReadonlyRecordSlotId`，后续命中复用该槽。核对[挂载身份](../sema/expand.md#arch-sema-attr-pipeline)与所分配的槽一一对应。转发时用 `findAttrRecordSlotOrigin` 反查，当前包分配的槽取本代写出计划中预留的引用。缺失源槽不能用相同参数或值代替。正反映射随会话一起清除。

### arch-inkmeta-stage-view

**被捕获的展开阶段视图** `[DONE]`

```text
StageViewRecord { TargetDef:Ent HostDef:?Ent InstanceKey:?Inst StageOrdinal:N ViewType:Ty OriginalImplDef:?Ent OrderedEntries:[StageShapeEntry] }
StageShapeEntry { Kind:E DeclDef:?Ent InstanceKey:?Inst Syntax:?(@SyntaxBody,N) Bindings:?@Phase1BindingTable ResolvedType:?Ty VisibleAttrOrdinals:[N] }
```

序列化器将[阶段视图](../sema/reflect.md#arch-sema-stage-views)的 `HiddenStageView` 映射到聚合的 `HiddenStageViewRef`，空值仍为空。对非空引用，按 `StageViewId` 调用 `findStageView` 查冻结记录，在 `Values` 分区预留 `StageViewRecord`。解析本次查询用的最终声明、模板或实例不要求遍历此前所有阶段。转发视图时按本包引用表重编码骨架和子视图，保留原声明及完整实例键。

`Kind` 取 `StageShapeKind` 的枚举项名。读回对照[会话记录](../sema/reflect.md#arch-sema-stage-views)核对各字段是否适用、条目顺序与取值。`Syntax` 按[语法正文](#arch-inkmeta-bodies)和正文内节点序号定位，核对节点种类及对应的[定义点绑定](#arch-inkmeta-template)。挂载序号在对应声明的 `AppliedAttrRefs` 中定位，已具体化的挂载按该实例的 `CachedInstantiatedAttrRefs` 核对。阶段视图所需的条目不得随可选缓存省略。同一阶段同一视图的多处引用必须一致。按这份骨架核对 [`meta-decorator-views`](../../semantic/08-comptime-and-metaprog.md#meta-decorator-views) 的公开字段，不用最终布局补齐缺项。通过后调用 `registerStageView` 恢复 `StageViewId`。阶段号和骨架丢失、成员或挂载越界、子视图与根阶段冲突均按[结构校验](#arch-inkmeta-validate)拒绝。

### arch-inkmeta-values

**编译期常量图、静态初值与符号重定位** `[DONE]`

`Values` 分区对不可变编译期常量做有向无环驻留存储。将编译期值持久化进 `.inkmeta`（例如供跨包模板实参或 `AttrInfo` 读取）并不代表该值允许物化到运行期内存；运行期物化资格单独由 [`ValueMaterializer`](../sema/comptime.md#arch-sema-materialize) 按 [`ct-only-types`](../../semantic/08-comptime-and-metaprog.md#ct-only-types) 和 [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) 判定。

```text
ConstScalarOrString { TypeRef:Ty Payload:Scalar }
Scalar = Uninitialized() | Bits(N,X) | String(Str) | Bytes(Blob)
ConstAggregateOrUnion { TypeRef:Ty Elements:[Val] ActiveUnionFieldIndex:N DynamicClassTypeRef:?Ty HiddenBoundMember:?Method HiddenBoundOwnerType:?Ty HiddenAttrRecordSlot:?AttrSlotRef HiddenStageViewRef:?@StageViewRecord }
ConstMetaHandle { TypeRef:Ty Payload:Handle }
Handle = Type(Ty) | Code(FragmentRef) | FuncValue(Method,?Ty,[Val]) | AttrInfoHandle(AttrSlotRef) | RuntimeTypeInfoVal(Ty)
ConstSymbolicPtrOrSlice { TypeRef:Ty Target:PtrOrigin InterfaceTypeRef:?Ty StaticImplTypeRef:?Ty IsReadonly:B SliceLength:?U UsesLogicalSlot:B ByteOffset:U SlotIndex:U SubobjectPath:[U] InnerByteOffset:U }
PtrOrigin = Null() | StaticGlobal(Method) | FunctionSym(FunctionEntry) | ReadonlySequence(Id,@ComptimeReadonlySlot) | ComptimeReadonlyCopy(Id,@ComptimeReadonlySlot) | RetainedStringBytes(Id,@ComptimeReadonlySlot) | StaticReadonlyBytes(Blob) | AttrRecordSlot(AttrSlotRef)
FunctionEntry = Declared(Method) | ClosureEntry(Ty,Ty)
ComptimeReadonlySlot { ElementType:Ty Elements:[Val] }
AttrRecordSlot { RecordValRef:@ConstAggregateOrUnion }
```

`Bits` 的第一项为位宽，第二项为恰好向上取整到字节的低位在前的位串，未使用高位为零。整数位宽由 `TypeRef` 核对，具体整型见 [`type-builtin-scalar`](../../semantic/02-types-and-conversions.md#type-builtin-scalar)，未定型整数见 [`conv-implicit-literal`](../../semantic/02-types-and-conversions.md#conv-implicit-literal)。[`IntegerBits::MaxBitWidth`](../../../src/include/ink/core/numeric/integer_bits.h) 只限制编译器存储容量。浮点保留原始 IEEE-754 位模式。

验证时先往返 `i32` 的值 `1`，再保持类型和值不变，分别换成 64 位和 257 位的 `Bits`，配足各自的字节数。两者均应在[结构校验](#arch-inkmeta-validate)时拒绝。

`(Id,@…Slot)` 按[原包限定引用](format.md#校验顺序)核验。`SubobjectPath` 的每个 `U` 直接还原到 [`PtrPosition` 的完整路径分量](../sema/comptime.md#arch-sema-comptime)，沿宿主类型校验后才允许索引。有布局时按所引位置规则区分完整子对象路径与只保留原始偏移的情况，不从偏移臆造唯一字段。不得经过 32 位临时变量或把尾后位置还原成可访问的子对象。从逻辑槽进入[连续字节范围](../../semantic/08-comptime-and-metaprog.md#ct-slot-addressing)时必须从 `SlotIndex` 和完整路径识别首个有布局子对象，保留其路径前缀与相对该范围的 `InnerByteOffset`，不按整个宿主累加。读回验证范围上界和已知子路径，尾后位置不能重定位到相邻兄弟。`FuncValue` 依次写目标、可选闭包类型及捕获值。

`FunctionSym` 对普通函数写声明及实例，对闭包写 [`ClosureEntryKey`](../sema/types.md#闭包的单槽入口) 的两个类型引用。读回时按[转换规则](../../semantic/02-types-and-conversions.md#conv-implicit-callable)校验闭包和目标类型，重建 [`ConstPtrVal`](../sema/comptime.md#arch-sema-comptime)。静态重定位使用同一入口键，按[发射计划](../sema/emission.md#闭包入口的可达性)查符号。

聚合值按字段或元素顺序保存，子项可为未初始化哨兵。`ActiveUnionFieldIndex` 的无活动项是 `0xFFFF'FFFFU`。`DynamicClassTypeRef`、闭包的捕获槽和 `AttrInfo` 的隐藏绑定与公开字段分别保存，后者沿用[属性原槽](#arch-inkmeta-attr-slot)。`StaticImplTypeRef` 与 `InterfaceTypeRef` 的适用范围由[编译期指针表示](../sema/comptime.md#arch-sema-comptime)决定。

**编译期记录的声明绑定**。按[内建记录分类](../sema/reflect.md#arch-sema-reflect-comptime)检查原声明、宿主与实例。写入和恢复遵循同一规则。

1. [`meta-reflect-decl-identity`](../../semantic/10-reflection.md#meta-reflect-decl-identity) 中每个已初始化的记录值必须使用 `ConstAggregateOrUnion` 并携带 `HiddenBoundMember`。`Method` 在此处只规定[引用编码](#arch-inkmeta-container)，声明种类按记录类型核对。其他聚合的 `HiddenBoundMember` 和 `HiddenBoundOwnerType` 必须为空。未初始化子项保留原哨兵，不产生记录身份。
2. 按[生成视图的阶段与实例上下文](#arch-inkmeta-stage-view)检查适用的完整实例键和 `HiddenBoundOwnerType`。已有具体绑定宿主时必须写该类型，非成员函数或宿主尚未具体化的骨架留空。沿声明关系核对该阶段的成员条目或装饰目标，包括继承来源、所选虚方法与接口默认体，不按消费模块的可见性过滤。公开字段须与该阶段视图一致。声明宿主可以与查询宿主不同。不得按公开名称重选符号。
3. 用 [`EntityRef`](#arch-inkmeta-identity)、规范类型与实例引用还原到当前会话的[隐藏绑定](../sema/comptime.md#arch-sema-comptime)，不持久化进程内 ID。缺少必要身份或类型、声明、实例不匹配按[结构校验](#arch-inkmeta-validate)拒绝。旧格式按[语义包准入检查](#arch-inkmeta-reuse)处理，不以默认值补齐。

`ComptimeReadonlySlot` 引用逻辑序列主体，经原包存储按原槽去重。视图位置留在指针或切片中。`ReadonlySequence`、`ComptimeReadonlyCopy` 和 `RetainedStringBytes` 共用槽的编码，分别按[指针来源](../sema/comptime.md#arch-sema-comptime)恢复，禁止按底层记录种类合并不同来源。[插值捕获](#arch-inkmeta-quote-owner)引用 `ConstSymbolicPtrOrSlice` 时按原 `Target`、位置、只读性及长度恢复，不从视图起点生成新的存储。

[字符串封存](../../semantic/08-comptime-and-metaprog.md#ct-materialize)前借出的仍有效视图，须保存时以 `RetainedStringBytes` 引用原分配对应的只读 `u8` 槽。按整段逻辑字节序列写入，同一来源的重叠视图共槽，等内容的不同来源保留各自的槽。恢复后仅可在编译期使用。字符串值本身用 `String(Str)`，封存后取得的静态视图用 `StaticReadonlyBytes`，无需先发射独立字符串符号。测试同一聚合携带两期视图，往返后前者不能跨期，后者可按静态字节表重定位。

编译期活动求值栈帧、临时堆账本、进程内宿主指针与句柄一律不写入 `.inkmeta`。

[局部持久绑定](../../semantic/08-comptime-and-metaprog.md#ct-var-scope)可在所属块内持有编译期分配。其绑定与存活账本不随函数体发布。仅写出已通过检查的冻结值或跨包可重放的求值步骤。回归时在后续语句借用局部常量所拥有的缓冲，核对重放不会在声明结束时提前清理。

### arch-inkmeta-var-init

**变量初值记录** `[DONE]`

`VarDetail` 按声明及其具体化状态分别投影。发布与解码使用同一张表，未选中的运行期分类、析构标记和值或函数体引用均为空。

| 对象 | 必需载荷 |
| --- | --- |
| 已具体化的运行期全局变量和静态字段 | 同时写 `InitKind` 和 `NeedsExitDestructor`，按 [`HirGlobalVar`](../hir/nodes.md#arch-hir-containers) 复核。初始化种类写枚举项名，`StaticMaterialized` 对应 `MaterializedValueRef`，`DynamicRuntime` 对应 `DynamicInitBodyRef`，`ExternImport` 仅核对导入符号 |
| 已求值的 `comptime const` | `ComptimeConstValueRef` 指向[常量值](#arch-inkmeta-values) |
| 实例字段、待实例化的声明等其余记录 | 无上述载荷 |

`NeedsExitDestructor` 为 `false` 与缺失须区分。实例另有[缓存引用](#arch-inkmeta-template)时核对同一个值。`DefaultExprBodyRef` 独立保存[字段默认值等可重放的语法](#arch-inkmeta-bodies)，不得据此推断是否已经物化。

### arch-inkmeta-blobs

**字节存储的容量与身份** `[DONE]`

`Blob` 使用[记录索引](format.md#arch-inkmeta-wire)区分两种表示。长度不超过 `4 294 967 290` 字节时写 `RawByteBlob`，上界为 `u32.MAX` 减去最长 5 字节的 `N` 前缀。更长时写一条 `ChunkedByteBlob`，按字节次序引用 `RawByteBlob`，除末块外每块恰为该上界，末块非空且不超过上界。写出前校验块数、引用列表和总文件大小，仍无法表示时走[发布容量错误](format.md#arch-inkmeta-capacity)。不得改变[编译期文件读取语义](../../semantic/08-comptime-and-metaprog.md#ct-limits-io)。

使用[分段视图](format.md#容器读写核心类)按窗口读取字节及计算摘要，只有请求完整连续常量时才在核对宿主容量后物化。解码时逐块核对种类、长度、顺序及长度总和，防止溢出。拒绝用分块表示短数据、引用其他分块表、短中间块和总长度不符。`StaticReadonlyBytes` 以根引用为单位，按完整逻辑字节串调用 [`ConstValPool::internReadonlyBytes`](../sema/comptime.md#arch-sema-materialize)。块边界不参与常量判等和重定位，`ByteOffset` 与 `SliceLength` 均相对整份存储校验。跨块视图与原视图共用一个存储身份。

### arch-inkmeta-module-init

**模块启动与静态退出记录** `[DONE]`

本节定义 `PackageStartupManifest` 的数据来源。读取与启动桩发射的执行顺序见 [`ProgramLinker`](../toolchain/driver/linker.md#严格链接执行时序)。

每个普通模块钩子写一条 `StartupInitHook`。`readStartupManifest` 从 `ModuleImportEdge` 取[启动调度](../sema/emission.md#arch-sema-init-order)使用的依赖，包括无钩子且无动态项的中间模块的边。将它们与钩子、模块入口交给调度器。

`ModuleHeader.DynamicGlobalInitRef` 仅在存在模块级动态项时引用 `ModuleDynamicGlobalInit`。`Entries` 按 [`HirModule::dynamicInitEntries()`](../hir/nodes.md#arch-hir-containers) 依序写出，另从[声明位置](../sema/expand.md#arch-sema-decl-position)取得 `TargetPath`。发布与读回均按[模块内全序](../sema/emission.md#arch-sema-init-order)核对目标集合、分类、路径和连续序号。拒绝缺项、重复、与实例动作混用或不满足[初值限制](../../semantic/01-basic-concepts.md#basic-global-init)的记录。无法复验路径时重建受影响模块。`readStartupManifest` 只向调度器交付已核验的聚合入口。

**静态退出登记**。在 `Symbols` 中为每个 `StaticMaterialized` 且 [`NeedsExitDestructor`](../hir/nodes.md#arch-hir-containers) 为真的定义写一条 `StaticExitRegistration`。读写两端从定义和具体实例复验下表、定义模块规范路径、存储及清理符号、记录的完整性和唯一性。`readStartupManifest` 将结果投影到 [`ProgramStaticExitDesc`](../sema/emission.md#arch-sema-init-order)。`StorageKey` 对静态字段取 `Field(X,N)`，对其他对象取 `Global(X)`，载荷分别用[链接记录](#arch-inkmeta-link)的字段身份和[完整声明键](#arch-inkmeta-identity)，不使用文件内引用号。

| `OrderGroup` | `OwnerPath` | `Ordinal` |
| --- | --- | --- |
| `Allocator` | 空 | 0 |
| `Global` | 空 | 模块内展开后的顶层声明序号 |
| `InstanceGlobal` | 独立的完整宿主声明路径 | 宿主产物列表内的声明序号 |
| `StaticField` | 直接声明宿主的完整类型键 | 直接字段序号 |

**实例启动清单**。序列化器将 `SemaCompileOutput::InstanceStartupPlans` 中每个[宿主计划](../hir/nodes.md#arch-hir-containers)写成独立的 `InstanceStartup`，通过 `Symbols` 分区的记录种类枚举。无需修改宿主定义包的 `ModuleHeader`。`HostPathBytes` 的模块段须与 `CanonicalModulePathStr` 一致。`InstanceAction` 沿用 HIR 字段语义，将 `TargetDecl` 转为声明引用，`MangledActionSymbol` 转为[启动入口](../codegen/emit.md#arch-codegen-globals)的字符串索引。

读回时核对同包宿主唯一性、[动作序号](../sema/emission.md#arch-sema-init-order)的连续性、声明所属宿主、动作种类、优先级和所引符号。先按[封口覆盖索引](#arch-inkmeta-link)核对宿主集合，再从该宿主全部已提交的辅助声明按[实例动作生成顺序](../sema/emission.md#arch-sema-init-order)复核动作集合，不能漏掉应执行的动作。`readStartupManifest` 仅投影符号调度所需字段至 `InstanceStartups`，不传递包内声明引用，跨包合并见[链接核验](#arch-inkmeta-link)和[启动调度](../sema/emission.md#arch-sema-init-order)。

---

### arch-inkmeta-call-abi

**Ink 调用 ABI 版本** `[DONE]`

`PackageManifest.InkCallAbiVersion` 取当前工具链的 `CurrentInkCallAbiVersion`（当前为 `3`）。从 `1` 升到 `2` 覆盖[轮询上下文](../codegen/abi.md#arch-codegen-task-abi)新增的 `owner` 字段和[生成器调用](../codegen/abi.md#arch-codegen-generator-abi)。从 `2` 升到 `3` 覆盖[双槽函数值的接管入口](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)与[闭包工厂的环境交接](../codegen/abi.md#arch-codegen-task-abi)。此版本标识同一[有效目标](../sema/session.md#arch-sema-target)下 Ink 函数的调用契约，独立于容器格式、类型键与表头版本。调整[签名分类和封送](../codegen/abi.md#ink-聚合物理分类)、调用约定或后端降低规则时，只要新旧机器调用可能不兼容，就必须递增该版本。升级后端时须核对这一点，即使 IR 签名未变。

物理契约重建、共享定义比较及代码复用均须先通过[语义包准入](#arch-inkmeta-reuse)。无后端的核验器读取同一版本常量。版本变化本身不改变 [`TypeKey`](../../semantic/09-layout-and-ffi.md#ffi-type-key)，也不能单凭此项判定 [C 系外部接口](../../semantic/09-layout-and-ffi.md#ffi-library-boundary)破坏。

### arch-inkmeta-machine-compat

**配套机器码的目标要求** `[DONE]`

`InkMetaSerializer` 对每份配套目标文件或静态库，在必需的 `CompanionArtifact.RequiredMachineFeatures` 写入生成该产物的 [`Session.target().enabledFeatures()`](../sema/session.md#arch-sema-target)。这是后端可使用的完整指令集要求，按生成目标保守核验，不扫描实际指令。解码为 `CompanionArtifactDesc` 时检查名称、顺序和唯一性。空集合也须编码，不能从可省略的 `Dependencies` 补取。

`CompanionArtifact.RelocModel` 与本次 `BackendBuildKey.RelocModel` 同源，记录[解析后的重定位模型](../codegen/driver.md#arch-codegen-reloc-model)。按目标机实际模型写规范名称，不写用户选项 `default`。记录须随配套产物交付，去掉增量分区后仍可检查。用同目标的 PIC 和非 PIC 输入验证要求 PIC 的交付，后者在链接或装载前报 [`INK-M0003`](format.md#arch-inkmeta-diagnostics)。

[链接核验](#arch-inkmeta-link)中，`ProgramLinkVerifier::verify` 对每份参与链接的代码产物检查该集合是否为最终 `Target.enabledFeatures()` 的子集。缺少能力时返回 [`INK-M0003`](format.md#arch-inkmeta-diagnostics)，给出产物路径与缺少的特性。重建后须重新核验。此检查不要求两端 CPU 名称相同，不改变[纯语义导入和同包产物复用](#arch-inkmeta-reuse)的判据。

#### arch-inkmeta-native-imports

**原生导入的持久化与复验**

[提供方式](../codegen/emit.md#arch-codegen-coff-dll)的两个列表都按最终符号名的 UTF-8 字节严格递增，`Kind` 取[目标提供方式](#arch-inkmeta-container)的枚举项名。`Library` 为空仅表示未指定库的普通外链，`Kind` 取 `Static`。列表无项时也写零长度。重复键、乱序、空符号名或 DLL 缺少库名按[正文损坏](format.md#arch-inkmeta-diagnostics)处理。

- `BackendBuildKey.NativeProviders` 保存按当前目标展开且合并后的配置，供[本包产物复用](#arch-inkmeta-reuse)比较。在选择缓存前就能构造，不能依赖本次重新发射。仅改变提供方式也须重新生成受影响的机器码。
- `CompanionArtifact.NativeImports` 保存发射单元选定的绑定，独立于可省略的增量分区。COFF 上覆盖本包所有显式导入及发射时用到的依赖导入。非 COFF 为空。归档取各成员的并集。按[链接记录](#arch-inkmeta-link)核对本包声明及固定依赖中的来源，不能遗漏未产生本地机器指令的声明。下游引用或实例化读同一份记录。
- `ProgramLinkVerifier` 对全部固定代的同名绑定执行[同名组核对](../codegen/driver.md#arch-codegen-link-symbols)。无指定库的普通外链可与明确指定静态库的普通外链合并，保留非空库名。访问方式不同或指定了不同的库则冲突。回归时移除增量分区，核对同一清单仍能识别冲突。

### arch-inkmeta-link

**程序链接前核验** [DONE]

[最终链接驱动](../toolchain/driver/linker.md#严格链接执行时序)将本包和全部参与包的同一批已固定快照交给 `ProgramLinkVerifier::verify`。检查[目标、版本和依赖兼容性](#arch-inkmeta-reuse)、配套代码产物摘要、[机器特性](#arch-inkmeta-machine-compat)与[原生导入记录](#arch-inkmeta-native-imports)。缺记录、畸形载荷或快照不兼容按 [`MetaError`](format.md#arch-inkmeta-diagnostics) 返回。核验期间不运行求值器，不按机器码反推前端结果。

[同包增量候选](../codegen/driver.md#arch-codegen-driver)与[受控装载](../sema/emission.md#arch-sema-loaded-state)均使用独立的 `PackageStoreRegistry`。先用 `inheritPinnedPackages` 从已固定的注册表为各包建立本批的存储对象，共享[固定代的读租约](#arch-inkmeta-publication)和[只读容器](format.md#容器读写核心类)，保留原始路径、包名、构建代、直接边、[有效特性](#arch-inkmeta-feature-variant)与配套产物，不重开可能已切换的清单。存储间指针和会话映射不沿用。受控装载从[批次输入](../toolchain/driver/linker.md#arch-driver-managed-loader)接入新增包时，随附的已加载依赖只校验包名与原固定代，不替换已提交的绑定。新增包挂载完毕后对完整集合执行 `wireAndVerifyAllDependencies` 和同一 `verify`。准备失败时释放本批注册表，原注册表保持不变。回归时在追加前切换磁盘上的旧包清单，验证装载器仍核对原代，并拒绝依赖不同代的新输入。

[受控装载](../toolchain/driver/linker.md#arch-driver-managed-loader)在持有该环境变更权期间从同一已提交快照继承、核验和移交，准备表不参与并发查询。原快照读者退出前不得回收其存储或借用的只读对象。登记服务需要的映射和产物租约另按[进程退出服务](../codegen/emit.md#aot-运行时入口)保持。

对[发射计划](../sema/emission.md#arch-sema-emission)中的真实链接实体保存 `RuntimeSymbol`。另按[包内封口结果](../sema/emission.md#arch-sema-link-symbols)逐声明保存全部 Ink 导入和导出，含未引用的导入，不能按修饰名折叠。`FfiDirection` 取 `Import`、`Export`，其他实体取 `None`。由 `EntityRef` 定位定义模块和原声明，每条外部声明与符号、规范类型及变量只读性相互核对。缺记录时不得用机器文件的未决符号表代替。

[闭包单槽转发桩](../sema/emission.md#闭包入口的可达性)的 `SymbolKind` 为 `ClosureEntry`，`ClosureTypeRef` 和 `SymbolTypeRef` 分别引用[入口键](../sema/types.md#闭包的单槽入口)的闭包类型与目标函数类型，`EntityRef` 和 `OptionalInstanceRef` 指向转发的调用体及其实例。核对转发目标、修饰名及[常量重定位](#arch-inkmeta-values)引用的入口。其他符号的 `ClosureTypeRef` 留空。

`GeneratedLinkSymbol` 从后端的实际外链定义计划逐项产生，包括隐藏外链和可合并定义。排除本地链接、仅引用项和已有显式外部声明的条目。保留[平台最终名](../codegen/driver.md#arch-codegen-link-symbols)，将 `Source` 和 `Span` 转为原始位置引用。`ProviderRole` 与 `SymbolKind` 使用[生成记录](#核心类字段与接口)的枚举名，`DefinitionKey` 用生成用途标签与完整宿主身份编码，内部符号用 `(S,X)` 写[种类标签和未压缩的原始载荷](../sema/types.md#arch-sema-mangler)。`AllocatorBridge` 须核对分配器定义与对应桥接方向。固定运行时入口从[目标契约](../codegen/emit.md#aot-运行时入口)取得，不依名称前缀推断角色。

[宿主入口适配器](../codegen/driver.md#宿主入口适配器)沿用 `GeneratedLinkSymbol` 的 `Generated` 角色和 `Function` 种类。`DefinitionKey` 按 `(S,X)` 编码用途标签 `ProgramEntry` 和入口的[完整声明键](#arch-inkmeta-identity)。`PackageMetadataStore::hasProgramEntryAdapter` 从 `Symbols` 读取此标签，验证本包根模块中的声明身份及目标 CRT 的最终名和物理契约。无记录返回 `false`，单包多条或记录不符报 [`INK-M0002`](format.md#arch-inkmeta-diagnostics)。无需恢复 `SemaSession` 或读取可选的增量输入。

`PhysicalContract` 用[规范字段编码](format.md#arch-inkmeta-wire)的 `[Field]` 表示[目标 ABI 分类结果](../codegen/abi.md#目标-abi-分类结果)中的 `hir::PhysicalFuncAbi` 或数据布局和只读性。按 `SymbolKind` 选取唯一投影。

- 函数按 `PhysicalFuncAbi` 的全部成员递归生成[稳定字段表](format.md#arch-inkmeta-wire)，枚举项用 `04`、嵌套记录用 `11`、序列用 `10`、缺失的映射用 `00`。检查 `PhysicalType` 的形状、元素计数、打包标志、各分量字节区间和参数映射。保留空序列与默认值。
- 数据用 `StorageType` 和 `IsReadonly` 两项，后者为 `01`。两类契约里的有效 `StorageType` 统一写 `11`，内含 `TypeKey`（`14 X` 完整类型键）和 `Layout`（`11`，按 `ConcreteTypeLayout` 及其内嵌字段投影，类型与声明替换为完整键）。无存储类型写 `00`。读回按相同字段表逆向核对布局、角色和分类输入。其他引用沿用下文 `StructuralSummaryBytes` 的替换规则。

核验和[版本比较](../toolchain/inspect/meta.md#arch-inspect-diff)共用 `ProgramLinkVerifier::recoverPhysicalContract`。它从固定快照中的 `RuntimeSymbol`、签名和布局恢复声明，在核验用的 `hir::TypeTable` 与 `hir::LayoutTable` 中重建分类输入。对显式外部函数先调用 [`computeWin32ParamStackBytes`](../hir/types.md#装饰参数字节数)，按其 64 位结果复核[平台最终名](../sema/session.md#arch-sema-target)。无值或名称不符时在 `classifyFunctionSignature` 前返回 `INK-M0002`。对这些声明与[固定运行时入口](../codegen/emit.md#aot-运行时入口)使用同一个 `hir::TargetAbiClassifier` 与字段投影。核验不需要 LLVM。发布时逐项与实际外链计划核对，拒绝缺项和重复。同一生成实体的 `RuntimeSymbol` 仅供语义引用，不能作为第二份提供者。

`CompanionArtifact.RequiredCompilerSupport` 取[目标辅助库](../codegen/emit.md#目标辅助库)的实际引用。每项按 `CompilerSupportRef` 顺序写平台最终名和上述 `PhysicalContract`。每份产物按最终名的 UTF-8 字节序排列，归档取各成员的并集。只合并同名同契约项，同名异契约不能发布。`ProgramLinkVerifier::verify` 对未写入包的 `AdditionalSupport`（如新生成的启动桩引用）与各配套产物的引用一起按目标辅助入口表复核全名和物理契约，再交给[程序范围的同名检查](../codegen/driver.md#arch-codegen-link-symbols)。

`InkMetaSerializer` 将 [`SemaCompileOutput::CompactSymbols`](../sema/types.md#arch-sema-mangler) 逐项写入 `Symbols`。每个紧凑内部名对应唯一一条 `CompactSymbol`，包括只有引用的名称。载荷取完整原始字节，复用[分块存储](#arch-inkmeta-blobs)。核验时按名称中的 `KindTag` 与载荷调用 `SymbolMangler::formatInkInternalSymbol` 重算名称，核对格式、记录唯一性以及其他符号和启动记录引用的紧凑名是否齐全。仅检查内部名，不能按字面前缀将显式 FFI 声明当作内部符号。缺项或不符报 [`INK-M0002`](format.md#arch-inkmeta-diagnostics)。跨包按紧凑名归并，完整载荷不同即为链接冲突。本核验器的输入仅覆盖本次链接的固定闭包。要将紧凑名和下列共享定义检查用于后续装载，所需的历史记录与执行状态见[已装载状态边界](../sema/emission.md#arch-sema-loaded-state)。

**封口覆盖索引**。`PackageManifest.Coverage` 从[发射封口](../sema/emission.md#arch-sema-emission)和[已提交的宿主产物](../sema/emission.md#arch-sema-init-order)独立投影，在枚举准备写入的 `Symbols` 记录之前固定。只索引身份和归属，比较内容、动作与符号仍各自只存一份。

- `SharedKeys` 取下文每种共享实体应有的 `(EntityKind, CanonicalTargetKeyBytes)`，沿用同一标签域与完整键。按两项的无符号字节序排列。用语义与机器定义计划核对需发射的入口、存储及表。
- `StartupHosts` 按完整 `HostPathBytes` 排序，第二项为相应 `Outputs` 的顶层辅助声明数。读回按 `InstantiationHostInfo` 归组，按[声明位置](../sema/expand.md#arch-sema-decl-position)从 `DeclHeader` 重建有序引用并核对数量，保留零项宿主。以实际提交的宿主为准，不能由已写动作反推，也不因观察到类型或布局缓存就补出计划。
- 发布和读回都按包核对两组键与相应 `OdrVerificationDigest`、`InstanceStartup` 记录一一对应，无重复、遗漏或多余项。核对承载声明、宿主身份、符号与[动作](#arch-inkmeta-module-init)，若存在 `CachedOutputDeclRefs` 则交叉比较。缺少可选缓存不能绕开检查。读回不一致报 [`INK-M0002`](format.md#arch-inkmeta-diagnostics)，只有全部通过才允许跨包分组。该索引用于发现记录缺漏，不能证明同时伪造索引与内容的包来自可信发布者。

1. 目标 ABI 分类与实际外链计划就绪后，只有 `InkMetaSerializer` 在发布时为[封口结果](../sema/emission.md#arch-sema-emission)中的每份共享定义生成一条 `OdrVerificationDigest`，包含未直接导出的实例和表。键和比较内容的范围由 [`ffi-shared-definition`](../../semantic/09-layout-and-ffi.md#ffi-shared-definition) 各行定义。`EntityKind` 按实体分别取 `Type`、`Function`、`StaticField`、`InstanceGlobal`、`VTable` 或 `InterfaceTable`。`CanonicalTargetKeyBytes` 对类型和类表写完整类型键，对接口表写两段 `X`（实现类型键、接口类型键），对字段写 `(X,N)`（宿主键、直接序号），对实例私有顶层全局写[完整声明键](#arch-inkmeta-identity)，共享函数及闭包转发桩沿用上文内部符号 `DefinitionKey` 的完整字节。
2. `StructuralSummaryBytes` 存**完整**比较内容。对该行规定的语义结果按 [`[Field]`](format.md#arch-inkmeta-wire) 规范化，类型记录按实际 `(ContainerDef, InstanceKey)` 的 [`OrderedDecls` 和 `DeclarationPositions`](../sema/expand.md#arch-sema-decl-position)写入一条跨成员种类的有序声明序列，用声明头和实例详情取种类、可见性及已定型签名，未定型模板取[定义身份](#arch-inkmeta-identity)。由具体名义类型信息补齐基类、接口和判别值，再关联布局与 [`RuntimeReflectPlan`](../sema/reflect.md#arch-sema-reflect-runtime)。不从按类别分组的成员列表、反射过滤结果或已发射方法集合推断声明顺序。函数取具体签名、完成绑定的定型 HIR 与上述物理契约，闭包转发桩取转发目标的完整身份及桩与调用体两端的物理契约（共享调用体独立核验），字段和实例私有顶层全局区分 `InitKind`（静态初始化取原始物化值和按偏移排序的重定位，运行期动态初始化取规范化的 `DynamicGlobalInit` 定型 HIR，两类均核对 `NeedsExitDestructor`），表取表头、父表及顺序槽。只投影该行规定的可比较信息。按上述稳定字段表读取对应记录的成员，按种类选取必需字段和嵌套记录。物理分类使用同一 `PhysicalContract`，反射取[具体实体记录](#arch-inkmeta-reflection)的完整键、可用性、值与有序列表，包含 `TypeOccurrence`，不重复记录键的快速哈希。检查字段表、专用引用与顺序后才接受比较串。[退出登记](#arch-inkmeta-module-init)的排序信息不参与共享定义身份。将每个文件或会话引用换为对应完整键、字节或内联值（在本节的物理契约及比较串中以 `14 X` 表示），重定位目标带子偏移。函数内部槽与节点按规范遍历首次出现重编号，去除位置、调试信息、诊断掩码和构建代。`ContentDigest` 为该字节串的 SHA-256。完整内容独立于 `EvalBodyRef` 的发布资格。
3. 读回时核对载荷结构与键，重算 `ContentDigest`，与记录不符按[正文损坏](format.md#arch-inkmeta-diagnostics)处理。核验器按 `(EntityKind, CanonicalTargetKeyBytes)` 分组，组内摘要不同即冲突，相同仍逐字节比较完整载荷。将逐声明的外部符号和生成定义交给[程序范围核验](../codegen/driver.md#arch-codegen-link-symbols)。对独立兄弟包再汇总 `PackageManifest.GlobalAllocatorRef`，按完整声明和实例身份去重，出现多个不同定义亦报冲突，见 [`mem-new-delete`](../../semantic/03-memory-and-ownership.md#mem-new-delete)。
4. 对[实例启动清单](#arch-inkmeta-module-init)按完整 `HostPathBytes` 分组。组内核对定义模块，逐项比较目标的完整声明身份、序号、入口和可选优先级，包括列表长度。定义不一致报冲突，不能将不同的列表求并集。辅助声明涉及的共享定义仍分别按上述规则比较。
5. 冲突返回 `ProgramLinkConflict`，保留实体或最终符号、双方包、模块、位置和不一致项。通过后才允许合并和重定位。静态字段、实例私有全局和可取址入口的合并交给[后端](../codegen/emit.md#arch-codegen-globals)。

### arch-inkmeta-publication

**不可变代码产物与单一清单发布** [DONE]

1. `PackagePublication::begin` 为本次发布分配新的 `BuildUuid`，在清单路径的跨进程发布锁内登记本代写入占用，以 `OutputCodeArtifactPath` 为命名基准在同目录独占预留带 UUID 的新路径。写入占用持续到提交或中止。碰撞时换代重试。`codeArtifactPath()` 只交给本代写入方，已发布路径始终不可覆盖。`OutputInkMetaPath` 是唯一切换点。
2. 本代配套文件落盘并关闭后，`InkMetaSerializer::emitPackageMetadata` 回读该文件并计算 SHA-256，根据[构建驱动](../codegen/driver.md#arch-codegen-package-archive)传入的 `ArtifactKind` 和本代预留路径，将产物种类、实际路径（相对清单目录）和摘要写入 `CompanionArtifact`。按规范模块路径、展开序和完整类型键等稳定顺序先预留记录再填交叉引用，处理指针递归时复用预留槽，不采用散列表迭代顺序。若两输出位置不能相对寻址，使用规范绝对路径。
3. `PackagePublication::commit` 再次取得发布锁，取得本代读租约，用 [`seal` 与 `openMemory`](format.md#容器读写核心类)固定将要写出的同一份清单字节。在本轮独占的 `Registry` 中预登记本包，按[加载规则](#arch-inkmeta-reuse)核对包名、构建代、引用、产物与已经固定的依赖。提交前不得对外暴露待发布项。
4. 在锁内调用 [`writeAtomicallyToFile`](format.md#容器读写核心类)一次切换清单。切换前失败时撤销预登记、释放新租约，由发布对象清理未提交文件或留给后续回收，不触碰旧代。切换成功即提交，`emitPackageMetadata` 直接返回该注册表持有的 `PackageMetadataStore`，不得再按路径重开。后续清理失败不能撤销或删掉已发布产物。
5. 其他读者在同一把锁下打开清单并取得该代跨进程读租约，然后才释放锁。`PackageMetadataStore` 持有租约直到最后一次使用（含延迟打开代码产物、启动桩及最终链接）。`clean` 清理当前代时，在同一锁内核实目标代并原子撤销它的清单，阻止新读者取得该代。只回收旧代时不得撤销当前清单。回收方在锁内核对清单、写入占用及读租约，只删除已确定非当前、已结束写入且没有读者的代。无法证明无人使用时保留。已持有快照的读者在清理或换代后仍能打开原产物。

### arch-inkmeta-dependency-edges

**包依赖边** `[DONE]`

`DependentPackage.IsDirect` 表示发布包对该包有直接的构建依赖。包驱动把[本次依赖输入](../codegen/driver.md#arch-codegen-dependency-fallback)的标记随预期包名和路径交给 `loadAndRegisterPackage`。注册表按规范包名保留直接边。既直接又经其他包可达时仍只写一项，标记为真。未使用的直接依赖也保留。此标记不从源码 `import`、隐式模块边或实际读取记录推导，不参与名称可见性判断。

`emitPackageMetadata` 从本次注册表枚举依赖闭包，用 `isDirectDependency` 填本包各项。已有包的清单始终相对该包解释。同包增量复验将候选清单逐包与 `InkMetaDependencyVerifier::CurrentDependencies` 比较，核对包名集合、版本、构建代及标记，任一不符即未命中。检查工具和仅链接的调用方可不传第三参数，不改写所读清单。

### arch-inkmeta-feature-variant

**发行包的有效特性与变体选择** `[DONE]`

`InkMetaSerializer` 将编译本包时传入的 `PreprocessorStandardOptions::FeatureEntries` 写入 `PackageManifest.EffectiveFeatures`。按名称的 UTF-8 字节严格递增排列，保留假值，空表写零项。解码时按[外部键校验](../frontend/preprocessor.md#arch-frontend-preproc-keys)核对名称已经是合法规范形式，拒绝非法、非规范、重复或乱序的名称，报 [`INK-M0002`](format.md#arch-inkmeta-diagnostics)。该表随清单发布，即使未写增量缓存或预处理摘要不可用也要保留。它只记录包特性，与[机器指令集要求](#arch-inkmeta-machine-compat)和[格式特性位](format.md#必需特性登记)分别核验。

`PackageMetadataStore` 在登记前将核验通过的键值复制到自有 `EffectiveFeatures`。登记后该表只读，`effectiveFeatures()` 返回的引用与存储同寿命。`inheritPinnedPackages` 复制表内容，`clearAllSessionBindings` 只清会话数据，不能清除该表或使其引用失效。

`comptimeFileRequest()` 返回同一固定代清单的[声明请求](#arch-inkmeta-reuse)，与特性表一起核验和继承。它不访问会话，也不返回发布者的有效权限。

`WorkspaceResolver` 结合[工作区请求](../toolchain/workspace/manifest.md#arch-workspace-features)和[候选来源及锁定](../toolchain/workspace/manifest.md#arch-workspace-variant-discovery)选择无源码包。特性匹配只是候选条件之一，仍按[变体发现](../toolchain/workspace/manifest.md#arch-workspace-variant-discovery)与依赖图上的构建代、版本和目标要求联合核验后才能选定。区分以下两种输入。

- 没有请求重新选择该包的特性时，沿用已选发行变体的表。直接挂载固定清单的工具同样使用该表。
- 要求重新选择时，从该版本随附的工程清单或发行索引取得特性声明、默认列表和激活关系，作为工作区求值的输入。只接受 `EffectiveFeatures` 与最终请求表逐键逐值相等的变体。缺少求值依据时不能从编译结果逆推激活关系。无法证明匹配或无匹配变体时，报 [`INK-M0003`](format.md#arch-inkmeta-diagnostics)，列出包、请求路径及缺失依据或差异项。

选定后，按[依赖图](#加载与依赖复验)核对原包构建代。禁止用消费包自身的特性表或预处理摘要替代对目标包的核验。

### arch-inkmeta-reuse

**按需加载与失效复验** [DONE]

当前工具链的语义版本常量为 `CurrentSemanticsVer = "ink-sema-2026-12-23.5"`。语言判定或可观察语义变更时更新此常量。写入方将它原样写入 `PackageManifest.SemanticsVer`，读取方在打开语义视图前逐字节核对。合法清单中的版本不等走下述版本不兼容路径，记录本身损坏按[格式诊断](format.md#arch-inkmeta-diagnostics)处理。该版本独立于预处理环境的 [`ink.version`](../../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond)、[源码包的最低语言版本](../toolchain/workspace/manifest.md#最低语言版本)和[容器格式](format.md#arch-inkmeta-wire)。

`PackageManifest` 固定[有效目标](../sema/session.md#arch-sema-target)的架构、OS、`abiEnvironment()`、`abiFlags()`（按规范标志的 UTF-8 字节序排序去重）、指针宽度和端序，另记后端、语义、工具链、表 ABI 与类型键版本及[依赖传递闭包](#arch-inkmeta-dependency-edges)。原生提供方式是产物配置，新增字段由格式特性位标识。序列化器将[表 ABI 版本](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)的当前值写入每份 `PackageManifest.TableAbiVer`，包括没有分派表或未请求反射的包。

**固定快照的准入顺序**

1. 通过[目录检查](format.md#校验顺序)后，在解码清单前要求 `RequiredFeatures == CurrentSemanticFeatures`。当前集合来自[必需特性登记](format.md#必需特性登记)。只按当前映射解码，不按次版本或特性子集选择旧解码器。[离线清单查看](../toolchain/inspect/meta.md#清单读取范围)只在本步通过后读取其限定的记录，不据此判定 ABI 兼容。
2. 打开语义视图时，要求每个包的 `TableAbiVer` 精确等于当前工具链采用的[表 ABI 版本](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)，按上文检查语义版本，并独立核对 `InkCallAbiVersion` 等于当前[调用 ABI 版本](#arch-inkmeta-call-abi)。`TypeKeyVer` 必须等于当前[类型键版本](../../semantic/09-layout-and-ffi.md#ffi-type-key)，在读取声明索引或复用代码前检查。解码声明键、实例键和类型键时逐项检查版本前缀与清单一致，内部键畸形报 [`INK-M0002`](format.md#arch-inkmeta-diagnostics)。
3. `loadAndRegisterPackage`、`loadInspectionRoot`、增量复用、启动清单、链接核验和[受控装载](../toolchain/driver/linker.md#arch-driver-managed-loader)共用通过检查的视图。检查完成前不得恢复布局、读取或比较[静态反射记录](../codegen/abi.md#arch-codegen-reflection-records)、绑定符号或执行启动动作。

旧键不能参与比较、排序或查询命中，缺少必需位或版本不符时按[回退条件](../codegen/driver.md#arch-codegen-dependency-fallback)从源码重建，固定外部代或无法重建的依赖报 [`INK-M0003`](format.md#arch-inkmeta-diagnostics)。下列路径分别判定。

| 入口 | 复验 |
| --- | --- |
| 导入已发布包 | `verifyTargetAndPreprocCompatibility(Store, false)` 按本节核验版本及目标布局 ABI。使用定义包已裁剪的模板，不要求调用方与定义包的预处理摘要相同。兼容时可恢复接口和可求值体。 |
| 同包源码增量 | `verifyTargetAndPreprocCompatibility(Store, true)` 再核对包与工具链版本、全部有效目标配置（含后端）、自举模式、[依赖清单](#arch-inkmeta-dependency-edges)及[预处理器](../frontend/preprocessor.md#arch-frontend-preprocessor)返回的 `std::optional<PreprocessorEnvDigest>`。本次或上次为 `nullopt`，或两份摘要不同，都不能复用同包缓存。空值可随本次成功构建发布 |
| 复用查询 | 先验证下列语义输入和查询依赖。`Dependencies` 可省略，省略或缺少 `Complete` 证据时只视为缓存未命中。已发布依赖包中的可选实例缓存也须按本次实例化环境复验，不能证明等价时按[模板恢复](#arch-inkmeta-template)重新实例化 |
| 复用代码产物 | `canReuseCodeArtifact` 要求整包语义复验成功，且 `BackendBuildKey`、产物种类、符号依赖、实际文件及其摘要全部匹配。只改变优化级别、调试信息等级、重定位模型等非 ABI 选项时，可保留有效语义结果并重做机器码。需要的 HIR 未缓存则从源码补算。[驱动](../codegen/driver.md#arch-codegen-driver)确认 AOT 产物可复用后才可保留旧代并跳过发射 |

**语义输入与反向失效**

1. `BuildInputs` 的告警字段见[同包告警](#arch-inkmeta-warnings)。源码集合以包内相对路径及内容摘要记录，以规范路径记录包根与依赖资源根。`SessionOptions` 除[扩展规则名](#arch-inkmeta-warnings)外还记录 [`SemaSessionOptions`](../sema/session.md#arch-sema-session) 中未在其他字段单列的全部生效配置（键为字段名，布尔值写 `0` 或 `1`，字符串写原值），不重复写入下述请求与权限表。即使源码集合相同，[单测版本](../toolchain/workspace/scheduler.md#arch-workspace-test-graphs)的 `IsUnitTestBuild` 与普通版本也必须在本次复验中区分。[请求控制信号 `Cancel`](../sema/query.md#arch-sema-query-cancellation) 不写入配置，也不参与复验。`SingleFileRootSource` 仅在[单文件模式](../toolchain/driver/inkc.md#arch-driver-package-roots)下写入规范物理路径，键的有无与路径均参与复验。`Limits` 取[当前生效的全部资源上限](../sema/session.md#arch-sema-config)，保留选源与校验后的实际值，含有效的零额度和低于默认值的深度。`BackendBuildKey` 用后端提供的实际配置，`DebugInfo` 取 [`codegen::DebugInfoLevel`](../codegen/driver.md#arch-codegen-driver) 的规范枚举项名，由驱动转为字符串传入。其中的机器特性按名称排序去重。缺少任一必需输入、预算或策略变化时重算对应语义及下游产物。
   - `PackageManifest.ComptimeFileRequest` 从本包会话的同名字段取得声明请求，依次为 `AllowComptimeAbsIo` 和 `AllowComptimeOutsideIo`。按[请求与授权](../toolchain/workspace/manifest.md#arch-workspace-comptime-access)取得当前有效许可。无源码依赖即使不含 `Dependencies` 也能独立提供声明请求，不能以其历史授权作为本次许可。
   - `BuildInputs.PackageFileAccess` 保存本次会话同名表。每项为规范包名及上述顺序的两个有效权限，按包名 UTF-8 字节递增排列，拒绝重名。按包核对本次请求与生效表、原包清单和[依赖闭包](#arch-inkmeta-dependency-edges)中相应的请求，历史权限不能超出对应声明。同包声明请求变化即使不影响当前有效值，也须重新发布正确的请求。缺少所需的包、资源根或配置证据不能复用。
2. 源码集合或文件变化时重建受影响的模块树与声明索引。`verifyCachedQueryDependencies` 按[依赖映射](#arch-inkmeta-dep-mapping)恢复完成查询的边与探测，在本次索引上依[采集规则](../sema/query.md#arch-sema-query-dependencies)原样重放。按该映射的完整性要求复核各边的结果版本、每项探测的 `Found` 与 `ResultHash`，并复验该查询的 `FileDeps`。沿反向边使变更传播到消费者与代码产物，不能证明影响范围时重算整包。
   - 按[首次展开顺序](../sema/driver.md#arch-sema-instantiation-order)与[逻辑工作量](../sema/comptime.md#arch-sema-eval-budget)分别证明模板深度和求值预算结果等价。配置、顺序规则版本和完整输入相同时，可复用同包整次成功结果。局部查询边或已缓存实例本身不证明首次请求的路径、剩余额度与已提交效果相同。缺证据时沿规范顺序从可验证的边界重新执行，不给缓存命中额外额度，也不重复计入撤销的工作。
3. `verifyExternalFileDependencies` 按每次读取的原基准模块、目录和原路径，以 `ReadKind` 选择本次 [`SandboxFileReader`](../sema/comptime.md#arch-sema-file-reads) 的对应入口。保留消费模块归属，按已记录的来源包与执行包分别核对本次许可，只从[沙箱实际文件](../sema/comptime.md#arch-sema-file-reads)取值，不用编辑器源码覆盖层代替外部资源。重新执行[权限与读取检查](../../semantic/08-comptime-and-metaprog.md#ct-limits-io)。比较规范解析结果、成功与否、字节数与成功读取的内容摘要。返回空可选值的读取（含超出目标可表示长度的文件）记失败、长度 0、摘要为空，成功的空文件保留空内容的摘要。读取模式缺失、权限或存在性变化、无法证明失败结果仍等价时不得复用。缺少查询归属时使整个消费模块失效。硬错误不能当成返回空值。
4. 输入差异触发重算，不作为已发布包损坏报告。读取错误或记录结构不合格沿[元数据错误通道](format.md#arch-inkmeta-diagnostics)处理。

## 加载与依赖复验

1. **解析全局包依赖图**：登记模块前核对整个编译会话中同一规范模块路径必须解析到唯一包来源与同一 `BuildUuid`。若 B 和 C 分别依赖包 A 的两个不兼容构建且无法统一重编，立即报告两条依赖路径与构建冲突（[`INK-M0003`](format.md#arch-inkmeta-diagnostics)），禁止按加载先后覆盖或篡改 `TypeKey`。
2. **两阶段恢复声明与类型**：恢复模块树和 `NameBucket` 索引；解码互相引用的指针递归类型时，先在会话 `TypeTable` 中预留名义 `TypeId` 并写入映射表，再解码字段与方法签名。
3. **无源码外部文件基准**：`SourceFileLineTable` 记录原包名与包内相对路径。B 首次实例化 A 的模板并触发 `readFile("cfg.json")` 时，导入方通过 `PackageResourceRootMap` 映射回 A 原文件所在目录执行 [`SandboxFileReader`](../sema/comptime.md#arch-sema-comptime) 沙箱检查；缺少 A 的资源根映射时直接报 [`INK-S0932`](../sema/diagnostics.md#编译期求值反射与封口-ink-s0900)，严禁回退读取 B 目录下的同名文件。
4. **预校验与整会话重建**。`InkMetaModuleProvider` 将 `MetaError` 的 `(ArtifactPath, Section, RecordIndex, ByteOffset)` 连同种类和说明映射为 [`sema::ModuleLoadError`](../sema/session.md#arch-sema-session) 经 `std::expected` 上抛。路径取实际失败的 `.inkmeta`。懒读 I/O 保留 `NativeError`，将阶段写入 `Message`，按[元数据诊断](format.md#arch-inkmeta-diagnostics)分流。由 [Sema 的加载失败通道](../sema/driver.md#arch-sema-load-failure)跨查询和候选边界交付包驱动。`PackageCompiler` 预校验与懒解码期间使用缓冲式 `DiagnosticConsumer`，仅在符合[依赖清单与源码回退](../codegen/driver.md#arch-codegen-dependency-fallback)条件时重建，禁止局部回滚。

### arch-inkmeta-warnings

**同包语义告警的保存与重放** `[DONE]`

`BuildInputs.SessionOptions` 用 `ExtensionLintNames` 保存[注册表](../sema/diagnostics.md#arch-sema-lint-allow)的 `extensionNames()`，按规范名 UTF-8 字节序排列，用单个逗号分隔。标识符中不能出现逗号，空集合写空串。复验[语义输入](#arch-inkmeta-reuse)时比较这一项，避免清单变化后误用旧的未知名称诊断。

`BuildInputs.LintOverrides` 按原顺序写入 [`SemaSessionOptions::LintOverrides`](../sema/session.md#arch-sema-session) 各项的 `LintName`、`Level`，保留重复项。没有覆盖时写空序列。复用同包语义和查询前逐项与本次输入比对，缺失或不一致时重新检查，不能仅用旧告警重放来推断本次成功。

`BuildInputs.Warnings` 记录本包本轮 Sema 经[语义告警策略](../sema/diagnostics.md#arch-sema-lint-policy)处理后实际交付的告警。`SemanticWarning` 隐含[交付级别](../toolchain/diagnostics.md#arch-core-diagnostic-severity)为 `Warning`。发布与恢复均核对该级别，升格为错误的诊断不能进入此表。按提交顺序保存每次发出的记录与关联信息，相同位置或相同消息仍可出现多次。完整且无告警写空序列。无记录或无法证明完整时不允许跳过整包语义检查。导入时不重放被导入包构建时的告警。

- `Kind`、关联项首字段和参数首字段分别为 [`DiagnosticKind`、`DiagnosticRelatedKind` 和 `DiagnosticArgumentName`](../../../src/include/ink/core/diagnostic/diagnostic.h)。按原有序列写入参数和相关说明，`WarningValue` 的分支对应 `DiagnosticArgumentValue` 各项，文本保存原始字节。只接受已登记的语义告警，按[诊断定义](../sema/diagnostics.md#arch-sema-diagnostics)验证各参数的种类和取值。不得写入已渲染的终端文本。
- `WarningSite` 为原文件行表、起始和结束字节偏移，无位置时写空。按[诊断起源](#arch-inkmeta-fragments)恢复主位置及各条关联位置，在本次会话优先使用内容一致的源码。校验完整批次后恢复 `core::Diagnostic`，由[包编译驱动](../codegen/driver.md#arch-codegen-driver)直接提交，不二次应用同一策略。不能确定文件和位置仍对应时取消命中。
- 只复用部分查询时，不能提交上一轮整包记录。对依赖方请求的实例也须核对当前实例化环境与告警策略，不能用定义包构建时的告警替代消费包的检查。若无法证明所跳过的检查不会遗漏、重复或改变告警次序，则对相应部分重新检查。只重做发射而完整复用语义时，沿用该批次并随新一代保存。

## 核心类、字段与接口

`PackageStoreRegistry` 按值保存资源根映射并独占所有 `PackageMetadataStore`。`loadAndRegisterPackage` 通过私有构造函数注入所属注册表和[读租约](#arch-inkmeta-publication)，核对 `PackageManifest.PackageNameStr` 与 `ExpectedPackageName` 相符后才登记，`artifactPath()` 始终返回该清单路径，失败时也将路径保留在 `MetaError.ArtifactPath` 且不发布该存储。包名不符返回 `INK-M0003`。仅供[离线检查](../toolchain/inspect/meta.md#检查所用的依赖闭包)的 `loadInspectionRoot` 在同一读租约内从根文件清单取得自身包名并登记，避免探测后另开文件切换到不同代。在 `wireAndVerifyAllDependencies` 完成前只可读取[清单及其直接引用的依赖、配套产物和所需字符串](#arch-inkmeta-container)。缺失原包或构建代不符走 `INK-M0003`。注册表先于 `SemaSession` 创建并在会话释放后销毁。重新建会话或将注册表交给[构建结果](../codegen/driver.md#arch-codegen-driver)前调用 `clearAllSessionBindings`，同时清除全局去重表及每个存储的会话映射和 Arena 指针。

[只检查快照](../toolchain/workspace/scheduler.md#arch-workspace-check-identity)在 `clearAllSessionBindings` 前调用 `visitSessionOrigins`。注册表只读遍历当前会话已解码的来源表，不触发新加载。回调按值复制所需字段，不持有存储内指针。

- `VisitRecord` 依次取得原构建 UUID、[记录种类](format.md#arch-inkmeta-wire)、原 `LocalRef` 和本会话编号。遍历各原包存储的 `QuoteTemplate`、[`ConstructedCodeFragment`](#arch-inkmeta-quote-owner)、[`ComptimeReadonlySlot`](#arch-inkmeta-values) 解码表及注册表的[属性槽映射](#arch-inkmeta-attr-slot)。片段取 `CodeFragmentId::Index`，替换槽随其所有者恢复。
- `VisitMark` 依次取得原构建 UUID、`IsExpansionMark`、原标记值和本会话标记值，来源为 `SessionHygieneMarkMap`。

```cpp
namespace ink::inkmeta
{
    // Stage 1 独立构建键与产物描述契约实现于 src/include/ink/inkmeta/build_types.h（零 hir/sema/LLVM 依赖）；
    // Stage 2 完整 .inkmeta 二进制容器落地后，LocalRef 索引记录与 encodeHelperPhysicalContract 线格式编码将按上文 schema 对齐。
    struct NativeProviderBinding
    {
            std::string SymbolName;
            target::NativeProviderKind ProviderKind = target::NativeProviderKind::Static;
            std::string LibraryName;

            bool operator==(const NativeProviderBinding& Other) const noexcept = default;
    };

    // BackendBuildKey::operator== 按排序去重后的 MachineFeatures 与 NativeProviders 与 canonicalDigest() 保持严格一致。
    struct BackendBuildKey
    {
            std::string CompilerVersion;
            std::string LlvmVersion;
            std::string TargetTriple;
            std::string Cpu;
            std::vector<std::string> MachineFeatures;
            codegen::CodeGenOptLevel OptLevel = codegen::CodeGenOptLevel::O0;
            codegen::RelocModelKind RelocModel = codegen::RelocModelKind::Default;
            codegen::CodeModelKind CodeModel = codegen::CodeModelKind::Default;
            codegen::DebugInfoLevel DebugInfo = codegen::DebugInfoLevel::None;
            bool DisableFmaContraction = true;
            std::vector<NativeProviderBinding> NativeProviders;

            bool operator==(const BackendBuildKey& Other) const;
            std::array<std::uint8_t, 32> canonicalDigest() const;
            std::string canonicalDigestHex() const;
    };

    enum class CompilerSupportAbi : std::uint8_t
    {
        C = 0,
        TargetRuntime = 1,
    };

    struct CompilerSupportRef
    {
            std::string HelperName;
            std::string LibraryName;
            CompilerSupportAbi RequiredAbi = CompilerSupportAbi::C;
            std::vector<std::uint8_t> PhysicalContract;

            bool operator==(const CompilerSupportRef& Other) const noexcept = default;
    };

    enum class CompanionArtifactKind : std::uint8_t
    {
        ObjectFile = 0,
        StaticArchive = 1,
        DynamicLibrary = 2,
        DebugInfo = 3,
        LlvmIr = 4,
        HirText = 5,
    };

    struct EntityRef
    {
            std::string ModulePath;
            std::vector<std::uint8_t> StableDeclKey;
            std::vector<std::uint8_t> InstanceKey;

            bool operator==(const EntityRef& Other) const noexcept = default;
    };

    struct CompanionArtifactDesc
    {
            CompanionArtifactKind Kind = CompanionArtifactKind::ObjectFile;
            std::string RelativePath;
            std::array<std::uint8_t, 32> Sha256{};
            std::uint64_t ByteSize = 0;
            std::vector<CompilerSupportRef> RequiredCompilerSupport;

            bool operator==(const CompanionArtifactDesc& Other) const noexcept = default;
    };

    // 无会话依赖的包级启动清单，供 ProgramLinker 汇总和调度（描述符位于 ink::core）。
    struct PackageStartupManifest
    {
            std::string PackageName;
            std::string TargetTriple;
            std::vector<core::ProgramInitHookDesc> InitHooks;
            std::vector<core::ProgramModuleDynamicInitDesc> ModuleDynamicInits;
            std::vector<core::ProgramModuleDepDesc> ModuleDependencies;
            std::vector<core::ProgramInstanceStartupDesc> InstanceStartups;
            std::vector<core::ProgramStaticExitDesc> StaticExits;

            bool operator==(const PackageStartupManifest& Other) const noexcept = default;
    };

    // 以下为 Stage 2+ 容器加载与序列化蓝图接口：
    class PackageStoreRegistry;
    class PackageMetadataStore;
    class GenerationLease;

    class PackagePublication final
    {
        public:
            static std::expected<std::unique_ptr<PackagePublication>, MetaError> begin(std::string_view OutputInkMetaPath, std::string_view OutputCodeArtifactPath);
            std::string_view codeArtifactPath() const noexcept;
            std::span<const std::uint8_t, 16> buildUuid() const noexcept;
            ~PackagePublication();

        private:
            friend class InkMetaSerializer;
            PackagePublication() = default;
            std::expected<PackageMetadataStore*, MetaError> commit(InkMetaContainerWriter& Writer, std::string_view PackageName, PackageStoreRegistry& Registry);
            struct State;
            std::unique_ptr<State> Data;
    };

    struct PackageResourceRootMap
    {
            std::unordered_map<std::string, std::string> PackageNameToDirectory;
    };

    class PackageMetadataStore final
    {
        public:
            ~PackageMetadataStore();

            std::string_view packageName() const noexcept;
            std::string_view artifactPath() const noexcept;
            std::span<const std::uint8_t, 16> buildUuid() const noexcept;
            InkMetaContainerReader& container() noexcept;
            const InkMetaContainerReader& container() const noexcept;
            std::span<const CompanionArtifactDesc> companionArtifacts() const noexcept;
            const std::unordered_map<std::string, bool>& effectiveFeatures() const noexcept;
            sema::PackageFilePermission comptimeFileRequest() const noexcept;
            void clearSessionBindings() noexcept; // 整会话丢弃重建时清空上次会话映射缓存

            // 无 SemaSession 依赖读取启动清单与链接核验记录（供 ProgramLinker 与 ProgramLinkVerifier 使用）。
            std::expected<bool, MetaError> hasProgramEntryAdapter();
            std::expected<PackageStartupManifest, MetaError> readStartupManifest();
            std::expected<std::vector<std::uint8_t>, MetaError> readOdrVerificationSectionBytes();

            std::expected<hir::DefId, MetaError> resolveEntityRef(sema::SemaSession& Session, const EntityRef& Ref);
            std::expected<hir::TypeId, MetaError> decodeOrGetType(sema::SemaSession& Session, LocalRef TypeRecordRef);
            std::expected<const hir::MonomorphKey*, MetaError> decodeOrGetMonomorphKey(sema::SemaSession& Session, LocalRef InstanceRecordRef);
            std::expected<hir::ConstValId, MetaError> decodeOrGetConstVal(sema::SemaSession& Session, LocalRef ValueRecordRef);
            std::expected<const sema::InstantiatedDeclAttrs*, MetaError> decodeOrGetInstantiatedAttrs(sema::SemaSession& Session, hir::DefId Def, const hir::MonomorphKey* Instance);
            std::expected<const sema::SemFunctionDetail*, MetaError> decodeOrGetFunctionDetail(sema::SemaSession& Session, LocalRef FuncDetailRef, hir::DefId FuncDef, const hir::MonomorphKey* Instance = nullptr);
            std::expected<const sema::SemVarDetail*, MetaError> decodeOrGetVarDetail(sema::SemaSession& Session, LocalRef VarDetailRef, hir::DefId VarDef, const hir::MonomorphKey* Instance = nullptr);
            std::expected<const sema::SemTypeAliasDetail*, MetaError> decodeOrGetTypeAliasDetail(sema::SemaSession& Session, LocalRef AliasDetailRef, hir::DefId AliasDef, const hir::MonomorphKey* Instance = nullptr);
            std::expected<const sema::SemEnumVariantDetail*, MetaError> decodeOrGetEnumVariantDetail(sema::SemaSession& Session, LocalRef VariantDetailRef, hir::DefId VariantDef, const hir::MonomorphKey* Instance = nullptr);
            std::expected<const hir::NominalTypeInfo*, MetaError> decodeOrGetNominalTypeInfo(sema::SemaSession& Session, hir::TypeId Type, LocalRef NominalDetailRef);
            std::expected<const hir::TypeLayout*, MetaError> decodeOrGetTypeLayout(sema::SemaSession& Session, hir::TypeId Type, LocalRef LayoutRef);
            std::expected<const hir::VTableLayout*, MetaError> decodeOrGetClassVTable(sema::SemaSession& Session, hir::TypeId ClassType, LocalRef VTableRef);
            std::expected<const hir::InterfaceTableLayout*, MetaError> decodeOrGetInterfaceTable(sema::SemaSession& Session, hir::TypeId ImplType, hir::TypeId InterfaceType, LocalRef ITableRef);
            std::expected<const sema::ValidatedExtend*, MetaError> decodeOrGetExtendDetail(sema::SemaSession& Session, LocalRef ExtendDetailRef, hir::DefId ExtendDef);
            std::expected<const sema::ExpandedContainer*, MetaError> decodeOrGetDeclShape(sema::SemaSession& Session, hir::DefId TargetDef, const hir::MonomorphKey* Instance);
            std::expected<const sema::TemplateSkeleton*, MetaError> decodeOrGetTemplateSkeleton(sema::SemaSession& Session, LocalRef TemplateRecordRef, hir::DefId TemplateDef);
            std::expected<const hir::HirFuncBody*, MetaError> decodeOrGetHirEvalBody(sema::SemaSession& Session, LocalRef BodyRecordRef, const sema::BodyLookupKey& Key);
            // 解码并自动注册入 SemaSession，返回无冲突的会话全局 ID（QuoteTemplateId / CodeFragmentId / ReadonlySlotId / AttrRecordSlotId）。
            std::expected<std::uint32_t, MetaError> decodeOrGetQuoteTemplateId(sema::SemaSession& Session, LocalRef QuoteTemplateRef);
            std::expected<sema::CodeFragmentId, MetaError> decodeOrGetCodeFragmentId(sema::SemaSession& Session, LocalRef FragmentRef);
            std::expected<std::uint32_t, MetaError> decodeOrGetComptimeReadonlySlotId(sema::SemaSession& Session, LocalRef SlotRef);
            std::expected<std::uint32_t, MetaError> decodeOrGetAttrRecordSlotId(sema::SemaSession& Session, std::span<const std::uint8_t, 16> OriginBuildUuid, LocalRef OriginSlotRef);
            std::expected<const sema::AttributeDef*, MetaError> decodeOrGetAttributeDef(sema::SemaSession& Session, LocalRef AttrDefRef);
            std::expected<const sema::DecoratorDef*, MetaError> decodeOrGetDecoratorDef(sema::SemaSession& Session, LocalRef DecoDefRef);
            std::expected<bool, MetaError> hydrateWellKnownItems(sema::SemaSession& Session, sema::WellKnownItems& OutItems);

            // 反向索引：供 InkMetaModuleProvider::load*(DefId/TypeId/MonomorphKey*) 按会话 ID O(1) 定位本包 LocalRef。
            std::optional<LocalRef> findLocalDeclRef(hir::DefId Def) const noexcept;
            std::optional<LocalRef> findLocalTypeRef(hir::TypeId Type) const noexcept;
            std::optional<LocalRef> findLocalInstanceRef(const hir::MonomorphKey* Instance) const noexcept;

        private:
            friend class PackageStoreRegistry;
            PackageMetadataStore(PackageStoreRegistry& Owner, std::unique_ptr<GenerationLease> Lease, std::unique_ptr<InkMetaContainerReader> Container);
            PackageMetadataStore(PackageStoreRegistry& Owner, const PackageMetadataStore& Fixed);
            void bindResolvedDependencies(std::vector<PackageMetadataStore*> Dependencies) noexcept;

            PackageStoreRegistry& Registry;
            std::shared_ptr<GenerationLease> ReadLease;
            std::vector<CompanionArtifactDesc> Artifacts;
            std::shared_ptr<InkMetaContainerReader> Reader;
            std::string ArtifactPath;
            std::string PackageName;
            std::array<std::uint8_t, 16> BuildUuid{};
            std::unordered_map<std::string, bool> EffectiveFeatures;
            sema::PackageFilePermission ComptimeFileRequest;
            std::vector<PackageMetadataStore*> ResolvedDependencies;
            std::unordered_map<std::uint32_t, hir::DefId> LocalDeclToSessionDef;
            std::unordered_map<std::uint32_t, hir::TypeId> LocalTypeToSessionType;
            std::unordered_map<std::uint32_t, const hir::MonomorphKey*> LocalInstanceToSessionKey;
            std::unordered_map<std::uint64_t, LocalRef> SessionDefToLocalDecl;
            std::unordered_map<std::uint32_t, LocalRef> SessionTypeToLocalType;
            std::unordered_map<const hir::MonomorphKey*, LocalRef> SessionKeyToLocalInstance;
            std::unordered_map<std::uint32_t, hir::ConstValId> LocalValToSessionVal;
            std::unordered_map<std::uint32_t, std::uint32_t> DecodedQuoteTemplateIds;
            std::unordered_map<std::uint32_t, sema::CodeFragmentId> DecodedCodeFragmentIds;
            std::unordered_map<std::uint32_t, std::uint32_t> DecodedReadonlySlotIds;
            std::unordered_map<std::uint32_t, const sema::TemplateSkeleton*> DecodedTemplates;
            std::unordered_map<std::uint32_t, const hir::HirFuncBody*> DecodedHirBodies;
            std::unordered_map<std::uint32_t, const sema::AttributeDef*> DecodedAttrDefs;
            std::unordered_map<std::uint32_t, const sema::DecoratorDef*> DecodedDecoratorDefs;
            std::unordered_map<std::uint32_t, core::SourceId> DecodedSourceFiles;
            std::unordered_map<std::uint32_t, sema::HygieneId> DecodedHygieneContexts;
    };

    struct AttrRecordSlotOrigin
    {
            std::array<std::uint8_t, 16> OriginBuildUuid{};
            LocalRef OriginLocalRef = LocalRef::null();

            bool operator==(const AttrRecordSlotOrigin& Other) const noexcept = default;
    };

    // 统一管理当前编译全部依赖包 Store，完成传递依赖图接线、全局 BuildUuid 唯一性校验（冲突报 INK-M0003），
    // 以及跨包转发卫生标记与 AttrRecordSlot 的全局会话级去重。
    class PackageStoreRegistry final
    {
        public:
            explicit PackageStoreRegistry(const PackageResourceRootMap& ResourceRoots);
            PackageStoreRegistry(const PackageStoreRegistry&) = delete;
            PackageStoreRegistry& operator=(const PackageStoreRegistry&) = delete;

            std::expected<PackageMetadataStore*, MetaError> loadAndRegisterPackage(std::string_view ExpectedPackageName, std::string_view FilePath, bool IsDirect = false);
            std::expected<void, MetaError> inheritPinnedPackages(const PackageStoreRegistry& Loaded);
            std::expected<PackageMetadataStore*, MetaError> loadInspectionRoot(std::string_view FilePath);
            bool isDirectDependency(std::string_view PackageName) const noexcept;
            std::expected<void, MetaError> wireAndVerifyAllDependencies();
            PackageMetadataStore* findPackage(std::string_view PackageName) const noexcept;
            PackageMetadataStore* findPackageByBuildUuid(std::span<const std::uint8_t, 16> BuildUuid) const noexcept;
            std::span<const std::unique_ptr<PackageMetadataStore>> stores() const noexcept;

            // 全局跨包去重：确保经中间包 B 转发的包 A 卫生标记与 AttrRecordSlot 映射到与直读包 A 完全相同的会话 ID。
            std::expected<std::uint32_t, MetaError> mapOrAllocateSessionHygieneMark(sema::SemaSession& Session, std::span<const std::uint8_t, 16> OriginBuildUuid, bool IsExpansionMark, std::uint32_t OriginMarkValue);
            std::expected<std::uint32_t, MetaError> resolveOrDecodeAttrRecordSlot(sema::SemaSession& Session, std::span<const std::uint8_t, 16> OriginBuildUuid, LocalRef OriginSlotRef);
            std::optional<AttrRecordSlotOrigin> findAttrRecordSlotOrigin(std::uint32_t ReadonlyRecordSlotId) const noexcept;
            void visitSessionOrigins(const std::function<void(std::span<const std::uint8_t, 16>, MetaRecordKind, LocalRef, std::uint32_t)>& VisitRecord, const std::function<void(std::span<const std::uint8_t, 16>, bool, std::uint32_t, std::uint32_t)>& VisitMark) const;
            void clearAllSessionBindings() noexcept;

        private:
            friend class PackagePublication;
            std::expected<PackageMetadataStore*, MetaError> stagePublishedPackage(std::string_view PackageName, std::string_view FinalPath, std::unique_ptr<GenerationLease> Lease, std::unique_ptr<InkMetaContainerReader> Reader);
            void cancelStagedPackage(PackageMetadataStore& Store) noexcept;

            struct OriginHygieneMarkKey
            {
                    std::array<std::uint8_t, 16> OriginBuildUuid{};
                    bool IsExpansionMark = false;
                    std::uint32_t OriginMarkValue = 0;

                    bool operator==(const OriginHygieneMarkKey& Other) const noexcept = default;
            };

            struct OriginKeyHash
            {
                    std::size_t operator()(const OriginHygieneMarkKey& Key) const noexcept;
                    std::size_t operator()(const AttrRecordSlotOrigin& Key) const noexcept;
            };

            PackageResourceRootMap ResourceRoots;
            std::vector<std::unique_ptr<PackageMetadataStore>> OwnedStores;
            std::unordered_map<std::string, PackageMetadataStore*> StoresByPackageName;
            std::unordered_set<std::string> DirectDependencyNames;
            std::unordered_map<OriginHygieneMarkKey, std::uint32_t, OriginKeyHash> SessionHygieneMarkMap;
            std::unordered_map<std::uint32_t, OriginHygieneMarkKey> SessionScopeMarkOrigins;
            std::unordered_map<std::uint32_t, OriginHygieneMarkKey> SessionExpansionMarkOrigins;
            std::unordered_map<AttrRecordSlotOrigin, std::uint32_t, OriginKeyHash> SessionAttrRecordSlotMap;
            std::unordered_map<std::uint32_t, AttrRecordSlotOrigin> AttrRecordSlotOrigins;
    };

    class InkMetaModuleProvider final : public sema::ModuleInterface
    {
        public:
            InkMetaModuleProvider(sema::SemaSession& Session, PackageMetadataStore& Store, sema::ModuleId AssignedId, LocalRef ModuleRecordRef, std::string CanonicalPath, bool IsConcreteMod, bool IsDirectoryMod);

            sema::ModuleId moduleId() const noexcept override;
            std::string_view packageName() const noexcept override;
            std::string_view canonicalPath() const noexcept override;
            bool isConcreteModule() const noexcept override;
            bool isDirectoryModule() const noexcept override;
            bool isLoadedFromMetadata() const noexcept override;

            std::expected<std::vector<hir::DefId>, sema::ModuleLoadError> lookupExportedDecls(core::Name SymbolName) override;
            std::expected<sema::ModuleRootLookupResult, sema::ModuleLoadError> lookupInModuleRootScope(core::Name SymbolName) override;
            std::expected<std::vector<hir::DefId>, sema::ModuleLoadError> allExportedDecls() override;
            std::expected<sema::HiddenDeclPresence, sema::ModuleLoadError> probeHiddenDeclPresence(core::Name SymbolName) override;
            std::expected<std::optional<sema::ModuleId>, sema::ModuleLoadError> probeChildModule(core::Name Segment) override;
            std::expected<std::vector<hir::DefId>, sema::ModuleLoadError> ownedPublicExtensions() override;
            std::expected<std::vector<sema::ModuleImportEdgeSummary>, sema::ModuleLoadError> moduleImportEdges() override;
            // 仅当本模块即 PackageManifest.GlobalAllocatorRef.DeclaringModuleRef 时返回非空，避免多模块依赖包被重复计数触发 INK-S0960。
            std::expected<std::optional<sema::GlobalAllocatorRef>, sema::ModuleLoadError> globalAllocator() override;
            std::expected<std::vector<hir::HirInitHookEntry>, sema::ModuleLoadError> startupInitHooks() override;

            std::expected<const sema::SemDeclHeader*, sema::ModuleLoadError> loadDeclHeader(hir::DefId Def) override;
            std::expected<const sema::InstantiatedDeclAttrs*, sema::ModuleLoadError> loadInstantiatedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance) override;
            std::expected<const sema::SemFunctionDetail*, sema::ModuleLoadError> loadFunctionDetail(hir::DefId FuncDef, const hir::MonomorphKey* Instance = nullptr) override;
            std::expected<const sema::SemVarDetail*, sema::ModuleLoadError> loadVarDetail(hir::DefId VarDef, const hir::MonomorphKey* Instance = nullptr) override;
            std::expected<const sema::SemTypeAliasDetail*, sema::ModuleLoadError> loadTypeAliasDetail(hir::DefId AliasDef, const hir::MonomorphKey* Instance = nullptr) override;
            std::expected<const sema::SemEnumVariantDetail*, sema::ModuleLoadError> loadEnumVariantDetail(hir::DefId VariantDef, const hir::MonomorphKey* Instance = nullptr) override;
            std::expected<const hir::NominalTypeInfo*, sema::ModuleLoadError> loadNominalTypeInfo(hir::TypeId Type) override;
            std::expected<const hir::TypeLayout*, sema::ModuleLoadError> loadTypeLayout(hir::TypeId Type) override;
            std::expected<const hir::VTableLayout*, sema::ModuleLoadError> loadClassVTable(hir::TypeId ClassType) override;
            std::expected<const hir::InterfaceTableLayout*, sema::ModuleLoadError> loadInterfaceTable(hir::TypeId ImplType, hir::TypeId InterfaceType) override;
            std::expected<const sema::ValidatedExtend*, sema::ModuleLoadError> loadExtendDetail(hir::DefId ExtendDef) override;
            std::expected<const sema::ExpandedContainer*, sema::ModuleLoadError> loadDeclShape(hir::DefId TargetDef, const hir::MonomorphKey* Instance) override;
            std::expected<const sema::TemplateSkeleton*, sema::ModuleLoadError> loadTemplateSkeleton(hir::DefId TemplateDef) override;
            std::expected<const hir::HirFuncBody*, sema::ModuleLoadError> loadEvaluatableBody(const sema::BodyLookupKey& Key) override;
            std::expected<std::optional<hir::ConstValId>, sema::ModuleLoadError> loadMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* HostInstance) override;
            std::expected<std::optional<hir::ConstValId>, sema::ModuleLoadError> loadComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* HostInstance) override;
            std::expected<const sema::AttributeDef*, sema::ModuleLoadError> loadAttributeDef(hir::DefId AttrDef) override;
            std::expected<const sema::DecoratorDef*, sema::ModuleLoadError> loadDecoratorDef(hir::DefId DecDef) override;
            std::expected<bool, sema::ModuleLoadError> hydrateWellKnownItems(sema::WellKnownItems& OutItems) override;

        private:
            static sema::ModuleLoadError toModuleLoadError(const MetaError& Error, std::string_view FallbackArtifactPath); // 仅原错误无路径时补入所属清单路径
            std::expected<void, sema::ModuleLoadError> ensureNameIndexLoaded();
            std::expected<void, sema::ModuleLoadError> ensureRootScopeNamespaceLoaded();

            sema::SemaSession& Session;
            PackageMetadataStore& Store;
            sema::ModuleId AssignedModuleId;
            LocalRef ModuleHeaderRef;
            std::string CanonicalModulePath;
            bool ConcreteModule = true;
            bool DirectoryModule = false;
            bool NameIndexDecoded = false;
            bool RootNamespaceDecoded = false;
            std::unordered_map<core::Name, std::vector<hir::DefId>> ExportBuckets;
            std::vector<hir::DefId> AllExportedList;
            std::unordered_map<core::Name, sema::HiddenDeclPresence> HiddenDeclFlags;
            std::unique_ptr<sema::NamespaceTreeNode> RootNamespaceCache;
            std::unordered_map<core::Name, sema::ModuleId> ImportedModuleAliasesCache;
    };

    struct GeneratedLinkSymbol
    {
            enum class Role : std::uint8_t
            {
                Generated,
                AllocatorBridge,
            };

            enum class Kind : std::uint8_t
            {
                Function,
                Data,
            };

            std::string FinalSymbolName;
            std::vector<std::uint8_t> DefinitionKey;
            Role ProviderRole;
            Kind SymbolKind;
            std::vector<std::uint8_t> PhysicalContract;
            core::SourceId Source;
            core::SourceRange Span;
    };

    class InkMetaSerializer final
    {
        public:
            // 仅经 SemaSession / NameResolver / ExtendRegistry 的公开只读枚举接口持久化语义表、查询图和外部文件依赖（零反向友元依赖）；符号修饰由 sema::SymbolMangler 提供。
            InkMetaSerializer(sema::SemaSession& Session, const sema::SemaCompileOutput& CompileOutput, const sema::SymbolMangler& Mangler);

            std::expected<PackageMetadataStore*, MetaError> emitPackageMetadata(std::string_view PackageName, std::span<const sema::ModuleId> PackageModules, PackagePublication& Publication, CompanionArtifactKind ArtifactKind, const BackendBuildKey& Backend, const std::unordered_map<std::string, bool>& EffectiveFeatures, std::span<const core::Diagnostic> CommittedWarnings, std::span<const GeneratedLinkSymbol> GeneratedSymbols, std::span<const CompilerSupportRef> RequiredCompilerSupport, std::span<const NativeProviderBinding> NativeImports, PackageStoreRegistry& Registry);

        private:
            std::expected<LocalRef, MetaError> internString(std::string_view Text);
            std::expected<LocalRef, MetaError> internBlob(std::span<const std::uint8_t> Data);
            std::expected<void, MetaError> reserveAllReachableDeclsAndTypes(std::span<const sema::ModuleId> PackageModules);
            std::expected<LocalRef, MetaError> encodeType(hir::TypeId Type);
            std::expected<LocalRef, MetaError> encodeConstValue(hir::ConstValId Value);
            std::expected<LocalRef, MetaError> encodeTemplateAstBody(const sema::TemplateSkeleton& Skeleton);
            std::expected<LocalRef, MetaError> encodeCheckedHirEvalBody(const hir::HirFuncBody& Body);

            sema::SemaSession& Session;
            const sema::SemaCompileOutput& CompileOutput;
            const sema::SymbolMangler& Mangler;
            InkMetaContainerWriter Writer;
            // 以下哈希表仅用于 O(1) 去重查找，落盘顺序严格由有序遍历计划决定。
            std::unordered_map<std::string, LocalRef> StringTable;
            std::unordered_map<std::uint64_t, LocalRef> DeclRefMap;
            std::unordered_map<std::uint32_t, LocalRef> TypeRefMap;
            std::unordered_map<std::uint32_t, LocalRef> ValueRefMap;
    };

    class InkMetaDependencyVerifier final
    {
        public:
            InkMetaDependencyVerifier(sema::SemaSession& Session, const PackageResourceRootMap& ResourceRoots, const PackageStoreRegistry& CurrentDependencies);

            // false 代表缓存未命中。结构错误以及已发布依赖包不兼容返回 MetaError。
            std::expected<bool, MetaError> verifyTargetAndPreprocCompatibility(const PackageMetadataStore& Store, bool IsSamePackageIncrementalReuse);
            std::expected<bool, MetaError> verifyCachedQueryDependencies(const PackageMetadataStore& Store, LocalRef QueryDepRecordRef);
            std::expected<bool, MetaError> verifyExternalFileDependencies(const PackageMetadataStore& Store, std::span<const LocalRef> FileDepRefs);
            std::expected<bool, MetaError> canReuseCodeArtifact(const PackageMetadataStore& Store, const BackendBuildKey& Backend, CompanionArtifactKind ArtifactKind);
            std::expected<std::optional<std::vector<core::Diagnostic>>, MetaError> restoreSemanticWarnings(const PackageMetadataStore& Store);

        private:
            sema::SemaSession& Session;
            const PackageResourceRootMap& ResourceRoots;
            const PackageStoreRegistry& CurrentDependencies;
    };

    struct ProgramLinkConflict
    {
            std::string Context;
            std::string Description;
    };

    class ProgramLinkVerifier final
    {
        public:
            static std::expected<std::vector<std::uint8_t>, MetaError> recoverPhysicalContract(PackageMetadataStore& Store, LocalRef RuntimeSymbolRef, const target::TargetContext& Target);
            static std::expected<void, std::variant<MetaError, ProgramLinkConflict>> verify(PackageStoreRegistry& ParticipatingPackages, const target::TargetContext& Target, std::span<const CompilerSupportRef> AdditionalSupport = {});
    };
} // namespace ink::inkmeta
```

---

### arch-inkmeta-checks

**建议的验收场景** `[DONE]`

对同一组包，分别从源码和已发布元数据编译依赖方。使用独立会话并交换依赖的加载顺序，比较绑定、类型键、各处诊断位置、展开结果、符号引用和运行结果。分别统计读取的索引与解码的记录正文。容器损坏用例另见[格式验收](format.md#arch-inkmeta-format)。

| 场景 | 可观察结果 |
| --- | --- |
| 分别移除一个宿主的整条启动记录、一份共享比较记录，且关闭实例缓存 | 逐包覆盖核对拒绝两者，无需等第二个包出现同键 |
| 原包和中间包都使用局部标记 1，分别经磁盘及内存快照转发模块根、该段和展开标记 | 同一来源得到同一标记，不同来源或种类不合并，最后展开标记可独立于标记链 |
| 令词法父链两项互指、父展开链自指，再构造合法导入环 | 仅前两者失败，报告原记录位置 |
| 转发空文件、末尾 CRLF 及单 CR 的文件，篡改首项、行表单调性或另一条转发记录的文件长度 | 合法行列与源码一致，错误行表及相互冲突的记录在恢复位置前拒绝 |
| 仅改默认实参或生成的包装体，强制两次结果的快速版本相同 | 完整内容不同或证据不足时重算，决议与全量一致 |
| 交换待展开局部项与使用点，另测动态名、已知卫生和两个语法根的相同节点序号 | 源码和无源码实例取得相同掩码和绑定，重新登记生产项 |
| 复用同一查询类型，分别省略和指定模板定义模块，改写 `04` 标签或删除 `TemplateDefModuleIndex` 字段 | 两个合法节点逐字段往返，缺失的可选值以 `00` 表示，删字段及错误标签被拒绝 |
| 同一实例有 `MemberwiseCopyCtor` 和 `MemberwiseCopyAssign` 的 `LowerFuncBody` 查询边 | 往返后两条边各自定位原体，改变其中一个体的版本时只命中对应的反向边 |
| 仅含判别值 0 的无属性普通枚举，再测纯编译期枚举 | 前者保存 `i64` 判别值与 `u8` 存储，后者保留定型结果而不填物理存储类型 |
| 分别往返带默认值与无默认值的实例字段、`comptime const` 和三种运行期初值。再给实例字段写入 `InitKind` | 前者恢复相应语法、值或 HIR，后者报 `INK-M0002` |
| 先后交换 [`@deriveEq` 与 `@dirtyFlag`](../../semantic/08-comptime-and-metaprog.md#meta-expand-order)，经捕获转发装饰器收到的视图 | 字段列表与各自捕获时一致。用含新增字段的最终骨架替换较早的骨架时拒绝 |
| C 通过 B 依赖 A，给 C 加一条未使用的到 A 的直接边，包文件不变 | C 不复用原代，新清单中 A 仍仅一项，`IsDirect` 变为真 |
| 同名未定义符号分别来自单独的用户显式导入、实际辅助调用及含辅助调用的归档成员 | 仅后两者要求目标辅助库。坏辅助契约在调用原生链接器前拒绝 |
| A 为启用 AVX2 的目标生成机器码，发布时省略 `Dependencies`。保持 ABI 不变，分别启用和禁用 AVX2 链接 | 语义均可导入。其余要求满足时前者通过，后者报告 A 的能力缺口，重新生成兼容的依赖闭包后通过 |
| B 仅在运行期调用无默认参数的 `add`，再改为编译期调用可求值的同一函数 | 前者不解码 `add` 的 `CheckedHirEvalBody`，后者按需解码并可求值，两者都不解码无关 `TemplateAstBody` |
| A 的 `foo` 以私有 `helper()` 为默认值，B 分别省略和显式传值 | 两种调用均链接运行成功，仅前者调用 `@a.helper`。B 直接按名调用它时报可见性错误。另测缺少入口时的链接诊断 |
| A 的公开模板在延迟分支中引用私有 `helper`，发布前无本地实例 | 删除 A 源码后，B 首次选中该分支能链接或解释 `helper`。未选中时不要求解析该分支，显式按名访问仍受可见性限制 |
| C 分别通过 B 的 `make` 和显式导入 A、B 得到 [`a.Box[b.User]`](#arch-inkmeta-template) | 两种路径所得 `TypeKey` 完全相同。A 的发布文件保持不变 |
| 将当前完整包的 `InkCallAbiVersion` 分别单独改为 `1`、`2` 并重算文件校验值，分别尝试增量、导入、链接和离线比较 | 特性检查通过，[调用 ABI](#arch-inkmeta-call-abi) 不兼容。同包缓存未命中。无源码的依赖报告 `INK-M0003`，不得按现行规则重建其物理契约 |
| 发布不含 `Dependencies` 的 A，特性表为 `{log: true, trace: false}`。先直接挂载，再请求关闭默认项且仅启用无传递项的 `trace` | 首次保留原配置。第二次只能选中 `{log: false, trace: true}`，不接受两项全开的变体。另测有明确请求但缺激活关系，报告不兼容 |
| 读取旧键版本的包，再将当前包内的单个类型键替换为旧键并重算文件校验值 | 同包增量未命中，有源码则重建，缺源码的依赖报 `INK-M0003`。清单与内部键版本相悖的畸形记录报 `INK-M0002` |
| 让内部载荷分别为 32、33 字节，交换构建顺序，再模拟同名不同原文的摘要碰撞 | 短者直接编码，长者仅存一份 `CompactSymbol`，两次名称相同。碰撞在同包建壳前或跨包链接前报 `INK-G0005`，删去被引用的记录报 `INK-M0002` |
| B、C 独立实例化同一带可写静态字段的类型，再链接执行 | 一致时函数入口和字段地址各自唯一，B 写入后 C 可读。不同实参的存储独立。分别只改布局、反射、函数绑定、表槽、初值或重定位，含模拟摘要相同的情形，均在合并前报告双方 |
| 比对具有间接聚合返回的共享函数，再只篡改摘要或仅改物理契约并重算摘要 | 每个包只产生一份含完整 ABI 的比较记录。前一种损坏报 `INK-M0002`，后一种包间冲突在合并前发现 |
| 无源码跨包使用[同一闭包的不同目标入口](../sema/types.md#闭包的单槽入口)，再将静态指针记录的目标类型替换为另一 ABI | 正常往返时入口键与转发目标一致，错误重定位在使用前拒绝 |
| 两个包各自请求同一 `G[i32]`，其 `static var s: string = "";` 运行期拼接非空串 | 无模块动态项。仅一个存储和一份有效退出登记，交换输入包顺序不影响清理。漏登记、篡改字段序号或清理符号须拒绝 |
| 将 `G[T]` 的静态字段初值改成运行期函数调用，在未调用的普通函数体内实例化 `G[i32]` | 初值分类失败，不发布动态入口。改回静态初值后，交换同函数内使用点不改变启动顺序 |
| 普通静态变量、含内部可变字符串的聚合、动态对象和全局分配器跨包共存 | 负优先级钩子可写已登记的可变静态槽。检查退出清理日志与分配器计数，在动态析构后仍可释放静态槽，未改写的字面量不释放堆缓冲 |
| A 模板的一次 `@register` 展开生成两个钩子。B 实例化，C 先识别类型、再复用布局并请求同一实例 | 只识别时 C 不登记。实际请求后两包的 `InstanceStartup` 相同，最终两个入口各执行一次。篡改其中一个优先级时拒绝合并 |
| 在[实例化批次](../sema/expand.md#arch-sema-decorators)中分别通过直接声明、动态私有名、嵌套拼接和 `extend` 引入普通可见项 | 首次展开与重建均报 `INK-S0334`。改用静态私有辅助函数及注册钩子时成功，原有重载、同名导入与查找未命中的结果不变 |
| 在定义包切换 [`where` 示例](../../semantic/07-generics.md#gen-two-phase)中的 `false`、`1 == 2` 与 `Off`。另把带 `T == i32 \|\| T.missing()` 的合法模板发布给消费包 | 前三种写法均在定义点诊断未声明的 `missing`。后者在本包与消费包代入 `i32` 时均跳过依赖查找 |
| 外层布尔实参控制内层模板参数拼接，分别生成零项和具名参数，再绑定末尾包 | 两个实例分别按本层完整列表绑定，交换加载顺序结果相同。改用本层参数控制拼接时定义包报错 |
| 恢复含 [`forward` 重载](../../semantic/04-calls-and-lifecycle.md#call-param-forward)的模板，分别在显式实参、[无法推导的位置](../../semantic/07-generics.md#gen-deduction)所用的默认实参和包中一项代入引用 | 仍选可行重载。去掉备选后诊断指出具体形参，直接声明顶层引用则在定义包报错 |
| A 发布泛型类型，B 只使用布局，C 首次调用普通方法或取得函数值 | B 保留全部签名，C 才检查该方法体。改坏依赖的成员签名、字段布局或必须发射的分派槽实现时，B 即报错。未调用方法中的定义点错误由 A 报告 |
| 交换 [`choose`](../../semantic/07-generics.md#gen-dependent-lookup) 两个实例的请求顺序并重复请求 | `choose[true]()` 和 `choose[false]()` 分别为 `2`、`1`，定义点的 `DeferredLookup` 记录不变 |
| 在 [`g[T]`](#arch-inkmeta-template) 的调用模块另声明同名 `f` | `g` 的候选集仍来自定义点 `CandidateSet`，`i32` 和 `bool` 两次代入各选中对应重载 |
| 普通函数的语句级 `comptime` 块在展开时调用 `compileWarning`，导入后在编译期调用该函数两次 | `CheckedHirEvalBody` 不含已执行完的语句级展开块，两次调用均不重新执行该块，使用点快照不变 |
| 保持源码、目标、选项与格式不变，只将有效清单中的 [`SemanticsVer`](#arch-inkmeta-reuse) 换为上代值，原告警批次为空，源码含落选候选的[探针](../sema/diagnostics.md#arch-sema-candidate-effects) | 直接指定旧快照也不能命中。源码重建后收到一次探针告警，无源码依赖报 [`INK-M0003`](format.md#arch-inkmeta-diagnostics) |
| 将有效包的 `TableAbiVer` 单独改为不同于当前版本的可编码值，重算校验值，保持容器特性、类型键与调用 ABI 不变。另用不含分派表或反射记录的包复测。离线比较时让两份包的表版本相同但均非当前版本 | 同包缓存未命中。对固定代的导入、启动、链接、追加装载与离线比较均按[版本不兼容](#arch-inkmeta-reuse)拒绝，未读取任何表槽或调用启动入口，原环境不变 |
| 原包模板经异包实例化成功读文件，随后只撤销来源包或执行包的对应批准，另测只改 IDE 覆盖层和只改实际文件 | 撤销授权不得沿用旧值。覆盖层变化本身不改外部依赖复验结果，实际文件内容、可读性或规范路径变化触发重算 |
| 先缓存浅层请求的实例，再改变首次展开路径或降低有效预算 | 局部证据不足时冷重放，首次超限位置和诊断与禁用增量相同 |
| 以[展开告警示例](../../semantic/08-comptime-and-metaprog.md#ct-eval-forms)依次全量构建、同包命中、仅重做发射和作为依赖导入 | 前三次每次仅报告 `outer` 一次，位置与关联项一致。依赖导入不重放。再用 `#[allow(compile_warning)]` 验证过滤结果为空，另测重试不重复提交 |
| 依赖包的求值体含[条件赋值](../hir/nodes.md#arch-hir-assign-result)、移动赋值拷贝回退、隐式移出与[活跃 `defer` 下的显式拷贝返回](../../semantic/04-calls-and-lifecycle.md#drop-order) | 往返后构造地址与绑定的关系、方法目标、分支与清理顺序不变。对同一组类型在不同可见性的模块查询 `isMoveAssignable`，保留各自原查询模块的结果 |
| 定义包发布带 `#[reflect]` 的泛型类型，已拼入一个[私有 `helper()`](../../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene)。消费包实例化时由 `comptime if` 命中第二次拼接。再将第二项改为 `helper(x: i32)` 并在两包实例化 | 重复签名在具体实例的成员检查时报 `INK-S0210`，不生成重复的反射记录。改后两方法按展开序各列一次，句柄不同，`findMethod` 命中首项，同一条目在两包中的句柄相等 |
| 将 [`meta-quote-hygiene`](../../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene) 的 `helper` 片段经中间包转发，展开点也有同名函数 | 裸名称仍绑定到原定义。改用按字符串生成的动态名称时，按相应展开点查找 |
| 嵌套 `quote` 同时带外层已捕获的 `$(x)` 与经 `$$(y)` 延迟到内层的插值。两个所有者都使用槽 0 | 往返后两个位置分别读取 `x` 和 `y`。另测两槽载荷相同、`$#(...)` 动态名与 `${ ... }` 组，仍按各自原所有者恢复。修改回指或令索引越界时返回 `INK-M0002` |
| 普通插值 `$(s)` 传递非零偏移的静态子切片，再用 `$(xs)...` 捕获片段序列 | 前者保持原地址和长度，无额外元素读取。后者在原局部容器退出后仍可按序展开 |
| 从 `CheckedHirEvalBody` 执行[插值间改写数组的生成器](../../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene)，另测空序列、`$$($(x))`、`foo(($(e))...)` 与 `...[i]` 包下标 | 分别对比源码与无源码路径的槽用途、捕获值和最终片段。改写 `OrderedArgs` 与模板的占位种类使两者不符时拒绝加载 |
| 跨包拼回 `where ($(fn.whereClause)...)`，混合普通项和包展开项 | 各项标志及 `...` 的起源往返不变，空包和包长度不一致时分别与源码路径相同 |
| 从缓存读取 [`meta-reflect-attribute`](../../semantic/10-reflection.md#meta-reflect-attribute) 的定义骨架及多个实例 | 未求值状态不被实例覆盖。复制含用户数据的 `AttrInfo` 后仍能访问同一 `AttrRecordSlot` 记录 |
| 跨包复制成员记录并经中间包转发捕获它的 `quote`，再测试开放骨架、非成员 `FuncDeclInfo` 和从不同宿主采纳的同一默认方法 | 往返保留原声明和各自的绑定上下文。篡改实例键、移除已确定的宿主、移除声明或将字段改指方法均报 `INK-M0002`。合法记录用于不匹配的接收者时走[成员绑定诊断](../sema/expand.md#arch-sema-quote-splice) |
| 对 `#[Mark[T](a = N, b = N + 1)]` 依次恢复不同实例，另测省略默认项和显式空列表 | 每次只取该挂载项的 `AttrItem`，标签、泛型、表达式绑定和次序保持不变。错指 `Expr` 根时拒绝 |
| 在预处理裁剪段之后声明变量、字段、枚举变体和无关键字形参，再无源码实例化含这些声明的模板 | `StableDeclKeyBytes` 与同一份源码直接实例化时逐字节相同，包形参的引入序号与展开序号不混用 |
| 依次恢复 `TemplateParam`、`Type`、`Base` 片段及含 `$$#(...)` 的嵌套片段 | 解析入口与源码一致，转义每层只剥离一次，未命中的分支不解析片段内部语法 |
| 转发含非零偏移的反射序列指针，同时保留同元素类型的物化副本指针 | 两种来源、原槽及位置各自不变，[指针判等](../sema/comptime.md#arch-sema-comptime)与直接求值一致 |
| 恢复[多根绑定及延迟正文](../sema/generics.md#arch-sema-syntax-root)，包含无绑定的根和外层告警掩码，再将绑定改指表外正文 | 直接实例化与跨包实例化的绑定及告警相同。表外引用报 `INK-M0002` |
| A 的 `comptime const` 或静态初值由 `readFile` 决定。首次文件缺失，随后创建并改变初值 | `InkMetaDependencyVerifier` 使旧值及对应代码产物失效。重建后 B 的 `comptime` 常量求值（读取 A 的 `comptime const`）与运行期动态初始化/运行期代码（读取 A 的公开全局 `const`）均取得新值。不能重建时拒绝混用 |
| 同一路径的文本、字节读取均失败，随后依次写入单字节 `FF` 和空文件，另测权限改变 | 各模式按原入口重放，非法 UTF-8 时仅字节读取成功。空文件两种读取均成功，摘要不缺失 |
| B 首次实例化 A 的模板时读取相对路径，两包各有同名文件 | 使用 A 的原文件目录基准。缺少资源根映射时报 [`INK-S0932`](../sema/diagnostics.md#编译期求值反射与封口-ink-s0900)，不能读取 B 的同名文件 |
| 导入已裁剪的兼容包，再以不同预处理配置从源码重编定义包 | 导入时保留定义方分支，重编时重新裁剪。此项只验证语义导入 |
| B 与 C 依赖同一路径下无法统一的两个构建 | 报告冲突的两条依赖路径，反向加载时仍失败 |
| 读者已固定旧代但未打开目标文件。在新目标落盘后、切换清单前分别注入失败，再成功发布 | 失败后旧代可读。成功后旧读者继续读取旧代，新读者只取得新代，最后一个旧读者退出前不回收 |
| 在发布成功与结果交付之间，由另一写者切换同一路径 | 两个构建结果各自持有本轮 `BuildUuid` 及对应产物，延迟链接仍读取原代 |
| 同一函数内两处拼接分别在不同文件的相同字节偏移引入局部槽与 `defer` | 往返后逐一核对主位置、文件和展开链 |
| 删除 A 的源码，在 B 中触发 A 模板活跃分支内的语义错误 | 依据 `SourceFileLineTable` 正确报告两个文件各自的行号和字节列，不把 A 的位置标在 B 的源码上 |
| C 经 B 触发 A 的懒解码失败 | `LoadFailure` 保留 A 的清单路径、分区、记录号与偏移，按 A 的依赖项回退 |
| 登记钩子并产生告警后，读取下一次调用所需的候选记录时才发现损坏 | 不能改选其他候选。源码重试成功后仅登记一次钩子，告警不重复 |
| A 同一声明挂载两个参数相同的可重复属性，C 对照 B 转发的第二项与直接读取的两项。清空会话再试，随后移除 A | 每会话同槽只恢复一次，转发项的 `asRecord` 只与第二项指向同一槽。缺原包报告依赖错误 |
| 分别让 `DropFlagId` 越界、二元操作数类型错误、聚合常量按值自引用，再换成合法递归指针 | 前三者返回 `INK-M0002`，最后一项正常。无一进入 ICE 路径 |
| 跨包恢复含[条件与移出排除共存](../hir/nodes.md#临时对象的清理条件)的求值体 | 条件标志与排除路径均保留，短路和退出路径的清理日志与源码相同 |
| 两个 `defer` 的常规返回、只经过第一处登记即退出、循环重入。再测常量下标 0 与 4294967296 | 比较直接与反序列化执行日志。动作编号不变，64 位索引不合并 |
| 64 位目标用静态符号加偏移表示 `array[u8, 4294967297]` 的第 `4294967296` 项，另构造越界的字段路径 | 数组下标往返保留高位，字段路径在收窄前拒绝。无需分配整份数组 |
| 以合成长度预检 `4 294 967 290`、`4 294 967 291`、`4 294 967 296` 字节及超限引用表 | 依次为单记录、两块且末块 1 字节、两块且末块 6 字节、`INK-M0004`。跨末块视图的偏移仍相对同一存储，发布失败旧代可读 |
| 同一模板实例化三种转发模式并跨包读取。外部 ABI 函数有定义，分别走运行期、编译期及未执行分支 | 参数签名和清理与源码一致。只有实际编译期调用触发禁止调用诊断 |
| 同包模块 A、B 对同名原生符号导入不同签名，一份未使用。再拆到两个独立包，最后改为等价签名并增加不透明类型 | 同包在发射前报 `INK-S0964`，独立包在链接前报 `INK-G0005`。改回同包后，等价签名共享一个 LLVM 声明但保留两份元数据，无不透明类型外部查找 |
| 两个独立包按相同修饰名分别导入和导出，其中导入从未使用。再改成两份导出，或仅一份导入并链接原生实现 | 前两种均在程序核验时报告 `INK-G0005`。后一种不产生 Ink 声明冲突 |
| 仅声明 `#[linkImport] var count: i32;`，发布后读回 | `ExternImport` 保留符号与类型，不出现本地初值、动态初始化项或退出析构登记 |
| 保持源码不变，把 `DebugInfo` 从 `None` 改为 `LineTables` 再改为 `Full` | 语义可复用，每次更改等级均重做代码发射 |
| 从 `-A unused_variable` 改为 `-D unused_variable`，另测源码用 `#[allow(unused_variable)]` 抑制 | 旧空告警序列不能命中。前者重检报错，后者重检仍受词法抑制 |
| 保持文件内容不变，收紧权限、降低预算、注入不可摘要回调或去掉 `Dependencies`。另只改优化级别 | 前四项不复用旧语义结果。最后一项可复用语义并重做发射 |
| 先命中子模块，再在父模块新增私有同名项、换成钩子、改为公开普通函数。另测同名公开与私有重载、自导入、星号导入和同一 SCC 内延迟生成导出项 | 前两步仍绑定子模块且不建立父模块启动依赖。改为公开后报歧义。各步与[源码导入](../sema/resolve.md#arch-sema-module-graph)的全量重建结果一致 |
| 先绑定公开声明再新增同名子模块。为已淘汰候选补上依赖成员后再删除 | 每步的增量选择、诊断和调度边与全量重建一致 |
| 兄弟包各自指定一个全局分配器，再改为经相同依赖引用同一个 | 前者在全程序校验时拒绝，后者按声明身份去重 |
