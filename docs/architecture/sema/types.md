# `ink::sema::types` 类型解析、类与接口层级、布局、FFI 与类型键

- **源码路径**：`src/include/ink/sema/types/`（`type_resolver.h`、`nominal_checker.h`、`hierarchy_builder.h`、`extend_validator.h`、`layout_calculator.h`、`ffi_validator.h`、`type_key_encoder.h`、`symbol_mangler.h`）、`src/lib/sema/types/`
- **关联规范**：[`type-builtin-scalar`](../../semantic/02-types-and-conversions.md#type-builtin-scalar)、[`type-void`](../../semantic/02-types-and-conversions.md#type-void)、[`type-builtin-compound`](../../semantic/02-types-and-conversions.md#type-builtin-compound)、[`type-alias-using`](../../semantic/02-types-and-conversions.md#type-alias-using)、[`type-enum-discriminant`](../../semantic/02-types-and-conversions.md#type-enum-discriminant)、[`mem-struct-value`](../../semantic/03-memory-and-ownership.md#mem-struct-value)、[`mem-class-raii`](../../semantic/03-memory-and-ownership.md#mem-class-raii)、[`mem-union-pod`](../../semantic/03-memory-and-ownership.md#mem-union-pod)、[`mem-unmanaged-def`](../../semantic/03-memory-and-ownership.md#mem-unmanaged-def)、[`mem-quadrant`](../../semantic/03-memory-and-ownership.md#mem-quadrant)、[`init-default-synth`](../../semantic/04-calls-and-lifecycle.md#init-default-synth)、[`class-inherit-vdispatch`](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch)、[`value-no-inherit`](../../semantic/06-oop-and-interfaces.md#value-no-inherit)、[`iface-polymorphism`](../../semantic/06-oop-and-interfaces.md#iface-polymorphism)、[`iface-class-ref-self`](../../semantic/06-oop-and-interfaces.md#iface-class-ref-self)、[`iface-disambig`](../../semantic/06-oop-and-interfaces.md#iface-disambig)、[`extend-template-params`](../../semantic/06-oop-and-interfaces.md#extend-template-params)、[`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)、[`layout-align`](../../semantic/09-layout-and-ffi.md#layout-align)、[`layout-ffi-validity`](../../semantic/09-layout-and-ffi.md#layout-ffi-validity)–[`ffi-type-key`](../../semantic/09-layout-and-ffi.md#ffi-type-key)

---

### arch-sema-type-resolve

**第 2 次 AST 类型树递归、透明别名与类型属性传染** `[DONE]`

`TypeResolver` 在 Phase 2（以及单态化和表达式检查期间）将任意 `ast::TypeNode*` 解析为驻留在 [`hir::TypeTable`](../hir/types.md#arch-hir-types) 中的规范 `hir::TypeId`。

## 解析规则与校验顺序

1. **透明别名 `using` 穿透**：遇到 `TypeAliasDecl` 时开启 `QueryGuard(TypeAliasExpand, AliasDef, InstanceKey)`（直接/间接环报 [`INK-S0410`](diagnostics.md#类型布局与-ffi-ink-s0400)），泛型 `using` 额外通过 [`TemplateInstantiator::pushAliasDepthFrame`](generics.md#arch-sema-generics-instantiate) 计入 `TemplateMaxInstantiationDepth` 并校验 `where` 约束（防止 `template[T: type] using Inf = Inf[*T];` 等无限增长型泛型别名耗尽宿主调用栈，超限报 [`INK-S0640`](diagnostics.md#泛型与单态化-ink-s0600)）；任意右侧定义新匿名/局部实体的 `using`（含顶层泛型别名如 `template[T] using F = typeof(lambda(x: T) => x);` 及容器内嵌套别名）均在 `TypeKey` 中保留 `0x0B` 词法宿主层；随后在别名定义作用域内求值 `AliasedExpr` 并校验其编译期结果为 `type`（否则报 [`INK-S0411`](diagnostics.md#类型布局与-ffi-ink-s0400)），直接返回底层规范 `TypeId`。
2. **位置约束校验（`TypePositionKind`）**：
   - `GeneralTypeExpr`、`TopLevelOrStaticVar`、`LocalVar`、`LocalConst`、`ForInBinding`、`StructOrClassVarField`、`StructOrClassConstField`、`UnionField`、`ValueParam`、`ForwardParam`、`ReturnType`、`PointerPointee`、`ReferenceReferent`、`ArrayOrSliceElement`、`TupleElement`、`NewTarget`、`CastTarget`、`BaseClauseItem`、`ExtendTarget` 各自严格核对：
     - `void` 禁止用作变量、字段、形参、数组/切片/元组元素、指针/引用目标、`new`/`cast` 目标（[`INK-S0401`](diagnostics.md#类型布局与-ffi-ink-s0400)）；
     - 裸 `Interface` 禁止按值作为变量、字段、按值 `ForInBinding`、按值形参（`ValueParam`）、返回类型、数组/切片/元组元素、`NewTarget` 或 `CastTarget`（[`INK-S0402`](diagnostics.md#类型布局与-ffi-ink-s0400)）；例外是 `TypePositionKind::ForwardParam` 允许裸接口类型（含向 `forward x: T` 代入 `T = I`，物理传递模式仅限 `MutRef`/`ConstRef` 并拒绝 `OwnedRvalue`，见 [`call-param-forward`](../../semantic/04-calls-and-lifecycle.md#call-param-forward)）；
     - 引用 `&T`/`&const T` 允许用于 `GeneralTypeExpr`（如 `using R = &i32;`、`typeInfo(&i32)`、`f[&i32]()`）、`LocalConst`、`ForInBinding`、`StructOrClassConstField`、`ValueParam`、`ReturnType` 及 `TupleElement`（具体约束见 [`type-builtin-compound`](../../semantic/02-types-and-conversions.md#type-builtin-compound)），禁止嵌套引用 `& &T`、指针指向引用 `*&T`、数组/切片元素为引用、`TopLevelOrStaticVar`、`LocalVar`、`StructOrClassVarField`、`UnionField`、`NewTarget`、`CastTarget`、`BaseClauseItem`、`ExtendTarget`（报 [`INK-S0403`](diagnostics.md#类型布局与-ffi-ink-s0400)）以及 `ForwardParam`（对 `forward` 实参代入顶层引用直接触发**硬错误** [`INK-S0604`](diagnostics.md#泛型与单态化-ink-s0600)，不参与 SFINAE）；
     - FFI 不透明类型禁止按值存储、引用、`ForwardParam`、`ValueParam`、`ReturnType`、数组、切片、元组、`NewTarget`、`CastTarget`、`BaseClauseItem` 或 `delete`（[`INK-S0404`](diagnostics.md#类型布局与-ffi-ink-s0400)）；
     - `IsComptimeOnly` 类型禁止出现在运行期存储、非泛型运行期函数/接口签名或运行期局部绑定中（[`INK-S0405`](diagnostics.md#类型布局与-ffi-ink-s0400)）；任意具体名义类型（**含非泛型名义类型如 `struct Meta { const t: type; }`** 与泛型实例）以及带纯编译期形参/返回值的 `FuncType` 均自然传染成为 `IsComptimeOnly` 而不对其字段或 `FuncType` 本身报错；此外，签名涉及 `IsComptimeOnly` 的泛型函数/方法实例、`IsComptimeOnly` 名义类型内的非泛型方法以及涉及 `IsComptimeOnly` 的普通 Lambda 均按 [`ct-only-types`](../../semantic/08-comptime-and-metaprog.md#ct-only-types) **自动提升为 `IsComptimeOnly`**（但接口方法无论是否泛型均严禁涉及 `IsComptimeOnly`，报 [`INK-S0405`](diagnostics.md#类型布局与-ffi-ink-s0400) / [`INK-S0533`](diagnostics.md#类继承接口与扩展-ink-s0500)）；用于运行期位置、声明运行期静态字段、非泛型标注 `#[reflect]` 或实现接口时分别报错（[`INK-S0405`](diagnostics.md#类型布局与-ffi-ink-s0400) / [`INK-S0531`](diagnostics.md#类继承接口与扩展-ink-s0500)）。
3. **内置复合构造器**：`array`、`slice`、`mut_slice`、`tuple` 与 `Code` 拒绝 `NamedArgument`（[`INK-S0406`](diagnostics.md#类型布局与-ffi-ink-s0400)）；`array[T, N]` 校验 `N` 为编译期 `usize` 常量；`Code[Kind]` 校验 `Kind` 为编译期 `CodeKind` 变体。
4. **`ParenType`（如 `(typeof(expr))` 或 `(MakeBox(T))`）**：在编译期表达式上下文下求值括号内 `Expr`，校验其静态类型为 `type` 后继续应用尾部 `Suffixes` 与 `TailSegments`。
5. **类型属性传染不动点求解（`computeNominalTypeFlags`）**：名义类型字段与基类定型完成后，对**名义类型（含 `DirectBaseType` 基类边）与复合类型联合依赖图**分层求最小不动点（解决 `struct A { var b: *B; } struct B { var a: *A; var t: type; }` 经指针/切片互引及派生类继承基类标志的传染）：先收束 `IsComptimeOnly` 层，再在其后计算 `IsUnmanaged` / `IsPlainUnion`（排除 `IsComptimeOnly` 类型），最终计算并写回全局固有 `hir::TypeFlags`（保留 `SemType::IsComptimeLambda`，不写入模块可见性敏感的 `IsNonCopyable`）：
   - `IsComptimeOnly`（[`ct-only-types`](../../semantic/08-comptime-and-metaprog.md#ct-only-types)）
   - `IsNonMovable`（[`mem-raii-move`](../../semantic/03-memory-and-ownership.md#mem-raii-move)）
   - `HasInteriorMutability`（[`place-const-value`](../../semantic/03-memory-and-ownership.md#place-const-value)）
   - `HasTrivialDrop`（[`drop-trivial`](../../semantic/04-calls-and-lifecycle.md#drop-trivial)）
   - `IsUnmanaged`（[`mem-unmanaged-def`](../../semantic/03-memory-and-ownership.md#mem-unmanaged-def)）
   - `IsPlainUnion`（[`mem-union-plain`](../../semantic/03-memory-and-ownership.md#mem-union-plain)）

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

- **`enum`（[`type-enum-discriminant`](../../semantic/02-types-and-conversions.md#type-enum-discriminant)）**：
  1. 确定判别值定型类型 `TagType`：`#[tag(IntType)]` 优先，其次 `#[repr("C")]` 取目标 C `int` 宽度有符号整型，否则 `i64`。
  2. 按 `ExpandedOrder` 逐个通过 `QueryGuard(EnumDiscriminant, VariantDef, InstanceKey)` 求值显式 `= Expr`（允许前向引用 `Self.Other` / `E.Other`）或自动递增（首项 `0`，后续 `prev + 1`）；仅标 `#[repr("C")]`（无 `#[tag]`）且判别值越出目标 C `int` 范围时报 [`INK-S0424`](diagnostics.md#类型布局与-ffi-ink-s0400)，标注 `#[tag]` 或默认 `i64` 越界/溢出时报 [`INK-S0422`](diagnostics.md#类型布局与-ffi-ink-s0400)。
  3. 用集合检测所有变体判别值唯一性，重复报 [`INK-S0423`](diagnostics.md#类型布局与-ffi-ink-s0400)。
- **`union`（[`mem-union-pod`](../../semantic/03-memory-and-ownership.md#mem-union-pod)）**：
  - 带体 `union` 须至少含 1 个实例字段（空联合体报 [`INK-S0430`](diagnostics.md#类型布局与-ffi-ink-s0400)）；所有实例字段须为 `var`（[`INK-S0431`](diagnostics.md#类型布局与-ffi-ink-s0400)）；至多 1 个字段带行内默认值（[`INK-S0432`](diagnostics.md#类型布局与-ffi-ink-s0400)）。

## 2. `BaseClause` 解析、类继承与虚方法表（`HierarchyBuilder`）

- **解析已展开的 `BaseClause`**：非依赖 `ComptimeBaseIf` 与基类片段拼接已在 Phase 1（泛型实例在 `DeclExpander::expandInstantiatedContainer`）展开为 `ExpandedContainer::ExpandedBases`（每项携带 `BaseType*` 与 `HygieneId`）；`HierarchyBuilder` 在 Phase 2 逐项按对应 `HygieneId` 在独立的 [`ScopeKind::BaseClause`](resolve.md#arch-sema-name-resolve) 作用域内解析基类/接口 `TypeId`。`struct`/`enum`/`union` 仅允许接口（[`value-no-inherit`](../../semantic/06-oop-and-interfaces.md#value-no-inherit)，报 [`INK-S0500`](diagnostics.md#类继承接口与扩展-ink-s0500)）；`class` 至多 1 个基类（禁继 `#[final]` 类、禁值类型、禁环，报 [`INK-S0501`](diagnostics.md#类继承接口与扩展-ink-s0500)–[`INK-S0503`](diagnostics.md#类继承接口与扩展-ink-s0500)）；`interface` 仅允许具体接口（非接口父项报 [`INK-S0534`](diagnostics.md#类继承接口与扩展-ink-s0500)）且无环（[`INK-S0530`](diagnostics.md#类继承接口与扩展-ink-s0500)）。对接口直接与继承方法按 [`iface-class-ref-self`](../../semantic/06-oop-and-interfaces.md#iface-class-ref-self) 校验声明（**接口方法签名中一律禁止引用 `self` 或 `typeof(self)`，违者直接报硬错误 [`INK-S0533`](diagnostics.md#类继承接口与扩展-ink-s0500)**，而返回类型中引用其他非 `self` 具名形参如 `func bar(&self, x: i32) -> (typeof(x + 1))` 则由[签名检查上下文](check.md#arch-sema-typecheck)合法放行；接口默认方法体内仅禁止将 `typeof(self)` 当作具体值类型使用）。`IsComptimeOnly` 类型禁止实现或继承任何接口（[`INK-S0531`](diagnostics.md#类继承接口与扩展-ink-s0500)），亦禁止声明运行期静态字段与非泛型标注 `#[reflect]`（[`INK-S0405`](diagnostics.md#类型布局与-ffi-ink-s0400)）。同一 `BaseClause` 源码直接重复同一接口报 [`INK-S0532`](diagnostics.md#类继承接口与扩展-ink-s0500)（泛型实例化后才相同的项合并）。
- **类虚表（[`class-inherit-vdispatch`](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch)）**：
  - `buildClassVirtualSlots` 复制直接基类的槽位，按 [`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi) 的槽序处理本层声明。对匹配的继承槽，依据 [`class-inherit-vdispatch`](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch) 校验覆写资格。以类型标志收束后的 [`SemFunctionDetail::IsComptimeOnly`](session.md#arch-sema-session) 判定覆写方法的可用性，违规报 [`INK-S0520`](diagnostics.md#类继承接口与扩展-ink-s0500)。校验通过后只更新 `MethodSlots` 中的目标，保留 `VirtualIntroDecls` 中的首次声明。新增槽同时追加两项。两表均以 `hir::ResolvedMethodRef` 保存泛型实例键，写入 [`hir::VTableLayout`](../hir/types.md#arch-hir-types)。
  - 校验全部类成员与覆写规则：漏标 `#[override]` 报 [`INK-S0510`](diagnostics.md#类继承接口与扩展-ink-s0500)；无命中或覆写非虚/`#[final]` 方法报 [`INK-S0511`](diagnostics.md#类继承接口与扩展-ink-s0500)/[`INK-S0512`](diagnostics.md#类继承接口与扩展-ink-s0500)；非 `#[final]` 类方法禁止按值 `self`（报 [`INK-S0518`](diagnostics.md#类继承接口与扩展-ink-s0500)）；全部函数/方法禁止可变引用 `&T` 形参带默认值（报 [`INK-S0519`](diagnostics.md#类继承接口与扩展-ink-s0500)；`&const T` 形参允许带默认值，遵循 [`call-param-ref`](../../semantic/04-calls-and-lifecycle.md#call-param-ref)）；仅对类虚槽覆写应用 [`class-inherit-vdispatch`](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch) 中保持 `public` 的检查，模板头、签名、协变返回、默认实参与发散约束违规报 [`INK-S0513`](diagnostics.md#类继承接口与扩展-ink-s0500)–[`INK-S0516`](diagnostics.md#类继承接口与扩展-ink-s0500)；与可见基类**显式声明的**非虚方法或静态方法签名冲突报 [`INK-S0517`](diagnostics.md#类继承接口与扩展-ink-s0500)（不阻断派生类覆写基类仅采纳的接口默认方法，且按 [`class-inherit-vdispatch`](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch) 与 [`op-cast-protocol`](../../semantic/05-expressions-and-flow.md#op-cast-protocol) 豁免 `__cast__`、`__cast_from__` 及生命周期方法 `__construct__`/`__init__`/`__deinit__`/`__copy__`/`__assign__`）；派生类字段、嵌套类型或别名与基类同名可见成员冲突报 [`INK-S0210`](diagnostics.md#名称解析作用域与可见性-ink-s0200)/[`INK-S0211`](diagnostics.md#名称解析作用域与可见性-ink-s0200)。

## 3. 接口方法声明身份、共享等价类与显式接口实现（[`iface-disambig`](../../semantic/06-oop-and-interfaces.md#iface-disambig)）

1. **计算拓扑接口列表**：按 [`reflect-interfaces`](../../semantic/10-reflection.md#reflect-interfaces) 的 BFS + 拓扑排序产出 `DirectInterfaces` 与 `AllInterfaces`（同步写入 `NominalTypeInfo::DirectParentInterfaces`）。
2. **建立接口声明身份与等价类（Union-Find）**：
   - 每个接口直接声明的方法 `InterfaceMethodIdentity{DeclaringInterface, MethodDef}` 为独立身份；菱形继承到达同一身份自动合一。
   - 若子接口重声明统一方法覆盖若干父声明（含带默认体与无体重新抽象），或不同路径覆盖了同一祖先方法，校验子接口统一声明对所有父声明的签名/协变返回/`#[noreturn]` 合法性，将这些身份并入同一**共享实现等价类**；等价类内所有来源必须绑定至唯一实现。
3. **显式接口实现绑定（`func M.I[T].f(...)`）**：
   - 根据 [`iface-class-ref-self`](../../semantic/06-oop-and-interfaces.md#iface-class-ref-self) 解析限定接口和直接声明身份，非法宿主（如 `extend`）或限定不匹配报 [`INK-S0540`](diagnostics.md#类继承接口与扩展-ink-s0500)。按 [`class-inherit-vdispatch`](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch) 校验 `#[override]` 标记：替换有效默认体时漏标 `#[override]` 报 [`INK-S0510`](diagnostics.md#类继承接口与扩展-ink-s0500)，对无有效默认体的抽象等价类误标 `#[override]` 报 [`INK-S0511`](diagnostics.md#类继承接口与扩展-ink-s0500)；显式绑定不经过类虚槽或普通方法的可见性筛选。
   - 绑定整个共享等价类，并校验该显式实现（含继承自基类的显式实现）的签名、协变返回类型与 `#[noreturn]` 同时满足**该等价类内的全部声明身份**（不仅限于显式限定的单个父接口，违者报 [`INK-S0514`](diagnostics.md#类继承接口与扩展-ink-s0500)–[`INK-S0516`](diagnostics.md#类继承接口与扩展-ink-s0500)）；同等价类重复绑定（含继承自基类的显式实现）报 [`INK-S0541`](diagnostics.md#类继承接口与扩展-ink-s0500)。显式实现不注入宿主普通成员表。
4. **普通方法与跨无关接口默认体决议**：
   - 将全部**未显式绑定**的共享等价类按 `(MethodName, CanonicalNonReturnSig)` 分组（从而统一捕获无共同祖先接口的跨接口同名同参方法冲突）：
     - 若宿主存在匹配该组的普通方法（按 [`iface-class-ref-self`](../../semantic/06-oop-and-interfaces.md#iface-class-ref-self) 筛选可见性），校验其返回类型与 `#[noreturn]` 同时兼容**组内全部等价类的全部声明身份**，并按该组是否存在任意有效默认体校验 `#[override]`（替换默认体漏标报 [`INK-S0510`](diagnostics.md#类继承接口与扩展-ink-s0500)，仅兑现无体抽象方法却误标报 [`INK-S0511`](diagnostics.md#类继承接口与扩展-ink-s0500)）；
     - 若宿主无匹配普通方法：跨组内全部等价类收集有效默认体与抽象需求；若存在唯一支配所有等价类的有效默认体且不与宿主字段、私有方法或静态方法冲突，采纳该默认体；若全无默认体报缺失实现 [`INK-S0535`](diagnostics.md#类继承接口与扩展-ink-s0500)；若存在跨无关接口或同等价类的多个互不支配默认体、抽象需求与默认体并存，或默认体与宿主成员冲突，报 [`INK-S0536`](diagnostics.md#类继承接口与扩展-ink-s0500)。
   - 接口表中绑定类虚方法的条目用 `InterfaceSlotBinding::ClassVTableSlot` 索引类虚表。
5. **生成 `InterfaceTableLayout` 与 `InterfaceIndexEntry`**：对所有非 `IsComptimeOnly` 具体实现类型按 [`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi) 填充 `(T, I)` 表（每槽写入 `InterfaceMethodSlotEntry`），供 [`RuntimeReflectPlanner`](reflect.md#arch-sema-reflect-runtime) 按 `(hash64, TypeKey)` 升序排布二分接口索引。

## 4. 保留协议声明期校验、隐式合成与重载共存校验

- **保留协议声明期强校验（`ProtocolSignatureValidator`）**：在 Phase 2（模板非依赖部分在 Phase 1、依赖部分在实例化点，传入 `InstanceKey`）对全部 `__*__` 保留协议方法（以及非模板函数/方法误写 `forward` 参数的 [`INK-S0604`](diagnostics.md#泛型与单态化-ink-s0600) 校验）执行声明期强校验（失败报 [`INK-S0560`](diagnostics.md#类继承接口与扩展-ink-s0500)–[`INK-S0565`](diagnostics.md#类继承接口与扩展-ink-s0500)，不回退至其他协议）：
  - 生命周期协议：`__construct__`（含模板参数与参数包可推导性检查）、`__init__`、`__deinit__`、`__copy__`、`__assign__`（含 `#[noncopyable]` 互斥）；
  - 运算符协议：二元算术/位运算/比较/`__contains__`、一元运算、`__deref__`、复合赋值 `__i*__`、`__getitem__`/`__setitem__`、`__call__`、`__cast__`/`__cast_from__`（含内置类型扩展与 `enum.__eq__` / `extend Enum` `__cast__` 与 `__cast_from__` 禁令）；
  - 集合与迭代协议：`__list_builder__`/`__list_push__`/`__list_finish__`、`__map_builder__`/`__map_insert__`/`__map_finish__`、`__iter__`/`__iter_ref__`/`__iter_mut__`/`__next__`。
- **隐式生命周期方法合成（`NominalChecker::synthesizeImplicitConstructorsAndCopyMeta`）**：按对应语言规范记录于 `NominalTypeInfo`（并按需生成合成 `HirFuncBody`，标记 `SynthLifecycleTag`）：
  - **合成构造器**：遵循 [`init-default-synth`](../../semantic/04-calls-and-lifecycle.md#init-default-synth)（排除 `slice`/`mut_slice`/`string`、5 种运行期反射句柄与无体 FFI 类型；[`attr-runtime-tag`](../../semantic/08-comptime-and-metaprog.md#attr-runtime-tag) 的 `AttrRetention.Runtime` 与 `AttrRetention.Comptime` 伴生 `struct` 均保留全部形参与默认值，后者为 `comptime func __construct__`）；普通 `struct` 与伴生 `struct` 的合成构造器在调用点直接降级为 [`ConstructInitKind::AggregateFieldList`](../hir/nodes.md#arch-hir-exprs) 原位字段构造（不生成按值搬运形参的 `HirFuncBody`，自然支持 `#[nonmovable]` 字段）；
  - **独立合成 `__copy__` / `__assign__`**：遵循 [`mem-copy-protocol`](../../semantic/03-memory-and-ownership.md#mem-copy-protocol) 与 [`mem-copy-assign`](../../semantic/03-memory-and-ownership.md#mem-copy-assign)，分别判定并写入 `HasSynthesizedCopyCtor` / `HasSynthesizedCopyAssign`；
  - **隐式虚 `__deinit__`、`drop_in_place` 与 `delete_thunk`**：遵循 [`drop-raii-aggregate`](../../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate)，所有 `class`（即使未手写 `__deinit__`）均生成合成 `drop_in_place` 入口（按严格顺序执行：调用本层 `__deinit__` → [`HirStmtKind::RollbackClassVptr`](../hir/nodes.md#arch-hir-stmts) 回滚至直接基类虚表 → 逆序析构本层非平凡字段 → 尾调用直接基类 `drop_in_place`）与 `delete_thunk`；实现任意接口的非 `IsComptimeOnly` 值类型（`struct`/`enum`/`union`）同样经 [`SymbolMangler::mangleDropInPlace`](#arch-sema-mangler) / `mangleDeleteThunk` 生成接口表槽位所需的 `drop_in_place` 与 `delete_thunk`。
- **`OverloadCoexistenceChecker`**：在 Phase 2 对每个模块根作用域的合并重载集（本地 + 导入）以及每个名义类型/接口的成员方法重载集校验 [`basic-overload-dims`](../../semantic/01-basic-concepts.md#basic-overload-dims)、[`basic-overload-excluded`](../../semantic/01-basic-concepts.md#basic-overload-excluded) 与 [`basic-init-hook`](../../semantic/01-basic-concepts.md#basic-init-hook)（含禁止任何 `#[init]` 钩子与同名声明共存或重载），发现不可共存重载时报告 [`INK-S0210`](diagnostics.md#名称解析作用域与可见性-ink-s0200)。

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
            bool synthesizeImplicitConstructorsAndCopyMeta(hir::TypeId NominalType);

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
   - 禁止实例字段、运行期静态字段、嵌套类型与生命周期协议（[`INK-S0574`](diagnostics.md#类继承接口与扩展-ink-s0500)）；目标为非 `#[final]` `class` 的 `extend` 实例方法同样禁止按值 `self`（报 [`INK-S0518`](diagnostics.md#类继承接口与扩展-ink-s0500)）；禁止对内置类型声明用户 `__*__`（`std.core` 自举许可除外，[`INK-S0564`](diagnostics.md#类继承接口与扩展-ink-s0500)）；禁止对 `enum` 在 `extend` 中声明 `__cast__` 与 `__cast_from__`（[`INK-S0562`](diagnostics.md#类继承接口与扩展-ink-s0500)）。
   - 检查本模块可见主定义与继承成员冲突；同一模块内目标结构等价的多个 `extend` 间，方法按 [`basic-overload-dims`](../../semantic/01-basic-concepts.md#basic-overload-dims) 检查，`using` 与 `static comptime const` 严禁与任何成员（包括方法及其他 `using`/`static comptime const`）重名（即使 `where` 互斥亦报 [`INK-S0575`](diagnostics.md#类继承接口与扩展-ink-s0500)）。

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
  - 对**全部**具体名义类型（**包含 [`IsComptimeOnly`](../../semantic/08-comptime-and-metaprog.md#ct-only-types) 结构体、类、枚举与联合体**）填充 `hir::NominalTypeInfo` 并调用 `LayoutTable::storeNominalInfo`：登记 `DirectBaseType`、`DirectParentInterfaces`、`EnumTagType`（供 `TypeKey` v1 与编译期运算使用）、按 `ExpandedOrder` 排列的逻辑字段表 `FieldMeta[]` 与枚举变体表 `EnumVariantMeta[]`（`EnumVariants`），以及以 `hir::ResolvedMethodRef` 表示的 `CompleteInitHookChain`、`CopyCtor`、`CopyAssign`、`LayerDeinit`。
- **目标 ABI 字节布局计算（`LayoutCalculator::computeLayout`）**：
  1. **先对全部具体名义类型（含 `IsComptimeOnly`）执行按值布局环检测**：通过 `QueryGuard(TypeLayoutCompute, Type)` 沿值字段与 `array[Self, 0]` 递归检测按值无限尺寸环（报 [`INK-S0440`](diagnostics.md#类型布局与-ffi-ink-s0400)），杜绝 `struct Bad { var t: type; var s: Bad; }` 漏检。
  2. 跳过 `IsComptimeOnly`、裸 `Interface`、`Opaque` 与 `void`（无目标 ABI 字节布局，直接返回空布局）。
  3. **`struct` / `class`**：字段严格按 `ExpandedOrder` 排列。`class` 偏移 `0` 放置 `vptr`，派生类字段自 `size(DirectBase)` 起排布不复用基类尾填且整体对齐继承 `max(align(DirectBase), align(OwnFields), ExplicitAlign)`；支持字段级 `#[align(N)]`（仅与 `#[packed]` 实例字段互斥，`#[packed]` 类型的 `static` 字段允许 `#[align(N)]`）；`#[packed]` 校验禁止直接或递归按值包含 `class`、`IsNonMovable`、自定义 `__construct__`/`__init__`/`__copy__` 或非平凡可析构字段（[`INK-S0445`](diagnostics.md#类型布局与-ffi-ink-s0400)），字段对齐强制为 `1`；类型级 `#[align(N)]` 取 `max(NaturalAlign, N)`；最终尺寸满足最小 1 字节且向上圆整至对齐整数倍；任何具体类型总字节数超过目标 `isize.MAX` 报 [`INK-S0441`](diagnostics.md#类型布局与-ffi-ink-s0400)。
  4. **`union`**：所有字段偏移为 `0`，支持字段级 `#[align(N)]`（与 `#[packed]` 互斥）；若标注 `#[packed]`，同样校验禁止直接或递归按值包含 `class`、`IsNonMovable`、自定义 `__construct__`/`__init__`/`__copy__` 或非平凡可析构字段（[`INK-S0445`](diagnostics.md#类型布局与-ffi-ink-s0400)），有效对齐为 `#[packed]` 强制 `1` 或 `max(各字段有效对齐, 类型级 ExplicitAlign)`，尺寸为最大字段尺寸向上圆整至有效对齐（超过目标 `isize.MAX` 报 [`INK-S0441`](diagnostics.md#类型布局与-ffi-ink-s0400)）；`#[repr("C")] union` 额外校验 `isPlainCopyableUnion == true`（[`INK-S0452`](diagnostics.md#类型布局与-ffi-ink-s0400)）。
  5. **`enum`**：按 [`layout-enum-tag`](../../semantic/09-layout-and-ffi.md#layout-enum-tag) 决定 `EnumStorageType`：既无 `#[tag]` 也无 `#[repr("C")]` 时，非空枚举选最小能容纳全部判别值的定宽整型（若全为非负值优先选无符号整型，如 `[0, 127]` 选 `u8`），空枚举无存储类型占 1 字节对齐 1；标注 `#[tag(Int)]`（含同时标注 `#[repr("C"), tag(Int)]`）时无论是否为空枚举均使用 `Int`；仅标注 `#[repr("C")]` 时无论是否为空枚举均使用 C `int` 同宽有符号整型（判别值越界已由 `NominalChecker::checkEnumDiscriminants` 报告 [`INK-S0424`](diagnostics.md#类型布局与-ffi-ink-s0400)）；空枚举在任何标注组合下均不具备 FFI 资格。
  6. **非名义复合与内建句柄类型**：`array[T, N]` 在 `N == 0` 时占 `align(T)` 字节，`N > 0` 时占 `N * size(T)`（溢出 `isize.MAX` 报 [`INK-S0441`](diagnostics.md#类型布局与-ffi-ink-s0400)）；`tuple[...]` 与 `Closure` 按捕获/元素顺序对齐排布（空元组/无捕获闭包占 1 字节对齐 1）；`*Interface`/`&Interface`/`string`/`slice`/`mut_slice`/`func` 与运行期反射句柄均按 [`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi) 计算确定性单槽/双槽布局。
- **FFI 与 ABI 校验（`FfiValidator`）**：
   - `FfiValidator` 以 [`layout-repr-c`](../../semantic/09-layout-and-ffi.md#layout-repr-c) 的使用位置构造带边种类的类型图，按 [FFI 安全资格指针环共归纳](query.md#3-ffi-安全资格指针环共归纳) 求解并缓存。非 Ink ABI 函数、独立 `FuncType` 和 `LambdaExpr` 的按值边界及 [C 变参](../../semantic/09-layout-and-ffi.md#ffi-c-variadic)检查使用同一判定，目标分类器还须验证过对齐聚合体的传递支持（[`INK-S0460`](diagnostics.md#类型布局与-ffi-ink-s0400)–[`INK-S0465`](diagnostics.md#类型布局与-ffi-ink-s0400)）。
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
            bool checkFfiSafeTarjanScc(hir::TypeId RootType);

            SemaSession& Session;
            const SemaServices& Services;
    };
} // namespace ink::sema
```

---

### arch-sema-type-key

**跨单元规范类型键编码器（`TypeKey` v1 与 FNV-1a 64 位哈希）** `[DONE]`

`TypeKeyEncoder` 严格按照 [`ffi-type-key`](../../semantic/09-layout-and-ffi.md#ffi-type-key) 版本 1 字节格式将规范 `hir::TypeId` 编码为确定性字节序列，并计算固定算法的 64 位 FNV-1a 哈希，通过 [`hir::TypeTable::cacheTypeKey`](../hir/types.md#arch-hir-types) / `findCachedTypeKey` 驻留，供编译期 `type == type`、`TypeDesc`、[`InterfaceIndexEntry`](reflect.md#arch-sema-reflect-runtime)、[`SymbolMangler`](#arch-sema-mangler) 与 [`.inkmeta`](../inkmeta/schema.md#arch-inkmeta-identity) 共同消费。

- `encodeType` 以 `MonomorphKey::ParentInstance` 对齐嵌套模板各层，以 `DeclOrigin::HostDeclDef` 还原生成声明的宿主，枚举读取 `NominalTypeInfo::EnumTagType`。类型路径中的 `using`、伴生记录和生成层遵循 [`ffi-type-key`](../../semantic/09-layout-and-ffi.md#ffi-type-key)。
- `encodeStableDeclKey` 返回未特化声明的 [`StableDeclKeyBytes`](../inkmeta/schema.md#arch-inkmeta-identity)，对经宏/装饰器生成的顶层或成员声明完整编码 `DeclOrigin`（含实例化产物 `0x0C` 宿主实例层、展开链及关键字词法序号 `L(P)`），保证同模块不同卫生展开生成的同名私有函数或 `private var` 永不碰撞。下文记 `B(X)` 为 `N` 编码的字节数及紧随的原始字节 `X`。`N`、`L`、`A`、`M`、字节序和拼接方式沿用 [`ffi-type-key`](../../semantic/09-layout-and-ffi.md#ffi-type-key)。
- `encodeInstanceKey` 返回独立实例键 `01 L(Frame)`。由根到叶遍历 `ParentInstance` 链，每层 `Frame = B(encodeStableDeclKey(TemplateDef)) L(A) L(M)`，分别取该层 `CanonicalArgs` 与 `ForwardModes`。空指针对应空链 `01 00`。此格式用于跨单元实例身份，不替换类型键中已有的声明路径编码。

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
            explicit TypeKeyEncoder(const SemaSession& Session);

            EncodedTypeKey encodeType(hir::TypeId CanonicalType) const;
            std::vector<std::uint8_t> encodeDeclPath(hir::DefId DeclDef, const hir::MonomorphKey* InstanceKey) const;
            std::vector<std::uint8_t> encodeStableDeclKey(hir::DefId DeclDef) const;
            std::vector<std::uint8_t> encodeInstanceKey(const hir::MonomorphKey* Key) const;
            static std::uint64_t computeFnv1a64(std::span<const std::uint8_t> Bytes) noexcept;

        private:
            void appendTypeNode(hir::TypeId Type, std::vector<std::uint8_t>& Out) const;
            void appendDeclChain(hir::DefId DeclDef, const hir::MonomorphKey* InstanceKey, std::vector<std::uint8_t>& Out) const;
            void appendGenericArg(const hir::GenericArg& Arg, std::vector<std::uint8_t>& Out) const;
            void appendConstValuePayload(hir::ConstValId ValId, hir::TypeId ValType, std::vector<std::uint8_t>& Out) const;

            const SemaSession& Session;
    };
} // namespace ink::sema
```

---

### arch-sema-mangler

**确定性跨单元符号修饰器（`SymbolMangler`）** `[DONE]`

`SymbolMangler` 统一为[`发射规划`](emission.md#arch-sema-emission)、[元数据](../inkmeta/schema.md#arch-inkmeta-reuse)和[代码生成](../codegen/emit.md#arch-codegen-globals)提供目标链接名。

- **表示边界**。返回值不包含 LLVM 的 `\01` 哨兵，后端封装见 [AOT 符号表示](../codegen/abi.md#arch-codegen-abi)。
- **显式 FFI 外部符号**。仅当 `WrapLayerDepth == 0 && SynthTag == SynthLifecycleTag::None` 时，按 [`ffi-link-symbol`](../../semantic/09-layout-and-ffi.md#ffi-link-symbol) 委托 [`TargetContext::decorateExternalSymbol`](session.md#arch-sema-target) 处理（`@wrap` 下沉产生的内层原实现一律走内部 `_INKv1_fn_...` 编码，绝不与外层导出的 C 符号冲突）；所需参数字节数由 [`hir::computeWin32ParamStackBytes`](../hir/types.md#arch-hir-types) 计算。
- **内部符号**。文本格式为 ASCII `_INKv1_<KindTag>_<Len>_<LowerHex>`。`Len` 是原始载荷字节数的十进制表示，不加前导零。`LowerHex` 按原顺序将每个字节写为两位小写十六进制数。`mangleComdatGroupKey` 无条件直接返回对应的完整内部符号名（自然满足 COFF/PE 平台 COMDAT 组名必须等于定义符号自身名称的硬约束）。

下表从左到右拼接各字段。`D(x)`、`I(x)`、`T(x)` 分别对[编码器](#arch-sema-type-key)的 `encodeStableDeclKey(x)`、`encodeInstanceKey(x)`、`encodeType(x).Bytes` 使用 `B` 定界。两位十六进制数表示一个字节。`DefId`、`TypeId`、指针只作查表输入，不将数值、地址或摘要写入载荷。

| `KindTag` | 载荷 |
| --- | --- |
| `fn` | `D(FuncDef) I(InstanceKey) N(WrapLayerDepth) Synth`。普通函数、方法、构造器和 `#[init]` 的 `Synth = 00`。各层 `@wrap` 使用原声明身份与各自层号。合成的 `DefaultCtor`、`MemberwiseCopyCtor`、`MemberwiseCopyAssign` 使用所属类型的声明身份，`Synth` 依次为 `01`、`02`、`03`；运行期动态全局/静态字段初始化函数体（`DynamicGlobalInit`）使用该全局/静态字段的 `D(GlobalDef) I(HostInstanceKey) 00 04`。[`SynthLifecycleTag::DropInPlace`](../hir/nodes.md#arch-hir-containers) 转交 `dp`，同一入口只生成一个名称 |
| `gv` | `D(GlobalDef) I(HostInstanceKey)` 后接普通全局的 `00` 或静态字段的 `01 N(DirectFieldOrdinal)`。字段序号按展开后的直接字段顺序确定，无序号时不写会话内哨兵（`D(GlobalDef)` 已包含 `DeclOrigin` 完整展开链，保证卫生隔离的宏生成私有全局变量不冲突） |
| `ig` | `D(GlobalDef) I(HostInstanceKey) 01 N(DirectFieldOrdinal)`，用于泛型运行期动态静态字段的跨 TU 共享一次性初始化守卫（`InitGuard`，`linkonce_odr`） |
| `mi` | `B(CanonicalModulePath)`，模块级运行期动态全局初始化聚合入口函数（由 `AotProgramInitSynthesizer` 在三阶段启动序第 2 阶段按模块依赖顺序调用） |
| `vt`、`ix`、`td`、`rt`、`dp`、`dl` | `T(TargetType)`，分别用于类虚表、接口索引、类型描述、运行期元数据、原地析构入口和删除桩 |
| `it` | `T(ImplType) T(InterfaceType)` |
| `fd`、`fi`、`fx` | 分派表、调用桩、销毁桩分别用对应标签，目标载荷相同。具名函数为 `00 D(TargetDef) I(InstanceKey)`，函数指针适配器为 `01 T(ClosureOrFuncType)`（原函数指针类型），闭包为 `02 T(ClosureOrFuncType)`（具体闭包类型）。未使用的参数不进入编码 |
| `id` | `T(ImplType) T(InterfaceType) T(DefaultOriginInterface) D(MethodDef)` |
| `cf` | `T(ClassType) T(InterfaceType) N(InterfaceSlotIndex)` |

```cpp
namespace ink::sema
{
    enum class FuncDispatchTargetKind : std::uint8_t
    {
        NamedFunc,
        FuncPtrAdapter,
        Closure,
    };

    class SymbolMangler final
    {
        public:
            SymbolMangler(const SemaSession& Session, const TypeKeyEncoder& TypeKeys);

            // 显式 FFI 符号返回经 TargetContext::decorateExternalSymbol 修饰后的纯链接名（不含 "\01"）；内部符号返回 _INKv1_fn_...
            std::string mangleFunction(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, std::uint32_t WrapLayerDepth = 0, hir::SynthLifecycleTag SynthTag = hir::SynthLifecycleTag::None) const;
            std::string mangleGlobalVar(hir::DefId GlobalDef, const hir::MonomorphKey* HostInstanceKey, std::uint32_t DirectFieldOrdinal = hir::HirGlobalVar::InvalidFieldOrdinal) const;
            std::string mangleStaticFieldInitGuard(hir::DefId GlobalDef, const hir::MonomorphKey* HostInstanceKey, std::uint32_t DirectFieldOrdinal) const;
            std::string mangleModuleDynamicGlobalInit(ModuleId Module) const;

            std::string mangleClassVTable(hir::TypeId ClassType) const;
            std::string mangleInterfaceTable(hir::TypeId ImplType, hir::TypeId InterfaceType) const;
            std::string mangleInterfaceIndex(hir::TypeId TargetType) const;
            std::string mangleTypeDesc(hir::TypeId TargetType) const;
            std::string mangleRuntimeTypeMetadata(hir::TypeId TargetType) const;
            std::string mangleDropInPlace(hir::TypeId TargetType) const;
            std::string mangleDeleteThunk(hir::TypeId TargetType) const;

            std::string mangleFuncDispatchTable(FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType) const;
            std::string mangleFuncInvokeThunk(FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType) const;
            std::string mangleFuncDestroyThunk(FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType) const;

            std::string mangleInterfaceDefaultAdapter(hir::TypeId ImplType, hir::TypeId InterfaceType, hir::TypeId DefaultOriginInterface, hir::DefId MethodDef) const;
            std::string mangleClassInterfaceForwardThunk(hir::TypeId ClassType, hir::TypeId InterfaceType, std::uint32_t InterfaceSlotIndex) const;
            std::string mangleComdatGroupKey(std::string_view MangledSymbol) const;

        private:
            static std::string formatInkInternalSymbol(std::string_view KindTag, std::span<const std::uint8_t> CanonicalPayload);

            const SemaSession& Session;
            const TypeKeyEncoder& TypeKeys;
    };
} // namespace ink::sema
```
