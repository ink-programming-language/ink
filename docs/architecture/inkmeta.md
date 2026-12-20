# `.inkmeta` 包级语义元数据

### arch-inkmeta

**独立编译与模块查询** `[OPEN]`

编译包 B 时，`ModuleInterface` 按模块查询依赖包 A 的 `.inkmeta`。源码和元数据提供相同的查询结果类型。B 按需读取模板体、可求值函数体和元编程片段，无需合并 A 的语法树。链接器另行接收目标代码或 InkVM 模块。

同一套记录支持[两种使用方式](#arch-inkmeta-reuse)。增量编译判断哪些查询可以复用，独立发行时导入方还须能在没有 A 源码的情况下恢复接口。包边界见 [`basic-module-cycle`](../semantic/01-basic-concepts.md#basic-module-cycle)，会话内身份与查询职责见 [`arch-sema-session`](semantic.md#arch-sema-session)。本文描述目标设计，当前实现进度见[项目说明](../../README.md)。

假定包 A 中的 `a.math` 公开了下列声明，包 B 中的模块写了 `import a.math as m;`。下表列出索引就绪后各项查询读取的主要记录，实际加载范围还包括它们引用的依赖。

| B 中的使用 | 从 A 读取 | B 本次完成的工作 |
| --- | --- | --- |
| 在运行期调用无默认参数的普通函数 `m.add(1, 2)` | 同名候选、签名、相关属性和符号 | 决议重载并引用已编译入口，无需解码 `add` 的函数体 |
| 访问具体类型 `m.Point` 的字段 | 类型、成员声明和目标布局 | 检查访问权限，取得字段位置 |
| 首次实例化 `m.choose[true]()` | 模板头、定义环境及选中模板的定义体 | 完成代换、展开和检查，按需生成实例代码 |
| 用 A 中的生成器构造 `Code[Kind]` | 可求值函数体、引用的常量、代码片段和词法起源 | 在当前求值上下文中执行生成器，将结果插入目标语法位置 |

[分区](#arch-inkmeta-container) · [记录身份](#arch-inkmeta-identity) · [模块接口](#arch-inkmeta-interface) · [发布范围](#arch-inkmeta-bodies) · [泛型](#arch-inkmeta-template) · [代码片段](#arch-inkmeta-fragments) · [装饰器与反射](#arch-inkmeta-reflection) · [编译期值](#arch-inkmeta-values) · [发布与复用](#arch-inkmeta-reuse) · [验收](#arch-inkmeta-checks)

#### arch-inkmeta-container

**逻辑分区与查询入口**

每个包的记录按下表组织。[容器格式](inkmeta-format.md#arch-inkmeta-format)负责分区定位、记录索引与结构校验。

| 分区 | 主要记录 | 读取入口 |
| --- | --- | --- |
| `Manifest` | 包身份、构建标识、工具链与语义版本、目标和构建输入、依赖包、资源基准和配套代码产物标识 | 打开包、检查适用性 |
| `Modules` | 模块路径树、模块目录、导入边和各模块的索引根 | 解析导入 |
| `Names` | 字符串、作用域内的同名声明列表、成员和扩展索引 | 名称查找 |
| `Decls`、`Types` | 声明头、签名、规范类型、实例引用和成员关系 | 绑定、类型检查、反射 |
| `Layouts`、`Symbols` | 布局、分派表、入口、链接声明、共享定义的校验信息和初始化钩子 | 访问存储、代码生成、链接检查 |
| `Templates`、`Bodies` | 模板骨架、语法子树、已确定的绑定、待展开项和可求值函数体 | 实例化、默认实参、编译期调用 |
| `Fragments`、`Origins` | 代码片段、插值、词法上下文、展开路径和诊断位置 | 片段构造、拼接、诊断 |
| `Attributes`、`Values` | 属性挂载、常量图、静态初值和符号引用 | 属性查询、求值、物化 |
| `Dependencies` | 查询和代码产物的输入、结果版本、外部文件依赖和复验依据 | 导入和增量复用 |

下列逻辑记录从模块索引定位到声明。`Decl.DetailRef` 按声明种类指向函数、类型定义或变量等详细记录。

```text
Module    { Path, Imports, ScopeRef, NameIndex, ExtensionIndex, StartupRefs }
NameEntry { ScopeRef, Name, CandidateRefs }
Decl      { Identity, OwnerRef, Kind, Name, Visibility, Order, OriginRef, AttrRefs, DetailRef, TemplateRef, SymbolRef }
Function  { SignatureRef, HasBody, EvalBodyRef }
Signature { Receiver, Parameters, Result, Abi, Flags }
Parameter { Name, Mode, TypeRef, TypeSyntaxRef, DefaultExprRef, Flags }
Type      { Kind, Definition, Members, Bases, Interfaces, LayoutRef }
Definition = Structural(Arguments) | DeclRef | InstanceRef
```

`Definition` 按类型种类记录结构类型的构造参数、名义声明或具体实例。名称索引只返回候选引用。重载筛选按需读取签名，选中后再取符号。函数体和片段通过单独的引用访问。

#### arch-inkmeta-identity

**记录引用与身份恢复**

| 范围 | 定位与恢复 |
| --- | --- |
| 文件内记录 | 按 [`LocalRef`](inkmeta-format.md#arch-inkmeta-format) 定位。解码结果以文件所属的构建和本地引用为索引 |
| 原始声明 | 用所属包、规范模块路径和声明路径定位。所属包可为本包或 `Manifest` 中的依赖项。核对依赖后查定义方索引，使用方的导入别名不写入路径 |
| 具体实例 | 分别解析模板声明和每个实参，按[实例引用](#arch-inkmeta-template)恢复。存放实例记录的包可以与模板定义包不同 |
| 当前会话 | 为已解析的模块、声明和类型分配[本地索引](semantic.md#arch-sema-session)。来自不同文件的同一实体共用身份 |

声明记录保留词法宿主、种类、名称、原始位置和所属实例及展开位置，用于区分重载、局部类型、匿名闭包与生成声明。字段、形参等可由宿主和相应列表中的位置定位。跨单元类型使用 [`ffi-type-key`](../semantic/09-layout-and-ffi.md#ffi-type-key)。`Origins` 必须保留**条件裁剪前**的 Token 序号。尚依赖实参的类型只保存语法与绑定。

跨包转发属性、片段或只读存储时，保留原记录的归属和定位信息。可用原包的构建标识与该文件内的 `LocalRef` 回指，或在重建后按原宿主、实例、展开阶段、记录种类和序号重新定位。定义方重建后不得沿用旧文件序号。无法验证新旧记录对应关系时，[使依赖失效](#arch-inkmeta-reuse)。例如，同一目标两次挂载参数相同的可重复属性。经中间包复制第二项的视图，仍须指向原来的第二次挂载。

文件不含宿主地址、C++ 对象内存映像或依赖上次会话编号的引用。实体身份相同仍须检查[内容版本](#arch-inkmeta-reuse)。

#### arch-inkmeta-interface

**模块接口、类型和链接信息**

模块分别索引供导入的名称、定义方查找环境和链接需要的声明。三者引用同一批声明。读取私有成员的元数据不会授予访问权限。公开签名涉及私有类型的合法性由 [`basic-vis-consistency`](../semantic/01-basic-concepts.md#basic-vis-consistency) 决定。

| 记录 | 需要保存的信息 | 消费方依据 |
| --- | --- | --- |
| 模块与作用域 | 规范路径、叶文件或目录入口、子模块候选、作用域父链、绑定生效位置、别名和导入目标。名称索引保留仅有私有声明、不可导入钩子与名称不存在的区别 | [`basic-module-path`](../semantic/01-basic-concepts.md#basic-module-path)、[`basic-module-import-conflict`](../semantic/01-basic-concepts.md#basic-module-import-conflict) |
| 声明头 | 身份、种类、宿主、可见性、展开后顺序、源码范围、属性、签名及可选的体引用 | [`basic-decl-order`](../semantic/01-basic-concepts.md#basic-decl-order)、[`basic-vis-default`](../semantic/01-basic-concepts.md#basic-vis-default) |
| 函数签名 | 接收者、形参顺序和名称、匿名位、类型、传递模式、参数包、默认表达式引用、返回类型、调用阶段、ABI 和变参信息 | [`call-overload-viable`](../semantic/04-calls-and-lifecycle.md#call-overload-viable)、[`ffi-abi`](../semantic/09-layout-and-ffi.md#ffi-abi) |
| 类型与成员 | 类型种类、构造参数、别名目标、基类和接口、字段与静态成员、枚举判别值、方法与协议入口、闭包捕获槽。保留声明来源和可供反射的顺序 | [`meta-reflect-comptime`](../semantic/10-reflection.md#meta-reflect-comptime)、[`meta-reflect-signature`](../semantic/10-reflection.md#meta-reflect-signature)、[`closure-type-anon`](../semantic/04-calls-and-lifecycle.md#closure-type-anon) |
| 扩展与语言项 | 扩展的定义模块、目标模式、约束与成员索引，Prelude 层级和已验证的语言项绑定 | [`extend-methods`](../semantic/06-oop-and-interfaces.md#extend-methods)、[`arch-sema-core-items`](semantic.md#arch-sema-core-items) |
| 具体布局与分派 | 尺寸、对齐、字段偏移、表示方式、枚举底层类型、虚表槽与覆写关系、接口索引与实现、生命周期入口。区分无布局、待实例化和已有布局 | [`ffi-aot-vm-boundary`](../semantic/09-layout-and-ffi.md#ffi-aot-vm-boundary)、[`layout-type-desc`](../semantic/09-layout-and-ffi.md#layout-type-desc)、[`arch-sema-construction`](semantic.md#arch-sema-construction) |
| 链接与启动 | 符号种类、机器链接属性、FFI 方向、基础名、目标修饰名、完整类型、全局只读性、分配器声明和共享定义的身份与校验依据。保存钩子的模块、优先级和顺序，区分启动依赖与查询依赖 | [`arch-sema-emission`](semantic.md#arch-sema-emission)、[`ffi-shared-definition`](../semantic/09-layout-and-ffi.md#ffi-shared-definition)、[`mem-new-delete`](../semantic/03-memory-and-ownership.md#mem-new-delete)、[`basic-init-order`](../semantic/01-basic-concepts.md#basic-init-order) |

例如，若包根模块 `a` 有私有声明 `item`，同时存在子模块 `a.item`，`from a import item;` 应报告歧义。若索引只收录公开声明，导入方会错误地选中子模块。消歧只需查询名称摘要，无需读取私有声明体。

#### arch-inkmeta-bodies

**发布范围与函数体**

写入方从模块接口、链接记录和跨包可查询的声明出发，沿类型、表达式、绑定和可执行操作收集依赖。包内共享记录，包外引用已发布的依赖。动态名称或未展开分支使候选范围无法收窄时，保守保留相应作用域的查找信息和可能需要的定义，不提前检查未命中的分支。

| 用途 | 写入方保留的内容 |
| --- | --- |
| 普通运行期调用 | 声明和入口。可省略的形参另存[默认表达式](../semantic/04-calls-and-lifecycle.md#call-overload-viable)、原绑定和定义环境。其他包生成的调用涉及私有依赖时，按 [`arch-sema-emission`](semantic.md#arch-sema-emission) 保留可达符号 |
| 模板实例化 | 模板签名、约束、定义体和嵌套声明。泛型类型按 [`gen-two-phase`](../semantic/07-generics.md#gen-two-phase) 覆盖实例化时须检查的成员，包括未被调用的非模板方法 |
| 跨包求值 | 生成器、装饰器、普通函数和闭包的可求值体，以及显式和隐式调用依赖，包括构造、拷贝、析构和可能的分派目标 |
| 骨架和片段查询 | 单独保存 [`meta-decorator-views`](../semantic/08-comptime-and-metaprog.md#meta-decorator-views) 可观察的语法，如形参列表、返回类型、字段默认值、判别值表达式及基列表。已有规范类型时仍可取回原片段 |

**求值体的发布边界。** 源码包与发行包采用相同的导出范围。对可跨包调用、带 Ink 定义体的普通函数和方法，排除 [`ct-materialize`](../semantic/08-comptime-and-metaprog.md#ct-materialize) 指定的 `#[linkImport]` 和外部 ABI 后，发布可求值体或能生成它的模板定义。递归保留跨包求值所需的私有依赖。即使目前只观察到运行期调用，也不能省略求值体。某次求值实际走过的路径只用于复验该次结果。

`Function.HasBody` 记录源码是否有定义体。`Decl.TemplateRef` 定位模板定义，`Function.EvalBodyRef` 定位可直接执行的求值体。没有可求值定义时按上述语言规则判定调用资格。应发布而缺失的定义或悬空引用属于元数据错误，不能据此淘汰候选。

`Body` 记录宿主、用途、处理阶段、根节点、按语法顺序引用的局部节点、词法作用域和绑定表。文件持有名称及字面量载荷，解码无需原模块的完整 AST 或后端 IR。延迟处理的内容以可独立解码的子树保存。已检查的普通函数保存展开后的可执行内容或等价的展开结果引用，包括[各使用点的值快照](../semantic/08-comptime-and-metaprog.md#ct-var-scope)。加载或多次调用时不重跑已完成的[语句级展开](../semantic/08-comptime-and-metaprog.md#ct-eval-forms)。

#### arch-inkmeta-template

**模板定义与实例**

`TemplateDeclRef` 引用模板原声明，包含外层宿主的实例上下文。`CanonicalArgs` 按形参顺序保存 `GenericArg`，类型实参可以递归引用其他实例。跨文件表示沿用 [`ffi-type-key`](../semantic/09-layout-and-ffi.md#ffi-type-key) 的声明路径、规范实参和转发模式。

```text
InstanceRef { TemplateDeclRef, CanonicalArgs, ForwardModes }
GenericArg  = Element | Pack(Element[])
Element     = TypeRef | TypedValueRef
Template    { DeclRef, Parameters, Defaults, Constraints, DefinitionScope, ShapeRef, BodyRef }
Shape       { OrderedItems, CompletedExpansions, PendingExpansions }
Binding     { NodeRef, ResolvedEntity | CandidateSetRef | DeferredLookup }
Expansion   { OriginRef, TargetList, InsertionPoint, InputRefs, ProductRefs }
```

假设 A 的模块 `a` 定义公开模板 `Box[T]`，B 的模块 `b` 定义公开类型 `User`，其公开函数 `make` 返回 `a.Box[User]`。C 只导入 B 时，按如下方式恢复返回类型。

1. B 在返回类型中记录 `InstanceRef(a.Box, [b.User], [])`。C 经 B 的依赖表解析 A 的模板，另在 B 中解析实参。A 无需收录该实例，C 也不会因此获得对 `a` 的源码导入绑定。
2. C 按[规范单态化键](../semantic/07-generics.md#gen-packs-and-value-params)查找或登记该类型。读取类型身份本身不触发新的代码发射。需要实例内容时，可复用 B 随附且通过[复验](#arch-inkmeta-reuse)的结果，否则由模板和实参恢复。
3. 只有实际触发实例化的使用点才按 [`meta-instantiation-output`](../semantic/08-comptime-and-metaprog.md#meta-instantiation-output) 登记产物。缓存需保留可在请求模块恢复的声明、起源和顺序，命中时仍检查[模块登记表](semantic.md#arch-sema-session)。需要生成代码时按 [`arch-sema-emission`](semantic.md#arch-sema-emission) 处理。

**恢复模板定义。** 保留各类形参及其包、模板定义处的导入、Prelude、[可见扩展](../semantic/06-oop-and-interfaces.md#extend-methods)与各使用点的作用域。按 [`gen-dependent-lookup`](../semantic/07-generics.md#gen-dependent-lookup) 区分三种绑定。

| 状态 | 恢复方式 |
| --- | --- |
| 实体已确定 | 直接引用原声明 |
| 查找已完成，重载尚未决议 | `CandidateSetRef` 引用定义点的候选集。如 `g[T](x: T)` 内的 `f(x)` 已查得 `f(i32)` 和 `f(bool)`，代入后仅在此集合中筛选 |
| 查找依赖未展开项 | `DeferredLookup` 保存名称或名称表达式、原使用位置及相关展开项。如 `choose` 中的 `return x` 仍依赖此前的平铺声明 |

按 [`gen-deduction`](../semantic/07-generics.md#gen-deduction) 和 [`gen-two-phase`](../semantic/07-generics.md#gen-two-phase) 处理模板头与候选。骨架只读，已完成的定义点展开直接引用产物。待展开项保留输入和插入位置，按 [`meta-expand-order`](../semantic/08-comptime-and-metaprog.md#meta-expand-order) 展开和校验。实例内部按原节点与展开路径区分各轮的成员、绑定和类型结果。

#### arch-inkmeta-fragments

**代码片段与词法起源**

`Fragments` 区分尚待求值的 `QuoteExpr` 与已经构造的 `Code[Kind]`。前者需要恢复构造过程，后者需要恢复构造结果。两者都可引用 `Origins` 中的来源记录。

```text
Quote        { KindExprRef, TokenTreeRef, InterpolationRefs, OriginRef }
Code         { Kind, ItemRefs, SubstitutionRefs, OriginRef }
Substitution { OwnerRef, Index, PayloadRef }
Origin       { ModuleRef, FileRef, SourceRange, TokenOrdinal, ContextRef, ParentExpansionRef }
Context      { OriginModuleRef, ScopeMarks, ExpansionMarks, IsCallSite }
```

| 记录 | 持久化内容 |
| --- | --- |
| `QuoteExpr` | 种类表达式或推断它的上下文、分组 Token、定界符、原始拼写或字面量载荷、相邻关系、插值表达式及每层 `$` 的数量。保留 [`gen-two-phase`](../semantic/07-generics.md#gen-two-phase) 规定的延迟解析边界 |
| `Code[Kind]` | 片段种类、按序排列的语法项、嵌套片段和已捕获的替换值。保留片段内各项的边界和表达式分组 |
| 插值与动态名称 | `$(...)`、`$(...)...`、`$#(...)` 的种类、所属片段与替换项序号。载荷引用保留类型，供 [`meta-quote-splice`](../semantic/08-comptime-and-metaprog.md#meta-quote-splice) 区分单个片段与片段序列。字符串名称与按身份绑定的成员使用不同记录 |
| 词法上下文 | 每个标识符的起源模块、词法作用域链、展开标记链和定义点或调用点标记。嵌入的子片段引用自己的上下文，保留 [`meta-quote-hygiene`](../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene) 所需的来源 |
| 位置与诊断 | 模块内文件标识、源码范围、行映射、原始 Token 位置及父展开记录。实例化和拼接时追加使用位置，可同时报告定义位置、生成位置和本次调用位置 |

读入时按 [`arch-sema-quote-hygiene`](comptime.md#arch-sema-quote-hygiene) 重建标记和插值归属，保留 `$$(...)`、`$$#(...)` 等转义的剩余层数。已构造片段直接复用替换值。仅在需要解析时恢复 [`QuoteToken`](../../src/include/ink/frontend/ast/ast_quote.h)，交给 [`parseCodeSlot`](../../src/include/ink/frontend/parser/parser.h)。现有 [`CodeSlotKind`](../../src/include/ink/frontend/ast/ast_common.h) 还需补齐 `TemplateParam`、`Type` 和 `Base`，并扩展 [`quote` 解析器](../../src/lib/frontend/parser/parser_quote.cpp)以支持动态名称及其转义。

**跨文件诊断。** 主诊断与每条关联位置分别由 `FileRef` 映射至本次会话的 `SourceId`。缺少原文或源码版本不符时，根据保存的文件名、行起始字节表和范围输出行列，省略正文预览。现有[源码管理器](../../src/include/ink/core/source/source_manager.h)和[诊断格式化器](../../src/lib/core/diagnostic/diagnostic_formatter.cpp)需支持仅有行表的文件及来自不同文件的关联位置。

#### arch-inkmeta-reflection

**装饰器、属性与反射**

同一声明的不同视图共享声明引用。恢复时另行区分展开阶段、具体实例和查询宿主。

| 查询 | 恢复依据 |
| --- | --- |
| [`declShape(T)`](../semantic/08-comptime-and-metaprog.md#meta-expand-order) 和装饰器的声明视图 | 从指定展开阶段的骨架取得可见项、类型语法和已解析部分。待定项保留缺值状态，不能用最终布局反填，见 [`meta-decorator-views`](../semantic/08-comptime-and-metaprog.md#meta-decorator-views) |
| 装饰器执行 | 记录声明目标、角色、适用范围、挂载顺序、实参和可求值体。按 [`meta-decorator-slots`](../semantic/08-comptime-and-metaprog.md#meta-decorator-slots) 关联各层 `Wrap` 的私有原实现、接收者和形参槽，保留原调用与显式传参的区别 |
| 属性挂载 | 按 [`arch-sema-attr-pipeline`](semantic.md#arch-sema-attr-pipeline) 关联属性声明、所属目标、挂载次序、记录类型、保留策略和求值状态。保留 [`attr-model`](../semantic/08-comptime-and-metaprog.md#attr-model) 所需的原属性声明身份，未求值项保留实参语法，已求值项引用标准化实参或本次挂载的只读记录 |
| `AttrInfo.asRecord` | 按 [`meta-reflect-attribute`](../semantic/10-reflection.md#meta-reflect-attribute) 保存可空的[原挂载记录引用](#arch-inkmeta-identity)，不能从公开字段或 `rawArgs` 猜测。运行期 Tag 另按 [`attr-runtime-tag`](../semantic/08-comptime-and-metaprog.md#attr-runtime-tag) 处理 |
| `typeInfo(T)` | 保留 [`meta-reflect-members`](../semantic/10-reflection.md#meta-reflect-members) 所需的私有成员、声明宿主、继承来源、覆写关系与顺序。成员查找和反射枚举各自从声明关系构造视图，不能直接遍历公开导出表 |
| 运行期反射 | 根据 [`reflect-runtime`](../semantic/10-reflection.md#reflect-runtime) 选择具体实例的发射内容，以 [`reflect-identity`](../semantic/10-reflection.md#reflect-identity) 指定的实体组合恢复句柄身份。仅在文件中保留记录引用和符号，运行期地址由对应代码产物提供 |

#### arch-inkmeta-values

**编译期值、静态初值与重定位**

建议用 `Value { TypeRef, Kind, Payload }` 表示可恢复的值，重复引用指向同一条记录。将编译期值保存到文件并不意味着它可以进入运行期存储。运行期物化单独遵循 [`ct-only-types`](../semantic/08-comptime-and-metaprog.md#ct-only-types) 和 [`ct-materialize`](../semantic/08-comptime-and-metaprog.md#ct-materialize)。

| 值或引用 | 表示方式 |
| --- | --- |
| 标量和字符串 | 保留类型、精确数值或位模式、字节长度与内容。未定型数字保留推导所需的精度 |
| 聚合值 | 按分量引用子值。另保留联合体活跃字段、类的动态类型、匿名闭包类型与捕获槽。避免从目标内存字节猜测这些信息 |
| `type`、代码和编译期反射值 | 引用类型、片段、声明、实例或属性记录。待求值的表达式保存在语法子树中，与已经得到的值分开 |
| 静态存储、切片和函数入口 | 用符号或只读数据记录标识来源，保留访问权限、视图范围和所属实例。有目标布局的存储记录字节偏移，重定位按 [`arch-sema-hir-hooks`](semantic.md#arch-sema-hir-hooks) 生成 |
| 纯编译期只读存储 | 按 [`ct-slot-addressing`](../semantic/08-comptime-and-metaprog.md#ct-slot-addressing) 保留同一底层序列、子对象路径和槽下标。槽内有布局的子对象另存[内部字节偏移](comptime.md#arch-sema-comptime) |

编译期求值帧、临时分配账本、进程内指针及解释器句柄不写入文件。可重建的只读记录按逻辑身份重新分配。结果不能完整恢复时，按[失效流程](#arch-inkmeta-reuse)在原上下文重建生成它的查询。例如，生成器返回后，其形参槽已消失，不能在拼接处重新执行引用该形参的插值。

对需要静态初值的存储，声明类型、初始化器、已验证的值和依赖分别可查，便于 [`arch-sema-session`](semantic.md#arch-sema-session) 区分查询类型、取址与读取初值。缓存命中后不再次构造已经物化的对象。

#### arch-inkmeta-reuse

**发布、加载与失效**

**构建和版本。** `Manifest` 记录包身份、工具链及语义版本、输入、目标布局、ABI、类型键版本和各依赖包的构建标识。输入包含 [`ct-preprocess-cond`](../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond) 可观察的后端、构建模式、版本、特性和配置。目标信息取自 [`arch-sema-target`](semantic.md#arch-sema-target)。

| 判据 | 用途 |
| --- | --- |
| [文件格式版本和必需特性](inkmeta-format.md#arch-inkmeta-format) | 判断读取器能否解释文件 |
| 包身份与构建标识 | 按构建系统选定的包及其规范路径确定来源。每次发布的不可变快照有独立标识。清单列出配套目标文件或 InkVM 模块及各自产物标识 |
| 内容版本 | 分别标识声明、签名、函数体、布局等输入的内容。影响该项的内容变化时更新版本，稳定声明路径不能代替版本 |
| 查询结果版本 | 同一查询键下，只有能证明可观察结果等价时才可沿用旧版本。重新求值后替换依赖，即使结果未变也要记录新的读取路径 |

版本按所属包和记录的逻辑身份比较。写入方在同一版本序列内为新内容分配未用过的版本号，证明内容未变时可以沿用旧号。无法确认版本来源或对应关系时须重新验证，不能跨包比较局部计数值。

**发布。** 包通过检查后先分配记录编号，再填充交叉引用和索引。将元数据和清单列出的代码产物写入独立位置，核对必需引用、依赖与产物标识后，以原子操作将发布入口切换到完整快照。失败时保留上一次完整发布。并发读者在本次读取期间固定快照，延迟读取也不能切换到新文件。

**加载。** 先按[容器校验顺序](inkmeta-format.md#arch-inkmeta-format)打开文件、读取 `Manifest`，再按用途核对输入。

| 用途 | 核对范围 |
| --- | --- |
| 用源码重编 A，尝试复用缓存 | 将 A **本次**的编译输入和依赖与生成缓存时的输入对照。切换 A 自身的后端可能改变条件裁剪，必须重新验证受影响的结果 |
| B 导入已经发布的 A | 核对 A 所声明的依赖、语义版本、目标布局、ABI、类型键和所需特性是否兼容。按 A 发布时裁剪后的模板实例化，不以 B 的配置重新裁剪 A。按 [`ffi-aot-vm-boundary`](../semantic/09-layout-and-ffi.md#ffi-aot-vm-boundary) 允许的跨端调用不能只因后端不同而拒绝 |

1. **解析依赖图。** 登记模块之前检查[跨包依赖](../semantic/01-basic-concepts.md#basic-module-cycle)。同一会话中，同一规范模块路径须解析到同一来源及一致的构建。例如 B、C 分别依赖提供 `a.Point` 的 A 的不同构建时，先尝试用统一依赖重建受影响的包。无法统一则报告两条依赖路径与冲突构建，不能按加载顺序覆盖或给类型键追加版本。
2. **恢复模块。** 恢复模块路径、依赖和名称索引。同包循环导入按 [`arch-sema-session`](semantic.md#arch-sema-session) 联合处理。相互引用的声明先登记身份再填充内容，避免解码指针递归类型时无限展开。语义依赖环交由 `QueryEngine` 判定。
3. **按需读取。** 读取记录时核对引用并[恢复身份](#arch-inkmeta-identity)。纯语义查询无需打开配套代码。实际使用代码前核对其构建归属与产物标识，再执行[链接检查](../semantic/09-layout-and-ffi.md#ffi-link-symbol)和[共享定义检查](../semantic/09-layout-and-ffi.md#ffi-shared-definition)。

**失效传播。** `Dependencies` 为每项查询记录输入及其版本，为每个目标文件或 InkVM 模块记录生成时用到的查询和符号。复用前验证传递依赖，沿反向依赖使受影响的查询和代码产物一并失效。范围不明时使整个相关包的缓存失效。重新求得的静态初值若改变了已发射数据，须重建对应产物并重新发布，旧产物与旧清单互相匹配也不能继续使用。

缓存函数求值结果时，命中后仍按 [`arch-sema-comptime`](comptime.md#arch-sema-comptime) 登记读取，按 [`ct-limits-io`](../semantic/08-comptime-and-metaprog.md#ct-limits-io) 处理资源与诊断。无法保证等价时放弃该项缓存。

| 输入 | 复验所需的信息 |
| --- | --- |
| 名称查找与重载 | 查找环境、名称、候选集版本和未命中的查询，包括子模块探测。新增同名声明可能改变旧结果，即使原先选中的函数完全没变 |
| 类型、实例与展开 | 实际使用的声明、布局、模板和生成器版本，以及读取的成员、属性、扩展集合与顺序。私有成员变化也可能影响反射生成的代码 |
| 求值与静态初值 | 将结果关联到 [`arch-sema-comptime`](comptime.md#arch-sema-comptime) 的求值依赖和外部文件表。按 [`basic-global-init`](../semantic/01-basic-concepts.md#basic-global-init) 区分符号地址依赖和初值读取依赖 |
| 外部文件 | 按 [`arch-sema-comptime`](comptime.md#arch-sema-comptime) 保存和复验外部文件表。`Origins` 关联原调用记号所在的文件，转发片段沿用原始来源 |

**无源码的外部资源。** 发布记录保存原包标识及包内文件相对路径。导入方把原包映射到对应的资源根，依据原调用记号所在文件的目录执行 [`ct-limits-io`](../semantic/08-comptime-and-metaprog.md#ct-limits-io) 的路径和权限检查。首次实例化才执行的读取也使用此基准。所需的资源根缺失时，报告无法定位依赖资源，不得回退到 B 的目录或模拟一次返回无值的读取。若资源根有效而目标文件不存在，读取原语正常返回无值。

**失败与重试。** 发现损坏、输入失效或版本不匹配时，撤销依赖这些记录的查询。把本次尝试产生的绑定、实例、模块登记、钩子及待发射代码与已提交状态分开，失败时一并丢弃。诊断在原语规定的时点产生，按本次尝试收集，重试不能重复交付同一次展开的告警。已经执行不可重放的外部操作时不得自动重试。能可靠重建时从原输入重新开始，否则报告包、失败原因及已知的分区和位置。读取失败不能当作名称不存在、约束不成立或空片段。

#### arch-inkmeta-checks

**建议的验收场景**

对同一组包，分别从源码和已发布元数据编译依赖方。使用独立会话并交换依赖的加载顺序，比较绑定、类型键、各处诊断位置、展开结果、符号引用和运行结果。分别统计读取的索引与解码的记录正文。容器损坏用例另见[格式验收](inkmeta-format.md#arch-inkmeta-format)。

| 场景 | 可观察结果 |
| --- | --- |
| B 仅在运行期调用无默认参数的 `add`，再改为编译期调用可求值的同一函数 | 前者不解码 `add` 的体，后者可求值，两者都不解码无关模板体 |
| A 的 `foo` 以私有 `helper()` 为默认值，B 分别省略和显式传值 | 两种调用均链接运行成功，仅前者调用 `helper`。B 直接按名调用它时报可见性错误。另测缺少入口时的[链接和加载诊断](../VM-Linker.md#linkonceodr) |
| C 分别通过 B 的 `make` 和显式导入 A、B 得到 [`a.Box[b.User]`](#arch-inkmeta-template) | 两种路径所得类型相同。A 的发布文件保持不变 |
| B、C 独立实例化同一带可写静态字段的类型，再链接执行 | B 写入后 C 能读到该值，取址相同。改为另一组类型实参时存储独立。若同一实例布局冲突，拒绝链接或加载 |
| 两个请求模块复用 [`meta-instantiation-output`](../semantic/08-comptime-and-metaprog.md#meta-instantiation-output) 中带 `@register` 的同一实例 | 两个模块各有自己的钩子，同模块重复请求不重复登记 |
| 交换 [`choose`](../semantic/07-generics.md#gen-dependent-lookup) 两个实例的请求顺序并重复请求 | `choose[true]()` 和 `choose[false]()` 分别为 `2`、`1`，定义点的待查找记录不变 |
| 在 [`g[T]`](#arch-inkmeta-template) 的调用模块另声明同名 `f` | `g` 的候选集仍来自定义点，`i32` 和 `bool` 两次代入各选中对应重载 |
| 普通函数的语句级 `comptime` 块在展开时调用 `compileWarning`，导入后在编译期调用该函数两次 | 两次调用均不重新执行该块，使用点快照不变 |
| 将 [`meta-quote-hygiene`](../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene) 的 `helper` 片段经中间包转发，展开点也有同名函数 | 裸名称仍绑定到原定义。改用按字符串生成的动态名称时，按相应展开点查找 |
| 从缓存读取 [`meta-reflect-attribute`](../semantic/10-reflection.md#meta-reflect-attribute) 的定义骨架及多个实例 | 未求值状态不被实例覆盖。复制含用户数据的 `AttrInfo` 后仍能访问同一记录 |
| 依次恢复 `TemplateParam`、`Type`、`Base` 片段及含 `$$#(...)` 的嵌套片段 | 解析入口与源码一致，转义每层只剥离一次，未命中的分支不解析片段内部语法 |
| A 的静态初值由 `readFile` 决定。首次文件缺失，随后创建并改变初值 | 复验使旧值及对应代码产物失效。重建后 B 的静态初始化器和运行期代码读取 A 的同一公开、无内部可变性的全局 `const`，结果一致。不能重建时拒绝混用 |
| B 首次实例化 A 的模板时读取相对路径，两包各有同名文件 | 使用 A 的原文件目录。缺少资源根时报告定位失败，不能读取 B 的同名文件 |
| A 用 AOT 编译，B 用 InkVM 编译，两者 ABI 兼容。再改用 InkVM 重编含后端条件的 A | 导入时保留 A 已选分支，重编 A 时重新检查裁剪结果 |
| B 与 C 依赖同一路径下无法统一的两个构建 | 报告冲突的两条依赖路径，反向加载时仍失败 |
| 先将共享静态字段写为非初值，再加载提供兼容副本的另一后端模块 | 地址和现值不变。同一可取址函数实例的同类型指针判等，类型描述符可异址 |
| 并发读者已打开旧快照，写入新产物途中失败 | 旧快照仍可完整读取。后续成功发布时，新读者不能读到新旧混合的文件 |
| 删除 A 的源码，在 B 中触发 A 模板活跃分支内的语义错误 | 正确报告两个文件各自的行列，不把 A 的位置标在 B 的源码上 |
| 登记钩子并产生告警后，读取下一次调用所需的候选记录时才发现损坏 | 不能改选其他候选。源码重试成功后仅登记一次钩子，告警不重复 |
