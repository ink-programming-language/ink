# 08. `comptime` 求值、反射、`quote`、`@decorator` 与统一 `Attribute` `[DONE]`

本册定义编译期专属类型与跨期物化边界、编译期特殊原语（`typeof`）、`comptime for` 编译期循环展开与步进顺序、`comptime` 执行资源限制与外部 IO 契约、同作用域元编程展开序与环检测、编译期反射 `typeInfo(T)`、内置与自定义 `Attribute` 统一语义模型，以及运行期 Tag 与 `#[reflect]` 按需零膨胀反射。

- **前置参考**：[01-basic-concepts.md](01-basic-concepts.md)（`std.builtin` 与 Prelude、模块级 `private`）、[02-types-and-conversions.md](02-types-and-conversions.md)（元类型与编译期算术报错）、[04-calls-and-lifecycle.md](04-calls-and-lifecycle.md)（默认构造器合成与 `__deinit__`）、[05-expressions-and-flow.md](05-expressions-and-flow.md)（循环迭代与分支结果类型）、[07-generics.md](07-generics.md)（两阶段模板检查边界）
- **相关语法**：[Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf)（`ComptimeIfExpr`、`ComptimeIfStmt`、`ComptimeBaseIf`、`ComptimeTopLevelIf`、`ComptimeMemberIf`、`ComptimeInterfaceIf`、`ComptimeForStmt`、`ForHeader`、`ForInHeader`、`LabeledStmt`、`ComptimeTopLevelFor`、`ComptimeMemberFor`、`ComptimeInterfaceFor`、`ComptimeBreakStmt`、`ComptimeContinueStmt`、`Attribute`、`AttributeDecl`、`Decorator`、`DecoratorDecl`、`MetaOption`、`QuoteExpr`、`DynamicIdent`、`SpliceExpr`）
- **配套架构**：属性两阶段内部处理管线与配置项见 [architecture.md](architecture.md)

---

## 1. 纯编译期类型与跨期物化边界

### ct-only-types

**纯编译期类型清单与 `IsComptimeOnly` 传染** `[DONE]`

- **纯编译期类型清单**：
  - `type`、`Code[Kind]`、`CodeKind`、`AttrRetention`、`MetaTarget`、`DecoratorMode`、`TypeKind`；
  - 编译期反射元信息族：`TypeInfo`、`FieldInfo`、`MethodInfo`、`VariantInfo`、`DiscriminantValue`、`ParamInfo`、`AttrInfo` 等；
  - **`retention = AttrRetention.Comptime`（默认）的 `AttributeDecl` 自动生成的元数据记录类型**；
  - 未定型编译期数字（编译器内部不可拼写类型 `comptime_int`、`comptime_float`，不进入 Prelude 命名空间）。
- **传染规则与编译期上下文边界**：
  - 包含任意纯编译期类型字段或元素类型的复合类型（包括包含 `retention = AttrRetention.Comptime` 属性记录的外层复合类型）自动标记为 `IsComptimeOnly`，仅限编译期使用，**禁止逃逸至运行期变量、运行期函数签名或运行期全局存储**；
  - **非 `comptime` 泛型函数代入 `IsComptimeOnly` 实参自动降格**：若普通非 `comptime` 泛型函数 / 方法（如 `std.core` 的 `slice[T].len()`、`slice[T].__iter__()`、`ArrayIter[T].__next__()`）在其泛型定义签名中未直接出现纯编译期类型，但在实例化时传入了 `IsComptimeOnly` 模板实参（如 `T = FieldInfo`、`T = type`），则该单态化实例**自动降格为仅限编译期调用**（不生成运行期代码与链接符号，仅允许在 `comptime` 求值上下文内调用）；
  - **编译期求值帧内的局部声明**：在 `comptime func` / `decorator` 函数体与 `comptime { ... }` 块内部，普通 `var` / `const` 局部变量与普通 `for` / `while` 循环均运行于编译期解释器，允许合法持有 `IsComptimeOnly` 类型；在模块顶层或普通运行期函数体内（含运行期函数体中 `comptime if` / `comptime for` 的分支体与循环体，其展开产物属于运行期代码），声明持有 `IsComptimeOnly` 类型的绑定必须显式标记 `comptime const`（模块顶层）或 `comptime const` / `comptime var`（局部块内；`comptime for` 路径 A 与经典循环头声明的变量隐式为 `comptime const` / `comptime var`）。
