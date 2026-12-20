# `.inkmeta` 包级语义元数据

### arch-inkmeta

**独立编译、按需查询与序列化架构** `[DONE]`

编译包 B 时，`ModuleInterface`（由 `InkMetaModuleProvider` 实现）按模块查询依赖包 A 的 `.inkmeta`。源码模块和元数据模块向 Sema 提供相同的查询结果类型。B 按需读取声明签名、布局、模板 AST 骨架、可求值 HIR 函数体和元编程代码片段，无需合并 A 的完整语法树。链接器另行接收 AOT 目标文件或 InkVM 机器模块。

同一套记录支持[两种使用方式](#arch-inkmeta-reuse)。增量编译按细粒度版本与依赖图判断哪些查询可以复用；独立发行时导入方在没有 A 源码的情况下完整恢复模块接口、跨包 `comptime` 求值能力、模板实例化环境与跨文件诊断行列号。包边界见 [`basic-module-cycle`](../semantic/01-basic-concepts.md#basic-module-cycle)，会话内身份与查询职责见 [`arch-sema-session`](semantic.md#arch-sema-session)。本文描述目标架构设计，当前实现进度见[项目说明](../../README.md)。

假定包 A 中的 `a.math` 公开了下列声明，包 B 中的模块写了 `import a.math as m;`。下表列出索引就绪后各项查询读取的主要记录，实际加载范围还包括它们引用的依赖。

| B 中的使用 | 从 A 读取 | B 本次完成的工作 |
| --- | --- | --- |
| 在运行期调用无默认参数的普通函数 `m.add(1, 2)` | `NameBucket`、`DeclHeader`、`SignatureDetail`、相关属性与 `RuntimeSymbol` | 决议重载并引用已编译符号，无需解码 `add` 的 `CheckedHirEvalBody` |
| 在编译期调用普通函数 `comptime(m.add(1, 2))` | 上述签名记录及 `FunctionDetail.EvalBodyRef` 指向的 `CheckedHirEvalBody` | 通过 [`HirBuilder`](hir.md#arch-hir-builder) 恢复 `HirFuncBody`，交由 [`ComptimeEvaluator`](comptime.md#arch-sema-comptime) 直接求值 |
| 访问具体类型 `m.Point` 的字段 | `CanonicalType`、`NominalTypeDetail`、成员声明与 `ConcreteTypeLayout` | 检查访问权限，取得目标字段字节偏移 |
| 首次实例化 `m.choose[true]()` | `TemplateHeaderRecord`、定义点作用域、第一阶段绑定表及 `TemplateAstBody` | 在 B 会话中完成实参代入、展开、检查与 HIR 构建，在 B 的代码产物中按 `linkonce_odr` 发射实例代码 |
| 用 A 中的生成器构造 `Code[Kind]` | `CheckedHirEvalBody`、引用的常量值、`QuoteTemplate` / `ConstructedCodeFragment` 与 `HygieneContext` | 在当前求值上下文中执行生成器，将结果插入目标语法位置并保持原词法卫生 |

[分区与记录](#arch-inkmeta-container) · [记录身份](#arch-inkmeta-identity) · [模块接口](#arch-inkmeta-interface) · [发布范围与双编码函数体](#arch-inkmeta-bodies) · [泛型与调用方实例化](#arch-inkmeta-template) · [代码片段](#arch-inkmeta-fragments) · [装饰器与反射](#arch-inkmeta-reflection) · [编译期值](#arch-inkmeta-values) · [发布、加载与序列化类](#arch-inkmeta-reuse) · [验收](#arch-inkmeta-checks)

---

#### arch-inkmeta-container

**逻辑分区与核心记录模式**

每个包的记录按 [14 个物理分区](inkmeta-format.md#arch-inkmeta-format)组织：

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

核心声明、签名与类型记录的逻辑字段定义如下。名称桶 `NameBucket` 只返回候选声明引用 `CandidateRefs`；重载决议按需解码 `SignatureDetail`，胜出后再解引用 `SymbolRef` 或 `EvalBodyRef`。

```text
PackageManifest { PackageNameStr, BuildUuid[16], ToolchainVer, TypeKeyVer, TargetArch, TargetOS, TargetBackend, PointerBits, ByteOrder, PreprocEnvDigest, DepPackageRefs[], ArtifactRefs[] }
ModuleHeader    { CanonicalPathStr, IsDirectoryMod, RootScopeRef, ExportNameBuckets[], PrivateShadowNames[], ExtensionIndexRef, StartupHookRefs[], SourceFileRefs[] }
NameBucket      { ScopeRef, NameStr, CandidateDeclRefs[], HasPrivateOrInitOnlyFlag }
DeclHeader      { StableDeclKeyBytes, OwnerDeclRef, Kind, NameStr, Visibility, ExpandedOrder, OriginRef, AppliedAttrRefs[], DetailRef, TemplateRef, SymbolRef, ContentVersion }
FunctionDetail  { SignatureRef, HasBody, IsComptimeOnly, EvalBodyRef, WrapperOriginalDefRef }
SignatureDetail { ReceiverMode, ParamRefs[], ReturnTypeRef, ReturnTypeSyntaxRef, Abi, Spelling, IsCVariadic, IsNoReturn }
ParamDetail     { NameStr, IsAnonymous, PassMode, IsPack, TypeRef, TypeSyntaxRef, DefaultExprBodyRef }
CanonicalType   { SemKind, Flags, BitWidth, IsConstQual, ElemTypeRef, ArrayLen, TupleElemRefs[], FuncSigRef, NominalDeclEntity, InstanceRef, LayoutRef }
```

---

#### arch-inkmeta-identity

**记录引用与跨包身份恢复**

| 范围 | 定位与恢复机制 |
| --- | --- |
| 文件内记录 | 按定长 5 字节 [`LocalRef`](inkmeta-format.md#arch-inkmeta-format) `(SectionKind, RecordIndex)` 定位。解码缓存以 `(PackageFileId, LocalRef)` 为键 |
| 跨包原始声明（`EntityRef`） | `DepPackageIndex == 0` 时直接持本包 `LocalRef(Decls, idx)`；引用外部包时保存 `(DepPackageIndex, ModulePathStr, StableDeclKeyBytes)`。核对 `Manifest` 中的依赖包快照后查定义包索引，使用方的 `import ... as alias` 别名绝不写入路径 |
| 具体泛型实例 | 分别解析原模板 `EntityRef` 和每个规范实参 `GenericArg`，按[`InstanceTypeRef`](#arch-inkmeta-template)恢复。**实例的类型身份始终归属模板定义包**，即使该实例记录存放在调用方包 B 的 `.inkmeta` 中 |
| 当前编译会话 | `InkMetaLoader` 将不同 `.inkmeta` 文件解码出的同一声明或同一规范类型映射到同一个会话级 `hir::DefId` 与 `hir::TypeId` |

`DeclHeader.StableDeclKeyBytes` 保留词法宿主链、声明种类、名称、展开点序列和原始关键字位置，用于区分同名重载、局部类型、匿名闭包与装饰器生成声明；跨单元类型统一使用 [`ffi-type-key`](../semantic/09-layout-and-ffi.md#ffi-type-key)。`TokenOrigin` 必须保存**条件裁剪前**的原始 Token 序号。尚依赖模板实参的未定型位置只保存 `StandaloneSyntaxExpr` 引用与第一阶段绑定。

跨包转发属性记录、代码片段或只读存储时，必须保留原产物的 `(OriginBuildUuid, OriginLocalRef)` 或完整逻辑宿主路径。定义方重新编译后不得盲目沿用旧文件内的 `RecordIndex`；当内容版本或逻辑路径无法确认一一对应时，触发[失效重算](#arch-inkmeta-reuse)。例如同一声明连续挂载两次参数相同的可重复属性，经中间包转发第二项的 `AttrInfo` 视图后，`asRecord` 仍须精确指向第二次挂载的记录槽。

`.inkmeta` 文件严禁写入任何宿主内存指针、C++ 对象虚表/内存转储或上次编译会话的临时编号。

---

#### arch-inkmeta-interface

**模块接口、类型布局与链接符号记录**

模块分别索引公开可导入名称、定义方词法查找环境和机器链接符号，三者指向同一批 `DeclHeader`。解码私有成员元数据本身不授予源码访问权限；公开签名引用私有类型的合法性由 [`basic-vis-consistency`](../semantic/01-basic-concepts.md#basic-vis-consistency) 在语义检查期保证。

| 记录种类 | 持久化字段 | 消费方依据 |
| --- | --- | --- |
| `ModuleHeader` / `LexicalScope` | 规范模块路径、叶文件或 `mod.ink` 标记、子模块候选名、作用域父链、绑定生效序号和导入目标。`NameBucket` 显式区分“有公开声明”“仅有私有声明或 `#[init]` 钩子”与“名称不存在” | [`basic-module-path`](../semantic/01-basic-concepts.md#basic-module-path)、[`basic-module-import-conflict`](../semantic/01-basic-concepts.md#basic-module-import-conflict) |
| `DeclHeader` | 稳定路径键、种类、宿主、可见性、展开后声明顺序、`OriginRef`、`AppliedAttrRefs`、详情引用及 `ContentVersion` | [`basic-decl-order`](../semantic/01-basic-concepts.md#basic-decl-order)、[`basic-vis-default`](../semantic/01-basic-concepts.md#basic-vis-default) |
| `SignatureDetail` / `ParamDetail` | 接收者修饰、形参顺序与名称、匿名 `_` 标记、规范类型、传递模式、参数包标记、默认表达式 `StandaloneSyntaxExpr` 引用、返回类型、调用阶段、ABI 和 C 变参标志 | [`call-overload-viable`](../semantic/04-calls-and-lifecycle.md#call-overload-viable)、[`ffi-abi`](../semantic/09-layout-and-ffi.md#ffi-abi) |
| `NominalTypeDetail` | 复合类型种类、基类与实现接口列表、实例字段与静态成员引用、枚举判别值、方法与协议入口引用、匿名闭包捕获槽列表及可供反射的声明顺序 | [`meta-reflect-comptime`](../semantic/10-reflection.md#meta-reflect-comptime)、[`meta-reflect-signature`](../semantic/10-reflection.md#meta-reflect-signature)、[`closure-type-anon`](../semantic/04-calls-and-lifecycle.md#closure-type-anon) |
| `ExtendDetail` / `ModuleExtensionIndex` | `extend` 定义模块、目标类型模式、`where` 约束、成员桶、Prelude 层级及自举期已验证的 [`WellKnownItems`](semantic.md#arch-sema-core-items) 绑定表 | [`extend-methods`](../semantic/06-oop-and-interfaces.md#extend-methods)、[`arch-sema-core-items`](semantic.md#arch-sema-core-items) |
| `ConcreteTypeLayout` / `ClassVTable` / `StaticInterfaceTable` | 字节尺寸、对齐、各字段偏移、打包/C 布局标记、枚举存储类型、类虚表槽与覆写目标、静态接口表父表与方法槽、二分接口索引、完整对象 `__init__` 钩子链、拷贝与析构入口。显式区分 `NoAbiLayout`（纯编译期类型）、`DependentPending` 与 `Computed` | [`ffi-aot-vm-boundary`](../semantic/09-layout-and-ffi.md#ffi-aot-vm-boundary)、[`layout-type-desc`](../semantic/09-layout-and-ffi.md#layout-type-desc)、[`arch-sema-construction`](semantic.md#arch-sema-construction) |
| `RuntimeSymbol` / `OdrVerificationDigest` / `StartupInitHook` | 符号种类、[`MachineLinkageKind`](semantic.md#arch-sema-emission)、FFI 方向、基础符号名、目标平台修饰名、完整类型引用、只读段标记、`#[globalAllocator]` 标记、共享定义 ODR 摘要以及 `#[init]` 钩子的所属模块、优先级和展开序号 | [`arch-sema-emission`](semantic.md#arch-sema-emission)、[`ffi-shared-definition`](../semantic/09-layout-and-ffi.md#ffi-shared-definition)、[`mem-new-delete`](../semantic/03-memory-and-ownership.md#mem-new-delete)、[`basic-init-order`](../semantic/01-basic-concepts.md#basic-init-order) |

例如，若包根模块 `a` 有私有声明 `item`，同时存在子模块 `a.item`，`from a import item;` 必须报告歧义。由于 `NameBucket` 保留了 `HasPrivateOrInitOnlyFlag`，导入方只需读取名称桶摘要即可报歧义，无需解码私有声明正文。

---

#### arch-inkmeta-bodies

**发布范围与双形态函数体编码（`TemplateAstBody` vs `CheckedHirEvalBody`）**

`InkMetaSerializer` 从模块公开接口、链接导出记录和跨包可查询声明出发，沿类型引用、默认实参、模板体和可求值 HIR 体做可达性闭包收集（见 [`ReachabilityCollector`](semantic.md#arch-sema-emission)）。动态名称 `$#(name)` 或未展开 `comptime` 分支使候选范围无法静态收窄时，保守保留相应词法作用域的全部候选声明及定义体，不提前检查未命中分支。

`Bodies` 分区按语义阶段区分**两种扁平无指针序列化编码**，严禁把未实例化模板与已定型具体函数混用同一种格式：

1. **`TemplateAstBody`（面向未实例化泛型模板、延迟分支与语法骨架表达式）**
   - 用于泛型类型/函数定义体、可省略形参的默认实参语法（当含调用点或模板依赖时）以及 [`meta-decorator-views`](../semantic/08-comptime-and-metaprog.md#meta-decorator-views) 要求可取回原片段的签名骨架（形参列表、返回类型语法、字段默认值、枚举判别值表达式及基列表）。
   - 正文结构为扁平紧凑数组 `FlatAstNode[]`，每个节点用 32 位 `AstNodeOrdinal` 互相引用子节点区间，携带 `AstNodeKind`、原文 `OriginRef`、标识符/字面量 `LocalRef`（直接持有 `Names` 分区中的字符串或精确数值字节，脱离原源文件也可独立解码）。
2. **`CheckedHirEvalBody`（面向具体函数、方法、`comptime func` 与 `@decorator` 的 `EvalBodyRef`）**
   - **发布边界**：源码包与二进制发行包采用完全一致的导出范围。对所有可跨包调用、带 Ink 定义体的具体普通函数、方法、编译期函数与装饰器，除 [`ct-materialize`](../semantic/08-comptime-and-metaprog.md#ct-materialize) 排除的 `#[linkImport]` 和外部 ABI 函数外，**一律序列化 `CheckedHirEvalBody`**（即使本包内目前只观察到运行期调用也不能省略），并递归保留其内部调用到的私有函数 `CheckedHirEvalBody` 与私有静态常量。
   - **编码内容**：直接序列化已完成展开、脱糖和 `FlowAnalyzer` 标注的 [`hir::HirFuncBody`](hir.md#arch-hir-containers)，依次写入：
     1. 头部标志（`IsComptimeOnly`、`UsesSretSlot`、`PassesCompleteObjectFlag`、`ReturnsPendingInitHookFlag`、`DropFlagCount`）；
     2. `HirLocalSlot[]` 槽位表（每个槽引用 `Types` 分区的 `LocalRef`）；
     3. `HirCleanupScope[]` 词法清理树与逆序 `HirCleanupAction[]`；
     4. 后序扁平化的 `HirExpr[]` 与 `HirStmt[]` 节点数组（其中展开期已冻结的 `comptime var` 快照、字面量及 `comptime(expr)` 结果直接保存为指向 `Values` 分区的 `LocalRef`，已执行过的语句级 `comptime { ... }` 不再出现在节点流中）。
   - **解码性能**：导入方仅做运行期调用时只读 `FunctionDetail.SignatureRef` 与 `DeclHeader.SymbolRef`，完全跳过 `Bodies` 分区；发生跨包 `comptime` 调用时，按 `EvalBodyRef` 定位该条 `CheckedHirEvalBody` 记录并通过 [`HirBuilder`](hir.md#arch-hir-builder) 一次性还原为内存中的 `HirFuncBody`，多次调用直接复用且绝不重复执行定义点已完成的语句级 `comptime { ... }` 展开。

`FunctionDetail.HasBody` 记录源码是否带定义体。应发布而缺失的 `EvalBodyRef` 或悬空 `LocalRef` 属于元数据损坏错误，加载器必须中止报错，不得将其静默淘汰出重载候选集。

---

#### arch-inkmeta-template

**模板定义、第一阶段绑定表与调用方单态化实例记录**

`Templates` 分区记录泛型模板头、定义点展开骨架与三态绑定表；`Types` 分区用 `InstanceTypeRef` 记录任意具体单态化实例的规范引用。跨文件类型身份与 [`ffi-type-key`](../semantic/09-layout-and-ffi.md#ffi-type-key) 严格同构。

```text
InstanceTypeRef      { TemplateEntityRef, CanonicalGenericArgs[], ForwardModes[], CachedLayoutRef, CachedVTableRef, CachedMemberSymbolRefs[] }
GenericArgRecord     = SingleType(TypeRef) | SingleValue(TypeRef, ValueRef) | ArgPack(GenericArgRecord[])
TemplateHeaderRecord { OwnerDeclRef, TemplateParams[], DefaultArgBodyRefs[], WhereExprBodyRefs[], DefinitionScopeRef, VisibleExtendRefs[], ShapeRef, AstBodyRef }
TemplateShape        { OrderedMemberDeclRefs[], CompletedExpansionRefs[], PendingExpansionRefs[] }
Phase1BindingEntry   { AstNodeOrdinal, BindingStateKind, ResolvedEntityRef | CandidateEntityRefs[] | DeferredLookupInfo(NameStr, HygieneRef, ScopeRef) }
```

**调用方本地单态化与跨包传递规则**

假设包 A 的模块 `a` 定义公开模板 `Box[T]`，包 B 的模块 `b` 实例化了 `a.Box[i32]` 与 `a.Box[b.User]`，并在公开函数 `make` 的返回类型中暴露 `a.Box[b.User]`，包 C 只导入 B：

1. **身份归属定义方，代码生成在调用方**：B 在编译期按 `a.inkmeta` 中的 `TemplateHeaderRecord` + `TemplateAstBody` 在 B 本地实例化 `a.Box[i32]` 和 `a.Box[b.User]`，将用到的方法、虚表和运行期静态字段以 **`linkonce_odr` 符号**发射进 B 的目标码产物（见 [`arch-sema-emission`](semantic.md#arch-sema-emission)）。在 `b.inkmeta` 中，这两个类型**绝不写为归属 `b` 的普通 `NominalTypeDetail`**，而是写为 `InstanceTypeRef(TemplateEntity = a.Box, Args = ...)`。A 的 `.inkmeta` 完全不需要修改。
2. **下游按需复用与复验**：C 读取 `b.make` 的返回类型时，通过 `b.inkmeta` 的依赖表定位 `a.Box` 模板身份并在 `b` 中解析 `b.User`，不会因此使 C 的源码获得 `a` 的导入绑定。仅识别类型身份或传透指针时不触发代码生成；当 C 需要访问字段布局或调用方法时，若 `b.inkmeta` 随附的 `CachedLayoutRef` 等缓存通过了[传递依赖版本复验](#arch-inkmeta-reuse)，可直接复用布局并在 C 需要本地发射代码时生成一致的 `linkonce_odr` 候选定义，否则 C 从 `a.inkmeta` 的模板体重新单态化。
3. **请求模块专属顶层产物**：实例化期间由延迟装饰器按 [`meta-instantiation-output`](../semantic/08-comptime-and-metaprog.md#meta-instantiation-output) 生成的模块顶层声明（如 `@register` 生成的私有 `#[init]` 钩子），作为请求模块 B 自身的 `DeclHeader`（其稳定键带 `0x0C` 宿主实例层）写入 `b.inkmeta` 和 B 的启动钩子表。若 C 也触发了同一模板实例的实例化，即使命中了共享类型布局缓存，C 的 `SemaSession` 仍须检查自身的 `ModuleInstantiationRegistry` 并为 C 登记一份属于 C 的顶层钩子。

**恢复模板定义的三态名称绑定（[`gen-dependent-lookup`](../semantic/07-generics.md#gen-dependent-lookup)）**

| `BindingStateKind` | 序列化内容与实例化恢复行为 |
| --- | --- |
| `ResolvedEntity` | 直接保存定义点已锁定的 `EntityRef`（含 A 内部的私有辅助函数或静态存储），实例化时直接使用，不受调用方同名符号干扰 |
| `CandidateSet` | 查找在定义点已完成、重载因依赖类型尚未决议。保存定义点捕获的 `CandidateEntityRefs[]`（如 `f(i32)` 与 `f(bool)`），代入实参后仅在该固定集合内做重载决议 |
| `DeferredLookup` | 查找结果依赖尚未展开的平铺 `${ ... }` 声明或依赖基类。保存标识符、`HygieneRef`、原词法 `ScopeRef` 及前置 `PendingExpansion` 引用，待实例化展开相应项后在原定义点环境中完成查找 |

---

#### arch-inkmeta-fragments

**代码片段、词法卫生与跨文件诊断起源**

`Fragments` 分区区分尚未求值的 `QuoteTemplate`（对应源码 `quote[Kind] { ... }`）与编译期已构造出的 `ConstructedCodeFragment`（对应 `Code[Kind]` 值）；`Origins` 分区持久化无源码发行时仍可精确定位行列的源文件行表与卫生标记链。

```text
QuoteTemplate           { KindSyntaxBodyRef, FlatQuoteTokens[], InterpolationExprBodyRefs[], OriginRef }
ConstructedCodeFragment { CodeSlotKind, FlatQuoteTokens[], Substitutions[], OriginRef }
FragmentSubstitution    { OwnerFragmentId, SlotIndex, PayloadTypeRef, CapturedValueOrCodeRef }
SourceFileLineTable     { PackageRelPathStr, ByteLength, ContentSha256[32], LineStartByteOffsets[] }
TokenOrigin             { ModuleRef, SourceFileRef, StartByteOffset, EndByteOffset, PrePruneTokenOrdinal, HygieneRef, ParentExpansionOriginRef }
HygieneContext          { OriginModuleEntityRef, IsCallSite, ScopeAndExpansionMarks[] }
```

| 记录 | 持久化细节 |
| --- | --- |
| `QuoteTemplate` | 种类表达式（或上下文推断标记）、分组 [`QuoteToken`](../../src/include/ink/frontend/ast/ast_quote.h) 树、定界符、相邻性位置、原始数值拼写或已解码字符串载荷、插值表达式及每层 `$` 计数，完整保留 [`gen-two-phase`](../semantic/07-generics.md#gen-two-phase) 的延迟解析边界 |
| `ConstructedCodeFragment` | 确定的 `CodeSlotKind`、Token 树、嵌套子片段与已求值捕获的 `FragmentSubstitution[]`。字符串动态名称 `$#(str)` 与按字段/方法身份绑定的成员插值采用不同替换标签，满足 [`meta-quote-splice`](../semantic/08-comptime-and-metaprog.md#meta-quote-splice) |
| `HygieneContext` | 起源模块、词法 `ScopeMark` 链、每次宏/装饰器展开的 `ExpansionMark` 链及 `IsCallSite` 标记。读入会话时由 [`HygieneTable`](comptime.md#arch-sema-quote-hygiene) 映射为本次会话的紧凑 `HygieneId`，严格保持 [`meta-quote-hygiene`](../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene) |
| `SourceFileLineTable` & `TokenOrigin` | 实例化或拼接跨包模板报错时，将 `SourceFileRef` 映射至当前 `SourceManager` 中的虚拟或物理 `SourceId`。即使删除了包 A 的 `.ink` 源码，仍根据 `PackageRelPathStr`、`LineStartByteOffsets[]` 和字节区间精确输出 A 与 B 各自的文件名与行列号（仅省略 A 的源码文本回显行） |

读入时仅在片段真正被拼接到活跃语法槽位时才恢复 `QuoteToken` 序列并交给 [`Parser::parseCodeSlot`](../../src/include/ink/frontend/parser/parser.h)，保留 `$$(...)`、`$$#(...)` 多层转义每次只剥离一层的语义。现有 [`CodeSlotKind`](../../src/include/ink/frontend/ast/ast_common.h) 需补齐 `TemplateParam`、`Type` 与 `Base`，并扩展 `parser_quote.cpp` 支持动态名称及其转义。

---

#### arch-inkmeta-reflection

**装饰器、属性挂载与编译期/运行期反射记录**

同一声明在不同展开阶段的反射骨架共享同一个 `DeclHeader` 引用，通过阶段序号和实例上下文区分视图：

| 查询或机制 | `.inkmeta` 持久化依据 |
| --- | --- |
| [`declShape(T)`](../semantic/08-comptime-and-metaprog.md#meta-expand-order) 与装饰器 `*DeclInfo` 视图 | 从 `TemplateShape` 或具体类型展开阶段骨架读取当时可见的成员与 `StandaloneSyntaxExpr` 类型片段；尚未解析的依赖项保持无值 `optional`，绝不用最终布局反填（见 [`meta-decorator-views`](../semantic/08-comptime-and-metaprog.md#meta-decorator-views)） |
| 装饰器跨包执行 | `DeclHeader` 关联角色、目标掩码、作用域掩码与 `CheckedHirEvalBody`；`Wrap` 装饰器通过 `FunctionDetail.WrapperOriginalDefRef` 关联各层匿名私有原实现，保留 `wrap.originalCall` 与显式改参调用的区别（见 [`meta-decorator-slots`](../semantic/08-comptime-and-metaprog.md#meta-decorator-slots)） |
| 属性挂载 `AppliedAttrRecord` | 按 [`arch-sema-attr-pipeline`](semantic.md#arch-sema-attr-pipeline) 记录原属性声明 `EntityRef`、挂载目标、挂载次序、保留策略与求值状态；未求值的依赖属性存 `StandaloneSyntaxExpr` 实参，已求值属性存 `Values` 分区的规范实参引用与 `ComptimeReadonlySlot` 引用 |
| `AttrInfo.asRecord` | 按 [`meta-reflect-attribute`](../semantic/10-reflection.md#meta-reflect-attribute) 直接引用原挂载的 `ComptimeReadonlySlot`（经中间包转发时保留原挂载身份），绝不从公开字段或 `rawArgs` 逆向拼凑；运行期 Tag 另按 [`attr-runtime-tag`](../semantic/08-comptime-and-metaprog.md#attr-runtime-tag) 引用只读静态符号 |
| `typeInfo(T)` | `NominalTypeDetail` 完整保留私有字段、私有方法、声明宿主、继承来源、虚方法覆写槽与展开后顺序（见 [`meta-reflect-members`](../semantic/10-reflection.md#meta-reflect-members)）；反射枚举与普通名称查找各自从完整声明关系构建视图，不能只遍历公开导出桶 |
| 运行期反射句柄 | 按 [`reflect-runtime`](../semantic/10-reflection.md#reflect-runtime) 与 [`reflect-identity`](../semantic/10-reflection.md#reflect-identity) 在 `Values` 与 `Symbols` 中只记录反射实体身份与只读元数据符号名，运行期物理地址由目标代码产物重定位提供 |

---

#### arch-inkmeta-values

**编译期常量图、静态初值与符号重定位**

`Values` 分区对不可变编译期常量做有向无环驻留存储。将编译期值持久化进 `.inkmeta`（例如供跨包模板实参或 `AttrInfo` 读取）并不代表该值允许物化到运行期内存；运行期物化资格单独由 [`ValueMaterializer`](comptime.md#arch-sema-comptime) 按 [`ct-only-types`](../semantic/08-comptime-and-metaprog.md#ct-only-types) 和 [`ct-materialize`](../semantic/08-comptime-and-metaprog.md#ct-materialize) 判定。

| 记录种类 | 持久化载荷 |
| --- | --- |
| `ConstScalarOrString` | 类型 `TypeRef`、精确多字整数位模式（[`core::IntegerBits`](../../src/include/ink/core/numeric/integer_bits.h) 小端字序列）、IEEE-754 浮点位模式，或指向 `Names` 分区 `Utf8String` / `RawByteBlob` 的引用 |
| `ConstAggregateOrUnion` | 类型 `TypeRef`、按字段/元素顺序排列的子值 `LocalRef[]`。额外显式保存 `union` 的 `ActiveUnionFieldIndex`、`class` 对象的 `DynamicClassTypeRef`、匿名闭包类型与展开后的捕获槽值，严禁保存裸目标内存字节再反猜语义结构 |
| `ConstMetaHandle` | `type` 值（指向 `Types`）、`Code[Kind]`（指向 `Fragments`）、编译期反射结构或 `RuntimeTypeInfoVal(TypeRef)` |
| `ConstSymbolicPtrOrSlice` | 引用目标静态全局/静态字段 `EntityRef`、静态只读字节块或函数入口 `EntityRef`（含可选 `InstanceTypeRef`），显式保存只读权限、切片元素长度与目标布局下的 `i64` 字节子偏移，供 [`GlobalDataEmitter`](codegen.md#arch-codegen-globals) 直接生成符号重定位 |
| `ComptimeReadonlySlot` | 按 [`ct-slot-addressing`](../semantic/08-comptime-and-metaprog.md#ct-slot-addressing) 保存纯编译期只读序列的元素类型、元素值数组、子对象路径、逻辑槽下标与槽内有布局子对象的 `InnerByteOffset` |

编译期活动求值栈帧、临时堆账本、进程内宿主指针与句柄一律不写入 `.inkmeta`。全局变量与运行期静态字段在 `VarDetail` 中分别关联声明类型 `TypeRef`、初始化器 HIR/语法引用、已验证物化结果 `MaterializedValueRef` 及初值依赖项，使 `SemaSession` 能严格区分查询类型、`&G` 取址（仅需 `TypeRef` 与 `SymbolRef`）与读取初值（需 `MaterializedValueRef`）。

---

#### arch-inkmeta-reuse

**原子发布、按需加载、失效复验与核心类接口**

**构建快照与细粒度内容版本**

`PackageManifest` 记录包身份、128 位 `BuildUuid`、工具链与类型键格式版本、目标 `(TargetOS, TargetArch, PointerBits, ByteOrder)`、预处理环境摘要（含 [`ct-preprocess-cond`](../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond) 可观察的 `target.backend`、`build.mode`、`ink.version`、`feature.*`、`config.*`）以及所有直接依赖包的 `(PackageName, BuildUuid)` 和配套目标码文件标识。

- **内容版本（`ItemContentVersion`）**：对每个声明头、函数签名、函数求值体、模板骨架和具体布局分别计算确定性 64 位内容哈希/单调版本。稳定声明路径不能代替内容版本。
- **原子发布**：`InkMetaSerializer` 先采用两遍登记（第一遍为所有可达声明与规范类型预留 `LocalRef` 槽位以打破指针递归环，第二遍序列化正文并填充交叉引用），核对所有非空引用和配套目标文件标识后，由 [`InkMetaContainerWriter::writeAtomicallyToFile`](inkmeta-format.md#arch-inkmeta-format) 写入同目录临时文件并原子重命名替换。构建失败时保留旧快照；已打开旧快照的并发读者不受新写入影响。

**加载与依赖复验**

| 加载场景 | 核对与处理规则 |
| --- | --- |
| 用源码增量重编包 A，尝试复用上次缓存 | 核对 A **本次**的全部编译输入（含 `target.backend` 切换导致的预处理裁剪变化）。沿 `Dependencies` 反向边使内容版本变化、未命中名称探测结果变化（如新增同名声明或子模块）或外部文件 SHA-256 变化的查询及对应目标码一并失效 |
| 包 B 导入已发布的依赖包 A | 核对 A 的语义版本、目标布局 ABI 与类型键版本兼容性。实例化 A 的模板时始终使用 A 发布时已裁剪固化的 `TemplateAstBody`，不以 B 的预处理宏重裁 A。按 [`ffi-aot-vm-boundary`](../semantic/09-layout-and-ffi.md#ffi-aot-vm-boundary)，A 为 AOT 而 B 为 InkVM（同 OS/Arch ABI）时允许合法跨端导入 |

1. **解析全局包依赖图**：登记模块前核对整个编译会话中同一规范模块路径必须解析到唯一包来源与同一 `BuildUuid`。若 B 和 C 分别依赖包 A 的两个不兼容构建且无法统一重编，立即报告两条依赖路径与构建冲突，禁止按加载先后覆盖或篡改 `TypeKey`。
2. **两阶段恢复声明与类型**：恢复模块树和 `NameBucket` 索引；解码互相引用的指针递归类型时，先在会话 `TypeTable` 中预留名义 `TypeId` 并写入映射表，再解码字段与方法签名。
3. **无源码外部文件基准**：`SourceFileLineTable` 记录原包名与包内相对路径。B 首次实例化 A 的模板并触发 `readFile("cfg.json")` 时，导入方通过构建系统提供的包资源根映射回 A 原文件所在目录执行 [`ct-limits-io`](../semantic/08-comptime-and-metaprog.md#ct-limits-io) 沙箱检查；缺少 A 的资源根映射时直接报资源定位错误，严禁回退读取 B 目录下的同名文件。
4. **事务性失败回滚**：读取或复验途中发现记录损坏或版本失配时，丢弃本次查询尝试新产生的临时绑定、实例、钩子登记和诊断告警，能从源码可靠重建时回退重算，否则报告包名、分区与记录偏移错误；严禁把元数据读取失败当作“名称不存在”“`where` 约束为假（SFINAE）”或“空代码片段”。

**`.inkmeta` 序列化器与加载器核心类**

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

    struct PackageResourceRootMap
    {
            std::unordered_map<std::string, std::string> PackageNameToDirectory;
    };

    class PackageMetadataStore final
    {
        public:
            static std::expected<std::unique_ptr<PackageMetadataStore>, MetaError> loadFromFile(std::string_view FilePath, sema::SemaSession& Session, const PackageResourceRootMap& ResourceRoots);

            std::string_view packageName() const noexcept;
            std::span<const std::uint8_t, 16> buildUuid() const noexcept;
            InkMetaContainerReader& container() noexcept;

            std::expected<hir::DefId, MetaError> resolveEntityRef(const EntityRef& Ref);
            std::expected<hir::TypeId, MetaError> decodeOrGetType(LocalRef TypeRecordRef);
            std::expected<hir::ConstValId, MetaError> decodeOrGetConstVal(LocalRef ValueRecordRef);
            std::expected<const sema::TemplateSkeleton*, MetaError> decodeOrGetTemplateSkeleton(LocalRef TemplateRecordRef, hir::DefId TemplateDef);
            std::expected<const hir::HirFuncBody*, MetaError> decodeOrGetHirEvalBody(LocalRef BodyRecordRef, hir::DefId OwnerDef, const hir::MonomorphKey* Instance);

        private:
            sema::SemaSession& Session;
            std::unique_ptr<InkMetaContainerReader> Reader;
            std::string PackageName;
            std::array<std::uint8_t, 16> BuildUuid{};
            std::vector<PackageMetadataStore*> ResolvedDependencies;
            std::unordered_map<std::uint32_t, hir::DefId> LocalDeclToSessionDef;
            std::unordered_map<std::uint32_t, hir::TypeId> LocalTypeToSessionType;
            std::unordered_map<std::uint32_t, hir::ConstValId> LocalValToSessionVal;
            std::unordered_map<std::uint32_t, const hir::HirFuncBody*> DecodedHirBodies;
    };

    class InkMetaModuleProvider final : public sema::ModuleInterface
    {
        public:
            InkMetaModuleProvider(PackageMetadataStore& Store, sema::ModuleId AssignedId, LocalRef ModuleRecordRef, std::string CanonicalPath);

            sema::ModuleId moduleId() const noexcept override;
            std::string_view canonicalPath() const noexcept override;
            bool isLoadedFromMetadata() const noexcept override;

            std::span<const hir::DefId> lookupExportedDecls(core::Name SymbolName) override;
            bool hasPrivateOrUnimportableDecl(core::Name SymbolName) override;
            std::optional<sema::ModuleId> probeChildModule(core::Name Segment) override;
            std::span<const hir::DefId> visibleExtensions() override;

            const sema::SemDeclHeader* loadDeclHeader(hir::DefId Def) override;
            const sema::TemplateSkeleton* loadTemplateSkeleton(hir::DefId TemplateDef) override;
            const hir::HirFuncBody* loadEvaluatableBody(hir::DefId FuncDef, const hir::MonomorphKey* Instance) override;

        private:
            bool ensureNameIndexLoaded();

            PackageMetadataStore& Store;
            sema::ModuleId AssignedModuleId;
            LocalRef ModuleHeaderRef;
            std::string CanonicalModulePath;
            bool NameIndexDecoded = false;
            std::unordered_map<core::Name, std::vector<hir::DefId>> ExportBuckets;
            std::unordered_set<core::Name> PrivateOrHookNames;
    };

    class InkMetaSerializer final
    {
        public:
            InkMetaSerializer(sema::SemaSession& Session, const sema::ReachabilityCollector& Reachability, const sema::ComptimeEvaluator& Evaluator);

            std::expected<void, MetaError> emitPackageMetadata(std::string_view PackageName, std::span<const sema::ModuleId> PackageModules, std::span<const hir::HirModule* const> HirModules, std::string_view OutputInkMetaPath);

        private:
            LocalRef internString(std::string_view Text);
            LocalRef internBlob(std::span<const std::uint8_t> Data);
            void reserveAllReachableDeclsAndTypes(std::span<const sema::ModuleId> PackageModules);
            LocalRef encodeType(hir::TypeId Type);
            LocalRef encodeConstValue(hir::ConstValId Value);
            LocalRef encodeTemplateAstBody(const sema::TemplateSkeleton& Skeleton);
            LocalRef encodeCheckedHirEvalBody(const hir::HirFuncBody& Body);

            sema::SemaSession& Session;
            const sema::ReachabilityCollector& Reachability;
            const sema::ComptimeEvaluator& Evaluator;
            InkMetaContainerWriter Writer;
            std::unordered_map<std::string, LocalRef> StringTable;
            std::unordered_map<std::uint64_t, LocalRef> DeclRefMap;
            std::unordered_map<std::uint32_t, LocalRef> TypeRefMap;
            std::unordered_map<std::uint32_t, LocalRef> ValueRefMap;
    };

    class InkMetaDependencyVerifier final
    {
        public:
            InkMetaDependencyVerifier(sema::SemaSession& Session, const PackageResourceRootMap& ResourceRoots);

            bool verifyTargetAndPreprocCompatibility(const PackageMetadataStore& Store, bool IsSamePackageIncrementalReuse);
            bool verifyCachedQueryDependencies(const PackageMetadataStore& Store, LocalRef QueryDepRecordRef);
            bool verifyExternalFileDependencies(const PackageMetadataStore& Store, std::span<const LocalRef> FileDepRefs);

        private:
            sema::SemaSession& Session;
            const PackageResourceRootMap& ResourceRoots;
    };
} // namespace ink::inkmeta
```

---

#### arch-inkmeta-checks

**建议的验收场景**

对同一组包，分别从源码和已发布元数据编译依赖方。使用独立会话并交换依赖的加载顺序，比较绑定、类型键、各处诊断位置、展开结果、符号引用和运行结果。分别统计读取的索引与解码的记录正文。容器损坏用例另见[格式验收](inkmeta-format.md#arch-inkmeta-format)。

| 场景 | 可观察结果 |
| --- | --- |
| B 仅在运行期调用无默认参数的 `add`，再改为编译期调用可求值的同一函数 | 前者不解码 `add` 的 `CheckedHirEvalBody`，后者按需解码并可求值，两者都不解码无关 `TemplateAstBody` |
| A 的 `foo` 以私有 `helper()` 为默认值，B 分别省略和显式传值 | 两种调用均链接运行成功，仅前者调用 `@a.helper`。B 直接按名调用它时报可见性错误。另测缺少入口时的[链接和加载诊断](../VM-Linker.md#linkonceodr) |
| C 分别通过 B 的 `make` 和显式导入 A、B 得到 [`a.Box[b.User]`](#arch-inkmeta-template) | 两种路径所得 `TypeKey` 完全相同。A 的发布文件保持不变 |
| B、C 独立实例化同一带可写静态字段的类型，再链接执行 | B 写入后 C 能读到该值，取址相同（`linkonce_odr` 合并生效）。改为另一组类型实参时存储独立。若同一实例布局冲突，拒绝链接或加载 |
| 两个请求模块复用 [`meta-instantiation-output`](../semantic/08-comptime-and-metaprog.md#meta-instantiation-output) 中带 `@register` 的同一实例 | 两个模块各有自己的私有钩子，同模块重复请求不重复登记 |
| 交换 [`choose`](../semantic/07-generics.md#gen-dependent-lookup) 两个实例的请求顺序并重复请求 | `choose[true]()` 和 `choose[false]()` 分别为 `2`、`1`，定义点的 `DeferredLookup` 记录不变 |
| 在 [`g[T]`](#arch-inkmeta-template) 的调用模块另声明同名 `f` | `g` 的候选集仍来自定义点 `CandidateSet`，`i32` 和 `bool` 两次代入各选中对应重载 |
| 普通函数的语句级 `comptime` 块在展开时调用 `compileWarning`，导入后在编译期调用该函数两次 | `CheckedHirEvalBody` 不含已执行完的语句级展开块，两次调用均不重新执行该块，使用点快照不变 |
| 将 [`meta-quote-hygiene`](../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene) 的 `helper` 片段经中间包转发，展开点也有同名函数 | 裸名称仍绑定到原定义。改用按字符串生成的动态名称时，按相应展开点查找 |
| 从缓存读取 [`meta-reflect-attribute`](../semantic/10-reflection.md#meta-reflect-attribute) 的定义骨架及多个实例 | 未求值状态不被实例覆盖。复制含用户数据的 `AttrInfo` 后仍能访问同一 `ComptimeReadonlySlot` 记录 |
| 依次恢复 `TemplateParam`、`Type`、`Base` 片段及含 `$$#(...)` 的嵌套片段 | 解析入口与源码一致，转义每层只剥离一次，未命中的分支不解析片段内部语法 |
| A 的静态初值由 `readFile` 决定。首次文件缺失，随后创建并改变初值 | `InkMetaDependencyVerifier` 使旧值及对应代码产物失效。重建后 B 的静态初始化器和运行期代码读取 A 的同一公开、无内部可变性的全局 `const`，结果一致。不能重建时拒绝混用 |
| B 首次实例化 A 的模板时读取相对路径，两包各有同名文件 | 使用 A 的原文件目录基准。缺少资源根映射时报告定位失败，不能读取 B 的同名文件 |
| A 用 AOT 编译，B 用 InkVM 编译，两者 ABI 兼容。再改用 InkVM 重编含后端条件的 A | 导入时保留 A 已选分支，重编 A 时重新检查裁剪结果 |
| B 与 C 依赖同一路径下无法统一的两个构建 | 报告冲突的两条依赖路径，反向加载时仍失败 |
| 先将共享静态字段写为非初值，再加载提供兼容副本的另一后端模块 | 地址和现值不变。同一可取址函数实例的同类型指针判等，类型描述符可异址 |
| 并发读者已打开旧快照，写入新产物途中失败 | 旧快照仍可完整读取。后续成功原子发布时，新读者不能读到新旧混合的文件 |
| 删除 A 的源码，在 B 中触发 A 模板活跃分支内的语义错误 | 依据 `SourceFileLineTable` 正确报告两个文件各自的行列，不把 A 的位置标在 B 的源码上 |
| 登记钩子并产生告警后，读取下一次调用所需的候选记录时才发现损坏 | 不能改选其他候选。源码重试成功后仅登记一次钩子，告警不重复 |
