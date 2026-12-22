# `.inkmeta` 二进制容器格式

- **源码路径**：`src/include/ink/inkmeta/`（`meta_format.h`、`container_writer.h`、`container_reader.h`）、`src/lib/inkmeta/`
- **逻辑记录模式**：见 [`schema.md`](schema.md#arch-inkmeta-container)

---

### arch-inkmeta-format

**分区目录、记录索引、二进制编码与读写器接口** `[DONE]`

每个包产出一个 `.inkmeta` 二进制文件，按[分区用途](schema.md#arch-inkmeta-container)组织。定长表和引用使用小端序，不受宿主和目标平台影响。文件头、分区目录和分区内索引定位变长记录，正文按[正文编码](#arch-inkmeta-wire)处理。

## 物理文件布局与定长表结构

```text
┌──────────────────────────────────────────────────────────┐ 0
│ FileHeader (64 字节定长)                                 │
├──────────────────────────────────────────────────────────┤ Section[0].Offset
│ 分区 0: 记录正文区 [0, IndexOffset - Offset)             │
│         记录索引表 RecordEntry[RecordCount] (16B × N)   │
├──────────────────────────────────────────────────────────┤ Section[1].Offset
│ 分区 1 ... 分区 K-1                                      │
├──────────────────────────────────────────────────────────┤ DirectoryOffset
│ 分区目录表 SectionEntry[SectionCount] (32B × K)          │
└──────────────────────────────────────────────────────────┘ FileSize
```

| 结构 | 字节大小 | 字段与固定布局（小端） |
| --- | --- | --- |
| `FileHeader` | 64 B（v1，`HeaderSize >= 64`） | `Magic[8] = "INKMETA\0"`、`FormatMajor: u16 = 1`、`FormatMinor: u16`（[写出版本](#容器读写核心类)）、`HeaderSize: u16 = 64`、`SectionCount: u16`、`RequiredFeatures: u64`、`OptionalFeatures: u64`、`FileSize: u64`、`DirectoryOffset: u64`、`PayloadHash64: u64`（对置零 `PayloadHash64` 后的完整 `[0, HeaderSize)` 文件头与 `[HeaderSize, FileSize)` 正文区间计算 `SHA-256` 摘要，取前 8 字节按小端解释为 64 位完整性校验值）、`Reserved: u64 = 0` |
| `SectionEntry` | 32 B | `Kind: u16`（`MetaSectionKind`）、`Flags: u16`（Bit 0 为 `Required`）、`RecordCount: u32`、`Offset: u64`（相对文件起点）、`Size: u64`（含正文与本区索引表）、`IndexOffset: u64`（相对文件起点） |
| `RecordEntry` | 16 B | `RecordKind: u16`（`MetaRecordKind`）、`RecordFlags: u16`、`Size: u32`（记录正文字节数）、`OffsetInSection: u64`（相对所属分区 `Offset` 的字节偏移） |
| `LocalRef` | 6 B（落盘）/ 8 B（内存） | `SectionKind: u16`（与 `MetaSectionKind` 同宽）+ `RecordIndex: u32`。`SectionKind == 0 && RecordIndex == 0` 专用于空引用 `LocalRef::null()`，与任意有效分区的第 `0` 号记录严格区分；`SectionKind == 0 && RecordIndex != 0` 属畸形引用，解码器必须立即拒绝 |

目录和索引分别由连续的 `SectionEntry` 和 `RecordEntry` 项组成。分区的物理顺序不表示声明顺序。`LocalRef` 可以跨区引用，同一条字符串、类型或片段记录可由多处共享。

## 14 个标准分区编号（`MetaSectionKind`）

| 编号 | 枚举项 | 必需性 | 允许的 `MetaRecordKind` |
| --- | --- | --- | --- |
| `1` | `Manifest` | `Required` | `PackageManifest`、`DependentPackage`、`CompanionArtifact`、`WellKnownItemsRecord` |
| `2` | `Modules` | `Required` | `ModuleHeader`、`ModuleImportEdge`、`LexicalScope` |
| `3` | `Names` | `Required` | `Utf8String`、`RawByteBlob`、`NameBucket`、`ModuleExtensionIndex`、[`ChunkedByteBlob`](schema.md#arch-inkmeta-blobs) |
| `4` | `Decls` | `Required` | `DeclHeader`、`FunctionDetail`、`SignatureDetail`、`ParamDetail`、`VarDetail`、`ExtendDetail`、`TypeAliasDetail`、`EnumVariantDetail` |
| `5` | `Types` | `Required` | `CanonicalType`、`NominalTypeDetail`、`InstanceTypeRef`、`ClosureCaptureDetail`、`CanonicalFuncSig` |
| `6` | `Layouts` | `Required` | `ConcreteTypeLayout`、`ClassVTable`、`StaticInterfaceTable`、`InterfaceIndex` |
| `7` | `Symbols` | `Required` | `RuntimeSymbol`、`OdrVerificationDigest`、`StartupInitHook`、`ModuleDynamicGlobalInit`、`CompactSymbol`、`InstanceStartup`、`StaticExitRegistration`、`GeneratedLinkSymbol` |
| `8` | `Templates` | `Required` | `TemplateHeaderRecord`、`TemplateShape`、`Phase1BindingTable`、`PendingExpansion` |
| `9` | `Bodies` | `Required` | `TemplateAstBody`、`CheckedHirEvalBody`、`StandaloneSyntaxExpr` |
| `10` | `Fragments` | `Required` | `QuoteTemplate`、`ConstructedCodeFragment`、`FragmentSubstitution` |
| `11` | `Origins` | `Required` | `SourceFileLineTable`、`TokenOrigin`、`HygieneContext` |
| `12` | `Attributes` | `Required` | `AttributeDefRecord`、`AppliedAttrRecord`、`DecoratorDefRecord` |
| `13` | `Values` | `Required` | `ConstScalarOrString`、`ConstAggregateOrUnion`、`ConstMetaHandle`、`ConstSymbolicPtrOrSlice`、`ComptimeReadonlySlot`、`AttrRecordSlot`、[`StageViewRecord`](schema.md#arch-inkmeta-stage-view) |
| `14` | `Dependencies` | `Optional` | `ItemContentVersion`、`QueryResultDepRecord`、`ExternalFileDepRecord`、`ArtifactSymbolDepRecord`、`BuildInputs` |

### arch-inkmeta-wire

**v1 记录正文编码** `[DONE]`

[记录表](schema.md#arch-inkmeta-container)、[函数体](schema.md#arch-inkmeta-bodies)、[模板](schema.md#arch-inkmeta-template)、[片段与起源](schema.md#arch-inkmeta-fragments)、[阶段视图](schema.md#arch-inkmeta-stage-view)、[常量](schema.md#arch-inkmeta-values)共同给出正文生成式。每个 `MetaRecordKind` 恰有一行同名定义，编号见[读写器枚举](#容器读写核心类)。其他行定义内嵌类型，不分配索引。索引已给出正文种类和字节数，正文不重复写这两项。

| 表达式 | 写法 |
| --- | --- |
| `N`、`U`、`I` | 依次为 u32、u64 的最短 ULEB128 和 i64 的最短 SLEB128（补码，无 ZigZag）。按 7 个低位一组先低后高，末字节最高位为 0。拒绝超宽、未终止、非最短编码和向较窄目的字段溢出的值 |
| `B`、`F8`、`F16`、`F64` | 布尔值仅允许单字节 `00` 或 `01`。`F` 后缀为固定位数，无符号小端 |
| `Id`、`H`、`X`、`S` | 前两项分别为原序 16 字节 UUID、32 字节 SHA-256 摘要。`X` 是 `N` 字节数及原始字节。`S` 在 `X` 基础上要求合法 UTF-8，不加终止符 |
| `E` | 枚举标签按 `S` 写所属定义中区分大小写的枚举项标识符，不带类型前缀。显式指明的固定编码优先。标志集合用 `[E]`，按标识符字节序递增，只写置位的单比特项。空集合不写 `None` |
| `@K`、`?@K` | [定长表](#物理文件布局与定长表结构)中的 `LocalRef`，指向种类 `K`，仅后者可写六字节空引用。`K` 为记录种类的集合时，实际分支由引用目标的索引决定 |
| `?T`、`[T]` | 除 `?@K`（含其别名）外，可选值写 `B`，为真才跟 `T`。序列写 `N` 项数，接各项 `T`。如 `[?T]` 保留空项。`?[T]` 区分缺失与空序列 |
| `{a:T b:U}`、`(T,U)` | 按列出顺序拼接字段或元组元素，无字段名、对齐和填充。省略等号的行等同于 `名称 = {…}`。若一行只有 `名称 = T`，直接展开 `T` |
| `A(T) \| B(U)` | 先写 `S` 分支名，再写唯一选中分支的载荷。`A()` 只写标签。未列出的分支、标签和保留值均拒绝。记录种类集合 `K = K1 / K2` 只用于限定引用，不另写标签 |

`Manifest` 区的第 0 项是全文件唯一 `PackageManifest`。所有序号从 0 开始，跨包序号见 [`EntityRef`](schema.md#arch-inkmeta-identity)。任何不适用的可选字段写空，适用且必需的字段不得写空。`[]` 默认保持业务顺序，无序键值对按完整规范键的无符号字节序排列，拒绝重复键。`Utf8String` 与 `RawByteBlob` 自身已经含长度，无额外的向量长度。

**节点载荷生成。** [扁平语法树和 HIR](schema.md#arch-inkmeta-bodies)中的 `Node` 使用下面的确定性映射。不得按 C++ 枚举整数、对象布局或编译器反射遍历顺序落盘。

1. `Node = (S, @TokenOrigin, [Field])`，`Field = (S, Atom)`。首项是格式定义的稳定节点名，如 `IntegerLiteralExpr`、`HirCallExpr`。每种节点及内嵌记录只有一份字段表，逐项给出稳定编码名、`Atom` 标签、成员访问或专用投影及其逆映射。写入、读取和结构校验由同表生成。以 [AST 注册表](../frontend/parser.md#arch-frontend-parser)、[独立属性根](schema.md#arch-inkmeta-attr-root)、[HIR 表达式](../hir/nodes.md#arch-hir-exprs)与[语句](../hir/nodes.md#arch-hir-stmts)核对覆盖范围。
   - 建表时须把基类和本类每个非静态成员归入节点头、持久字段、专用投影或仅会话使用，未分类或重复归属时报生成错误。种类、主位置与起源链已在节点头表示。内嵌记录保留自身种类与位置。已有持久字段沿用原编码名（原同名项沿用 `声明类名.字段名`），包括默认值与空项。仅会话使用的缓存、索引和可重算结果不得参与编码。内部重命名只改访问映射。
   - 持久字段按编码名的 UTF-8 字节序升序各写一次。拒绝乱序、额外、缺失、重复的字段及标签不符的值。涉及语义的持久字段变化遵循下文版本规则。
2. `Atom` 的标签为固定 `F8`。`00` 空，`01 B` 布尔，`02 U` 无符号整数或字符码点，`03 I` 有符号整数，`04 E` 枚举，`05 @Utf8String` 名称，[`06 Blob`](schema.md#arch-inkmeta-blobs) 字面量字节、原始拼写或解码后的字节串，`07 @TokenOrigin` 附加源码位置，`08 N` 同一正文中的节点序号，`09 EntityRef` 声明，`0A @CanonicalType` 类型，`0B @InstanceTypeRef` 实例，`0C @Value` 常量，`0D @QuoteTemplate` 引号模板，`0E FragmentRef` 已构造片段，`0F @HygieneContext` 卫生上下文，`10 [Atom]` 序列，`11 [Field]` 内嵌记录，`12 (Id,@FragmentSubstitution)` 插值，`13 @SourceFileLineTable` 文件。[链接比较载荷](schema.md#arch-inkmeta-link)专用的 `14` 标签不用于普通正文。`Atom` 的类型由所属字段固定，不能用另一个标签表达相同内容。
3. 先将语义对象及其 ID 投影到上述专用引用，再处理普通成员。位置由原文件、半开范围和起源链合成 `TokenOrigin`。按 [HIR 位置来源](../hir/nodes.md#arch-hir-origin)把 `Source`、`Span` 和 `Origin` 合写一次，主位置进节点头，内嵌槽和清理动作等位置以原位置字段名写 `07`。读回时恢复三者，不得由偏移或函数所属文件猜测起源。`core::Name` 按名称处理。源码数值按原始拼写，定型常量按 `Value`。槽、作用域、跳转及标志的函数局部编号用 `02`，无效哨兵、空指针和缺失可选值用 `00`。非空可选值和指向非节点的内嵌语法结构按目标值编码，`span` 按序列编码。节点指针按 `08`，语法节点的子引用和 HIR 表达式、语句引用共享各自正文的节点序号空间。[声明引入位置](../frontend/parser.md#arch-frontend-decl-origin)与 `WhereItem` 的 `...` 所带的源文件、范围和裁剪前序号分别合并为 `IntroducerOrigin`、`PackExpansionOrigin` 字段，值为 `07 @TokenOrigin`，无对应 Token 时用 `00`。`QuoteToken` 及预解析占位符的插值与动态名用[替换归属映射](schema.md#arch-inkmeta-quote-owner)。未映射的会话句柄、活动帧、未冻结的编译期变量引用均不能发布。
4. 根及清理树中的独立子树按[函数体表](schema.md#arch-inkmeta-bodies)的顺序遍历，在节点内按字段和序列顺序深度优先遍历，后序编号。每个节点在首次遍历完全部子项时分配编号，后续共用该编号。拒绝子节点环。查找后续节点所需的类型、声明或常量一律经独立记录引用。解码先核对种类、字段及索引，再按[结构校验](schema.md#arch-inkmeta-validate)恢复。

**版本与尾部。** v1.0 写入的特性位均为 0。v1 的 `RecordFlags` 为 0，`SectionEntry.Flags` 仅使用已定义位。每条已知记录必须精确消费至 `RecordEntry.Size`。v1 的兼容扩展放在新增的可选分区，或经头部长度跳过的可选头字段，不能在既有正文尾部直接追加数据。若增加必需字段、变体、引用目标种类或改变既有编码，须在使用前分配并置位新的 `RequiredFeatures` 位，同时登记读写规则。无法与既有编码共存时升级主版本。`OptionalFeatures` 不改变已有分区的可读性。未知必需特性、未知的标准记录或非零保留字段一律拒绝。次版本的接受条件见[目录检查](#校验顺序)。

**必需特性**。位号从低位 0 起算。发布时写 `RequiredFeatures = CurrentSemanticFeatures`，`OptionalFeatures = 0`。下表记录各位引入的格式变化，较新映射覆盖早期对应部分。[目录检查](#校验顺序)可独立运行。所有语义读取路径共用[语义包准入检查](schema.md#arch-inkmeta-reuse)，通过后仅使用当前字段表，不按次版本或旧位组合逐条切换解码器。

| `RequiredFeatures` 位号 | 启用的映射 |
| --- | --- |
| 0 | [生命周期入口和标志](schema.md#arch-inkmeta-container)、[赋值计划与返回操作](schema.md#arch-inkmeta-bodies)、`MemberwiseMoveAssign` 合成标记和 `IsMoveAssignable` 查询。`HirComptimeTypeQueryExpr.QueryingModuleIndex` 用 `05 @Utf8String` 写入查询模块规范路径，与 `Key.QueryingModule` 一致 |
| 1 | [`MemberAccessExpr`](../frontend/parser.md#arch-frontend-ast-gaps) 的 `AccessKind` 与 `OperatorSpan`，按[扁平语法树](schema.md#arch-inkmeta-bodies)编码 |
| 2 | v1.2 [逻辑记录](schema.md#arch-inkmeta-container)与节点投影，含布局强制对齐、全局初始化枚举和[模块动态初始化表](schema.md#arch-inkmeta-module-init)、[声明起源](../frontend/parser.md#arch-frontend-decl-origin)、[属性语法根](schema.md#arch-inkmeta-attr-root)、[逐项约束](schema.md#arch-inkmeta-template)、[片段与替换](schema.md#arch-inkmeta-quote-owner)、[分块字节存储](schema.md#arch-inkmeta-blobs)、[依赖映射](schema.md#arch-inkmeta-dep-mapping)、按语法正文定位的绑定及 v1.2 AST 和 HIR 新增或改变的节点字段 |
| 3 | [类型键](../../semantic/09-layout-and-ffi.md#ffi-type-key)、[声明键](schema.md#arch-inkmeta-identity)与[实例键](../sema/types.md#arch-sema-type-key)的第 2 版映射，[`CompactSymbol`](schema.md#arch-inkmeta-link)、v1.3 的常量来源标志及[定型函数体](schema.md#arch-inkmeta-bodies)中的新版 [`AssignmentMode` 与 `HirAssignStmt` 投影](../hir/nodes.md#arch-hir-stmts)。该投影移除联合体字段专用赋值模式、对应字段序号及延后下标检查标志 |
| 4 | 在前述映射上采用[现行版本的类型键](../../semantic/09-layout-and-ffi.md#ffi-type-key)、[声明键](schema.md#arch-inkmeta-identity)和[实例键](../sema/types.md#arch-sema-type-key)。移除 `VarDetail` 的常量来源标志。使用[跨包定义模块路径及实例产物缓存](schema.md#arch-inkmeta-template)、当时的声明内触发序号与[实例启动清单](schema.md#arch-inkmeta-module-init)、[同包告警](schema.md#arch-inkmeta-warnings)和[当前接口槽投影](schema.md#arch-inkmeta-container) |
| 5 | 采用稳定节点与字段表。[求值体](schema.md#arch-inkmeta-bodies)移除物理返回分类，[启动记录](schema.md#arch-inkmeta-module-init)移除泛型动态初始化守卫和触发信息，增加静态退出登记。[链接记录](schema.md#arch-inkmeta-link)增加生成符号契约。[名称探测](../sema/query.md#arch-sema-query-dependencies)增加 `ExportName`，按导出集合复验通配探测 |
| 6 | [聚合常量](schema.md#arch-inkmeta-values)的 `ConstAggregateOrUnion` 增加 `HiddenBoundOwnerType`，保留声明绑定的具体宿主类型 |
| 7 | 增加[语法根引用与定义点告警掩码](schema.md#arch-inkmeta-template)、[只读序列与函数入口变体](schema.md#arch-inkmeta-values)、[有序告警策略](schema.md#arch-inkmeta-warnings)和[产物键的调试等级](schema.md#arch-inkmeta-reuse)。[链接记录](schema.md#arch-inkmeta-link)采用闭包桩类型引用、完整函数键与目标物理契约 |
| 8 | [变量初始化](schema.md#arch-inkmeta-var-init)、[挂载原槽](schema.md#arch-inkmeta-attr-slot)、[片段原引用](schema.md#arch-inkmeta-quote-owner)、[阶段视图](schema.md#arch-inkmeta-stage-view)、[机器特性](schema.md#arch-inkmeta-machine-compat)、[目标辅助入口](schema.md#arch-inkmeta-link)、[函数体查询键](schema.md#arch-inkmeta-dep-mapping)、[物理契约](schema.md#arch-inkmeta-link)中的 64 位修饰参数字节数和聚合字节映射，以及 [HIR 位置来源](../hir/nodes.md#arch-hir-origin)和[元素初始化](../hir/nodes.md#arch-hir-element-init)的节点映射 |
| 9 | `PackageManifest` 增加 [Ink 调用 ABI 版本](schema.md#arch-inkmeta-call-abi)与[发行包有效特性表](schema.md#arch-inkmeta-feature-variant)，顺序见[清单字段](schema.md#arch-inkmeta-container)。[物理契约](schema.md#arch-inkmeta-link)使用新版聚合分类及角色标记 |

## 校验顺序

所有区间均为半开区间。读取或分配前检查偏移、长度和项数，确保加法、乘法与整数转换均不溢出。

1. **打开文件时检查目录。** 核对魔数、`HeaderSize >= 64`（且 `HeaderSize <= FileSize`）、`FormatMajor == SupportedMajor`（当前固定为 `1`）、全部必需特性受支持（`(RequiredFeatures & ~SupportedFeatures) == 0`；**兼容任意 `FormatMinor`**，向后兼容扩展统一由 `RequiredFeatures`、`HeaderSize` 与可选分区门控，绝不因 `FormatMinor` 高于当前值直接拒载）、`PayloadHash64`（覆盖置零校验位后的 `[0, HeaderSize)` 与 `[HeaderSize, FileSize)`），并确认 `FileSize` 等于实际文件长度。从 `DirectoryOffset` 开始的 `SectionCount` 项构成目录。文件头 `[0, HeaderSize)`、目录及**全部**分区（含编号 `>= 15` 的未知可选分区，须在 `validateDirectory()` 期间记入局部区间集合与种类集合参与越界、重叠与重复种类核验）均须在文件内且互不重叠。拒绝重复的分区种类及缺少必需分区的文件。遇到未知分区时，若标为 `Required` 则加载失败，否则校验完边界后可跳过其内容。可跳过的分区不能是必需记录的唯一来源。成功后 `sections()` 按文件目录顺序提供所有已核验条目（含未知可选种类的原始编号），与 `header()` 共用读取器的生命周期。
2. **首次使用分区时检查整张索引。** 核对 `Offset <= IndexOffset` 且从 `IndexOffset` 开始的 `RecordCount` 项索引表全部落在该区的 `[Offset, Offset + Size)` 范围内。逐项核对 `RecordKind` 是否适用于本区和已启用的特性，并检查所有记录的数据范围 `[OffsetInSection, OffsetInSection + Size)` 均严格落在 `[0, IndexOffset - Offset)` 内、互不重叠且不覆盖索引。此步无需读取记录正文。`validateAllSectionIndices()` 对目录中每个已知分区执行此步，包括零记录的分区。
3. **按引用解码记录。** 按[正文编码](#arch-inkmeta-wire)检查字段。对非空 `LocalRef`，确认目标分区存在且可读、序号满足 `0 ≤ RecordIndex < RecordCount`，再将索引中的 `RecordKind` 与引用字段的允许种类比对。即使命中解码缓存也要检查种类。解码不得越过本条记录的边界。核对[外部引用](schema.md#arch-inkmeta-identity)，通过[结构校验](schema.md#arch-inkmeta-validate)后才可发布解码结果。

文件截断、读取失败或任一步校验失败时，停止本次读取，向[加载与失效流程](schema.md#arch-inkmeta-reuse)返回原因及已知的文件、分区和记录位置，不返回部分解码结果。

### arch-inkmeta-capacity

**发布容量检查**。`InkMetaSerializer` 生成写出计划时先选择[字节存储表示](schema.md#arch-inkmeta-blobs)，再用检查溢出的算术计算每个长度前缀、正文、索引与目录大小。逐项核对 `N`、`RecordEntry.Size`、`RecordCount`、依赖序号和文件偏移的编码宽度及宿主容器容量，在收窄、分配或写入前完成。写入器预留和填充时再次核对输入。不可表示时通过 [`CapacityExceeded`](#arch-inkmeta-diagnostics) 向上传递，停止[本代发布](schema.md#arch-inkmeta-publication)，不得截断、改变源程序求值结果或按输入包损坏重试。读取方对伪造的长度、超界引用仍按相应容器或载荷错误处理。

## 容器读写核心类

```cpp
namespace ink::inkmeta
{
    enum class MetaSectionKind : std::uint16_t
    {
        None = 0,
        Manifest = 1,
        Modules = 2,
        Names = 3,
        Decls = 4,
        Types = 5,
        Layouts = 6,
        Symbols = 7,
        Templates = 8,
        Bodies = 9,
        Fragments = 10,
        Origins = 11,
        Attributes = 12,
        Values = 13,
        Dependencies = 14,
    };

    enum class MetaRecordKind : std::uint16_t
    {
        Invalid = 0,
        PackageManifest = 1,
        DependentPackage = 2,
        CompanionArtifact = 3,
        WellKnownItemsRecord = 4,
        ModuleHeader = 10,
        ModuleImportEdge = 11,
        LexicalScope = 12,
        Utf8String = 20,
        RawByteBlob = 21,
        NameBucket = 22,
        ModuleExtensionIndex = 23,
        ChunkedByteBlob = 24,
        DeclHeader = 30,
        FunctionDetail = 31,
        SignatureDetail = 32,
        ParamDetail = 33,
        VarDetail = 34,
        ExtendDetail = 35,
        TypeAliasDetail = 36,
        EnumVariantDetail = 37,
        CanonicalType = 40,
        NominalTypeDetail = 41,
        InstanceTypeRef = 42,
        ClosureCaptureDetail = 43,
        CanonicalFuncSig = 44,
        ConcreteTypeLayout = 50,
        ClassVTable = 51,
        StaticInterfaceTable = 52,
        InterfaceIndex = 53,
        RuntimeSymbol = 60,
        OdrVerificationDigest = 61,
        StartupInitHook = 62,
        ModuleDynamicGlobalInit = 63,
        CompactSymbol = 64,
        InstanceStartup = 65,
        StaticExitRegistration = 66,
        GeneratedLinkSymbol = 67,
        TemplateHeaderRecord = 70,
        TemplateShape = 71,
        Phase1BindingTable = 72,
        PendingExpansion = 73,
        TemplateAstBody = 80,
        CheckedHirEvalBody = 81,
        StandaloneSyntaxExpr = 82,
        QuoteTemplate = 90,
        ConstructedCodeFragment = 91,
        FragmentSubstitution = 92,
        SourceFileLineTable = 100,
        TokenOrigin = 101,
        HygieneContext = 102,
        AttributeDefRecord = 110,
        AppliedAttrRecord = 111,
        DecoratorDefRecord = 112,
        ConstScalarOrString = 120,
        ConstAggregateOrUnion = 121,
        ConstMetaHandle = 122,
        ConstSymbolicPtrOrSlice = 123,
        ComptimeReadonlySlot = 124,
        AttrRecordSlot = 125,
        StageViewRecord = 126,
        ItemContentVersion = 130,
        QueryResultDepRecord = 131,
        ExternalFileDepRecord = 132,
        ArtifactSymbolDepRecord = 133,
        BuildInputs = 134,
    };

    inline constexpr std::uint64_t CurrentSemanticFeatures = 0x3FF;
    inline constexpr std::uint64_t SupportedFeatures = CurrentSemanticFeatures;

    struct FileHeader
    {
            std::array<char, 8> Magic = {'I', 'N', 'K', 'M', 'E', 'T', 'A', '\0'};
            std::uint16_t FormatMajor = 1;
            std::uint16_t FormatMinor = 9;
            std::uint16_t HeaderSize = 64;
            std::uint16_t SectionCount = 0;
            std::uint64_t RequiredFeatures = CurrentSemanticFeatures;
            std::uint64_t OptionalFeatures = 0;
            std::uint64_t FileSize = 0;
            std::uint64_t DirectoryOffset = 0;
            std::uint64_t PayloadHash64 = 0;
            std::uint64_t Reserved = 0;
    };

    struct SectionEntry
    {
            MetaSectionKind Kind = MetaSectionKind::None;
            std::uint16_t Flags = 0;
            std::uint32_t RecordCount = 0;
            std::uint64_t Offset = 0;
            std::uint64_t Size = 0;
            std::uint64_t IndexOffset = 0;
    };

    struct RecordEntry
    {
            MetaRecordKind RecordKind = MetaRecordKind::Invalid;
            std::uint16_t RecordFlags = 0;
            std::uint32_t Size = 0;
            std::uint64_t OffsetInSection = 0;
    };

    struct LocalRef
    {
            MetaSectionKind SectionKind = MetaSectionKind::None;
            std::uint32_t RecordIndex = 0;

            constexpr bool operator==(const LocalRef&) const noexcept = default;

            static constexpr LocalRef null() noexcept
            {
                return {MetaSectionKind::None, 0};
            }

            constexpr bool isNull() const noexcept
            {
                return SectionKind == MetaSectionKind::None && RecordIndex == 0;
            }

            // 非空且目标分区落在已定义标准分区 [Manifest(1), Dependencies(14)] 内，可安全索引 15 槽分区表。
            constexpr bool isValid() const noexcept
            {
                const auto RawKind = static_cast<std::uint16_t>(SectionKind);
                return RawKind >= static_cast<std::uint16_t>(MetaSectionKind::Manifest) && RawKind <= static_cast<std::uint16_t>(MetaSectionKind::Dependencies);
            }

            // 合法空引用或指向标准分区的非空引用；拒绝 {None, non-zero} 与越界分区编号。
            constexpr bool isWellFormed() const noexcept
            {
                return isNull() || isValid();
            }
    };

    enum class MetaErrorKind : std::uint8_t
    {
        ContainerCorrupted,     // 对应 INK-M0001
        InvalidRecordPayload,   // 对应 INK-M0002
        IncompatibleDependency, // 对应 INK-M0003
        CapacityExceeded,       // 对应 INK-M0004，仅发布时使用
    };

    struct MetaError
    {
            MetaErrorKind Kind = MetaErrorKind::ContainerCorrupted;
            std::string Message;
            std::string ArtifactPath;
            MetaSectionKind Section = MetaSectionKind::None;
            std::uint32_t RecordIndex = 0xFFFF'FFFFU;
            std::uint64_t ByteOffset = 0;
    };

    class RecordPayloadWriter final
    {
        public:
            RecordPayloadWriter() = default;

            void writeU8(std::uint8_t Value);
            void writeU16LE(std::uint16_t Value);
            void writeU32LE(std::uint32_t Value);
            void writeU64LE(std::uint64_t Value);
            void writeULEB128(std::uint64_t Value);
            void writeSLEB128(std::int64_t Value);
            void writeLocalRef(LocalRef Ref);
            void writeBytes(std::span<const std::uint8_t> Data);

            std::span<const std::uint8_t> bytes() const noexcept;
            void clear() noexcept;

        private:
            std::vector<std::uint8_t> Buffer;
    };

    class RecordPayloadReader final
    {
        public:
            explicit RecordPayloadReader(std::span<const std::uint8_t> Slice) noexcept;

            bool readU8(std::uint8_t& OutValue) noexcept;
            bool readU16LE(std::uint16_t& OutValue) noexcept;
            bool readU32LE(std::uint32_t& OutValue) noexcept;
            bool readU64LE(std::uint64_t& OutValue) noexcept;
            bool readULEB128(std::uint64_t& OutValue) noexcept;
            bool readSLEB128(std::int64_t& OutValue) noexcept;
            bool readLocalRef(LocalRef& OutRef) noexcept;
            bool readBytes(std::size_t Count, std::span<const std::uint8_t>& OutSlice) noexcept;
            bool atEnd() const noexcept;

        private:
            std::span<const std::uint8_t> Data;
            std::size_t Cursor = 0;
    };

    class InkMetaContainerWriter final
    {
        public:
            // 显式初始化各区必需标志：1–13 区 Required = true，Dependencies（14 区）Required = false。
            InkMetaContainerWriter();

            std::expected<LocalRef, MetaError> reserveRecordSlot(MetaSectionKind Section, MetaRecordKind Kind);
            std::expected<void, MetaError> fillReservedRecord(LocalRef Slot, MetaRecordKind Kind, std::span<const std::uint8_t> Payload);
            std::expected<LocalRef, MetaError> appendRecord(MetaSectionKind Section, MetaRecordKind Kind, std::span<const std::uint8_t> Payload);

            // 检查全部预留槽位均恰填充一次，成功后冻结完整容器，不再接受修改。
            std::expected<std::shared_ptr<const std::vector<std::uint8_t>>, MetaError> seal(std::uint64_t RequiredFeatures, std::uint64_t OptionalFeatures);

            // 只写已冻结的同一份字节，写入同目录唯一临时文件、落盘并原子替换目标路径。
            // 跨平台实现约束：所有 std::filesystem 调用必须使用不抛异常的 std::error_code 重载（遵守无异常规范）；
            // Windows 上通过 MoveFileExW(MOVEFILE_REPLACE_EXISTING) 替换，且配套读端 openFile 必须以 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE 打开旧文件，避免并发读者导致 ERROR_SHARING_VIOLATION。
            std::expected<void, MetaError> writeAtomicallyToFile(std::string_view FinalPath) const;

        private:
            struct SectionBuffer
            {
                    bool Required = true;
                    std::vector<std::uint8_t> PayloadBytes;
                    std::vector<RecordEntry> Records;
                    std::vector<std::uint8_t> FilledFlags;
            };

            std::array<SectionBuffer, 15> Sections{};
            std::shared_ptr<const std::vector<std::uint8_t>> SealedBytes;
    };

    class InkMetaContainerReader final
    {
        public:
            // Windows 平台必须通过 CreateFileW 指定 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE 读入字节缓冲，保证并发原子替换旧 .inkmeta 不触发共享冲突。
            static std::expected<std::unique_ptr<InkMetaContainerReader>, MetaError> openFile(std::string_view FilePath);
            static std::expected<std::unique_ptr<InkMetaContainerReader>, MetaError> openMemory(std::shared_ptr<const std::vector<std::uint8_t>> Buffer);

            const FileHeader& header() const noexcept; // 成功打开后只读，生命周期与读取器相同
            std::span<const SectionEntry> sections() const noexcept;
            std::expected<void, MetaError> validateAllSectionIndices() const;
            std::uint64_t payloadHash64() const noexcept; // 返回 header().PayloadHash64
            bool hasSection(MetaSectionKind Section) const noexcept;
            std::uint32_t recordCount(MetaSectionKind Section) const noexcept;
            // 查询索引记录种类，供解码缓存命中路径同样执行 RecordKind 严格核对。
            std::expected<MetaRecordKind, MetaError> recordKind(LocalRef Ref) const;
            std::expected<RecordPayloadReader, MetaError> readRecord(LocalRef Ref, MetaRecordKind ExpectedKind) const;

        private:
            std::optional<MetaError> validateDirectory();
            std::optional<MetaError> ensureSectionIndexValidated(MetaSectionKind Section) const;

            std::shared_ptr<const std::vector<std::uint8_t>> Storage;
            FileHeader Header;
            std::array<bool, 15> SectionPresent{};
            mutable std::mutex ValidationMutex;
            mutable std::array<bool, 15> SectionValidated{};
            std::array<SectionEntry, 15> Directory{};
            std::vector<SectionEntry> AllDirectoryEntries;
    };
} // namespace ink::inkmeta
```

`openFile` 与 `openMemory` 只有在目录验证通过后才交付读取器，`header()` 返回实际解码并验证的头。`validateAllSectionIndices`、`recordKind` 和 `readRecord` 通过 `ensureSectionIndexValidated` 在同一互斥锁下读写成功标志，失败时不置位。正文、头与目录保持只读，记录游标属于各次调用。

## 建议的格式验收场景

**v1.0 历史容器向量**。下列样例只验证头、目录、索引和原始记录字节，不进入当前语义视图。物理分区按编号升序紧排在 64 字节头之后，每区正文紧接本区索引，最后接目录。使用 1 至 13 区，各区标为必需。空区大小和记录数均为零。除表中记录外无其他记录。记 `r(k,i)` 为分区 k 的第 i 条记录引用，`-` 表示空可选值。按下列历史元组顺序写入，`FormatMinor`、特性位和保留字段均置零。`LexicalScope` 的第二项是旧版模块头引用 `r(2,0)`。不要用[现行记录表](schema.md#arch-inkmeta-container)的 `OwnerModulePathStr` 替换，否则下列校验值会改变。

```text
r(1,0) PackageManifest      (r(3,0),"1.0.0",00..0F,"1","1",1,1,Normal,X86_64,Linux,AOT,"gnu",[],64,32,true,16,LittleEndian,-,r(3,1),[r(2,0)],[],[],-,-)
r(2,0) ModuleHeader         (r(3,0),true,true,r(2,1),[],[],[],r(3,2),[],-,[])
r(2,1) LexicalScope         (-,r(2,0),ModuleRoot,-,false,false,false,false,false,false,-,0,0,[],[],[],[])
r(3,0) Utf8String           "m"
r(3,1) Utf8String           "."
r(3,2) ModuleExtensionIndex (r(2,0),[])
```

| 输入 | 目录偏移 / 文件字节数 | 文件偏移 48 起的八字节 | 结果 |
| --- | --- | --- | --- |
| 上述容器 | 347 / 763 | `5F 74 E1 A7 99 07 04 4C` | 能取回六条原始记录的字节区间 |
| 追加 15 区，仅含一个 `00` 字节，索引为空且位于区尾，标为可选 | 348 / 796 | `4C 43 EB 57 F9 16 3E 35` | 跳过新增区 |
| 同一 15 区标为必需 | 348 / 796 | `BB 70 E5 F9 8A 49 09 29` | 未支持时拒绝 |
| 原容器仅置 `RequiredFeatures` 位 0 | 347 / 763 | `BE D2 71 3D 9E B4 C4 9F` | v1.0 读取器拒绝 |

对同一容器将 `FormatMinor` 改为 `1`，分别令 `RequiredFeatures` 为 `0x03` 和 `0x07`。每次重算 `PayloadHash64` 后核验目录。v1.1 读取器接受前者，因不支持位 2 拒绝后者。

v1.2 读取器在 `FormatMinor = 2` 下分别测试 `RequiredFeatures` 为 `0x03`、`0x05`、`0x06`、`0x07`、`0x0F` 的单独目录样本，重算校验值。前四者可打开并读回原始特性位，末项含未知必需位，拒绝打开。

v1.3 读取器在 `FormatMinor = 3` 下分别测试 `RequiredFeatures` 为 `0x07`、`0x0F`、`0x1F` 的目录样本，重算校验值。前两项可打开，末项含未知必需位，拒绝打开。另用完整语义包分别清除任一必需位，确认在访问受影响载荷前停止语义恢复。缺位 3 的包不得按新版读取赋值节点。位 3 已置却混入旧版赋值枚举或字段时，按[正文校验](schema.md#arch-inkmeta-validate)拒绝。完整包通过 `const PackageMetadataStore&` 查询同一记录的类型和内容两次，覆盖首次索引检查与缓存命中。

v1.4 读取器对 `RequiredFeatures` 为 `0x0F`、`0x1F`、`0x3F` 的目录样本只接受前两项。v1.5 读取器接受上述三个目录，拒绝含未知位的 `0x7F`。v1.6 读取器可打开以上四种目录，拒绝含未知位的 `0xFF`。对 v1.6 的完整语义包，只有 `0x7F` 通过该版的特性检查。

v1.7 读取器可打开上述目录以及 `0xFF`，拒绝含未知位的 `0x1FF`。v1.8 读取器再接受 `0x1FF`，拒绝 `0x3FF`。v1.9 读取器再接受 `0x3FF`，拒绝 `0x7FF`。仅 `0x3FF` 通过当前[语义视图的特性检查](schema.md#arch-inkmeta-reuse)。只改历史向量的次版本和特性位不能生成合法语义包。

**当前完整语义包正例**。用[包编译驱动](../codegen/driver.md#arch-codegen-driver)构建包 `m`，根模块 `mod.ink` 含 `public func id(x: i32) -> i32 { return x; }`，固定有效目标和完整标准库依赖。按[发布协议](schema.md#arch-inkmeta-publication)写出当前版本的清单及配套产物，再在新注册表中加载同代依赖和 `m`，执行 `wireAndVerifyAllDependencies`。根作用域 `OwnerModulePathStr` 须解析为字符串 `m`。移开 `m` 源码后，从消费包查询 `id`、读取签名并在编译期调用 `id(7)`，结果为 `7`。[链接核验](schema.md#arch-inkmeta-link)应通过。

在完整包上逐一清除必需位并重算校验值，语义视图在读取相应记录之前拒绝。保留全部必需位但混入旧版变量标志、旧触发序号、旧返回分类位、旧聚合常量、旧语法根、旧函数入口编码或错误键前缀时，读取受影响记录应失败。只更改内存字段名或新增会话缓存时，核验同一节点编码逐字节不变。

**变体向量**。按[生成式](#arch-inkmeta-wire)遍历每个联合分支，标签取该分支名的 UTF-8 字节和前置长度。独立正文测试中，引用统一选目标分区第 0 条，必需序列取一项，可空序列另测零项，可选值分别试缺失与存在，递归分支在下一层选非递归叶子。逐项双向核对编码和解码，再分别追加一个 `00`、截掉一字节以及替换为未知标签，三者均应拒绝。以下是无上下文的字节样例。

| 输入 | 期望字节 |
| --- | --- |
| `SingleType(r(5,0))` | `0A 53 69 6E 67 6C 65 54 79 70 65 05 00 00 00 00 00` |
| `SingleValue(r(5,0),r(13,0))` | `0B 53 69 6E 67 6C 65 56 61 6C 75 65 05 00 00 00 00 00 0D 00 00 00 00 00` |
| `ArgPack([])` | `07 41 72 67 50 61 63 6B 00` |
| `Atom` 的空、`false`、无符号 4294967296、有符号 −65 | `00`、`01 00`、`02 80 80 80 80 10`、`03 BF 7F` |
| `?Ty` 为空、`?H` 为空 | `00 00 00 00 00 00`、`00` |

**边界与损坏**

| 输入 | 预期结果 |
| --- | --- |
| 同一合法文件分别增加未知可选分区和未知必需分区，已有记录均不引用它 | 前者可跳过新增分区，后者在打开文件时失败 |
| 索引起点位于区内，但最后一项越过区尾，或两条记录的数据范围重叠 | 首次使用分区时失败，无需解码正文 |
| `SignatureRef` 误指同区已缓存的 `ParamDetail` 记录 | 即使序号有效，也因目标种类不符而失败 |

---

### arch-inkmeta-diagnostics

**元数据诊断域注册（`INK-M`）与整会话重建边界** `[DONE]`

磁盘 `.inkmeta` 容器损坏、悬空记录或依赖版本不兼容属于**外部输入错误**而非编译器内部错误（ICE）。本模块在 [`core::DiagnosticDomain`](../../../src/include/ink/core/diagnostic/diagnostic.h) 启用 `InkMeta = 0x06`（文本前缀 `"INK-M"`，编码 `Number = (0x06U << 24) | DecimalCode`，全部分类为 `DiagnosticClass::User`、`DiagnosticSeverity::Error` 与不可 SFINAE 抑制的 `HardError`；启用该域时同步补充 [`DiagnosticArgumentName::Path`](../sema/diagnostics.md#arch-sema-diagnostics) 并修正 `diagnostic.h` 中 `DiagnosticClass::InternalCompilerError` 注释里关于 `invalid artifacts` 的历史表述，使其与本节契约一致）。

读取失败经 `std::expected<..., MetaError>` 交给[依赖回退](../codegen/driver.md#arch-codegen-dependency-fallback)，无法重建时经 `core::DiagnosticEngine::report` 报告。发布容量错误直接返回调用方报告。两条路径都不调用 `reportICE`。

| 诊断码 | Hex 编号 | 枚举名（`DiagnosticKind`） | SFINAE | 格式模板与参数 | 触发场景 |
| --- | --- | --- | --- | --- | --- |
| `INK-M0001` | `0x06000001U` | `InkMetaContainerCorrupted` | `HardError` | `corrupted or unsupported '.inkmeta' container '{Path}': {Description}` | 文件截断、魔数/版本/必需特性不支持、`PayloadHash64` 校验失败或分区目录/索引越界重叠 |
| `INK-M0002` | `0x06000002U` | `InkMetaInvalidRecordPayload` | `HardError` | `invalid '.inkmeta' record payload in module '{ModuleName}': {Description}` | [正文解码](#arch-inkmeta-wire)、引用或[结构校验](schema.md#arch-inkmeta-validate)失败，含应发布却缺失的 `EvalBodyRef` |
| `INK-M0003` | `0x06000003U` | `InkMetaIncompatibleDependency` | `HardError` | `incompatible '.inkmeta' dependency for '{ModuleName}': {Description}` | 依赖包 `BuildUuid` 冲突、目标布局或版本不兼容、[发行包特性不匹配](schema.md#arch-inkmeta-feature-variant)、[链接目标能力不足](schema.md#arch-inkmeta-link)或无源码且无法重建 |
| `INK-M0004` | `0x06000004U` | `InkMetaCapacityExceeded` | `HardError` | `cannot publish '.inkmeta' file '{Path}': {Description}` | [发布容量检查](#arch-inkmeta-capacity)失败，说明不可表示的字段、所需大小与上限 |
