# 08. `comptime` 求值、反射、`quote`、`@decorator` 与统一 `Attribute` `[DONE]`

本册定义编译期专属类型与跨期物化边界、编译期特殊原语（`typeof`）、`comptime` 执行资源限制与外部 IO 契约、同作用域元编程展开序与环检测、编译期反射 `typeInfo(T)`、内置与自定义 `Attribute` 统一语义模型，以及运行期 Tag 与 `#[reflect]` 按需零膨胀反射。

- **前置参考**：[01-basic-concepts.md](01-basic-concepts.md)（`std.builtin` 与 Prelude、模块级 `private`）、[02-types-and-conversions.md](02-types-and-conversions.md)（元类型与编译期算术报错）、[04-calls-and-lifecycle.md](04-calls-and-lifecycle.md)（默认构造器合成）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`Attribute`、`AttributeDecl`、`Decorator`、`DecoratorDecl`、`MetaOption`、`QuoteExpr`）
- **配套架构**：属性两阶段内部处理管线与配置项见 [architecture.md](architecture.md)

---

## 1. 纯编译期类型与跨期物化边界

### ct-only-types

**纯编译期类型清单与 `IsComptimeOnly` 传染** `[DONE]`

- **纯编译期类型清单**：
  - `type`、`Code[Kind]`、`CodeKind`、`AttrRetention`、`MetaTarget`、`DecoratorMode`；
  - 编译期反射元信息族：`TypeInfo`、`FieldInfo`、`MethodInfo`、`VariantInfo`、`ParamInfo`、`AttrInfo` 等；
  - **`retention = AttrRetention.Comptime`（默认）的 `AttributeDecl` 自动生成的元数据记录类型**；
  - 未定型编译期数字（`comptime_int`、`comptime_float`）。
