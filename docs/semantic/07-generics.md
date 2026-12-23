# 07. 泛型模板、`where` 约束与参数包 `[DONE]`

语法见[主文法](../Ink-grammar-Rules.bnf)的 `TemplateHeader`、`WhereClause`、`GenericArgs` 和 `ArgumentList`。

---

## 1. 两阶段模板检查与编译期分支边界

### gen-two-phase

**模板检查时机与 `comptime` 分支三步边界** `[DONE]`

Ink 在模板定义点和实例化点分两阶段检查模板。模板内外的 `comptime if`（含 `BaseClause` 中的 `ComptimeBaseIf`）和 `comptime for` 都先解析全部分支，再按下述规则决定何时检查分支体。

1. **语法解析**覆盖全部分支。Layer 2 立即报告语法错误。`quote` 体在此时只检查定界符配平、转义与当前层插值语法，按 `CodeKind` 的内部语法校验推迟至活跃分支求值时。
2. **模板定义点**检查模板头、声明及分支体外的非依赖部分。
   - 绑定本层[模板实参](#gen-deduction)前，必须确定本层模板形参的数量、名称、种类（类型或值）、顺序及包位置。决定这些信息的列表拼接和动态名称若依赖本层实参，在定义点报错。内层模板头可以使用已绑定的外层实参。后续形参的类型和[默认实参](#gen-packs-and-value-params)仍可依赖前序形参。
     - 在此时按标注分类，包括包参数。标注不依赖本层实参，且其规范类型为 `type` 时是类型参数，其余为值参数。可用已绑定的外层实参归一化标注。分类在实例化时不变。例如 `using Meta = type;` 后的 `T: Meta` 与 `T: type` 同类，而 `V: T` 依赖本层 `T` 时即使传入 `T = type` 仍为值参数。
     - 设 `extra(B)` 按 `B` 的值生成 `U: type` 或空的 `TemplateParam` 片段。`template[B: bool, $(extra(B))] func f() -> void {}` 不合法。若 `B` 是外层模板参数，则可在外层实例中展开内层的 `template[T: type, $(extra(B))]`。`template[T: type, V: T, U: type = T]` 也合法。
   - 模板声明的 `TemplateParamList` 经[片段拼接](08-comptime-and-metaprog.md#meta-quote-splice)后不得为空。模板参数名必须唯一，至多允许一个位于末尾且无默认值的参数包。内层模板和模板体内的局部声明、形参或成员均不得遮蔽外层模板参数。`extend` 须通过 [`extend-template-params`](06-oop-and-interfaces.md#extend-template-params) 校验。
   - 按 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable) 直接绑定实参的函数、方法和闭包，其形参列表至多有一个形参包。形参包之后的普通形参必须有可绑定的名字或默认值。按[片段拼接](08-comptime-and-metaprog.md#meta-quote-splice)后的声明顺序检查，在展开形参包之前判定，包长为零也不例外。形参包本身的语法见 [`ParamCore` 和 `LambdaParam`](../Ink-grammar-Rules.bnf)。`forward` 的限制见 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward)。
   - 按 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context) 检查签名和声明位置。装饰器的执行时机、实参要求和可见成员范围以 [`meta-expand-order`](08-comptime-and-metaprog.md#meta-expand-order) 为准，带依赖实参的属性见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)。
   - 依赖模板参数或 `forward` 传递模式的类型、表达式和成员访问（含泛型类型中的 `self.member`）推迟至实例化检查。非限定名称的依赖性见 [`gen-dependent-lookup`](#gen-dependent-lookup)。定义点检查分支体外的非依赖名与非依赖表达式，包括迭代源和非依赖 `ComptimeBlock`（只检查，不提前执行）。
     - 例如，`template[T: type] func read(x: &const T) -> i32 { return x.value; }` 在实例化时按 [`op-deref`](05-expressions-and-flow.md#op-deref) 检查 `x.value`。设 `Box` 有公开的 `i32` 字段 `value`，`p: *Box` 指向有效对象，`*Box` 没有可见的同名扩展。`read(*p)` 推得 `T = Box`，而 `read(p)` 推得 `T = *Box`，在函数体检查时因找不到成员而报错。
   - **条件与约束的静态检查**。对分支体外的所有 `comptime if` / `elif` 条件与 `where` 断言，检查非依赖名和非依赖项的类型，包括后续条件、断言以及 `&&`、`||` 的右操作数。条件和断言的类型已确定时须为 `bool`。此检查不求值，也不根据先前条件的真假裁剪检查范围。实例化时仍按[条件求值顺序](08-comptime-and-metaprog.md#ct-eval-forms)和下述约束短路规则处理依赖项与实际求值。
     - 设 `missing` 是未声明的非依赖名，且已声明 `comptime const Off: bool = false;`。`where (false, missing())`、`where (1 == 2, missing())` 与 `where (Off, missing())` 均在定义点报未声明错误。改为 `where (Off, 1)` 则报类型错误。若 `check()` 是已声明且返回 `bool` 的编译期函数，`where (Off, check())` 通过定义点检查，实例化时不执行 `check()`。
   - 即使条件是 `comptime if (true)`，也不进入分支体做名称解析，留到实例化时展开检查。
3. **实例化点**按具体实参检查约束、展开声明和分支，完成名称解析与双向类型检查。
   - **实参代入与约束求值**。确定类型、编译期值、参数包和各 `forward` 形参的物理传递模式后，按从左到右的顺序对 `where` 中的编译期布尔断言做短路合取。
     - `where` 子句可引用本声明模板参数、外层封闭模板参数以及成员方法中的 `Self`，**禁止**引用运行期函数值形参。源码中的 `WhereClause` 至少有一项。[片段拼接](08-comptime-and-metaprog.md#meta-quote-splice)或[参数包展开](#gen-packs-and-value-params)后若没有断言，合取结果为 `true`，仍按[显式声明的约束](01-basic-concepts.md#basic-overload-dims)处理。
     - 实际到达的依赖断言在代入后须为 `bool`。遇到 `false` 立即跳过后续断言。单项中的 `&&`、`||` 按 [`op-nullable-ops`](05-expressions-and-flow.md#op-nullable-ops) 短路，跳过的右操作数与跳过的断言同样处理。
     - 仅对实际到达的部分进行依赖名称查找、类型检查、实例化和求值。跳过的部分不产生代换失败或硬错误。定义点对非依赖项已作出的诊断仍然有效。
     - 例如，设 `bool` 没有可见的静态方法 `missing`。对 `template[T: type] where (T == i32 || T.missing()) func f() -> void {}`，`f[i32]()` 成功，`f[bool]()` 因查找 `bool.missing` 失败而淘汰唯一候选。若改用未声明的非依赖名 `missing()`，则在模板定义点报错。
   - **候选淘汰与硬错误**按错误来源区分。筛选时执行的 `compileWarning` 见 [`ct-limits-io`](08-comptime-and-metaprog.md#ct-limits-io)。
     - 筛选函数调用、方法调用、显式泛型函数值或 `extend` 的候选时，直接代换环境包括签名、`where` 和实际用于补齐本候选的默认模板实参，不包括未采用的默认模板实参或调用时求值的普通形参默认值。若在该环境中代换依赖表达式失败，或 `where` 断言为 `false`，则淘汰当前候选并继续筛选（SFINAE）。代换失败包括缺失成员 `T.Item`、非法数组 `array[void, 1]` 和将 `T = &U` 代入 `&T` / `*T` 产生的非法类型，也包括代入后违反 [`forward` 形参类型限制](04-calls-and-lifecycle.md#call-param-forward)的情况。Ink 不执行引用折叠。
     - 在该环境中代换依赖项时，若嵌套泛型类型自身的 `where` 为 `false`，则按当前候选代换失败处理，不为这组实参实例化类型定义体。
     - 直接实例化泛型类型或其他无需筛选候选的模板时，`where` 失败报编译错误。方法调用的候选筛选范围见 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable)。
     - 以下错误必须报告，不能靠更换候选规避。执行 `compileError(...)`、整除零、越界、编译期堆泄漏、超资源或递归深度限制均属硬错误。直接代换时触发的泛型类型定义体内部错误，以及候选胜出后的函数体错误也属硬错误。
   - 泛型类型按[成员实例化规则](#gen-member-instantiation)区分声明检查与方法体检查。
   - 扩展成员的登记、模板内可见性与使用点查找见 [`extend-methods`](06-oop-and-interfaces.md#extend-methods)。
   - **分支展开**。按具体实参求值并展开 `ComptimeBaseIf`、`comptime if / for` 与参数包。模板内外均只展开命中的分支体，在对应的声明或函数体检查阶段完成名称解析、声明上下文检查和双向类型检查。

**泛型类型的不变性与声明限制**

- 用户定义的泛型类型和泛型接口对所有模板参数严格不变。例如，`Box[*Derived]` 不隐式转换为 `Box[*Base]`，`IListener[Derived]` 与 `IListener[Base]` 互不兼容。内置指针、引用和切片的转换见 [`conv-implicit`](02-types-and-conversions.md#conv-implicit)。
- `struct`、`class`、`union`、`enum`、`interface` 和 `using` 声明均不支持显式特化或偏特化。类型内的分支特化统一用 `comptime if` 配合 `typeInfo(T)` 表达。
- 按 [`basic-namespace-single`](01-basic-concepts.md#basic-namespace-single)，同一声明空间内的泛型类型即使模板参数个数不同也不得同名。可选参数使用 [`gen-packs-and-value-params`](#gen-packs-and-value-params) 规定的默认模板实参。

泛型函数和方法的重载登记见 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims)，调用决议见 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable) 至 [`call-overload-tiebreak`](04-calls-and-lifecycle.md#call-overload-tiebreak)。

**标准验收用例**

```ink
template[T: type] where (T == i32) struct Only {}

template[T: type] where (T == i32 || T == bool)
func choose(x: T) -> Only[T] { return Only[T](); }

template[U: type] where (U != i32)
func choose(x: U) -> bool { return false; }

func checkOverload() -> void {
    // 两个函数的 where 均成立。若未淘汰第一个候选，两个候选平级，调用会产生歧义。
    _ = choose(false);    // Only[bool] 的约束不满足，淘汰第一个候选，选中第二个
}

func control(x: i32) -> Only[i32] { return choose(x); }  // 仅第一个候选可行
// using Bad = Only[bool];                               // 直接实例化时约束不满足，报编译错误
```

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

#### gen-member-instantiation

**泛型类型的成员声明与方法体**

- 实例化 `struct`、`class`、`enum`、`union` 或 `interface` 时，检查 `where` 及 `BaseClause`，按 [`meta-expand-order`](08-comptime-and-metaprog.md#meta-expand-order) 展开声明并执行声明级校验。立即检查全部活跃成员的声明与签名、字段、`using` 别名、[`static comptime const`](08-comptime-and-metaprog.md#ct-var-scope)、布局、协议、重写与接口实现关系。尚依赖方法自身模板参数或 `forward` 传递模式的部分，在对应实参或模式确定时检查。
- 具体宿主的声明检查与扩展登记的衔接见 [`extend-methods`](06-oop-and-interfaces.md#extend-methods)。
- 泛型类型和[泛型扩展](06-oop-and-interfaces.md#extend-methods)的方法体按需实例化。选定实际调用的目标、取得方法的函数值，或必须提供具体实现（如虚表槽、接口分派表项）时，检查对应的整个方法体。调用包括编译期调用和隐式的构造、拷贝、赋值与析构。检查不依赖运行时是否走到该调用，也不受优化影响。方法体错误是[硬错误](#gen-two-phase)，不重新选择候选。
- 仅声明为 `public`、参与候选筛选、读取方法签名或检查 [`typeof` 的不求值操作数](08-comptime-and-metaprog.md#ct-typeof)均不要求实例化方法体。这不推迟[定义点](#gen-two-phase)应报告的错误。若希望实例连方法声明也不提供，可用声明级 `comptime if` 排除该方法。

#### gen-dependent-lookup

**非限定名称的依赖性与绑定时机**

对定义点应检查的非限定名称，按 [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin) 的顺序查找。若尚未展开的声明或依赖基类可能改变该使用点的绑定或重载集，该名称就是依赖名。即使当前已找到同名声明，也要推迟到实例化时确定。其余名称在定义点绑定，找不到就报编译错误。

- **局部作用域**。按[声明顺序](01-basic-concepts.md#basic-decl-order)和[遮蔽规则](01-basic-concepts.md#basic-scope-shadow)，只考虑在原使用点可能生效的声明。对[平铺展开](08-comptime-and-metaprog.md#meta-quote-splice)，从已解析的语法判断可能引入的静态声明名，无需进入分支做名称解析。动态声明名或拼接产物尚不确定时，按其可能引入的可见名称判断。
- **类型作用域**。查找到类型作用域时，考虑[尚未展开的成员](08-comptime-and-metaprog.md#meta-expand-order)以及依赖基类可能贡献的[继承成员](06-oop-and-interfaces.md#class-inherit-vdispatch)。若更内层的确定绑定已使查找停止，外层的不确定性不影响该引用。
- **实例化**。相关声明展开、依赖基类确定后，按模板定义处的词法环境和原使用位置完成查找，生成代码遵循[词法卫生](08-comptime-and-metaprog.md#meta-quote-hygiene)。找不到时按 [`gen-two-phase`](#gen-two-phase) 区分代换失败与硬错误。

两个阶段的查找都不使用仅在调用方可见的声明。非限定调用 `foo(x)` 不按实参类型追加候选。扩展的可见性见 [`extend-methods`](06-oop-and-interfaces.md#extend-methods)。

下例假设外层没有同名声明。

```ink
template[B: bool]
func choose() -> i32 {
    var x: i32 = 1;
    comptime if (B) ${ var x: i32 = 2; }
    // missing();                 // 定义点报错，平铺体无法引入 missing
    return x;                     // choose[true]() 返回 2，choose[false]() 返回 1
}

template[B: bool]
class Parent {
    comptime if (B) ${ static comptime const Limit: i32 = 4; }
}

template[B: bool]
class Child : Parent[B] {
    static func limit() -> i32 { return Limit; }
}
```

- 删去 `choose` 中第一条声明后，`choose[true]()` 仍返回 `2`，`choose[false]()` 在实例化时找不到 `x`，报编译错误。
- 保留第一条声明、把平铺体改为普通块时，两次调用都返回 `1`。
- `Child[true].limit()` 返回 `4`。仅实例化 `Child[false]` 时，`limit` 的签名合法。调用 `Child[false].limit()` 时才因[检查方法体](#gen-member-instantiation)找不到 `Limit` 而报错。

---

## 2. 泛型实参自动推导

### gen-deduction

**实参自动推导与禁止反向推导边界** `[DONE]`

**绑定顺序**

每个模板头分别绑定。直接写出的 `[]` 和经[片段拼接](08-comptime-and-metaprog.md#meta-quote-splice)或[参数包展开](#gen-packs-and-value-params)后为空的泛型实参列表，均视为显式给出了 `GenericArgs`。

对函数名或方法名显式给出 `GenericArgs` 时，调用和取值都只保留该函数或方法自身带 `TemplateHeader` 的候选。`SubscriptOrGenericArgs` 解析为[自定义下标](05-expressions-and-flow.md#op-index-protocol)时不适用此筛选，包括零实参下标 `obj[]`。

例如，给定 `func f() -> i32 { return 1; }` 和 `template[T: type = i32] func f() -> i32 { return 2; }`，`f()` 按[重载决胜规则](04-calls-and-lifecycle.md#call-overload-tiebreak)返回 `1`，`f[]()` 和 `f[bool]()` 都返回 `2`。

1. **绑定显式实参**。`GenericArgs` 中的排列见 `ArgumentList`。位置实参按声明顺序绑定，命名实参按名称绑定，同一模板参数只能绑定一次。尾部参数包只接受位置实参。仅当至少一个显式位置实参绑定到包时，才在本步确定整个包，后续推导不再追加元素。
2. **推导**。按下文的结构匹配规则推导未绑定的参数和包。涉及 Lambda 时，推导顺序见 [`closure-type-inference`](04-calls-and-lifecycle.md#closure-type-inference)。
3. **补空包**。若使用点为当前模板显式给出了 `GenericArgs`，且尾部参数包因没有推导来源而仍未绑定，则将该包绑定为空包。省略 `GenericArgs` 时跳过本步。推导失败或结果冲突不能通过补空包重试。
4. **补默认值**。仅对仍未绑定的普通模板参数，按声明序从左至右求值[默认模板实参](#gen-packs-and-value-params)，失败分类见 [`gen-two-phase`](#gen-two-phase)。
5. **核验**。检查所有参数均已绑定且满足各自的 `ParamType`。依赖先前参数的类型在前序参数确定后校验。代入签名和 `forward` 模式后，按 [`gen-two-phase`](#gen-two-phase) 检查 `where`。

例如，给定 `template[Ts: type...] struct P {}` 和 `template[T: type, Ts: type...] struct Q {}`，`P[]` 和 `Q[i32]` 的 `Ts` 均为空包。`Q[]` 缺少普通模板参数 `T`，报编译错误。

**结构匹配**

泛型函数、方法、属性和装饰器可省略全部或部分模板实参。构造器自身的模板实参见 [`init-syntax-scope`](04-calls-and-lifecycle.md#init-syntax-scope)，所属类型的实参见下文“外层类型实参”。

展开透明 `using` 后，逐层匹配形参模式与实参类型。函数类型按 [`ffi-abi`](09-layout-and-ffi.md#ffi-abi) 区分。例如，不能从 `func_ptr(i32) -> i32` 实参推导 `func(T) -> T` 中的 `T`。将泛型函数名赋给具体期望 `FuncType` 时，匹配也包括返回类型。例如，将 [`template[T: type] async func f() -> Task[T]`](11-coroutines-and-async.md#async-declaration) 的函数名赋给 `func_ptr() -> Task[i32]` 时，从调用签名推得 `T = i32`。

可推导类型参数、参数包及直接出现在刚性结构中的值参数，如 `array[T, N]` 中的 `T` 和 `N`。不支持模板模板参数，抽象类型构造器可用编译期函数与 `(MakeBox(T))` 表达。

| 允许的调整 | 推导条件 |
| --- | --- |
| 剥离顶层引用或转发修饰 | `&T`、`&const T`、`forward x: T` 均推导非引用的 `T`，另按 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward) 记录传递模式 |
| 放宽指针顶层只读限定 | `*U` 匹配 `*const T` 时，`T = U` |
| 查找泛型基类或接口 | 仅限指针（含只读）或引用（含只读）模式，不含按值 `Holder[T]`。沿派生或实现类型的基类链和接口表查找唯一的 `Holder[...]` 实例 |

后两项可组合，如 `*Derived` 匹配 `*const Base[T]`。若同时匹配 `IListener[A]` 和 `IListener[B]`，推导失败。其他隐式转换、调用点省略的默认函数实参均不参与推导。同一参数从多处推得的具体类型必须一致，不计算公共超类型。

按[透明别名](02-types-and-conversions.md#type-alias-using)展开后的结构逐位置推导。直接位于确定构造位置的参数可以重排，重复出现须取得一致结果，固定项只核验。展开后消失的参数或仅出现在下列非推导位置的参数不能由此反推。例如 `Flip[A, B] = Pair[B, A]` 时，`Flip[T, U]` 匹配 `Pair[i32, bool]` 得 `T = bool`、`U = i32`。

下列位置仅在实参确定后核验，不用于反推。

- 关联成员类型 `T.Item`、计算表达式 `array[i32, N + 1]`、括号类型表达式 `(chooseType(T))`和包下标 `Ts...[0]`。
- 函数体、`where` 和返回类型（上文期望 `FuncType` 的情形除外）。
- 含多个长度待推导的包展开项的平铺列表。该限制覆盖同层全部项，包括固定项。即使多次展开同一个包，也不尝试分段推导。实参确定后，按 [`gen-packs-and-value-params`](#gen-packs-and-value-params) 展开并核验整个列表。`extend` 目标另受 [`extend-template-params`](06-oop-and-interfaces.md#extend-template-params) 限制。

**包与实参类型推导**

- 直接调用时，先按 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable) 确定绑定到 `args: Ts...`、`args: &const Ts...` 等形参包的实参。若显式模板实参未确定 `Ts`，则按这些实参逐项推导，零项时推得空包。
- 匹配类型模式中的列表时，若同层只有一个包展开项待推导，先对齐首尾固定项，再用中间序列推导包，如 `tuple[A, Ts..., B]`、`func(A, Ts...) -> R`。
- 同一个包从多处推得的长度和各项类型必须一致。`ps: Pair[T, Us]...` 中的普通参数 `T` 也须逐项一致，空包无法提供 `T`。

代入显式模板实参和已确定的外层参数后，若仍需从某个实参推导模板参数，则使用 [`call-overload-context`](04-calls-and-lifecycle.md#call-overload-context) 的独立定型结果做结构匹配。除 [`closure-type-inference`](04-calls-and-lifecycle.md#closure-type-inference) 和下文对孤立 `nullptr`、未定型数字的专门规定外，该实参无法独立定型时，候选推导失败。无论实参顺序如何，都不得用其他普通实参推得的类型改写已参与结构匹配的结果。不参与推导的位置在代入后检查。

孤立 `nullptr` 不为任何形参模式提供推导信息。先由其他实参、显式模板实参或默认模板实参确定形参类型，再按 [`conv-nullptr`](02-types-and-conversions.md#conv-nullptr) 检查。例如 `g[T]` 的形参为 `p: *T, v: T` 时，`g(nullptr, 1)` 从第二个实参推得 `T = i64`。

| 同一 `T` 的实参 | 结果 |
| --- | --- |
| 唯一具体数值类型与同族未定型表达式 | 按具体类型定型并检查范围，`same(cast[i32](1), 2)` 得 `i32` |
| 全为同族未定型数值 | 由 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 确定 `T` |
| 混用未定型整数与浮点数 | `same(1, 2.5)` 推导失败 |
| 复合字面量与其他实参 | `f([1, 2, 3], cast[i32](4))` 匹配 `array[T, N]` 和 `T` 时分别推得 `i64` 和 `i32`，推导失败。若模板参数依次为 `T`、`N`，显式调用 `f[i32, 3]([1, 2, 3], cast[i32](4))` 则按 `array[i32, 3]` 检查，匹配成功 |
| `p: *i32` 与空指针 | `same(p, nullptr)` 推得 `T = *i32`。`same(nullptr, nullptr)` 推导失败，可写 `same[*i32](nullptr, nullptr)` |

**外层类型实参**

- 可唯一推导时，构造器 `Wrapper(v)`、`new Wrapper(v)`、`new[ptr] Wrapper(v)`，类型限定调用 `Holder.unwrap(h)` 和静态方法 `Wrapper.make(v)` 均可省略外层 `[...]`。原地构造还可从 `ptr: *Wrapper[T]` 推导 `T`。
- 从调用实参反推外层类型实参时，只使用推导前可从[模板定义点骨架](08-comptime-and-metaprog.md#meta-expand-order)确定的构造器或方法签名，包括可确定的[合成构造器](04-calls-and-lifecycle.md#init-default-synth)签名和下述映射得到的扩展签名。尚待展开的条件分支、循环、拼接或装饰器产物不提供推导信息。不得为寻找签名而试选模板实参或试展开声明。确定外层实参后，按 [`gen-two-phase`](#gen-two-phase) 实例化类型，构造按 [`init-syntax-scope`](04-calls-and-lifecycle.md#init-syntax-scope) 判定，方法调用按 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable) 筛选候选。
- 泛型别名展开后，若按本节的结构匹配规则可唯一反推出全部别名实参，调用时也可省略外层 `[...]`，如 `template[T: type] using SamePair = Pair[T, T];` 后调用 `SamePair(1, 2)`。
- `Wrapper.make[U](v)` 的 `[U]` 只绑定方法参数。若省略外层 `[...]` 会使外层模板参数未绑定，须在类型名后写出泛型实参列表，如 `Wrapper[T].make[U](v)` 或 `new Wrapper[u8]()`。指针类型调用静态方法须加括号，如 `(*u8).fromAddr(addr)`。
- `Outer[T].Inner(x)` 不从 `x` 反推外层参数。须显式给出 `Outer[T]`，在其内部作用域可直接使用外层 `T`。
- 对可见的 [`extend`](06-oop-and-interfaces.md#extend-template-params)，将宿主与扩展的模板参数分别作为独立占位量。仅当能把规范化的扩展目标唯一地结构匹配到宿主骨架时，才将已知方法签名中的扩展参数替换为对应的宿主模式，用映射后的签名推导宿主。例如 `extend Box[U]` 的静态 `make(x: U)` 映射到 `Box[T]` 后用 `x: T` 推导 `Box.make(1)` 的 `T`。多个不同的宿主解报推导失败。得到唯一宿主后从具体接收者重新核验扩展匹配和约束，再按通常的候选分层决议。映射本身不选中扩展。

例如，[`optional[T]`](../std/optional.md#可选值) 的构造器中，只有无参签名在确定 `T` 之前就可用于推导。因此 `optional()` 和 `optional(1)` 都无法推导外层类型实参，报编译错误。指定 `T` 后可分别写作 `optional[i32]()` 和 `optional[i32](1)`。

```ink
template[T: type, N: usize]
func arrayLen(arr: &const array[T, N]) -> usize { return N; }

template[A: type, B: type, Ts: type...]
// 模板参数包须在声明末尾。元组匹配模式中的单个展开项可以居中。
func middleCount(t: tuple[A, Ts..., B]) -> usize { _ = t; return packLen(Ts); }

template[Ts: type...]
func twice(x: tuple[Ts..., Ts...]) -> usize { return packLen(Ts); }

template[Ts: type...]
func check(source: tuple[Ts...], repeated: tuple[Ts..., Ts...]) -> void {}

template[T: type]
func identity(x: T) -> T { return x; }

template[Ts: type...]
func count(args: Ts...) -> usize { return packLen(Ts); }

template[Ts: type...]
func length() -> usize { return packLen(Ts); }

template[Us: type...]
func relay() -> usize { return count[Us...](1, 2); }

func deductionDemo() -> void {
    const a: array[i32, 4] = [1, 2, 3, 4];
    const n = arrayLen(a);                              // OK: 推导 T = i32, N = 4
    const m = middleCount((1, "mid", true, 2.0));       // OK: 首尾对齐推导 A = i64, Ts = [string, bool], B = f64
    // _ = twice((1, 2));                               // 同层有两个展开项，无法推导 Ts，报编译错误
    _ = twice[i32]((1, 2));                             // 按 tuple[i32, i32] 核验，返回 1
    // _ = twice[i32]((1,));                            // 展开后长度不符，报编译错误
    check((1,), (1, 2));                                // 从首个实参推得 Ts = [i64]，再核验第二个实参
    const fp: func(i32) -> i32 = identity;              // OK: 从期望 FuncType 推导 T = i32
    const ptr: func_ptr(i32) -> i32 = identity;         // OK: 从期望函数指针类型推导 T = i32
    _ = count();                                       // 由零个调用实参推得空包，返回 0
    _ = count[](1, 2);                                 // 与 count(1, 2) 相同，返回 2
    _ = relay[]();                                     // Us 展开为零项，调用 count[](1, 2)，返回 2
    // _ = count[i32](1, 2);                           // Ts 已固定为 [i32]，实参过多，报编译错误
    _ = length[]();                                    // Ts 没有推导来源，补为空包，返回 0
    // _ = length();                                   // 未给出泛型实参列表，Ts 未绑定，报编译错误
    _ = (n, m, move(fp), ptr(1));
}
```

---

## 3. 参数包、值泛型参数与默认模板参数

### gen-packs-and-value-params

**参数包下标/长度/展开、值泛型合法类型与默认模板参数** `[DONE]`

**下标与展开**

`packLen(pack)`（见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)）在编译期返回 `usize` 长度。`pack...[i]` 要求 `i` 为编译期 `usize` 常量且小于包长。非包和越界均报错。将包用作 `comptime for` 迭代源时，展开路径和绑定规则见 [`ct-for`](08-comptime-and-metaprog.md#ct-for)。

| 包 | 下标结果 |
| --- | --- |
| 类型包 `Ts`、模板值包 `Ns` | 编译期常量 |
| 值形参包 `args` | 按形参类型或 `forward` 模式决定地点分类，`forward(args...[i])` 逐项保留传递模式并跟踪移出状态 |
| 捕获包 `xs` | 见 [`closure-capture-value`](04-calls-and-lifecycle.md#closure-capture-value) 与 [`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref) |

除上述三种操作和[编译期片段序列拼接](08-comptime-and-metaprog.md#meta-quote-splice)外，参数包必须在下列位置用 `Pattern...` 展开。

- 形参列表 `ParamList` / `NormalParamList`、`FuncTypeParamList`，以及模板内显式标注形参类型的 `LambdaParamList`。
- 实参列表 `ArgumentList`、`GenericArgs`，元组 `ParenOrTupleExpr` 和集合 `CollectionLiteral`。
- `BaseClause`、`CaptureList` 和 `WhereClause`。

**确定每层展开的包**

按 [`meta-quote-splice`](08-comptime-and-metaprog.md#meta-quote-splice) 处理片段拼接后，对所得模式中的每一处包引用分别判定，即使多处引用指向同一个包。

1. `packLen(pack)` 的实参、`pack...[i]` 中被取项的 `pack` 和直接用作 `comptime for` 迭代源的包均不参与逐项代入。下标表达式 `i` 中的包引用独立判定。
2. 其余包引用只参与包围该处的最内层 `Pattern...`。例如 `foo(pair(args, args...[0])...)` 中，只有第一个 `args` 随展开下标变化。
3. 若有包引用参与当前 `Pattern...`，则按包序逐项代入，每个下标产生一项。参与同一模式的包必须等长，所有参与的引用同步取同一下标的元素。例如 `foo(combine(xs, ys)...)` 要求两个包等长，`foo(xs..., ys...)` 中的两个展开项各自独立。空包或展开失败均不回退到容器展开。检查时机和失败处理见 [`gen-two-phase`](#gen-two-phase)。
4. 若没有包引用参与当前 `Pattern...`，仅允许[集合字面量的容器展开](05-expressions-and-flow.md#op-collection-literal)。例如，设 `a: array[i32, 2]`，`[a...]` 可以展开数组，普通调用 `foo(a...)` 则报编译错误。

空包产生空序列。例如 `tuple[Ts...]` 得到 `tuple[]`，`(args...)` 得到 `()`，`where ((Ts is I)...)` 按[空合取](#gen-two-phase)得到 `true`。单元素包的 `(args...)` 得到一元组 `(a,)`。

下例按下标包 `Is` 选取实参。调用 `Pick[2, 0, 2].select(10, 20, 30, 40)` 时，返回表达式展开为 `[args...[2], args...[0], args...[2]]`，得到 `[30, 10, 30]`。改用 `Pick[4]` 并传入同样四个实参，实例化方法体时因下标越界报编译错误。

```ink
template[Is: usize...]
struct Pick {
    template[Ts: type...]
    static func select(args: Ts...) -> array[i64, packLen(Is)] {
        return [args...[Is]...];
    }
}
```

**值泛型参数**

[类型参数](#gen-two-phase)常写作 `T: type` 或 `Ts: type...`。值参数 `V: ParamType` 可依赖同一参数表中更早的类型或值参数，如 `template[T: type, V: T]`、`template[N: usize, Arr: array[i32, N]]`。代入后校验具体类型。模板内 `V` 是只读 `comptime const`，禁止修改或 `move`。

只接受具有确定结构相等性的下列类型。

- 内置整数、`bool`、`char`、按 [UTF-8 字节](05-expressions-and-flow.md#op-builtin-eq-string)比较的 `string` 与 `type`，包括 `tuple[type, usize]` 等嵌套使用。
- 标量 `enum`，包括 [`std.builtin` 的“编译期枚举”组](01-basic-concepts.md#basic-prelude-reserved)和 [`TypeKind`](10-reflection.md#reflect-type-kind)。
- 由合法类型递归组成的 `tuple`、`array` 和 `struct`。结构体须可移动、无内部可变性、不定义 `__copy__` 或 `__deinit__`。按实例字段比较，忽略用户的 `__eq__`。

递归检查按类型进行，即使数组长度为零也检查元素类型。[五种运行期反射句柄](01-basic-concepts.md#basic-prelude-reserved)虽[归为 `Struct`](10-reflection.md#reflect-type-kind)，但不得用作值参数类型。`f32` 和 `f64` 禁止用作值参数，避免 NaN 和有符号零影响单态化键。

例如，`template[K: RuntimeTypeInfo] struct Key {}` 在声明处报错。对 `template[T: type] struct Box {}`，`Box[RuntimeTypeInfo]` 合法，传入的是类型本身。

**规范单态化键、局部泛型类型同一性与一等函数值边界**

- 规范单态化键为 `(TemplateDeclId, CanonicalArgs, ForwardModes)`。跨模块相同的键指向同一 ODR 实例。对于名义类型，相同的键标识同一类型。声明身份和单态化键的跨单元表示见 [`ffi-type-key`](09-layout-and-ffi.md#ffi-type-key)。
  - `TemplateDeclId` 标识所属宿主中的模板声明。
  - `CanonicalArgs` 按模板形参顺序记录实参。类型实参完全展开[透明别名](02-types-and-conversions.md#type-alias-using)，值实参求值为规范编译期值，按上文的结构相等性比较。
  - `ForwardModes` 按形参顺序记录各 [`forward` 形参](04-calls-and-lifecycle.md#call-param-forward)的物理传递模式，形参包逐项记录。
- 同一链接和装载环境内，多个包按相同的单态化键独立实例化类型时，每个[运行期静态字段](01-basic-concepts.md#basic-decl-context)只分配一份存储。跨单元的定义校验与取址见 [`ffi-shared-definition`](09-layout-and-ffi.md#ffi-shared-definition)。装饰器产物的归属和去重见 [`meta-instantiation-output`](08-comptime-and-metaprog.md#meta-instantiation-output)。
- 泛型函数或方法中的 `LocalTypeDecl` 由局部声明身份和外层完整单态化键共同确定。同一局部声明在 `CanonicalArgs` 或 `ForwardModes` 不同时产生不同名义类型。即使模板参数 `T` 同为 `i32`，`forward x: T` 在可变左值和只读左值调用中也会使 `typeof(&x)` 分别得到 `*i32` 和 `*const i32`，依赖该类型的局部字段可能有不同的类型或布局。
- 显式指定全部模板实参后，函数实例的取值资格见 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable)。例如，沿用 [`gen-deduction`](#gen-deduction) 的 `identity`，可写 `const fn: func(i32) -> i32 = identity[i32];`。

**默认模板参数与递归深度上限**

- 默认模板实参可引用同一 `TemplateParamList` 中更早声明的模板参数，如 `template[T: type, A: type = DefaultAlloc[T]]`。求值时机见 [`gen-deduction`](#gen-deduction)。
- 带默认值的模板参数可出现在非末尾位置。调用点可通过[命名泛型实参](#gen-deduction)绑定后续参数。`extend` 声明的限制见 [`extend-template-params`](06-oop-and-interfaces.md#extend-template-params)。
- 模板递归实例化的深度上限可通过编译参数调整，默认上限不低于 128 层。显式配置的有效范围见 [`arch-sema-config`](../architecture/sema/session.md#arch-sema-config)。超限直接报硬编译错误，不触发 SFINAE。
  - 按[规范请求顺序](../architecture/sema/driver.md#arch-sema-instantiation-order)计深。非模板根起点为零，当前展开链首次请求展开新实例时深度加一，在进入前检查。已排队的实例沿用首次请求的深度，已完成的引用和合法递归回边不增加深度。不得由实际出队次序、并行调度或缓存命中改变是否超限的结论。

```ink
template[R: type, Args: type...]
func wrapCallback(cb: func(Args...) -> R) -> func(Args...) -> R {
    return lambda[cb = move(cb)](args: Args...) -> R {  // OK: 模板内显式类型 Lambda 形参包，实例化后定长单态
        return cb(args...);
    };
}
```

这里的 `cb(args...)` 适用于可按 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable) 绑定的实参。按值形参在函数体内是具名地点，再次按值传递需要能拷贝。若各项都是可移出的拥有值，且调用后不再使用，可改写为 `cb(move(args)...)`。包含引用时不能对整包套用这个改写，见 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move)。
