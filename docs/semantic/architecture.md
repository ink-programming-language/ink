# `ink::semantic` 编译器内部架构契约 `[DONE]`

本文定义 `ink::semantic` 的内部设计，覆盖数据结构、查询流程、配置和预留接口。`[DONE]` 表示设计已确定。当前主干尚未实现语义分析，已提供的功能见[项目说明](../../README.md)。

外部可见的语言行为由[语义规范各分册](README.md)定义。只调整内部类或处理流程时，保留原有语言规则及编号。

---

### arch-sema-session

**模块身份、查询与虚表索引** `[DONE]`

- `SemaSession` 按[规范化模块路径](01-basic-concepts.md#basic-module-path)缓存 `ModuleId`，并用物理文件索引检测别名。跨模块导出使用 `DefId{ModuleId, LocalIndex}`。
- `ModuleInterface` 和 `.inkmeta` 保存已编译模块的语义元数据及跨包单态化所需的模板体。命中缓存时跳过该模块的词法和语法分析。同包[循环导入](01-basic-concepts.md#basic-module-cycle)的强连通分量交给 `QueryEngine` 联合解析。

**查询边界**

- `QueryEngine` 用 `InProgress` 检测编译期值、类型、初值、`declShape(T)` 和元编程展开的环。合法递归和展开时机见 [`basic-decl-order`](01-basic-concepts.md#basic-decl-order) 与 [`meta-expand-order`](08-comptime-and-metaprog.md#meta-expand-order)。
- `GlobalDeclType(G)` 仅求值显式类型，`GlobalInitValue(G)` 先查询前者再求静态初值。`G` 标识具体存储，由声明的 `DefId` 和所属类型的[单态化键](07-generics.md#gen-packs-and-value-params)（如有）确定。经导入别名或派生类访问同一声明时沿用原键。`&G` 只查询类型并生成符号重定位。
- 模板定义骨架和实例化成员表分开缓存。前者按声明身份查询，后者使用[单态化键](07-generics.md#gen-packs-and-value-params)。实例化时不能把依赖实参的成员回填到定义点视图。

**静态初值的按需求值**

1. `QueryEngine` 检查同一查询键是否已在当前依赖链上。若已在链上，从栈中首次出现该键的位置截取环，报告各次读取或类型查询的位置。未成环时，命中有效缓存就直接返回结果，否则将查询压栈并标记为 `InProgress`。
2. 求 `GlobalInitValue(A)` 时，`ComptimeEvaluator` 建立独立求值帧。显式和隐式调用沿用当前初值的求值上下文。实际读取运行期全局或静态字段 `B` 时，先按 [`basic-global-init`](01-basic-concepts.md#basic-global-init) 检查读取权限，再记录 `GlobalInitValue(A) → GlobalInitValue(B)`、读取位置和调用路径。暂停 `A`，按第 1 步查询 `B`，得到结果后继续。即使命中缓存也保留这条依赖。函数递归本身不构成查询环。
3. 完成 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 的物化、临时对象清理和泄漏检查后才发布初值。查询结束时出栈并清除 `InProgress`。失败时向上传递错误，不能返回部分结果或预留符号的内容。

**接口表生成与使用**

1. `QueryEngine` 检查父接口图是否有环，按 [`iface-disambig`](06-oop-and-interfaces.md#iface-disambig) 缓存合并后的方法槽。`extend` 只登记在[模块扩展表](06-oop-and-interfaces.md#extend-methods)中。
2. 类型定义单元校验接口实现并生成类虚表、接口索引及静态只读表 `(T, I)`。用 `.inkmeta` 导出表信息。布局和跨单元身份分别见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi) 与 [`ffi-aot-vm-boundary`](09-layout-and-ffi.md#ffi-aot-vm-boundary)。
3. 接口操作共用 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism) 的查表逻辑。实现种类从静态表的类型信息读取，接口身份由视图类型给出。对类对象，构造或析构中的 `vptr` 写入使缓存的查询结果失效。

---

### arch-sema-core-items

**基础模块、核心包的自举与语言项绑定** `[DONE]`

`SemaSession` 用 `WellKnownItems` 将 `WellKnownItemKind` 映射到[声明身份](#arch-sema-session) `DefId`。模块来源由工具链确定。只在构建工具链指定的模块时，按所属模块、宿主和声明形状建立绑定。之后的查询、单态化和降低使用绑定后的身份。别名沿用原身份，用户的同名类型、字段、方法以及相同布局都不能获得特殊处理。无需新增源码属性或语法。

**自举顺序**

1. **建立 `std.builtin`**。先创建该模块唯一的 `ModuleId` 和作用域，预登记标量、原生类型构造器、[内置属性](#arch-sema-attr-pipeline)和[原语](01-basic-concepts.md#basic-prelude-reserved)。对要由源码定义的类型只预留身份。此阶段不从已编译的基础模块导入 Prelude，也不加载核心包或上层标准库。
2. **绑定源码声明**。按 [`basic-decl-order`](01-basic-concepts.md#basic-decl-order) 先收集声明头，将[三种内置类型](02-types-and-conversions.md#type-builtin-representation)及[元信息声明](08-comptime-and-metaprog.md#meta-reflect-comptime)绑定到预留身份。再解析相互引用的签名和字段，如 `TypeInfo.fields` 中的 `slice[FieldInfo]`。校验泛型形参、字段顺序、可见性、类型和[目标布局](09-layout-and-ffi.md#layout-pointer-abi)，校验编译器依赖的方法签名。必需声明缺失、重复或不匹配时报告编译错误，禁止发布部分绑定或回退为普通结构体。
3. **检查方法体**。编译器先向所属类型提供需要特殊语义的成员，如切片的 `fromRawParts` 和[可空值的槽位借用](02-types-and-conversions.md#type-builtin-compound)。这类操作使用编译器提供的声明，不引入无体 Ink 方法或 FFI 导入。源码方法走普通的[两阶段检查](07-generics.md#gen-two-phase)。例如 `string.bytes` 的调用目标在检查函数体前已经可用。`len`、`asPtr` 和 `bytes` 无需专用操作码。
4. **构建 `std.core`**。驱动在内部构建模式（如 `--building-core`）下加载已验证的基础模块，关闭外部核心包自动加载。登记核心包的内部操作，检查源码和脱糖所需的语言项。需要编译器支持的内部操作只在所属模块绑定，不导出同名函数，不赋予跨模块私有访问权限。
5. **发布和加载**。每个模块通过检查后，将绑定、签名、模板体和[编译期求值](08-comptime-and-metaprog.md#ct-materialize)需要的函数体与私有依赖写入 `.inkmeta`。保留已解析的字段和操作身份，导入方无需重新查找私有名字。按[隐式 Prelude](01-basic-concepts.md#basic-prelude-builtin)选择加载的层级，先恢复基础模块，再恢复所需的核心包。复用前校验目标布局、编译器所需的声明及模块依赖。基础模块变更时按[增量缓存依赖](#arch-sema-comptime)重新验证依赖它的核心包和调用方。

**语言项的实现与降低**

- **原生操作**。数组存储、指针步进、可空值的标签与载荷、[字符串字面量及其物化](#arch-sema-hir-hooks)由编译器处理。内置类型在 HIR 中保留原生类型身份。对表示字段的普通访问按已绑定的字段映射到对应的槽位，编译期表示见 [`arch-sema-comptime`](#arch-sema-comptime)。
- **核心包方法**。普通算法使用 Ink 实现，需要特殊语义的步骤按定义身份绑定。
  - [`getUnchecked`](05-expressions-and-flow.md#op-index-unchecked) 调用内部操作 `indexUnchecked`。它与内置下标共用元素定位逻辑，保留数组或切片、`usize` 下标和借用的可写性。运行期仅省略边界检查，不通过可空指针解包或 `isize` 缩窄实现。编译期先检查当前视图的长度，再定位底层槽。普通下标的[求值与写回顺序](05-expressions-and-flow.md#op-compound-assign)不变。
  - [浮点位模式方法](02-types-and-conversions.md#conv-bitcast)调用已有 `bitCast`。[`char.fromU32`](02-types-and-conversions.md#type-builtin-scalar) 使用编译器支持的 Unicode 标量构造，避免通过用户不可用的 [`cast[char](u32)`](02-types-and-conversions.md#conv-cast) 或指针重解释生成字符。
  - [槽位交换](03-memory-and-ownership.md#mem-raii-move)在运行期可降低为内建搬移，在编译期使用解释器的槽位身份。
  - [动态数组](03-memory-and-ownership.md#mem-new-delete)的缓冲区管理、逐槽循环与逆序清理由 `std.core` 用 Ink 实现。单参 `allocArray` 用 `new[ptr]` 在目标槽构造，数组和元组的分量沿用[聚合右值就地构造](03-memory-and-ownership.md#mem-raii-move)。
  - 双参 `allocArray` 的循环体使用核心包内部的拷贝初始化操作。自举时按定义身份绑定该操作并随泛型体保留，不向 Prelude 增加原语。运行期降低和 `ComptimeEvaluator` 均以按值形参槽为源、当前未初始化的元素槽为目标。若调用 `__copy__`，直接将元素槽用作返回槽。编译期拷贝完成后标记该槽已初始化。
- **上层标准库**。加载时绑定可选项 `DefaultMap`。缺失时的处理见 [`type-stdlib-bridge`](02-types-and-conversions.md#type-stdlib-bridge)。
- **绑定验证示例**。将 `mut_slice[T]` 的数据指针声明成只读指针，应在构建基础模块时失败。普通模块中同形的结构体仍按[默认布局](09-layout-and-ffi.md#layout-struct-default)处理。仅从元数据加载基础模块时，若 `s` 的类型为 `slice[i32]`，调用 `s.len()` 仍可读取已绑定的私有长度字段，调用方直接访问 `s.count` 则报错。
- **脱糖**。Sema 通过 `WellKnownItems` 和协议方法将[范围表达式](02-types-and-conversions.md#type-builtin-range)、[`for-in`](05-expressions-and-flow.md#iter-for-in)、[调用 `toString` 的字符串拼接](05-expressions-and-flow.md#op-builtin-eq-string)、[协议集合字面量](05-expressions-and-flow.md#op-collection-literal)与[自定义显式转换](02-types-and-conversions.md#conv-cast)降低为结构体构造、静态或实例方法调用（含泛型）与 HIR 循环。
- **后续处理**。单态化、`ComptimeEvaluator`、MIR / IR 降低及 VM 链接复用普通函数管线。优化器可按 `DefId` 识别核心实现并内联计数循环，或在满足运行期 as-if 语义时，将协议字面量中连续的纯常量项合并为 `.rodata` 表后循环插入。

---

### arch-sema-attr-pipeline

**属性注册、求值与解码** `[DONE]`

1. **注册**。`SemaContext` 在[基础模块预登记](#arch-sema-core-items)时将 [`attr-model`](08-comptime-and-metaprog.md#attr-model) 中的内置属性注册到 `std.builtin`，加载时按原身份导入隐式 Prelude。内置属性与用户的 `AttributeDecl` 共用 `AttributeDef`。
   - `BuiltinAttrKind` 标识内置属性。除 `MetaTarget` 枚举位外，`AttrTargetMask` 还为 `#[allow(...)]` 的内部目标保留专用位。`DeclScopeMask` 编码作用域过滤条件。
   - `Repeatable`、`AttrRetention`、`Params` 和 `MetaRecordType` 保存其余声明信息。仅 `#[allow(...)]` 启用 `RawIdentifierArgs` 解析诊断名。
2. **解析与求值**。`AttributeResolver` 复用实参匹配器，`evalDeclAttributes` 按 [`meta-expand-order`](08-comptime-and-metaprog.md#meta-expand-order) 生成 `AppliedAttribute`，包括展开生成的声明。`ComptimeEvaluator` 将已求值实参写为 `ConstValId`，待实例化的依赖项以 `isEvaluated = false` 标记。已求值的自定义属性由 `AppliedAttribute` 关联编译期只读记录槽。[`asRecord`](08-comptime-and-metaprog.md#meta-reflect-attribute) 用该槽的身份构造 [`ConstPtrVal`](#arch-sema-comptime)，与运行期 Tag 的静态符号分开表示。
3. **内建解码**。完整语义检查期间，`BuiltinAttrDecoder` 仅对 `BuiltinKind != None` 检查互斥和上下文限制。解码结果写入 `DeclAttrSummary`，供类型检查、布局和代码生成读取。

---

### arch-sema-comptime

**`ComptimeEvaluator` 资源配置、指针出处模型与增量缓存依赖** `[DONE]`

编译期资源限制遵循 [`ct-limits-io`](08-comptime-and-metaprog.md#ct-limits-io)。下表列出计划加入 [`config.def`](../../src/include/ink/core/config/config.def) 的配置，当前构建尚未提供。

| 计划配置项 | 限制 |
| --- | --- |
| `ComptimeMaxSteps` | 编译期解释器最大执行步数 |
| `ComptimeMaxCallDepth` | 编译期解释器最大调用深度 |
| `ComptimeMaxHeapBytes` | 有目标 ABI 布局的堆分配同时占用的最大字节数 |
| `ComptimeMaxHeapSlots` | 纯编译期堆分配同时占用的最大逻辑槽数 |
| `TemplateMaxInstantiationDepth` | [模板递归实例化](07-generics.md#gen-packs-and-value-params)的最大深度 |

物化资格、静态子偏移、切片提升时机和求值结束时的检查见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。解释器使用以下数据结构。

- **分配账本**。`ComptimeAllocTable` 为每个 `ComptimeLocal` 和 `ComptimeHeap` 分配块记录 `{ElemType, Cap, InitBitmap, IsFreed}`。堆分配按元素类型选用字节或槽位计数器，分配和释放时按容量更新对应计数器。
- **指针与反射句柄**。`ConstPtrVal` 保存 `{OriginKind, TargetId, Position}` 和只读或可写标记。`Position` 对有布局的存储使用 `ByteOffset`，对纯编译期存储使用 [`ct-slot-addressing`](08-comptime-and-metaprog.md#ct-slot-addressing) 中的子对象路径和槽下标。访问槽内有布局的子对象时保留路径和槽下标并记录子对象内的字节偏移。通过 `OriginKind` 在常数时间内区分账本分配、`Null`、[`StaticGlobal(G)`](#arch-sema-session)、`FunctionSym(DefId)`、编译期只读副本和 `PromotedRodata`。字节码求值时将符号编码为带高位标签的句柄并反查账本。反射句柄单独表示为 `RuntimeTypeInfoVal(TypeId)`。段选择与重定位见 [`arch-sema-hir-hooks`](#arch-sema-hir-hooks)。
- **内置类型的字段访问**。解释器按[基础模块的声明](02-types-and-conversions.md#type-builtin-representation)向方法体提供字段值。切片的 `data` 保留 `ConstPtrVal` 的来源与起点，`count` 为当前视图长度。字符串的 `data` 指向解释器可读的 UTF-8 序列，`taggedLen` 按[目标位宽和存储种类](09-layout-and-ffi.md#layout-pointer-abi)编码。不得把宿主地址解释为 Ink 指针。物化仍按[各类型专用规则](08-comptime-and-metaprog.md#ct-materialize)生成符号和重定位。
- **切片提升缓存**。单次提升以 `(OriginAlloc, Position, TypeId, Len)` 为键去重。纯编译期元素的副本保存在编译期只读区。生成运行期只读数据时，命中缓存就复用 `PromotedRodata`，未命中则先预留 `.rodata` 符号并登记到缓存，再递归序列化元素和内嵌重定位。递归过程中可以引用已登记但尚未写完的符号。
- **增量缓存**。`.inkmeta` 为跨包求值保存所需的静态初值、符号身份及依赖信息。复用初值前校验其声明类型、初始化器、执行过的函数体和实际读取的初值等传递依赖。失效后重新求值并替换旧依赖。若缓存函数求值结果，命中时仍须按当前上下文检查并登记该调用实际读取的静态初值。外部文件依赖表和纯编译缓存复用标记见 [`ct-limits-io`](08-comptime-and-metaprog.md#ct-limits-io)。

---

### arch-sema-quote-hygiene

**`quote` 的卫生标记与插值** `[DONE]`

- **标记表**。`SemaSession` 维护紧凑的只增表 `HygieneTable`。每个标识符与声明节点用 32 位 `HygieneId` 索引表项，无需复制符号表快照或改名。
  - `HygieneEntry` 保存 `{OriginModule, Marks, IsCallSite}`。`Marks` 记录 `ScopeMark` 链和展开标记，每次 `quote` 或 `@decorator` 展开分配唯一的 `ExpansionMark`。
  - `IsCallSite` 为假表示 `DefinitionSite`，为真表示 `CallSite`，后者仍保留生成它的展开标记。标记归属、名称查找与可见性见 [`meta-quote-hygiene`](08-comptime-and-metaprog.md#meta-quote-hygiene)。
- **插值**。`ComptimeEvaluator` 用前端 `ast::SpliceExpr` / `DynamicIdent` 的 `SubstitutionOwner` 与 `SubstitutionIndex` 在当前 `ParsedCodeSlot::SubstitutionOwner` 内定位[本层插值](08-comptime-and-metaprog.md#meta-quote-splice)。嵌入子 `Code[Kind]` 时保留原 `HygieneId`，嵌入 `type` 与可物化常量值时直接挂接已解析语义节点。

---

### arch-sema-hir-hooks

**模板产物与分阶段预留钩子** `[DONE]`

- **模板实例化**　只为[命中分支](07-generics.md#gen-two-phase)生成 `HirBody`。局部类型缓存使用局部声明标识和[外层完整单态化键](07-generics.md#gen-packs-and-value-params)，保留 `ForwardModes`。
- **构造与清理**。HIR 降低为 MIR 时，拥有型 RAII 对象与 `defer` 共用[清理路径](04-calls-and-lifecycle.md#drop-order)。
  - 对分支汇合后可能已移出或仅在部分路径初始化的局部绑定，以及 [`__init__` 中可能已初始化的 `var` RAII 字段](04-calls-and-lifecycle.md#init-definite)，在栈上插入布尔 `DropFlag` 控制条件析构。
  - 对 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move) 中的保证就地构造与纯右值返回链，使用隐式目标槽地址 `sret`。构造与析构路径上的 `vptr` 写入点分别取自 [`init-definite`](04-calls-and-lifecycle.md#init-definite) 和 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)。
  - [多态释放](03-memory-and-ownership.md#mem-new-delete)与[原地析构](04-calls-and-lifecycle.md#drop-raii-aggregate)分别降低为 `delete_thunk` 和 `drop_in_place` 调用。接口分派复用[有效表查询](06-oop-and-interfaces.md#iface-polymorphism)。
- **静态存储与重定位**
  - 本地全局变量与静态字段按 [`place-const-value`](03-memory-and-ownership.md#place-const-value) 选择存储段。只读常量进入 `.rodata`，`var` 进入 `.data` 或 `.bss`。具有内部可变性的运行期 `const` 进入 `.data`，对 `#[mutable]` 子区间禁用 `readonly` 标记和常量传播折叠。导入符号使用外部重定位。
  - 静态字符串与[编译期物化的 `string`](08-comptime-and-metaprog.md#ct-materialize) 带[只读标志](09-layout-and-ffi.md#layout-pointer-abi)发射到 `.rodata`。[反射元数据](08-comptime-and-metaprog.md#reflect-runtime)也在该段。静态反射加载元数据句柄，动态查询读取有效表头。
  - `StaticGlobal`、`PromotedRodata`、`RuntimeTypeInfoVal` 与 `FunctionSym` 降低为 `MachineGlobalRelocation`，保留 `i64` 加数。
- **跨后端调用**。AOT 与 InkVM 复用前端布局，通过轻量调用桩和析构适配桩衔接。内存与地址稳定性契约见 [`ffi-aot-vm-boundary`](09-layout-and-ffi.md#ffi-aot-vm-boundary)。
- **控制流降低**
  - [经典 `for`](05-expressions-and-flow.md#flow-for-classic) 保留独立步进块，`continue` 经当轮清理路径进入该块。
  - [`switch`](05-expressions-and-flow.md#flow-switch) 的 `string` 分支按长度与内容比较，其余合法类型降低为原生多路分支指令（跳转表或二分查找）。各分支保留独立清理边界。
  - 按 [`flow-noreturn`](05-expressions-and-flow.md#flow-noreturn) 为 `#[noreturn]` 函数发射不可返回属性，并在发散调用与静态发散分支基本块末尾发射 `unreachable` 终结指令。
- **流敏感状态（`FlowState`）通道**：对应 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move)、[`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward)、[`init-definite`](04-calls-and-lifecycle.md#init-definite) 与 [`drop-order`](04-calls-and-lifecycle.md#drop-order)，跟踪已移出（Moved-From / Maybe-Moved）、构造与延迟确定性初始化、`DropFlag` 需求及活跃 `defer` 移动冲突检查。
- **Phase 1–7 的预留接口**。为 [`try`](README.md#reserved-try) 保留独立的 Sema 接口，[`yield`](README.md#reserved-yield) 在 Sema 中统一报 `NotYetImplemented`。

---

### arch-sema-target

**目标平台与底层运行期错误映射** `[DONE]`

- **目标平台与底层查询接口**：
  - `isize` / `usize` 位宽由 `TargetContext::pointerWidth()` 提供；
  - [Layer 1 的目标环境](08-comptime-and-metaprog.md#ct-preprocess-cond)从 `ink::target::TargetContext` 读取。执行后端与目标 OS、CPU 独立选择，布局契约见 [`ffi-aot-vm-boundary`](09-layout-and-ffi.md#ffi-aot-vm-boundary)。
  - 全局导入、导出按 [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol) 选择符号修饰和类型检查方式。符号解析与生成共用同一目标配置。
  - 数据/函数指针宽度、C `int` 位宽（`cIntBitWidth()` / `cIntByteWidth()`）、标量对齐、最大支持对齐上限（`maxAlignment()`）及尾部填充规则由 `TargetContext` 统一查询。
- **调用约定与 C 变参降低**。
  - Sema 按 [`ffi-abi`](09-layout-and-ffi.md#ffi-abi) 在名称校验后查询 `TargetContext`。`isVariadicCapableCallingConvention(...)`、`supportsCallingConvention(...)`、`supportsCVariadic()` 和 `supportsVariadicCallingConvention(...)` 基于 `arch()`、`os()` 与 `backend()` 判断目标支持情况。
  - 降低阶段在 `call` 前为 [C 变参提升](09-layout-and-ffi.md#ffi-c-variadic)生成显式数值扩展指令。`emitInkVMMachineModule` 与 `InkVMTargetLowering` 等后端入口也要校验调用约定和变参支持，拒绝无法降低的调用，禁止静默降级。
- **运行期陷阱与底层指令映射**：
  - [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract) 定义的确定性运行期陷阱在 InkVM 后端统一映射为 `VMExecutionFailed`；
  - [浮点到整型转换](02-types-and-conversions.md#conv-cast)映射到 `F64tosi64rr` / `F64toui64rr`，[有符号整型除余](02-types-and-conversions.md#arith-int-div-rem)映射到 `sdiv64rrr` / `srem64rrr`，[浮点比较](02-types-and-conversions.md#arith-float)映射到 `fcmp64o*` / `fcmp64une`。
