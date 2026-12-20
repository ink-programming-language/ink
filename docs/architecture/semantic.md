# `ink::semantic` 编译器内部架构契约 `[DONE]`

本文定义 `ink::semantic` 的目标架构。[语言规则](../semantic/README.md)及其[稳定编号](../semantic/README.md#稳定规则编号约定)不随内部类或处理流程的调整而改变。[设计状态](../semantic/README.md#状态标记约定)与[实现进度](../../README.md)分开记录。

**目标编译流程**

[`AST`](../../src/include/ink/frontend/parser/parser.h) → [Sema](#arch-sema-session) → [HIR](#arch-sema-core-items) → [MIR](#arch-sema-hir-hooks) → [AOT 或 InkVM 后端](#arch-sema-target)

Sema 解析声明、检查类型并将语法结构脱糖为 HIR，期间按需发起编译期求值。HIR 降低为 MIR 时处理构造、清理和控制流。

| Sema 组件 | 本文规定的职责 |
| --- | --- |
| `SemaSession` | 维护[模块身份](#arch-sema-session)、[语言项绑定](#arch-sema-core-items)和[卫生标记表](comptime.md#arch-sema-quote-hygiene) |
| `SemaContext` | 在基础模块预登记阶段[注册内置属性](#arch-sema-attr-pipeline) |
| `QueryEngine` | 管理[查询依赖、缓存和环检测](#arch-sema-session) |
| `ComptimeEvaluator` | 执行[静态初值求值](#arch-sema-session)、[属性求值](#arch-sema-attr-pipeline)与[插值](comptime.md#arch-sema-quote-hygiene)，维护[编译期存储](comptime.md#arch-sema-comptime) |

本文未规定 `SemaSession` 与 `SemaContext` 之间的持有关系或生命周期。

---

### arch-sema-session

**模块身份、查询与虚表索引** `[DONE]`

- `SemaSession` 按[规范化模块路径](../semantic/01-basic-concepts.md#basic-module-path)缓存 `ModuleId`，并用物理文件索引检测别名。跨模块导出使用 `DefId{ModuleId, LocalIndex}`。
- `ModuleInterface` 统一提供源码模块和[包级语义元数据](inkmeta.md#arch-inkmeta)的查询。命中后跳过该模块的词法和整模块语法分析，延迟解析的 [`quote` 片段](inkmeta.md#arch-inkmeta-fragments)仍在原定阶段处理。`QueryEngine` 以[同包循环导入](../semantic/01-basic-concepts.md#basic-module-cycle)形成的强连通分量为联合解析单元。
- `SemaSession` 用 `TypeId` 索引本次会话的规范类型。前端从同一份类型信息生成[类型种类](../semantic/10-reflection.md#reflect-type-kind)和[跨单元类型键](../semantic/09-layout-and-ffi.md#ffi-type-key)。`.inkmeta` 保存声明和展开位置的稳定路径，导入方恢复原声明及其实例上下文后再分配本地索引。会话内的 `TypeId`、`LocalIndex` 和[卫生标记](comptime.md#arch-sema-quote-hygiene)的临时编号不进入键。
- `FuncType` 的 AST 节点保留 `func` 或 `func_ptr` 的拼写。Sema 解析属性后按 [`ffi-abi`](../semantic/09-layout-and-ffi.md#ffi-abi) 建立规范类型。`.inkmeta`、单态化键和[反射签名](../semantic/10-reflection.md#meta-reflect-signature)均从该类型取得表示形式，不能仅根据 ABI 或目标槽宽推断。

**查询边界**

- `QueryEngine` 用 `InProgress` 检测编译期值、类型、初值、`declShape(T)` 和元编程展开的环。合法递归和展开时机见 [`basic-decl-order`](../semantic/01-basic-concepts.md#basic-decl-order) 与 [`meta-expand-order`](../semantic/08-comptime-and-metaprog.md#meta-expand-order)。
- [静态初值依赖](../semantic/01-basic-concepts.md#basic-global-init)使用两种查询。`GlobalDeclType(G)` 仅求值显式类型，`GlobalInitValue(G)` 先查询前者再求初值。取址 `&G` 只发起前一种查询并生成符号重定位。`G` 标识具体存储，由声明的 `DefId` 和所属类型的[单态化键](../semantic/07-generics.md#gen-packs-and-value-params)（如有）确定。经导入别名或派生类访问同一声明时沿用原键。
- 模板定义骨架按声明身份缓存，实例化成员表按[单态化键](../semantic/07-generics.md#gen-packs-and-value-params)缓存。实例化时不能把依赖实参的成员回填到定义点视图。每个请求模块单独维护[实例化时生成的顶层声明](../semantic/08-comptime-and-metaprog.md#meta-instantiation-output)的登记表，命中共享实例时也检查该表。
- [比较运算查询](../semantic/05-expressions-and-flow.md#op-comparison-query)与[拷贝能力查询](../semantic/03-memory-and-ownership.md#mem-copy-protocol)复用相应的表达式检查器。缓存键须区分操作、规范类型和名称查找环境（含访问权限与可见扩展）。直接查询声明和协议，避免实例化 `optional[type]` 时递归构造 [`TypeInfo`](../semantic/10-reflection.md#meta-reflect-comptime)。

**静态初值的按需求值**

1. `QueryEngine` 按查询键检测依赖环，函数递归本身不构成查询环。若当前依赖链上已有同一键，从栈中首次出现该键的位置截取环，报告各次读取或类型查询的位置。未成环时，命中有效缓存就直接返回结果，否则将查询压栈并标记为 `InProgress`。
2. 求 `GlobalInitValue(A)` 时，`ComptimeEvaluator` 建立独立求值帧，显式和隐式调用沿用当前初值的求值上下文。实际读取运行期全局或静态字段 `B` 时，先按 [`basic-global-init`](../semantic/01-basic-concepts.md#basic-global-init) 检查读取权限，再记录 `GlobalInitValue(A) → GlobalInitValue(B)`、读取位置和调用路径。暂停 `A`，按第 1 步查询 `B`，得到结果后继续。即使命中缓存也保留这条依赖。
3. 完成 [`ct-materialize`](../semantic/08-comptime-and-metaprog.md#ct-materialize) 的物化、临时对象清理和泄漏检查后才发布初值。查询结束时出栈并清除 `InProgress`。失败时向上传递错误，不能返回部分结果或预留符号的内容。

**接口表生成与使用**

1. `QueryEngine` 检查父接口图是否有环，按 [`iface-disambig`](../semantic/06-oop-and-interfaces.md#iface-disambig) 缓存按声明身份索引的方法集合和查找关系。`extend` 只登记在[模块扩展表](../semantic/06-oop-and-interfaces.md#extend-methods)中。
2. 类型定义单元确定[类虚方法覆写关系](../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch)并[绑定接口实现](../semantic/06-oop-and-interfaces.md#iface-class-ref-self)。在运行期视图中按 [`layout-pointer-abi`](../semantic/09-layout-and-ffi.md#layout-pointer-abi) 分配类虚表和静态接口表的槽位，生成[接口索引](../semantic/09-layout-and-ffi.md#layout-type-desc)和按需生成的[反射接口列表](../semantic/10-reflection.md#reflect-interfaces)，用 `.inkmeta` 导出表信息。
3. `ComptimeEvaluator` 和 MIR 降低共用[有效表选择](../semantic/06-oop-and-interfaces.md#iface-polymorphism)与[动态匹配](../semantic/02-types-and-conversions.md#conv-dyncast)规则。编译期按[调用点阶段](../semantic/08-comptime-and-metaprog.md#ct-eval-forms)查询规范类型的覆写和接口绑定关系，运行期访问只读表。对类对象，构造或析构中的 `vptr` 写入使缓存的查询结果失效。
4. **接口视图**。非空视图的 `vtable_ptr` 指向建立视图时的[接口表](../semantic/09-layout-and-ffi.md#layout-pointer-abi) `(T, I)`。读取该表的 `type_desc_ptr` 所指[描述符](../semantic/09-layout-and-ffi.md#layout-type-desc)的 `kind`。对 `Struct`、`Enum`、`Union` 直接使用该表，无须从 `data_ptr` 读取 `vptr`。对 `Class`，每次需要有效表时在 `data_ptr->vptr->iface_table_ptr` 指向的接口索引中查找 `I`。父接口上转通过有效表的 `parent_vtables` 取表。进入[接口默认方法](../semantic/06-oop-and-interfaces.md#iface-class-ref-self)时，由适配桩建立接收者视图。
5. **动态查询**。直接访问类对象时取当前 `vptr` 指向的类虚表，经接口视图访问时取上一步的有效表。表头的 `type_desc_ptr` 提供动态匹配所需的实现类型。按 [`conv-dyncast`](../semantic/02-types-and-conversions.md#conv-dyncast) 匹配时，类目标沿 `base` 链向上查找，接口目标从索引取出相应的表。`RuntimeTypeInfo` 对应的元数据引用模块内共享的 `TypeDesc`，`kind()` 从中读取类型种类。[动态反射与布局查询](../semantic/10-reflection.md#reflect-runtime)分别读取表头的 `rtti_ptr`、`size` 和 `align`。

---

### arch-sema-core-items

**基础模块、核心包的自举与语言项绑定** `[DONE]`

`SemaSession` 用 `WellKnownItems` 将 `WellKnownItemKind` 映射到[声明身份](#arch-sema-session) `DefId`。只在构建工具链指定的模块时，按所属模块、宿主和声明形状建立绑定，无需新增源码属性或语法。后续查询、单态化和降低均按 `DefId` 识别语言项。别名沿用原身份，不按用户声明的名称、字段、方法或布局重新匹配。

**自举顺序**

1. **建立 `std.builtin`**。工具链提供基础模块的 Ink 源码。自举时不导入自身、核心包或上层标准库。为该模块创建唯一的 `ModuleId` 和作用域，预登记标量、原生类型构造器、[内置属性](#arch-sema-attr-pipeline)和[原语](../semantic/01-basic-concepts.md#basic-prelude-reserved)。对要由源码定义的类型只预留身份。
2. **绑定源码声明**。按 [`basic-decl-order`](../semantic/01-basic-concepts.md#basic-decl-order) 先收集声明头，将[三种内置类型](../semantic/02-types-and-conversions.md#type-builtin-representation)、[`TypeKind`](../semantic/10-reflection.md#reflect-type-kind) 及[元信息声明](../semantic/10-reflection.md#meta-reflect-comptime)绑定到预留身份。在解析元信息字段前，按普通泛型声明登记 [`optional`](../std/optional.md#可选值)，供反射签名与迭代协议按 `DefId` 引用。生成可选结果时调用源码构造器，不依赖其私有字段或偏移。再解析相互引用的签名和字段，如 `TypeInfo.fields` 中的 `slice[FieldInfo]`。校验泛型形参、字段顺序、可见性、类型和[目标布局](../semantic/09-layout-and-ffi.md#layout-pointer-abi)，校验编译器依赖的方法签名。必需声明缺失、重复或不匹配时报告编译错误，禁止发布部分绑定或回退为普通结构体。
3. **检查方法体**。编译器先向所属类型提供需要特殊语义的成员，如切片的 `fromRawParts`。这类操作使用编译器提供的声明，不引入无体 Ink 方法或 FFI 导入。源码方法走普通的[两阶段检查](../semantic/07-generics.md#gen-two-phase)。例如 [`string.len`](../std/string.md#字节视图) 用目标 `usize` 位宽生成长度掩码，无需依赖核心包的 `isize.MAX`。`string.bytes` 调用的 [`fromRawParts`](../semantic/02-types-and-conversions.md#type-builtin-compound) 在检查函数体前已经可用。`len`、`asPtr` 和 `bytes` 无需专用操作码。
4. **构建 `std.core`**。核心包使用 Ink 编写，只依赖 `std.builtin` 的公开接口和编译器绑定的内部操作，不依赖操作系统、外部 I/O 或动态堆集合。驱动在内部构建模式（如 `--building-core`）下加载已验证的基础模块，关闭外部核心包自动加载。登记核心包的内部操作，检查源码和脱糖所需的语言项。内部操作只在所属模块绑定，不导出同名函数，访问权限仍按[模块级可见性](../semantic/01-basic-concepts.md#basic-vis-default)检查。
5. **发布和加载**。每个模块通过检查后，将绑定、签名、模板体和[编译期求值](../semantic/08-comptime-and-metaprog.md#ct-materialize)需要的函数体与私有依赖写入 `.inkmeta`。保留已解析的字段和操作身份，导入方无需重新查找私有名字。按[隐式 Prelude](../semantic/01-basic-concepts.md#basic-prelude-builtin)选择加载的层级，先恢复基础模块，再恢复所需的核心包。复用前校验目标布局、编译器所需的声明及模块依赖。基础模块变更时按[增量缓存依赖](comptime.md#arch-sema-comptime)重新验证依赖它的核心包和调用方。

**语言项的实现与降低**

- **原生操作**。数组存储、指针步进、[字符串字面量及其物化](#arch-sema-hir-hooks)由编译器处理。内置类型在 HIR 中保留原生类型身份。对表示字段的普通访问按已绑定的字段映射到对应的槽位，编译期表示见 [`arch-sema-comptime`](comptime.md#arch-sema-comptime)。
- **核心包方法**。普通算法使用 Ink 实现，需要特殊语义的步骤按定义身份绑定。
  - [`getUnchecked`](../std/core.md#无检查借用) 调用内部操作 `indexUnchecked`。它与[普通下标](../semantic/05-expressions-and-flow.md#op-indexing-slicing)共用元素定位逻辑，保留数组或切片、`usize` 下标和借用的可写性，不经 `isize` 缩窄。`ComptimeEvaluator` 在定位底层槽前完成当前视图的长度检查。普通下标的[覆盖赋值](../semantic/03-memory-and-ownership.md#mem-raii-assign)与[复合赋值](../semantic/05-expressions-and-flow.md#op-compound-assign)保留各自的求值及写回顺序。
  - [浮点位模式方法](../std/numeric.md#浮点常量与位模式)用 Ink 实现。[`char.fromU32`](../std/numeric.md#字符构造) 使用编译器支持的 Unicode 标量构造，避免生成 [`cast[char](u32)`](../semantic/02-types-and-conversions.md#conv-cast) 或指针重解释。
  - [槽位交换](../std/memory.md#槽位交换)在运行期可降低为内建搬移，在编译期使用解释器的槽位身份。
  - [动态数组](../std/memory.md#动态堆数组)的单参 `allocArray` 用 `new[ptr]` 在目标槽构造，数组和元组的分量沿用[聚合右值就地构造](../semantic/03-memory-and-ownership.md#mem-raii-move)。
  - 双参 `allocArray` 的循环体使用核心包内部的拷贝初始化操作。自举时按定义身份绑定该操作并随泛型体保留，不向 Prelude 增加原语。运行期降低和 `ComptimeEvaluator` 均以按值形参槽为源、当前未初始化的元素槽为目标。若调用 `__copy__`，直接将元素槽用作返回槽，逐元素使用[完整对象的构造流程](#arch-sema-construction)。
- **上层标准库**。加载时绑定可选项 `DefaultMap`。缺失时的处理见 [`type-stdlib-bridge`](../semantic/02-types-and-conversions.md#type-stdlib-bridge)。
- **脱糖**。Sema 通过 `WellKnownItems` 和协议方法将[范围表达式](../semantic/02-types-and-conversions.md#type-builtin-range)、[`for-in`](../semantic/05-expressions-and-flow.md#iter-for-in)、[协议集合字面量](../semantic/05-expressions-and-flow.md#op-collection-literal)与[自定义显式转换](../semantic/02-types-and-conversions.md#conv-cast)降低为结构体构造、静态或实例方法调用（含泛型）与 HIR 循环。
- **后续处理**。单态化、`ComptimeEvaluator`、MIR / IR 降低及 VM 链接复用普通函数管线。优化器可按 `DefId` 识别核心实现并内联计数循环，或在满足运行期 as-if 语义时，将协议字面量中连续的纯常量项合并为 `.rodata` 表后循环插入。

**绑定验证示例**

| 验证场景 | 预期结果 |
| --- | --- |
| 将[切片声明](../std/builtin.md#切片)中 `mut_slice[T].data` 改为只读指针 | 构建基础模块时报告声明不匹配。普通模块的同形结构体仍走[默认布局](../semantic/09-layout-and-ffi.md#layout-struct-default) |
| 仅从 `.inkmeta` 加载基础模块，调用方持有 `s: slice[i32]` | `s.len()` 通过已绑定的字段身份读取长度，直接访问 `s.count` 仍按[表示字段的可见性](../semantic/02-types-and-conversions.md#type-builtin-representation)报编译错误 |

---

### arch-sema-attr-pipeline

**属性注册、求值与解码** `[DONE]`

1. **注册**。`SemaContext` 在[基础模块预登记](#arch-sema-core-items)时将 [`attr-model`](../semantic/08-comptime-and-metaprog.md#attr-model) 中的内置属性注册到 `std.builtin`，加载时按原身份导入隐式 Prelude。内置属性与用户的 `AttributeDecl` 共用 `AttributeDef`。
   - `BuiltinAttrKind` 标识内置属性。除 `MetaTarget` 枚举位外，`AttrTargetMask` 还为 `#[allow(...)]` 的内部目标保留专用位。`DeclScopeMask` 编码作用域过滤条件。
   - `Repeatable`、`AttrRetention`、`Params` 和 `MetaRecordType` 保存其余声明信息。仅 `#[allow(...)]` 启用 `RawIdentifierArgs` 解析诊断名。
2. **解析与求值**。`AttributeResolver` 复用实参匹配器，`evalDeclAttributes` 按 [`meta-expand-order`](../semantic/08-comptime-and-metaprog.md#meta-expand-order) 生成 `AppliedAttribute`，包括展开生成的声明。`ComptimeEvaluator` 将已求值实参写为 `ConstValId`，`AppliedAttribute` 保存[求值状态](../semantic/10-reflection.md#meta-reflect-attribute)。已求值的自定义属性由 `AppliedAttribute` 关联编译期只读记录槽。生成 [`AttrInfo`](../semantic/10-reflection.md#meta-reflect-attribute) 时用可空的槽标识表示用户数据。`asRecord` 查询成功时用该标识构造 [`ConstPtrVal`](comptime.md#arch-sema-comptime)，与运行期 Tag 的静态符号分开表示。
3. **内建解码**。完整语义检查期间，`BuiltinAttrDecoder` 仅对 `BuiltinKind != None` 检查互斥和上下文限制。解码结果写入 `DeclAttrSummary`，供类型检查、布局和代码生成读取。


---

### arch-sema-construction

**两阶段构造的语义检查与降低** `[DONE]`

1. **方法绑定**。Sema 按 [`init-syntax-scope`](../semantic/04-calls-and-lifecycle.md#init-syntax-scope) 和 [`init-default-synth`](../semantic/04-calls-and-lifecycle.md#init-default-synth) 建立 `__construct__` 候选集，另按具体类型记录本层 `__init__` 的 `DefId`。类型定义单元在 `.inkmeta` 中保留编译器调用各层钩子所需的入口和依赖，跨模块降低无需从调用方作用域查找私有方法。
2. **控制流检查**。在插入隐式基类调用与字段默认值前，Sema 解析构造委托并检查委托环。`FlowState` 按 [`init-definite`](../semantic/04-calls-and-lifecycle.md#init-definite) 分别记录在所有到达路径上都已初始化的字段集合，以及在至少一条路径上已初始化的字段集合。在汇合点分别取交集与并集，供读取、首次写入和正常出口检查。接收者的使用权限由所在阶段决定，不随集合填满而提前改变。
3. **目标槽**。HIR 记录选定的构造、拷贝或直接初始化操作、目标槽及其所属完整对象。降低基类调用和委托时复用外层的完成操作。降低独立子对象时为其单独生成完成操作。[就地构造](../semantic/03-memory-and-ownership.md#mem-raii-move)与[纯右值返回链](../semantic/04-calls-and-lifecycle.md#drop-order)通过隐式目标槽地址 `sret` 传递存储位置，沿链保留目标是完整对象还是基类子对象的信息。仅凭返回类型和地址无法区分两者。
4. **完成点**。`ComptimeEvaluator` 与 MIR 降低共用按 [`init-complete`](../semantic/04-calls-and-lifecycle.md#init-complete) 生成的完成操作。降低基类 [`__copy__`](../semantic/03-memory-and-ownership.md#mem-struct-copy) 时，将返回路径上尚未执行的钩子入口交给完整对象的完成操作。合并返回槽前先区分直接构造和返回已初始化局部值，避免因存储复用改变钩子的执行时机。
   - 编译期解释器在构造帧中跟踪已写入的字段，在完整对象就绪时更新分配账本的 [`InitBitmap`](comptime.md#arch-sema-comptime)。内嵌字段先就绪时仅开放该字段，宿主仍由外层构造帧跟踪。
   - MIR 在完成点为 `class` 写入实际目标类型的 `vptr`，随后按已绑定的入口生成钩子调用。优化不得把虚表写入移过可观察的回调，也不得把基类钩子内部的虚调用直接绑定到基类实现，除非已证明目标相同。构造表达式的后继代码接在钩子链的正常出口。

---

### arch-sema-hir-hooks

**模板产物、HIR 降低与预留接口** `[DONE]`

- **模板实例化**。按 [`gen-two-phase`](../semantic/07-generics.md#gen-two-phase) 选择生成 `HirBody` 的分支。局部类型缓存按 [`gen-packs-and-value-params`](../semantic/07-generics.md#gen-packs-and-value-params) 的局部类型身份索引，保留键中的 `ForwardModes`。
- **构造、赋值与清理**。HIR 降低为 MIR 时，拥有型 RAII 对象与 `defer` 共用[清理路径](../semantic/04-calls-and-lifecycle.md#drop-order)。
  - HIR 保留 [`mem-raii-assign`](../semantic/03-memory-and-ownership.md#mem-raii-assign) 判定的写入方式，供 `ComptimeEvaluator` 和 MIR 降低共用。调用自定义[拷贝赋值](../semantic/03-memory-and-ownership.md#mem-copy-assign)时，将目标与源的地址直接传给 `__assign__`，不为目标插入 `drop_in_place`。若[拷贝构造](../semantic/03-memory-and-ownership.md#mem-struct-copy)或拷贝赋值取用派生类右值的基类子对象，清理项仍对应完整的派生类临时对象。
  - 将[判空链](../semantic/05-expressions-and-flow.md#op-optional-chain)与[指针回退](../semantic/05-expressions-and-flow.md#op-nullable-ops)降低为条件分支，用临时槽保存接收者。`optional` 复用普通结构体、[联合体活跃字段](../semantic/03-memory-and-ownership.md#mem-union-pod)和[就地构造](#arch-sema-construction)的处理，不设专用 HIR 类型或操作。
  - 对分支汇合后可能已移出或仅在部分路径初始化的[局部拥有绑定](../semantic/03-memory-and-ownership.md#mem-raii-move)，在栈上插入布尔 `DropFlag`，供[写入方式选择](../semantic/03-memory-and-ownership.md#mem-raii-assign)和条件析构使用。仅在绑定首次初始化或重建完成时置位，[移出绑定](../semantic/03-memory-and-ownership.md#mem-raii-move)时清零。[显式析构、`ptrTake` 与槽位恢复](../semantic/04-calls-and-lifecycle.md#drop-rebuild)均不改写该标志。
  - 构造与拷贝的目标槽及完成点见 [`arch-sema-construction`](#arch-sema-construction)。析构路径上的 `vptr` 在本层析构体执行期间指向本层虚表。存在直接基类时，按 [`drop-raii-aggregate`](../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate) 的动态类型回退时机将它改为直接基类虚表。
  - [多态释放](../semantic/03-memory-and-ownership.md#mem-new-delete)与[原地析构](../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate)分别降低为 `delete_thunk` 和 `drop_in_place` 调用。接口分派复用[有效表查询](#arch-sema-session)。
- **静态存储与重定位**
  - 本地全局变量与静态字段按 [`place-const-value`](../semantic/03-memory-and-ownership.md#place-const-value) 选择存储段。只读常量进入 `.rodata`，`var` 进入 `.data` 或 `.bss`。具有内部可变性的运行期 `const` 进入 `.data`，对 `#[mutable]` 子区间禁用 `readonly` 标记和常量传播折叠。导入符号使用外部重定位。
  - [物化](../semantic/08-comptime-and-metaprog.md#ct-materialize)非空 `func_ptr` 或 `func` 时，函数指针槽重定位到相应入口。物化 `class` 时，`vptr` 重定位到对应静态虚表。
  - [静态字符串](../semantic/02-types-and-conversions.md#type-string)带[只读标志](../semantic/09-layout-and-ffi.md#layout-pointer-abi)发射到 `.rodata`。[类型键](../semantic/09-layout-and-ffi.md#ffi-type-key)、[描述符和接口索引](../semantic/09-layout-and-ffi.md#layout-type-desc)、虚表及[反射元数据](../semantic/10-reflection.md#reflect-runtime)也在该段。先为各表预留符号，再为相互引用的指针生成重定位。`RuntimeTypeInfoVal(TypeId)` 物化时引用该类型的反射记录。
  - 对 `StaticGlobal`、静态只读字节序列、`RuntimeTypeInfoVal` 与 `FunctionSym` 的引用降低为 [`MachineGlobalRelocation`](../../src/include/ink/backend/vm/module/machine_global_variable.h)，保留 `i64` 加数。
- **闭包**。擦除[有捕获闭包](../semantic/04-calls-and-lifecycle.md#closure-fn-value)时绑定调用与析构适配桩。对[立即调用的 Lambda](../semantic/04-calls-and-lifecycle.md#closure-type-inference)，在当前栈帧直接执行。
- **间接调用**。按 [`call-arg-syntax`](../semantic/04-calls-and-lifecycle.md#call-arg-syntax) 完成实参绑定后，HIR 保留被调值的规范函数类型。对同一签名的 Ink 间接调用，`func_ptr` 路径向统一入口传空环境，双槽 `func` 路径传入所存环境。[函数指针转函数值](../semantic/02-types-and-conversions.md#conv-implicit-callable)可复用该入口，不需要为运行期选出的目标生成闭包或分配堆存储。外部 ABI 回调按各自的调用约定降低。
- **跨后端调用**。AOT 与 InkVM 通过轻量调用桩和析构适配桩衔接。共享布局、内存与地址稳定性契约见 [`ffi-aot-vm-boundary`](../semantic/09-layout-and-ffi.md#ffi-aot-vm-boundary)。
- **跨模块链接**。见 [`arch-sema-emission`](#arch-sema-emission)。
- **控制流降低**
  - [经典 `for`](../semantic/05-expressions-and-flow.md#flow-for-classic) 保留独立步进块，`continue` 经当轮清理路径进入该块。
  - 为 [`switch`](../semantic/05-expressions-and-flow.md#flow-switch) 的 `string` 分支生成长度与内容比较，其余合法类型降低为原生多路分支指令（跳转表或二分查找）。各分支保留独立清理边界。
  - 按 [`flow-noreturn`](../semantic/05-expressions-and-flow.md#flow-noreturn) 为 `#[noreturn]` 函数发射不可返回属性，并在发散调用与静态发散分支基本块末尾发射 `unreachable` 终结指令。
- **流敏感状态**。`FlowState` 跟踪[移动](../semantic/03-memory-and-ownership.md#mem-raii-move)与[转发](../semantic/04-calls-and-lifecycle.md#call-param-forward)后的状态（Moved-From / Maybe-Moved）、[局部首次初始化](../semantic/03-memory-and-ownership.md#mem-raii-assign)、[构造器的字段状态](#arch-sema-construction)、`DropFlag` 需求及[活跃 `defer`](../semantic/04-calls-and-lifecycle.md#drop-order) 的移动冲突检查。
- **预留接口**。对[预留特性](../semantic/README.md#预留特性)的语义错误，Sema 计划使用 `NotYetImplemented` 诊断，并为 `try` 保留独立接口。

#### arch-sema-emission

**跨模块符号与实例发射（目标设计）**

编译器分析[发布范围](inkmeta.md#arch-inkmeta-bodies)内的运行期依赖。若其他模块生成的代码可能引用某一实体，发射该实体的单元须为它预留可达的符号。先确定[共享定义的身份和一致性要求](../semantic/09-layout-and-ffi.md#ffi-shared-definition)，再选择机器链接属性。

| 实体 | 发射位置与引用 |
| --- | --- |
| 仅在一个机器模块内部使用的定义 | 在该模块生成 `Local` 定义 |
| 有唯一提供方的 Ink 跨模块入口或存储 | 定义方生成 `External` 强定义，引用方记录相同的编译器修饰名与声明。修饰名保留定义模块和声明路径，区分重载和生成声明。显式 FFI 符号另按 [`ffi-link-symbol`](../semantic/09-layout-and-ffi.md#ffi-link-symbol) 命名 |
| 可在多个包独立生成的实例成员 | 每个需要它的编译单元按需生成候选定义。按具体函数、静态字段或表分别关联完整实体身份，不能用一个宿主实例键合并其所有成员 |
| 请求模块专属的[顶层产物](../semantic/08-comptime-and-metaprog.md#meta-instantiation-output) | 在所属模块生成，按该模块的声明处理。合并共享实例时保留各模块自己的注册钩子 |

例如，A 的公开函数 `foo` 以私有函数 `helper()` 的返回值为默认实参。若 B 省略该实参且需要运行期调用，A 为 `helper` 保留跨模块入口，B 通过[默认表达式](../semantic/04-calls-and-lifecycle.md#call-overload-viable)的绑定引用该入口。即使 A 内没有其他调用也须保留它。B 显式传值时该调用点不产生这条引用。

AOT 端用 LLVM `linkonce_odr` 和目标格式支持的合并机制（如 COMDAT）发射候选定义。驱动在交给本机链接器合并前核对各输入的定义校验信息。目标不能合并时，驱动在最终链接前选出一份等价定义，其余单元保留引用。InkVM 端按 [`LinkOnceODR` 方案](../VM-Linker.md#linkonceodr)合并。保留完整声明和定义校验信息直到检查结束，现有 [VM 符号声明](../VM-Linker.md#外部导入符号)中的名称、种类和只读标记不足以验证签名。

静态链接只能合并本次输入。混合运行或后续加载时，加载器在重定位前按实体身份查找已有共享存储与可取址入口。已有兼容定义时复用其地址，首次提供时登记，失败时撤销本次新增的登记。调用约定适配、地址寿命与热替换见 [`ffi-aot-vm-boundary`](../semantic/09-layout-and-ffi.md#ffi-aot-vm-boundary)。

---

### arch-sema-target

**目标平台与底层运行期错误映射** `[DONE]`

**目标查询**

[预处理目标环境](../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond)、[前端布局](../semantic/09-layout-and-ffi.md#ffi-aot-vm-boundary)和[全局符号导入导出](../semantic/09-layout-and-ffi.md#ffi-link-symbol)的修饰、类型检查、解析与生成共用同一份 [`ink::target::TargetContext`](../../src/include/ink/target/target_context.h) 配置。

| 用途 | 现有接口 | 计划补充 |
| --- | --- | --- |
| 目标平台与执行后端 | `arch()`、`os()` | `backend()` 单独查询执行后端 |
| 整数与指针宽度 | [`isize` / `usize`](../semantic/02-types-and-conversions.md#type-builtin-scalar) 使用 `pointerWidth()`。数据和函数指针分别用 `pointerByteWidth()` 和 `functionPointerByteWidth()`。C `int` 使用 `cIntBitWidth()` / `cIntByteWidth()` | — |
| 对齐与填充 | `integerAlignment(...)`、`floatAlignment(...)`、`pointerAlignment()`、`functionPointerAlignment()` | `maxAlignment()` 查询最大支持对齐，另提供尾部填充规则查询 |

**调用约定与 C 变参降低**

1. Sema 按 [`ffi-abi`](../semantic/09-layout-and-ffi.md#ffi-abi) 在名称校验后查询 `TargetContext`。设计要求结合 `arch()`、`os()` 与 `backend()` 判断目标支持情况，复用现有的 `isVariadicCapableCallingConvention(...)`、`supportsCallingConvention(...)`、`supportsCVariadic()` 和 `supportsVariadicCallingConvention(...)`。
2. 降低阶段在 `call` 前为 [C 变参提升](../semantic/09-layout-and-ffi.md#ffi-c-variadic)生成显式数值扩展指令。[`emitInkVMMachineModule`](../../src/include/ink/backend/llvm_inkvm/inkvm_target.h) 与 [`InkVMTargetLowering`](../../src/lib/backend/llvm_inkvm/InkVMISelLowering.h) 等后端入口也要校验调用约定和变参支持，拒绝无法降低的调用，禁止静默降级。

**InkVM 诊断与指令映射**

| 语言规则 | 降低目标 |
| --- | --- |
| [确定性运行期陷阱](../semantic/03-memory-and-ownership.md#escape-ub-contract) | [`VMExecutionFailed`](../../src/include/ink/core/diagnostic/diagnostic_user.def) |
| [浮点到整型转换](../semantic/02-types-and-conversions.md#conv-cast) | [`F64tosi64rr` / `F64toui64rr`](../../src/include/ink/backend/vm/instruction/opcode.def) |
| [有符号整型除余](../semantic/02-types-and-conversions.md#arith-int-div-rem) | [`sdiv64rrr` / `srem64rrr`](../../src/include/ink/backend/vm/instruction/opcode.def) |
| [浮点比较](../semantic/02-types-and-conversions.md#arith-float) | [`fcmp64o*` / `fcmp64une`](../../src/include/ink/backend/vm/instruction/float_compare.def) |
