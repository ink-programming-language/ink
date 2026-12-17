# 07. 泛型模板、`where` 约束与参数包 `[DONE]`

本册定义 Ink 的两阶段模板检查边界、`comptime` 分支的语义检查时机、`where` 约束求值模型、泛型实参自动推导边界（含 `forward` 转发形参推导与特化）以及参数包与值泛型参数规则。

语法见[主文法](../Ink-grammar-Rules.bnf)的 `TemplateHeader`、`WhereClause`、`GenericArgs` 和 `ArgumentList`。

---

## 1. 两阶段模板检查与编译期分支边界

### gen-two-phase

**模板检查时机与 `comptime` 分支三步边界** `[DONE]`

Ink 在模板定义点和实例化点分两阶段检查模板。模板内外的 `comptime if`（含 `BaseClause` 中的 `ComptimeBaseIf`）和 `comptime for` 都先解析全部分支，再按下述规则决定何时检查分支体。

1. **语法解析**覆盖全部分支。Layer 2 立即报告语法错误。`quote` 体在此时只检查定界符配平、转义与当前层插值语法，按 `CodeKind` 的内部语法校验推迟至活跃分支求值时。
2. **模板定义点**检查模板头、声明及分支体外的非依赖部分。
   - 模板声明的 `TemplateParamList` 经[片段拼接](08-comptime-and-metaprog.md#meta-quote-splice)后不得为空。模板参数名必须唯一，至多允许一个位于末尾且无默认值的参数包。内层模板和模板体内的局部声明、形参或成员均不得遮蔽外层模板参数。`extend` 须通过 [`extend-template-params`](06-oop-and-interfaces.md#extend-template-params) 校验。
   - 函数形参列表至多有一个无默认值的形参包。包与后续形参的绑定见 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable)。`forward` 的限制见 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward)。
   - 按 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context) 检查签名和声明位置。模板自身的展开期装饰器只在定义点执行一次，可见成员范围见 [`meta-expand-order`](08-comptime-and-metaprog.md#meta-expand-order)。静态校验型装饰器与带依赖实参的属性在具体实例化时求值。
   - 依赖模板参数或 `forward` 传递模式的类型、表达式和成员访问（含泛型类型中的 `self.member`）推迟至实例化检查。定义点检查分支体外的非依赖名与非依赖表达式，包括迭代源、可达条件和非依赖 `ComptimeBlock`（只检查，不提前执行）。无限定调用 `foo(x)` 的候选集取自模板定义作用域，不按实参类型追加候选。
   - 定义点按**短路规则**跳过已知不可达的条件项，包括已命中 `comptime if` 后的 `elif` 条件、`where` 中已知为假的断言之后的项以及`where` 断言内被 `&&` / `||` 短路的右侧。若前项依赖模板参数而尚不能决定可达性，仍检查后续非依赖名与非依赖项的类型。例如 `where (false, missing())` 跳过 `missing()`，`where (B, missing())` 中 `B` 为模板参数时，未声明的 `missing` 在定义点报错。
   - 即使条件是 `comptime if (true)`，也不进入分支体做名称解析，留到实例化时展开检查。
3. **实例化点完整语义检查（名称解析 + 双向类型检查 + 代码生成）**：
   - **实参代入、`where` 作用域与短路求值**：代入具体实参（类型、编译期值、参数包以及各 `forward` 形参的三态物理传递模式），按从左到右**短路求值** `where (Item1, Item2, ...)` 编译期 `bool` 断言合取列表：
     - `where` 子句可引用本声明模板参数、外层封闭模板参数以及成员方法中的 `Self`，**禁止**引用运行期函数值形参。源码中的 `WhereClause` 至少有一项。[片段拼接](08-comptime-and-metaprog.md#meta-quote-splice)或[参数包展开](#gen-packs-and-value-params)后若没有断言，合取结果为 `true`，仍按[显式声明的约束](01-basic-concepts.md#basic-overload-dims)处理。
     - 可达断言必须为 `bool`，非依赖项在定义点检查，依赖项在实例化点检查。遇到 `false` 立即停止，不再代换、解析或求值后续断言。单项中的 `&&` / `||` 同样短路。实例化时的短路不撤销定义点诊断。
   - **候选淘汰与硬错误**按错误来源区分。
     - 对重载函数或方法、显式泛型函数值与 `extend` 候选，签名或 `where` 内的依赖表达式代换失败、断言为 `false` 时，淘汰当前候选并继续筛选（SFINAE）。这包括缺失成员 `T.Item`、非法数组 `array[void, 1]` 和将 `T = &U` 代入 `&T` / `*T` / `?T` 产生的非法类型。Ink 不执行引用折叠。直接实例化泛型类型或单候选模板时，`where` 失败报错。
     - 以下错误必须报告，不能靠更换候选规避。执行 `compileError(...)`、整除零、越界、编译期堆泄漏、超资源或递归深度限制、向 `forward` 代入顶层引用类型（见 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward)）均属硬错误。签名代换触发的泛型类型定义体内部错误，以及候选胜出后的函数体错误也属硬错误。
   - **泛型类型实例化采用及早成员检查（Eager Checking）**：
     - 以具体实参实例化 `struct`、`class`、`enum`、`union` 或 `interface` 时，立即检查 `where` 和 `BaseClause`（含 `ComptimeBaseIf`）。展开声明级 `comptime if / for`，检查字段、布局、`using` 别名和 `static comptime const`。声明级 `ComptimeBlock` 的执行时机见 [`meta-expand-order`](08-comptime-and-metaprog.md#meta-expand-order)。
     - 活跃分支内的所有非模板成员方法也立即实例化并检查，包括构造、析构、拷贝、静态方法、普通实例方法、虚方法和接口实现。未被调用的方法同样检查。
     - 声明自身带有独立 `TemplateHeader` 的泛型成员方法（如 `template[U: type] func map(...)`）仍保持两阶段检查，推迟至各自调用点按具体 `U` 实例化；
     - **条件能力成员的规范写法**：若某成员方法仅在 `T` 满足额外约束（如实现比较或可拷贝）时合法，须将其置于声明级 `comptime if (cond) ${ ... }` 中（条件为 `false` 时跳过检查且不生成该方法），或通过带 `where (...)` 约束的 `extend Type[T]` 提供；
   - **模板内 `extend` 可见性**：遵守 [`extend-methods`](06-oop-and-interfaces.md#extend-methods) 的定义点闭合原则（绝不引入调用点模块的 `extend`）；
   - **分支展开**。按具体实参求值并展开 `ComptimeBaseIf`、`comptime if / for` 与参数包。模板内外均只对命中分支体执行名称解析、声明上下文检查、完整双向类型检查和[代码生成](architecture.md#arch-sema-hir-hooks)。
   - **严格不变性（Invariance）、条件分派边界与禁止同类型名异元数重载**：
     - 所有用户定义泛型类型与泛型接口对全部模板参数均保持**严格不变（Invariant）**（例如 `Box[*Derived]` 不隐式转为 `Box[*Base]`，`IListener[Derived]` 与 `IListener[Base]` 互不兼容）；仅内置指针、引用、切片与可空类型遵守 [`conv-implicit`](02-types-and-conversions.md#conv-implicit)；
     - Ink **不支持**针对类型声明（`struct` / `class` / `union` / `enum` / `interface` / `using`）的显式特化或偏特化（类型内分支特化统一用 `comptime if` + `typeInfo(T)` 表达）；泛型函数/方法/`extend` 的全员显式 `where` 共存与决议规则见 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 与 [`call-overload-tiebreak`](04-calls-and-lifecycle.md#call-overload-tiebreak)；
     - 遵守 [`basic-namespace-single`](01-basic-concepts.md#basic-namespace-single)，禁止声明同名但模板参数个数不同的多个泛型类型（可选参数使用默认模板参数表达）。

**标准验收用例**：

```ink
// OK: missing() 位于未命中编译期分支体内，跳过名称解析与类型检查
template[T: type]
func f() -> void {
    comptime if (false) { missing(); }
}

// Error（定义点立即报错）: 非依赖名 missing 位于 comptime 分支体之外
template[T: type]
func g() -> void {
    missing();
}
```

以下反例在语法解析时即报错。

```ink-error
// Error（语法解析期立即报错）: 未命中分支仍须语法合法
template[T: type]
func h() -> void {
    comptime if (false) { 1 + ; }
}
```

---

## 2. 泛型实参自动推导

### gen-deduction

**实参自动推导与禁止反向推导边界** `[DONE]`

**绑定顺序**

1. `GenericArgs` 中的实参顺序见 `ArgumentList`。按声明序绑定显式实参，同一模板参数只能绑定一次。尾部参数包只接受位置实参。若显式位置实参已覆盖到包，本步确定整个包，后续推导不再追加元素。
2. 从调用点推导未绑定的参数和包。先处理普通实参和显式标注的 Lambda，再按 [`closure-type-inference`](04-calls-and-lifecycle.md#closure-type-inference) 并行检查省略类型的 Lambda。
3. 仅对仍未绑定的参数，按声明序从左至右求值默认模板实参。
4. 检查所有参数均已绑定且满足各自的 `ParamType`。依赖先前参数的类型在前序参数确定后校验。代入签名和 `forward` 模式，按 [`gen-two-phase`](#gen-two-phase) 短路求值 `where`。

**结构匹配**

泛型函数、方法、构造器、属性和装饰器可省略全部或部分模板实参。展开透明 `using` 后，逐层匹配形参模式与实参类型。将泛型函数名赋给具体期望 `FuncType` 时，匹配也包括返回类型。

可推导类型参数、参数包及直接出现在刚性结构中的值参数，如 `array[T, N]` 中的 `T` 和 `N`。不支持模板模板参数，抽象类型构造器可用编译期函数与 `(MakeBox(T))` 表达。

| 允许的调整 | 推导条件 |
| --- | --- |
| 剥离顶层引用或转发修饰 | `&T`、`&const T`、`forward x: T` 均推导非引用的 `T`，另按 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward) 记录传递模式 |
| 放宽指针顶层只读限定 | `*U` 匹配 `*const T` 或 `?*U` 匹配 `?*const T` 时，`T = U` |
| 查找泛型基类或接口 | 仅限指针（含可空、只读）或引用（含只读）模式，不含按值 `Holder[T]`。沿派生或实现类型的基类链和接口表查找唯一的 `Holder[...]` 实例 |

后两项可组合，如 `*Derived` 匹配 `*const Base[T]`。若同时匹配 `IListener[A]` 和 `IListener[B]`，推导失败。其他隐式转换、调用点省略的默认函数实参均不参与推导。同一参数从多处推得的具体类型必须一致，不计算公共超类型。

下列位置仅在实参确定后核验，不用于反推。

- 关联成员类型 `T.Item`、计算表达式 `array[i32, N + 1]`、括号类型表达式 `(chooseType(T))`、包下标 `Ts...[0]` 和丢弃或变换参数的依赖别名。
- 函数体、`where` 和返回类型（上文期望 `FuncType` 的情形除外）。仅在这些位置出现且没有默认值的模板参数须显式指定。

**包与字面量**

- `args: Ts...`、`args: &const Ts...` 等按对应位置逐项推导。零个实参推导为空包。对于 `tuple[A, Ts..., B]`、`func(A, Ts...) -> R` 等同层至多一个展开项的模式，先对齐首尾固定项，再用中间序列推导包。
- 同一个包从多处推得的长度和各项类型必须一致。`ps: Pair[T, Us]...` 中的普通参数 `T` 也须逐项一致，空包无法提供 `T`。

| 同一 `T` 的实参 | 结果 |
| --- | --- |
| 唯一具体数值类型与同族未定型表达式 | 按具体类型定型并检查范围，`same(cast[i32](1), 2)` 得 `i32` |
| 全为同族未定型数值 | 按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 默认取 `i64` 或 `f64` |
| 混用未定型整数与浮点数 | `same(1, 2.5)` 推导失败 |
| 复合字面量与其他实参 | 复合字面量先独立定型。`f([1, 2, 3], cast[i32](4))` 匹配 `array[T, N]` 和 `T` 时，前者给出 `i64`，后者给出 `i32`，推导失败 |
| `null` 与唯一具体可空类型 `?U` | `T = ?U` |
| 全为 `null`，或 `null` 与非可空值 | 推导失败，须显式指定，如 `same[?i32](null, x)` |

**外层类型实参**

- 可唯一推导时，构造器 `Wrapper(v)`、`new Wrapper(v)`、`new[ptr] Wrapper(v)`，类型限定调用 `Holder.unwrap(h)` 和静态方法 `Wrapper.make(v)` 均可省略外层 `[...]`。原地构造还可从 `ptr: *Wrapper[T]` 推导 `T`。
- 泛型别名展开为刚性构造器且全部参数可唯一反推时也可省略，如 `template[T: type] using SamePair = Pair[T, T];` 后调用 `SamePair(1, 2)`。
- `Wrapper.make[U](v)` 的 `[U]` 只绑定方法参数。外层参数可显式写成 `Wrapper[T].make[U](v)`。无法推导时须写明外层参数，如 `new Wrapper[u8]()`。指针类型调用静态方法须加括号，如 `(*u8).fromAddr(addr)`。
- `Outer[T].Inner(x)` 不从 `x` 反推外层参数。须显式给出 `Outer[T]`，在其内部作用域可直接使用外层 `T`。
- `extend` 从接收者静态类型推导，见 [`extend-template-params`](06-oop-and-interfaces.md#extend-template-params)。

```ink
template[T: type, N: usize]
func arrayLen(arr: &const array[T, N]) -> usize { return N; }

template[A: type, B: type, Ts: type...]
// 模板参数包须在声明末尾。元组匹配模式中的单个展开项可以居中。
func middleCount(t: tuple[A, Ts..., B]) -> usize { _ = t; return packLen(Ts); }

template[T: type]
func identity(x: T) -> T { return x; }

func deductionDemo() -> void {
    const a: array[i32, 4] = [1, 2, 3, 4];
    const n = arrayLen(a);                              // OK: 推导 T = i32, N = 4
    const m = middleCount((1, "mid", true, 2.0));       // OK: 首尾对齐推导 A = i64, Ts = [string, bool], B = f64
    const fp: func(i32) -> i32 = identity;              // OK: 从期望 FuncType 推导 T = i32
    _ = (n, m, move(fp));
}
```

---

## 3. 参数包、值泛型参数与默认模板参数

### gen-packs-and-value-params

**参数包下标/长度/展开、值泛型合法类型与默认模板参数** `[DONE]`

**下标与展开**

`packLen(pack)`（见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)）在编译期返回 `usize` 长度。`pack...[i]` 要求 `i` 为编译期 `usize` 常量且小于包长。非包和越界均报错。循环规则见 [`ct-for`](08-comptime-and-metaprog.md#ct-for)。

| 包 | 下标结果 | `comptime for` |
| --- | --- | --- |
| 类型包 `Ts`、模板值包 `Ns` | 编译期常量 | 路径 A |
| 值形参包 `args` | 按形参类型或 `forward` 模式决定地点分类，`forward(args...[i])` 逐项保留传递模式并跟踪移出状态 | 路径 B |
| 捕获包 `xs` | 见 [`closure-capture-value`](04-calls-and-lifecycle.md#closure-capture-value) 与 [`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref) | 路径 B |

除上述三种操作和[编译期片段序列拼接](08-comptime-and-metaprog.md#meta-quote-splice)外，参数包必须在下列位置用 `Pattern...` 展开。

- 形参列表 `ParamList` / `NormalParamList`、`FuncTypeParamList`，以及模板内显式标注形参类型的 `LambdaParamList`。
- 实参列表 `ArgumentList`、`GenericArgs`，元组 `ParenOrTupleExpr` 和集合 `CollectionLiteral`。参数包展开优先于容器展开，见 [`op-collection-literal`](05-expressions-and-flow.md#op-collection-literal)。
- `BaseClause`、`CaptureList` 和 `WhereClause`。

除容器展开和 AST 列表拼接（见 [`meta-quote-splice`](08-comptime-and-metaprog.md#meta-quote-splice)）外，模式必须包含至少一个未展开的包。多个包必须等长并逐项同步展开，如 `foo(combine(xs, ys)...)`。空包产生空序列，`tuple[Ts...]` 得到 `tuple[]`，`(args...)` 得到 `()`，`where ((Ts is I)...)` 恒真。单元素包的 `(args...)` 得到一元组 `(a,)`。

**值泛型参数**

类型参数写作 `T: type` 或 `Ts: type...`。值参数 `V: ParamType` 可依赖同一参数表中更早的类型或值参数，如 `template[T: type, V: T]`、`template[N: usize, Arr: array[i32, N]]`。代入后校验具体类型。模板内 `V` 是只读 `comptime const`，禁止修改或 `move`。

只接受具有确定结构相等性的下列类型。

- 内置整数、`bool`、`char`、按 UTF-8 字节比较的 `string`、标量 `enum` 与 `type`，包括 `tuple[type, usize]` 等嵌套使用。
- `CodeKind`、`MetaTarget`、`AttrRetention`、`DecoratorRole`、`DeclScope`、`TypeKind`、`RuntimeTypeKind`。
- 由合法类型递归组成的 `?T`、`tuple`、`array` 和 `struct`。结构体须可移动、无内部可变性、不定义 `__copy__` 或 `__deinit__`。按实例字段比较，忽略用户的 `__eq__`。

`f32` 和 `f64` 禁止用作值参数，避免 NaN 和有符号零影响单态化键。

  - **规范单态化键、局部泛型类型同一性与一等函数值边界**：
    - 规范单态化键为 `(TemplateDeclId, CanonicalArgs, ForwardModes)`——所有透明 `using` 类型别名先完全展开，值泛型实参求值为规范编译期值，`forward` 模板额外纳入各 `forward` 形参的三态物理模式；跨模块相同规范键指向同一名义类型与同一 ODR 实例；
    - 泛型函数或方法中的 `LocalTypeDecl` 由局部声明身份和外层完整单态化键共同确定。同一局部声明在 `CanonicalArgs` 或 `ForwardModes` 不同时产生不同名义类型。即使模板参数 `T` 同为 `i32`，`forward x: T` 在可变左值和只读左值调用中也会使 `typeof(&x)` 分别得到 `*i32` 和 `*const i32`，依赖该类型的局部字段可能有不同的类型或布局。
    - 显式指定全部模板实参的普通泛型函数可作为一等函数值使用（如 `const fn: func(i32) -> i32 = id[i32];`；含 `forward` 形参模板的禁用见 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward)）。
- **默认模板参数与递归深度上限**：
  - 默认模板实参可引用同一 `TemplateParamList` 中更早声明的模板参数，如 `template[T: type, A: type = DefaultAlloc[T]]`。求值时机见 [`gen-deduction`](#gen-deduction)。
  - 带默认值的模板参数可出现在非末尾位置（调用点可通过命名泛型实参绑定后续参数，位置实参仍按顺序依次分配）；`extend` 声明禁止默认模板参数（见 [`extend-template-params`](06-oop-and-interfaces.md#extend-template-params)）；
  - 模板递归实例化受编译器最大递归深度硬上限约束（实现保证默认上限**不低于 128 层**，可通过编译参数调整），超限直接报硬编译错误（不触发 SFINAE）。

```ink
template[R: type, Args: type...]
func wrapCallback(cb: func(Args...) -> R) -> func(Args...) -> R {
    return lambda[cb = move(cb)](args: Args...) -> R {  // OK: 模板内显式类型 Lambda 形参包，实例化后定长单态
        return cb(args...);
    };
}
```
