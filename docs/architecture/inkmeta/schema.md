# `.inkmeta` 逻辑记录模式、序列化与按需加载

- **源码路径**：`src/include/ink/inkmeta/`（`entity_ref.h`、`package_metadata_store.h`、`inkmeta_module_provider.h`、`inkmeta_serializer.h`、`dependency_verifier.h`）、`src/lib/inkmeta/`
- **二进制容器格式**：见 [`format.md`](format.md#arch-inkmeta-format)

---

### arch-inkmeta-container

**逻辑分区与核心记录模式** `[DONE]`

每个包的记录按 [14 个物理分区](format.md#arch-inkmeta-format)组织：

| 分区 | 主要记录 | 读取入口 |
| --- | --- | --- |
| `Manifest` | 包规范名、构建快照 UUID、工具链与语义版本、预处理目标环境输入、依赖包列表、资源根基准和配套代码产物哈希 | 打开包、校验目标与依赖适用性 |
| `Modules` | 模块路径树、叶文件/目录属性、导入边、`LexicalScope` 树与各模块索引根 | 解析导入路径与子模块消歧 |
| `Names` | 去重 UTF-8 字符串、原始字节块、各作用域同名候选桶 `NameBucket`、模块可见 `extend` 索引 | 名称查找、扩展方法发现 |
| `Decls`、`Types` | 声明头、函数/变量详情、签名、规范类型、名义类型成员表、`InstanceTypeRef` 实例引用与闭包捕获槽 | 名称绑定、类型检查、编译期反射 |
| `Layouts`、`Symbols` | 具体字节布局、类虚表、静态接口表、接口二分索引、外部/跨模块机器符号、ODR 校验摘要和 `#[init]` 启动钩子 | 字段寻址、代码生成、链接与热重载检查 |
| `Templates`、`Bodies` | 模板参数与约束、模板展开骨架、第一阶段名称绑定表、模板 AST 子树 `TemplateAstBody` 与具体可求值函数体 `CheckedHirEvalBody` | 泛型单态化、默认实参代换、跨包 `comptime` 求值 |
| `Fragments`、`Origins` | `QuoteTemplate`、已构造 `Code[Kind]`、插值槽、条件裁剪前 Token 起源、文件行起始偏移表与 `HygieneContext` | 代码片段拼接、卫生还原、跨文件诊断 |
| `Attributes`、`Values` | 属性定义、已挂载属性状态、驻留常量图 `ConstVal`、静态物化初值与纯编译期只读槽 | 属性反射查询、常量折叠、全局变量物化 |
| `Dependencies` | 声明/签名/函数体/布局的内容版本号、查询依赖图、沙箱外部文件 SHA-256 记录和目标产物符号依赖 | 增量编译缓存复验与失效传播 |

以下为逻辑字段及其唯一落盘顺序，组合符号按[正文编码](format.md#arch-inkmeta-wire)解释。名称桶只返回候选，重载决议按需解码签名，胜出后再读取链接信息或求值体。`Str`、`Blob`、`Ty`、`Inst`、`Val`、`Syn`、`Src` 和 `Scope` 为引用别名，`Ent` 为[跨包声明引用](#arch-inkmeta-identity)。

```text
Str = @Utf8String
Blob = @RawByteBlob
Ty = @CanonicalType
Inst = @InstanceTypeRef
Val = @Value
Syn = @StandaloneSyntaxExpr
Src = @TokenOrigin
Scope = @LexicalScope
Ent = EntityRef
Method = (Ent,?Inst)
Detail = FunctionDetail / VarDetail / ExtendDetail / TypeAliasDetail / EnumVariantDetail / NominalTypeDetail / AttributeDefRecord / DecoratorDefRecord / ParamDetail
Value = ConstScalarOrString / ConstAggregateOrUnion / ConstMetaHandle / ConstSymbolicPtrOrSlice
PackageManifest { PackageNameStr:Str PackageSemVer:S BuildUuid:Id ToolchainVer:S SemanticsVer:S TypeKeyVer:N TableAbiVer:N BootstrapMode:E TargetArch:E TargetOS:E TargetBackend:E AbiEnvironment:S AbiFlags:[S] PointerBits:N CIntBitWidth:N SupportsCVariadic:B MaxAlignment:U ByteOrder:E PreprocEnvDigest:?H ResourceRootBaseStr:Str ModuleHeaderRefs:[@ModuleHeader] DepPackageRefs:[@DependentPackage] ArtifactRefs:[@CompanionArtifact] GlobalAllocatorRef:?(@ModuleHeader,Ent,?Inst) WellKnownItemsRef:?@WellKnownItemsRecord }
DependentPackage { PackageNameStr:Str PackageSemVer:S BuildUuid:Id IsDirect:B ResourceRootRelPathStr:?Str }
CompanionArtifact { ArtifactPathStr:Str ArtifactKind:E ContentSha256:H }
WellKnownItemsRecord { BoundItemPairs:[(E,Ent)] }
ModuleHeader { CanonicalPathStr:Str IsConcreteModule:B IsDirectoryMod:B RootScopeRef:?Scope ChildModuleRefs:[@ModuleHeader] ImportEdgeRefs:[@ModuleImportEdge] ExportNameBuckets:[@NameBucket] ExtensionIndexRef:?@ModuleExtensionIndex StartupHookRefs:[@StartupInitHook] DynamicGlobalInitRef:?@ModuleDynamicGlobalInit SourceFileRefs:[@SourceFileLineTable] }
ModuleImportEdge { TargetModulePathStr:Str ModuleDepKind:E OriginRef:Src }
LexicalScope { ParentScopeRef:?Scope OwnerModuleRef:@ModuleHeader ScopeKind:E OwnerDeclRef:?Ent IsLocalValueBarrier:B AllowOuterComptimeConstOnly:B AllowOuterComptimeVarRead:B ForbidsSelfUse:B ForbidsSelfRedecl:B HasDependentBaseOrTarget:B BoundSelfTypeRef:?Ty CurrentOrder:N CurrentSegmentScopeMark:N ImportedAliases:[(Str,Str,Src)] NamespaceTreeNodes:[(Str,?N,?Str,B,?Src)] SymbolEntries:[(Str,Ent,N,@HygieneContext,F8)] PendingExpansionRefs:[@PendingExpansion] }
Utf8String = S
RawByteBlob = X
NameBucket { ScopeRef:Scope NameStr:Str CandidateDeclRefs:[Ent] HiddenDeclPresenceFlags:F8 }
ModuleExtensionIndex { OwnerModuleRef:@ModuleHeader OwnedPublicExtendDeclRefs:[Ent] }
DeclHeader { StableDeclKeyBytes:X OwnerDeclRef:?Ent LexicalScopeRef:Scope Kind:E NameStr:?Str Visibility:E IsStatic:B IsComptime:B IsTemplate:B IsOpaqueFfi:B IsSynthesized:B ExpandedOrder:N HygieneRef:@HygieneContext BodyHygieneRef:?@HygieneContext OriginRef:Src InstantiationHostInfo:?(Str,Ent,Inst) AppliedAttrRefs:[@AppliedAttrRecord] DetailRef:?@Detail TemplateRef:?@TemplateHeaderRecord SymbolRef:?@RuntimeSymbol ContentVersion:F64 }
FunctionDetail { SignatureRef:@SignatureDetail ExplicitInterfaceTypeRef:?Ty ExplicitInterfaceSyntaxRef:?Syn HasBody:B IsVirtual:B IsOverride:B IsFinal:B IsAbstract:B IsComptimeOnly:B IsNoReturn:B IsExternAbi:B WrapLayerDepth:N SynthLifecycleTag:E EvalBodyRef:?@CheckedHirEvalBody WrapperOriginalDefRef:?Ent NestedLocalEvalBodyRefs:[(Ent,?Inst,N,E,@CheckedHirEvalBody)] }
SignatureDetail { ReceiverMode:E SelfParamTypeRef:?Ty ParamRefs:[@ParamDetail] ParamsCodeFragmentRef:?@ConstructedCodeFragment ReturnTypeRef:?Ty ReturnTypeSyntaxRef:?Syn Abi:E Spelling:E IsCVariadic:B CanonicalSigRef:?@CanonicalFuncSig }
ParamDetail { NameStr:?Str IsAnonymous:B IsForward:B IsPack:B TypeRef:?Ty TypeSyntaxRef:?Syn DefaultExprBodyRef:?Syn DefinitionScopeRef:Scope Phase1BindingTableRef:?@Phase1BindingTable OriginRef:Src }
VarDetail { TypeRef:?Ty TypeSyntaxRef:?Syn DirectFieldOrdinal:?N ExplicitAlign:U IsConst:B IsMutable:B IsMutableAttr:B IsStatic:B IsComptime:B HasInteriorMutability:B InitKind:E ExpandedOrder:N NeedsInitGuard:B NeedsExitDestructor:B DefaultExprBodyRef:?Syn DefinitionScopeRef:Scope Phase1BindingTableRef:?@Phase1BindingTable MaterializedValueRef:?Val ComptimeConstValueRef:?Val DynamicInitBodyRef:?@CheckedHirEvalBody }
ExtendDetail { OwnerModuleRef:@ModuleHeader TargetPatternNodes:[Pattern] TargetTypeSyntaxRef:Syn ConcreteTargetTypeRef:?Ty StructuralTargetKeyBytes:X TemplateHeaderRef:?@TemplateHeaderRecord MemberDeclRefs:[Ent] }
Pattern { HeadKind:E BitWidth:N IsConstQual:B Abi:E FuncSpelling:E IsCVariadic:B CodeKind:E TargetNominalEntityRef:?Ent ParentNodeIndex:?N TemplateParamIndex:?N IsPackElement:B FoldedArrayOrValueConstRef:?Val ChildStart:N ChildCount:N }
TypeAliasDetail { AliasedExprBodyRef:Syn DefinitionScopeRef:Scope Phase1BindingTableRef:?@Phase1BindingTable ResolvedTargetTypeRef:?Ty }
EnumVariantDetail { EnumTypeRef:Ty HasExplicitExpr:B DiscriminantExprBodyRef:?Syn IsSigned:B SignedOrUnsignedBits:X }
CanonicalType { SemKind:E Flags:[E] BitWidth:N IsConstQual:B IsComptimeLambda:B CodeKind:E ElemTypeRef:?Ty ArrayLen:U TupleElemRefs:[Ty] CanonicalFuncSigRef:?@CanonicalFuncSig NominalDeclEntity:?Ent InstanceRef:?Inst ClosureCaptureDetailRef:?@ClosureCaptureDetail LayoutRef:?@ConcreteTypeLayout }
CanonicalFuncSig { Abi:E Spelling:E IsCVariadic:B ReceiverTypeRef:?Ty ParamTypeRefs:[Ty] ReturnTypeRef:Ty }
NominalTypeDetail { NominalKind:E MemberScopeRef:Scope DirectBaseTypeRef:?Ty DirectParentInterfaceRefs:[Ty] AllInterfaceRefs:[Ty] EnumTagTypeRef:?Ty DirectFieldStartIndex:N FieldMetaEntries:[FieldMeta] StaticMemberDeclRefs:[Ent] NestedTypeDeclRefs:[Ent] MemberTypeAliasDeclRefs:[Ent] VariantDeclRefs:[Ent] MethodDeclRefs:[Ent] CompleteInitHookRefs:[Method] CopyCtorRef:?Method CopyAssignRef:?Method LayerDeinitRef:?Method DropInPlaceRef:?Method VTableRef:?@ClassVTable InterfaceTableRefs:[@StaticInterfaceTable] InterfaceIndexRef:?@InterfaceIndex LifecycleFlags:[E] ExpandedBaseSyntaxRefs:[Syn] }
FieldMeta { FieldDef:Ent OwnerType:Ty Name:Str FieldType:Ty ExplicitAlign:U IsConst:B IsRef:B IsMutableAttr:B }
ClosureCaptureDetail { CaptureFieldEntries:[(Str,Ty,B,B,B)] }
ConcreteTypeLayout { LayoutState:E ByteSize:U ByteAlign:U IsPacked:B IsReprC:B EnumStorageTypeRef:?Ty FieldLayoutEntries:[FieldLayoutEntry] }
FieldLayoutEntry { FieldDef:?Ent OwnerType:?Ty Name:Str DirectFieldOrdinal:N FieldType:Ty ByteOffset:U ByteSize:U EffectiveAlign:U IsConst:B IsRef:B IsMutableAttr:B }
ClassVTable { ClassTypeRef:Ty VirtualIntroRefs:[Method] MethodSlots:[Method] ImplementedInterfaceRefs:[Ty] }
StaticInterfaceTable { ImplTypeRef:Ty InterfaceTypeRef:Ty DirectParentInterfaceRefs:[Ty] MethodSlotEntries:[(Ent,?Inst,B,N,B,?Ty)] }
InterfaceIndex { TargetTypeRef:Ty SortedEntries:[(Ty,F64,X,@StaticInterfaceTable)] }
RuntimeSymbol { EntityRef:Ent OptionalInstanceRef:?Inst SymbolKind:E MachineLinkageKind:E FfiDirection:E RawSymbolNameStr:?Str MangledSymbolNameStr:Str SymbolTypeRef:Ty IsReadonly:?B IsReadonlySection:B IsGlobalAllocator:B }
OdrVerificationDigest { EntityKind:E CanonicalTargetKeyBytes:X ContentDigest:H StructuralSummaryBytes:X OriginRef:Src }
StartupInitHook { CanonicalModulePathStr:Str HookEntityRef:Ent MangledHookSymbolStr:Str Priority:I ExpandedOrder:N }
ModuleDynamicGlobalInit { CanonicalModulePathStr:Str MangledModuleDynamicInitSymbolStr:Str }
AttributeDefRecord { OwnerDeclRef:Ent BuiltinKind:E TargetMaskByScope:[[E]] IsRepeatable:B RawIdentifierArgs:B Retention:E TemplateHeaderRef:?@TemplateHeaderRecord CompanionRecordStructEntityRef:?Ent MetaRecordTypeRef:?Ty }
AppliedAttrRecord { AttrEntityRef:Ent OptionalAttrInstanceRef:?Inst BuiltinKind:E Retention:E IsEvaluated:B MountOrdinal:N RawSyntaxArgsRef:?Syn EvaluatedArgValueRefs:[Val] RawLintNameStrs:[Str] AttrRecordSlotRef:?@AttrRecordSlot MaterializedRuntimeTagValRef:?Val OriginRef:Src }
DecoratorDefRecord { OwnerDeclRef:Ent Role:E IsTemplate:B TargetMaskByScope:[[E]] TemplateHeaderRef:?@TemplateHeaderRecord FirstParamTypeRef:?Ty ReturnTypeRef:?Ty SignatureRef:@SignatureDetail EvalBodyRef:?@CheckedHirEvalBody NestedLocalEvalBodyRefs:[(Ent,?Inst,N,E,@CheckedHirEvalBody)] }
PendingExpansion { ContainerDeclRef:Ent ExpansionKind:E SyntaxBodyRef:Syn OriginRef:Src HygieneRef:@HygieneContext }
ItemContentVersion { TargetEntityRef:Ent HeaderHash64:F64 SignatureHash64:F64 BodyHash64:F64 TemplateHash64:F64 LayoutHash64:F64 }
QueryResultDepRecord { ConsumerQueryKey:Key Edges:[(Key,F64)] Probes:[(Str,?Str,E,B,F64)] FileDeps:[@ExternalFileDepRecord] Complete:B }
Key { Kind:E TargetDef:?Ent TargetType:?Ty InstanceKey:?Inst QueryingModule:?Str TemplateDefModule:?Str SubOpCode:?E }
ExternalFileDepRecord { BaseModulePathStr:Str ConsumingModulePathStr:Str RawPathStr:Str BaseDirRelStr:Str ResolvedCanonicalPathStr:?Str ReadSucceeded:B ContentSize:U ContentSha256:?H }
ArtifactSymbolDepRecord { TargetArtifactPathStr:Str MangledSymbolStr:Str ExpectedContentHash64:F64 }
BuildInputs { SourceFiles:[(Str,H)] PackageRoots:[(Str,Str)] SessionOptions:[(S,S)] Limits:[(S,U)] Backend:BackendBuildKey Complete:B }
BackendBuildKey { OptLevel:S RelocModel:S CodeModel:S BackendVersion:S Cpu:S Features:[S] }
```

**内嵌字段约定**

- `LexicalScope` 三组元组依次是别名/模块路径/起源、路径段/父节点下标/终点模块路径/`IsAlias`/绑定起源、名称/声明/`VisibleFromOrder`/卫生上下文/绑定标志（位 0–4 依次为 `IsImported`、`IsWildcardImport`、`IsValueBinding`、`IsComptimeConst`、`IsComptimeVar`，其余位为 0）。`ModuleHeader.IsConcreteModule == false` 表示无 `mod.ink` 的空中间目录节点（此时 `RootScopeRef` 与 `ExtensionIndexRef` 为空）。`HiddenDeclPresenceFlags` 的位 0、1 分别表示 `HasPrivateDecl` 与 `HasInitHook`，其他位为 0。`WellKnownItemsRecord` 的标签取 [`WellKnownItemKind`](../sema/session.md#arch-sema-core-items)。`AttributeDefRecord` 与 `DecoratorDefRecord` 的 `TargetMaskByScope` 固定含 3 项，依次对应 `TopLevel`、`Member`、`Local` 作用域的允许目标列表。
- `ParamDetail.TypeRef` 保存[逻辑形参](../sema/session.md#arch-sema-session)。每份定型的 `SignatureDetail` 必须引用 `CanonicalFuncSig`，后者逐项保存 [`SemFuncSig::Params` 的物理类型](../hir/types.md#arch-hir-types)。按[实例键](#arch-inkmeta-template)逐项交叉验证。接收者独立保存，`ReceiverMode` 取 `None`、`ByValue`、`MutRef` 或 `ConstRef`。独立函数类型也只引用 `CanonicalFuncSig`。运行期调用按 [ABI 分类](../codegen/abi.md#arch-codegen-abi)恢复约定，无需解码求值体。
- `LayoutState` 取 `NoAbiLayout`、`DependentPending` 或 `Computed`。`FieldLayoutEntry` 完整保留字段声明（元组元素与闭包捕获可为空）、声明宿主类型、字段名、直接序号、字段类型、偏移、尺寸、有效对齐与 `IsConst`/`IsRef`/`IsMutableAttr`，以无损恢复 [`hir::FieldLayout`](../hir/types.md#arch-hir-types)。非泛型具体名义类型的虚表、静态接口表、二分接口索引与 `DropInPlace` 直接挂接在 `NominalTypeDetail`（泛型实例挂接在 `InstanceTypeRef`）。捕获元组为名称、类型、`IsConst`、`IsRef`、`IsMutableAttr`。`VariantDeclRefs` 对齐 `EnumVariants`，判别值以底层类型宽度的小端位模式保存。`LifecycleFlags` 为 [`NominalTypeInfo`](../hir/types.md#arch-hir-types) 为真的 `Has…` 字段名。`ClassVTable` 的 `VirtualIntroRefs` 与 `MethodSlots` 同下标，分别还原 [`hir::VTableLayout`](../hir/types.md#arch-hir-types) 的 `VirtualIntroDecls` 与 `MethodSlots`，`MethodSlotEntries` 为实现声明/实例、类虚槽标志/序号、采纳默认实现标志/来源接口。`SortedEntries` 为接口类型、键哈希、完整键和表引用。
- `Dependencies` 的 `BuildInputs` 存在时占该区第 0 项且仅一条。`QueryResultDepRecord` 保存完成的[查询依赖](../sema/query.md#arch-sema-query)，`Edges` 为被依赖键和版本，`Probes` 为 `LookupProbe` 的规范路径、名称（空表示通配）、探测类别、命中状态和版本。适用范围与复验见[增量缓存](#arch-inkmeta-reuse)。

---

### arch-inkmeta-identity

**记录引用与跨包身份恢复** `[DONE]`

| 范围 | 定位与恢复机制 |
| --- | --- |
| 文件内记录 | 按 [`LocalRef`](format.md#物理文件布局与定长表结构) 定位。解码缓存以 `(PackageFileId, LocalRef)` 为键 |
| 跨包声明 | `EntityRef = (F16, @DeclHeader)` 或 `(F16, Str, Blob)`。首项 `DepPackageOrdinal` 为 0 时使用前式，本包直接寻址。非零时使用后式，按序号减一索引 `PackageManifest.DepPackageRefs`，核对构建代，再以定义模块规范路径和 `StableDeclKeyBytes` 查原包声明索引 |
| 具体泛型实例 | 分别解析原模板 `EntityRef` 和每个规范实参 `GenericArg`，按 [`InstanceTypeRef`](#arch-inkmeta-template) 恢复。**实例的类型身份始终归属模板定义包**，即使该实例记录存放在调用方包 B 的 `.inkmeta` 中 |
| 当前编译会话 | `PackageMetadataStore` 将不同 `.inkmeta` 文件解码出的同一声明或同一规范类型映射到同一个会话级 `hir::DefId` 与 `hir::TypeId` |

`DeclHeader.StableDeclKeyBytes` 由 [`TypeKeyEncoder::encodeStableDeclKey`](../sema/types.md#arch-sema-type-key) 生成。v1 写 `01 S L(D) S S L(P) N`。首字节为版本，其余组件的格式、模块路径、宿主选择与展开点取自 [`ffi-type-key`](../../semantic/09-layout-and-ffi.md#ffi-type-key)。此处只补充声明索引需要的字段，不能把声明键当作 `TypeKey`。

1. 前两项写定义模块及从外到内的词法宿主，不含目标本身。声明索引定位模板原声明，各普通宿主层省略特化信息（实参和模式序列均为空）。由实例化产生的请求模块顶层声明及其成员保留固有的 `0C` 和完整生成宿主实例层。使用声明的具体实例另以 [`InstanceTypeRef`](#arch-inkmeta-template) 表达。
2. 后两串分别写 [`SemDeclKind`](../sema/session.md#arch-sema-session) 的枚举项名及展开名，无名写空。`L(P)` 写该目标的 `DeclOrigin.ExpansionChain`，再追加引入关键字的原始位置（产物序号为 0）。无关键字的声明取引入名称或表达式的首 Token。无源码的合成项沿用生成源的定位，没有生成源时只保留展开链。`TokenOrigin` 必须保存条件裁剪前序号。
3. `N` 为前述字节相同的直接产物内从 0 起的序号，依定义方展开后顺序分配。合成项按合成角色名称、包装层深和目标层内序号排序。必须在筛选可达项前分配，不能按实例请求、加载、散列表或机器码发射顺序分配。普通同组唯一项为 0。序列化前检查模块内键唯一。
4. 例如模块 `m` 的 `var a`、`var b` 即使宿主链都为空，`GlobalVar` 后的名称段仍分别是 `01 61` 与 `01 62`。未定型的位置只保存 `StandaloneSyntaxExpr` 和第一阶段绑定。

跨包转发属性记录、代码片段或只读存储时，必须保留原产物的 `(OriginBuildUuid, OriginLocalRef)` 或完整逻辑宿主路径。定义方重新编译后不得盲目沿用旧文件内的 `RecordIndex`；当内容版本或逻辑路径无法确认一一对应时，触发[失效重算](#arch-inkmeta-reuse)。例如同一声明连续挂载两次参数相同的可重复属性，经中间包转发第二项的 `AttrInfo` 视图后，`asRecord` 仍须精确指向第二次挂载的记录槽。

`.inkmeta` 文件严禁写入任何宿主内存指针、C++ 对象虚表/内存转储或上次编译会话的临时编号。

---

### arch-inkmeta-interface

**模块接口、类型布局与链接符号记录** `[DONE]`

模块分别索引公开可导入名称、定义方词法环境和机器链接符号，三者指向同一批 `DeclHeader`。公开签名涉及私有类型时保存类型身份、可见性与引用关系。解码不授予源码访问权限，读取器也不按此关系拒载。[`basic-vis-consistency`](../../semantic/01-basic-concepts.md#basic-vis-consistency) 仍为 `[OPEN]`。

| 记录种类 | 持久化字段 | 消费方依据 |
| --- | --- | --- |
| `ModuleHeader` / `LexicalScope` | 规范模块路径、叶文件或 `mod.ink` 标记、子模块树（含无源码空中间目录）、导入边（含 `ModuleDepKind`）、作用域父链、绑定生效序号、卫生标记、导入别名和命名空间前缀树。`NameBucket` 通过 `HiddenDeclPresenceFlags`（独立比特 `HasPrivateDecl` 与 `HasInitHook`）精确区分公开声明、私有声明、`#[init]` 钩子与名称不存在 | [`basic-module-path`](../../semantic/01-basic-concepts.md#basic-module-path)、[`basic-module-import-conflict`](../../semantic/01-basic-concepts.md#basic-module-import-conflict) |
| `DeclHeader` | 稳定路径键、种类、宿主、可见性、`IsStatic`/`IsComptime`/`IsOpaqueFfi`/`IsSynthesized`、展开后声明顺序、`HygieneRef`、`OriginRef`、`AppliedAttrRefs`、详情引用及 `ContentVersion` | [`basic-decl-order`](../../semantic/01-basic-concepts.md#basic-decl-order)、[`basic-vis-default`](../../semantic/01-basic-concepts.md#basic-vis-default) |
| `SignatureDetail` / `ParamDetail` / `TypeAliasDetail` / `EnumVariantDetail` | 接收者修饰、形参顺序与名称、匿名 `_` 标记、规范类型、传递模式、参数包标记、默认表达式 `StandaloneSyntaxExpr` 引用及其定义作用域/非泛型 `Phase1BindingTableRef`（保证跨包调用默认实参可安全解析定义模块私有辅助函数）、返回类型、ABI、C 变参标志，以及透明 `using` 别名与枚举变体判别值详情 | [`call-overload-viable`](../../semantic/04-calls-and-lifecycle.md#call-overload-viable)、[`ffi-abi`](../../semantic/09-layout-and-ffi.md#ffi-abi) |
| `NominalTypeDetail` | 复合类型种类、基类与实现接口列表、枚举 `EnumTagType`（含纯编译期枚举）、实例字段与静态成员引用、枚举变体列表、方法与协议入口引用、匿名闭包捕获槽列表及可供反射的声明顺序 | [`meta-reflect-comptime`](../../semantic/10-reflection.md#meta-reflect-comptime)、[`meta-reflect-signature`](../../semantic/10-reflection.md#meta-reflect-signature)、[`closure-type-anon`](../../semantic/04-calls-and-lifecycle.md#closure-type-anon) |
| `ExtendDetail` / `ModuleExtensionIndex` | `extend` 定义模块、规范化目标类型模式、`where` 约束、成员桶以及本模块自身公开 `extend` 列表（`ModuleExtensionIndex` 仅记录本模块自身公开扩展，严禁混入传递扩展或私有扩展；自举 [`WellKnownItems`](../sema/session.md#arch-sema-core-items) 统一归属 `Manifest` 分区 `WellKnownItemsRecord`） | [`extend-methods`](../../semantic/06-oop-and-interfaces.md#extend-methods)、[`arch-sema-core-items`](../sema/session.md#arch-sema-core-items) |
| `ConcreteTypeLayout` / `ClassVTable` / `StaticInterfaceTable` | 字节尺寸、对齐、各字段偏移、有效对齐、打包/C 布局标记、枚举存储类型、类虚表槽（含纯编译期类继承的槽位，声明与实现均以 `(EntityRef, OptionalInstanceTypeRef)` 保留泛型实例键）、静态接口表父表与方法槽、二分接口索引、完整对象 `__init__` 钩子链、拷贝与析构入口。显式区分 `NoAbiLayout`（纯编译期类型）、`DependentPending` 与 `Computed` | [`ffi-aot-vm-boundary`](../../semantic/09-layout-and-ffi.md#ffi-aot-vm-boundary)、[`layout-type-desc`](../../semantic/09-layout-and-ffi.md#layout-type-desc)、[`arch-sema-construction`](../sema/flow.md#arch-sema-construction) |
| `RuntimeSymbol` / `OdrVerificationDigest` / `StartupInitHook` | 只为[发射计划](../sema/emission.md#arch-sema-emission)中的真实链接实体记录[修饰名](../sema/types.md#arch-sema-mangler)，不透明类型无符号记录。共享定义另存[完整比较载荷](#arch-inkmeta-link)，钩子关联 `ModuleImportEdge` 供[全局调度](../sema/emission.md#arch-sema-init-order) | [`ffi-link-symbol`](../../semantic/09-layout-and-ffi.md#ffi-link-symbol)、[`mem-new-delete`](../../semantic/03-memory-and-ownership.md#mem-new-delete)、[`basic-init-hook`](../../semantic/01-basic-concepts.md#basic-init-hook) |

例如，若包根模块 `a` 有私有声明 `item`，同时存在子模块 `a.item`，`from a import item;` 必须报告歧义（[`INK-S0113`](../sema/diagnostics.md#模块导入与查询环-ink-s0100)）；若 `a` 中仅有私有 `item` 而无子模块报 [`INK-S0230`](../sema/diagnostics.md#名称解析作用域与可见性-ink-s0200)，仅有 `#[init]` 钩子报 [`INK-S0114`](../sema/diagnostics.md#模块导入与查询环-ink-s0100)。由于 `NameBucket` 分别记录了 `HasPrivateDecl` 与 `HasInitHook` 独立比特，导入方只需读取名称桶摘要即可精确区分，无需解码私有声明正文。

---

### arch-inkmeta-bodies

**发布范围与双形态函数体编码（`TemplateAstBody` vs `CheckedHirEvalBody`）** `[DONE]`

`InkMetaSerializer` 和机器码发射共用 [`ReachabilityCollector::symbolPlans()`](../sema/emission.md#arch-sema-emission)（涵盖运行期可达与跨包求值体可达集合，包括动态名称和延迟分支要求保留的声明）。预留记录前核对机器链接需求与计划一致。若缺少已发射产物所需的跨包入口，停止发布。

`Bodies` 分区按语义阶段分别保存模板语法与定型函数。`Node`、`Field`、`Atom` 见[节点载荷生成](format.md#arch-inkmeta-wire)。

```text
TemplateAstBody { OwnerModuleRef:@ModuleHeader Roots:[N] FlatAstNodes:[Node] OriginRef:Src }
StandaloneSyntaxExpr { OwnerModuleRef:@ModuleHeader RootKind:E Root:N FlatAstNodes:[Node] OriginRef:Src }
CheckedHirEvalBody { OwnerDef:Ent InstanceKey:?Inst CanonicalFuncSigRef:@CanonicalFuncSig SourceFileRef:@SourceFileLineTable OriginRef:Src WrapLayerDepth:N SynthLifecycleTag:E InlineHint:E IsCold:B IsComptimeOnly:B IsNoReturn:B IsDelegatingConstructor:B HasClosureEnvParam:B UsesSretSlot:B InheritedAllowLintMask:F64 DropFlagCount:N ParamCleanupScopeId:N LocalSlots:[[Field]] Nodes:[Node] RootBlock:N CleanupScopes:[[Field]] }
```

语法根按源码顺序，`RootKind` 取 `Expr`、`TypeNode`、`BaseItem` 或 `Decl`。HIR 按 `RootBlock`、随后各作用域动作引用的 `DeferBody` 的顺序遍历根。`LocalSlots` 与 `CleanupScopes` 分别采用 [`HirLocalSlot` 和 `HirCleanupScope`](../hir/nodes.md#arch-hir-containers) 的内嵌字段映射（其中 `HirLocalSlot` 保留 `uint64_t OuterComptimeVarKey`）。

1. **`TemplateAstBody`（面向未实例化泛型模板、延迟分支与语法骨架表达式）**
   - 用于泛型类型/函数定义体、可省略形参的默认实参语法（当含调用点或模板依赖时）以及 [`meta-decorator-views`](../../semantic/08-comptime-and-metaprog.md#meta-decorator-views) 要求可取回原片段的签名骨架（形参列表、返回类型语法、字段默认值、枚举判别值表达式及基列表）。
   - `FlatAstNodes` 以 `AstNodeOrdinal` 关联子节点和第一阶段绑定。节点种类用[正文映射](format.md#arch-inkmeta-wire)的具体类名，标识符、数值拼写和 `FragmentSubstitution` 都可脱离原源文件恢复。
2. **`CheckedHirEvalBody`（面向具体函数、方法、`comptime func`、`@decorator` 与动态全局初值体的 `EvalBodyRef`）**
   - **发布边界**。对[求值可达集合](../sema/emission.md#arch-sema-emission)中的每个具定义的具体实体写出 `CheckedHirEvalBody`，即使包内只有运行期调用。递归访问私有函数、局部函数、闭包与私有常量时也逐项应用同一资格判定。对 [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) 排除的导入和外部 ABI 函数只保留签名、链接信息及真实 `HasBody`，不要求 `EvalBodyRef`。由[解释器](../sema/comptime.md#arch-sema-comptime)在实际调用且读取求值体前判定。
   - **两阶段解码与重映射**。定型函数来自 [`FlowAnalyzer`](../sema/flow.md#arch-sema-flow) 完成标注的 [`hir::HirFuncBody`](../hir/nodes.md#arch-hir-containers)：
     1. 从 `CanonicalFuncSigRef` 恢复物理签名，将 `SourceFileRef` 和 `OriginRef` 转为会话源码编号及范围，先调用 [`HirBuilder::beginDeserializedFunction`](../hir/builder.md#arch-hir-builder) 预注册全部槽位、清理作用域总数（`CleanupScopes.size()`）与 `DropFlagCount`；
     2. 逐项恢复 `HirLocalSlot[]` 槽位表（含 `DropFlagId` 与 `OuterComptimeVarKey`），经 `HirBuilder::setDeserializedDropFlagCount` 与 `bindDeserializedSlotDropFlag` 原样还原；
     3. `Nodes` 共用一张后序表，可表达语句引用表达式以及 `HirStmtExpr` 反向引用语句块。保留 `RollbackClassVptr`、`StmtTemporaries` 和调用点的 `VariadicEvalIndices`。`HirEvalQuoteExpr` 中的 `QuoteTemplate` 引用映射到会话全局 `SessionQuoteTemplateId`。冻结的 `comptime var` 快照、字面量和 `comptime(expr)` 结果引用 `Values`，已执行的语句级 `comptime` 块不进入节点表；
     4. 全部节点重建完毕后，调用 `HirBuilder::defineDeserializedCleanupScope` 按 [HIR 注册顺序](../hir/nodes.md#arch-hir-stmts) 原样回填每个清理作用域的父级及 `Actions`（保留 `Inactive` 占位、`DeferBody` 与动作下标，不在编解码时反转），最后调用 `HirBuilder::finishDeserializedFunction` 冻结返回只读 `const HirFuncBody*`。`PartialMoveExclusions` 中的 `ConstArrayIndex` 和[借用路径](../sema/comptime.md#arch-sema-comptime)下标以完整 `uint64_t` 编解码，字段或元组序号按 `uint32_t` 验宽。
   - **按需读取**。仅运行期调用且无需展开默认语法时跳过求值体。跨包求值通过[结构校验](#arch-inkmeta-validate)后复用只读函数，不能重新执行定义点已完成的语句级展开。

### arch-inkmeta-validate

**语义记录结构校验** [DONE]

`PackageMetadataStore` 先在私有暂存区按[正文格式](format.md#arch-inkmeta-wire)解码，再校验当前记录和使用所需的闭包。未发布的占位项不能作为查询命中返回。

- 语法树检查根、子节点、词法作用域、起源、插值及绑定表下标。仅核对结构与类别，不提前展开或检查未命中的语法分支。
- 函数体核对 `EvalBodyRef` 发布资格、所属声明、实例、签名、槽表、标志范围、后序子引用和操作数类型。逐类对照 [HIR 节点](../hir/nodes.md#arch-hir-exprs)检查调用目标、固定参数映射和变参求值序号等。核对根块、可达跳转目标、清理作用域父子关系与无环性、`DeferBody` 类别、动作下标和激活标志归属。校验完成后才交给 [`HirBuilder::finishDeserializedFunction`](../hir/builder.md#arch-hir-builder)。
- 常量按类型核对位宽、子值类型与数量、活动成员、只读槽、视图边界及符号位置。沿按值包含边进行未访问/访问中/已完成三态遍历，回到访问中项即拒绝。指向静态符号的地址只核对符号与子偏移，不展开初值。合法指针递归按[两阶段类型恢复](#arch-inkmeta-reuse)处理。
- 失败时不缓存部分结果。缺少应发布的求值体、畸形引用或上述结构错误返回 [`INK-M0002`](format.md#arch-inkmeta-diagnostics)，进入[整会话重建](#arch-inkmeta-reuse)。不得让解释器将外部记录错误当成内部断言失败。

---

### arch-inkmeta-template

**模板定义、第一阶段绑定表与调用方单态化实例记录** `[DONE]`

`Templates` 分区记录泛型模板头、定义点展开骨架与三态绑定表；`Types` 分区用 `InstanceTypeRef` 记录任意具体单态化实例的规范引用。跨文件类型身份与 [`ffi-type-key`](../../semantic/09-layout-and-ffi.md#ffi-type-key) 严格同构。

```text
InstanceTypeRef { EnclosingInstanceRef:?Inst TemplateEntityRef:Ent CanonicalGenericArgs:[GenericArgRecord] ForwardModes:[F8] HasDeferredTopLevelOutputs:B CachedNominalDetailRef:?@NominalTypeDetail CachedLayoutRef:?@ConcreteTypeLayout CachedVTableRef:?@ClassVTable CachedInterfaceTableRefs:[@StaticInterfaceTable] CachedInterfaceIndexRef:?@InterfaceIndex CachedMemberSymbolRefs:[@RuntimeSymbol] CachedEvalBodyRefs:[(Ent,?Inst,N,E,@CheckedHirEvalBody)] CachedStaticMaterializedRefs:[(Ent,Val)] CachedStaticComptimeConstRefs:[(Ent,Val)] CachedInstantiatedDetailRefs:[(Ent,@Detail)] CachedInstantiatedAttrRefs:[(Ent,[@AppliedAttrRecord])] QueryDepRef:?@QueryResultDepRecord }
GenericArgRecord = SingleType(Ty) | SingleValue(Ty,Val) | ArgPack([GenericArgRecord])
TemplateHeaderRecord { OwnerDeclRef:Ent TemplateParamScopeRef:Scope TemplateParams:[TemplateParam] DefaultArgBodyRefs:[?Syn] WhereItems:[(Syn,B)] DefinitionScopeRef:Scope Phase1BindingTableRef:@Phase1BindingTable VisibleExtendEntityRefs:[Ent] KnownDeductibleMemberRefs:[Ent] DefSiteAddedMemberRefs:[Syn] DefSiteAddedBaseRefs:[Syn] ShapeRef:?@TemplateShape AstBodyRef:?@TemplateAstBody }
TemplateParam { NameStr:Str IsTypeParam:B IsPack:B ResolvedValueParamType:?Ty ValueParamTypeAst:?Syn OriginRef:Src }
TemplateShape { OrderedMemberDeclRefs:[Ent] BaseSyntaxRefs:[Syn] CompletedExpansionRefs:[Syn] PendingExpansionRefs:[@PendingExpansion] }
Phase1BindingTable { OwnerDeclRef:Ent Entries:[Phase1BindingEntry] }
Phase1BindingEntry { AstNodeOrdinal:N BindingStateKind:Binding }
Binding = ResolvedEntity(Ent) | CandidateSet([Ent]) | DeferredLookup(Str,@HygieneContext,Scope,N,?@PendingExpansion)
```

`ForwardModes` 的编码按 [`ffi-type-key` 的 `M`](../../semantic/09-layout-and-ffi.md#ffi-type-key)。`DefaultArgBodyRefs` 与形参逐项对应，`WhereItems` 存谓词语法与包展开标志。`DeferredLookup` 的后两项为 `UseOrder` 与可选诊断用前置展开记录（恢复为 [`sema::Phase1Binding`](../sema/generics.md#arch-sema-generics-phase1) 时保留 `UseOrder` 即可满足实例化重查）。`QueryDepRef` 只关联[可复验缓存](#arch-inkmeta-reuse)，写出时若省略 `Dependencies`，此引用必须为空。

## 调用方本地单态化与跨包传递规则

假设包 A 的模块 `a` 定义公开模板 `Box[T]`，包 B 的模块 `b` 实例化了 `a.Box[i32]` 与 `a.Box[b.User]`，并在公开函数 `make` 的返回类型中暴露 `a.Box[b.User]`，包 C 只导入 B：

1. **身份归属定义方，代码生成在调用方**：B 在编译期按 `a.inkmeta` 中的 `TemplateHeaderRecord` + `TemplateAstBody` 在 B 本地实例化 `a.Box[i32]` 和 `a.Box[b.User]`，将用到的方法、虚表和运行期静态字段以 **`linkonce_odr` 符号**发射进 B 的目标码产物（见 [`arch-sema-emission`](../sema/emission.md#arch-sema-emission)）。在 `b.inkmeta` 中，这两个类型**绝不写为归属 `b` 的普通 `NominalTypeDetail`**，而是写为 `InstanceTypeRef(TemplateEntity = a.Box, Args = ...)`。A 的 `.inkmeta` 完全不需要修改。
2. **下游按需复用与复验**：C 读取 `b.make` 的返回类型时，通过 `b.inkmeta` 的依赖表定位 `a.Box` 模板身份并在 `b` 中解析 `b.User`，不会因此使 C 的源码获得 `a` 的导入绑定。仅识别类型身份或传透指针时不触发代码生成；当 C 需要访问字段布局或调用方法时，若 `b.inkmeta` 随附的 `CachedLayoutRef` 等缓存通过了[传递依赖版本复验](#arch-inkmeta-reuse)，可直接复用布局并在 C 需要本地发射代码时生成一致的 `linkonce_odr` 候选定义，否则 C 从 `a.inkmeta` 的模板体重新单态化。
3. **请求模块专属顶层产物**。B 的产物作为 B 的 `DeclHeader` 与对应符号、钩子记录保存。`HasDeferredTopLevelOutputs` 只作提示，不代表 C 已完成登记。C 触发实际实例化时，即使复用布局，也要沿 `TemplateEntityRef` 回到 A，按原定义作用域、绑定表、展开起源和实例键重建延迟装饰器列表，交给 [`ModuleInstantiationRegistry`](../sema/expand.md#arch-sema-decorators)按组重放。不得复制 B 的声明、沿用 B 的登记状态或向 A 回写。缺少必需模板数据走[损坏恢复](#arch-inkmeta-reuse)。触发边界由 [`meta-instantiation-output`](../../semantic/08-comptime-and-metaprog.md#meta-instantiation-output) 决定。

## 恢复模板定义的三态名称绑定（[`gen-dependent-lookup`](../../semantic/07-generics.md#gen-dependent-lookup)）

| `BindingStateKind` | 序列化内容与实例化恢复行为 |
| --- | --- |
| `ResolvedEntity` | 直接保存定义点已锁定的 `EntityRef`（含 A 内部的私有辅助函数或静态存储），实例化时直接使用，不受调用方同名符号干扰 |
| `CandidateSet` | 查找在定义点已完成、重载因依赖类型尚未决议。保存定义点捕获的 `CandidateEntityRefs[]`（如 `f(i32)` 与 `f(bool)`），代入实参后仅在该固定集合内做重载决议 |
| `DeferredLookup` | 查找结果依赖尚未展开的平铺 `${ ... }` 声明或依赖基类。保存标识符、`HygieneRef`、原词法 `ScopeRef` 及前置 `PendingExpansion` 引用，待实例化展开相应项后在原定义点环境中完成查找 |

---

### arch-inkmeta-fragments

**代码片段、词法卫生与跨文件诊断起源** `[DONE]`

`Fragments` 分区区分尚未求值的 `QuoteTemplate`（对应源码 `quote[Kind] { ... }`）与编译期已构造出的 `ConstructedCodeFragment`（对应 `Code[Kind]` 值）；`Origins` 分区持久化无源码发行时仍可精确定位行列的源文件行表与卫生标记链。

```text
QuoteTemplate { OriginModuleRef:@ModuleHeader CodeSlotKind:?E KindSyntaxBodyRef:?Syn DefinitionHygieneRef:@HygieneContext FlatQuoteTokens:[QuotePart] InterpolationExprBodyRefs:[Syn] OriginRef:Src }
ConstructedCodeFragment { CodeSlotKind:E SpecialFragmentKind:E BoundWrapTargetEntityRef:?Ent WrapParamIndex:?N WrapParamNameStr:?Str WrapParamIsForward:B FlatQuoteTokens:[QuotePart] Substitutions:[@FragmentSubstitution] OriginRef:Src }
QuotePart { OriginRef:Src Payload:QuoteBranch }
QuoteBranch = RawToken(E,?Str,?Blob,?E,?Blob,?N) | Group(E,Src,Src,[QuotePart]) | EscapedSpliceGroup(E,Src,Src,N,B,[QuotePart]) | Splice(N) | DynamicIdent(N) | Substitution(N)
FragmentSubstitution { OwnerFragmentRef:@ConstructedCodeFragment SlotIndex:N IsDynamicIdent:B IsPackSequence:B IsWherePackExpansion:B PayloadTypeRef:?Ty CapturedValueOrCodeRef:Capture }
Capture = Value(Val) | Code(@ConstructedCodeFragment) | Sequence([Capture])
SourceFileLineTable { OriginPackageNameStr:Str PackageRelPathStr:Str ByteLength:U ContentSha256:H LineStartByteOffsets:[U] }
TokenOrigin { OriginPackageOrdinal:F16 ModulePathStr:Str KeywordOriginModulePathStr:Str SourceFileRef:@SourceFileLineTable StartByteOffset:U EndByteOffset:U PrePruneTokenOrdinal:?N ExpansionPointKind:?E OutputOrdinal:N HygieneRef:?@HygieneContext ParentExpansionOriginRef:?Src }
HygieneContext { OriginModulePath:Str IsCallSite:B LastExpansionMark:?(Id,N) ScopeAndExpansionMarks:[(Id,B,N)] }
```

`RawToken` 依次写 [`QuoteRawToken`](../../../src/include/ink/frontend/ast/ast_quote.h) 的种类、标识符、原数值拼写、字符串模式、解码字节及字符标量。分组写定界符、开闭起源和子项，转义组在子项前加 `DollarCount` 与动态名标志。`Splice`、`DynamicIdent` 索引插值表达式表，`Substitution` 索引替换表。`LastExpansionMark` 写原包 UUID 与标记，标记链在两者间另写 `IsExpansionMark`。`OriginPackageOrdinal` 与 [`EntityRef`](#arch-inkmeta-identity) 使用相同的包编号。

| 记录 | 持久化细节 |
| --- | --- |
| `QuoteTemplate` | 种类表达式（或上下文推断标记）、分组 [`QuoteToken`](../../../src/include/ink/frontend/ast/ast_quote.h) 树、定界符、相邻性位置、原始数值拼写或已解码字符串载荷、插值表达式及每层 `$` 计数，完整保留 [`gen-two-phase`](../../semantic/07-generics.md#gen-two-phase) 的延迟解析边界 |
| `ConstructedCodeFragment` | 确定的 `CodeSlotKind`、Token 树、嵌套子片段与已求值捕获的 `FragmentSubstitution[]`。字符串动态名称 `$#(str)` 与按字段/方法身份绑定的成员插值采用不同替换标签，满足 [`meta-quote-splice`](../../semantic/08-comptime-and-metaprog.md#meta-quote-splice) |
| `HygieneContext` | 起源模块、词法 `ScopeMark` 链、每次宏/装饰器展开的 `ExpansionMark` 链及 `IsCallSite` 标记。读入会话时由 [`HygieneTable`](../sema/resolve.md#arch-sema-quote-hygiene) 映射为本次会话的紧凑 `HygieneId`，严格保持 [`meta-quote-hygiene`](../../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene) |
| `SourceFileLineTable` & `TokenOrigin` | 实例化或拼接跨包模板报错时，将 `SourceFileRef` 经 [`core::SourceManager::addSourcelessLineTableBuffer`](../sema/diagnostics.md#arch-sema-diagnostics) 映射至当前 `SourceManager` 中的无源码虚拟或物理 `SourceId`。即使删除了包 A 的 `.ink` 源码，仍根据 `PackageRelPathStr`、`ByteLength`、`LineStartByteOffsets[]` 和字节区间精确输出 A 与 B 各自的文件名与行列号（仅省略 A 的源码文本回显行） |

读入时仅在片段真正被拼接到活跃语法槽位时才恢复 `QuoteToken` 序列并交给 [`Parser::parseCodeSlot`](../../../src/include/ink/frontend/parser/parser.h)，保留 `$$(...)`、`$$#(...)` 多层转义每次只剥离一层的语义（前端缺口见 [`arch-frontend-ast-gaps`](../frontend/parser.md#arch-frontend-ast-gaps)）。

---

### arch-inkmeta-reflection

**装饰器、属性挂载与编译期/运行期反射记录** `[DONE]`

同一声明在不同展开阶段的反射骨架共享同一个 `DeclHeader` 引用，通过阶段序号和实例上下文区分视图：

| 查询或机制 | `.inkmeta` 持久化依据 |
| --- | --- |
| [`declShape(T)`](../../semantic/08-comptime-and-metaprog.md#meta-expand-order) 与装饰器 `*DeclInfo` 视图 | 从 `TemplateShape` 或具体类型展开阶段骨架读取当时可见的成员与 `StandaloneSyntaxExpr` 类型片段；尚未解析的依赖项保持无值 `optional`，绝不用最终布局反填（见 [`meta-decorator-views`](../../semantic/08-comptime-and-metaprog.md#meta-decorator-views)） |
| 装饰器跨包执行 | `DeclHeader` 关联角色、目标掩码、作用域掩码与 `CheckedHirEvalBody`；`Wrap` 装饰器通过 `FunctionDetail.WrapperOriginalDefRef` 关联各层匿名私有原实现，保留 `wrap.originalCall` 与显式改参调用的区别（见 [`meta-decorator-slots`](../../semantic/08-comptime-and-metaprog.md#meta-decorator-slots)） |
| 属性挂载 `AppliedAttrRecord` | 按 [`arch-sema-attr-pipeline`](../sema/expand.md#arch-sema-attr-pipeline) 记录原属性声明 `EntityRef`、挂载目标、挂载次序、保留策略与求值状态；未求值的依赖属性存 `StandaloneSyntaxExpr` 实参，已求值属性存 `Values` 分区的规范实参引用与 `AttrRecordSlot` 引用（解码时映射入 `ConstValPool::AttrRecordSlots`，与逻辑序列容器 `ComptimeReadonlySlot` 严格区分） |
| `AttrInfo.asRecord` | 按 [`meta-reflect-attribute`](../../semantic/10-reflection.md#meta-reflect-attribute) 直接引用原挂载的 `AttrRecordSlot`（经中间包转发时以 `(OriginBuildUuid, OriginLocalRef)` 保留原挂载身份并由 `PackageStoreRegistry` 全局去重），绝不从公开字段或 `rawArgs` 逆向拼凑；运行期 Tag 另按 [`attr-runtime-tag`](../../semantic/08-comptime-and-metaprog.md#attr-runtime-tag) 引用只读静态符号 |
| `typeInfo(T)` | `NominalTypeDetail` 完整保留私有字段、私有方法、声明宿主、继承来源、类虚方法槽与展开后顺序（见 [`arch-sema-reflect-comptime`](../sema/reflect.md#arch-sema-reflect-comptime)）；反射枚举与普通名称查找各自从完整声明关系构建视图，不能只遍历公开导出桶 |
| 运行期反射句柄 | 消费 [`RuntimeReflectPlan`](../sema/reflect.md#arch-sema-reflect-runtime)，按 [`reflect-runtime`](../../semantic/10-reflection.md#reflect-runtime) 与 [`reflect-identity`](../../semantic/10-reflection.md#reflect-identity) 在 `Values` 与 `Symbols` 中只记录反射实体身份与只读元数据符号名，运行期物理地址由目标代码产物重定位提供 |

---

### arch-inkmeta-values

**编译期常量图、静态初值与符号重定位** `[DONE]`

`Values` 分区对不可变编译期常量做有向无环驻留存储。将编译期值持久化进 `.inkmeta`（例如供跨包模板实参或 `AttrInfo` 读取）并不代表该值允许物化到运行期内存；运行期物化资格单独由 [`ValueMaterializer`](../sema/comptime.md#arch-sema-materialize) 按 [`ct-only-types`](../../semantic/08-comptime-and-metaprog.md#ct-only-types) 和 [`ct-materialize`](../../semantic/08-comptime-and-metaprog.md#ct-materialize) 判定。

```text
ConstScalarOrString { TypeRef:Ty Payload:Scalar }
Scalar = Uninitialized() | Bits(N,X) | String(Str) | Bytes(Blob)
ConstAggregateOrUnion { TypeRef:Ty Elements:[Val] ActiveUnionFieldIndex:N DynamicClassTypeRef:?Ty HiddenBoundMember:?Method HiddenAttrRecordSlot:?(Id,@AttrRecordSlot) }
ConstMetaHandle { TypeRef:Ty Payload:Handle }
Handle = Type(Ty) | Code(@ConstructedCodeFragment) | FuncValue(Method,?Ty,[Val]) | AttrInfoHandle(Id,@AttrRecordSlot) | RuntimeTypeInfoVal(Ty)
ConstSymbolicPtrOrSlice { TypeRef:Ty Target:PtrOrigin InterfaceTypeRef:?Ty StaticImplTypeRef:?Ty IsReadonly:B SliceLength:?U UsesLogicalSlot:B ByteOffset:U SlotIndex:U SubobjectPath:[U] InnerByteOffset:U }
PtrOrigin = Null() | StaticGlobal(Method) | FunctionSym(Method) | ComptimeReadonlyCopy(Id,@ComptimeReadonlySlot) | StaticReadonlyBytes(Blob) | AttrRecordSlot(Id,@AttrRecordSlot)
ComptimeReadonlySlot { ElementType:Ty Elements:[Val] }
AttrRecordSlot { RecordValRef:@ConstAggregateOrUnion }
```

`Bits` 的第一项为位宽，第二项为恰好向上取整到字节的低位在前的位串，未使用高位为零。`(Id,@…Slot)` 在该 UUID 标识的原包中验证引用。`SubobjectPath` 的每项按宿主类型区分字段与数组索引，先验宽再转换。`FuncValue` 依次写目标、可选闭包类型及捕获值。

聚合值按字段或元素顺序保存，子项可为未初始化哨兵。`ActiveUnionFieldIndex` 的无活动项是 `0xFFFF'FFFFU`。`DynamicClassTypeRef`、闭包的捕获槽和 `AttrInfo` 的隐藏绑定与公开字段分别保存，后者沿用[属性原槽](#arch-inkmeta-reflection)。整数校验 [`IntegerBits`](../../../src/include/ink/core/numeric/integer_bits.h) 的 256 位上限，浮点保留原始 IEEE-754 位模式。`StaticImplTypeRef` 与 `InterfaceTypeRef` 的适用范围由[编译期指针表示](../sema/comptime.md#arch-sema-comptime)决定。

`ComptimeReadonlySlot` 与 `AttrRecordSlot` 分别引用逻辑序列主体和独立的属性记录。以原包及原槽去重，视图位置留在指针或切片中。按[插值规则](../../semantic/08-comptime-and-metaprog.md#meta-quote-splice)传递普通切片时保留原出处、位置及长度，只有捕获序列分支才写 `Sequence`，不把普通切片重建成一份从偏移零开始的数组。

编译期活动求值栈帧、临时堆账本、进程内宿主指针与句柄一律不写入 `.inkmeta`。全局变量与运行期静态字段在 `VarDetail` 中记录声明类型 `TypeRef`、初始化模式 `InitKind`（`StaticMaterialized` / `DynamicRuntime` / `ExternLinkImport`）、展开序 `ExpandedOrder`、`NeedsInitGuard`/`NeedsExitDestructor` 标志，以及静态物化值 `MaterializedValueRef` 或运行期动态初始化体 `DynamicInitBodyRef`；模块级动态初始化聚合入口另通过 `ModuleDynamicGlobalInit` 持久化供三阶段启动调度使用。

---

### arch-inkmeta-link

**程序链接前核验** [DONE]

[最终链接驱动](../codegen/driver.md#arch-codegen-driver)将本包和全部参与包的同一批已固定快照交给 `ProgramLinkVerifier::verify`。检查[目标和依赖兼容性](#arch-inkmeta-reuse)、[表头版本](../../semantic/09-layout-and-ffi.md#ffi-aot-vm-boundary)与配套目标文件摘要。缺记录、畸形载荷或快照不兼容按 [`MetaError`](format.md#arch-inkmeta-diagnostics) 返回。核验期间不运行求值器，不按机器码反推前端结果。

1. `InkMetaSerializer` 从[发射计划](../sema/emission.md#arch-sema-emission)中为每份共享定义产生 `OdrVerificationDigest`，包含未直接导出的实例和表。键和比较内容的范围由 [`ffi-shared-definition`](../../semantic/09-layout-and-ffi.md#ffi-shared-definition) 各行定义。`EntityKind` 依次取 `Type`、`Function`、`StaticField`、`VTable`、`InterfaceTable`。`CanonicalTargetKeyBytes` 对类型和类表写完整类型键，对接口表写两段 `X`（实现类型键、接口类型键），对字段写 `(X,N)`（宿主键、直接序号），对函数写 `(X,X)`（[声明键](#arch-inkmeta-identity)、[完整实例键](../sema/types.md#arch-sema-type-key)）。
2. `StructuralSummaryBytes` 存**完整**比较内容。对该行规定的语义结果按 [`[Field]`](format.md#arch-inkmeta-wire) 规范化，类型记录关联布局与 [`RuntimeReflectPlan`](../sema/reflect.md#arch-sema-reflect-runtime)，函数取完成绑定的定型 HIR 与实际 ABI，字段区分 `InitKind`（静态初始化取原始物化值和按偏移排序的重定位，运行期动态初始化取规范化的 `DynamicGlobalInit` 定型 HIR 及 `NeedsInitGuard`/`NeedsExitDestructor` 与守卫符号身份），表取表头、父表及顺序槽。只投影该行规定的可比较信息。将每个文件或会话引用换为对应完整键、字节或内联值（`Atom` 中以 `14 X` 表示，专用于此处），重定位目标带子偏移。函数内部槽与节点按规范遍历首次出现重编号，去除位置、调试信息、诊断掩码和构建代。`ContentDigest` 为该字节串的 SHA-256。完整内容独立于 `EvalBodyRef` 的发布资格。
3. 核验器按 `(EntityKind, CanonicalTargetKeyBytes)` 分组，组内摘要不同即冲突，相同仍逐字节比较完整载荷。按声明保存每个模块的导入签名和 `RuntimeSymbol`（包括未被调用的导入），不在包内按符号名折叠。另按 [`ffi-link-symbol`](../../semantic/09-layout-and-ffi.md#ffi-link-symbol) 对不同模块的实际导入符号分组，使用 `RuntimeSymbol` 的最终修饰名、符号种类、完整规范类型和变量声明的只读性，不能拿目标段属性代替只读性。对独立兄弟包再汇总 `PackageManifest.GlobalAllocatorRef`，按完整声明和实例身份去重，出现多个不同定义亦报冲突，见 [`mem-new-delete`](../../semantic/03-memory-and-ownership.md#mem-new-delete)。同模块检查归[语义发射规划](../sema/emission.md#arch-sema-emission)。
4. 冲突返回 `ProgramLinkConflict`，保留实体或最终符号、双方包、模块、位置和不一致项。通过后才允许合并和重定位。静态字段和可取址入口的合并交给[后端](../codegen/emit.md#arch-codegen-globals)。动态加载、跨端调用和热替换按[后端进度](../codegen/README.md#arch-codegen)单独处理。

### arch-inkmeta-publication

**不可变目标文件与单一清单发布** [DONE]

1. `PackagePublication::begin` 为本次发布分配新的 `BuildUuid`，以 `OutputCodeArtifactPath` 为命名基准，在同目录独占预留带 UUID 的新路径。碰撞时换代重试。`codeArtifactPath()` 只交给本代写入方，已发布路径始终不可覆盖。`OutputInkMetaPath` 是唯一切换点。
2. 后端关闭新目标文件后，`InkMetaSerializer::emitPackageMetadata` 落盘并回读计算 SHA-256，将实际路径（相对清单目录）和摘要写入 `CompanionArtifact`。按规范模块路径、展开序和完整类型键等稳定顺序先预留记录再填交叉引用，处理指针递归时复用预留槽，不采用散列表迭代顺序。若两输出位置不能相对寻址，使用规范绝对路径。
3. 在清单路径的跨进程发布锁下，确认新产物、清单记录与引用完整，再调用 [`writeAtomicallyToFile`](format.md#容器读写核心类)一次切换清单。切换前失败不触碰旧代，由发布对象清理未提交文件或留给后续回收。切换成功即提交，后续清理失败不能撤销或删掉已发布产物。
4. 读者在同一把锁下打开清单并取得该代跨进程读租约，然后才释放锁。`PackageMetadataStore` 持有租约直到最后一次使用（含延迟打开目标文件、启动桩及最终链接）。回收方在锁内核对当前清单及代租约，只回收已确定非当前、已结束写入且没有读者的代。无法证明无人使用时保留。新发布即使在读者打开目标文件之前发生，也不会使读者换代。

### arch-inkmeta-reuse

**按需加载与失效复验** [DONE]

`PackageManifest` 固定[有效目标](../sema/session.md#arch-sema-target)的架构、OS、`abiEnvironment()`、影响 ABI 的标志、指针宽度和端序，另记后端、语义、工具链、表头与类型键版本及依赖传递闭包（`IsDirect` 区分直接依赖）。下列路径分别判定。

| 入口 | 复验 |
| --- | --- |
| 导入已发布包 | `verifyTargetAndPreprocCompatibility(Store, false)` 验证语义、目标布局 ABI、表头和类型键版本兼容性。使用定义包已裁剪的模板，不要求调用方与定义包的预处理摘要相同。兼容时可恢复接口和可求值体。是否可混合执行由[代码生成能力](../codegen/README.md#arch-codegen)另行判断 |
| 同包源码增量 | `verifyTargetAndPreprocCompatibility(Store, true)` 再核对包与工具链版本、全部有效目标配置（含后端）、自举模式、传递依赖代及[预处理器](../frontend/preprocessor.md#arch-frontend-preprocessor)返回的 `std::optional<PreprocessorEnvDigest>`。本次或上次为 `nullopt`，或两份摘要不同，都不能复用同包缓存。空值可随本次成功构建发布 |
| 复用查询 | 先验证下列语义输入和查询依赖。`Dependencies` 可省略，省略或缺少 `Complete` 证据时只视为缓存未命中。已发布依赖包中的可选实例缓存也须按本次实例化环境复验，不能证明等价时按[模板恢复](#arch-inkmeta-template)重新实例化 |
| 复用目标文件 | `canReuseCodeArtifact` 要求整包语义复验成功，且 `BackendBuildKey`、产物符号依赖、实际文件及其摘要全部匹配。只改变优化级别、重定位模型等非 ABI 选项时，可保留有效语义结果并重做机器码。需要的 HIR 未缓存则从源码补算。仅完整命中可保留旧代不发射 |

**语义输入与反向失效**

1. `BuildInputs` 以包内相对路径及内容摘要记录本次源码集合，以规范路径记录包根与依赖资源根。`SessionOptions` 记录 [`SemaSessionOptions`](../sema/session.md#arch-sema-session) 未列入清单或根表的全部生效配置（键为字段名，布尔值写 `0` 或 `1`，字符串写原值），包括绝对路径及包外读取权限。`Limits` 取[当前生效的全部资源上限](../sema/session.md#arch-sema-config)，不能取建议默认值。`BackendBuildKey` 用后端提供的实际配置，特性按名称排序去重。缺少任一必需输入、预算或策略变化时重算对应语义及下游产物。
2. 源码集合或文件变化时重建受影响的模块树与声明索引。`ItemContentVersion` 分开记录声明头、签名、求值体、模板骨架和布局的确定性版本。`verifyCachedQueryDependencies` 按[查询图](../sema/query.md#arch-sema-query)复核所有正负探测及候选淘汰转交的依赖，包括无 `mod.ink` 的目录和新增子模块。前次成功命中也要重判。沿反向边使变更传播到消费者与代码产物，不能证明影响范围时重算整包。
3. `verifyExternalFileDependencies` 按每次读取（含失败）原基准模块、目录及原路径，调用本次 [`SandboxFileReader`](../sema/comptime.md#arch-sema-comptime) 执行[权限与读取检查](../../semantic/08-comptime-and-metaprog.md#ct-limits-io)。比较规范解析结果、成功与否、字节数与成功读取的内容摘要。失败记录内容长度记 0、摘要为空。权限变化或文件由缺失变为存在时使消费方失效，缺少查询归属时使整个消费模块失效。
4. 输入差异触发重算，不作为已发布包损坏报告。读取错误或记录结构不合格沿[元数据错误通道](format.md#arch-inkmeta-diagnostics)处理。

## 加载与依赖复验

1. **解析全局包依赖图**：登记模块前核对整个编译会话中同一规范模块路径必须解析到唯一包来源与同一 `BuildUuid`。若 B 和 C 分别依赖包 A 的两个不兼容构建且无法统一重编，立即报告两条依赖路径与构建冲突（[`INK-M0003`](format.md#arch-inkmeta-diagnostics)），禁止按加载先后覆盖或篡改 `TypeKey`。
2. **两阶段恢复声明与类型**：恢复模块树和 `NameBucket` 索引；解码互相引用的指针递归类型时，先在会话 `TypeTable` 中预留名义 `TypeId` 并写入映射表，再解码字段与方法签名。
3. **无源码外部文件基准**：`SourceFileLineTable` 记录原包名与包内相对路径。B 首次实例化 A 的模板并触发 `readFile("cfg.json")` 时，导入方通过 `PackageResourceRootMap` 映射回 A 原文件所在目录执行 [`SandboxFileReader`](../sema/comptime.md#arch-sema-comptime) 沙箱检查；缺少 A 的资源根映射时直接报 [`INK-S0932`](../sema/diagnostics.md#编译期求值反射与封口-ink-s0900)，严禁回退读取 B 目录下的同名文件。
4. **预校验与整会话重建（无半途状态回滚）**：`InkMetaModuleProvider` 将 `MetaError` 完整保留 `(Section, RecordIndex, ByteOffset)` 映射为 [`sema::ModuleLoadError`](../sema/session.md#arch-sema-session) 经 `std::expected` 上抛（绝不吞噬为“名称不存在”“`where` 约束为假（SFINAE）”或“空代码片段”）。[`PackageCompiler`](../codegen/driver.md#arch-codegen-driver) 挂载 `.inkmeta` 时使用缓冲式 `DiagnosticConsumer` 预校验；若后续懒解码仍遇 [`INK-M0001`–`INK-M0003`](format.md#arch-inkmeta-diagnostics) 且可从源码重建，则直接丢弃受损的整份 `SemaSession`（释放其 Arena/类型表/查询图/挂钩）并创建全新的干净 `SemaSession` 从源码重算，彻底规避局部回滚导致状态与告警不一致。

## 核心类、字段与接口

`PackageStoreRegistry` 独占所有 `PackageMetadataStore`。`loadAndRegisterPackage` 通过私有构造函数注入所属注册表和[读租约](#arch-inkmeta-publication)，在 `wireAndVerifyAllDependencies` 完成前只可读取清单与依赖。缺失原包或构建代不符走 `INK-M0003`。注册表先于 `SemaSession` 创建并在会话释放后销毁。重新建会话前调用 `clearAllSessionBindings`，同时清除全局去重表及每个存储的会话映射和 Arena 指针。

```cpp
namespace ink::inkmeta
{
    struct EntityRef
    {
            std::uint16_t DepPackageOrdinal = 0;
            LocalRef LocalDeclRef = LocalRef::null();
            LocalRef ExternalModulePathStr = LocalRef::null();
            LocalRef ExternalStableDeclKeyBlob = LocalRef::null();

            constexpr bool isLocalToPackage() const noexcept
            {
                return DepPackageOrdinal == 0;
            }
    };

    struct BackendBuildKey
    {
            std::string OptLevel;
            std::string RelocModel;
            std::string CodeModel;
            std::string BackendVersion;
            std::string Cpu;
            std::vector<std::string> Features;

            bool operator==(const BackendBuildKey&) const noexcept = default;
    };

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
            std::expected<void, MetaError> commit(InkMetaContainerWriter& Writer);
            struct State;
            std::unique_ptr<State> Data;
    };

    enum class CompanionArtifactKind : std::uint8_t
    {
        ObjectFile = 0,
        StaticLibrary,
        InkVmModule,
    };

    struct CompanionArtifactDesc
    {
            std::string ArtifactPath;
            CompanionArtifactKind Kind = CompanionArtifactKind::ObjectFile;
            std::array<std::uint8_t, 32> ContentSha256{};
    };

    // 无会话依赖的包级启动清单，专供 AotProgramInitSynthesizer 在最终链接阶段直接从各包 .inkmeta 读取三阶段启动输入。
    struct PackageStartupManifest
    {
            std::vector<sema::ProgramInitHookDesc> StartupInitHooks;
            std::vector<sema::ProgramModuleDynamicInitDesc> ModuleDynamicGlobalInits;
            std::vector<sema::ProgramModuleDepDesc> ModuleImportEdges;
    };

    struct PackageResourceRootMap
    {
            std::unordered_map<std::string, std::string> PackageNameToDirectory;
    };

    class PackageStoreRegistry;
    class GenerationLease;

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
            void clearSessionBindings() noexcept; // 整会话丢弃重建时清空上次会话映射缓存

            // 无 SemaSession 依赖读取启动清单与链接核验记录（供 AotProgramInitSynthesizer 与 ProgramLinkVerifier 使用）。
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
            void bindResolvedDependencies(std::vector<PackageMetadataStore*> Dependencies) noexcept;

            PackageStoreRegistry& Registry;
            std::unique_ptr<GenerationLease> ReadLease;
            std::vector<CompanionArtifactDesc> Artifacts;
            std::unique_ptr<InkMetaContainerReader> Reader;
            std::string ArtifactPath;
            std::string PackageName;
            std::array<std::uint8_t, 16> BuildUuid{};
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

    // 统一管理当前编译全部依赖包 Store，完成传递依赖图接线、全局 BuildUuid 唯一性校验（冲突报 INK-M0003），
    // 以及跨包转发卫生标记与 AttrRecordSlot 的全局会话级去重。
    class PackageStoreRegistry final
    {
        public:
            explicit PackageStoreRegistry(const PackageResourceRootMap& ResourceRoots);
            PackageStoreRegistry(const PackageStoreRegistry&) = delete;
            PackageStoreRegistry& operator=(const PackageStoreRegistry&) = delete;

            std::expected<PackageMetadataStore*, MetaError> loadAndRegisterPackage(std::string_view FilePath);
            std::expected<void, MetaError> wireAndVerifyAllDependencies();
            PackageMetadataStore* findPackage(std::string_view PackageName) const noexcept;
            PackageMetadataStore* findPackageByBuildUuid(std::span<const std::uint8_t, 16> BuildUuid) const noexcept;
            std::span<const std::unique_ptr<PackageMetadataStore>> stores() const noexcept;

            // 全局跨包去重：确保经中间包 B 转发的包 A 卫生标记与 AttrRecordSlot 映射到与直读包 A 完全相同的会话 ID。
            std::uint32_t mapOrAllocateSessionHygieneMark(sema::SemaSession& Session, std::span<const std::uint8_t, 16> OriginBuildUuid, bool IsExpansionMark, std::uint32_t OriginMarkValue);
            std::expected<std::uint32_t, MetaError> resolveOrDecodeAttrRecordSlot(sema::SemaSession& Session, std::span<const std::uint8_t, 16> OriginBuildUuid, LocalRef OriginSlotRef);
            void clearAllSessionBindings() noexcept;

        private:
            struct OriginHygieneMarkKey
            {
                    std::array<std::uint8_t, 16> OriginBuildUuid{};
                    bool IsExpansionMark = false;
                    std::uint32_t OriginMarkValue = 0;

                    bool operator==(const OriginHygieneMarkKey& Other) const noexcept = default;
            };

            struct OriginAttrRecordSlotKey
            {
                    std::array<std::uint8_t, 16> OriginBuildUuid{};
                    LocalRef OriginSlotRef = LocalRef::null();

                    bool operator==(const OriginAttrRecordSlotKey& Other) const noexcept = default;
            };

            struct OriginKeyHash
            {
                    std::size_t operator()(const OriginHygieneMarkKey& Key) const noexcept;
                    std::size_t operator()(const OriginAttrRecordSlotKey& Key) const noexcept;
            };

            const PackageResourceRootMap& ResourceRoots;
            std::vector<std::unique_ptr<PackageMetadataStore>> OwnedStores;
            std::unordered_map<std::string, PackageMetadataStore*> StoresByPackageName;
            std::unordered_map<OriginHygieneMarkKey, std::uint32_t, OriginKeyHash> SessionHygieneMarkMap;
            std::unordered_map<OriginAttrRecordSlotKey, std::uint32_t, OriginKeyHash> SessionAttrRecordSlotMap;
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
            static sema::ModuleLoadError toModuleLoadError(const MetaError& Error, std::string_view ArtifactPath); // 完整保留 Section/RecordIndex/ByteOffset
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

    class InkMetaSerializer final
    {
        public:
            // 仅经 SemaSession / NameResolver / ExtendRegistry 的公开只读枚举接口持久化语义表、查询图和外部文件依赖（零反向友元依赖）；符号修饰由 sema::SymbolMangler 提供。
            InkMetaSerializer(sema::SemaSession& Session, const sema::SemaCompileOutput& CompileOutput, const sema::SymbolMangler& Mangler);

            std::expected<void, MetaError> emitPackageMetadata(std::string_view PackageName, std::span<const sema::ModuleId> PackageModules, PackagePublication& Publication, const BackendBuildKey& Backend);

        private:
            LocalRef internString(std::string_view Text);
            LocalRef internBlob(std::span<const std::uint8_t> Data);
            void reserveAllReachableDeclsAndTypes(std::span<const sema::ModuleId> PackageModules);
            LocalRef encodeType(hir::TypeId Type);
            LocalRef encodeConstValue(hir::ConstValId Value);
            LocalRef encodeTemplateAstBody(const sema::TemplateSkeleton& Skeleton);
            LocalRef encodeCheckedHirEvalBody(const hir::HirFuncBody& Body);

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
            InkMetaDependencyVerifier(sema::SemaSession& Session, const PackageResourceRootMap& ResourceRoots);

            // false 代表缓存未命中。结构错误以及已发布依赖包不兼容返回 MetaError。
            std::expected<bool, MetaError> verifyTargetAndPreprocCompatibility(const PackageMetadataStore& Store, bool IsSamePackageIncrementalReuse);
            std::expected<bool, MetaError> verifyCachedQueryDependencies(const PackageMetadataStore& Store, LocalRef QueryDepRecordRef);
            std::expected<bool, MetaError> verifyExternalFileDependencies(const PackageMetadataStore& Store, std::span<const LocalRef> FileDepRefs);
            std::expected<bool, MetaError> canReuseCodeArtifact(const PackageMetadataStore& Store, const BackendBuildKey& Backend);

        private:
            sema::SemaSession& Session;
            const PackageResourceRootMap& ResourceRoots;
    };

    struct ProgramLinkConflict
    {
            std::string Context;
            std::string Description;
    };

    class ProgramLinkVerifier final
    {
        public:
            static std::expected<void, std::variant<MetaError, ProgramLinkConflict>> verify(PackageStoreRegistry& ParticipatingPackages, const target::TargetContext& Target);
    };
} // namespace ink::inkmeta
```

---

### arch-inkmeta-checks

**建议的验收场景** `[DONE]`

对同一组包，分别从源码和已发布元数据编译依赖方。使用独立会话并交换依赖的加载顺序，比较绑定、类型键、各处诊断位置、展开结果、符号引用和运行结果。分别统计读取的索引与解码的记录正文。容器损坏用例另见[格式验收](format.md#arch-inkmeta-format)。

| 场景 | 可观察结果 |
| --- | --- |
| B 仅在运行期调用无默认参数的 `add`，再改为编译期调用可求值的同一函数 | 前者不解码 `add` 的 `CheckedHirEvalBody`，后者按需解码并可求值，两者都不解码无关 `TemplateAstBody` |
| A 的 `foo` 以私有 `helper()` 为默认值，B 分别省略和显式传值 | 两种调用均链接运行成功，仅前者调用 `@a.helper`。B 直接按名调用它时报可见性错误。另测缺少入口时的[链接和加载诊断](../../VM-Linker.md#linkonceodr) |
| C 分别通过 B 的 `make` 和显式导入 A、B 得到 [`a.Box[b.User]`](#arch-inkmeta-template) | 两种路径所得 `TypeKey` 完全相同。A 的发布文件保持不变 |
| B、C 独立实例化同一带可写静态字段的类型，再链接执行 | 一致时函数入口和字段地址各自唯一，B 写入后 C 可读。不同实参的存储独立。分别只改布局、反射、函数绑定、表槽、初值或重定位，含模拟摘要相同的情形，均在合并前报告双方 |
| A 模板一次展开生成两个 [`@register` 产物](../../semantic/08-comptime-and-metaprog.md#meta-instantiation-output)，B 实例化后 C 先识别类型、再复用其布局并请求实例 | 仅识别时 C 不登记，实际请求后 B、C 各有一组。同模块重复请求和交换请求顺序不改变结果 |
| 交换 [`choose`](../../semantic/07-generics.md#gen-dependent-lookup) 两个实例的请求顺序并重复请求 | `choose[true]()` 和 `choose[false]()` 分别为 `2`、`1`，定义点的 `DeferredLookup` 记录不变 |
| 在 [`g[T]`](#arch-inkmeta-template) 的调用模块另声明同名 `f` | `g` 的候选集仍来自定义点 `CandidateSet`，`i32` 和 `bool` 两次代入各选中对应重载 |
| 普通函数的语句级 `comptime` 块在展开时调用 `compileWarning`，导入后在编译期调用该函数两次 | `CheckedHirEvalBody` 不含已执行完的语句级展开块，两次调用均不重新执行该块，使用点快照不变 |
| 将 [`meta-quote-hygiene`](../../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene) 的 `helper` 片段经中间包转发，展开点也有同名函数 | 裸名称仍绑定到原定义。改用按字符串生成的动态名称时，按相应展开点查找 |
| 从缓存读取 [`meta-reflect-attribute`](../../semantic/10-reflection.md#meta-reflect-attribute) 的定义骨架及多个实例 | 未求值状态不被实例覆盖。复制含用户数据的 `AttrInfo` 后仍能访问同一 `AttrRecordSlot` 记录 |
| 依次恢复 `TemplateParam`、`Type`、`Base` 片段及含 `$$#(...)` 的嵌套片段 | 解析入口与源码一致，转义每层只剥离一次，未命中的分支不解析片段内部语法 |
| A 的 `comptime const` 或静态初值由 `readFile` 决定。首次文件缺失，随后创建并改变初值 | `InkMetaDependencyVerifier` 使旧值及对应代码产物失效。重建后 B 的 `comptime` 常量求值（读取 A 的 `comptime const`）与运行期动态初始化/运行期代码（读取 A 的公开全局 `const`）均取得新值。不能重建时拒绝混用 |
| B 首次实例化 A 的模板时读取相对路径，两包各有同名文件 | 使用 A 的原文件目录基准。缺少资源根映射时报 [`INK-S0932`](../sema/diagnostics.md#编译期求值反射与封口-ink-s0900)，不能读取 B 的同名文件 |
| 分别导入已裁剪的异后端兼容包，再以不同后端配置从源码重编定义包 | 导入时保留定义方分支，重编时重新裁剪。此项只验证语义导入 |
| B 与 C 依赖同一路径下无法统一的两个构建 | 报告冲突的两条依赖路径，反向加载时仍失败 |
| 延期的混合执行验收。将共享静态字段写为非初值，再加载提供兼容副本的另一后端模块 | 按 [`ffi-shared-definition`](../../semantic/09-layout-and-ffi.md#ffi-shared-definition) 验证现值保留、地址及同类型入口判等 |
| 读者已固定旧代但未打开目标文件。在新目标落盘后、切换清单前分别注入失败，再成功发布 | 失败后旧代可读。成功后旧读者继续读取旧代，新读者只取得新代，最后一个旧读者退出前不回收 |
| 删除 A 的源码，在 B 中触发 A 模板活跃分支内的语义错误 | 依据 `SourceFileLineTable` 正确报告两个文件各自的行列，不把 A 的位置标在 B 的源码上 |
| 登记钩子并产生告警后，读取下一次调用所需的候选记录时才发现损坏 | 不能改选其他候选。源码重试成功后仅登记一次钩子，告警不重复 |
| A 同一属性经 B 转发再由 C 直读，另有相同参数的第二槽。清空会话再试，随后移除 A | 每会话同槽只恢复一次，不同槽不合并。缺原包报告依赖错误 |
| 分别让 `DropFlagId` 越界、二元操作数类型错误、聚合常量按值自引用，再换成合法递归指针 | 前三者返回 `INK-M0002`，最后一项正常。无一进入 ICE 路径 |
| 两个 `defer` 的常规返回、仅激活第一项即退出、循环重入。再测常量下标 0 与 4294967296 | 比较直接与反序列化执行日志。动作编号不变，64 位索引不合并 |
| 同一模板实例化三种转发模式并跨包读取。外部 ABI 函数有定义，分别走运行期、编译期及未执行分支 | 参数签名和清理与源码一致。只有实际编译期调用触发禁止调用诊断 |
| 同包模块 A、B 对同名原生符号导入不同签名，再改为等价签名并增加不透明类型 | 前者在程序链接时报错，后者通过，无不透明类型外部查找 |
| 保持文件内容不变，收紧权限、降低预算、注入不可摘要回调或去掉 `Dependencies`。另只改优化级别 | 前四项不复用旧语义结果。最后一项可复用语义并重做发射 |
| 先命中子模块再生成同名声明，反向新增目录。为已淘汰候选补上依赖成员后再删除 | 每步的增量选择、诊断和调度边与全量重建一致 |
| 兄弟包各自指定一个全局分配器，再改为经相同依赖引用同一个 | 前者在全程序校验时拒绝，后者按声明身份去重 |