- **运行期 Tag 豁免**：`retention = AttrRetention.Runtime` 的 `AttributeDecl` 生成的同名记录类型为**普通只读值类型 `struct`（`IsComptimeOnly = false`）**，不归属纯编译期类型，亦不触发 `IsComptimeOnly` 传染（详见 [`attr-runtime-tag`](#attr-runtime-tag)）。

### ct-materialize

**跨期物化边界与 `comptime` 确定性求值约束** `[DONE]`

- **编译期确定性求值约束（非语言级内存安全机制，仅保障编译期跨平台确定性与可复现性）**：
  - 在编译期求值上下文（`comptime func`、`decorator`、`comptime { ... }`、`comptime(expr)`、`comptime const` 及运行期全局静态初始化器）中，**禁止执行** `byteOffset`、`alignUp`、`fromAddr`、`constCast`、`ptrCast`、`ptrAddr`、`ptrData`、对静态符号地址 `&StaticGlobal` 解引用、读取或借用无标签 `union` 非活跃字段（见 [`mem-union-pod`](03-memory-and-ownership.md#mem-union-pod)）、经由 `ConstPlace`（`const` 绑定或 `&const` 引用）写入 [`#[mutable]`](03-memory-and-ownership.md#place-const-value) 字段、调用 `#[linkImport]` 外部函数以及读写 `#[linkImport]` 全局变量（编译期求值器遇上述操作直接报编译错误）；
  - **静态符号取址**：在 `comptime const` 与运行期全局变量 / 静态字段初始化器中，允许通过 `&StaticGlobal`（含静态字段与定长数组元素子偏移）获取静态符号地址用于生成重定位项，**不得**在编译期解引用、执行 `byteOffset` / `alignUp` / `ptrCast` / `constCast` / `ptrData` 或取整型地址 `addr()` / `ptrAddr(...)`；
  - **编译期解释器内存与受控指针操作**：在编译期解释执行中，允许创建、移动、操作并确定性析构 RAII `struct` / `class` / `string` 实例，允许配对使用 `new` / `new[ptr]` / `delete`、`(*ptr).__deinit__()` 与 `std.builtin.allocBuffer` / `freeBuffer`（分配于编译期解释器堆 `ComptimeHeap`，允许包含 `IsComptimeOnly` 类型），并允许对同帧 `ComptimeLocal` 局部指针（`&localVar`）及 `ComptimeHeap` / `allocBuffer` 在界槽位指针执行类型化步进 `ptr.add(i)` 与安全解引用（解释器逐槽位追踪初始化态与边界，越界、悬垂、读未初始化槽或重复析构直接报编译错误；跨期物化仍受下方严格限制）。
- 当 `comptime const`、`comptime(expr)` 或运行期全局变量 / 类型静态字段初始化器（见 [`basic-global-init`](01-basic-concepts.md#basic-global-init)）的求值结果**物化到运行期**（如 `.data` / `.bss` / `.rodata` 静态初值、命令表、路由表或运行期 Tag 常量）时，先检查类型约束，再递归检查各组成值。
  - **以下类型禁止物化，即使值为 `null` 也不例外**。
    - 纯编译期类型（`IsComptimeOnly = true`，见 [`ct-only-types`](#ct-only-types)，如 `?type = null`、`?Code[Kind] = null`、`?FieldInfo = null` 均无运行期表示，禁止物化）；
    - 引用类型 `&T` / `&const T`（含 `&Interface` / `&const Interface`）、`mut_slice[T]` 以及递归包含它们的复合 / 可空类型（无法作为静态数据段只读/静态初值物化；静态只读 `slice[T]` 及其复合 / 可空形态允许在 `.rodata` 纯编译期常量中物化，见下表第 3 条）；
    - 对 `comptime const`（物化至 `.rodata` 只读静态常量）：额外禁止直接或递归包含 [`#[mutable]`](03-memory-and-ownership.md#place-const-value) 字段的类型（`HasInteriorMut == true`；模块顶层运行期 `const` / `static const` 全局变量则允许静态初始化此类类型并强制落入可写 `.data` 段，见 [`basic-global-init`](01-basic-concepts.md#basic-global-init)）。
  - **允许物化（按具体值的实际状态递归定义）**：
    1. **基础标量与编译期静态字符串**：全部运行期基础标量类型，以及 `string`（带静态只读标志与末尾 `'\0'` 哨兵直接物化至 `.rodata`，运行期 `__deinit__` 跳过释放，见 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound) 与 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)）；
    2. **静态符号重定位值（函数值、反射句柄与纯静态全局地址）**：
       - **静态函数值与裸函数指针**：非 Ink `#[abi(...)]` 单槽裸函数指针（布局遵循目标 C ABI，见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)，值为非 `comptime` 的自由函数 / `static` 方法 / 局部函数或无捕获 `lambda`），以及值为非 `comptime` 的自由函数 / `static` 方法 / 局部函数或无捕获 `lambda` 的默认 Ink ABI `func(...) -> R`（`env_ptr == null`，零堆分配，物化为 `{sym_addr, null}` 静态符号重定位）；
       - **运行期反射句柄 `RuntimeTypeInfo`**：由 [`reflect-runtime`](#reflect-runtime) 原语 `runtimeTypeInfo(T)` 产出的不可变 `.rodata` 句柄（可直接物化、按规范类型身份判定 `==` / `!=` 与存入静态表）；
       - **纯静态全局数据地址（经 `&Global` 取址，含向上转型至 `*Interface` / `*const Interface`）**：
         - **只读静态符号（仅允许物化为只读 `*const T` / `*const Interface`）**：指向模块顶层运行期 `const`、复合类型 `static const` 或 `#[linkImport] const` 全局常量的地址（常规落入 `.rodata`；含 [`#[mutable]`](03-memory-and-ownership.md#place-const-value) 字段的 `HasInteriorMut` 类型按 [`basic-global-init`](01-basic-concepts.md#basic-global-init) 落入可写 `.data`；含合法静态字段与定长数组元素静态子偏移，目标类型须满足 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound) 的指针目标约束与 [`layout-packed`](09-layout-and-ffi.md#layout-packed) 非 packed 约束）；
         - **`.data` / `.bss` 可写静态符号（允许物化为 `*T` / `*Interface` 或只读退化后的 `*const T` / `*const Interface`）**：指向模块顶层运行期 `var`、复合类型 `static var` 或 `#[linkImport] var` 全局变量的地址（含合法静态字段与定长数组元素静态子偏移，受同样的指针目标约束与非 `#[packed]` 约束）；
         - **编译期操作边界**：编译期求值器以带出处标签的符号指针表示上述静态地址（见 [`arch-sema-comptime`](architecture.md#arch-sema-comptime)），仅允许传递、存入复合常量与跨期物化为符号重定位记录（零运行期初始化代码）；**禁止**在编译期解引用静态符号指针、执行 `byteOffset` / `ptrCast` / `constCast` / `addr()` / `ptrAddr(...)` / `ptrData(...)` / `alignUp(...)` 或对不同基址符号执行有序比较 `<` / `<=` / `>` / `>=`（不同本地定义静态符号允许按符号身份判定 `==` / `!=`，跨不同 `#[linkImport]` 符号的相等比较在编译期禁止）；
    3. **静态只读切片**：`slice[T]`，当元素类型 `T` 非纯编译期类型且底层指向编译期可物化的静态只读数据（各元素递归满足本规则并提升至 `.rodata`；运行期读取该 `comptime const` 时产出指向 `.rodata` 的静态寿命 `slice[T]` 视图）；
    4. **可空类型 `?T`** 通过类型检查后，按实际值判断。
       - **外层值为 `null` 时**：直接允许物化，仅生成该类型的静态空表示（如 `?*T`、`?*const T`、`?*Interface`、`?*const Interface`、`?RuntimeTypeInfo`、`?#[abi(...)] func(...)`、`?func(...) -> R` 与多层 `??T` 按 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi) 发射对应空表示），**不要求内层类型 `T` 的非空值可物化**；
       - **外层值非空时**：递归要求解包后的内层 `T` 值满足本规则（因此多层可空如 `??*Node` 按层递归——外层为 `null` 或外层非空而内层为 `null` 均合法，仅当最终包含不可物化的编译期堆/局部指针时报错）；
    5. **复合值类型** `array[T, N]`、`tuple[T1, ...]`、`struct`、`class`、`enum`、`union` 通过类型检查后，参与物化的全部元素、字段（`class` 自动发射指向其 `.rodata` 静态虚表的 `vptr` 重定位）或构造期直接写入的活跃 `union` 字段值（`comptime` 活跃字段追踪与未覆盖字节补零规则见 [`mem-union-pod`](03-memory-and-ownership.md#mem-union-pod)）都须递归满足可物化条件（例如全 `null` 的 `array[?*Node, 4]`、含 `?*Node = null` / `?*FILE = null` 字段的 `struct` 或 `class` 均可物化；若 `struct` / `class` 不可隐式拷贝，则不可作为 `comptime const` 在运行期多处按值拷贝读取）。
  - **禁止物化（非空值 / 实态值）**：
    - 指向编译期 `new` 堆分配对象的非空指针（`*T`、`*const T`、`*Interface`、`*const Interface` 及其非空可空形态，因编译期解释器堆分配不可跨期转移至运行期堆；可空形态 `?*T = null` / `?*Interface = null` 按上文第 4 条仅生成空表示）；
    - **带捕获的闭包值**（含按值、移动或引用捕获、需要运行期堆环境 `env_ptr != null` 的匿名闭包或已擦除 `func(...) -> R`）；
    - 除上文第 2 条允许的纯静态全局符号地址外，其余非空数据裸指针值（指向编译期解释器局部 `var` / `const` / `comptime var` / 临时对象的指针、未具独立运行期全局符号的纯 `comptime const` 取址，含对应非空 `?*T` / `?*const T`）。

### ct-var-scope

**`comptime var` 作用域与跨期可变性边界** `[DONE]`

- **仅限局部词法块**：`comptime var` 仅允许声明于局部词法块内，并在**单次编译期求值帧内隔离**（不跨模块或跨独立求值共享可变全局状态）；模块顶层、复合类型体与 `extend` 块均禁止 `comptime var`（顶层仅允许 `comptime const`，类型成员仅允许 `static comptime const`，见 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context)）。
- **跨期读写边界**：
  - 满足 [`ct-materialize`](#ct-materialize) 的 `comptime const` 在运行期表达式中读取时直接物化为静态常量；
  - 普通（非 `comptime`）执行期控制流（普通 `if` / `for` / `while` / `do-while`）、`defer`、`LocalFuncDecl` 与 `LambdaExpr`（**无论外层为普通 `func`、`comptime func` 还是 `comptime { ... }`**）内均**禁止修改**外层作用域的展开期 `comptime var`（即使在内层再包裹 `comptime { ... }` 亦然；外层 `comptime var` 仅可在同一展开流及其嵌套的 `comptime if` / `comptime for` 等直接展开期上下文内修改，且修改语句的右值须为展开期可求值表达式；在 `comptime func` / `comptime { ... }` 解释执行帧内需随普通控制流修改的局部状态应声明为普通 `var`）。

---

## 2. 编译期特殊原语（Special Forms）

本节定义语法上复用调用形式、但语义上不由普通函数或 `comptime func` 表达的编译器内置特殊原语；符号归属与消歧总表统一见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)。

### ct-typeof

**`typeof(expr)` 编译器特殊原语边界与不求值语义** `[DONE]`

- **特殊原语边界（非普通函数值）**：
  - `typeof` 为**编译器特殊原语（Special Form）**，不是普通函数或 `comptime func`（符号归属与消歧见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)）；
  - **唯一允许形态**：直接调用 `typeof(expr)`（被遮蔽时允许写作 `std.builtin.typeof(expr)` 消歧），要求且仅接受 **1 个位置实参表达式**（禁止省略实参、多实参、命名实参或参数包展开）；
  - **禁止作为一等值使用**：禁止将 `typeof`（或 `std.builtin.typeof`）不带调用参数列表地赋值、作为实参传递、取地址（`&typeof`）或间接调用。
- **分层不求值上下文（值位不求值，类型 / 结构决定性编译期子项按需编译期求值）**：
  - **不求值的值位（Unevaluated Value Positions）**：`typeof(expr)` 的顶层值表达式、`comptime if` **命中分支的分支体**、函数调用与运算符操作数、`forward(x)` / `forward(args)...`、指针解引用 `*p`、数组元素值以及直接处于值操作数位的 `comptime(e)`，仅执行静态名称解析与类型检查——**既不在运行期执行（不产生任何运行期副作用，亦不消费 `OwnedRvalue` `forward` 形参或标记其为已移出），也不触发值级 `comptime` 求值**（即使位于 `comptime func` 或 `comptime { ... }` 内，也不产生编译期副作用、不触发除零 / 越界 / 编译期 IO 等求值期错误）；允许引用运行期局部变量、运行期函数调用或 `*p` 等任意合法运行期表达式，不要求为编译期常量；
  - **必须编译期求值的类型 / 结构决定性子位置**：为确定 `expr` 静态类型或完成其 AST 展开所必需的编译期子表达式，仍按对应语义规则在编译期求值与展开（若依赖当前外层模板参数，则按 [`gen-two-phase`](07-generics.md#gen-two-phase) 在模板定义点保持为依赖类型，推迟至实例化点代入具体实参后求值选型并提取类型）：
    1. **`ComptimeIfExpr` 的条件表达式 `cond`**：先在编译期求值 `cond` 选出命中分支；未命中分支跳过名称解析与类型检查，命中分支体回到“不求值的值位”提取静态类型；
    2. **其他定型与展开子项**：内嵌类型槽位 `ParenType`（`(chooseType())`）、泛型实参 `GenericArg`（含值泛型实参、默认模板实参与候选 `where` 约束）、重复数组长度 `[v; N]` 的 `N`、参数包下标 `args...[i]` / `Ts...[i]` 的索引 `i`、动态符号名 `$#(name)` 与动态成员访问 `obj.$#(name)` 的符号名表达式 `name` 以及表达式位代码拼接 `$(codeExpr)`；
  - **编译期状态纯净性边界**：当 `typeof(expr)` 出现于含局部 `comptime var` 的编译期求值帧内时，上述类型 / 结构决定性子表达式的编译期求值**禁止修改**外层 `comptime var`（与 [`ct-var-scope`](#ct-var-scope) 衔接，确保仅查询静态类型不改变外层编译期状态）。
- **结果类型提取规则**：
  - `typeof(expr)` 在编译期求值为一等 `type` 值（受 [`ct-only-types`](#ct-only-types) 约束）；出现在类型语法位时，通过括号逃生写作 `(typeof(expr))`（对应 BNF `Type ::= '(' Expr ')'`）；
  - 对左值地点（`MutablePlace` / `ConstPlace`，含 `&T` / `&const T` 引用绑定、字段与形参）**去除地点与引用外壳，返回其静态值类型 `T`**；
  - 对未定型数字表达式（如 `typeof(1)`、`typeof(1 + 2)`、`typeof(3.14)`）按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型返回 `i64` / `f64`（纯 `comptime_int` 精确值超出 `i64` 范围时仍报编译期范围溢出错误）；
  - 当 `expr` 静态类型为 `void` 时返回 `void` 类型值（后续使用仍受 [`type-void`](02-types-and-conversions.md#type-void) 约束）；
  - 若 `expr` 无唯一静态类型（如未消歧的重载函数名、未实例化泛型函数名或孤立 `null` 字面量），直接报编译错误。
- **返回类型位的同签名形参可见性**：
  - 在普通函数 / 复合类型方法签名返回类型位的 `(typeof(expr))` 中，同一签名参数列表声明的形参名（含实例方法 `self`）进入不求值作用域，允许在**不求值的值位**（及内层 `typeof(param)` 查询其静态类型）中用于推导依赖返回类型；封闭式运行期 `interface` 的方法签名禁止引用独立 `Self` 或接收者相关类型（含返回类型位的 `(typeof(self))`，见 [`iface-class-ref-self`](06-oop-and-interfaces.md#iface-class-ref-self)）；
  - 禁止在返回类型位中的上述“类型 / 结构决定性编译期子表达式”或普通需要编译期求值的表达式内读取同签名形参的值（无论该函数为普通 `func` 还是 `comptime func`，单次调用实参值在签名检查与展开期均未知）。

```ink
template[T: type, U: type]
func add(a: T, b: U) -> (typeof(a + b)) {    // OK: 返回类型位可引用同签名形参名
    return a + b;
}

template[T: type, U: type]
func pickSameOrFirst(a: T, b: U) -> (typeof(comptime if (typeof(a) == i32) a else b)) { // OK: 条件仅查静态类型，命中分支不求值
    comptime if (typeof(a) == i32) { return a; } else { return b; }
}

// func badRet(x: i32) -> (typeof(comptime if (x > 0) x else 0)) { return x; } // Error: 编译期分支条件禁止读取函数形参值（普通 func 与 comptime func 均同）

comptime const UseInt: bool = true;

func demo(p: *i32) -> void {
    var x: (typeof(sideEffect())) = 0;                                        // OK: 值位不执行 sideEffect()
    var y: (typeof(*p)) = 0;                                                  // OK: 不解引用运行期指针，仅取静态值类型 i32
    var z: (typeof(comptime if (UseInt) sideEffect() else missing())) = 0;    // OK: 求值 UseInt 选中 then 分支，跳过 missing() 且不执行 sideEffect()
    var w: (typeof([sideEffect(); 2 + 3])) = [0; 5];                          // OK: 求值数组长度 2 + 3 (= 5)，不执行 sideEffect()
    var c: (typeof(comptime(readFile("a.txt")))) = "";                        // OK: 值位 comptime(...) 不求值，不触发编译期 IO
    // const f = typeof;                                                      // Error: 特殊原语不可作为普通函数值使用
    // const fp = &typeof;                                                    // Error: 禁止对特殊原语取地址
    _ = (x, y, z, w, c);
}
```

---

## 3. 编译期控制流

### ct-for

**`comptime for` 编译期循环展开、步进顺序与控制流边界** `[DONE]`

本规则统一适用于全部 4 种语法形态：语句位 `ComptimeForStmt`（含经 `LabeledStmt` 带标签形式）、顶层声明位 `ComptimeTopLevelFor`、类型 / `extend` 成员位 `ComptimeMemberFor` 与接口成员位 `ComptimeInterfaceFor`（3 种声明位均支持可选前置循环标签 `label: comptime for (...) ${ ... }` 及展开体内的显式展开期 `comptime break` / `comptime continue`）。循环头初始化、条件判定、迭代推进、编译期展开体求值与步进语句求值共同受 [`ct-limits-io`](#ct-limits-io) 步数上限约束。

- **`ForInHeader`（`comptime for (binding in source)`）按迭代源静态分流与展开顺序**：
  `comptime for` 表达“循环迭代结构与展开本身在编译期完成”，不强制被遍历元素一律为展开期常量；当循环绑定带有显式类型标注（外置 `BindingTarget : ElemE`，且不带 `&` / `&const` 修饰、亦非引用类型 `&T` / `&const T`）时，对直接写出的有下界 `RangeExpr` 与数组列表 / 重复字面量源遵循与运行期 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in) 相同的受限期望元素类型下推规则（如 `comptime for (i: i32 in 0..4)` 将 `0..4` 定型为 `Range[i32]`）。语义层按 `source` 在当前展开阶段的性质确定性分流为两条路径：
  - **路径 A：编译期常值源（全 4 种语法形态通用）**
    - **适用源**：**类型参数包 `Ts`**（`template[Ts: type...]`）、**模板值参数包 `Ns`**（`template[Ns: T...]`），以及在当前编译期展开上下文中可静态求值的表达式——包括编译期常量 / 当前展开帧 `comptime var` 持有的**异构 `tuple`**、**定长 `array[T, N]`**、**编译期 `slice[T]`**（如 `typeInfo(T).fields`）以及满足 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in) 结构化按值迭代协议（`__iter__` / `__next__`）的编译期值（如 `0..N`）；
    - **绑定修饰符限制**：路径 A **仅允许**省略修饰符、`const` 或 `var`（均固化为当轮编译期值快照），**禁止**使用 `&` / `&const` 别名修饰或引用类型标注 `&T` / `&const T`（声明级 `comptime for` 与路径 A 均由语义层禁止 `&` / `&const` 与引用类型标注）；
    - **展开顺序**：
      1. **求值迭代源（1 次）**：在编译期对 `source` 求值 1 次（类型 / 模板值参数包直接按包元素序列迭代；其余可迭代对象在编译期调用 1 次 `__iter__()` 取得迭代器状态）；
      2. **逐轮取项与快照绑定**：每轮展开前推进并取得下一元素（调用迭代器 `__next__()`，返回 `null` 时立即结束展开），将当前元素固化为当轮展开作用域内的编译期绑定（省略修饰符或写 `const` 时为只读 `comptime const`；显式写 `var` 时为当轮隔离的局部 `comptime var`，仅允许在当轮直接展开期上下文内局部修改，不影响其他展开轮次，亦禁止在普通 `if` / 循环等执行期控制流内修改，见 [`ct-var-scope`](#ct-var-scope)）；
      3. **展开当轮体并继续下一项**：按下方展开与控制流规则检查并展开当轮循环体（0 轮时跳过循环体语义检查）；当轮正常完成或触发展开期 `comptime continue` 后回到第 2 步取下一元素，触发展开期 `comptime break` 时立即终止后续取项与展开。
  - **路径 B：结构已知的按位置展开源（仅限语句位 `ComptimeForStmt` / 带标签 `comptime for`）**
    - **适用源**：展开期**长度与各元素静态类型确定已知、但元素值非展开期常量**的源——包括**函数 / 方法 / Lambda 的值形参包 `args`**（不论按值 `Ts...`、`&Ts...`、`&const Ts...` 还是模板 `forward args: Ts...`，亦不论所在函数为普通 `func` 还是 `comptime func`）、**闭包参数包捕获 `xs`**（`[args...]` / `[xs = move(args)...]` / `[xs = forward(args)...]` / `[&xs = args...]` / `[&const xs = args...]`，见 [`closure-capture-value`](04-calls-and-lifecycle.md#closure-capture-value) 与 [`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref)）以及**非展开期常量的异构 `tuple` 与定长 `array[T, N]` 表达式**；其余非展开期常量源（如非展开期常量的 `slice[T]` / `mut_slice[T]` 或自定义可迭代容器，含 `comptime func` 形参与解释帧局部绑定，展开期长度未知）一律直接报编译错误（遍历此类动态长度序列应使用普通 `for-in`）；
    - **位置限制**：仅允许出现于函数 / 方法 / Lambda 体内的语句位 `ComptimeForStmt`（含经 `LabeledStmt` 带标签形式），禁止用于顶层 / 成员 / 接口声明位，亦禁止在函数内的 `comptime { ... }` 块中遍历外层函数形参包或非展开期局部对象（无论外层函数为普通 `func` 还是 `comptime func`）；
    - **展开顺序与绑定语义**：
      1. **源准备、合法性前置校验与长度确定**：
         - 对**值形参包 `args`**：不执行整体求值或整体拷贝，直接按编译期包长 `N = packLen(args)` 展开 `0 .. N - 1` 轮，第 `i` 轮元素源对应形参包下标 `args...[i]`（见 [`gen-packs-and-value-params`](07-generics.md#gen-packs-and-value-params)）；使用 `&x` 或显式可变引用类型 `x: &T` 时在循环头前置要求 `args` 的全部元素均为可写地点（按值 `Ts...`、`&Ts...`，或全部元素均实例化为 `MutRef` 的 `forward args: Ts...`；禁止对 `&const Ts...` 或含 `ConstRef` / `OwnedRvalue` 元素的 `forward` 形参包使用可变引用别名，对 `&const Ts...` 即使 `N == 0` 仍报错；需对 `forward` 形参包按项保类转发时，配合经典计数循环 `comptime for (var i: usize = 0; i < packLen(args); i += 1)` 与 `forward(args...[i])`）；
         - 对**非展开期常量的异构 `tuple` / 定长 `array[T, N]`**：在整组展开轮次之前前置校验引用别名合法性（使用 `&x` / `x: &T` 要求 `source` 为非 `#[packed]` 的 `MutablePlace`；使用 `&const x` / `x: &const T` 要求 `source` 非 `#[packed]`，即使 `N == 0` 仍报错），随后对 `source` 求值 1 次（即使 `N == 0` 仍求值 1 次以保留副作用，再跳过循环体语义检查；非 `#[packed]` 左值 `source` 保留其原存储槽与地点分类，`Rvalue` 按值物化为跨越整组展开轮次的匿名临时槽位 `__src`，`#[packed]` 成员仅允许按值拷贝绑定并按未对齐加载读取），再按编译期长度 `N` 展开 `0 .. N - 1` 轮，第 `i` 轮元素源为 `__src[i]`；
      2. **当轮按位置绑定（按值拷贝与显式引用别名严格分离，每轮按对应元素静态类型独立特化）**：
         - **不带 `&` / `&const` 修饰且非引用类型的不可变绑定（`x` / `const x` / `(a, b)` / `const (a, b)`）**：**一律按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 按值拷贝**初始化为当轮独立的局部只读 `const` 绑定（`ConstPlace`，拥有独立栈槽，允许标注 `: Type` 触发 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 隐式转换，允许源为 `#[packed]` 成员，亦支持 `TupleBinding` 元组解构）；后续修改原 `a[i]` / `t[i]` / `args...[i]` 不影响 `x`；
         - **显式 `var` 绑定（`var x` / `var (a, b)`）**：按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) **按值拷贝**初始化为当轮独立的局部可变变量（`MutablePlace`，禁止标注引用类型 `&T` / `&const T`）——修改 `var x` 仅作用于当轮局部变量，**不回写**原 `args...[i]` 或原 `tuple` / `array`；
         - **显式只读引用别名（`&const x` 或通过 `ForInHeader` 标注 `x: &const T` / `const x: &const T`）**：仅允许单绑定名 `BindingName`（禁止元组解构与 `var`）；要求元素源非 `#[packed]`（见 [`layout-packed`](09-layout-and-ffi.md#layout-packed)），且若显式标注 `: &const T` 则要求底层类型精确匹配或合法向上绑定（`ElemTy == T`，或 `&const Base` / `&const Interface`）；`x` 作为**零拷贝只读引用别名（`ConstPlace`）**直接指代当轮元素源（`args...[i]`、`__src[i]`），与 `&const T` 局部引用 / 形参一致（对非 `#[packed]` 的运行期成员允许取 `&x`）；
         - **显式可变引用别名（`&x` 或通过 `ForInHeader` 标注 `x: &T` / `const x: &T`）**：仅允许单绑定名 `BindingName`（禁止元组解构与 `var`）；遵循 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref) 严格类型不变规则——要求元素源为非 `#[packed]` 的 **`MutablePlace`**（禁止绑定 `ConstPlace`、`Rvalue` 或 `&const Ts...`），且若显式标注 `: &T` 则要求底层类型精确匹配或合法向上绑定（`ElemTy == T`，或 `&Base` / `&Interface`）；`x` 作为**零拷贝可变引用别名（`MutablePlace`）**直接指代当轮元素源，对 `x` 的赋值与 `&self` 方法调用**直接回写**原 `args...[i]` 或原 `tuple` / `array` 元素（对非 `#[packed]` 的运行期成员允许取 `&x`）；
         - **非展开期常量边界与 `comptime func` 一致性**：本路径产出的绑定**不是**展开期 `comptime const`——禁止在需要展开期常量值的上下文中读取 `x` 的值（如 `comptime if (x > 0)` 或类型位置的值泛型实参），但允许在编译期查询其静态类型（如 `comptime if (typeof(x) == i32)`，见 [`ct-typeof`](#ct-typeof)）并在每轮独立执行重载决议与泛型实例化；即使位于 `comptime func` 函数体内，函数值形参包 `args` 与局部非展开期 `tuple` / `array` 在展开期同样未知单次调用实参值，故统一归属本路径（当轮 `x` 归属该 `comptime func` 解释帧内的普通只读 / 可变绑定或引用别名，可按 [`ct-only-types`](#ct-only-types) 合法持有 `IsComptimeOnly` 类型并在解释期参与普通 `if` 控制流，但不得用于依赖展开期常量值的 `comptime if`）；
         - **平铺体 `${ ... }` 绑定作用域**：在 `ComptimeForStmt` 搭配 `${ ... }` 平铺体展开时，循环头引入的绑定名 `x` 仅在当轮展开作用域内可见，不向外层作用域泄漏同名绑定（各轮之间互不重名冲突；按值拷贝绑定在当轮分配互不冲突的匿名槽位并归属外层词法块寿命）；
      3. **展开当轮体并继续下一项**：遵循 [`gen-two-phase`](07-generics.md#gen-two-phase) 按下方展开与控制流规则检查并展开当轮循环体（展开期 `comptime break` / `comptime continue` 可由 `comptime if (typeof(x) == ...)` 等展开期条件触发并终止或跳过后续轮次展开；执行期 `break` / `continue` 按下方规则仅允许用于目标循环为普通 `Block` 循环体的情形）。
- **`ForClassicHeader`（`comptime for (init; cond; step)`）五步确定性展开顺序**：
  按 **`Init -> Cond -> Snapshot -> Body -> Step -> Cond`** 状态机在编译期执行（步进仅在每轮展开体完成或展开期 `comptime continue` 之后执行，不在首轮展开体之前执行）：
  1. **初始化（`ForClassicInit`，仅 1 次）**：建立独立于外层的循环头编译期作用域，在首轮条件判定前按从左到右顺序执行 `ForClassicInit` 1 次——为 `VarDecl` 时，所声明变量隐式作为该循环头作用域内隔离的 `comptime var`（写 `const` 则为 `comptime const`）；为 `SimpleStmtList? ';'` 时按序在编译期求值各初始化语句（空 `;` 无操作）；
  2. **条件判定（`Condition`，每轮展开前）**：在循环头编译期作用域求值可选条件 `Expr?`（写出时静态类型必须严格为 `bool`，见 [`op-nullable-ops`](05-expressions-and-flow.md#op-nullable-ops)；省略条件如 `comptime for (var i = 0; ; i += 1)` 时恒视为 `true`）；求值为 `false` 时立即结束循环展开（不进入当轮体，也不执行步进），为 `true` 时进入第 3 步；
  3. **当轮迭代变量快照固化**：进入当轮展开体前，将循环头 `VarDecl` 引入的各迭代变量当前值按名固化为当轮展开作用域内的只读 `comptime const` 快照，供当轮体内的编译期表达式、声明拼接及生成的运行期代码 / 闭包读取（确保每轮生成的运行期代码与按值捕获闭包均绑定当轮独立常量值，且展开体无法意外篡改循环头计数器）；
  4. **当轮循环体检查与展开**：遵循 [`gen-two-phase`](07-generics.md#gen-two-phase)，仅对实际进入展开的轮次执行名称解析、类型检查与代码 / 声明展开（0 轮展开时循环体跳过语义检查，仅校验并求值第 1–2 步循环头）；
  5. **步进求值（`SimpleStmtList?`，当轮展开后、下一轮条件前）**：当轮循环体正常展开完毕（或触发针对本循环的展开期 `comptime continue`）后，回到循环头编译期作用域，按从左到右顺序依次求值 `SimpleStmtList` 中的每条步进语句（省略时无操作），随后回到第 2 步进行下一轮条件判定。
- **作用域与显式控制流分离（展开期 `comptime break` / `comptime continue` vs 执行期 `break` / `continue`）**：
  - **三阶段边界**：严格区分**展开与类型检查期**（模板实例化、`comptime if / for` 展开、静态名称解析与类型检查，仅依赖模板参数、包长、静态类型与展开期常量）、**编译期解释执行期**（在 `ComptimeEvaluator` 中执行已完成展开与类型检查的 `comptime func` / `comptime { ... }` / `comptime(expr)`，依赖本次调用具体实参值）与**运行期**（执行普通函数）；后两者统称**执行期**。
  - **词法块边界**：语句位普通 `Block` 循环体每轮展开为独立的词法块（块内局部变量与 `defer` 归属当轮块，离开当轮块即按 [`drop-order`](04-calls-and-lifecycle.md#drop-order) 触发 LIFO 清理）；`${ ... }` 与 `$(Expr);` 平铺展开至当前外层作用域（不引入词法块作用域）；
  - **显式关键字分离与声明级合法性**：
    - 展开期控制流与执行期跳转在文法层分离：展开期控制流显式写作 **`comptime break Label?;` / `comptime continue Label?;`**，执行期跳转写作普通 **`break Label?;` / `continue Label?;`**；
    - 声明位 `ComptimeTopLevelFor` / `ComptimeMemberFor` / `ComptimeInterfaceFor` 支持可选前置标签 `label: comptime for (...) ${ ... }`，并在其 `${ ... }` 展开体（含嵌套的 `comptime if` / `comptime for` 及经由 `$(Expr);` 展开的 `Code[CodeKind.Decl / TypeMember / InterfaceMember]` 片段）中仅允许使用 `comptime break Label?;` / `comptime continue Label?;`（声明位文法层直接拒绝裸 `break` / `continue`）；若 `comptime break` / `comptime continue` 直接出现在无封闭声明级 `comptime for` 的模块顶层、复合类型体或接口体中，在语义期报无封闭循环编译错误；
  - **目标解析与控制流隔离边界**：
    - 无标签 `break;` 靶向最内层封闭循环（普通 `for` / `while` / `do-while` 与 `comptime for`）或 `switch`；无标签 `continue;` 跳过 `switch`、靶向最内层封闭循环；无标签 `comptime break;` / `comptime continue;` 统一靶向最内层封闭循环（含普通循环与 `comptime for`，不靶向 `switch`）；带标签形式靶向对应 `label:` 语句（`continue` 禁止靶向 `switch` 标签）；
    - **`ComptimeBlock`（`comptime { ... }`）、`defer`、`LocalFuncDecl` 与 `LambdaExpr` 均构成独立的控制流边界**（与 [`drop-defer-control`](04-calls-and-lifecycle.md#drop-defer-control) 对齐）：无论位于顶层、成员、接口还是函数体，上述边界内的 `break` / `continue` 与 `comptime break` / `comptime continue` 均**不得跨越边界**控制外部声明级或语句级 `comptime for` 及外部普通循环（声明级循环的早停与跳过须直接写在声明展开体或其嵌套 `comptime if` 分支内）；
  - **展开期 `comptime break` / `comptime continue`**（显式提前终止或跳过 `comptime for` 轮次展开）：
    - **合法性前提**：
      1. 靶向目标**必须**是封闭的 `comptime for`（含声明级与语句级）；靶向普通 `for` / `while` / `do-while` 或无封闭循环一律报编译错误；
      2. 在**目标 `comptime for` 与该 `comptime break` / `comptime continue` 之间**，不得经过任何普通（非 `comptime`）分支 `if`、普通 `switch` 或任何普通循环 `for` / `while` / `do-while`，亦不得跨越 `ComptimeBlock` / `defer` / `LocalFuncDecl` / `LambdaExpr` 边界（**无论外层为普通 `func`、`comptime func` 还是 `comptime { ... }`，均适用同一规则**；仅允许经过目标 `comptime for` 体及嵌套的普通 `Block`、`${ ... }`、`$(Expr);`、`comptime if`、`comptime for`；置于普通 `if` / `switch` / 循环内一律直接报编译错误）；
      3. 语句级 `comptime break` / `comptime continue` 同时允许用于普通 `Block` 循环体与 `${ ... }` / `$(Expr);` 平铺循环体；
    - **展开期 `comptime continue` 语义**：立即停止**当前轮次剩余部分**的名称解析、类型检查与代码 / 声明展开（当轮在此之前已展开产出的语句或声明予以保留；若位于已打开的内层块如 `comptime if (...) { ... }` 内，同时终止该内层块剩余部分并正常闭合该块），**照常执行当轮步进**（`ForClassicHeader` 执行第 5 步 `SimpleStmtList`，`ForInHeader` 转入下一元素），再进入下一轮条件判定；
    - **展开期 `comptime break` 语义**：立即停止**当前轮次剩余部分**的名称解析、类型检查与代码 / 声明展开（当轮在此之前已展开产出的语句或声明予以保留并正常闭合已打开的内层块），**跳过步进**，直接终止目标 `comptime for` 的全部后续轮次展开（若目标为外层 `comptime for`，同时终止沿途全部内层 `comptime for` 的剩余展开）；
  - **执行期 `break` / `continue`**（普通 `break Label?;` / `continue Label?;`，统一覆盖运行期执行与 `comptime func` / `comptime { ... }` 的编译期解释执行期）：
    - **不触发展开期停展或跳过语义检查**：无论是否被普通 `if` / 循环包裹，亦无论位于普通 `func`、`comptime func` 还是 `comptime { ... }` 内部，普通 `break` / `continue` 均按常规语句参与静态名称解析与类型检查，不提前终止 `comptime for` 后续轮次的展开，也不跳过同轮后续语句的语义检查（例如在 `comptime func` 中 `if (x == 0) { break; } missing();` 无论传入何种实参，均在实例化展开与类型检查期对 `missing()` 报未定义符号错误）；
    - **靶向语句级 `ComptimeForStmt`（含带标签形式）的前提与语义**：
      - 要求**目标 `ComptimeForStmt` 本身采用普通 `Block` 循环体**；**禁止**对采用 `${ ... }` / `$(Expr);` 平铺循环体的 `ComptimeForStmt` 发起执行期 `break` / `continue`（平铺循环体无每轮独立块边界与跳转落点，须改用普通 `Block`；若目标是更外层的普通循环或 `Block` 体 `comptime for`，则允许从内层 `${ ... }` 经由带标签 `break outer;` / `continue outer;` 跳出）；
      - 除上述 `Block` 循环体要求外，允许直接出现于目标 `ComptimeForStmt` 体内或经由任意内层普通分支 `if` 与内层普通循环 `for` / `while` / `do-while` 包裹（如 `while (flag) { break outer; }`）；
      - 因全部未触发 `comptime break` 的展开轮次与编译期步进已在展开期静态展开完毕，当执行期（运行期或 `comptime` 解释器）在某已展开轮次内触发靶向该 `comptime for` 的 `continue` 时，由内向外按 LIFO 执行直至目标当轮 `Block`（含沿途内层块与当轮 `Block`）的全部已激活 `defer`，跳过被跳出的内层循环步进，并跳转至**下一已展开轮次块入口**（若当轮已是最后已展开轮次——包括后续轮次被 `comptime break` 截断的情形——则落出至整组展开块之后）；触发 `break` 时，由内向外按 LIFO 执行沿途全部已激活 `defer` 并跳转至**整组已展开轮次块之后**。

```ink
outer: comptime for (var i: i32 = 0; i < 4; i += 1) ${
    comptime if (i == 1) ${
        comptime continue outer;        // 展开期跳过 i == 1 剩余声明展开，照常执行 i += 1
    }
    comptime if (i == 3) ${
        comptime break outer;           // 展开期终止外层声明级 comptime for 后续展开
    }
    const $#("ITEM_" + i): i32 = i;     // 展开产出 ITEM_0、ITEM_2（string + i32 按 op-builtin-eq-string 经结构化 toString 脱糖）
}

func comptimeForOrderDemo(stopAtTwo: bool) -> i32 {
    var acc: i32 = 0;
    loop: comptime for (var i: i32 = 0; i < 4; i += 1) {
        comptime if (i == 1) {
            comptime continue loop;     // 展开期跳过 i == 1 当轮剩余检查与展开，仍执行步进 i += 1 进入 i == 2
        }
        defer acc += 100;               // 归属当轮独立 Block，每轮退出（含执行期 continue / break）按 LIFO 执行
        if (stopAtTwo && i == 2) {
            break loop;                 // 执行期先执行 i == 2 轮次的 defer (acc += 100)，再跳出整组展开块（跳过 i == 3）
        }
        acc += i;                       // 实际静态展开轮次为 i = 0, 2, 3
    }
    return acc;                         // stopAtTwo == false 时：(0+100) + (2+100) + (3+100) = 305；true 时：(0+100) + 100 = 200
}

// 展开期 vs 解释执行期分离：comptime func 中的普通 if + break 为解释执行期跳转，不跳过展开与类型检查
template[Ts: type...]
comptime func sumBeforeZero(args: Ts...) -> i32 {
    var acc: i32 = 0;
    comptime for (x in args) {
        if (x == 0) {
            break;                      // OK: 解释执行期跳出全部已展开轮次（sumBeforeZero(1, 0, 3) == 1，sumBeforeZero(1, 2, 3) == 6）
            // comptime break;          // Error: comptime break 不得位于普通 if 内部（即使处于 comptime func 内）
        }
        acc += x;
    }
    return acc;
}

// 内层普通循环靶向外层 comptime for：普通 break outer 为执行期跳转，comptime break outer 直接报错
func breakFromInnerWhileDemo(flag: bool) -> i32 {
    var acc: i32 = 0;
    outer: comptime for (var i: i32 = 0; i < 3; i += 1) {
        while (flag) {
            break outer;                // OK: 执行期跳转（flag == true 时返回 0，false 时返回 3）
            // comptime break outer;    // Error: 路径经过内层普通 while 循环
        }
        acc += i;
    }
    return acc;
}

// 展开期提前终止并跳过后续异构轮次检查
template[Ts: type...]
func visitUntilString(args: Ts...) -> void {
    comptime for (x in args) {
        comptime if (typeof(x) == string) {
            comptime break;             // OK: 展开期立即停展，后续轮次不再展开与类型检查
        } else {
            process(x);
        }
    }
}

// 路径 A：模板值参数包 Ns 为编译期常值源，每轮 n 固化为 comptime const
template[Ns: usize...]
func sumOddTemplatePack() -> usize {
    var acc: usize = 0;
    comptime for (n in Ns) {
        comptime if (n % 2 == 1) {
            acc += n;
        }
    }
    return acc;
}

// 路径 B：普通函数值形参包 args 按位置展开；显式使用 &const x 零拷贝借用（非展开期 comptime const）
template[Ts: type...]
func sumI32Args(args: &const Ts...) -> i32 {
    var acc: i32 = 0;
    comptime for (&const x in args) {
        comptime if (typeof(x) == i32) { // OK: typeof(x) 仅查询当轮静态类型
            acc += x;                    // OK: x 为 args...[i] 的零拷贝只读引用别名
        }
        // comptime if (x > 0) {}        // Error: x 为运行期绑定，不可用作展开期常量条件
    }
    return acc;
}

// 路径 B：显式使用 &x 原地修改 &Ts... 形参包或可变数组 / 元组元素
template[Ts: type...]
func zeroAll(args: &Ts...) -> void {
    comptime for (&x in args) {
        x = 0;                           // OK: &x 直接回写 args...[i]
    }
}

// 路径 B 值拷贝 vs 引用别名：不带 & / &const 为独立拷贝，带 & / &const 为零拷贝别名
func comptimeForAliasDemo(a: array[?i32, 1]) -> void {
    comptime for (x in a) {
        if (x != null) {
            a[0] = null;
            const v: i32 = checkCast[i32](x); // OK: x 是 a[0] 的独立按值拷贝，不受后续修改 a[0] 影响
            _ = v;
        }
    }
    comptime for (&const rx in a) {
        if (rx != null) {
            const snap: ?i32 = rx;            // OK: 修改 a[0] 前先显式拷贝快照
            a[0] = null;                      // 此时 rx 同步观测到 null，snap 保持原值
            _ = checkCast[i32](snap);
        }
    }
}
```

---

## 4. 预处理条件与环境符号

### ct-preprocess-cond

**Layer 1 阶段 0 预处理条件（`#if` / `#elif` / `#else` / `#endif`）语义契约** `[DONE]`

阶段 0 的条件语法见 [Ink-Preprocessor-Rules.bnf](../Ink-Preprocessor-Rules.bnf)。

- `#if` / `#elif` 的根条件表达式必须为 `bool`，禁止隐式转为布尔值。`&&` 与 `||` 从左到右短路求值。被短路的右侧仍检查条件指令语法，跳过语义求值。
- 词法分析之后，Layer 1 在 Layer 2 主语言语法分析之前裁剪分支。**未选中分支**仍须通过词法和条件指令语法检查。下表也适用于前置分支已命中时的后续 `#elif` / `#else` 分支及未选中分支内的嵌套条件块。`comptime if` 的所有分支则都须通过主语言语法分析。

  | 检查项目 | 未选中的分支 | 说明 |
  | :--- | :--- | :--- |
  | 词法检查 | 执行 | 须满足词法规范（UTF-8、字面量与块注释闭合、无未知 `#ident` 指令等） |
  | 条件指令语法检查 | 执行 | 须满足 `#if` / `#elif` / `#else` / `#endif` 嵌套配对及全部 `#if` / `#elif` 条件表达式语法（如未命中的 `#elif (1 == )` 仍报语法错误） |
  | 条件语义求值 | 跳过不需要求值的条件 | 跳过后续未进入的 `#elif`、未选中分支内嵌套 `#if` / `#elif` 以及短路右侧的符号查找与类型求值 |
  | 普通分支体的主语言语法分析 | 跳过 | Layer 1 直接裁剪普通分支体 Token，不进入 Layer 2 主语言语法分析与语义检查 |

- **预置只读环境符号**
  - 仅允许访问解析源码前由编译器或构建系统注入的只读环境路径、预置枚举值及只读查询函数，不得引用源码声明或模板参数；
  - 命名规范：阶段 0 枚举类型与变体统一采用 `UpperCamelCase`（含缩写大小写 `TargetOS`、`MacOS`、`X86_64`、`AArch64`、`TargetBackend`、`AOT`、`InkVM`），字段路径与查询函数统一采用 `lowerCamelCase`（内部目标查询映射见 [`arch-sema-target`](architecture.md#arch-sema-target)）；
  - **编译器预置枚举清单**：
    - `TargetOS`：`TargetOS.Unknown`、`TargetOS.Windows`、`TargetOS.Linux`、`TargetOS.MacOS`、`TargetOS.None`；
    - `TargetArch`（仅描述目标 CPU 架构与数据布局 ABI，与执行后端正交）：`TargetArch.Unknown`、`TargetArch.X86`、`TargetArch.X86_64`、`TargetArch.AArch64`；
    - `TargetBackend`（执行/代码生成后端，与目标 OS / CPU 架构解耦）：`TargetBackend.AOT`、`TargetBackend.InkVM`；
    - `ByteOrder`：`ByteOrder.LittleEndian`、`ByteOrder.BigEndian`；
    - `BuildMode`：`BuildMode.Debug`、`BuildMode.Release`。
  - **编译器预置只读路径清单**：
    | 路径 | 阶段 0 类型 | 语义来源与取值说明 |
    | --- | --- | --- |
    | `target.os` | `TargetOS` | 当前编译目标操作系统（同一目标下 AOT 与 InkVM 保持一致） |
    | `target.arch` | `TargetArch` | 当前编译目标 CPU 架构（同一目标下 AOT 与 InkVM 保持一致） |
    | `target.backend` | `TargetBackend` | 当前执行/代码生成后端（`TargetBackend.AOT` 或 `TargetBackend.InkVM`） |
    | `target.pointerWidth` | `int` | 当前编译目标指针位宽（`32` 或 `64`） |
    | `target.byteOrder` | `ByteOrder` | 当前编译目标字节序 |
    | `build.mode` | `BuildMode` | 当前构建模式（默认 `BuildMode.Debug`） |
    | `ink.version` | `Version` | 编译器或构建系统注入当前预处理环境的 Ink 版本值（`Major.Minor.Patch`）。版本比较和分量读取均以此值为准 |
    | `ink.version.major` | `int` | `ink.version` 主版本号（非负整数） |
    | `ink.version.minor` | `int` | `ink.version` 次版本号（非负整数） |
    | `ink.version.patch` | `int` | `ink.version` 修订版本号（非负整数） |
  - **编译器预置只读查询函数清单**：
    - `version(major: int, minor: int, patch: int) -> Version`：构造 `Version` 值；恰好接受 3 个位于 `[0, 4294967295]`（`uint32_t` 范围）的整数实参，实参个数、类型或范围非法直接报编译错误；
    - `target.hasFeature(name: string) -> bool`：查询当前目标是否启用指定目标特性（如 `"avx2"`、`"sse4"`）；恰好接受 1 个 `string` 实参，未启用或未登记的特性名返回 `false`（不报错）。
  - **构建系统注入命名空间**：
    - `feature.<name>`：`bool`（由构建配置或编译选项注入的命名特性开关）；
    - `config.<key>`：`bool`、`int` 或 `string`（由构建配置或编译选项注入的标量配置键）；
    - 活跃条件中引用任何未注入的环境键、未知枚举变体或未知函数一律直接报编译错误。
- **标量与成员运算**：
  - 阶段 0 整数采用编译期有符号 64 位整数（**仅支持整数字面量、一元取负 `-` 与比较运算，不支持 `+` / `-` / `*` / `/` / `%` 等二元算术运算符**；直接紧邻一元 `-` 的十进制字面量 `-9223372036854775808` 作为 `i64.MIN` 整体求值合法，其余超出 `[-2^63, 2^63 - 1]` 范围的整数字面量或一元取负溢出如 `-(-9223372036854775808)` 直接报编译错误）；
  - 相等比较 `==` / `!=` 要求两侧同类型（枚举须同枚举类型）；有序比较 `<` / `<=` / `>` / `>=` 仅适用于阶段 0 整数与 `Version`（两侧须同类型）；
  - `in` / `!in` 要求右侧为列表且所有元素与左侧同类型（空列表 `[]` 对 `in` 恒求值为 `false`、对 `!in` 恒求值为 `true`）。

---

## 5. `comptime` 资源上限与外部 IO 依赖追踪

### ct-limits-io

**解释器资源上限与外部 IO / 增量缓存边界** `[DONE]`

- 编译期解释器限制**最大执行步数、最大调用深度与 `ComptimeHeap` 内存上限**。超过任一上限即报语义错误（计划配置项见 [`arch-sema-comptime`](architecture.md#arch-sema-comptime)）。
- **编译期自定义诊断原语**：`std.builtin.compileError(msg: string) -> void` 与 `std.builtin.compileWarning(msg: string) -> void` 仅限在 `comptime` 求值上下文（如 `comptime { ... }`、校验型 `@decorator` 与 `comptime func`）中调用，分别立即发出带源码定位的编译错误（终止当前求值）或编译告警，用于替代 `static_assert` 表达自定义静态断言校验。
- **外部 IO 与增量缓存边界**：
  - **只读文件 IO**（如 `readFile(path)`）：自动将读取路径登记到所属模块的外部文件依赖表，供增量编译缓存比对文件哈希并触发重编（缓存细节见 [`arch-sema-comptime`](architecture.md#arch-sema-comptime)）；
  - **具外部副作用的 IO**（写文件、网络访问等）：必须由显式编译选项开启（如 `--allow-comptime-io`），且触发此类 IO 的模块默认标记为不可直接复用纯编译缓存。

---

## 6. 同作用域展开顺序、词法卫生与编译期反射

### meta-expand-order

**同作用域展开顺序、叠放组合与循环检测** `[DONE]`

- **单条声明叠放多个 `@decorator` 的组合语义**：遵循 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf) 规定的**由内向外（自底向上）**依次展开：
  - 静态校验型（`-> void`）装饰器不改变目标声明，原目标继续传给外层装饰器；
  - `DecoratorMode.Append` 保留原目标声明供外层装饰器继续处理，其追加产物落入当前作用域并在本声明展开完成后并入；
  - `MetaTarget.FuncBody`（`DecoratorMode.Replace`）仅替换原函数体并保留完整签名，供外层装饰器继续观测；
  - 声明级 `DecoratorMode.Replace` 若原地替换为**恰好 1 条声明**，则以该新声明作为外层装饰器的 `target`（须满足外层 `target` 掩码）；若替换为 **0 条或多条声明**且外层仍叠放有其他装饰器，直接报叠放目标基数不匹配错误。
- **类型体成员与外层类型 `@decorator` 的展开序**：复合类型 / 接口体内部的成员级 `comptime if / for`、成员 `$(Expr);` 与成员级 `@decorator` **先于**外层类型级 `@decorator`（当外层访问 `target` 完整成员表时）完成展开，确保 `@derive` 观测到最终完整的字段与方法集合；若内部成员展开期间反向查询尚在展开中的 `typeInfo(Self)`，仍按循环展开报错。
- 同一模块、复合类型或接口作用域内的多条声明采用三步确定性展开模型：
  1. **静态名字预登记**：先扫描作用域内所有静态声明名进入初始符号表；
  2. **按源码序展开动态 / 元编程项**：对 `comptime if / for`、`$(Expr);`、动态 `DeclName` 和 `@decorator`，按源码出现顺序求值展开并将产出声明并入当前作用域；
  3. **循环展开检测**：若展开过程反向查询了尚处于展开中的类型完整成员表（例如自指 `typeInfo(Self)`），直接报编译期循环展开错误（环检测引擎机制见 [`arch-sema-session`](architecture.md#arch-sema-session)）。

### meta-decorator-slots

**`@decorator` 声明约束与目标 / 返回槽位映射** `[DONE]`

- `Decorator` 仅由顶层 `DecoratorDecl` 定义且必带函数体，方括号必填 `target`（`MetaTarget`，见 [`attr-meta-enums`](#attr-meta-enums)）；编译器自动向函数体注入同名只读编译期变量 `target` 并禁止 `NormalParamList` 重名声明；即使带有 `TemplateHeader`，语义层亦禁止 `DecoratorDecl` 声明 `forward` 转发形参（见 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward)）。
- 装饰器分为两类：
  - **静态校验型**：返回 `-> void`，省略 `mode`，允许任意多目标组合（包括 `MetaTarget.AnyFunc`，以及在顶层/嵌套/局部任意层级匹配 `Struct` / `Class` / `Union` / `Enum` / `Interface` / `TypeAlias`）；
  - **代码变换型**：必须显式指定 `mode = DecoratorMode.Append`（保留原声明并追加）或 `mode = DecoratorMode.Replace`（原地替换），且单个变换装饰器的 `target` 列表**不得混排归属不同展开槽位的目标**（因此禁止使用跨槽位的 `MetaTarget.AnyFunc`；跨函数形态替换函数体统一使用 `MetaTarget.FuncBody`）。
- 变换装饰器的目标配置、返回 `Code[CodeKind.*]` 槽位与展开作用域必须严格对应：
  1. **顶层声明目标**（`MetaTarget.TopLevelDecl`、`MetaTarget.TopLevelFunc`、`[MetaTarget.Struct, MetaTarget.Class, MetaTarget.Enum]` 等；在变换装饰器中仅匹配模块顶层声明） → `Code[CodeKind.Decl]`，平铺插入 / 替换至当前模块顶层作用域；
  2. **类型 / `extend` 成员目标**（`MetaTarget.TypeMember`、`MetaTarget.MemberFunc`、`MetaTarget.Field`、`MetaTarget.MemberType`、`MetaTarget.MemberTypeAlias`） → `Code[CodeKind.TypeMember]`，平铺插入 / 替换至当前复合类型 / `extend` 体内作用域；
  3. **接口成员目标**（`MetaTarget.InterfaceMember`、`MetaTarget.InterfaceFunc`） → `Code[CodeKind.InterfaceMember]`，平铺插入 / 替换至当前 `interface` 体内作用域；
  4. **函数体目标**（`MetaTarget.FuncBody`，通用于所有**带函数体 `Block`** 的顶层函数 / 实例方法 / 静态方法 / 接口默认方法 / 局部函数，含 `__init__`；禁止用于无体原型 `func ...;`） → 仅允许 `mode = DecoratorMode.Replace` 与 `Code[CodeKind.Stmt]`，仅替换原函数体并自动保留外层可见性、模板头、`static` / `self` 及参数 / 返回签名；
  5. **局部声明目标**（`MetaTarget.LocalDecl`、`MetaTarget.LocalFunc`、`MetaTarget.LocalType`、`MetaTarget.LocalTypeAlias`；局部变量 `LocalVarDecl` 在文法层禁止挂载属性与装饰器） → `Code[CodeKind.Stmt]`，平铺插入 / 替换至当前词法块同级语句列表（不引入嵌套块作用域）。

### meta-quote-hygiene

**`quote` 跨模块分阶段求值与默认词法卫生规则** `[DONE]`

`quote` 代码模板与跨模块 `@decorator` 展开区分**插值表达式求值阶段**、**被嵌入节点的词法起源绑定**与**新声明的展开作用域归属**，遵循默认词法卫生（内部实现见 [`arch-sema-quote-hygiene`](architecture.md#arch-sema-quote-hygiene)）：

1. **插值表达式 `$(Expr)` 与动态符号名 `$#(Expr)` 的求值阶段与作用域**：
   - 在 `quote { ... }` 构造期，当前阶段（单层 `$`，对应嵌套相对阶段 0）的 `$(Expr)` 与 `$#(Expr)` 中，`Expr` **在 `quote` 表达式所在的词法作用域与编译期求值帧内解析并求值**（读取当前生成器 / 装饰器的形参、局部 `comptime` 变量及定义模块作用域，不受展开模块同名符号干扰）；
   - 多阶段转义 `$$(...)`、`$$#(...)`、`$$$(...)`、`$$$#(...)` 在外层 `quote` 构造期仅剥离 1 个 `$` 而不求值，延迟至其降为当前阶段 `$(...)` / `$#(...)` 时，再于该层词法作用域中求值；
   - 位于 `quote` 之外的展开点 `$(Expr)` / `$(Expr);` / `$#(Expr)` 在展开点所在词法作用域求值。
2. **载荷嵌入 AST 后的绑定规则（值 / 代码 / 类型 `$(Expr)` 与符号名 `$#(Expr)` 显式分离）**：
   - **`$(Expr)` 承载 `Code[Kind]`（或 `Code[Kind]` 序列）保留原词法起源**：结构化嵌入其 AST 子树时，**完整保留该 `Code` 内部各符号原有的词法起源与卫生标记**，不得因经由外层 `quote` 的 `$(...)` 拼接而被覆写为外层模板模块或最终展开模块（例如：模块 `ModC` 构造的 `quote { helper() }` 经 `ModB` 拼入 `quote { $(c) + 1 }` 并展开至 `ModA` 时，`helper` 仍绑定到 `ModC.helper`；调用方 `ModA` 传入的 `quote { x }` 经 `ModB` 包装再展开回 `ModA` 原函数时，`x` 保留 `ModA` 原起源，不会被 `ModB` 模板内同名局部捕获）；
   - **`$(Expr)` 承载 `type` 与可物化编译期常量值按语义实体提升（绝不隐式转标识符）**：`$(T)`（`type` 值）在类型头段（`TypeHeadSegment`）与表达式槽位中均直接嵌入已解析的语义类型实体，免疫展开点同名遮蔽；满足 [`ct-materialize`](#ct-materialize) 的编译期常量值（含标量、静态只读切片、静态函数值与 **`string`**）在表达式槽位一律直接提升为对应常量值 / 字面量节点（**`string` 恒作为字符串字面量嵌入，永不隐式转为标识符**；在纯 `Type` 槽位 `var x: $(s)` 中若 `s` 为 `string` 则直接报类型错误，须显式改写为 `$#(s)`）；
   - **`$#(Expr)`（`DynamicIdent`）统一承载动态符号 / 标识符拼接与展开点按名引用**：在全部支持动态符号名的语法槽位——包括 `DeclName` / `BindingName`（含 `TemplateParamCore`、`CaptureItem` 的 `[$#(name) = expr]` / `[$#(name)]`、循环 / `switch` 标签及 `break` / `continue` 目标标签）、具名实参 / 泛型实参标签、动态成员访问 `obj.$#(f)` / `obj?.$#(m)` / `super.$#(m)`、`NamedType` 起始段 `$#("Player")` 与成员段 `Outer.$#(name)`，以及表达式位 `PrimaryExpr`（如 `$#("myVar") + 1`、`using D = $#("Player")`、`Box[$#("Player")]`、`(*$#("Player"))`）——`$#(Expr)` 求值编译期 `string`（动态成员访问亦接受 `FieldInfo` / `MethodInfo`），校验其为合法非保留标识符，并嵌入带有展开点 `CallSite` 卫生标记的标识符节点（其中成员访问与限定路径段 `Outer.$#(name)` 按目标类型成员查找，其余非限定引用按展开点作用域解析）；需构造一等展开点标识符代码片段 `Code[CodeKind.Expr]` 时，直接写作 `quote[CodeKind.Expr] { $#(name) }`。
3. **模板内裸符号绑定与局部非逃逸边界**：
   - **模板内自有绑定优先**：引用同一 `quote` 模板内部声明的参数、局部变量、类型或成员时，按正常词法遮蔽优先命中模板内声明；
   - **当前活跃作用域栈匹配（非闭包，禁止跨函数逃逸）**：`quote` **不是闭包**，不跨函数捕获运行期局部变量的栈存储；展开解析局部绑定时**仅查找当前展开点正在编译的活跃词法作用域栈**，且要求声明的作用域 / 卫生标记集为引用标记集的子集（`Binding.Marks ⊆ Ref.Marks`）。因此：
     - 同函数内构造的 `quote { x }` 经跨模块 `comptime func` 加工后再**展开回原词法块或其内层**时，原词法块仍在当前活跃栈上，可安全命中原局部变量 `x` 且不被模板内同名辅助变量劫持；
     - 若引用局部运行期变量的 `quote` **逃逸至其他函数或模块展开**，原词法块不在活跃栈上，既不可访问原函数局部变量，也不得误捕展开点函数的同名局部变量，若起源模块顶层亦无同名符号则直接报未定义符号错误；
   - **自由裸符号绑定起源模块**：活跃作用域栈未命中时，按该标识符自身的起源模块作用域（含起源模块的 `import` 与隐式 Prelude）解析；若跨模块展开且引用了起源模块的运行期符号，该符号必须为 `public`；
   - **上下文绑定（`self` / `Self` / `super`）**：在 `CodeKind.TypeMember` 与 `MetaTarget.FuncBody` 槽位中，`Self`、`super` 及实例方法首参 `self` 绑定到展开目标类型与所在方法上下文；在 `CodeKind.InterfaceMember` 槽位中，`self` 绑定至接口实例方法接收者（`interface` 不注入 `Self` 与 `super`，见 [`basic-contextual-self`](01-basic-concepts.md#basic-contextual-self)）；`MetaTarget.FuncBody` 替换原函数体时，原函数签名形参默认对模板裸符号保持卫生隔离，需按名引用原函数形参时通过 `target` 反射信息配合 `$#(p.name)` 显式接入。
4. **新造声明与动态拼接声明名的作用域归属及卫生隔离**：
   - **落入直接语法作用域**：无论静态声明名还是经 `$#(...)` 拼接产生的动态 `DeclName` / `BindingName`，均落入**展开后它在目标 AST 中所处的直接词法作用域**——`CodeKind.Decl` 顶层落入展开模块顶层作用域、`CodeKind.TypeMember` / `InterfaceMember` 顶层落入目标类型 / `extend` / `interface` 成员作用域、`CodeKind.Stmt` 顶层（含 `${ ... }` 与 `MetaTarget.LocalDecl`）落入当前外层词法块、生成函数体或嵌套块内部的声明（如 `func f() -> void { var $#(v) = 1; }`）仅落入该内部词法块（不污染外层或模块顶层）；
   - **局部与私有辅助声明卫生隔离**：模板内静态命名的局部声明（局部变量、局部函数、局部类型、循环变量）以及模块 / 类型顶层默认 `private` 的静态辅助声明，默认附带本次展开的唯一卫生标记，仅对同一模板内裸符号可见，不与展开点同名符号冲突，亦不捕获 `$(...)` 嵌入的外部 `Code` 中的符号；
   - **动态声明名、协议/变体声明与顶层公开声明采用展开点可见性**：经 `$#(...)` 拼接产生的 `DeclName` / `BindingName`（仍受 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context) 对 `__*__` 保留协议名的约束），直接位于 `CodeKind.Decl` / `TypeMember` / `InterfaceMember` 顶层的显式 `public` 静态声明，以及文法不可单独标 `public` 或参与协议兑现的成员——包括 `EnumCaseDecl`（`case Variant;`）、类型主定义中兑现 `interface` 契约的方法名及语言保留协议方法（`__init__`、`__eq__` 等）——均默认采用展开点可见命名空间（其函数体内部的静态局部辅助声明仍保持卫生隔离）。
5. **跨模块 `private` 访问权限边界**：
   - 当跨模块装饰器（如 `@ModB.derive[Json]`）贴在 `ModA.User` 声明上时，其展开产物落入 `ModA` 作用域，展开产物中的成员访问（含 `obj.$#(f)`）以**展开归属模块（`ModA`）**为模块级 `private` 访问主体（见 [`basic-vis-default`](01-basic-concepts.md#basic-vis-default)），因此生成的方法天然拥有 `ModA` 的模块级 `private` 访问权限，无需破坏跨模块封装，但依然无权借此访问第三模块 `ModC` 的 `private` 成员；
   - 模板内绑定到起源模块（如 `ModB` / `ModC`）的裸运行期符号仍须遵守第 3 条的 `public` 约束，不得绕过起源模块的封装与链接边界。

### meta-quote-splice

**`quote` 结构化 AST 插值、列表展平与槽位校验** `[DONE]`

- **`CodeKind` 语法槽位权威清单**：`Code[Kind]` 与 `quote[Kind]` 共用内置枚举 `CodeKind`（共 7 个变体，符号归属见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)），每个成员严格对应 [Ink-grammar-Rules.bnf](../Ink-grammar-Rules.bnf) 的唯一文法入口产生式：
  - `Expr`（`Expr`）、`Stmt`（`Stmt*`）、`Decl`（`TopLevelDecl*`）、`TypeMember`（`TypeMember*`）、`InterfaceMember`（`InterfaceMember*`）、`Param`（`ParamList?`，用于函数形参列表与带显式类型标注的 Lambda 形参列表拼接）、`TemplateParam`（`TemplateParamList?`，用于 `TemplateHeader` 模板形参列表拼接）。
- **省略 `[CodeKind]` 的期望类型推导**：`quote { ... }` 省略显式 `[CodeKind]` 时，仅在存在唯一上下文期望类型 `Code[Kind]`（如变量标注、函数 / 装饰器返回类型、实参期望类型）时自动推导槽位；无上下文期望类型时（如 `const c = quote { a + b };`）直接报编译错误，不静默默认猜测为 `CodeKind.Expr`。
- **原子表达式嵌入与载荷分流**：`$(Expr)` 在 `quote` 构造期按 [`meta-quote-hygiene`](#meta-quote-hygiene) 于当前词法作用域求值后，按载荷类型结构化嵌入——展开 `Code[CodeKind.Expr]` 时一律按**原子 AST 节点结构化嵌入**（不展平为裸 Token 重解析，避免表达式优先级被外层运算符拆散，且完整保留其内部符号的原起源绑定）；展开 `type` 或可物化编译期常量值（含 `string`）时分别嵌入已解析语义类型或常量字面量节点；需将编译期 `string` 按展开点标识符 / 符号名嵌入时统一使用 `$#(Expr)`（在 `quote[CodeKind.Expr] { $#(name) }` 中亦可构造一等展开点标识符代码片段）。
- **逗号列表展平、形参列表拼接与包展开零歧义区分**：逗号分隔的 AST 列表展开统一复用后缀 `...`（如 `foo($(exprs)..., 99)`、`[$(elems)...]`、`tuple[$(Ts)...]`、`template[$(tparams)...]`、`func $#("async_" + m.name)($(params)...) -> void`），按 `Expr` 静态类型确定性区分：
  - 当 `Expr` 为 `Code[CodeKind.Expr]` 的编译期序列（`slice` / `array` / 参数包）时，在 `quote` 构造期直接展平并入父 AST 列表节点（空序列自然省略，不残留孤立逗号）；
  - 在 `Param` / `LambdaParam` 位置，`$(Expr)...` 接受单个 `Code[CodeKind.Param]` 或其编译期序列并直接展平并入 `ParamList` / `NormalParamList` / `LambdaParamList`（按 `ParamList?` 产生式完整保留逐个形参名、显式类型标注含 `&T` / `&const T`、`forward` 修饰与默认值；展开入 `NormalParamList` 或 `LambdaParamList` 时禁止包含 C ABI 变参 `'...'`，展开入非模板函数、`LambdaParamList`、`InterfaceFuncDecl`、`AttributeDecl` 或 `DecoratorDecl` 时禁止包含 `forward` 转发形参；0 长度序列自然省略，不残留孤立逗号）；
  - 在 `TemplateParam` 位置，`$(Expr)...` 接受单个 `Code[CodeKind.TemplateParam]` 或其编译期序列并直接展平并入 `TemplateParamList`（按 `TemplateParamList?` 产生式保留模板形参名、类型、参数包与默认值，展开后仍受最多 1 个末尾参数包及重名校验约束；0 长度序列自然省略）；
  - 在表达式 / 类型实参列表位，当 `Expr` 为单个 `Code[CodeKind.Expr]` 时，替换内部节点并保留外层 `...` 供目标期包展开。
- **自定义分隔符折叠**：二元运算符等自定义分隔符折叠由 `comptime for` 构造，不在 `QuoteToken` 中引入独立分隔符语法。
- **语句槽位限制**：`Code[CodeKind.Stmt]`（`Stmt*`）仅允许在语句列表槽位（`Block` / `${ Stmt* }` / `ComptimeStmtBranch`）展开（其中 `ComptimeStmtBranch` 的 `${ Stmt* }` 与 `SpliceDecl` 均向当前外层作用域平铺展开，不引入词法块作用域），禁止在 `DeferStmt`（`defer SimpleStmt;`）、`InitExprHeader`（`if`/`switch` 前置初始化）或 `ForClassicHeader` 展开（需展开多条或声明语句时包进 `Block`）；文法层同样将 `ComptimeIfStmt`、`ComptimeForStmt`、`LabeledStmt` 与 `DeferStmt` 限定于语句列表 `Stmt`。
- **无逗号序列槽位**：无逗号序列槽位（`Stmt*` / `TopLevelDecl*` / `TypeMember*` / `InterfaceMember*`）的 `$(Expr);` 直接接受单个 `Code` 或 `Code` 序列并顺序展平。

### meta-reflect-comptime

**编译期反射 `typeInfo(T)` 与跨模块可见性** `[DONE]`

- **`typeInfo(T)` 完整元数据与核心结构**：`typeInfo(T)` 始终返回目标类型的完整编译期结构元数据（`IsComptimeOnly = true`），以便序列化等元编程工具检查完整布局或按需过滤私有成员：
  - `TypeKind` 为纯编译期标量 `enum`（`IsComptimeOnly = true`，成员覆盖 `Scalar`、`String`、`Struct`、`Class`、`Union`、`Enum`、`Interface`、`Array`、`Slice`、`MutSlice`、`Ptr`、`ConstPtr`、`Ref`、`ConstRef`、`Tuple`、`Nullable`、`Func`、`Opaque`、`Void` 等）；
  - `TypeInfo` 为纯编译期 `struct`（`IsComptimeOnly = true`），包含类型分类 `kind: TypeKind`、类型名 `name: string`、尺寸/对齐 `size: ?usize` / `align: ?usize`（不透明类型或无尺寸接口为 `null`）、直接基类 `baseType: ?type`、单层内层类型 `elemType: ?type`（`array` / `slice` / `mut_slice` / `*T` / `*const T` / `&T` / `&const T` / `?T` 专用）、定长数组长度 `arrayLen: ?usize`、接口列表切片 `interfaces: slice[type]`（对复合类型为该类型直接及传递实现的全部运行期接口，对 `TypeKind.Interface` 为其直接父接口）、字段切片 `fields: slice[FieldInfo]`、方法切片 `methods: slice[MethodInfo]`、元组元素类型切片 `tupleElems: slice[type]`、枚举判别定型类型 `tagType: ?type`（`TypeKind.Enum` 专用，按 [`type-enum-discriminant`](02-types-and-conversions.md#type-enum-discriminant) 决定：标注 `#[tag(IntType)]` 时为 `IntType`，仅 `#[repr("C")]` 时为目标平台 C ABI `enum` 默认整型，均未标注时为 `i64`）、枚举变体切片 `variants: slice[VariantInfo]` 与附着属性切片 `attrs: slice[AttrInfo]`；
  - `FieldInfo` 包含 `name: string`、`fieldType: type`、`offset: ?usize`（对具确定运行期布局的 `struct` / `class` / `union` 实例字段返回目标 ABI 字节偏移：`union` 恒为 `0`，`#[repr("C")]` / `#[packed]` 为确定目标 ABI 偏移，默认 `struct` 为编译器最终布局偏移；对 `static` 字段或无运行期布局的 `IsComptimeOnly` 类型为 `null`；类型布局尚未展开完成时反向查询按 [`meta-expand-order`](#meta-expand-order) 报循环展开错误）、`isPublic: bool`、`isConst: bool`、`isStatic: bool`、`hasDefault: bool`、`attrs: slice[AttrInfo]`；
  - `MethodInfo` 包含 `name: string`、`selfParam: ?ParamInfo`（`static` 方法为 `null`，实例方法承载接收者类型 `T` / `&T` / `&const T` 或 `&I` / `&const I`）、`params: slice[ParamInfo]`（非 `self` 形参）、`retType: type`、`isPublic: bool`、`isStatic: bool`、`isComptime: bool`、`isGeneric: bool`、`isAbstract: bool`、`isVirtual: bool`、`attrs: slice[AttrInfo]`；
  - `ParamInfo` 包含 `name: string`、`paramType: type`（引用形参直接承载 `&T` / `&const T`；`forward` 转发形参承载其声明的非引用值类型且 `isForward = true`）、`isForward: bool`、`hasDefault: bool`；
  - `VariantInfo` 包含 `name: string`、`discriminant: DiscriminantValue`、`attrs: slice[AttrInfo]`；
  - `DiscriminantValue` 为纯编译期 `struct`（`IsComptimeOnly = true`，包含 `isSigned: bool`、`signedVal: i64`、`unsignedVal: u64`），按所属 `enum` 的 `tagType` 符号性无损承载判别值——有符号 `tagType`（`i8`–`i64`、`isize`）置 `isSigned = true` 并符号扩展至 `signedVal`，无符号 `tagType`（`u8`–`u64`、`usize`）置 `isSigned = false` 并零扩展至 `unsignedVal`，确保 `#[tag(u64)]` 与 64 位 `#[tag(usize)]` 的全值域判别值均无溢出且不发生符号翻转；
  - `AttrInfo` 包含 `name: string`、`attrType: type`、`retention: AttrRetention` 及按类型查询已求值属性记录的方法。
- **动态成员访问可见性**：动态成员访问 `obj.$#(f)` 在静态语义检查时**依然严格遵守模块级 `private` 可见性边界**（见 [`basic-vis-default`](01-basic-concepts.md#basic-vis-default)）。
- **跨模块装饰器访问边界**：跨模块装饰器对被装饰类型私有成员的生成访问权限遵循 [`meta-quote-hygiene`](#meta-quote-hygiene)。

---

## 7. `Attribute` 统一机制与按需运行时反射

### attr-model

**内置属性与自定义属性统一契约** `[DONE]`

编译器内置属性与通过 `AttributeDecl` 定义的属性共用语法、解析与求值规则。内部处理流程见 [`arch-sema-attr-pipeline`](architecture.md#arch-sema-attr-pipeline)。

下表列出所有内置属性及其允许的目标和签名。属性名按 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved) 在模块顶层保留。

| 内置属性 | 允许目标（`MetaTarget`） | 签名与重复性 | 规范出处 / 语义说明 |
| :--- | :--- | :--- | :--- |
| `#[abi(...)]` | `TopLevelFunc`、`MemberFunc`（仅 `static`）、`LocalFunc`、`FuncType`、`Lambda` | `(name: string)`；`repeatable = false` | [`ffi-abi`](09-layout-and-ffi.md#ffi-abi)、[`ffi-c-variadic`](09-layout-and-ffi.md#ffi-c-variadic)（5 个合法 ABI 名与目标平台支持性分离校验，禁止静默忽略；禁与 `comptime` 共存） |
| `#[repr(...)]` | `Struct`、`Union`、`Enum` | `(kind: string)`（当前允许 `"C"`）；`repeatable = false` | [`layout-repr-c`](09-layout-and-ffi.md#layout-repr-c)、[`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag) |
| `#[packed]` | `Struct`、`Union` | 无参；`repeatable = false` | [`layout-packed`](09-layout-and-ffi.md#layout-packed)（可与 `#[repr("C")]` 组合，与 `#[align(...)]` 互斥） |
| `#[align(...)]` | `Struct`、`Class`、`Union`、`TopLevelVar`、`Field` | `(alignment: usize)`（须为目标支持的 2 的正整数次幂）；`repeatable = false` | [`layout-align`](09-layout-and-ffi.md#layout-align)（仅提升对齐，可与 `#[repr("C")]` 组合，与 `#[packed]` 互斥，禁用于 `comptime` / `#[linkImport]` 变量） |
| `#[tag(...)]` | `Enum` | `(intType: type)`；`repeatable = false` | [`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag)、[`type-enum-discriminant`](02-types-and-conversions.md#type-enum-discriminant) |
| `#[linkImport]` | `TopLevelFunc`、`TopLevelVar`、`Struct`、`Union` | `(symbol: ?string = null)`；`repeatable = false` | [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol)（标注于函数时须为无体 `func`；标注于 `struct`/`union` 时仅限无体不透明类型且省略符号名；显式传入空串 `""` 报错；与 `#[linkExport]`、`#[init]` 互斥） |
| `#[linkExport]` | `TopLevelFunc`、`TopLevelVar` | `(symbol: ?string = null)`；`repeatable = false` | [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol)（仅非泛型非 `comptime` 带体函数与运行期全局变量；显式传入空串 `""` 报错） |
| `#[override]` | `MemberFunc`（仅 `class` 虚方法） | 无参；`repeatable = false` | [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch) |
| `#[final]` | `Class`、`MemberFunc`（仅 `class` 虚方法） | 无参；`repeatable = false` | [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch) |
| `#[reflect]` | `Struct`、`Class`、`Union`、`Enum`、`Interface` | 无参；`repeatable = false` | [`reflect-runtime`](#reflect-runtime)（生成 `.rodata` `RuntimeTypeInfo`） |
| `#[inline]` | `AnyFunc`（仅带体函数）、`Lambda` | `(mode: string = "hint")`（允许 `"hint"` / `"always"` / `"never"`）；`repeatable = false` | 优化器内联提示；`#[inline("always")]` 禁止与 `#[cold]` 共存 |
| `#[cold]` | `AnyFunc`（仅带体函数）、`Lambda` | 无参；`repeatable = false` | 标记低频冷路径函数以辅助代码布局优化；禁止与 `#[inline("always")]` 共存 |
| `#[noreturn]` | `AnyFunc`、`Lambda` | 无参；`repeatable = false` | [`flow-noreturn`](05-expressions-and-flow.md#flow-noreturn)（返回类型须为 `void`，禁用于 `__init__` / `__deinit__` / `__copy__` 与 `#[init]`；允许标注于 `#[linkImport]` 原型与 `comptime func`；调用语句归属静态发散控制流） |
| `#[deprecated]` | `TopLevelDecl`、`TypeMember`、`InterfaceMember` | `(message: string = "")`；`repeatable = false` | 外部或内部引用已标注实体时触发静态废弃告警 |
| `#[allow(...)]` | `TopLevelDecl`、`Import`、`TypeMember`、`InterfaceMember`、`LocalDecl`（含声明级 `comptime if / for`、`ComptimeBlock` 与 `AttrSpliceDecl`） | 1 或多个裸 Lint 标识符；`repeatable = true` | 在对应声明作用域内（对编译期块与展开项覆盖其内部及展开产物）抑制指定静态诊断告警，不污染词法命名空间 |
| `#[init]` | `TopLevelFunc`（非泛型非 `comptime` 带体 `func() -> void`） | `(priority: i64 = 0)`；`repeatable = false` | [`basic-init-hook`](01-basic-concepts.md#basic-init-hook)、[`basic-init-order`](01-basic-concepts.md#basic-init-order) |
| `#[globalAllocator]` | `TopLevelVar`（非 `comptime` 非 `#[linkImport]` 运行期全局变量） | 无参；`repeatable = false` | [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete)（全程序至多 1 个，目标类型须实现 `alloc(&const self, size: usize, align: usize) -> ?*u8` 与 `free(&const self, ptr: *u8, size: usize, align: usize) -> void`，统一接管进程级堆分配） |
| `#[nonmovable]` | `Struct`、`Class`（禁止无体不透明类型） | 无参；`repeatable = false` | [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move)（标记 `IsNonMovable` 并递归传染，禁止 `move` / `swap` / 覆盖赋值与隐式按位拷贝，支持保证就地构造） |
| `#[mutable]` | `Field`（仅 `struct` / `class` 的 `var` 实例字段） | 无参；`repeatable = false` | [`place-const-value`](03-memory-and-ownership.md#place-const-value)（声明合法 `const` 内部可变字段，触发 `HasInteriorMut` 传染，禁止宿主放入 `.rodata` 并关闭只读常量优化） |

- **统一实参校验与省略括号**：
  - `AttributeDecl` 仅限模块顶层声明（禁止前置 `comptime`，见 [`basic-decl-context`](01-basic-concepts.md#basic-decl-context)），其形参列表在文法层已由 `NormalParamList` 排除 C ABI 裸 `'...'` 变参，并由语义层禁止使用引用类型（`&T` / `&const T`）与 `forward` 转发形参（即便带有 `TemplateHeader`）；
  - 统一执行路径解析、`target` 掩码检查、`repeatable` 重复性检查、位置 / 命名实参绑定与默认值补全，并将全部实参在编译期求值；
  - 当所有形参均有默认值或无参时，挂载点统一允许省略空括号写作 `#[Name]`；
  - 仅内置 `#[allow(...)]` 等 Lint 属性采用专用 Lint 名称解析，不污染全局命名空间。
- **求值时机**：文法上允许 `#[attribute]` 与 `@decorator` 在 `MetaPrefix` 中交错书写（模板声明中均置于 `TemplateHeader` 之后），但语义期声明上的全部属性求值必须**早于任何 `@decorator` 执行**，保证装饰器运行时已可查询目标及其字段上求值完毕的属性元数据。

### attr-meta-enums

**`AttributeDecl` / `DecoratorDecl` 元选项内置枚举** `[DONE]`

以下三个内置枚举的模块归属与消歧路径统一见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)，在 `MetaOption` 中统一采用全限定 `Enum.Variant` 写法：

- **`target = MetaTarget.<Variant>` 或 `[MetaTarget.<V1>, ...]`**：
  - `AttributeDecl` 与 `DecoratorDecl` 共用统一的 `MetaTarget` 内置枚举（成员采用 `UpperCamelCase`），权威成员清单如下：
    - **顶层 / 声明种类组**：`TopLevelDecl`、`Import`、`TopLevelVar`、`TopLevelFunc`、`Struct`、`Class`、`Union`、`Enum`、`Interface`、`TypeAlias`、`Extend`、`Attribute`、`Decorator`（其中 `Struct` / `Class` / `Union` / `Enum` / `Interface` / `TypeAlias` 用于 `attribute` 或静态校验型 `-> void` `decorator` 时按声明种类通配顶层、成员级与局部级声明；用于代码变换型 `decorator` 时严格限定模块顶层槽位 `Code[CodeKind.Decl]`）；
    - **成员组**：`TypeMember`、`Field`（涵盖实例字段与 `static` 字段）、`MemberFunc`、`EnumCase`、`MemberType`、`MemberTypeAlias`；
    - **接口组**：`InterfaceMember`、`InterfaceFunc`；
    - **函数 / 类型级**：`AnyFunc`（仅限 `attribute` 与静态校验型 `-> void` `decorator`，禁止用于代码变换型 `decorator`）、`FuncBody`、`FuncType`、`Lambda`；
    - **局部组**：`LocalDecl`、`LocalFunc`、`LocalType`、`LocalTypeAlias`（仅顶层全局变量 `TopLevelVar` 与类型成员字段 `Field` 允许挂载属性与装饰器，局部变量 `LocalVarDecl` 在文法层禁止挂载属性与装饰器）。
  - **允许目标子集校验**：语义层按声明种类分别校验允许的目标集合——`MetaTarget.Import`、`MetaTarget.EnumCase`、`MetaTarget.FuncType` 与 `MetaTarget.Lambda` **仅限 `attribute`**（对应文法中不接受 `Decorator*` 的语法位；其中挂载在 `FuncType` 上的自定义 `MetaTarget.FuncType` 属性不参与函数类型身份与等价判定，详见 [`ffi-abi`](09-layout-and-ffi.md#ffi-abi)）；`MetaTarget.FuncBody` **仅限 `decorator`**（且仅配合 `mode = DecoratorMode.Replace` 与 `Code[CodeKind.Stmt]`，见 [`meta-decorator-slots`](#meta-decorator-slots)）；其余目标均由 `attribute` 与 `decorator` 共用（变换装饰器仍须遵守 [`meta-decorator-slots`](#meta-decorator-slots) 的槽位一致约束）。
- **`mode = DecoratorMode.Append | DecoratorMode.Replace`**：
  - `DecoratorDecl` 的变换模式内置枚举（`Append` 保留原声明并追加，`Replace` 原地替换；静态校验型 `-> void` 装饰器省略 `mode`）。
- **`retention = AttrRetention.Comptime | AttrRetention.Runtime`**：
  - `AttributeDecl` 的保留期内置枚举（默认 `AttrRetention.Comptime`，避开关键字 `comptime` 并复用 `MetaOption ::= IDENTIFIER '=' Expr`）。

### attr-runtime-tag

**`retention = AttrRetention.Runtime` 运行期 Tag 值类型** `[DONE]`

- **`retention = AttrRetention.Comptime`（默认）**：
  - 生成的元数据记录类型为纯编译期类型（`IsComptimeOnly = true`，受 [`ct-only-types`](#ct-only-types) 传染规则约束）；
  - 允许 `type` / `Code[Kind]` 等编译期专属形参，不进入运行期二进制。
- **`retention = AttrRetention.Runtime`**：
  - 作为通用的**运行期 Tag 只读值类型**；
  - 在声明点（泛型属性则在实例化点；模板类型参数本身不占运行期字段）对所有形参执行**无条件类型级可物化检查**（严于 [`ct-materialize`](#ct-materialize) 对 `?T = null` 的值级放宽）：仅允许基础标量、`string`、静态只读 `slice[T]`、非 Ink `#[abi(...)]` 单槽裸函数指针、反射句柄 `RuntimeTypeInfo`、只读 `*const T`（指向只读静态常量的指针，含 `*const Interface`）、纯标量 `enum`，以及无用户 `__deinit__`、非 `IsNonMovable`、无 `#[mutable]`（`HasInteriorMut == false`）且全部内层类型 / 元素 / 字段均满足上述类型级条件的 `?T`、`array`、`tuple`、`struct`、`union`（`union` 同时须满足 [`mem-union-pod`](03-memory-and-ownership.md#mem-union-pod) 底层 POD 字段准入）；一律禁止 `IsComptimeOnly` 类型、`IsNonMovable` 类型、`HasInteriorMut` 类型、`class`、默认 Ink ABI 双槽 RAII `func(...) -> R`、引用类型 `&T` / `&const T`（含引用存在类型）、带用户 `__deinit__` 的 RAII `struct`、`mut_slice` 与可变裸指针 `*T` / `*Interface` 出现在形参类型或其内层（含 `?MyClass`、`?*T` 等）；挂载点求值时，若含裸函数指针则要求实参为无捕获静态函数值或 `null`，若含 `*const T` / `*const Interface` 则进一步要求实参满足 [`ct-materialize`](#ct-materialize) 的 `.rodata` 只读静态符号重定位条件（即指向运行期全局 `const` / `static const` / `#[linkImport] const`）或为 `null`；
  - 其生成的同名记录类型为**普通只读值类型 `struct`（`IsComptimeOnly = false`，继承所属 `AttributeDecl` 的可见性，泛型 `AttributeDecl` 同步生成对应泛型 `struct`，全部字段自动为 `public const`）**，不触发纯编译期传染；
  - 自动合成与 `AttributeDecl` 形参列表严格一致的成员构造器（**全部已声明属性形参——包括带默认值的 `const` 字段——均纳入构造器形参并保留对应默认值**，不受普通 `struct` `init-default-synth` 排除带默认值 `const` 字段的限制），允许用户代码在运行期按可见性以位置或命名实参手动构造、拷贝、作为参数 / 返回值或配合 `orelse` 提供默认 Tag；
  - 挂载点求值后的常量值可直接物化为 `.rodata` 静态常量。

### reflect-runtime

**`#[reflect]` 按需零膨胀运行期反射** `[DONE]`

`retention = AttrRetention.Runtime` Tag 与编译器内置 `#[reflect]` 属性正交解耦：

- **无 `#[reflect]` 亦可收集 Tag**：挂载在声明上的 `retention = AttrRetention.Runtime` Tag 不依赖 `#[reflect]` 即可被 `@decorator` 或 `comptime` 代码收集并物化至任意用户自定义运行期静态表（如命令表、路由表、校验规则表等）。
- **默认零反射元数据体积开销**：未标注 `#[reflect]` 且未被用户物化引用的普通类型，以及默认 `retention = AttrRetention.Comptime` 的属性，均**不生成字段/方法/Tag 反射元数据表**（仅实现 `interface` 或继承 `class` 的类型在 `.rodata` 保留用于动态分派、`is` / `dynCast` 与析构的紧凑虚表头部与封闭静态接口表）。
- **`#[reflect]` 显式开启完整运行期反射与查询入口**：
  - 标注 `#[reflect]` 的具体类型或具体/已实例化运行期 `interface` 在只读数据区自动生成静态反射元数据表，并通过内置不可变值句柄类型 **`RuntimeTypeInfo`**（单槽 `.rodata` 元数据指针句柄，`unmanaged`、非 FFI 安全、支持按规范类型同一性执行 `==` / `!=`，见 [`type-builtin-runtime`](02-types-and-conversions.md#type-builtin-runtime) 与 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)；生成时机与内部结构见 [`arch-sema-hir-hooks`](architecture.md#arch-sema-hir-hooks)）暴露只读查询方法（类型名、布局、字段/方法反射元数据、挂接的 `retention = AttrRetention.Runtime` 属性 Tag 常量表及受控读写/调用封装）；
  - `class` 与运行期存在类型（`&Interface` / `&const Interface` / `*Interface` / `*const Interface`）的 vtable 头部预留指向自身静态元数据表（`rtti_ptr`）与具体对象尺寸/对齐（`size`、`align`）的槽位，以支持多态对象（含 AOT 与 InkVM 跨层共享对象）的运行期动态反射、Tag 查询与自定义分配器布局查询；
  - **运行期反射与动态布局查询原语**（符号归属与消歧见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)）：
    - `runtimeTypeInfo(T) -> RuntimeTypeInfo`：编译期要求类型 `T`（具体类型或具体/已实例化 `interface`）已标注 `#[reflect]`（未标注直接报编译错误），返回 `T` 在 `.rodata` 中的不可变 `RuntimeTypeInfo` 句柄；支持在运行期与 `comptime` 上下文（含 `comptime const`、运行期全局变量 / 静态字段初始化器及 `retention = AttrRetention.Runtime` 属性挂载点）中求值，并按 [`ct-materialize`](#ct-materialize) 物化为指向该 `.rodata` 静态元数据符号的重定位项（编译期求值期间仅作静态句柄传递、按规范类型身份判定 `==` / `!=` 与跨期物化；编译期反射结构查询统一使用 `typeInfo(T)`）；
    - `runtimeTypeOf(obj) -> ?RuntimeTypeInfo`：接收多态 `class` 引用（`&const Base` / `&Base`）、多态类指针（`*const Base` / `*Base`）或运行期存在类型（`&const Interface` / `&Interface` / `*const Interface` / `*Interface`），经 vtable 头部槽位动态查询其实际运行期具体类型的 `RuntimeTypeInfo` 句柄（若该具体类型未标注 `#[reflect]` 则返回 `null`）；
    - `runtimeSizeOf(obj) -> usize` 与 `runtimeAlignOf(obj) -> usize`：接收多态 `class` 引用/指针或运行期存在类型（不要求标注 `#[reflect]`），经 vtable 头部 `size` / `align` 槽位动态返回底层实际具体对象的字节尺寸与对齐（配合 `(*p).__deinit__()` 与 `ptrData(p)` 支撑 Arena / Pool / SBO 等自定义分配器回收多态对象内存，见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism)）。
