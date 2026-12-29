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
| `FileHeader` | 64 B（v1，`HeaderSize >= 64`） | `Magic[8] = "INKMETA\0"`、`FormatMajor: u16 = 1`、`FormatMinor: u16`（[发行次版本](#必需特性登记)）、`HeaderSize: u16 = 64`、`SectionCount: u16`、`RequiredFeatures: u64`、`OptionalFeatures: u64`、`FileSize: u64`、`DirectoryOffset: u64`、`PayloadHash64: u64`（对置零 `PayloadHash64` 后的完整 `[0, HeaderSize)` 文件头与 `[HeaderSize, FileSize)` 正文区间计算 `SHA-256` 摘要，取前 8 字节按小端解释为 64 位完整性校验值）、`Reserved: u64 = 0` |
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

上表是标准分区的唯一注册表。由每行的编号、名称、必需性与允许种类生成下文枚举、成员查询、写入器初始化及目录和索引校验。编号 0 保留给空引用。分区数组槽数为已登记最大编号加一，未登记的编号不占用有效项。构建时检查编号和名称无重复，逐项核对记录枚举与[逻辑记录](schema.md#arch-inkmeta-container)均有唯一分区。历史验收向量中的数字只描述该版本样本。

### arch-inkmeta-wire

**v1 记录正文编码** `[DONE]`

[记录表](schema.md#arch-inkmeta-container)、[函数体](schema.md#arch-inkmeta-bodies)、[模板](schema.md#arch-inkmeta-template)、[片段与起源](schema.md#arch-inkmeta-fragments)、[阶段视图](schema.md#arch-inkmeta-stage-view)、[常量](schema.md#arch-inkmeta-values)共同给出正文生成式。每个 `MetaRecordKind` 恰有一行同名定义，编号见[读写器枚举](#容器读写核心类)。其他行定义内嵌类型，不分配索引。索引已给出正文种类和字节数，正文不重复写这两项。

| 表达式 | 写法 |
| --- | --- |
| `N`、`U`、`I` | 依次为 u32、u64 的最短 ULEB128 和 i64 的最短 SLEB128（补码，无 ZigZag）。按 7 个低位一组先低后高，末字节最高位为 0。拒绝超宽、未终止、非最短编码和向较窄目的字段溢出的值 |
| `B`、`F8`、`F16`、`F64` | 布尔值仅允许单字节 `00` 或 `01`。`F` 后缀为固定位数，无符号小端 |
| `Id`、`H`、`X`、`S` | 前两项分别为原序 16 字节 UUID、32 字节 SHA-256 摘要。`X` 是 `N` 字节数及原始字节。`S` 在 `X` 基础上要求合法 UTF-8，不加终止符 |
| `E` | 枚举标签按[字段所属标签域](schema.md#arch-inkmeta-container)选择，按 `S` 写所属定义中区分大小写的枚举项标识符，不带类型前缀。显式指明的固定编码优先。标志集合用 `[E]`，按标识符字节序递增，只写置位的单比特项。空集合不写 `None` |
| `@K`、`?@K` | [定长表](#物理文件布局与定长表结构)中的 `LocalRef`，指向种类 `K`，仅后者可写六字节空引用。`K` 为记录种类的集合时，实际分支由引用目标的索引决定 |
| `(Id,@K)` | 原包限定引用。两项仍按元组拼接，`Id` 为原包构建 UUID，随后的 `LocalRef` 只在原包内解释。适用于[片段和替换](schema.md#arch-inkmeta-quote-owner)、[属性槽](schema.md#arch-inkmeta-attr-slot)和[只读槽](schema.md#arch-inkmeta-values)，含联合载荷中的同形字段。整体可选时写 `?T` 的存在位 |
| `?T`、`[T]` | 除 `?@K`（含其别名）外，可选值写 `B`，为真才跟 `T`。序列写 `N` 项数，接各项 `T`。如 `[?T]` 保留空项。`?[T]` 区分缺失与空序列 |
| `{a:T b:U}`、`(T,U)` | 按列出顺序拼接字段或元组元素，无字段名、对齐和填充。省略等号的行等同于 `名称 = {…}`。若一行只有 `名称 = T`，直接展开 `T` |
| `A(T) \| B(U)` | 先写 `S` 分支名，再写唯一选中分支的载荷。`A()` 只写标签。未列出的分支、标签和保留值均拒绝。记录种类集合 `K = K1 / K2` 只用于限定引用，不另写标签 |

`Manifest` 区的第 0 项是全文件唯一 `PackageManifest`。所有序号从 0 开始，跨包序号见 [`EntityRef`](schema.md#arch-inkmeta-identity)。任何不适用的可选字段写空，适用且必需的字段不得写空。`[]` 默认保持业务顺序，无序键值对按完整规范键的无符号字节序排列，拒绝重复键。`Utf8String` 与 `RawByteBlob` 自身已经含长度，无额外的向量长度。

**节点载荷生成。** [扁平语法树和 HIR](schema.md#arch-inkmeta-bodies)中的 `Node` 使用下面的确定性映射。不得按 C++ 枚举整数、对象布局或编译器反射遍历顺序落盘。

1. `Node = (S, @TokenOrigin, [Field])`，`Field = (S, Atom)`。首项是格式定义的稳定节点名，如 `IntegerLiteralExpr`、`HirCallExpr`。每种节点及内嵌记录只有一份字段表，逐项给出稳定编码名、`Atom` 标签、成员访问或专用投影及其逆映射。写入、读取和结构校验由同表生成。以 [AST 注册表](../frontend/parser.md#arch-frontend-parser)、[独立属性根](schema.md#arch-inkmeta-attr-root)、[HIR 表达式](../hir/nodes.md#arch-hir-exprs)与[语句](../hir/nodes.md#arch-hir-stmts)核对覆盖范围。
   - 建表时须把基类和本类每个非静态成员归入节点头、持久字段、专用投影或仅会话使用，未分类或重复归属时报生成错误。种类、主位置与起源链已在节点头表示。内嵌记录保留自身种类与位置。已有持久字段沿用原编码名（原同名项沿用 `声明类名.字段名`），包括默认值与空项。仅会话使用的缓存、索引和可重算结果不得参与编码。内部重命名只改访问映射。
   - 持久字段按编码名的 UTF-8 字节序升序各写一次。拒绝乱序、额外、缺失、重复的字段及标签不符的值。涉及语义的持久字段变化遵循下文版本规则。
   - 字段表的初始投影以所引节点声明为准。具体节点用无命名空间的类型名，逐层取直接成员名，继承重名时各加声明类名前缀。先应用下述专用投影，再让普通标量按声明类型、枚举按字段所属域、序列按元素类型、其他结构按同一规则递归映射。读回按同一行分派到具体类型、检查位宽并还原成员，合并字段调用其专用逆映射。仅会话项须有明确的重建或清空规则，不能因类型未知自动省略。建表后冻结编码名及各分支，扩展时逐字段比较上版清单。
2. `Atom` 的标签为固定 `F8`。`00` 空，`01 B` 布尔，`02 U` 无符号整数或字符码点，`03 I` 有符号整数，`04 E` 枚举，`05 @Utf8String` 名称，[`06 Blob`](schema.md#arch-inkmeta-blobs) 字面量字节、原始拼写或解码后的字节串，`07 @TokenOrigin` 附加源码位置，`08 N` 同一正文中的节点序号，`09 EntityRef` 声明，`0A @CanonicalType` 类型，`0B @InstanceTypeRef` 实例，`0C @Value` 常量，`0D @QuoteTemplate` 引号模板，`0E FragmentRef` 已构造片段，`0F @HygieneContext` 卫生上下文，`10 [Atom]` 序列，`11 [Field]` 内嵌记录，`12 (Id,@FragmentSubstitution)` 插值，`13 @SourceFileLineTable` 文件。`14 X` 专用于[物理契约及链接比较](schema.md#arch-inkmeta-link)，不用于普通正文。`Atom` 的类型由所属字段固定，不能用另一个标签表达相同内容。
3. 先将语义对象及其 ID 投影到上述专用引用，再处理普通成员。位置由原文件、半开范围和起源链合成 `TokenOrigin`。按 [HIR 位置来源](../hir/nodes.md#arch-hir-origin)把 `Source`、`Span` 和 `Origin` 合写一次，主位置进节点头，内嵌槽和清理动作等位置以原位置字段名写 `07`。读回时恢复三者，不得由偏移或函数所属文件猜测起源。`core::Name` 按名称处理。源码数值按原始拼写，定型常量按 `Value`。槽、作用域、跳转及标志的函数局部编号用 `02`，无效哨兵、空指针和缺失可选值用 `00`。非空可选值和指向非节点的内嵌语法结构按目标值编码，`span` 按序列编码。节点指针按 `08`，语法节点的子引用和 HIR 表达式、语句引用共享各自正文的节点序号空间。[声明引入位置](../frontend/parser.md#arch-frontend-decl-origin)与 `WhereItem` 的 `...` 所带的源文件、范围和裁剪前序号分别合并为 `IntroducerOrigin`、`PackExpansionOrigin` 字段，值为 `07 @TokenOrigin`，无对应 Token 时用 `00`。`QuoteToken` 及预解析占位符的插值与动态名用[替换归属映射](schema.md#arch-inkmeta-quote-owner)。未映射的会话句柄、活动帧、未冻结的编译期变量引用均不能发布。
4. 根及清理树中的独立子树按[函数体表](schema.md#arch-inkmeta-bodies)的顺序遍历，在节点内按字段和序列顺序深度优先遍历，后序编号。每个节点在首次遍历完全部子项时分配编号，后续共用该编号。拒绝子节点环。查找后续节点所需的类型、声明或常量一律经独立记录引用。解码先核对种类、字段及索引，再按[结构校验](schema.md#arch-inkmeta-validate)恢复。

**版本与尾部。** v1.0 写入的特性位均为 0。v1 的 `RecordFlags` 为 0，`SectionEntry.Flags` 仅使用已定义位。每条已知记录必须精确消费至 `RecordEntry.Size`。v1 的兼容扩展放在新增的可选分区，或经头部长度跳过的可选头字段，不能在既有正文尾部直接追加数据。若增加必需字段、变体、引用目标种类或改变既有编码，须在使用前分配并置位新的 `RequiredFeatures` 位，同时登记读写规则。无法与既有编码共存时升级主版本。`OptionalFeatures` 不改变已有分区的可读性。未知的标准记录或非零保留字段一律拒绝。必需特性与次版本的接受条件见[目录检查](#校验顺序)。

#### 必需特性登记

`RequiredFeatures` 按引入映射的发行代分组。`AssignedMask` 固定取截至 v1.12 的历史组，`ExtensionMask` 取本次具名扩展组。扩展项绑定位号后仍属于原组，保留名称。较新映射覆盖早期对应部分。每个具名项对应一组可独立验证的编码变化。

**位绑定与发布**。发行次版本已绑定为 `13`（`currentFormatMinor() == 13`），下列扩展组依次绑定至位号 `13`–`31`（唯一机器可读源见 [`inkmeta_format_registry.json`](../../../cmake/inkmeta_format_registry.json) 与 [`generate_inkmeta_format.py`](../../../cmake/generate_inkmeta_format.py)）。不得以表内顺序推断位号。生成前逐项检查位号在 `0` 到 `63` 内、无遗漏、无重复或复用，按上一代逐字段核对编码名、标签域、形状和逆映射。存在未归组的持久变化或尚未完成绑定时，只可验证具名集合和独立正文投影，不得生成可发布的读写器或把旧代包当作当前包使用。

**生成与写出**。位号从最低位 `0` 起算，每组的掩码为组内各项 `std::uint64_t{1} << 位号` 的按位或。`currentRequiredMask()` 从登记表生成 `AssignedMask | ExtensionMask`，供[容器头](#容器读写核心类)、[语义包准入](schema.md#arch-inkmeta-reuse)与[跨代向量](#跨代向量)共用。发布路径统一调用 `seal(CurrentSemanticFeatures, 0)`，即使包中没有某类记录也不裁减必需位。发行时锁定各单比特掩码及整包字节向量。

| 历史组位号 | 启用的映射 |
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
| 10 | [重定位模型](schema.md#arch-inkmeta-machine-compat)与[原生导入记录](schema.md#arch-inkmeta-native-imports)加入 `CompanionArtifact`，规范化提供方式加入 `BackendBuildKey` |
| 11 | [异步声明和等待表达式](schema.md#arch-inkmeta-async)的声明头、语法树及共享定义投影，[上层标准库语言项](../sema/session.md#arch-sema-task-items)与[任务调用的参数角色](../codegen/abi.md#arch-codegen-task-abi) |
| 12 | [生成器标记、产出、异步循环和取项适配器](schema.md#arch-inkmeta-async)的声明头、语法树、语言项及共享定义投影。清单记录更新后的 [Ink 调用 ABI 版本](schema.md#arch-inkmeta-call-abi) |

| 具名扩展组 | 位号 | 启用的映射 |
| --- | --- | --- |
| `AssignmentReachability` | 13 | [赋值计划](schema.md#arch-inkmeta-bodies)增加 `Unreachable` 枚举项及其操作空值约束 |
| `TypeQueryContext` | 14 | [类型查询](schema.md#arch-inkmeta-bodies)按完整键保存定义模块路径 |
| `CoroutineReservations` | 15 | [协程共享定义](schema.md#arch-inkmeta-async)比较挂起点的预留槽 |
| `AsyncClosureTransfer` | 16 | [调用节点](schema.md#arch-inkmeta-bodies)的显式移动标记、[环境交接与接管桩](schema.md#arch-inkmeta-async)的比较投影和符号标签 |
| `LanguageItems` | 17 | [语言项](schema.md#arch-inkmeta-container)增加[并发模块绑定](../sema/session.md#arch-sema-task-items)中的 `MemoryOrderEnum`、互斥锁和原子值类型及其已登记方法 |
| `BindingOrigins` | 18 | [模块与作用域](schema.md#arch-inkmeta-container)的 `RootScopeMark` 和 `CurrentSegmentScopeMark` |
| `PendingSyntax` | 19 | [待展开项](schema.md#arch-inkmeta-container)的语法正文、节点序号及可见顺序 |
| `DefinitionCoverage` | 20 | [封口覆盖索引](schema.md#arch-inkmeta-link)中的共享键与启动宿主 |
| `PhysicalContracts` | 21 | [物理契约](schema.md#arch-inkmeta-link)的数据与函数分支、递归聚合形状、字节映射及专用投影 |
| `OrderedMembers` | 22 | [类型比较](schema.md#arch-inkmeta-link)的有序成员投影 |
| `TagOccurrence` | 23 | [反射记录](schema.md#arch-inkmeta-reflection)按同型挂载序号恢复身份 |
| `StableFields` | 24 | 本节的节点字段覆盖、枚举标签域与逆映射 |
| `LintMask` | 25 | [定义点告警掩码](schema.md#arch-inkmeta-template)的[固定位解释](../sema/diagnostics.md#arch-sema-lint-allow)及新增告警位 |
| `NegativeShiftTrap` | 26 | [HIR 陷阱](../hir/nodes.md#arch-hir-exprs)增加 `HirTrapKind::NegativeShift` 标签 |
| `LogicalByteRange` | 27 | [逻辑位置](schema.md#arch-inkmeta-values)按首个有布局子对象解释字节偏移 |
| `BufferElementTake` | 28 | [受限搬出](../hir/nodes.md#内建操作的实参)的 `TakeBufferElementIntrinsic` 语言项及 `TakeBufferElement` 内建标签 |
| `RetainedBytes` | 29 | [常量指针](schema.md#arch-inkmeta-values)增加封存前的字符串字节来源 |
| `ConcreteExtendKey` | 30 | [查询键](schema.md#arch-inkmeta-dep-mapping)增加 `ExtendValidate` 的具体宿主分支 |
| `FileAuthority` | 31 | [包请求、会话权限和外部读取的双包身份](schema.md#arch-inkmeta-reuse) |

## 校验顺序

所有区间均为半开区间。读取或分配前检查偏移、长度和项数，确保加法、乘法与整数转换均不溢出。

对 `Atom`、`GenericArgRecord`、`QuotePart`、`Capture` 等内嵌生成式使用显式工作栈，每帧记录分支、剩余项数和记录结束位置。推进时扣除已消费字节，检查未完成字段的最小编码长度、累计项数和工作区容量。先按剩余字节约束项数，再按需扩容，不按未验证的计数预分配或按嵌套层数递归调用。每次下降必须消费标签或长度等字节。索引与正文中的不可能长度分别走相应的[损坏诊断](#arch-inkmeta-diagnostics)。合法输入超过宿主连续视图能力时先用分段路径，仍无法承载则上报读取资源限制，不能伪称包损坏或擅定语言嵌套上限。

1. **打开文件时检查目录。** 核对魔数、`HeaderSize >= 64`（且 `HeaderSize <= FileSize`）、`FormatMajor == SupportedMajor`（当前固定为 `1`）、全部必需特性受支持（`(RequiredFeatures & ~SupportedFeatures) == 0`；**兼容任意 `FormatMinor`**，向后兼容扩展统一由 `RequiredFeatures`、`HeaderSize` 与可选分区门控，绝不因 `FormatMinor` 高于当前值直接拒载）、`PayloadHash64`（覆盖置零校验位后的 `[0, HeaderSize)` 与 `[HeaderSize, FileSize)`），并确认 `FileSize` 等于实际文件长度。从 `DirectoryOffset` 开始的 `SectionCount` 项构成目录。文件头 `[0, HeaderSize)`、目录及**全部**分区（含未登记的可选分区，须在 `validateDirectory()` 期间记入局部区间集合与种类集合参与越界、重叠与重复种类核验）均须在文件内且互不重叠。拒绝编号 0、与标准分区注册表不符的必需性、重复的分区种类及缺少必需分区的文件。遇到未知分区时，若标为 `Required` 则加载失败，否则校验完边界后可跳过其内容。可跳过的分区不能是必需记录的唯一来源。成功后 `sections()` 按文件目录顺序提供所有已核验条目（含未知可选种类的原始编号），与 `header()` 共用读取器的生命周期。
2. **首次使用分区时检查整张索引。** 核对 `Offset <= IndexOffset` 且从 `IndexOffset` 开始的 `RecordCount` 项索引表全部落在该区的 `[Offset, Offset + Size)` 范围内。逐项核对 `RecordKind` 是否适用于本区和已启用的特性，并检查所有记录的数据范围 `[OffsetInSection, OffsetInSection + Size)` 均严格落在 `[0, IndexOffset - Offset)` 内、互不重叠且不覆盖索引。此步无需读取记录正文。`validateAllSectionIndices()` 对目录中每个已知分区执行此步，包括零记录的分区。
3. **按引用解码记录。** 按[正文编码](#arch-inkmeta-wire)检查字段。普通 `LocalRef` 归当前文件。原包限定引用先在当前包及其[已核验的依赖闭包](schema.md#arch-inkmeta-dependency-edges)中按 UUID 定位唯一存储，缺失或歧义即失败，不得回退到转发包或会话里无关的包。对非空引用在所属文件中确认目标分区存在且可读、序号满足 `0 ≤ RecordIndex < RecordCount`，再将索引中的 `RecordKind` 与引用字段的允许种类比对。即使命中解码缓存也要检查种类。解码不得越过本条记录的边界。核对[外部引用](schema.md#arch-inkmeta-identity)，通过[结构校验](schema.md#arch-inkmeta-validate)后才可发布解码结果。

   缓存按所属存储与 `LocalRef` 区分，命中不能跳过归属校验。例如 B 的 `Fragments` 为空，也能转发 A 的槽 0。若另有 C 的槽 0，两者的缓存条目必须分离。

文件截断、读取失败或任一步校验失败时，停止本次读取，向[加载与失效流程](schema.md#arch-inkmeta-reuse)返回原因及已知的文件、分区和记录位置，不返回部分解码结果。

### arch-inkmeta-capacity

**发布容量检查** `[DONE]`

`InkMetaSerializer` 生成写出计划时先选择[字节存储表示](schema.md#arch-inkmeta-blobs)，再用检查溢出的算术计算每个长度前缀、正文、索引与目录大小。逐项核对 `N`、`RecordEntry.Size`、`RecordCount`、依赖序号和文件偏移的编码宽度及宿主容器容量，在收窄、分配或写入前完成。写入器预留和填充时再次核对输入。不可表示时通过 [`CapacityExceeded`](#arch-inkmeta-diagnostics) 向上传递，停止[本代发布](schema.md#arch-inkmeta-publication)，不得截断、改变源程序求值结果或按输入包损坏重试。读取方对伪造的长度、超界引用仍按相应容器或载荷错误处理。

## 容器读写核心类

```cpp
namespace ink::inkmeta
{
    // 由标准分区注册表生成 MetaSectionKind（含 None）、StandardSectionSlotCount 和 isKnownSection。
    // isKnownSection 仅对已登记的非空分区返回 true。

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

    inline constexpr std::uint64_t CurrentSemanticFeatures = currentRequiredMask();
    inline constexpr std::uint64_t SupportedFeatures = CurrentSemanticFeatures;

    struct FileHeader
    {
            std::array<char, 8> Magic = {'I', 'N', 'K', 'M', 'E', 'T', 'A', '\0'};
            std::uint16_t FormatMajor = 1;
            std::uint16_t FormatMinor = currentFormatMinor();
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

            // 只接受注册表中可用于记录引用的分区。
            constexpr bool isValid() const noexcept
            {
                return isKnownSection(SectionKind);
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
        Io,                     // 交付方按用途诊断，不编码到磁盘
    };

    enum class MetaIoStage : std::uint8_t
    {
        OpenInput,
        AcquireReadLease,
        Read,
        AcquirePublicationLock,
        ReserveOutput,
        Write,
        Flush,
        Replace,
        Reclaim,
    };

    struct MetaError
    {
            MetaErrorKind Kind = MetaErrorKind::ContainerCorrupted;
            std::string Message;
            std::string ArtifactPath;
            std::optional<MetaIoStage> IoStage;
            std::error_code NativeError;
            MetaSectionKind Section = MetaSectionKind::None;
            std::uint32_t RecordIndex = 0xFFFF'FFFFU;
            std::uint64_t ByteOffset = 0;
    };

    class FrozenBytes
    {
        public:
            virtual ~FrozenBytes() = default;
            virtual std::uint64_t size() const noexcept = 0;
            virtual std::expected<void, MetaError> read(std::uint64_t Offset, std::span<std::uint8_t> Destination) const = 0;
    };

    using FrozenByteView = std::shared_ptr<const FrozenBytes>;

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
            explicit RecordPayloadReader(std::shared_ptr<const std::vector<std::uint8_t>> Owned) noexcept;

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
            std::shared_ptr<const std::vector<std::uint8_t>> Owner;
            std::span<const std::uint8_t> Data;
            std::size_t Cursor = 0;
    };

    class InkMetaContainerWriter final
    {
        public:
            // 按标准分区注册表初始化，空引用槽不写目录。
            InkMetaContainerWriter();

            std::expected<LocalRef, MetaError> reserveRecordSlot(MetaSectionKind Section, MetaRecordKind Kind);
            std::expected<void, MetaError> fillReservedRecord(LocalRef Slot, MetaRecordKind Kind, std::span<const std::uint8_t> Payload);
            std::expected<void, MetaError> fillReservedRecord(LocalRef Slot, MetaRecordKind Kind, FrozenByteView Payload);
            std::expected<LocalRef, MetaError> appendRecord(MetaSectionKind Section, MetaRecordKind Kind, std::span<const std::uint8_t> Payload);

            // 检查全部预留槽位均恰填充一次，成功后冻结完整容器，不再接受修改。
            std::expected<FrozenByteView, MetaError> seal(std::uint64_t RequiredFeatures, std::uint64_t OptionalFeatures);

            // 只写已冻结的同一份字节，写入同目录唯一临时文件、落盘并原子替换目标路径。
            // 跨平台实现约束：所有 std::filesystem 调用必须使用不抛异常的 std::error_code 重载（遵守无异常规范）；
            // Windows 上通过 MoveFileExW(MOVEFILE_REPLACE_EXISTING) 替换，且配套读端 openFile 必须以 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE 打开旧文件，避免并发读者导致 ERROR_SHARING_VIOLATION。
            std::expected<void, MetaError> writeAtomicallyToFile(std::string_view FinalPath) const;

        private:
            struct SectionBuffer
            {
                    bool Required = false;
                    std::vector<FrozenByteView> RecordPayloads;
                    std::vector<RecordEntry> Records;
                    std::vector<std::uint8_t> FilledFlags;
            };

            std::array<SectionBuffer, StandardSectionSlotCount> Sections{};
            FrozenByteView SealedBytes;
    };

    class InkMetaContainerReader final
    {
        public:
            // Windows 通过 CreateFileW 固定输入，标志沿用上文原子替换的共享访问约定。
            static std::expected<std::unique_ptr<InkMetaContainerReader>, MetaError> openFile(std::string_view FilePath);
            static std::expected<std::unique_ptr<InkMetaContainerReader>, MetaError> openMemory(std::shared_ptr<const std::vector<std::uint8_t>> Buffer);
            static std::expected<std::unique_ptr<InkMetaContainerReader>, MetaError> openMemory(FrozenByteView Buffer);

            const FileHeader& header() const noexcept; // 成功打开后只读，生命周期与读取器相同
            std::span<const SectionEntry> sections() const noexcept;
            std::expected<void, MetaError> validateAllSectionIndices() const;
            std::uint64_t payloadHash64() const noexcept; // 返回 header().PayloadHash64
            bool hasSection(MetaSectionKind Section) const noexcept;
            std::uint32_t recordCount(MetaSectionKind Section) const noexcept;
            // 查询索引记录种类，供解码缓存命中路径同样执行 RecordKind 严格核对。
            std::expected<MetaRecordKind, MetaError> recordKind(LocalRef Ref) const;
            std::expected<RecordPayloadReader, MetaError> readRecord(LocalRef Ref, MetaRecordKind ExpectedKind) const;
            std::expected<FrozenByteView, MetaError> recordView(LocalRef Ref, MetaRecordKind ExpectedKind) const;

        private:
            std::optional<MetaError> validateDirectory();
            std::optional<MetaError> ensureSectionIndexValidated(MetaSectionKind Section) const;

            FrozenByteView Storage;
            FileHeader Header;
            std::array<bool, StandardSectionSlotCount> SectionPresent{};
            mutable std::mutex ValidationMutex;
            mutable std::array<bool, StandardSectionSlotCount> SectionValidated{};
            std::array<SectionEntry, StandardSectionSlotCount> Directory{};
            std::vector<SectionEntry> AllDirectoryEntries;
    };
} // namespace ink::inkmeta
```

`openFile` 与 `openMemory` 只有在目录验证通过后才交付读取器，`header()` 返回实际解码并验证的头。`validateAllSectionIndices`、`recordKind`、`recordView` 和 `readRecord` 通过 `ensureSectionIndexValidated` 在同一互斥锁下读写成功标志，失败时不置位。正文、头与目录保持只读，记录游标属于各次调用。

**分段存储**。小记录可以继续使用连续缓冲。写入器复制借入的 `span`，对大记录则保留含长度前缀的不可变视图，允许使用独占临时文件或分段内存。按[容量检查](#arch-inkmeta-capacity)的计划计算偏移，`seal` 依序处理各段，用校验字段置零的头计算全文件校验值后冻结最终头。所得 `FrozenByteView` 覆盖头、正文、索引与目录，供 `openMemory` 预验和[原子发布](schema.md#arch-inkmeta-publication)按同一偏移表读取，不再拼接第二个完整容器。中途失败释放临时存储。

`openFile` 固定打开的文件对象。视图持有底层存储及其所需的租约，最后一份视图释放后才可解除固定。`read` 按视图内的 64 位偏移填满调用方提供的缓冲，分段边界不可见，越界、短读或 I/O 失败不交付结果。`recordView` 完成引用和索引校验后把可读范围限制在单条正文内。大记录按窗口读取并跨窗口维持解码状态，无需整条常驻。`readRecord` 是连续读取便利入口，返回的游标自持该条记录的字节，`readBytes` 切片只借用至其所有者释放。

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

v1.7 读取器可打开上述目录以及 `0xFF`，拒绝含未知位的 `0x1FF`。v1.8 读取器再接受 `0x1FF`，拒绝 `0x3FF`。v1.9 读取器再接受 `0x3FF`，拒绝 `0x7FF`。v1.10 读取器再接受 `0x7FF`，拒绝 `0xFFF`。v1.11 读取器再接受 `0xFFF`，拒绝 `0x1FFF`。v1.12 读取器再接受 `0x1FFF`，拒绝 `0x3FFF`。仅 `0x1FFF` 通过该历史版本的[语义视图的特性检查](schema.md#arch-inkmeta-reuse)。只改历史向量的次版本和特性位不能生成合法语义包。

### 当前完整语义包正例

按[位绑定与发布](#必需特性登记)完成绑定后，使用同一套生成的读写器、校验器和测试向量执行整包测试。用[包编译驱动](../codegen/driver.md#arch-codegen-driver)构建包 `m`，根模块 `mod.ink` 含 `public func id(x: i32) -> i32 { return x; }`，固定有效目标，按[普通模式](../sema/driver.md#arch-sema-bootstrap-timing)提供基础包依赖。按[发布协议](schema.md#arch-inkmeta-publication)写出当前版本的清单及配套产物，再在新注册表中加载同代依赖和 `m`，执行 `wireAndVerifyAllDependencies`。根作用域 `OwnerModulePathStr` 须解析为字符串 `m`。移开 `m` 源码后，从消费包查询 `id`、读取签名并在编译期调用 `id(7)`，结果为 `7`。[链接核验](schema.md#arch-inkmeta-link)应通过。

### 跨代向量

取[登记表](#必需特性登记)生成的 `C = currentRequiredMask()` 和 `P = AssignedMask`。`b` 逐一取扩展组各项的单比特掩码，`u` 取一个未登记位的单比特掩码。固定有效目录，每次变更后重算 `PayloadHash64`，并改变 `FormatMinor` 复测。以下用例使用单独构造的测试输入，不通过正式发布路径改写特性。

- 使用 v1.12 读取器时，`P` 的目录可打开，`P | b` 与 `C` 均在[目录检查](#校验顺序)时被拒绝。使用当前读取器时，`C | u` 在同一步被拒绝。
- 用当前读取器打开 `P` 和逐一清除 `C` 中任一必需位的样本。目录可读，申请[语义视图](schema.md#arch-inkmeta-reuse)时在解码清单前被拒绝。把所缺的位写入 `OptionalFeatures` 也不能通过。
- 用完整的 `C` 和兼容清单核对正例，再分别运行[仅修改表 ABI 或调用 ABI 的用例](schema.md#arch-inkmeta-checks)。另保持特性与版本不变，混入旧版变量标志、旧触发序号、旧返回分类位、旧聚合常量、旧语法根、旧函数入口编码、缺失重定位模型或原生导入表的配套产物或错误键前缀时，读取受影响记录应失败。只更改内存字段名或新增会话缓存时，核验同一节点编码逐字节不变。

对同一套已登记的映射另生成含非空模板、类型查询与只读数据符号的样本，使用独立读取端验证稳定节点名、枚举域和数据契约，重新编码后逐字段核对。替换成其他域的独有项、删掉可空字段或交换字段顺序时应拒绝。

### 具名组的验收样本

对每一具名组提供至少一个实际触及该映射的非空正例，独立读回并核对完整内容。在[当前完整掩码 `C`](#跨代向量) 下分别删除该组的新增字段、换入错误域的标签或篡改原始身份。派生比较串须重新投影后比较。跨记录反例应保持各记录本身合法，单独验证它们的关联。结构错误与输入变化按[复验边界](schema.md#arch-inkmeta-reuse)分别处理。

| 当前映射的独立载荷 | 负例与预期 |
| --- | --- |
| 含不可达赋值、跨模块类型查询与两项预留的函数样本，分别验证求值体和协程比较串 | 给不可达分支填入更新操作、以查询方顶替不同的定义模块，结构或键复核失败。删除一项预留后与原定义不再等价 |
| 绑定内存序、带分段展开与待定语法的模块及完整启动清单 | 错换语言项宿主、改用另一包同号根、引用别的语法正文、漏一条启动宿主，分别由绑定、归属、语法和覆盖校验发现 |
| 含聚合参数、交错种类成员与同型重复 Tag 的共享定义 | 篡改物理片段、重排不同种类的成员或合并同型挂载，复核完整契约与定义时发现差异 |
| 存在空可选项的节点、带定义点告警掩码的独立正文与具体宿主扩展查询 | 省略字段、使用退役位导致记录不合法。换宿主后不能命中原查询 |
| 受限搬出调用、带逻辑宿主的字节子视图与同内容不同分配的封存前借用 | 伪造入口或写入越界偏移时拒绝恢复。往返不得合并原分配，封存前借用不得作为静态字节重定位 |
| 无源码包的声明请求与跨包读取依赖 | 依赖缺失必要来源时不能复用，交换批准方后须按[实际请求](schema.md#arch-inkmeta-reuse)重查，不能只比较旧文件摘要 |

### 变体向量

按[生成式](#arch-inkmeta-wire)遍历每个联合分支，标签取该分支名的 UTF-8 字节和前置长度。独立正文测试中，引用统一选目标分区第 0 条，必需序列取一项，可空序列另测零项，可选值分别试缺失与存在，递归分支在下一层选非递归叶子。逐项双向核对编码和解码，再分别追加一个 `00`、截掉一字节以及替换为未知标签，三者均应拒绝。以下是无上下文的字节样例。

| 输入 | 期望字节 |
| --- | --- |
| `SingleType(r(5,0))` | `0A 53 69 6E 67 6C 65 54 79 70 65 05 00 00 00 00 00` |
| `SingleValue(r(5,0),r(13,0))` | `0B 53 69 6E 67 6C 65 56 61 6C 75 65 05 00 00 00 00 00 0D 00 00 00 00 00` |
| `ArgPack([])` | `07 41 72 67 50 61 63 6B 00` |
| `Atom` 的空、`false`、无符号 4294967296、有符号 −65 | `00`、`01 00`、`02 80 80 80 80 10`、`03 BF 7F` |
| `?Ty` 为空、`?H` 为空 | `00 00 00 00 00 00`、`00` |

### 边界与损坏

| 输入 | 预期结果 |
| --- | --- |
| 同一合法文件分别增加未知可选分区和未知必需分区，已有记录均不引用它 | 前者可跳过新增分区，后者在打开文件时失败 |
| 索引起点位于区内，但最后一项越过区尾，或两条记录的数据范围重叠 | 首次使用分区时失败，无需解码正文 |
| `SignatureRef` 误指同区已缓存的 `ParamDetail` 记录 | 即使序号有效，也因目标种类不符而失败 |
| 伪造巨大项数却只留一个字节，另用充足字节编码深层嵌套后截断最内层 | 前者在预留项目前拒绝，后者不依赖宿主调用栈，准确报告记录内偏移 |
| 分别拒绝读租约和原子替换，再将依赖文件移走 | 前两者保留 I/O 阶段且不触发源码重建，第三种按可用源码走依赖回退 |
| 同一内容分别经连续及分段路径封口，让长度前缀和索引项跨窗口，释放读取器后再读剩余视图 | 文件字节、校验值及读回结果一致，视图仍固定原代 |

---

### arch-inkmeta-diagnostics

**元数据诊断域注册（`INK-M`）与整会话重建边界** `[DONE]`

磁盘 `.inkmeta` 容器损坏、悬空记录或依赖版本不兼容属于**外部输入错误**而非编译器内部错误（ICE）。本模块在 [`core::DiagnosticDomain`](../../../src/include/ink/core/diagnostic/diagnostic.h) 启用 `InkMeta = 0x06`（文本前缀 `"INK-M"`，编码 `Number = (0x06U << 24) | DecimalCode`，全部分类为 `DiagnosticClass::User`、`DiagnosticSeverity::Error` 与不可 SFINAE 抑制的 `HardError`；启用该域时同步补充 [`DiagnosticArgumentName::Path`](../sema/diagnostics.md#arch-sema-diagnostics) 并修正 `diagnostic.h` 中 `DiagnosticClass::InternalCompilerError` 注释里关于 `invalid artifacts` 的历史表述，使其与本节契约一致）。

通过 `std::expected<..., MetaError>` 传递失败。内容或兼容性错误按[依赖回退](../codegen/driver.md#arch-codegen-dependency-fallback)处理，发布容量错误直接交付。均不调用 `reportICE`。

因[必需位缺失](schema.md#arch-inkmeta-reuse)在读取清单前报告 `INK-M0003` 时，`ModuleName` 使用调用方已知的预期包名。只有文件输入时用 `MetaError.ArtifactPath` 标识该输入，不为补全诊断提前解码清单。

**I/O 交付**。打开、租约、读取、加锁、预留、写入、落盘、替换或回收失败用 `MetaErrorKind::Io`，带实际路径、`IoStage`、原生错误和说明。可预检的宿主读取容量不足在读取阶段说明所需与可用范围。直接打开预期依赖文件发现文件缺失时保留[源码回退](../codegen/driver.md#arch-codegen-dependency-fallback)机会。权限、锁、租约和其他 I/O 故障不冒充文件缺失或格式损坏，不触发依赖重建。按实际请求是独立驱动输入、发布还是工作区缓存操作，由交付方选择[工具链诊断](../toolchain/diagnostics.md#arch-toolchain-diagnostics)，不根据路径前缀或原生错误文本猜测。清单切换后的回收错误不改变[提交结果](schema.md#arch-inkmeta-publication)。

| 诊断码 | Hex 编号 | 枚举名（`DiagnosticKind`） | SFINAE | 格式模板与参数 | 触发场景 |
| --- | --- | --- | --- | --- | --- |
| `INK-M0001` | `0x06000001U` | `InkMetaContainerCorrupted` | `HardError` | `corrupted or unsupported '.inkmeta' container '{Path}': {Description}` | 文件截断、魔数错误、容器主版本不支持、含未知必需位、`PayloadHash64` 校验失败或分区目录/索引越界重叠 |
| `INK-M0002` | `0x06000002U` | `InkMetaInvalidRecordPayload` | `HardError` | `invalid '.inkmeta' record payload in module '{ModuleName}': {Description}` | [正文解码](#arch-inkmeta-wire)、引用或[结构校验](schema.md#arch-inkmeta-validate)失败，含应发布却缺失的 `EvalBodyRef` |
| `INK-M0003` | `0x06000003U` | `InkMetaIncompatibleDependency` | `HardError` | `incompatible '.inkmeta' dependency for '{ModuleName}': {Description}` | 依赖包 `BuildUuid` 冲突、[语义包准入](schema.md#arch-inkmeta-reuse)所需的特性缺失、目标布局或版本不兼容、[发行包特性不匹配](schema.md#arch-inkmeta-feature-variant)、[链接目标能力不足](schema.md#arch-inkmeta-link)或无源码且无法重建 |
| `INK-M0004` | `0x06000004U` | `InkMetaCapacityExceeded` | `HardError` | `cannot publish '.inkmeta' file '{Path}': {Description}` | [发布容量检查](#arch-inkmeta-capacity)失败，说明不可表示的字段、所需大小与上限 |