- **传染规则**：包含任意纯编译期类型字段或元素类型的复合类型（包括包含 `retention = AttrRetention.Comptime` 属性记录的外层复合类型）自动标记为 `IsComptimeOnly`，仅限编译期使用，**严禁逃逸至运行期变量、运行期函数签名或运行期全局存储**。
- **运行期 Tag 豁免**：`retention = AttrRetention.Runtime` 的 `AttributeDecl` 生成的同名记录类型为**普通只读值类型 `struct`（`IsComptimeOnly = false`）**，不归属纯编译期类型，亦不触发 `IsComptimeOnly` 传染（详见 [`attr-runtime-tag`](#attr-runtime-tag)）。

### ct-materialize

**跨期物化边界** `[DONE]`

- **编译期执行期允许 GC `class`**：在编译期解释执行任意普通 `func` 时，**允许**创建和操作 GC `class` 实例。
- **物化到运行期的静态常量限制**：当 `comptime const` 或 `comptime(expr)` 的求值结果**物化到运行期**（如 `.rodata` 静态表、命令表、路由表或运行期 Tag 常量）时，按**类型与值双重递归规则**判定：
  - **允许物化（递归定义）**：
    1. **基础标量与不可变字符串**：全部运行期基础标量类型与不可变 `string`；
    2. **静态函数值与裸函数指针**：非 Ink `#[abi(...)]` 8 字节裸函数指针（值为非 `comptime` 自由函数 / `static` 方法或无捕获 `lambda[]`），以及值为非 `comptime` 自由函数 / `static` 方法或无捕获 `lambda[]` 的默认 Ink ABI `func(...) -> R`（`env_ptr == null`，零堆分配，物化为 `{sym_addr, null}` 静态符号重定位）；
    3. **静态只读切片**：`slice[T]`，当元素类型 `T` 可物化且底层指向编译期可物化的静态只读数据（递归提升至 `.rodata`）；
    4. **可空类型**：`?T`，当 `T` 可物化（值为 `null` 或合法的可物化 `T` 值）；
    5. **复合值类型**：`array[T, N]`、`tuple[T1, ...]`、`struct`、`enum`、`union`，当其参与物化的全部元素 / 字段 / 当前活跃变体载荷或当前活跃 `union` 字段值均递归满足可物化条件。
  - **禁止物化**：
    - 纯编译期类型（`IsComptimeOnly = true`，见 [`ct-only-types`](#ct-only-types)）；
    - GC 托管 `class` 实例及动态 `interface` 存在类型（其底层持有 GC `class` 引用）；
    - **带捕获的闭包值**（含按值或按引用捕获、需要运行期 `env_ptr` 的匿名闭包或已擦除 `func(...) -> R`）；
    - 可变切片 `mut_slice[T]`、数据裸指针 `ptr[T]` / `const_ptr[T]`（含可空形态 `?ptr[T]` / `?const_ptr[T]`）以及 `Weak[T]` / `GcRoot[T]`（避免运行期篡改只读段或泄漏编译期解释器地址）。

### ct-var-scope

**`comptime var` 作用域与跨期可变性边界** `[DONE]`

- **仅限局部词法块**：`comptime var` 仅允许声明于局部词法块内，并在**单次编译期求值帧内隔离**（不跨模块或跨独立求值共享可变全局状态）；模块顶层、复合类型体与 `extend` 块均禁止 `comptime var`（顶层仅允许 `comptime const`，类型成员仅允许 `static comptime const`，见 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context)）。
- **跨期读写边界**：
  - 满足 [`ct-materialize`](#ct-materialize) 的 `comptime const` 在运行期表达式中读取时直接物化为静态常量；
  - 运行期控制流内**禁止修改**外层作用域的 `comptime var`（`comptime var` 仅可在 `comptime` 块 / `comptime` 循环与分支 / `comptime func` 等编译期求值上下文内读写）。

---

## 2. 编译期特殊原语（Special Forms）

本节定义语法上复用调用形式、但语义上不由普通函数或 `comptime func` 表达的编译器内置特殊原语；符号归属与消歧总表统一见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)。

### ct-typeof

**`typeof(expr)` 编译器特殊原语边界与不求值语义** `[DONE]`

- **特殊原语边界（非普通函数值）**：
  - `typeof` 归属 `std.builtin` 命名空间并经由隐式 Prelude 可见（见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)），但它是**编译器特殊原语（Special Form）而非普通函数或 `comptime func`**；
  - **唯一允许形态**：直接调用 `typeof(expr)`（被遮蔽时允许写作 `std.builtin.typeof(expr)` 消歧），要求且仅接受 **1 个位置实参表达式**（禁止省略实参、多实参、命名实参或参数包展开）；
  - **禁止作为一等值使用**：禁止将 `typeof`（或 `std.builtin.typeof`）不带调用参数列表地赋值、作为实参传递、取地址（`&typeof`）或间接调用。
- **不求值上下文（Unevaluated Operand）**：
  - 实参 `expr` 仅执行静态名称解析与类型检查，**既不在运行期执行（不产生任何副作用），也不触发 `comptime` 求值**；
  - 允许 `expr` 引用运行期局部变量、运行期函数调用或指针解引用等任意合法运行期表达式，不要求 `expr` 为编译期常量。
