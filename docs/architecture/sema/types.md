# `ink::sema::types` 类型解析、类与接口层级、布局、FFI 与类型键

- **源码路径**：`src/include/ink/sema/types/`（`type_resolver.h`、`nominal_checker.h`、`hierarchy_builder.h`、`extend_validator.h`、`layout_calculator.h`、`ffi_validator.h`、`type_key_encoder.h`、`symbol_mangler.h`）、`src/lib/sema/types/`
- **关联规范**：[`type-builtin-scalar`](../../semantic/02-types-and-conversions.md#type-builtin-scalar)、[`type-void`](../../semantic/02-types-and-conversions.md#type-void)、[`type-builtin-compound`](../../semantic/02-types-and-conversions.md#type-builtin-compound)、[`type-alias-using`](../../semantic/02-types-and-conversions.md#type-alias-using)、[`type-enum-discriminant`](../../semantic/02-types-and-conversions.md#type-enum-discriminant)、[`mem-struct-value`](../../semantic/03-memory-and-ownership.md#mem-struct-value)、[`mem-class-raii`](../../semantic/03-memory-and-ownership.md#mem-class-raii)、[`mem-union-pod`](../../semantic/03-memory-and-ownership.md#mem-union-pod)、[`mem-unmanaged-def`](../../semantic/03-memory-and-ownership.md#mem-unmanaged-def)、[`mem-quadrant`](../../semantic/03-memory-and-ownership.md#mem-quadrant)、[`init-default-synth`](../../semantic/04-calls-and-lifecycle.md#init-default-synth)、[`class-inherit-vdispatch`](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch)、[`value-no-inherit`](../../semantic/06-oop-and-interfaces.md#value-no-inherit)、[`iface-polymorphism`](../../semantic/06-oop-and-interfaces.md#iface-polymorphism)、[`iface-class-ref-self`](../../semantic/06-oop-and-interfaces.md#iface-class-ref-self)、[`iface-disambig`](../../semantic/06-oop-and-interfaces.md#iface-disambig)、[`extend-template-params`](../../semantic/06-oop-and-interfaces.md#extend-template-params)、[`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)、[`layout-align`](../../semantic/09-layout-and-ffi.md#layout-align)、[`layout-ffi-validity`](../../semantic/09-layout-and-ffi.md#layout-ffi-validity)–[`ffi-type-key`](../../semantic/09-layout-and-ffi.md#ffi-type-key)

---

### arch-sema-type-resolve

**第 2 次 AST 类型树递归、透明别名与类型属性传染** `[DONE]`

`TypeResolver` 在 Phase 2（以及单态化和表达式检查期间）将任意 `ast::TypeNode*` 解析为驻留在 [`hir::TypeTable`](../hir/types.md#arch-hir-types) 中的规范 `hir::TypeId`。

## 解析规则与校验顺序

1. **透明别名 `using` 穿透**：遇到 `TypeAliasDecl` 时开启 `QueryGuard(TypeAliasExpand, AliasDef, InstanceKey)`（直接/间接环报 [`INK-S0410`](diagnostics.md#类型布局与-ffi-ink-s0400)），泛型 `using` 额外通过 [`TemplateInstantiator::pushAliasDepthFrame`](generics.md#arch-sema-generics-instantiate) 计入 `TemplateMaxInstantiationDepth` 并校验 `where` 约束（防止 `template[T: type] using Inf = Inf[*T];` 等无限增长型泛型别名耗尽宿主调用栈，超限报 [`INK-S0640`](diagnostics.md#泛型与单态化-ink-s0600)）；任意右侧定义新匿名/局部实体的 `using`（含顶层泛型别名如 `template[T: type] using F = typeof(lambda(x: T) => x);` 及容器内嵌套别名）均在 `TypeKey` 中保留 `0x0B` 词法宿主层；随后在别名定义作用域内求值 `AliasedExpr` 并校验其编译期结果为 `type`（否则报 [`INK-S0411`](diagnostics.md#类型布局与-ffi-ink-s0400)），直接返回底层规范 `TypeId`。
2. **位置约束校验（`TypePositionKind`）**：
   - `GeneralTypeExpr`、`TopLevelOrStaticVar`、`LocalVar`、`LocalConst`、`ForInBinding`、`StructOrClassVarField`、`StructOrClassConstField`、`UnionField`、`ValueParam`、`ForwardParam`、`ReturnType`、`PointerPointee`、`ReferenceReferent`、`ArrayOrSliceElement`、`TupleElement`、`NewTarget`、`CastTarget`、`BaseClauseItem`、`ExtendTarget` 各自严格核对：
     - `void` 禁止用作变量、字段、形参、数组/切片/元组元素、指针/引用目标、`new`/`cast` 目标（[`INK-S0401`](diagnostics.md#类型布局与-ffi-ink-s0400)）；
     - 裸 `Interface` 禁止按值作为变量、字段、按值 `ForInBinding`、按值形参（`ValueParam`）、返回类型、数组/切片/元组元素、`NewTarget` 或 `CastTarget`（[`INK-S0402`](diagnostics.md#类型布局与-ffi-ink-s0400)）；例外是 `TypePositionKind::ForwardParam` 允许裸接口类型（含向 `forward x: T` 代入 `T = I`，物理传递模式仅限 `MutRef`/`ConstRef` 并拒绝 `OwnedRvalue`，见 [`call-param-forward`](../../semantic/04-calls-and-lifecycle.md#call-param-forward)）；
     - 引用 `&T`/`&const T` 允许用于 `GeneralTypeExpr`（如 `using R = &i32;`、`typeInfo(&i32)`、`f[&i32]()`）、`LocalConst`、`ForInBinding`、`StructOrClassConstField`、`ValueParam`、`ReturnType` 及 `TupleElement`（具体约束见 [`type-builtin-compound`](../../semantic/02-types-and-conversions.md#type-builtin-compound)），禁止嵌套引用 `& &T`、指针指向引用 `*&T`、数组/切片元素为引用、`TopLevelOrStaticVar`、`LocalVar`、`StructOrClassVarField`、`UnionField`、`NewTarget`、`CastTarget`、`BaseClauseItem`、`ExtendTarget`（报 [`INK-S0403`](diagnostics.md#类型布局与-ffi-ink-s0400)）。`ForwardParam` 按 [`call-param-forward`](../../semantic/04-calls-and-lifecycle.md#call-param-forward) 区分错误来源。定义点已知的非法声明报 [`INK-S0604`](diagnostics.md#泛型与单态化-ink-s0600)，代换后才出现的顶层引用复用 `INK-S0403`，在[候选窗口](diagnostics.md#sfinae-可捕获分类与抑制机制)中作为淘汰原因；
     - FFI 不透明类型禁止按值存储、引用、`ForwardParam`、`ValueParam`、`ReturnType`、数组、切片、元组、`NewTarget`、`CastTarget`、`BaseClauseItem` 或 `delete`（[`INK-S0404`](diagnostics.md#类型布局与-ffi-ink-s0400)）；
     - 按 [`ct-only-types`](../../semantic/08-comptime-and-metaprog.md#ct-only-types) 收束具体名义类型、`FuncType` 与闭包的 `IsComptimeOnly`，不在字段或函数类型首次传播该标志时拒绝类型。对每个具体签名（含接收者）结合主定义宿主和方法自身是否泛型计算 [`SemFunctionDetail::IsComptimeOnly`](session.md#arch-sema-session)，按声明与实例键登记。非泛型静态方法也检查主定义宿主，泛型静态方法按代入后的自身签名处理。运行期存储、签名及反射等非法使用报 [`INK-S0405`](diagnostics.md#类型布局与-ffi-ink-s0400)，接口声明和实现另见[层级校验](#arch-sema-nominal-hierarchy)。
   - 形成[标准库协程句柄实例](session.md#arch-sema-task-items)时按声明身份检查[任务结果](../../semantic/11-coroutines-and-async.md#async-task)或[生成器元素](../../semantic/11-coroutines-and-async.md#async-generators)，分别报 [`INK-S0791`、`INK-S0796`](diagnostics.md#arch-sema-async-diagnostics)。先区分 `void`、引用和具体值，引用沿用目标与运行期资格检查，按值分支才查询可移动性。所需的类型标志尚未收束时记录待验证项。普通函数返回、别名、显式类型和[协程签名](check.md#arch-sema-async)共用这一入口。
3. **内置复合构造器**：`array`、`slice`、`mut_slice`、`tuple` 与 `Code` 拒绝 `NamedArgument`（[`INK-S0406`](diagnostics.md#类型布局与-ffi-ink-s0400)）；`array[T, N]` 校验 `N` 为编译期 `usize` 常量；`Code[Kind]` 校验 `Kind` 为编译期 `CodeKind` 变体。
4. **`ParenType`（如 `(typeof(expr))` 或 `(MakeBox(T))`）**：在编译期表达式上下文下求值括号内 `Expr`，校验其静态类型为 `type` 后继续应用尾部 `Suffixes` 与 `TailSegments`。
5. **类型属性传染不动点求解（`computeNominalTypeFlags`）**：名义类型字段与基类定型完成后，对**名义类型（含 `DirectBaseType` 基类边）与复合类型联合依赖图**分层求最小不动点（解决 `struct A { var b: *B; } struct B { var a: *A; var t: type; }` 经指针/切片互引及派生类继承基类标志的传染）：先收束 `IsComptimeOnly` 层，再在其后计算 `IsUnmanaged` / `IsPlainUnion`（排除 `IsComptimeOnly` 类型），最终计算并写回全局固有 `hir::TypeFlags`（保留 `SemType::IsComptimeLambda`，不写入模块可见性敏感的 `IsNonCopyable`）：
   - `IsComptimeOnly`（[`ct-only-types`](../../semantic/08-comptime-and-metaprog.md#ct-only-types)）
   - `IsNonMovable`（[`mem-raii-move`](../../semantic/03-memory-and-ownership.md#mem-raii-move)）
   - `HasInteriorMutability`（[`place-const-value`](../../semantic/03-memory-and-ownership.md#place-const-value)）
   - `HasTrivialDrop`（[`drop-trivial`](../../semantic/04-calls-and-lifecycle.md#drop-trivial)）
   - `IsUnmanaged`（[`mem-unmanaged-def`](../../semantic/03-memory-and-ownership.md#mem-unmanaged-def)）
   - `IsPlainUnion`（[`mem-union-plain`](../../semantic/03-memory-and-ownership.md#mem-union-plain)）

   对上述两个按位资格中的结构体节点，先按[生命周期合成](#arch-sema-nominal-hierarchy)取得拷贝构造的合成资格。与字段、基类一起收敛，不能从 `HasTrivialDrop` 或缺少用户 `__copy__` 单独推出。只消费类型定义处的事实，不把调用方模块的协议访问权限写入全局标志。

```cpp
namespace ink::sema
{
    enum class TypePositionKind : std::uint8_t
    {
        GeneralTypeExpr,
        TopLevelOrStaticVar,
        LocalVar,
        LocalConst,
        ForInBinding,
        StructOrClassVarField,
        StructOrClassConstField,
        UnionField,
        ValueParam,
        ForwardParam,
        ReturnType,
        PointerPointee,
        ReferenceReferent,
        ArrayOrSliceElement,
        TupleElement,
        NewTarget,
        CastTarget,
        BaseClauseItem,
        ExtendTarget,
    };

    class TypeResolver final
    {
        public:
            TypeResolver(SemaSession& Session, const SemaServices& Services);

            hir::TypeId resolveTypeNode(const frontend::ast::TypeNode* Node, ScopeId Scope, HygieneId RefHygiene, TypePositionKind Position, const hir::MonomorphKey* ActiveSubst = nullptr);
            hir::TypeId resolveTypeAlias(hir::DefId AliasDef, const hir::MonomorphKey* InstanceKey, core::SourceId UseSource, core::SourceRange UseSpan);
            bool validateTypeForPosition(hir::TypeId Type, TypePositionKind Position, bool InsideComptimeContext, core::SourceId Source, core::SourceRange Span) const;

            // 计算并写回复合/派生类型的全部传染标志（IsComptimeOnly/IsNonMovable/HasInteriorMutability/HasTrivialDrop/IsUnmanaged/IsPlainUnion），并触发 TypeTable 反向传播。
            hir::TypeFlags computeNominalTypeFlags(hir::TypeId NominalType);
            bool isPlainCopyableUnion(hir::TypeId UnionType) const noexcept;

        private:
            hir::TypeId resolveNamedType(const frontend::ast::NamedType& Node, ScopeId Scope, HygieneId RefHygiene, const hir::MonomorphKey* ActiveSubst);
            // 校验函数类型形参合法性，同时拒绝在同一 FuncType 中混用类型参数包展开与 C 可变参数 `...`（INK-S0603 / INK-S0463）。
            hir::TypeId resolveFuncType(const frontend::ast::FuncType& Node, ScopeId Scope, HygieneId RefHygiene, const hir::MonomorphKey* ActiveSubst);
            hir::TypeId resolveParenType(const frontend::ast::ParenType& Node, ScopeId Scope, HygieneId RefHygiene, const hir::MonomorphKey* ActiveSubst);

            SemaSession& Session;
            const SemaServices& Services;
    };
} // namespace ink::sema
```

---

### arch-sema-nominal-hierarchy

**名义类型检查、类单继承、接口消歧、显式实现与协议声明校验** `[DONE]`

`NominalChecker`、`HierarchyBuilder` 与 `ProtocolSignatureValidator` 在 Phase 2 完成全部复合类型与接口的结构检查，建立运行期与编译期共用的分派表：

## 1. 枚举与联合体检查（`NominalChecker`）

- **`enum`**
  1. 依 [`type-enum-discriminant`](../../semantic/02-types-and-conversions.md#type-enum-discriminant) 确定 `TagType`，写入 `NominalTypeInfo::EnumTagType`。
  2. 按 `ExpandedOrder` 逐项经 `QueryGuard(EnumDiscriminant, VariantDef, InstanceKey)` 求值，前向引用通过同一查询推进。仅标 `#[repr("C")]` 时的范围错误报 [`INK-S0424`](diagnostics.md#类型布局与-ffi-ink-s0400)，其余越界或递增溢出报 [`INK-S0422`](diagnostics.md#类型布局与-ffi-ink-s0400)。
  3. 用集合检测所有变体判别值唯一性，重复报 [`INK-S0423`](diagnostics.md#类型布局与-ffi-ink-s0400)。
- **`union`（[`mem-union-pod`](../../semantic/03-memory-and-ownership.md#mem-union-pod)）**：
  - 在展开后的实例字段表上执行[字段资格检查](../../semantic/03-memory-and-ownership.md#mem-union-pod)。空字段表报 [`INK-S0430`](diagnostics.md#类型布局与-ffi-ink-s0400)，绑定种类错误报 [`INK-S0431`](diagnostics.md#类型布局与-ffi-ink-s0400)。按[联合体构造](../../semantic/04-calls-and-lifecycle.md#init-syntax-scope)收集默认字段，冲突报 [`INK-S0432`](diagnostics.md#类型布局与-ffi-ink-s0400)。

## 2. `BaseClause` 解析、类继承与虚方法表（`HierarchyBuilder`）

- **解析已展开的 `BaseClause`**：非依赖 `ComptimeBaseIf` 与基类片段拼接已在 Phase 1（泛型实例在 `DeclExpander::expandInstantiatedContainer`）展开为 `ExpandedContainer::ExpandedBases`（每项携带 `BaseType*` 与 `HygieneId`）；`HierarchyBuilder` 在 Phase 2 逐项按对应 `HygieneId` 在独立的 [`ScopeKind::BaseClause`](resolve.md#arch-sema-name-resolve) 作用域内解析基类/接口 `TypeId`。`struct`/`enum`/`union` 仅允许接口（[`value-no-inherit`](../../semantic/06-oop-and-interfaces.md#value-no-inherit)，报 [`INK-S0500`](diagnostics.md#类继承接口与扩展-ink-s0500)）；`class` 至多 1 个基类（禁继 `#[final]` 类、禁值类型、禁环，报 [`INK-S0501`](diagnostics.md#类继承接口与扩展-ink-s0500)–[`INK-S0503`](diagnostics.md#类继承接口与扩展-ink-s0500)）；`interface` 仅允许具体接口（非接口父项报 [`INK-S0534`](diagnostics.md#类继承接口与扩展-ink-s0500)）且无环（[`INK-S0530`](diagnostics.md#类继承接口与扩展-ink-s0500)）。对接口直接与继承方法按 [`iface-class-ref-self`](../../semantic/06-oop-and-interfaces.md#iface-class-ref-self) 校验声明，返回类型交由[签名检查上下文](check.md#arch-sema-typecheck)处理。`IsComptimeOnly` 类型禁止实现或继承任何接口（[`INK-S0531`](diagnostics.md#类继承接口与扩展-ink-s0500)），亦禁止声明运行期静态字段与非泛型标注 `#[reflect]`（[`INK-S0405`](diagnostics.md#类型布局与-ffi-ink-s0400)）。同一 `BaseClause` 源码直接重复同一接口报 [`INK-S0532`](diagnostics.md#类继承接口与扩展-ink-s0500)（泛型实例化后才相同的项合并）。
- **类虚表（[`class-inherit-vdispatch`](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch)）**：
  - `buildClassVirtualSlots` 复制直接基类的槽位，按 [`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi) 的槽序处理本层声明。对匹配的继承槽，依据 [`class-inherit-vdispatch`](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch) 校验覆写资格，按本层声明记录命中的继承槽，暂不独立判定 `#[override]`。以类型标志收束后的 [`SemFunctionDetail::IsComptimeOnly`](session.md#arch-sema-session) 判定覆写方法的可用性，违规报 [`INK-S0520`](diagnostics.md#类继承接口与扩展-ink-s0500)。校验通过后只更新 `MethodSlots` 中的目标，保留 `VirtualIntroDecls` 中的首次声明。新增槽同时追加两项。两表均以 `hir::ResolvedMethodRef` 保存泛型实例键，写入 [`hir::VTableLayout`](../hir/types.md#arch-hir-types)。
  - 各类函数签名统一按[可变引用](../../semantic/04-calls-and-lifecycle.md#call-param-ref)校验默认实参，违规报 [`INK-S0519`](diagnostics.md#类继承接口与扩展-ink-s0500)。只读引用见 [`call-param-const-ref`](../../semantic/04-calls-and-lifecycle.md#call-param-const-ref)，采用默认实参时按[形参绑定](../../semantic/04-calls-and-lifecycle.md#call-overload-viable)处理。
  - 覆写 `#[final]` 方法报 [`INK-S0512`](diagnostics.md#类继承接口与扩展-ink-s0500)；非 `#[final]` 类方法禁止按值 `self`（报 [`INK-S0518`](diagnostics.md#类继承接口与扩展-ink-s0500)）；仅对类虚槽覆写应用 [`class-inherit-vdispatch`](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch) 中保持 `public` 的检查，模板头、签名、协变返回、默认实参与发散约束违规报 [`INK-S0513`](diagnostics.md#类继承接口与扩展-ink-s0500)–[`INK-S0516`](diagnostics.md#类继承接口与扩展-ink-s0500)；与可见基类**显式声明的**非虚方法或静态方法签名冲突报 [`INK-S0517`](diagnostics.md#类继承接口与扩展-ink-s0500)（不阻断派生类覆写基类仅采纳的接口默认方法，且按 [`class-inherit-vdispatch`](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch) 与 [`conv-cast`](../../semantic/02-types-and-conversions.md#conv-cast) 豁免 `__cast_from__` 及生命周期方法 `__construct__`/`__init__`/`__deinit__`/`__copy__`/`__assign__`/`__move_assign__`）；派生类字段、嵌套类型或别名与基类同名可见成员冲突报 [`INK-S0210`](diagnostics.md#名称解析作用域与可见性-ink-s0200)/[`INK-S0211`](diagnostics.md#名称解析作用域与可见性-ink-s0200)。

## 3. 接口方法声明身份、共享等价类与显式接口实现（[`iface-disambig`](../../semantic/06-oop-and-interfaces.md#iface-disambig)）

1. **计算拓扑接口列表**：按 [`reflect-interfaces`](../../semantic/10-reflection.md#reflect-interfaces) 的 BFS + 拓扑排序产出 `DirectInterfaces` 与 `AllInterfaces`（同步写入 `NominalTypeInfo::DirectParentInterfaces`）。
2. **建立接口声明身份与等价类（Union-Find）**：
   - 每个接口直接声明的方法 `InterfaceMethodIdentity{DeclaringInterface, MethodDef}` 为独立身份；菱形继承到达同一身份自动合一。
   - 若子接口重声明统一方法覆盖若干父声明（含带默认体与无体重新抽象），或不同路径覆盖了同一祖先方法，校验子接口统一声明对所有父声明的签名/协变返回/`#[noreturn]` 合法性，将这些身份并入同一**共享实现等价类**；等价类内所有来源必须绑定至唯一实现。
   - 同时保留声明间有向覆盖边，按 [`iface-disambig`](../../semantic/06-oop-and-interfaces.md#iface-disambig) 在每个静态接口上计算查找集合。不能按共享实现等价类选一个代表，否则两条分支各自统一同一父方法时会丢掉一项。用单侧重声明与双侧重声明对照查找结果和槽数。
3. **显式接口实现绑定（`func M.I[T].f(...)`）**：
   - 根据 [`iface-class-ref-self`](../../semantic/06-oop-and-interfaces.md#iface-class-ref-self) 解析限定接口和直接声明身份，非法宿主（如 `extend`）或限定不匹配报 [`INK-S0540`](diagnostics.md#类继承接口与扩展-ink-s0500)。本层显式声明的覆写来源仅取所绑定等价类的有效默认体，显式绑定不经过类虚槽或普通方法的可见性筛选。
   - 绑定整个共享等价类，并校验该显式实现（含继承自基类的显式实现）的签名、协变返回类型与 `#[noreturn]` 同时满足**该等价类内的全部声明身份**（不仅限于显式限定的单个父接口，违者报 [`INK-S0514`](diagnostics.md#类继承接口与扩展-ink-s0500)–[`INK-S0516`](diagnostics.md#类继承接口与扩展-ink-s0500)）；同等价类重复绑定（含继承自基类的显式实现）报 [`INK-S0541`](diagnostics.md#类继承接口与扩展-ink-s0500)。显式实现不注入宿主普通成员表。
4. **普通方法与跨无关接口默认体决议**：
   - 将全部**未显式绑定**的共享等价类按 `(MethodName, CanonicalNonReturnSig)` 分组（从而统一捕获无共同祖先接口的跨接口同名同参方法冲突）：
     - 若宿主存在匹配该组的普通方法（按 [`iface-class-ref-self`](../../semantic/06-oop-and-interfaces.md#iface-class-ref-self) 筛选可见性），校验其返回类型与 `#[noreturn]` 同时兼容**组内全部等价类的全部声明身份**。若是本层新声明，向该声明汇集本组被替换的有效默认体。沿用基类已有实现时只做兑现检查，不重新校验其标注。
     - 若宿主无匹配普通方法：跨组内全部等价类收集有效默认体与抽象需求；若存在唯一支配所有等价类的有效默认体且不与宿主字段、私有方法或静态方法冲突，采纳该默认体；若全无默认体报缺失实现 [`INK-S0535`](diagnostics.md#类继承接口与扩展-ink-s0500)；若存在跨无关接口或同等价类的多个互不支配默认体、抽象需求与默认体并存，或默认体与宿主成员冲突，报 [`INK-S0536`](diagnostics.md#类继承接口与扩展-ink-s0500)。
   - 构建 `InterfaceSlotBinding` 时，若 `IsClassVirtualSlot` 为真，用 `ClassVTableSlot` 读取当前实现类型 `T` 的 `MethodSlots`，将该槽的最终目标（含实例键）写入 `BoundImpl`。派生类继承的接口绑定也按本层覆写结果更新。虚方法标记和槽号仅供建表使用。
5. **按声明一次性校验覆写标记**。类槽匹配、子接口统一声明和各接口组绑定完成后，对本层每个方法汇总其命中的基类虚槽和被替换的有效默认体（含经多条路径到达的同一身份）。按 [`class-inherit-vdispatch`](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch) 结合有无方法体判定 `#[override]`。漏标报 [`INK-S0510`](diagnostics.md#类继承接口与扩展-ink-s0500)，误标报 [`INK-S0511`](diagnostics.md#类继承接口与扩展-ink-s0500)。单个仅含无体方法的组不能否决其他来源，分别对各来源完成的签名和发散检查仍然有效。
6. **生成 `InterfaceTableLayout` 与 `InterfaceIndexEntry`**：对所有非 `IsComptimeOnly` 具体实现类型按 [`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi) 填充 `(T, I)` 表，供 [`RuntimeReflectPlanner`](reflect.md#arch-sema-reflect-runtime) 按 `(hash64, TypeKey)` 升序排布二分接口索引。将 `BoundImpl` 写入 `InterfaceMethodSlotEntry::ImplMethod`，供解释器和后端在选定[有效表](../codegen/emit.md#有效表查找)后直接使用。

## 4. 保留协议声明期校验、隐式合成与重载共存校验

- **保留协议声明期强校验（`ProtocolSignatureValidator`）**：在 Phase 2（模板非依赖部分在 Phase 1、依赖部分在实例化点，传入 `InstanceKey`）对全部 `__*__` 保留协议方法（以及非模板函数/方法误写 `forward` 参数的 [`INK-S0604`](diagnostics.md#泛型与单态化-ink-s0600) 校验）执行声明期强校验（失败报 [`INK-S0560`](diagnostics.md#类继承接口与扩展-ink-s0500)–[`INK-S0566`](diagnostics.md#类继承接口与扩展-ink-s0500)，不回退至其他协议）：
  - 生命周期协议。校验 [`__construct__`](../../semantic/04-calls-and-lifecycle.md#init-syntax-scope) 的模板参数和参数包可推导性，并在签名可确定时对规范形参类型执行同型构造器诊断 [`INK-S0566`](diagnostics.md#类继承接口与扩展-ink-s0500)。按各自协议校验 [`__init__`](../../semantic/04-calls-and-lifecycle.md#init-syntax-scope)、[`__deinit__`](../../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate) 和 [`__copy__`、`__assign__`、`__move_assign__`](../../semantic/03-memory-and-ownership.md#mem-copy-protocol)。协议签名违规报 [`INK-S0560`](diagnostics.md#类继承接口与扩展-ink-s0500)，`#[noncopyable]` 冲突报 [`INK-S0561`](diagnostics.md#类继承接口与扩展-ink-s0500)。
  - 运算符协议按[协议表](../../semantic/05-expressions-and-flow.md#op-protocol-table)分派到各签名检查器。转换方法按 [`op-cast-protocol`](../../semantic/05-expressions-and-flow.md#op-cast-protocol) 检查声明目标和签名，失败报 [`INK-S0562`](diagnostics.md#类继承接口与扩展-ink-s0500)。
  - 下标方法。分别检查 [`__getitem__` 与 `__setitem__`](../../semantic/05-expressions-and-flow.md#op-index-protocol) 的签名。合并成员时不按下标类型对两个方法配对。写入决议见[协议脱糖](check.md#arch-sema-desugar)。
  - 集合与迭代协议：`__list_builder__`/`__list_push__`/`__list_finish__`、`__map_builder__`/`__map_insert__`/`__map_finish__`、`__iter__`/`__iter_ref__`/`__iter_mut__`/`__next__`。
- **隐式生命周期方法合成（`NominalChecker::synthesizeLifecycleMethods`）**：按对应语言规范记录于 `NominalTypeInfo`（并按需生成合成 `HirFuncBody`，标记 `SynthLifecycleTag`）：
  - **合成构造器**：遵循 [`init-default-synth`](../../semantic/04-calls-and-lifecycle.md#init-default-synth)（排除 `slice`/`mut_slice`/`string`、[带声明身份的编译期记录](reflect.md#arch-sema-reflect-comptime)、5 种运行期反射句柄与无体 FFI 类型；[`attr-runtime-tag`](../../semantic/08-comptime-and-metaprog.md#attr-runtime-tag) 的 `AttrRetention.Runtime` 与 `AttrRetention.Comptime` 伴生 `struct` 均保留全部形参与默认值，后者为 `comptime func __construct__`）；普通 `struct` 与伴生 `struct` 的合成构造器在调用点直接降级为 [`ConstructInitKind::AggregateFieldList`](../hir/nodes.md#arch-hir-exprs) 原位字段构造（不生成按值搬运形参的 `HirFuncBody`，自然支持 `#[nonmovable]` 字段）；
  - **生命周期入口**。按 [`mem-copy-protocol`](../../semantic/03-memory-and-ownership.md#mem-copy-protocol) 先记录当前实例本级的用户声明及 `HasUser…` 标志，再判定合成是否受抑制。使用 [`NominalTypeInfo`](../hir/types.md#arch-hir-types) 的 `CopyCtor`、`CopyAssign`、`MoveAssign` 分别保存真实入口和实例键。仅实际合成时置对应的 `HasSynthesized…`。合成析构桩不计作用户析构。拷贝回退不填充 `MoveAssign`。
  - **更新计划选择器**。封装 [`mem-copy-assign`](../../semantic/03-memory-and-ownership.md#mem-copy-assign) 与 [`mem-move-assign`](../../semantic/03-memory-and-ownership.md#mem-move-assign) 的选择，供合成、[调用点赋值](flow.md#arch-sema-move-drop)和[能力查询](query.md#4-协议能力查询缓存protocolquerycache)共用。以静态目标、源类别和查询模块为输入。先检查 [`IsNonMovable`](../../semantic/03-memory-and-ownership.md#mem-raii-move) 等整对象写入限制，再区分缺少入口、命中和选中后检查失败，只有规范允许回退的缺失才能转查拷贝。通过 [`OperationCheck`](query.md#4-协议能力查询缓存protocolquerycache) 返回 [`AssignmentUpdate`](../hir/nodes.md#arch-hir-stmts) 或失败原因，计划包括递归的数组、元组更新。对实际写入还要按 [`layout-packed`](../../semantic/09-layout-and-ffi.md#layout-packed) 逐层验证两侧的可用对齐，失败报 [`INK-S0446`](diagnostics.md#类型布局与-ffi-ink-s0400)。
  - **联合体整值写入**。选择器按 [`mem-union-pod`](../../semantic/03-memory-and-ownership.md#mem-union-pod) 统一验证整值更新的静态限制，递归检查引用与 `const` 成员。左值路径验证按位拷贝资格，右值路径直接转移活跃状态和所有权。两者分别生成 `BuiltinCopy` 和 `BuiltinMove`，不对字段递归选择赋值方法。能力查询不读取具体对象的活跃状态。
  - **合成体**。用定义模块权限为基类和直接字段建立 [`mem-struct-copy`](../../semantic/03-memory-and-ownership.md#mem-struct-copy) 的构造计划或上述更新计划。以 `DirectFieldStartIndex` 避免重复处理继承字段。合成移动赋值体标为 `MemberwiseMoveAssign`，将两侧基类或字段地点传给静态选定的操作。源投影标记 `BorrowsOwnedSubobject`，不生成[移出节点](../hir/nodes.md#arch-hir-exprs)、单独的基类临时或重复清理。
  - **隐式虚 `__deinit__`、`drop_in_place` 与 `delete_thunk`**：遵循 [`drop-raii-aggregate`](../../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate)，所有 `class`（即使未手写 `__deinit__`）均生成合成 `drop_in_place` 入口（在规范指定的回滚点插入 [`HirStmtKind::RollbackClassVptr`](../hir/nodes.md#arch-hir-stmts)，仅合成体发出该动作）与 `delete_thunk`；实现任意接口的非 `IsComptimeOnly` 值类型（`struct`/`enum`/`union`）同样经 [`SymbolMangler::mangleDropInPlace`](#arch-sema-mangler) / `mangleDeleteThunk` 生成接口表槽位所需的 `drop_in_place` 与 `delete_thunk`。
- **`OverloadCoexistenceChecker`**。`checkModuleOverloads` 按[卫生上下文](resolve.md#arch-sema-quote-hygiene)检查模块根作用域合并后的重载集（本地与导入），并按 [`basic-init-hook`](../../semantic/01-basic-concepts.md#basic-init-hook) 检查钩子。`checkNominalOverloads` 读取类型或接口的[成员登记表](resolve.md#arch-sema-member-registration)。Phase 2 和[具体实例的声明检查](generics.md#arch-sema-generics-instantiate)均按 [`basic-overload-dims`](../../semantic/01-basic-concepts.md#basic-overload-dims) 和 [`basic-overload-excluded`](../../semantic/01-basic-concepts.md#basic-overload-excluded) 逐对检查签名，保留模板是否显式声明 `where` 的信息。不能共存时报 [`INK-S0210`](diagnostics.md#名称解析作用域与可见性-ink-s0200)。

```cpp
namespace ink::sema
{
    struct InterfaceMethodIdentity
    {
            hir::TypeId DeclaringInterface;
            hir::DefId MethodDef;

            bool operator==(const InterfaceMethodIdentity& Other) const noexcept = default;
    };

    struct InterfaceSlotBinding
    {
            InterfaceMethodIdentity Requirement;
            hir::ResolvedMethodRef BoundImpl;
            bool IsExplicitImpl = false;
            bool IsAdoptedDefault = false;
            hir::TypeId DefaultOriginInterface;
            bool IsClassVirtualSlot = false;
            std::uint32_t ClassVTableSlot = 0xFFFF'FFFFU;
    };

    struct NominalHierarchyInfo
    {
            hir::TypeId OwnerType;
            hir::TypeId DirectBaseClass;
            std::vector<hir::TypeId> DirectInterfaces;
            std::vector<hir::TypeId> AllInterfaces;
            // 类虚槽的首次声明和有效声明按相同下标保存。
            std::vector<hir::ResolvedMethodRef> VirtualIntroDecls;
            std::vector<hir::ResolvedMethodRef> MethodSlots;
            // 每个已实现接口 I 对应的槽位绑定。
            std::unordered_map<std::uint32_t, std::vector<InterfaceSlotBinding>> InterfaceBindings;
    };

    class ProtocolSignatureValidator final
    {
        public:
            explicit ProtocolSignatureValidator(SemaSession& Session);

            bool validateProtocolMethodDecl(hir::DefId MethodDef, hir::DefId HostDef, const hir::MonomorphKey* InstanceKey, bool IsInsideTemplateDef);

        private:
            SemaSession& Session;
    };

    class OverloadCoexistenceChecker final
    {
        public:
            explicit OverloadCoexistenceChecker(SemaSession& Session);

            bool checkModuleOverloads(ModuleId Module);
            bool checkNominalOverloads(hir::TypeId NominalType);

        private:
            SemaSession& Session;
    };

    class HierarchyBuilder final
    {
        public:
            HierarchyBuilder(SemaSession& Session, const SemaServices& Services);

            // 缓存持久化于 SemaSession::NominalHierarchies，按 hir::TypeId 索引（与 QueryKind::ClassOrInterfaceHierarchy 一致）。
            const NominalHierarchyInfo* buildOrGetHierarchy(hir::TypeId NominalType);
            std::optional<hir::ResolvedMethodRef> resolveClassVirtual(hir::TypeId ClassType, std::uint32_t SlotIndex) const noexcept;

        private:
            bool resolveBaseClause(hir::TypeId NominalType, NominalHierarchyInfo& Info);
            bool buildClassVirtualSlots(hir::TypeId ClassType, NominalHierarchyInfo& Info);
            bool bindAndVerifyInterfaces(hir::TypeId ImplType, NominalHierarchyInfo& Info);

            SemaSession& Session;
            const SemaServices& Services;
    };

    class NominalChecker final
    {
        public:
            NominalChecker(SemaSession& Session, const SemaServices& Services);

            bool checkNominalDecl(hir::DefId NominalDef, const hir::MonomorphKey* InstanceKey);
            bool checkEnumDiscriminants(hir::DefId EnumDef, const hir::MonomorphKey* InstanceKey);
            bool checkUnionRules(hir::DefId UnionDef, const hir::MonomorphKey* InstanceKey);
            bool synthesizeLifecycleMethods(hir::TypeId NominalType);

        private:
            SemaSession& Session;
            const SemaServices& Services;
            ProtocolSignatureValidator ProtocolValidator; // 层次查询统一经 Services.Hierarchies 调用，不持重复实例
    };
} // namespace ink::sema
```

---

### arch-sema-extend

**`extend` 目标规范化、刚性唯一反推校验与成员冲突登记** `[DONE]`

`ExtendValidator` 严格执行 [`extend-template-params`](../../semantic/06-oop-and-interfaces.md#extend-template-params) 与 [`extend-methods`](../../semantic/06-oop-and-interfaces.md#extend-methods)：

1. **模板头限制**：`extend` 禁止默认模板参数（[`INK-S0570`](diagnostics.md#类继承接口与扩展-ink-s0500)）。
2. **目标规范化与禁令**：展开 `using`、补齐目标类型默认模板实参、折叠非依赖常量并构造规范化目标模式树（不再保留未展开原始 AST）；拒绝顶层 `void`、引用、裸接口、接口指针（匹配泛型 `extend *T` 时亦自动拒绝 `*Interface`）、裸模板参数及含依赖计算的目标（如 `array[i32, N + 1]`、`T.Item`、`Ts...[0]`，报 [`INK-S0571`](diagnostics.md#类继承接口与扩展-ink-s0500)–[`INK-S0572`](diagnostics.md#类继承接口与扩展-ink-s0500)）；检查同层平铺列表至多一个单参数包展开项；对 FFI 不透明值目标 `extend Name` 限制仅声明静态方法、`using` 与 `static comptime const`。
3. **唯一反推性证明**：遍历规范化目标模式树，记录在包展开之外刚性位置出现的每个普通模板参数与可反推参数包；若存在任意未覆盖参数，在定义点立即报 [`INK-S0573`](diagnostics.md#类继承接口与扩展-ink-s0500)。
4. **成员限制与登记冲突**：
   - 禁止实例字段、运行期静态字段、嵌套类型与生命周期协议（[`INK-S0574`](diagnostics.md#类继承接口与扩展-ink-s0500)）；目标为非 `#[final]` `class` 的 `extend` 实例方法同样禁止按值 `self`（报 [`INK-S0518`](diagnostics.md#类继承接口与扩展-ink-s0500)）；禁止对内置类型声明用户 `__*__`（`std.core` 自举许可除外，[`INK-S0564`](diagnostics.md#类继承接口与扩展-ink-s0500)）。扩展的转换方法复用[协议签名校验](../../semantic/05-expressions-and-flow.md#op-cast-protocol)。
   - 从各 `ExtendBody` 的[登记表](resolve.md#arch-sema-member-registration)取得成员，按 [`extend-methods`](../../semantic/06-oop-and-interfaces.md#extend-methods) 与本模块可见的主定义及继承成员比对。模块内扩展之间按规范目标模式和展开名分组，方法复用[签名共存检查](#4-保留协议声明期校验隐式合成与重载共存校验)，并纳入扩展模板的约束信息。登记冲突报 [`INK-S0575`](diagnostics.md#类继承接口与扩展-ink-s0500)。
   - 对 [`extend-methods`](../../semantic/06-oop-and-interfaces.md#extend-methods) 的待核对项，按规范宿主索引挂接扩展。宿主声明就绪和扩展登记两端均触发配对，调用 `validateConcreteHost`，含先完成的宿主和依赖包实例。通过 [`ExtendValidate` 的具体宿主分支](query.md#查询种类与键定义)按[声明可见域](resolve.md#arch-sema-visible-extensions)复用校验结果，读取的成员表及导入变化随查询失效。等待展开时保留校验义务。经[登记驱动的实例化](generics.md#arch-sema-generics-instantiate)确认适用后再比对签名。使用已就绪的宿主声明表，避免因校验递归请求同一宿主的完成结果。

```cpp
namespace ink::sema
{
    struct CanonicalExtendPattern
    {
            // 展开 using 与折叠非依赖常量后的规范目标模式（按 HirArena 分配），供刚性匹配与 α-等价键生成使用。
            hir::SemTypeKind HeadKind = hir::SemTypeKind::Error;
            std::uint16_t BitWidth = 0; // 区分 Int/UInt 位宽（防止 i8/i16/i32/i64 碰撞）
            bool IsConstQual = false;
            hir::AbiKind Abi = hir::AbiKind::Ink; // 区分 Function ABI
            frontend::ast::FuncTypeSpelling FuncSpelling = frontend::ast::FuncTypeSpelling::Func;
            bool IsCVariadic = false;
            frontend::ast::CodeSlotKind CodeKind = frontend::ast::CodeSlotKind::Expr; // 区分 CodeFragment 槽类
            hir::DefId TargetNominalDef;
            const CanonicalExtendPattern* ParentPattern = nullptr; // 支持嵌套泛型父模式（如 extend Outer[T].Inner[U]）
            std::uint32_t TemplateParamIndex = 0xFFFF'FFFFU;
            bool IsPackElement = false;
            hir::ConstValId FoldedArrayOrValueConst;
            std::span<const CanonicalExtendPattern> Children;
    };

    struct ValidatedExtend
    {
            hir::DefId ExtendDef;
            const CanonicalExtendPattern* TargetPattern = nullptr;
            hir::TypeId ConcreteTargetType; // 非泛型 extend 时有效
            bool IsGenericExtend = false;
            std::vector<std::uint8_t> StructuralTargetKey; // α-等价规范键，用于同模块扩展目标判等
    };

    class ExtendValidator final
    {
        public:
            ExtendValidator(SemaSession& Session, const SemaServices& Services);

            bool validateAndRegisterExtend(hir::DefId ExtendDef, ModuleId OwnerModule); // 校验结果持久化于 SemaSession::ValidatedExtends
            ExpansionResult<void> validateConcreteHost(hir::DefId ExtendDef, hir::TypeId HostType, ModuleId OwnerModule, core::SourceId UseSource, core::SourceRange UseSpan);
            // 供成员/方法查找将接收者类型与泛型 extend 目标匹配并反推 extend 模板实参；命中后交由 TemplateInstantiator::instantiateExtend 求值 where 并展开扩展成员。
            std::optional<std::vector<hir::GenericArg>> matchReceiverAgainstExtend(hir::TypeId ReceiverType, hir::DefId ExtendDef, core::SourceId UseSource, core::SourceRange UseSpan);

        private:
            bool verifyRigidTemplateDeduction(hir::DefId ExtendDef, const CanonicalExtendPattern& TargetPattern);
            bool checkRegistrationConflicts(const ValidatedExtend& Normalized, ModuleId OwnerModule);

            SemaSession& Session;
            const SemaServices& Services;
    };
} // namespace ink::sema
```

---

### arch-sema-layout-ffi

**逻辑名义元数据、目标内存布局、`#[packed]`/`#[align]`/`#[tag]` 与 FFI 安全校验** `[DONE]`

`LayoutCalculator` 与 `FfiValidator` 以 [`target::TargetContext`](session.md#arch-sema-target) 为唯一目标参数源计算确定性布局，结果写入 [`hir::LayoutTable`](../hir/types.md#arch-hir-types)：

- **逻辑元数据填充（`LayoutCalculator::populateNominalTypeInfo`）**：
  - 对**全部**具体名义类型（**包含 [`IsComptimeOnly`](../../semantic/08-comptime-and-metaprog.md#ct-only-types) 结构体、类、枚举与联合体**）填充 `hir::NominalTypeInfo` 并调用 `LayoutTable::storeNominalInfo`：登记 `DirectBaseType`、`DirectParentInterfaces`、`EnumTagType`（供 `TypeKey` 与编译期运算使用）、按 `ExpandedOrder` 排列的逻辑字段表 `FieldMeta[]` 与枚举变体表 `EnumVariantMeta[]`（`EnumVariants`），以及以 `hir::ResolvedMethodRef` 表示的 `CompleteInitHookChain`、`CopyCtor`、`CopyAssign`、`MoveAssign`、`LayerDeinit`。
- **目标 ABI 字节布局计算（`LayoutCalculator::computeLayout`）**：
  1. **先对全部具体名义类型（含 `IsComptimeOnly`）执行按值布局环检测**：通过 `QueryGuard(TypeLayoutCompute, Type)` 沿值字段与 `array[Self, 0]` 递归检测按值无限尺寸环（报 [`INK-S0440`](diagnostics.md#类型布局与-ffi-ink-s0400)），杜绝 `struct Bad { var t: type; var s: Bad; }` 漏检。
  2. **校验声明**。所有具体名义类型在属性、字段和生命周期信息确定后执行此步，含泛型实例与仅编译期可用的类型。按 [`layout-packed`](../../semantic/09-layout-and-ffi.md#layout-packed) 遍历打包类型的按值字段，非法字段报 [`INK-S0445`](diagnostics.md#类型布局与-ffi-ink-s0400)。按 [`layout-repr-c`](../../semantic/09-layout-and-ffi.md#layout-repr-c) 对 `#[repr("C")] union` 查询 [`isPlainCopyableUnion`](../../semantic/03-memory-and-ownership.md#mem-union-plain)，不满足时报 [`INK-S0452`](diagnostics.md#类型布局与-ffi-ink-s0400)。检查 `#[repr("C")]` 复合类型的实例字段时一并执行 [`layout-enum-tag`](../../semantic/09-layout-and-ffi.md#layout-enum-tag) 的空枚举限制，违反时报 [`INK-S0460`](diagnostics.md#类型布局与-ffi-ink-s0400)。这些检查不要求已有字段偏移，也不等待外部调用。
  3. **目标布局适用范围**。对已定型的具体类型调用 [`TypeTable::requiresTargetLayout`](../hir/types.md#arch-hir-types)。`IsComptimeOnly`、裸 `Interface`、不透明类型和 `void` 返回假，`computeLayout` 成功返回空指针，不写空布局占位。其余类型返回真。此时 `findLayout` 为空表示尚未完成，使用前请求计算或加载。成功后写入并返回布局，单独记录 `TypeLayout::RequiredAlign`。对必需布局的缺失仅在[封口检查](check.md#arch-sema-hir-hooks)时按内部错误处理，求解中的失败或暂挂沿原通道返回。
  4. **`struct` / `class`**。以 `ExpandedOrder` 遍历实例字段。按 [`layout-struct-default`](../../semantic/09-layout-and-ffi.md#layout-struct-default) 和 [`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi) 设置起始偏移，根类先计入 `vptr`，派生类以直接基类的完整布局初始化游标与对齐。依 [`layout-align`](../../semantic/09-layout-and-ffi.md#layout-align)、[`layout-packed`](../../semantic/09-layout-and-ffi.md#layout-packed) 和 [`layout-repr-c`](../../semantic/09-layout-and-ffi.md#layout-repr-c) 计算各字段的有效对齐，推进偏移并写入 `TypeLayout::Fields`。静态字段另走独立存储的对齐计算，属性互斥由 [`attr-model`](../../semantic/08-comptime-and-metaprog.md#attr-model) 判定。
  5. **`union`**。复用上一步的字段对齐计算，按 [`mem-union-pod`](../../semantic/03-memory-and-ownership.md#mem-union-pod) 填偏移，取各字段的最大尺寸与最大有效对齐作为整体尺寸和对齐计算的输入。
  6. **`enum`**。将[名义检查](#arch-sema-nominal-hierarchy)完成的判别值输入 [`layout-enum-tag`](../../semantic/09-layout-and-ffi.md#layout-enum-tag)，选择结果写入 `TypeLayout::EnumStorageType`。无存储类型时填无效 `TypeId`。不覆盖用于表达式检查与反射的 `NominalTypeInfo::EnumTagType`。
  7. **复合类型与句柄**。数组和内建句柄按 [`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi) 映射。元组及闭包复用顺序布局游标，分别按分量及捕获顺序处理。
  8. **统一写回**。按 [`layout-struct-default`](../../semantic/09-layout-and-ffi.md#layout-struct-default) 补齐空对象和尾部填充，记录 `ByteAlign` 与 `ByteSize`。偏移累加、数组乘法与向上圆整均在截断前检查，超过目标 `isize.MAX` 报 [`INK-S0441`](diagnostics.md#类型布局与-ffi-ink-s0400)。
- **声明检查回归**。分别只编译下列声明，不触发 FFI 调用。每组在声明检查时命中第 2 步对应诊断。再去掉宿主的布局属性，三个宿主均应通过声明检查，前两个仍可读取逻辑字段表且没有字节布局。第三组保留 `Empty` 自身的标注。

  | 输入 | 预期诊断 |
  | --- | --- |
  | `#[packed] struct Bad { var t: type; var s: string; }` | `INK-S0445` |
  | `#[repr("C")] union U { var t: type; }` | `INK-S0452` |
  | `#[tag(u8)] enum Empty {} #[repr("C")] struct C { var e: Empty; }` | `INK-S0460` |

- **FFI 与 ABI 校验（`FfiValidator`）**：
   - `FfiValidator::checkFfiSafetyGraph` 以 [`layout-repr-c`](../../semantic/09-layout-and-ffi.md#layout-repr-c) 的使用位置构造带边种类的类型图，按 [FFI 安全资格指针环共归纳](query.md#3-ffi-安全资格指针环共归纳) 求解并缓存。非 Ink ABI 函数、独立 `FuncType` 和 `LambdaExpr` 的按值边界及 [C 变参](../../semantic/09-layout-and-ffi.md#ffi-c-variadic)检查使用同一判定，目标分类器还须验证过对齐聚合体的传递支持（[`INK-S0460`](diagnostics.md#类型布局与-ffi-ink-s0400)–[`INK-S0465`](diagnostics.md#类型布局与-ffi-ink-s0400)）。
   - 按 [`ffi-link-symbol`](../../semantic/09-layout-and-ffi.md#ffi-link-symbol) 从函数及全局变量中提取链接实体，对基础名称校验非空与 NUL（[`INK-S0466`](diagnostics.md#类型布局与-ffi-ink-s0400)）。不透明类型只登记类型身份。符号冲突与检查阶段由[发射规划](emission.md#arch-sema-emission)处理。

```cpp
namespace ink::sema
{
    class LayoutCalculator final
    {
        public:
            LayoutCalculator(SemaSession& Session, const SemaServices& Services);

            bool populateNominalTypeInfo(hir::TypeId NominalType);
            std::expected<const hir::TypeLayout*, core::Diagnostic> computeLayout(hir::TypeId Type, core::SourceId TriggerSource, core::SourceRange TriggerSpan);

        private:
            bool computeStructOrClassLayout(hir::TypeId Type, hir::TypeLayout& OutLayout);
            bool computeUnionLayout(hir::TypeId Type, hir::TypeLayout& OutLayout);
            bool computeEnumLayout(hir::TypeId Type, hir::TypeLayout& OutLayout);
            bool computeTupleOrClosureLayout(hir::TypeId Type, hir::TypeLayout& OutLayout);

            SemaSession& Session;
            const SemaServices& Services;
    };

    class FfiValidator final
    {
        public:
            FfiValidator(SemaSession& Session, const SemaServices& Services);

            bool isFfiSafeType(hir::TypeId Type);
            bool validateExternalFuncSignature(hir::DefId FuncDef, const hir::SemFuncSig& Sig, bool IsLinkImport, bool IsLinkExport, core::SourceId Source, core::SourceRange Span);
            bool validateStandaloneFuncTypeOrLambda(const hir::SemFuncSig& Sig, bool IsLambda, core::SourceId Source, core::SourceRange Span);
            bool validateExternalGlobalVar(hir::DefId VarDef, hir::TypeId VarType, hir::AbiKind LinkAbi, bool IsLinkImport, bool IsLinkExport, bool HasInitializer, core::SourceId Source, core::SourceRange Span);
            bool validateExternalSymbolName(std::string_view RawName, core::SourceId Source, core::SourceRange Span) const;

        private:
            // FFI 资格缓存统一托管于 SemaSession::findFfiSafety / storeFfiSafety，随 QueryEngine::invalidateSubgraph 一致失效。
            bool checkFfiSafetyGraph(hir::TypeId RootType);

            SemaSession& Session;
            const SemaServices& Services;
    };
} // namespace ink::sema
```

---

### arch-sema-type-key

**跨单元规范类型键编码器（`TypeKey` 与 FNV-1a 64 位哈希）** `[DONE]`

`TypeKeyEncoder` 按 [`ffi-type-key`](../../semantic/09-layout-and-ffi.md#ffi-type-key) 编码规范 `hir::TypeId`。`encodeType` 先从 `Session.typeTable()` 读取完整根键，命中即返回。未命中时与其他编码入口一样创建独立的 `KeyWriter`，其输出缓冲区与节点表贯穿本次遍历。以规范 `TypeId` 查表，记录首次分配的序号和写入是否完成。序号只由规范遍历决定。对完整根键计算哈希，通过构造时从同一会话取得的 `KeyCache` 调用 [`hir::TypeTable::cacheTypeKey`](../hir/types.md#arch-hir-types) 驻留。仅在会话的独占构建期填充，发布只读快照前完成所需编码。只读消费者使用 `findCachedTypeKey`，不得在已发布会话中补写。子节点必须用当前表写入，禁止拼接另一根键的缓存字节。

编码与读回共用[规范向量](../../semantic/09-layout-and-ffi.md#ffi-type-key)。读回时按序号检查引用，按节点标记、非类型字段及子节点序号检查唯一性，保持共享，无需把图展开成树。对高复用的嵌套函数类型，编码工作量随不同节点数、边数和实际写入的字节数增长。

跨包先按[载入校验](../inkmeta/schema.md#arch-inkmeta-validate)核验包头、记录边界及索引。结构体值实参的字段编码依赖[实际声明和实例](../../semantic/09-layout-and-ffi.md#ffi-type-key)，须从已验证的结构化实参和名义实例字段表还原类型与值，按字段顺序核对类型、数量和表示，再独立重编码并逐字节比对完整键。不得用待验字节填充 `KeyCache` 后走命中路径。必要定义缺失、还原依赖成环或比对失败按[加载失败](driver.md#arch-sema-load-failure)处理。仅有键字节时只能核验无需这些定义的结构部分。

- `encodeType` 以 `MonomorphKey::ParentInstance` 对齐嵌套模板各层，枚举读取 `NominalTypeInfo::EnumTagType`。独立的 `encodeDeclPath` 返回 `S L(D)`，供[实例启动清单](../inkmeta/schema.md#arch-inkmeta-module-init)标识宿主。对[实例私有产物](expand.md#arch-sema-decorators)及其成员，两者都从 [`DeclOrigin`](session.md#arch-sema-session) 的 `HostDefModule`、`HostDeclDef` 和 `HostInstanceKey` 还原[定义模块和完整宿主路径](../../semantic/09-layout-and-ffi.md#ffi-type-key)。
- `encodeStableDeclKey` 返回 [`StableDeclKeyBytes`](../inkmeta/schema.md#arch-inkmeta-identity)，完整保留生成声明的 `DeclOrigin`。下文记 `B(X)` 为 `N` 编码的字节数及紧随的原始字节 `X`。`N`、`L`、`A`、`M`、字节序和拼接方式沿用 [`ffi-type-key`](../../semantic/09-layout-and-ffi.md#ffi-type-key)。
- `encodeInstanceKey` 返回独立实例键 `V L(Frame)`。此处 `V` 取[完整类型键](../../semantic/09-layout-and-ffi.md#ffi-type-key)的版本字节。由根到叶遍历 `ParentInstance` 链，每层 `Frame = B(encodeStableDeclKey(TemplateDef)) L(A) L(M)`，分别取该层 `CanonicalArgs` 与 `ForwardModes`。所有帧的实参共用本键的节点表。`B` 定界的完整键始终独立编码，内部节点不加入外表。空指针对应空链 `V 00`。

```cpp
namespace ink::sema
{
    struct EncodedTypeKey
    {
            std::vector<std::uint8_t> Bytes;
            std::uint64_t Hash64 = 0;
    };

    class TypeKeyEncoder final
    {
        public:
            explicit TypeKeyEncoder(SemaSession& Session);

            EncodedTypeKey encodeType(hir::TypeId CanonicalType) const;
            std::vector<std::uint8_t> encodeDeclPath(hir::DefId DeclDef, const hir::MonomorphKey* InstanceKey) const;
            std::vector<std::uint8_t> encodeStableDeclKey(hir::DefId DeclDef) const;
            std::vector<std::uint8_t> encodeInstanceKey(const hir::MonomorphKey* Key) const;
            static std::uint64_t computeFnv1a64(std::span<const std::uint8_t> Bytes) noexcept;

        private:
            struct KeyWriter;
            void appendTypeNode(hir::TypeId Type, KeyWriter& Writer) const;
            void appendDeclChain(hir::DefId DeclDef, const hir::MonomorphKey* InstanceKey, KeyWriter& Writer) const;
            void appendGenericArg(const hir::GenericArg& Arg, KeyWriter& Writer) const;
            void appendConstValuePayload(hir::ConstValId ValId, hir::TypeId ValType, KeyWriter& Writer) const;

            const SemaSession& Session;
            hir::TypeTable& KeyCache;
    };
} // namespace ink::sema
```

---

### arch-sema-mangler

**确定性跨单元符号修饰器（`SymbolMangler`）** `[DONE]`

`SymbolMangler` 统一为[`发射规划`](emission.md#arch-sema-emission)、[元数据](../inkmeta/schema.md#arch-inkmeta-reuse)和[代码生成](../codegen/emit.md#arch-codegen-globals)提供目标链接名。

- **表示边界**。返回值不包含 LLVM 的 `\01` 哨兵，后端封装见 [AOT 符号表示](../codegen/abi.md#arch-codegen-abi)。
- **显式 FFI 外部符号**。仅当 `WrapLayerDepth == 0 && SynthTag == SynthLifecycleTag::None` 时，按 [`ffi-link-symbol`](../../semantic/09-layout-and-ffi.md#ffi-link-symbol) 委托 [`TargetContext::decorateExternalSymbol`](session.md#arch-sema-target) 处理（`@wrap` 下沉产生的内层原实现一律走内部 `_INKv2_fn_...` 编码，若参与外链仍接受[最终名称核验](../codegen/driver.md#arch-codegen-link-symbols)）；参数字节数取[封口前预检](driver.md#arch-sema-target-failure)的成功结果。
- **内部符号**。令 `P` 为下表给出的原始载荷，`LowerHex` 依次将每字节写为两位小写十六进制。`P` 不超过 32 字节时写 ASCII `_INKv2_<KindTag>_<Len>_<LowerHex(P)>`，`Len` 是无前导零的十进制字节数。超过 32 字节时写 `_INKv2_<KindTag>_h_<LowerHex(SHA-256(P))>`。短载荷直接嵌入，长载荷的名称长度与原文大小无关。`mangleComdatGroupKey` 直接返回最终内部符号名。
- **紧凑名核验**。`collectCompactSymbols` 按[最终发射计划](emission.md#arch-sema-emission)枚举定义与引用，含启动入口、表和桩，复用同一载荷构造与格式化入口。只收录摘要形式，按符号名字节排序。相同名称、相同载荷仅保留规范模块路径及源码位置最小的一条。相同名称、不同载荷必须保留双方，在[发射前](../codegen/driver.md#arch-codegen-driver)拒绝。禁止按首次遇到的顺序加后缀。跨包比对见[链接前核验](../inkmeta/schema.md#arch-inkmeta-link)。

下表从左到右拼接各字段。`D(x)`、`I(x)`、`T(x)` 分别对[编码器](#arch-sema-type-key)的 `encodeStableDeclKey(x)`、`encodeInstanceKey(x)`、`encodeType(x).Bytes` 使用 `B` 定界。两位十六进制数表示一个字节。`DefId`、`TypeId`、指针只作查表输入，不将数值、地址或摘要写入载荷。

[实例启动动作](emission.md#arch-sema-init-order)沿用下表的 `fn`。实例钩子以生成的函数声明和宿主实例键命名。辅助全局和生成类型的静态字段分别使用 `gv` 的全局与字段形式。需要动态初始化的项调用 `mangleFunction(GlobalDef, HostInstanceKey, 0, hir::SynthLifecycleTag::DynamicGlobalInit)` 取得符号。`D` 保留定义模块、生成宿主实例和各产物的展开位置，`I` 使用该宿主的完整实例键。同一实例在不同请求模块得到同一入口，同一宿主的不同动态项各有独立入口。请求模块、触发位置与调度顺序不进入载荷。

| `KindTag` | 载荷 |
| --- | --- |
| `fn` | `D(FuncDef) I(InstanceKey) N(WrapLayerDepth) Synth`。普通函数、方法、构造器和 `#[init]` 的 `Synth = 00`。各层 `@wrap` 的 `FuncDef`、`InstanceKey` 和 `WrapLayerDepth` 见[共享函数身份](../../semantic/09-layout-and-ffi.md#ffi-shared-definition)，不取匿名 `OriginalImplDef` 的临时编号。合成的 `DefaultCtor`、`MemberwiseCopyCtor`、`MemberwiseCopyAssign`、`MemberwiseMoveAssign` 使用所属类型的声明身份，`Synth` 依次为 `01`、`02`、`03`、`05`。运行期动态全局/静态字段初始化函数体（`DynamicGlobalInit`）使用该全局/静态字段的 `D(GlobalDef) I(HostInstanceKey) 00 04`。[`SynthLifecycleTag::DropInPlace`](../hir/nodes.md#arch-hir-containers) 转交 `dp`，同一入口只生成一个名称 |
| `gv` | `D(GlobalDef) I(HostInstanceKey)` 后接普通全局的 `00` 或静态字段的 `01 N(DirectFieldOrdinal)`。字段序号按展开后的直接字段顺序确定，无序号时不写会话内哨兵（`D(GlobalDef)` 已包含 `DeclOrigin` 完整展开链，保证卫生隔离的宏生成私有全局变量不冲突） |
| `mi` | `B(CanonicalModulePath)`，模块级运行期动态全局初始化聚合入口函数（由 `AotProgramInitSynthesizer` 在三阶段启动序第 2 阶段按模块依赖顺序调用） |
| `vt`、`ix`、`td`、`rt`、`dp`、`dl` | `T(TargetType)`，分别用于类虚表、接口索引、类型描述、运行期元数据、原地析构入口和删除桩 |
| `it` | `T(ImplType) T(InterfaceType)` |
| `fd`、`fi`、`fx`、`ft` | 分派表、调用桩、销毁桩、[异步闭包接管桩](../codegen/emit.md#异步闭包分派桩)分别用对应标签，目标载荷相同。具名函数为 `00 D(TargetDef) I(InstanceKey)`，函数指针适配器为 `01 T(ClosureOrFuncType)`（原函数指针类型），闭包为 `02 T(ClosureOrFuncType)`（具体闭包类型）。`ft` 只接受闭包载荷。未使用的参数不进入编码 |
| `ce` | `T(ClosureType) T(TargetFuncType)`，用于[闭包的单槽入口](#闭包的单槽入口) |
| `id` | `T(ImplType) T(InterfaceType) T(DefaultOriginInterface) D(MethodDef)` |
| `cf` | `T(ImplType) T(InterfaceType) N(InterfaceSlotIndex)`，仅用于[需要适配的接口方法槽](../codegen/emit.md#有效表查找) |

`mi` 的边界向量如下。模块路径 `abcdefghijklmnopqrstuvwxyz01234` 对应名称 `_INKv2_mi_32_1f6162636465666768696a6b6c6d6e6f707172737475767778797a3031323334`。路径末尾再加 `5`，名称变为 `_INKv2_mi_h_148e0d3b594d19a6a481ef5cef3c8fb86e0e30ec38456087d44fb8e7851e7a8c`。

#### 闭包的单槽入口

对通过[转换检查](../../semantic/02-types-and-conversions.md#conv-implicit-callable)的 `ClosureToFuncPtr`，`mangleClosureEntry` 以[上表](#arch-sema-mangler)的 `ce` 载荷确定入口。具体闭包的[类型键](../../semantic/09-layout-and-ffi.md#ffi-type-key)包含表达式及宿主实例，目标类型取完整 [`FuncType`](../../semantic/09-layout-and-ffi.md#ffi-abi)。[发射计划](emission.md#闭包入口的可达性)、常量重定位及[跨包合并](../inkmeta/schema.md#arch-inkmeta-link)均按这对键定位。相同键须取得[同一入口](../../semantic/09-layout-and-ffi.md#ffi-shared-definition)，不得以双槽函数值的分派桩代替。入口实现见[单槽闭包转发桩](../codegen/emit.md#单槽闭包转发桩)。

验收时让两个包从同一模板实例取得同一无捕获闭包，分别转换为 Ink `func_ptr(i32) -> i32` 和 Win32 `#[abi("fastcall")] func(i32) -> i32`。对每种目标，核对跨包静态初始化与运行期转换取得的地址相等，且经该指针调用 `lambda(x: i32) => x` 返回原参数。

```cpp
namespace ink::sema
{
    // 定义于 sema/session/sema_records.h。
    struct ClosureEntryKey
    {
            hir::TypeId ClosureType;
            hir::TypeId TargetFuncType;
    };

    enum class FuncDispatchTargetKind : std::uint8_t
    {
        NamedFunc,
        FuncPtrAdapter,
        Closure,
    };

    struct CompactSymbol
    {
            std::string MangledName;
            std::vector<std::uint8_t> CanonicalPayload;
            ModuleId Module;
            core::SourceId Source;
            core::SourceRange Span;
    };

    class SymbolMangler final
    {
        public:
            SymbolMangler(const SemaSession& Session, const TypeKeyEncoder& TypeKeys);

            // 显式 FFI 符号返回经 TargetContext::decorateExternalSymbol 修饰后的纯链接名（不含 "\01"）；内部符号返回 _INKv2_fn_...
            std::string mangleFunction(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, std::uint32_t WrapLayerDepth = 0, hir::SynthLifecycleTag SynthTag = hir::SynthLifecycleTag::None) const;
            std::string mangleGlobalVar(hir::DefId GlobalDef, const hir::MonomorphKey* HostInstanceKey, std::uint32_t DirectFieldOrdinal = hir::HirGlobalVar::InvalidFieldOrdinal) const;
            std::string mangleModuleDynamicGlobalInit(ModuleId Module) const;

            std::string mangleClassVTable(hir::TypeId ClassType) const;
            std::string mangleInterfaceTable(hir::TypeId ImplType, hir::TypeId InterfaceType) const;
            std::string mangleInterfaceIndex(hir::TypeId TargetType) const;
            std::string mangleTypeDesc(hir::TypeId TargetType) const;
            std::string mangleRuntimeTypeMetadata(hir::TypeId TargetType) const;
            std::string mangleDropInPlace(hir::TypeId TargetType) const;
            std::string mangleDeleteThunk(hir::TypeId TargetType) const;

            std::string mangleClosureEntry(const ClosureEntryKey& Key) const;
            std::string mangleFuncDispatchTable(FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType) const;
            std::string mangleFuncInvokeThunk(FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType) const;
            std::string mangleFuncTakeInvokeThunk(FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType) const;
            std::string mangleFuncDestroyThunk(FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType) const;

            std::string mangleInterfaceDefaultAdapter(hir::TypeId ImplType, hir::TypeId InterfaceType, hir::TypeId DefaultOriginInterface, hir::DefId MethodDef) const;
            std::string mangleInterfaceSlotAdapter(hir::TypeId ImplType, hir::TypeId InterfaceType, std::uint32_t InterfaceSlotIndex) const;
            std::string mangleComdatGroupKey(std::string_view MangledSymbol) const;

            std::vector<CompactSymbol> collectCompactSymbols(const struct SemaCompileOutput& Output) const;
            static std::string formatInkInternalSymbol(std::string_view KindTag, std::span<const std::uint8_t> CanonicalPayload);

        private:
            const SemaSession& Session;
            const TypeKeyEncoder& TypeKeys;
    };
} // namespace ink::sema
```
