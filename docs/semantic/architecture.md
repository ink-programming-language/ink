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

**`std.core` 语言项绑定、自举与语法脱糖管线** `[DONE]`

- **语言项绑定**。`SemaSession` 用 `WellKnownItems` 将 `WellKnownItemKind` 映射到 `DefId`。名称归属见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)。
  - [槽位交换](03-memory-and-ownership.md#mem-raii-move)在运行期可降低为内建搬移，在编译期使用解释器的槽位身份。
  - 动态数组的分配与递归就地构造调用[缓冲区及构造原语](03-memory-and-ownership.md#mem-new-delete)。
  - 加载上层标准库时绑定可选项 `DefaultMap`。缺失时的处理见 [`type-stdlib-bridge`](02-types-and-conversions.md#type-stdlib-bridge)。
- **核心包自举**。编译 `std.core` 自身时，驱动开启内部构建模式（如 `--building-core`），关闭外部 `std.core` 自动加载。Sema 校验语言项的声明和签名，将映射表与泛型模板体写入 `.inkmeta`。编译普通包时，`SemaSession` 按 [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin) 加载随工具链分发的元数据，恢复 `WellKnownItems` 与隐式 Prelude。
- **脱糖**。Sema 通过 `WellKnownItems` 和协议方法将[范围表达式](02-types-and-conversions.md#type-builtin-range)、[`for-in`](05-expressions-and-flow.md#iter-for-in)、[调用 `toString` 的字符串拼接](05-expressions-and-flow.md#op-builtin-eq-string)、[协议集合字面量](05-expressions-and-flow.md#op-collection-literal)与[自定义显式转换](02-types-and-conversions.md#conv-cast)降低为结构体构造、静态或实例方法调用（含泛型）与 HIR 循环。
- **后续处理**。单态化、`ComptimeEvaluator`、MIR / IR 降低及 VM 链接复用普通函数管线。优化器可按 `DefId` 识别核心实现并内联计数循环，或在满足运行期 as-if 语义时，将协议字面量中连续的纯常量项合并为 `.rodata` 表后循环插入。

---

### arch-sema-attr-pipeline

**属性注册、求值与解码** `[DONE]`

1. **注册**。`SemaContext` 启动时将 [`attr-model`](08-comptime-and-metaprog.md#attr-model) 中的内置属性注册到 `std.builtin` 并导入隐式 Prelude。内置属性与用户的 `AttributeDecl` 共用 `AttributeDef`。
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