- **结果类型提取规则**：
  - `typeof(expr)` 在编译期求值为一等 `type` 值（受 [`ct-only-types`](#ct-only-types) 约束）；出现在类型语法位时，通过括号逃生写作 `(typeof(expr))`（对应 BNF `Type ::= '(' Expr ')'`）；
  - 对左值地点（`MutablePlace` / `ConstPlace`，含 `ref` / `const ref` 形参）**去除地点属性，返回其静态值类型 `T`**；
  - 对未定型数字字面量（如 `typeof(1)`、`typeof(3.14)`）按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型返回 `i64` / `f64`；
  - 当 `expr` 静态类型为 `void` 时返回 `void` 类型值（后续使用仍受 [`type-void`](02-types-and-conversions.md#type-void) 约束）；
  - 若 `expr` 无唯一静态类型（如未消歧的重载函数名、未实例化泛型函数名或孤立 `null` 字面量），直接报编译错误。
- **返回类型位的同签名形参可见性**：
  - 在函数 / 方法签名返回类型位的 `(typeof(expr))` 中，同一签名参数列表声明的形参名（含实例方法 `self`）进入不求值作用域，允许用于推导依赖返回类型；
  - 该可见性仅限 `typeof(...)` 的不求值静态类型推导，返回类型位中仍禁止在需要编译期求值的普通表达式内读取运行期形参的值。

```ink
template[T: type, U: type]
func add(a: T, b: U) -> (typeof(a + b)) {    // OK: 返回类型位可引用同签名形参名
    return a + b;
}

func demo(p: ptr[i32]) -> void {
    var x: (typeof(sideEffect())) = 0;       // OK: 不执行 sideEffect()
    var y: (typeof(*p)) = 0;                 // OK: 不解引用运行期指针，仅取静态值类型 i32
    // const f = typeof;                     // Error: 特殊原语不可作为普通函数值使用
    // const fp = &typeof;                   // Error: 禁止对特殊原语取地址
}
```

---

## 3. `comptime` 资源上限与外部 IO 依赖追踪

### ct-limits-io

**防死循环硬上限与外部 IO / 增量缓存边界** `[DONE]`

- **防死循环硬上限**：编译期解释器受最大执行步数与最大调用深度硬上限约束；超限时直接报语义错误，不挂死编译器（配置项见 [`arch-sema-comptime`](architecture.md#arch-sema-comptime)）。
- **外部 IO 与增量缓存边界**：
  - **只读文件 IO**（如 `readFile(path)`）：自动将读取路径登记到所属模块的外部文件依赖表，供增量编译缓存比对文件哈希并触发重编（缓存细节见 [`arch-sema-comptime`](architecture.md#arch-sema-comptime)）；
  - **具外部副作用的 IO**（写文件、网络访问等）：必须由显式编译选项开启（如 `--allow-comptime-io`），且触发此类 IO 的模块默认标记为不可直接复用纯编译缓存。

---

## 4. 同作用域展开顺序、词法卫生与编译期反射

### meta-expand-order

**同作用域展开顺序与循环检测** `[DONE]`

- 单条声明叠放多个 `@decorator` 遵循 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf) 规定的**由内向外（自底向上）**依次展开。
- 同一模块、复合类型或接口作用域内的多条声明采用三步确定性展开模型：
  1. **静态名字预登记**：先扫描作用域内所有静态声明名进入初始符号表；
  2. **按源码序展开动态 / 元编程项**：对 `comptime if / match / for`、`$(Expr);`、动态 `DeclName` 和 `@decorator`，按源码出现顺序求值展开并将产出声明并入当前作用域；
  3. **循环展开检测**：若展开过程反向查询了尚处于展开中的类型完整成员表（例如自指 `typeInfo(Self)`），直接报编译期循环展开错误（环检测引擎机制见 [`arch-sema-session`](architecture.md#arch-sema-session)）。

### meta-decorator-slots

**`@decorator` 声明约束与目标 / 返回槽位映射** `[DONE]`

- `Decorator` 仅由顶层 `DecoratorDecl` 定义且必带函数体，方括号必填 `target`（`MetaTarget`，见 [`attr-meta-enums`](#attr-meta-enums)）；编译器自动向函数体注入同名只读编译期变量 `target` 并禁止 `ParamList` 重名声明。
- 装饰器分为两类：
  - **静态校验型**：返回 `-> void`，省略 `mode`，允许任意多目标组合；
  - **代码变换型**：必须显式指定 `mode = DecoratorMode.Append`（保留原声明并追加）或 `mode = DecoratorMode.Replace`（原地替换），且单个变换装饰器的 `target` 列表**不得混排归属不同展开槽位的目标**。
- 变换装饰器的目标配置、返回 `Code[CodeKind.*]` 槽位与展开作用域必须严格对应：
  1. **顶层声明目标**（`MetaTarget.TopLevelDecl`、`MetaTarget.TopLevelFunc`、`[MetaTarget.Struct, MetaTarget.Class, MetaTarget.Enum]` 等） → `Code[CodeKind.Decl]`，平铺插入 / 替换至当前模块顶层作用域；
  2. **类型 / `extend` 成员目标**（`MetaTarget.TypeMember`、`MetaTarget.MemberFunc`、`MetaTarget.Field` 等） → `Code[CodeKind.TypeMember]`，平铺插入 / 替换至当前复合类型 / `extend` 体内作用域；
  3. **接口成员目标**（`MetaTarget.InterfaceMember`、`MetaTarget.InterfaceFunc` 等） → `Code[CodeKind.InterfaceMember]`，平铺插入 / 替换至当前 `interface` 体内作用域；
  4. **函数体目标**（`MetaTarget.FuncBody`，通用于顶层函数 / 实例方法 / 静态方法 / 局部函数，含 `__init__`） → 仅允许 `mode = DecoratorMode.Replace` 与 `Code[CodeKind.Stmt]`，仅替换原函数体并自动保留外层可见性、模板头、`static` / `self` 及参数 / 返回签名；
  5. **局部声明目标**（`MetaTarget.LocalDecl`） → `Code[CodeKind.Stmt]`，平铺插入 / 替换至当前词法块同级语句列表（不引入嵌套块作用域）。

### meta-quote-hygiene

**`quote` 跨模块默认词法卫生规则** `[DONE]`

`quote` 代码模板与跨模块 `@decorator` 展开统一遵循默认词法卫生：

- **模板内裸符号**：绑定到**模板 / 装饰器定义模块**的作用域；若引用了定义模块的运行期符号，该符号必须为 `public`。
- **`$(...)` 插值符号**：绑定到**被装饰声明 / 展开点所在模块（展开模块）**的作用域。
- **模板内新造辅助符号**：自动执行卫生隔离，归属展开模块私有（Local），不与展开点同名符号意外冲突。
- **动态拼接声明名**：经 `$(...)` 拼接产生的 `DeclName` 显式归属展开模块的可见命名空间。
- **跨模块私有访问权限**：当跨模块装饰器（如 `@ModB.derive[Json]`）贴在 `ModA.User` 声明上时，其展开产物落入 `ModA` 作用域，生成的方法天然拥有 `ModA` 的模块级 `private` 访问权限（见 [`basic-vis-default`](01-basic-concepts.md#basic-vis-default)），无需破坏跨模块封装。

### meta-quote-splice

**`quote` 结构化 AST 插值、列表展平与槽位校验** `[DONE]`

- **原子表达式嵌入**：`$(Expr)` 展开 `Code[CodeKind.Expr]` 时一律按**原子 AST 节点结构化嵌入**，不展平为裸 Token 重解析，避免表达式优先级被外层运算符拆散。
- **逗号列表展平与包展开零歧义区分**：逗号分隔的 AST 列表展开统一复用后缀 `...`（如 `foo($(exprs)..., 99)`、`[$(elems)...]`、`tuple[$(Ts)...]`），按 `Expr` 静态类型确定性区分：
  - 当 `Expr` 为 `Code[CodeKind.Expr]` 的编译期序列（`slice` / `array` / 参数包）时，在 `quote` 构造期直接展平并入父 AST 列表节点（空序列自然省略，不残留孤立逗号）；
  - 当 `Expr` 为单个 `Code[CodeKind.Expr]` 时，替换内部节点并保留外层 `...` 供目标期包展开。
- **自定义分隔符折叠**：二元运算符等自定义分隔符折叠由 `comptime for` 构造，不在 `QuoteToken` 中引入独立分隔符语法。
- **语句槽位限制**：`Code[CodeKind.Stmt]`（`Stmt*`）仅允许在语句列表槽位（`Block` / `${ Stmt* }` / `ComptimeStmtBranch` / `ComptimeMatchStmtArm` 的 `SpliceDecl` 分支体）展开（其中 `ComptimeStmtBranch` 与 `ComptimeMatchStmtArm` 的 `${ Stmt* }` 与 `SpliceDecl` 分支体均显式向当前外层作用域平铺展开，不引入词法块作用域；`ComptimeMatchStmtArm` 的独立 `SpliceDecl` 分支体亦兼容 `Code[CodeKind.Expr]` 作为单条表达式语句），禁止借 `MatchStmtArm` 单条非声明分支、`DeferStmt`（`defer SimpleStmt;`）或 `ForClassicHeader` 绕过语法槽位限制（需展开多条或声明语句时显式包进 `Block`）。
- **无逗号序列与匹配分支槽位**：无逗号序列槽位（`Stmt*` / `TopLevelDecl*` / `TypeMember*` / `InterfaceMember*` / `Match*Arm*`）的 `$(Expr);` 直接接受单个 `Code` 或 `Code` 序列并顺序展平；`Code[CodeKind.MatchExprArm]`（`MatchExprArmList?`）复用逗号分隔语法并允许展开为 0 个分支，展开完成后语义层校验外层 `MatchExpr` 至少保留 1 个分支。

### meta-reflect-comptime

**编译期反射 `typeInfo(T)` 与跨模块可见性** `[DONE]`

- **`typeInfo(T)` 完整元数据**：`typeInfo(T)` 始终返回目标类型的完整结构元数据（包含字段 / 方法的 `isPublic` 标志与附着的元数据属性），以便序列化等元编程工具检查完整布局或按需过滤私有成员。
- **动态成员访问可见性**：动态成员访问 `obj.$(f)` 在静态语义检查时**依然严格遵守模块级 `private` 可见性边界**（见 [`basic-vis-default`](01-basic-concepts.md#basic-vis-default)）。
- **跨模块装饰器访问边界**：跨模块装饰器对被装饰类型私有成员的生成访问权限遵循 [`meta-quote-hygiene`](#meta-quote-hygiene)。

---

## 5. `Attribute` 统一机制与按需运行时反射

### attr-model

**内置属性与自定义属性统一契约** `[DONE]`

编译器内置属性与用户通过 `AttributeDecl` 定义的自定义属性共享统一的语法、解析与求值模型（内部两阶段管线见 [`arch-sema-attr-pipeline`](architecture.md#arch-sema-attr-pipeline)）：

- **13 个编译器内置属性**（归属 `std.builtin` 并导入隐式 Prelude，属于硬保留符号，见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)）：
  - `abi`、`repr`、`packed`、`LinkImport`、`LinkExport`、`override`、`final`、`reflect`、`inline`、`cold`、`deprecated`、`allow`、`init`。
- **统一实参校验与省略括号**：
  - `AttributeDecl` 仅限模块顶层声明（禁止前置 `comptime`，见 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context)），其形参列表禁止使用 `ref` 修饰符与 C ABI 裸 `'...'` 变参；
  - 统一执行路径解析、`target` 掩码检查、`repeatable` 重复性检查、位置 / 命名实参绑定与默认值补全，并将全部实参在编译期求值；
  - 当所有形参均有默认值或无参时，挂载点统一允许省略空括号写作 `#[Name]`；
  - 仅内置 `#[allow(...)]` 等 Lint 属性采用专用 Lint 名称解析，不污染全局命名空间。
- **求值时机**：声明上的属性求值必须**早于 `@decorator` 执行**，保证装饰器运行时已可查询目标及其字段上求值完毕的属性元数据。
- **命名保留**：禁止用户顶层 `AttributeDecl` 使用与上述 13 个编译器内置属性相同的非限定名称，防止劫持内建属性语义。

### attr-meta-enums

**`AttributeDecl` / `DecoratorDecl` 元选项内置枚举** `[DONE]`

以下三个内置枚举的模块归属与消歧路径统一见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)，在 `MetaOption` 中统一采用全限定 `Enum.Variant` 写法：

- **`target = MetaTarget.<Variant>` 或 `[MetaTarget.<V1>, ...]`**：
  - `AttributeDecl` 与 `DecoratorDecl` 共用统一的 `MetaTarget` 内置枚举（成员采用 `UpperCamelCase`，完整成员清单见 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)）；
  - 语义层按声明种类校验允许的目标子集（例如 `MetaTarget.Import` / `MetaTarget.EnumCase` / `MetaTarget.FuncType` / `MetaTarget.Lambda` 仅限 `attribute`，`MetaTarget.FuncBody` 仅限 `decorator`）。
- **`mode = DecoratorMode.Append | DecoratorMode.Replace`**：
  - `DecoratorDecl` 的变换模式内置枚举（`Append` 保留原声明并追加，`Replace` 原地替换；静态校验型 `-> void` 装饰器省略 `mode`）。
- **`retention = AttrRetention.Comptime | AttrRetention.Runtime`**：
  - `AttributeDecl` 的保留期内置枚举（默认 `AttrRetention.Comptime`，避开关键字 `comptime` 并复用 `MetaOption ::= IDENTIFIER '=' Expr`）。

### attr-runtime-tag

**`retention = AttrRetention.Runtime` 运行期 Tag 值类型** `[DONE]`

- **`retention = AttrRetention.Comptime`（默认）**：
  - 生成的元数据记录类型为纯编译期类型（`IsComptimeOnly = true`，受 [`ct-only-types`](#ct-only-types) 传染规则约束）；
  - 允许 `type` / `Code[Kind]` 等编译期专属形参，绝不进入运行期二进制。
- **`retention = AttrRetention.Runtime`**：
  - 作为通用的**运行期 Tag 只读值类型**；
  - 在声明点（泛型属性则在实例化点；模板类型参数本身不占运行期字段）强制要求所有形参类型为 [`ct-materialize`](#ct-materialize) 允许物化的类型（含基础标量、`string`、静态只读 `slice[T]`、`?T`、纯可物化 `array`/`tuple`/`struct`/`enum`/`union` 及函数类型；禁止 `IsComptimeOnly` 类型、GC `class`、动态 `interface`、`mut_slice`、数据裸指针、`Weak` 与 `GcRoot`；若含 `union` 则要求其全部字段类型可物化；若含函数类型，挂载点求值时进一步要求实参为无捕获静态函数值）；
  - 其生成的同名记录类型为**普通只读值类型 `struct`（`IsComptimeOnly = false`，所有字段自动为 `const`）**，不触发纯编译期传染；
  - 自动复用 [`init-default-synth`](04-calls-and-lifecycle.md#init-default-synth) 默认成员构造器，允许用户代码在运行期按可见性手动构造、拷贝、作为参数 / 返回值或外层结构体 / 容器字段传递，以及配合 `??` 提供默认 Tag；
  - 挂载点求值后的常量值可直接物化为 `.rodata` 静态常量。

### reflect-runtime

**`#[reflect]` 按需零膨胀运行期反射** `[DONE]`

`retention = AttrRetention.Runtime` Tag 与编译器内置 `#[reflect]` 属性**彻底解耦**：

- **无 `#[reflect]` 亦可收集 Tag**：挂载在声明上的 `retention = AttrRetention.Runtime` Tag 不依赖 `#[reflect]` 即可被 `@decorator` 或 `comptime` 代码收集并物化至任意用户自定义运行期静态表（如命令表、路由表、校验规则表等）。
- **默认零运行期体积开销**：未标注 `#[reflect]` 且未被用户物化引用的普通类型，以及默认 `retention = AttrRetention.Comptime` 的属性，均**零运行期体积开销**。
- **`#[reflect]` 显式开启完整运行期反射**：
  - 标注 `#[reflect]` 的类型在只读数据区自动生成静态常量 `RuntimeTypeInfo`（类型归属与性质见 [`type-builtin-runtime`](02-types-and-conversions.md#type-builtin-runtime)，包含类型名、布局、字段 / 方法表、读写 / 调用 thunk 以及挂接的 `retention = AttrRetention.Runtime` 属性 Tag 常量表；生成阶段归属见 [`arch-sema-hir-hooks`](architecture.md#arch-sema-hir-hooks)）；
  - `class` 的 vtable 头部预留指向自身 `RuntimeTypeInfo` 的指针槽，以支持多态对象的运行期动态反射与 Tag 查询。
