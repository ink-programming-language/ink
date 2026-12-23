# `ink::sema::reflect` 编译期反射与运行期类型元数据规划

- **源码路径**：`src/include/ink/sema/reflect/`（`comptime_reflect_builder.h`、`runtime_reflect_planner.h`、`runtime_reflect_plan.h`）、`src/lib/sema/reflect/`
- **关联规范**：[`reflect-type-kind`](../../semantic/10-reflection.md#reflect-type-kind)、[`reflect-type-name`](../../semantic/10-reflection.md#reflect-type-name)、[`meta-reflect-comptime`](../../semantic/10-reflection.md#meta-reflect-comptime)、[`meta-reflect-members`](../../semantic/10-reflection.md#meta-reflect-members)、[`meta-reflect-attribute`](../../semantic/10-reflection.md#meta-reflect-attribute)、[`meta-reflect-signature`](../../semantic/10-reflection.md#meta-reflect-signature)、[`reflect-runtime`](../../semantic/10-reflection.md#reflect-runtime)、[`reflect-runtime-lookup`](../../semantic/10-reflection.md#reflect-runtime-lookup)、[`reflect-runtime-field`](../../semantic/10-reflection.md#reflect-runtime-field)、[`reflect-identity`](../../semantic/10-reflection.md#reflect-identity)、[`reflect-enum`](../../semantic/10-reflection.md#reflect-enum)、[`reflect-interfaces`](../../semantic/10-reflection.md#reflect-interfaces)、[`layout-type-desc`](../../semantic/09-layout-and-ffi.md#layout-type-desc)、[`ffi-type-key`](../../semantic/09-layout-and-ffi.md#ffi-type-key)

---

### arch-sema-reflect-comptime

**编译期反射构造器（`ComptimeReflectBuilder`）、声明骨架与属性记录槽** `[DONE]`

`ComptimeReflectBuilder` 负责在 Phase 1 展开期、Phase 2 签名定型期与 Phase 4 静态校验期，按 [`10-reflection.md`](../../semantic/10-reflection.md) 与 [`meta-decorator-views`](../../semantic/08-comptime-and-metaprog.md#meta-decorator-views) 组装所有 `std.builtin` 编译期反射与装饰器视图结构体（`TypeInfo`、`FieldInfo`、`MethodInfo`、`ParamInfo`、`TemplateParamInfo`、`VariantInfo`、`DiscriminantValue`、`AttrInfo`、`FuncInfo` 及全部 `*DeclInfo`），结果以 [`ComptimeValue`](comptime.md#arch-sema-comptime) 驻留并经 [`QueryEngine`](query.md#arch-sema-query) 与 [`SemaSession::ReflectTypeInfoCache`](session.md#arch-sema-session) 记忆化缓存。

## 核心构建不变量

[`WellKnownItems::identify`](session.md#arch-sema-core-items) 按规范类型的定义身份识别 [`meta-reflect-decl-identity`](../../semantic/10-reflection.md#meta-reflect-decl-identity) 所列的记录。构造器合成、调用检查和元数据解码复用这一分类。不能按 `Info` 后缀、公开字段形状或是否含有此类成员识别。

`ComptimeReflectBuilder` 组装这些记录时从所选声明写入[隐藏绑定](comptime.md#arch-sema-comptime)。声明引用保留来源，包括同名重载、继承方法及采纳的接口默认体。另存该条目用于绑定的宿主和实例，不能由公开的 `name`、`ownerType` 或 `sourceInterface` 重建。非成员 `FuncDeclInfo` 仍有函数声明身份。宿主尚未具体化的[定义期骨架](../../semantic/08-comptime-and-metaprog.md#meta-decorator-views)保留原声明上下文，不触发提前实例化。

1. **`typeInfo(T)` 与 `declShape(T)` 的职责隔离**
   - `typeInfo(T)` 经 `QueryEngine(ReflectTypeInfo)` 拉取：要求目标类型已完成 Phase 2 签名、元数据与布局封口（对非 `IsComptimeOnly`、非 `Opaque`、非 `Interface`、非 `void` 类型回填 `size`/`align`；对 `enum` 分别从 `NominalTypeInfo::EnumTagType` 与 `TypeLayout::EnumStorageType` 回填 `tagType` 与 `tagStorageType`，见 [`reflect-enum`](../../semantic/10-reflection.md#reflect-enum)）；返回完整结构与成员元数据。
   - `ComptimeReflectBuilder::buildTypeInfo` 与 `RuntimeReflectPlanner::buildTypeMetadata` 共用 `formatReflectTypeName`，按 [`reflect-type-name`](../../semantic/10-reflection.md#reflect-type-name) 分别填充 `TypeInfo.name` 和 `RuntimeTypeMetadataRecord::CanonicalName`。格式化器从 [`hir::TypeId`](../hir/types.md#arch-hir-types) 读取类型结构，复用[类型键编码](types.md#arch-sema-type-key)所用的声明路径、`DeclOrigin` 和 `MonomorphKey::CanonicalArgs`。用 `GenericArg::ValueType` 解释由 `ValueArg` 索引的 [`ConstValPool`](comptime.md#arch-sema-comptime) 记录。枚举取 `EnumTagType`，聚合值经[逻辑元素视图](comptime.md#账本的物理存储)递归访问。跨包使用[还原的声明与类型](../inkmeta/schema.md#arch-inkmeta-reflection)和[常量](../inkmeta/schema.md#arch-inkmeta-values)，无需原始实参拼写、导入作用域或子类型的 `TypeInfo`。
     - 按[规范拼写](../../semantic/10-reflection.md#reflect-type-name)从函数类型节点输出 ABI、参数及结果，不拼接源文本。匿名扩展从[绑定后的目标](types.md#arch-sema-extend)与具体宿主实参构造展示段，跨包恢复同一目标。比较空白、尾逗号和导入别名各异的声明，并核对泛型扩展方法内局部类型的编译期、运行期全名逐字节一致。
     - 格式化前构造拼写片段图。键含规范类型或定型值及拼写上下文（包括是否在扩展首段省略模块路径）。用显式后序栈逐节点缓存 UTF-8 长度，计入标点、分隔、转义与值文本。每条边都加上子片段长度，重复边可按次数乘加。以[名称长度限制](../../semantic/10-reflection.md#reflect-type-name)中适用的最小值为界，先比较剩余额度，溢出即标记超限，不回绕，也不创建展开串。实现另有公开预算时，预算及版本随有效工具链配置复验。单独做声明查找、类型判等或键编码不调用格式化器。
     - 通过后才为最终文本分配存储，按图依次输出。超限交付 [`INK-S0948`](diagnostics.md#编译期求值反射与封口-ink-s0900)。编译期用 `QuerySource`、`QuerySpan`，运行期规划用对应反射声明并关联实例化点。不要在诊断参数、追踪信息或只读数据中展开失败的名字。回归覆盖[递归复用的函数类型向量](../../semantic/09-layout-and-ffi.md#ffi-type-key)在 32 位目标的 `T₃₀`、64 位目标的 `T₁₂₈`、精确边界两侧和只计算类型键。
   - `declShape(T)` 经 `QueryEngine(DeclShapeView)` 拉取：仅允许查询由 Ink 源码声明定义的用户复合类型或接口（`struct`、`class`、`union`、`enum`、`interface`），显式排除 `std.builtin` 内置表示类型（`WellKnownItemKind::SliceType`/`MutSliceType`/`StringType`）、其余内置标量/复合类型及无体 FFI 不透明类型（违规报 [`INK-S0942`](diagnostics.md#编译期求值反射与封口-ink-s0900)，见 [`meta-expand-order`](../../semantic/08-comptime-and-metaprog.md#meta-expand-order)）；对接口 `I` 调用 `declShape(I)` 亦纳入已展开父接口的继承方法并保留各自来源接口区分（[`iface-disambig`](../../semantic/06-oop-and-interfaces.md#iface-disambig)）；可在任意合法编译期表达式中调用以获取目标的声明骨架 `TypeDeclInfo`，触及同 SCC 尚未定型的循环骨架依赖时报 [`INK-S0152`](diagnostics.md#模块导入与查询环-ink-s0100)。
2. **`TypeKind` 映射与纯编译期结构保留（[`reflect-type-kind`](../../semantic/10-reflection.md#reflect-type-kind)）**
   - 按 `WellKnownItems::identify` 识别 `string`/`slice`/`mut_slice` 分别映射为 `String`/`Slice`/`MutSlice`；`optional[T]`、反射/装饰器结构体与属性记录按普通 `Struct` 映射；`IsComptimeOnly` 独立填充，不抹除结构 `TypeKind`。
3. **成员清单与方法排序（[`meta-reflect-members`](../../semantic/10-reflection.md#meta-reflect-members)）**
   - 编译期和运行期共用同一成员遍历器。每层以实际 `(ContainerDef, InstanceKey)` 取得[实例容器内的 `OrderedDecls` 和 `DeclarationPositions`](expand.md#arch-sema-decl-position)，沿直接基类递归时换用该基类的实例键。条件成员在不同实例中缺席或改变后续序号时，不能从共享模板头推算位置。`buildFieldInfo` 接收字段声明、声明宿主与从 [`TypeLayout`](types.md#arch-sema-layout-ffi) 取得的可选偏移。`fields` 与 `staticFields` 共用此入口。
   - `collectOrderedMethods` 构建两阶段共用的 `ReflectMethodEntry` 清单，跳过包装器的 [`OriginalImplDef`](expand.md#arch-sema-decorators)。动态名访问与反射调用显式 `__move_assign__` 时复用[源码调用与提取检查](check.md#arch-sema-typecheck)。
     1. 类虚槽用 [`NominalHierarchyInfo::VirtualIntroDecls`](types.md#arch-sema-nominal-hierarchy) 定位条目，`HierarchyBuilder::resolveClassVirtual(ClassType, Slot)` 填充 `SelectedMethod`。
     2. 接口部分遍历 `NominalHierarchyInfo::AllInterfaces`，以 `InterfaceMethodIdentity` 去重。实现类型从 `InterfaceSlotBinding` 读取 `IsAdoptedDefault`、`DefaultOriginInterface` 与绑定目标。
   - 以 `SelectedMethod` 的声明和实例键取签名、挂载及运行期 Tag。计算可见性时，将 `IsAdoptedDefault` 传给 [`VisibilityChecker`](resolve.md#可见性边界visibilitychecker) 的 `IsAdoptedInterfaceDefault`。
4. **签名展开与函数标记（[`meta-reflect-signature`](../../semantic/10-reflection.md#meta-reflect-signature)）**
   - 函数的 `DeclInfo`、`FuncDeclInfo`、`FuncInfo` 和 `MethodInfo` 共用所选声明的 [`SemDeclHeader::IsComptime`](session.md#arch-sema-session) 填充 `isComptime`，`buildDecoratorTargetView` 无需等待子视图定型。`RuntimeReflectPlanner` 按 [`reflect-runtime-lookup`](../../semantic/10-reflection.md#reflect-runtime-lookup) 筛选方法时使用[具体签名定型后](types.md#arch-sema-type-resolve)的 `SemFunctionDetail::IsComptimeOnly`。
   - [协程声明](check.md#arch-sema-async)的 `TypeInfo.funcRet` 和定型视图的 `retType` 读取 `SemFuncSig::ReturnType`。展开视图沿用 `ReturnTypeSyntax`。不把协程体结果、生成器元素槽、挂起计划或私有恢复入口投影为[签名元数据](../../semantic/10-reflection.md#meta-reflect-signature)。
   - `FuncInfo` 和 `MethodInfo` 共用形参构建入口，按 [`SemSignatureDetail::Params`](session.md#arch-sema-session) 中的声明位置关联[参数包展开](generics.md#参数包展开归属packexpander)结果，避免从 ABI 形参槽反推逻辑形参。
   - `FuncDeclInfo.isVirtual` 在[阶段骨架](#arch-sema-stage-views)上计算。定型后以[分派表](types.md#arch-sema-nominal-hierarchy)和所选声明计算有效标记，供 `FuncInfo`、`ReflectMethodEntry::IsEffectiveVirtual` 和运行期方法表共用。
5. **`AttrInfo` 标准化文本与隐藏用户记录槽（[`meta-reflect-attribute`](../../semantic/10-reflection.md#meta-reflect-attribute)）**
   - `buildAttrInfo` 按 [`meta-reflect-attribute`](../../semantic/10-reflection.md#meta-reflect-attribute) 构造 `rawArgs`，读取[挂载记录](expand.md#arch-sema-attr-pipeline)的 `BuiltinKind`、`IsEvaluated`、`EvaluatedArgs` 和 `RawLintIdentifiers`。裸 Lint 名直接从名称列表取得，不能用抑制掩码反推。自定义项通过 `AttrDefId` 取声明规范名，内置项通过 `BuiltinKind` 取登记名。与 `collectRuntimeTags` 共享短名提取，不从 `MetaPath` 字面拼写、记录类型展示名或原始实参恢复。
   - 将[挂载](expand.md#arch-sema-attr-pipeline)的 `ReadonlyRecordSlotId` 原样写入 `ComptimeValue::HiddenAttrRecordSlotId`，包括无效值。用户自行构造 `AttrInfo` 时按 [`meta-reflect-attribute`](../../semantic/10-reflection.md#meta-reflect-attribute) 保持无效。
   - `AttrInfo.asRecord[T]()` 校验 `T` 为合法指针目标（否则报 [`INK-S0943`](diagnostics.md#编译期求值反射与封口-ink-s0900)），比对槽内记录精确类型与 `T`：匹配返回 `ConstPtrVal{Origin = AttrRecordSlot, IsReadonly = true}`，否则返回 `Null`。

#### arch-sema-stage-views

**展开期视图的身份和骨架** `[DONE]`

[`meta-decorator-views`](../../semantic/08-comptime-and-metaprog.md#meta-decorator-views) 确定各视图的可见信息。`ComptimeReflectBuilder` 对 `declShape` 和展开期装饰器的声明视图按以下步骤保留依据。

1. 以目标、宿主及实例为范围，按[展开顺序](../../semantic/08-comptime-and-metaprog.md#meta-expand-order)为初始骨架及每次已提交的装饰器输出从零连续编号。进入装饰器时取本次输出前的 `StageOrdinal`，`declShape` 取查询成功时的骨架。重查同一阶段沿用原编号，求值次数与模块调度不参与编号。
2. `OrderedEntries` 首项为 `Target`，随后按视图各列表的实际顺序保存基类、成员、签名项及属性。条目保留声明或语法根、第一阶段绑定、已确定的类型与当时可见的挂载序号。尚未定型时 `ResolvedType` 无效。`Wrap` 另记 `OriginalImplDef`。编号、子视图和条目均来自同一阶段，单独取得的子视图保留其对应骨架，不能用最终成员表重建。
3. [`SemaSession`](session.md#arch-sema-session) 将条目及其切片冻结后登记 `StageViewRecord`，用完整记录的身份取得 `StageViewId`，写入 `ComptimeValue::HiddenStageView`。不依赖早期骨架的最终反射结果与普通用户记录不带此引用。仅对[可达常量携带的阶段记录](../inkmeta/schema.md#arch-inkmeta-stage-view)发布并保留所引语法。回归时交换 `@deriveEq` 和 `@dirtyFlag` 的次序，检查捕获视图在跨包往返前后的字段列表。

```cpp
namespace ink::sema
{
    // 记录定义在 sema_records.h，供会话与视图构造器共用。
    enum class StageShapeKind : std::uint8_t
    {
        Target,
        Base,
        Member,
        SignaturePart,
        Attribute,
    };

    struct StageShapeEntry
    {
            StageShapeKind Kind = StageShapeKind::Target;
            hir::DefId DeclDef;
            const hir::MonomorphKey* InstanceKey = nullptr;
            std::variant<std::monostate, const frontend::ast::Decl*, const frontend::ast::Expr*, const frontend::ast::TypeNode*, const frontend::ast::BaseItem*, const frontend::ast::AttrItem*> Syntax;
            const Phase1BindingTable* Bindings = nullptr;
            hir::TypeId ResolvedType;
            std::span<const std::uint32_t> VisibleAttrOrdinals;
    };

    struct StageViewRecord
    {
            hir::DefId TargetDef;
            hir::DefId HostDef;
            const hir::MonomorphKey* InstanceKey = nullptr;
            std::uint32_t StageOrdinal = 0;
            hir::TypeId ViewType;
            hir::DefId OriginalImplDef;
            std::span<const StageShapeEntry> OrderedEntries;
    };

    struct ReflectMethodEntry
    {
            hir::ResolvedMethodRef SelectedMethod; // 完整保留泛型基类/方法实例键 MonomorphKey*
            hir::TypeId DeclaringOwnerType;        // 方法实际声明宿主类型（供 DeclIdentityKey 与详情查询使用）
            hir::TypeId SourceInterface;           // 无来源接口时为无效 TypeId
            bool IsAdoptedDefault = false;
            bool IsEffectiveVirtual = false;
    };

    class ComptimeReflectBuilder final
    {
        public:
            ComptimeReflectBuilder(SemaSession& Session, const SemaServices& Services);

            // 构造完整 TypeInfo（经 QueryEngine(ReflectTypeInfo) 与 SemaSession::storeReflectTypeInfo 记忆化）。
            ExpansionResult<ComptimeValue> buildTypeInfo(hir::TypeId TargetType, core::SourceId QuerySource, core::SourceRange QuerySpan);

            // 构造声明骨架 TypeDeclInfo（用于 declShape(T) 及 @decorator(Type) 视图）。
            ExpansionResult<ComptimeValue> buildDeclShape(hir::TypeId TargetType, core::SourceId QuerySource, core::SourceRange QuerySpan);

            // 构造静态校验期具体函数视图 FuncInfo（用于 DecoratorRoleKind::StaticValidate）。
            ExpansionResult<ComptimeValue> buildFuncInfo(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, core::SourceId QuerySource, core::SourceRange QuerySpan);

            // 按挂载上下文、阶段标志与装饰器首参类型构造目标视图（展开期：DeclInfo/TypeDeclInfo/FuncDeclInfo/FieldDeclInfo/VarDeclInfo/WrapFuncInfo；校验期：DeclInfo/TypeInfo/FuncInfo/FieldInfo 等）。
            ExpansionResult<ComptimeValue> buildDecoratorTargetView(hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId FirstParamType, bool IsStaticValidationPhase, std::optional<hir::DefId> OriginalImplDef, core::SourceId QuerySource, core::SourceRange QuerySpan);
            ComptimeValue buildFieldInfo(hir::DefId FieldDef, hir::TypeId OwnerType, std::optional<std::uint64_t> FieldOffset) const;

            // 供 ComptimeReflectBuilder 与 RuntimeReflectPlanner 共享的两步方法表排序器。
            std::vector<ReflectMethodEntry> collectOrderedMethods(hir::TypeId NominalType) const;

            // 构造单个 AttrInfo（含内置 rawArgs 规范化与隐藏自定义记录槽）。
            ComptimeValue buildAttrInfo(const struct AppliedAttribute& Attr) const;

            // 实现 AttrInfo.asRecord[T]() 内建求值。
            std::expected<ConstPtrVal, core::Diagnostic> evalAttrAsRecord(const ComptimeValue& AttrInfoVal, hir::TypeId ExpectedRecordType, core::SourceId CallSource, core::SourceRange CallSpan) const;

            // 按 reflect-interfaces 的 BFS + 拓扑序计算直接接口与全部接口列表。
            void computeInterfaceLists(hir::TypeId QueryType, std::vector<hir::TypeId>& OutDirect, std::vector<hir::TypeId>& OutAll) const;

        private:
            std::vector<std::string> formatBuiltinAttrRawArgs(const struct AppliedAttribute& Attr) const;
            ComptimeValue buildMethodInfo(const ReflectMethodEntry& Entry, hir::TypeId HostType) const;
            ComptimeValue buildVariantInfo(hir::DefId VariantDef, hir::TypeId EnumType) const;
            ComptimeValue buildOptionalValue(hir::TypeId InnerType, std::optional<ComptimeValue> Payload) const;

            SemaSession& Session;
            const SemaServices& Services;
    };
} // namespace ink::sema
```

---

### arch-sema-reflect-runtime

**运行期反射元数据规划（`RuntimeReflectPlanner`）、`TypeDesc` 与动态类型扩展点** `[PARTIAL]`

`RuntimeReflectPlanner` 在 Phase 5（[`SemaDriver::runPhase5SealPackage`](driver.md#arch-sema-driver)）执行，消费 Phase 2 封口的布局/接口表与 [`ReachabilityCollector`](emission.md#arch-sema-emission) 收集的可达类型集，产出不可变的 `RuntimeReflectPlan`，供 [`GlobalDataEmitter`](../codegen/emit.md#arch-codegen-globals) 发射只读全局元数据节并供 [`InkMetaSerializer`](../inkmeta/schema.md#arch-inkmeta-reflection) 持久化反射索引。

## 1. 两层只读元数据分离

| 元数据层 | 发射对象 | 关键内容与用途 |
| --- | --- | --- |
| **`TypeDescRecord`**（[`layout-type-desc`](../../semantic/09-layout-and-ffi.md#layout-type-desc)） | [运行期类型收集](emission.md#arch-sema-template-reachability)返回的 `reachableRuntimeTypes()`，包括只需身份的目标。仅在[需要目标布局](types.md#arch-sema-layout-ffi)时读取尺寸和对齐 | 底层 `TypeDesc` 固定四字段（`TypeKindOrdinal`、`DirectBaseType`——不按 `#[reflect]` 过滤，供 `is`/`dynCast` 沿基类链遍历、`TypeKeyHash64`、`TypeKeyBytes`），并配套记录链接属性 `Linkage`（取自 `ReachabilityCollector::EmittedTypePlan`）及供虚表/接口表头（[`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)）发射的 `Size`、`Align`、`HasRttiMetadata` 与按 `(IfaceTypeKeyHash64, IfaceTypeKeyBytes)` 升序排布的 `InterfaceIndexEntry[]`（仅存结构化 `hir::TypeId`，符号名由 [`SymbolMangler`](types.md#arch-sema-mangler) 统一派生） |
| **`RuntimeTypeMetadataRecord`**（[`reflect-runtime`](../../semantic/10-reflection.md#reflect-runtime)） | 同一收集器返回的 `reachableReflectTypes()` | 完整 `RuntimeTypeInfo` 后端只读表：[规范名](../../semantic/10-reflection.md#reflect-type-name)、种类、尺寸/对齐（接口为 `0`）、直属基类反射引用（绝不跳过未标 `#[reflect]` 的中间基类）、按 [`reflect-interfaces`](../../semantic/10-reflection.md#reflect-interfaces) 过滤保留原序的接口 `hir::TypeId` 列表、完整 `fields[]`（含未标 `#[reflect]` 基类的实例字段）、[过滤后的方法清单](../../semantic/10-reflection.md#reflect-runtime-lookup) `methods[]`、`variants[]` 与已物化 `RuntimeTagRecord[]` |

## 2. 关键语义规则落实

1. **反射查询原语静态检验（[`reflect-runtime`](../../semantic/10-reflection.md#reflect-runtime)）**：
   - `runtimeTypeInfo(T)` 要求 `T` 为标有 `#[reflect]` 且 `!IsComptimeOnly` 的具体类型或具体接口，否则报 [`INK-S0940`](diagnostics.md#编译期求值反射与封口-ink-s0900)；编译期仅允许传递、判等或物化 `RuntimeTypeInfo` 句柄，在编译期调用其方法或调用 `runtimeTypeOf`/`runtimeSizeOf`/`runtimeAlignOf` 报 [`INK-S0941`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
   - `runtimeTypeOf(obj)`、`runtimeSizeOf(obj)`、`runtimeAlignOf(obj)` 要求参数为多态 `class` 值/引用/指针或接口存在类型（含只读形态），否则报 [`INK-S0944`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
   - 禁止用户源码直接构造五种运行期反射句柄（`RuntimeTypeInfo`、`RuntimeFieldInfo`、`RuntimeMethodInfo`、`RuntimeVariantInfo`、`RuntimeTagInfo`），违者报 [`INK-S0945`](diagnostics.md#编译期求值反射与封口-ink-s0900)。
   - 在[内建方法签名校验](session.md#arch-sema-builtin-methods)及其跨包恢复时核对[查找方法](../../semantic/10-reflection.md#reflect-runtime)的名称形参模式。调用降低沿只读引用参数路径传入字符串地址，临时名称保持到调用结束。方法签名反射也取同一声明。用静态名、临时拼接和复用动态名分别验证未命中及重载选择，查找本身不产生字符串拷贝或额外分配。
2. **字段与 Tag 访问安全键（[`reflect-runtime-field`](../../semantic/10-reflection.md#reflect-runtime-field)、[`reflect-runtime-lookup`](../../semantic/10-reflection.md#reflect-runtime-lookup)）**：
   - 每个 `RuntimeFieldRecord` 写入查询宿主 `QueryHostTypeKey`（区分 `Base.x` 与派生类 `Derived` 继承视图中的 `x`）、声明宿主 `OwnerTypeKey`、字段自身 `FieldTypeKey`（与 `fieldType()` 是否标注 `#[reflect]` 无关）、有效对齐 `EffectiveAlign`、`IsPacked`、`IsRef`、`IsConst` 与 `IsMutable`。这些字段的含义与取址条件见 [`reflect-runtime-field`](../../semantic/10-reflection.md#reflect-runtime-field)。
     - 非泛型 `rawPtrConst` 与 `rawPtrMut` 仅需偏移和对应的写权限信息。
      - `getPtr[T]` / `getMutPtr[T]` 的具体实例按[字段地址查询的生成条件](#arch-sema-reflect-field-access)准备参数。
   - `collectRuntimeTags` 按[挂载目标身份](../../semantic/10-reflection.md#reflect-identity)写入 `TargetKind` 和 `TargetIdentityKeyBytes`。在一个目标内按展开后的挂载顺序遍历，按具体记录类型的完整 `RecordTypeKeyBytes` 分别从零计数，写入 `TypeOccurrence`。`AttrName` 由 `buildAttrInfo` 使用的声明短名提取逻辑填写。`MaterializedRecordConst` 引用[属性绑定](expand.md#arch-sema-attr-pipeline)已物化的运行期常量。不能用源码挂载索引 `MountOrdinal` 代替同型序号。例如同一目标上依次挂载 `A, B, A`，`TypeOccurrence` 序列为 `0, 0, 1`。`rawData` 和 `asPtr` 命中时均定位此常量，按[目标布局](../../semantic/09-layout-and-ffi.md#layout-struct-default)为记录保留尺寸及对齐。在空记录、含静态指针、重复挂载及记录未标反射的情形分别验证两入口所得地址与[句柄判等](../../semantic/10-reflection.md#reflect-identity)。
   - `findField(name)` 在 `fields[]` 自末向前扫描以在跨模块基类私有字段同名时优先命中派生类字段；`findMethod` / `findMethod[I]` 按 `methods[]` 正序返回首个匹配条目，其中 `findMethod[I]` 要求 `I` 为具体接口（非接口报可 SFINAE 捕获的 [`INK-S0946`](diagnostics.md#编译期求值反射与封口-ink-s0900)）并按 `SourceIfaceKeyBytes` 精确比较，不要求 `I` 标有 `#[reflect]`。
3. **跨模块句柄身份判等（[`reflect-identity`](../../semantic/10-reflection.md#reflect-identity)）**
   - `RuntimeMethodRecord` 从通过[成员登记](resolve.md#arch-sema-member-registration)和签名校验的声明构建。`DeclIdentityKey` 不额外追加方法的 `HygieneId`、展开点或产物序号。`SelectedMethod` 仍保留实际选中的声明及实例键。
   - 规划器为跨模块和跨动态库比较保留规范身份键。`RuntimeVariantRecord` 用 `IsSigned` 选择 `SignedVal` 或 `UnsignedVal`，与 `EnumTypeKeyBytes` 一起提供变体身份。

> [!NOTE]
> **`[OPEN]` 动态类型构建扩展点**：[`reflect-dynamic-type`](../../semantic/10-reflection.md#reflect-dynamic-type)、[`reflect-dynamic-build`](../../semantic/10-reflection.md#reflect-dynamic-build)、[`reflect-dynamic-property`](../../semantic/10-reflection.md#reflect-dynamic-property)、[`reflect-dynamic-method`](../../semantic/10-reflection.md#reflect-dynamic-method)、[`reflect-dynamic-attribute`](../../semantic/10-reflection.md#reflect-dynamic-attribute)、[`reflect-dynamic-object`](../../semantic/10-reflection.md#reflect-dynamic-object) 与 [`reflect-dynamic-lifetime`](../../semantic/10-reflection.md#reflect-dynamic-lifetime) 均尚未定案。本设计刻意将底层布局/多态分派表 `TypeDescRecord` 与反射成员表 `RuntimeTypeMetadataRecord` 解耦，并在 `RuntimeTypeMetadataRecord` 预留 `IsStaticCompilerEmitted` 标记位，待动态类型规范定型后再无缝接入运行期注册表，当前不预设动态类构建 API。

### arch-sema-reflect-field-access

**字段地址查询的生成条件** `[DONE]`

先完成调用与返回指针类型检查，再用 [`HirCallDesc::IntrinsicTargetType`](../hir/nodes.md#arch-hir-exprs) 记录具体 `T`。发射时以该类型查询 `RuntimeReflectPlan` 的 `TypeDescRecord`，按 [`reflect-runtime-field`](../../semantic/10-reflection.md#reflect-runtime-field) 规划具体实例。

- 若 `T` 是合法的指针目标，却不可能成为按值实例字段（如[接口](../../semantic/06-oop-and-interfaces.md#iface-polymorphism)或[无体 FFI 类型](../../semantic/09-layout-and-ffi.md#ffi-link-symbol)），保留接收者和实参的求值、清理与发散路径。正常返回时生成该指针类型的空值，接口指针按[指针布局](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)清空全部槽。此路径不请求 `T` 的对齐，不能用它掩盖类型或布局错误。
- 其他实例携带 `T` 的规范类型键和目标布局对齐。运行期通过字段类型及引用类别检查后，再用 `EffectiveAlign` 判定能否借用，不能仅凭 `IsPacked` 排除字段。
- [调用方的实际宿主前提](../../semantic/10-reflection.md#reflect-runtime-field)不生成额外的动态类型或实址对齐探测。字段检查只使用 `RuntimeFieldRecord` 的静态属性。核对打包外层取出的原始字节地址不会获得内层类型化对齐保证，合法宿主的低对齐字节字段仍可命中，错误宿主不编造正常空结果。

```cpp
namespace ink::sema
{
    // 所有 RuntimeReflectPlan 记录仅持有结构化 hir::TypeId / hir::DefId，不冗余缓存预修饰字符串；
    // 最终目标符号名由下游统一调用 sema::SymbolMangler（types.md#arch-sema-mangler）按需派生。
    struct InterfaceIndexEntry
    {
            hir::TypeId InterfaceType;
            std::uint64_t IfaceTypeKeyHash64 = 0;
            std::vector<std::uint8_t> IfaceTypeKeyBytes;
    };

    struct TypeDescRecord
    {
            hir::TypeId TargetType;
            hir::TypeId DirectBaseType; // 不按 #[reflect] 过滤，供 is/dynCast 沿 base 链遍历；非派生类为无效 TypeId
            MachineLinkageKind Linkage = MachineLinkageKind::LocalInternal; // 来自 EmittedTypePlan
            std::uint64_t TypeKeyHash64 = 0;
            std::vector<std::uint8_t> TypeKeyBytes;
            std::uint8_t TypeKindOrdinal = 0;
            // 以下三项与 SortedInterfaceIndex 供虚表/接口表头（layout-pointer-abi）与运行期查询发射，独立于 TypeDesc 4 槽布局。
            std::uint64_t Size = 0;
            std::uint64_t Align = 0;
            bool HasRttiMetadata = false; // true 时可经 SymbolMangler::mangleRuntimeTypeMetadata(TargetType) 定位 RTTI 表
            std::vector<InterfaceIndexEntry> SortedInterfaceIndex;
    };

    enum class RuntimeTagTargetKind : std::uint8_t
    {
        Type,
        Field,
        Method,
        Variant,
    };

    struct RuntimeTagRecord
    {
            std::string AttrName;
            RuntimeTagTargetKind TargetKind = RuntimeTagTargetKind::Type;
            std::uint64_t TargetIdentityKeyHash64 = 0;
            std::vector<std::uint8_t> TargetIdentityKeyBytes; // 挂载目标句柄的规范身份键（Type/Field/Method/Variant）
            hir::TypeId RecordType;
            std::uint64_t RecordTypeKeyHash64 = 0;
            std::vector<std::uint8_t> RecordTypeKeyBytes;
            bool TagTypeHasRtti = false;
            hir::ConstValId MaterializedRecordConst;
            std::uint32_t TypeOccurrence = 0;
    };

    struct RuntimeFieldRecord
    {
            std::string Name;
            hir::TypeId QueryHostType;
            std::uint64_t QueryHostTypeKeyHash64 = 0;
            std::vector<std::uint8_t> QueryHostTypeKeyBytes;
            hir::TypeId FieldType;
            hir::TypeId OwnerType;
            std::uint64_t FieldTypeKeyHash64 = 0;
            std::vector<std::uint8_t> FieldTypeKeyBytes;
            std::uint64_t OwnerTypeKeyHash64 = 0;
            std::vector<std::uint8_t> OwnerTypeKeyBytes;
            std::uint64_t Offset = 0;
            std::uint64_t Size = 0;
            std::uint64_t EffectiveAlign = 1;
            bool FieldTypeHasRtti = false;
            bool IsPublic = false;
            bool IsConst = false;
            bool IsMutable = false;
            bool IsPacked = false;
            bool IsRef = false;
            std::vector<RuntimeTagRecord> Tags;
    };

    struct RuntimeMethodRecord
    {
            std::string Name;
            hir::TypeId QueryHostType;
            std::uint64_t QueryHostTypeKeyHash64 = 0;
            std::vector<std::uint8_t> QueryHostTypeKeyBytes;
            hir::ResolvedMethodRef SelectedMethod; // 完整保留泛型基类/方法实例键 MonomorphKey*
            hir::TypeId DeclaringOwnerType;
            std::vector<std::uint8_t> DeclIdentityKey; // 声明宿主 TypeKey + 方法名 + 重载维度 + 显式接口 TypeKey
            hir::TypeId SourceInterface;
            std::uint64_t SourceIfaceKeyHash64 = 0;
            std::vector<std::uint8_t> SourceIfaceKeyBytes;
            bool SourceIfaceHasRtti = false;
            bool IsPublic = false;
            bool IsStatic = false;
            bool IsVirtual = false;
            std::uint32_t ParamCount = 0;
            std::vector<RuntimeTagRecord> Tags;
    };

    struct RuntimeVariantRecord
    {
            std::string Name;
            hir::TypeId EnumType;
            std::uint64_t EnumTypeKeyHash64 = 0;
            std::vector<std::uint8_t> EnumTypeKeyBytes;
            bool IsSigned = true;
            std::int64_t SignedVal = 0;
            std::uint64_t UnsignedVal = 0;
            std::vector<RuntimeTagRecord> Tags;
    };

    struct RuntimeTypeMetadataRecord
    {
            hir::TypeId TargetType;
            MachineLinkageKind Linkage = MachineLinkageKind::LocalInternal;
            std::string CanonicalName;
            std::uint8_t TypeKindOrdinal = 0;
            std::uint64_t Size = 0;
            std::uint64_t Align = 0;
            hir::TypeId DirectBaseReflectType; // 直接基类未标 #[reflect] 时为无效 TypeId（绝不跳过中间基类）
            std::vector<hir::TypeId> DirectReflectInterfaces;
            std::vector<hir::TypeId> AllReflectInterfaces;
            std::optional<bool> TagStorageIsSigned;
            std::vector<RuntimeFieldRecord> Fields;
            std::vector<RuntimeMethodRecord> Methods;
            std::vector<RuntimeVariantRecord> Variants;
            std::vector<RuntimeTagRecord> Tags;
            bool IsStaticCompilerEmitted = true; // [OPEN] 预留动态类型区分标志
    };

    class RuntimeReflectPlan final
    {
        public:
            RuntimeReflectPlan() = default;

            void addTypeDesc(TypeDescRecord Record);
            void addTypeMetadata(RuntimeTypeMetadataRecord Record);

            std::span<const TypeDescRecord> typeDescs() const noexcept;
            std::span<const RuntimeTypeMetadataRecord> typeMetadatas() const noexcept;
            const TypeDescRecord* findTypeDesc(hir::TypeId Type) const noexcept;
            const RuntimeTypeMetadataRecord* findTypeMetadata(hir::TypeId Type) const noexcept;

        private:
            std::vector<TypeDescRecord> TypeDescs;
            std::vector<RuntimeTypeMetadataRecord> TypeMetadatas;
            std::unordered_map<std::uint32_t, std::size_t> TypeDescById;
            std::unordered_map<std::uint32_t, std::size_t> TypeMetaById;
    };

    class RuntimeReflectPlanner final
    {
        public:
            RuntimeReflectPlanner(SemaSession& Session, const SemaServices& Services);

            // buildTypeMetadata 失败时交付其诊断，返回空指针，不发布部分计划。
            std::unique_ptr<RuntimeReflectPlan> buildPlan(const class ReachabilityCollector& Reachability) const;

        private:
            TypeDescRecord buildTypeDesc(hir::TypeId Type, MachineLinkageKind Linkage, bool HasRttiMetadata) const;
            std::expected<RuntimeTypeMetadataRecord, core::Diagnostic> buildTypeMetadata(hir::TypeId Type, MachineLinkageKind Linkage) const;
            std::vector<RuntimeTagRecord> collectRuntimeTags(std::span<const struct AppliedAttribute> Attrs, RuntimeTagTargetKind TargetKind, std::span<const std::uint8_t> TargetIdentityKeyBytes) const;

            SemaSession& Session;
            const SemaServices& Services;
    };
} // namespace ink::sema
```
