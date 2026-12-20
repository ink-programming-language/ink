# 编译期求值器与元编程实现

### arch-sema-comptime

**`ComptimeEvaluator` 资源配置、指针出处模型与增量缓存依赖** `[DONE]`

下表给出[编译期资源](../semantic/08-comptime-and-metaprog.md#ct-limits-io)和[模板递归实例化](../semantic/07-generics.md#gen-packs-and-value-params)的上限配置。各项均计划加入 [`config.def`](../../src/include/ink/core/config/config.def)，当前构建尚未提供。

| 计划配置项 | 对应计数器 |
| --- | --- |
| `ComptimeMaxSteps` | 解释器执行步数 |
| `ComptimeMaxCallDepth` | 解释器调用深度 |
| `ComptimeMaxHeapBytes` | 存活堆分配的目标 ABI 字节数 |
| `ComptimeMaxHeapSlots` | 存活堆分配的纯编译期逻辑槽数 |
| `TemplateMaxInstantiationDepth` | 模板递归实例化深度 |

物化资格、静态子偏移和求值结束时的检查见 [`ct-materialize`](../semantic/08-comptime-and-metaprog.md#ct-materialize)。解释器使用以下数据结构。

- **分配账本**。`ComptimeAllocTable` 为每个 `ComptimeLocal` 和 `ComptimeHeap` 分配块记录 `{ElemType, Cap, InitBitmap, IsFreed}`。`InitBitmap` 记录槽位状态，求值帧另存[局部绑定的清理状态](../semantic/04-calls-and-lifecycle.md#drop-order)。堆分配按元素类型选用字节或槽位计数器，分配和释放时按容量更新对应计数器。构造期间的字段状态与 `InitBitmap` 的更新见 [`arch-sema-construction`](semantic.md#arch-sema-construction)。
- **指针**。`ConstPtrVal` 保存 `{OriginKind, TargetId, Position}` 和只读或可写标记。
  - `OriginKind` 在常数时间内区分账本分配、`Null`、[`StaticGlobal(G)`](semantic.md#arch-sema-session)、`FunctionSym(DefId)`、编译期只读副本和静态只读字节序列。
  - `Position` 对有目标布局的存储使用 `ByteOffset`，元素步幅取自[目标对象尺寸](../semantic/09-layout-and-ffi.md#layout-struct-default)。对纯编译期存储使用 [`ct-slot-addressing`](../semantic/08-comptime-and-metaprog.md#ct-slot-addressing) 中的子对象路径和槽下标。访问槽内有布局的子对象时保留路径和槽下标并记录子对象内的字节偏移。
  - **借用有效性**。解释器为子对象借用保留沿途各级对象的寿命标识（含联合体活跃字段自身），配合槽位身份和 `InitBitmap` 检查 [`escape-lifetime`](../semantic/03-memory-and-ownership.md#escape-lifetime) 与 [`union` 活跃字段](../semantic/03-memory-and-ownership.md#mem-union-pod)。解引用或通过切片访问元素前校验该标识，避免地址复用时接受旧借用。寿命标识不参与地址比较，也不写入运行期指针。
- **句柄**。字节码求值时将符号编码为带高位标签的句柄并反查账本。反射句柄单独表示为 `RuntimeTypeInfoVal(TypeId)`。段选择与重定位见 [`arch-sema-hir-hooks`](semantic.md#arch-sema-hir-hooks)。
- **内置类型的字段访问**。解释器按[切片](../std/builtin.md#切片)和[字符串](../std/string.md#字节视图)的声明向方法体提供字段值。切片的 `data` 保留 `ConstPtrVal` 的来源与起点，`count` 为当前视图长度。字符串的 `data` 指向解释器可读的 UTF-8 序列，`taggedLen` 按[目标位宽和存储种类](../semantic/09-layout-and-ffi.md#layout-pointer-abi)编码。不得把宿主地址解释为 Ink 指针。物化仍按[各类型专用规则](../semantic/08-comptime-and-metaprog.md#ct-materialize)生成符号和重定位。
- **增量缓存**。`.inkmeta` 为跨包求值保存所需的静态初值、符号身份及依赖信息。复用初值前校验其声明类型、初始化器、执行过的函数体和实际读取的初值等传递依赖。失效后重新求值并替换旧依赖。若缓存函数求值结果，命中时仍须按当前上下文检查并登记该调用实际读取的静态初值。
- **外部文件依赖**。对实际执行的 [`readFile` 和 `readFileBytes`](../semantic/08-comptime-and-metaprog.md#ct-limits-io)，在所属模块的外部文件依赖表中登记原始路径、解析基准、路径解析结果和读取结果，包括返回无值的调用。解析成功时同时保留规范路径。发生越界访问或有副作用的 I/O 时，该模块默认不能直接复用纯编译缓存。
- **缓存复验**。复用前按原基准重新解析路径，复查沙箱、读取权限和文件内容。文件创建、删除、内容或读取权限变化、符号链接改指均使对应依赖失效。依赖失效或无法可靠复验时禁止复用受影响的缓存，须重新求值。

---

### arch-sema-quote-hygiene

**`quote` 的卫生标记与插值** `[DONE]`

- **标记表**。`SemaSession` 维护紧凑的只增表 `HygieneTable`。每个标识符与声明节点用 32 位 `HygieneId` 索引表项，无需复制符号表快照或改名。
  - `HygieneEntry` 保存 `{OriginModule, Marks, IsCallSite}`。`Marks` 记录 `ScopeMark` 链和展开标记，每次 `quote` 或 `@decorator` 展开分配唯一的 `ExpansionMark`。
  - 普通源码按词法层级记录 `ScopeMark`。对模板自有节点追加本次的 `ExpansionMark`。局部查找从满足 `Binding.Marks ⊆ Ref.Marks` 的声明中选取标记集最具体者。
  - `IsCallSite` 为假表示 `DefinitionSite`，为真表示 `CallSite`，后者仍保留生成它的展开标记。标记归属、名称查找与可见性见 [`meta-quote-hygiene`](../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene)。
- **插值**。`ComptimeEvaluator` 用 `SubstitutionOwner` 与 `SubstitutionIndex` 在当前 [`ParsedCodeSlot::SubstitutionOwner`](../../src/include/ink/frontend/parser/parser.h) 内定位[本层插值](../semantic/08-comptime-and-metaprog.md#meta-quote-hygiene)。嵌入子 `Code[Kind]` 时保留原 `HygieneId`，嵌入 `type` 与可物化常量值时直接挂接已解析语义节点。
  - 现有 [`ast::SpliceExpr`](../../src/include/ink/frontend/ast/ast_expr.h) 已保存这两个字段。
  - [主文法](../Ink-grammar-Rules.bnf)中的 `DynamicIdent` 是产生式名。计划中的前端节点 `DynamicIdent` 也需提供这两个字段，当前 AST 尚无同名节点。
