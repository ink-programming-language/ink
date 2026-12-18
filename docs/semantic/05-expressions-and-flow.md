# 05. 运算符协议、可空运算、迭代与控制流 `[DONE]`

运算符的语法、优先级和结合性见[主文法](../Ink-grammar-Rules.bnf)。表达式分组不决定求值顺序，各操作的求值顺序索引见 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order)。

---

## 1. 运算符重载协议（`__*__`）

### op-protocol-table

**双下划线保留协议与脱糖规则** `[DONE]`

内置标量、字符串、原生指针、`array`/`slice`/`mut_slice`/`tuple` 与 `enum` 相等比较等内建运算由编译器原生处理（整数规则见 [`arith-int-wrapping`](02-types-and-conversions.md#arith-int-wrapping)–[`arith-int-shift`](02-types-and-conversions.md#arith-int-shift)）。用户复合类型（`struct` / `class` / `enum` / `union`）、`interface` 及可见 `extend` 通过实现双下划线保留协议方法支持运算符重载，语义层将其脱糖为常规方法调用：

- **禁止劫持内建运算、不可重载运算符与声明期签名校验**：
  - 用户不得在内置类型的扩展中声明 `__*__` 协议。内置类型的迭代和包含协议由 `std.core` 提供。`enum` 的主定义和扩展均禁止声明 `__eq__`。其转换协议见 [`op-cast-protocol`](#op-cast-protocol)。
  - **不可重载运算符**。普通赋值 `=`、逻辑运算 `&&`/`||`/`!`、取址 `&x`、成员访问 `.`、可选链 `?.`、空合并 `orelse`、类型测试 `is`/`!is` 及范围 `..`/`..=` 均不参与运算符重载。普通赋值何时调用[拷贝赋值协议 `__assign__`](03-memory-and-ownership.md#mem-copy-assign)由[写入规则](03-memory-and-ownership.md#mem-raii-assign)决定。
  - **声明期签名校验**。所有保留 `__*__` 协议方法的接收者、形参和返回类型均须符合本表与各节规定。签名违规在声明时报编译错误。泛型声明的非依赖部分在定义点检查，依赖部分按 [`gen-two-phase`](07-generics.md#gen-two-phase) 在实例化点检查。

**泛型与编译期方法**。除各协议另有规定外，协议方法沿用同一声明位置的普通方法规则，可用 `template[...]` 定义泛型并附加 `where`，也可声明为 `comptime func`。调用阶段见 [`ct-eval-forms`](08-comptime-and-metaprog.md#ct-eval-forms)。接口方法仍受 `InterfaceFuncDecl` 和 [`iface-class-ref-self`](06-oop-and-interfaces.md#iface-class-ref-self) 限制，类的方法分派见 [`class-dispatch-static`](06-oop-and-interfaces.md#class-dispatch-static) 和 [`class-inherit-vdispatch`](06-oop-and-interfaces.md#class-inherit-vdispatch)。

运算符脱糖后，按 [`gen-deduction`](07-generics.md#gen-deduction) 确定未显式给出的模板实参，按 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable) 至 [`call-overload-tiebreak`](04-calls-and-lifecycle.md#call-overload-tiebreak) 决议重载。

**二元协议的共同形参约束**。下表的二元算术、二元位运算、复合赋值、相等比较、顺序比较和成员包含协议在接收者之外必须恰有一个必选普通形参。成员包含协议用它接收 `x in c` 或 `x !in c` 中的 `x`，其余五类用它接收右操作数。仅允许按值 `T` 或只读引用 `&const T`，禁止可写引用 `&T`、`forward`、形参包、默认值和额外形参。`T` 可依赖模板参数，展开别名和代入模板实参后仍须满足上述限制。

| 运算符分类 | 语法形式 | 协议方法名 | 声明期签名与脱糖约定 |
| :--- | :--- | :--- | :--- |
| 二元算术 | `+` `-` `*` `/` `%` | `__add__` `__sub__` `__mul__` `__div__` `__mod__` | 接收者为 `&const self`，返回任意非 `void` 类型 |
| 二元位运算 | `&` `\|` `^` `<<` `>>` | `__bitand__` `__bitor__` `__bitxor__` `__shl__` `__shr__` | 同上 |
| 一元运算 | `+a` `-a` `~a` | `__pos__` `__neg__` `__bitnot__` | 单参 `&const self`（无额外形参），返回任意非 `void` 类型 |
| 解引用与 `.` 转发 | `*p` / `p.member` | `__deref__` | [签名与成员查找](#op-deref) |
| 复合赋值 | `+=` `-=` `*=` `/=` `%=` `&=` `\|=` `^=` `<<=` `>>=` | `__iadd__` `__isub__` `__imul__` `__idiv__` `__imod__` `__ibitand__` `__ibitor__` `__ibitxor__` `__ishl__` `__ishr__` | 接收者为 `&self`，返回 `void`。原地重载与回退见 [`op-compound-assign`](#op-compound-assign) |
| 相等比较 | `==` `!=` | `__eq__` | 接收者为 `&const self`，返回 `bool`。`!=` 自动脱糖为 `!a.__eq__(b)`。[判空](#op-builtin-eq-string)不调用 `__eq__` |
| 顺序比较 | `<` `<=` `>` `>=` | `__lt__` `__le__` `__gt__` `__ge__` | 四个独立协议方法的接收者均为 `&const self`，各自返回 `bool` |
| 成员包含 | `x in c` / `x !in c` | `__contains__` | 接收者为 `&const self`，返回 `bool`。`!in` 自动脱糖为 `!c.__contains__(x)`。两种写法均按 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order) 的二元运算顺序求值 |
| 下标访问 | `a[args...]` / `a[args...] = v` | `__getitem__` / `__setitem__` | [下标协议与写回](#op-index-protocol) |
| 成员调用（仿函数） | `f(args...)` / `f?.(args...)` | `__call__` | [签名与调用](#op-call) |
| 显式类型转换 | `cast[Target](x)` | `__cast__` / `__cast_from__` | [声明约束](#op-cast-protocol)、[查找与决议](02-types-and-conversions.md#conv-cast) |

#### op-deref

**解引用协议与成员转发**

`__deref__` 是实例方法，接收者为 `&self` 或 `&const self`，不能有其他形参（含默认形参）。可按 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 成对重载。返回类型只能为 `&T` 或 `&const T`，浅只读智能指针的 `&const self` 版本也可返回 `&T`。`*p` 的地点由[返回的引用类型](03-memory-and-ownership.md#place-category)决定。

- **单层自动解引用**。原生指针和实现 `__deref__` 的对象访问 `p.member`（含字段、方法、动态名和可选访问）时，先查找接收者自身、基类和可见扩展。存在任一可访问的同名成员就停止查找，即使重载不匹配。显式访问目标成员写作 `(*p).member`。
- 仅当上述查找未命中时，才转发到 `(*p).member`。原生指针与 `__deref__` 合计最多解引用一次，不能递归或叠加。`p[i]` 和 `p(...)` 不自动解引用。

#### op-index-protocol

**自定义下标的签名与写回**

- `__getitem__` 的接收者为 `&self` 或 `&const self`，可按接收者可变性重载。可以返回 `&V`、`&const V` 或 `V`，地点分类见 [`place-category`](03-memory-and-ownership.md#place-category)。浅可变视图的只读接收者也可返回 `&V`。按值读取可配合写入方法实现代理写入或插入。
- `__setitem__(&self, v, args...)` 返回 `void`。被赋的值 `v` 固定绑定到接收者后的第一个形参，下标实参依次绑定到其余形参，允许下标参数包位于末尾。
- 两个下标方法均可按 [`call-param-forward`](04-calls-and-lifecycle.md#call-param-forward) 声明 `forward` 形参。下标语法脱糖后满足转发形参的直接调用要求。
- 自定义下标允许零个、多个或参数包实参，如 `mat[r, c]`、`a[idxs...]`。普通和可选下标均禁止 `NamedArgument`，`[Name = Expr]` 只可作泛型实参。内置下标见 [`op-indexing-slicing`](#op-indexing-slicing)。

普通下标赋值的写入方法优先级和回退见 [`place-category`](03-memory-and-ownership.md#place-category)，求值顺序见 [`mem-raii-assign`](03-memory-and-ownership.md#mem-raii-assign)。复合赋值的读写顺序见 [`op-compound-assign`](#op-compound-assign)。

#### op-call

**仿函数协议**

- 允许在用户复合类型（`struct` / `class` / `enum` / `union`）、`interface` 及针对非内置类型的可见 `extend` 中定义为实例方法（禁止顶层、`static` 或局部函数声明）；支持 `&self`、`&const self` 及非可继承类型上的按值 `self`（支持按 [`basic-overload-dims`](01-basic-concepts.md#basic-overload-dims) 成对重载 `&self` 与 `&const self`）；
- `__call__` 可重载。调用时可使用默认实参、命名实参和参数包。分派方式遵循普通实例方法的规则。
- 调用目标表达式剥离外层分组括号后为 `self` 时，语义检查报错。`self(...)` 和 `(self)(...)` 均受此限制。调用当前对象的仿函数方法须写 `self.__call__(...)`。[构造委托](04-calls-and-lifecycle.md#init-definite)另有专用写法。
- 其余调用目标为该类型的值或引用（含 `&Interface` / `&const Interface`）时，`f(args...)` 脱糖为 `f.__call__(args...)`。经[原生指针](#op-deref)调用所指对象须写 `(*p)(args...)`。含无法推导模板参数的泛型 `__call__` 须显式写作 `f.__call__[R](args...)`，不与下标 `f[i]` 冲突。
- 实现 `__call__` 的自定义类型**不**经 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable) 隐式装箱转为 `func(...) -> R`，如需擦除须显式使用 `lambda` 包装。

#### op-cast-protocol

**显式类型转换协议的声明**

两种方法均须带体，不能指定 ABI。只允许在用户复合类型（`struct`、`class`、`enum`、`union`）的主定义及针对非 `enum` 用户复合类型的 `extend` 中声明。顶层、接口和局部块均不允许声明。

- `__cast__` 是泛型实例方法。模板头只能有一个无默认值的类型参数 `Target`，可附 `where`。仅接受 `&const self` 或不可继承类型的按值 `self`，返回类型必须是 `Target`。
- `__cast_from__` 是静态方法。允许重载、泛型和 `comptime`，泛型版本可用 `where` 和 `forward`。只接受一个必选普通形参，形式为按值 `S`、`&const S` 或 `forward v: S`。禁止默认值、形参包和可写引用。返回类型须为 `Self`。

内建转换的优先级、继承链查找、协议决议和隐式转换边界见 [`conv-cast`](02-types-and-conversions.md#conv-cast)。

### op-compound-assign

**复合赋值的单次求值语义与读取/写回顺序** `[DONE]`

原地方法的签名必须先通过 [`op-protocol-table`](#op-protocol-table) 检查，签名错误不会触发回退。例如在 `struct` 中声明 `func __iadd__(&self, rhs: &const Self) -> void {}` 合法。若将右参改为 `rhs: &Self` 或追加 `scale: i32 = 1`，即使存在可行的 `__add__`，也在声明时报编译错误。

`lhs op= rhs` 中的基址、成员路径、解引用和下标实参各求值一次。按以下顺序选择写回方式。

- **可写目标**。允许真实 `MutablePlace`（含返回 `&V` 的下标及其子成员），或直接作为赋值目标的自定义下标。禁止对只读地点、普通右值、忽略位、元组解构目标或按值下标结果的子成员执行复合赋值，见 [`place-category`](03-memory-and-ownership.md#place-category)。
  - **下标路径**。优先使用可行的 `__getitem__ → &V` 原地修改。否则须能读出按值 `V` 或可拷贝的 `&const V`，并能用 `__setitem__` 写回。
  - **重载回退**。未对齐地点的运算限制见 [`layout-packed`](09-layout-and-ffi.md#layout-packed)。按 [`call-overload-viable`](04-calls-and-lifecycle.md#call-overload-viable) 在目标类型上优先查找原地协议 `__iop__(&self, rhs)`。多个最佳可行重载报歧义错误。仅当不存在可行的 `__iop__` 重载时，才回退至对应的二元 `__op__(&const self, rhs)` 并写回结果。
  - **写回限制**。原地 `__iop__` 不要求目标 `MutablePlace` 可整体赋值。只有结果能按 [`mem-raii-assign`](03-memory-and-ownership.md#mem-raii-assign) 写回该地点时，才允许回退至 `__op__`。

**执行顺序**

1. 从左到右定位左侧。对顶层数组、切片或自定义下标，仅缓存基址与下标，推迟越界检查或 `__getitem__` 到步骤 3。`mut_slice` 缓存 `{ptr, len}`，右侧重绑定切片不改变写回位置。深层目标如 `c[k].x` 此时就完成定位，后续重分配导致悬垂的责任见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)。
2. 求值右侧一次。禁止移出已定位的目标所依托的局部绑定，见 [`mem-raii-assign`](03-memory-and-ownership.md#mem-raii-assign)。
3. 对顶层下标执行越界检查或调用一次 `__getitem__`，然后读取、运算并写回。

   - 真实可变地点直接在原槽位操作。优先执行内置标量运算或 `__iop__`，否则将二元运算结果按[普通赋值规则](03-memory-and-ownership.md#mem-raii-assign)写回。`string +=` 见 [`op-builtin-eq-string`](#op-builtin-eq-string)。
   - 对按值或只读引用下标，先读入 `tmp`（只读引用须拷贝）。对 `tmp` 应用同一运算规则，最后按[下标协议](#op-index-protocol)以 `move(tmp)` 为被赋的值写回。
   - 读写两次调用共用下标实参。可借用或隐式拷贝的键可重复使用。不可拷贝的右值键必须先由读取方只读借用，再由写入方移出。在读取时就按值消费该键会导致编译错误。

### op-nullable-ops

**布尔条件、短路与空合并** `[DONE]`

`if`、`IfExpr`、`while`、`do-while`、`for` 的条件和逻辑运算符（`&&`、`||`、`!`）的操作数都必须具有静态类型 `bool`。可空值不能直接用作条件，如 `if (x)`。`&&` 与 `||` 从左到右短路求值。

**空合并 `a orelse b`**

相关操作见[嵌套可空与内层借用](02-types-and-conversions.md#type-builtin-compound)、[`null` 转换](02-types-and-conversions.md#conv-implicit-nullable)、[判空](#op-builtin-eq-string)和[可选链](#op-optional-chain)。

左侧必须为 `?T` 或孤立 `null`。右侧仅在左侧为空时执行。除[静态发散表达式](#flow-noreturn)外，右侧不得为 `void`。结果为 `Rvalue`，不能赋值或绑定 `&T`。

- 左侧为孤立 `null` 时，表达式与 `b` 的类型和发散性相同。有期望类型就下推给 `b`，否则取其[默认定型](02-types-and-conversions.md#type-literal-default)结果。`null orelse null` 必须提供期望类型。
- 左侧为 `?T` 且非空时，按 [`mem-nullable-extract`](03-memory-and-ownership.md#mem-nullable-extract) 取出一层 `T`。

当左侧为 `?T` 时，按以下顺序决定结果类型，匹配允许 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 转换。

1. 有期望类型 `E` 时，解包后的 `T` 和非发散右侧都须满足 `E`，结果为 `E`。如 `x: ??i32`，`x orelse null` 可在期望类型下得到 `??i32` 或 `?i32`。
2. 无期望类型且右侧静态发散时，结果为 `T`。`opt orelse panic("missing")` 本身不会无条件发散。
3. 其余情况先以 `T` 检查右侧。匹配则返回 `T`，支持未定型数字和[省略参数类型的闭包](04-calls-and-lifecycle.md#closure-type-inference)。如 `x: ??U`，`var y = x orelse null;` 推导为 `?U`。
4. 仅当第 3 步不匹配时，以 `?T` 检查右侧。匹配则结果为 `?T`，否则报错。例如 `a: ?i32` 时 `a orelse (if (c) 1 else null)` 保留 `?i32`。

### op-optional-chain

**可选链的短路与结果类型** `[DONE]`

- `?.` 左侧须为 `?T`。每次只解包一层，支持成员（含动态名）、普通或泛型方法、函数或闭包调用和下标访问。`?.[idx]` 只表示下标，限制见 [`op-index-protocol`](#op-index-protocol)。
- 在同一个 `PostfixExpr` 中，任一 `?.` 遇到 `null` 就跳过该步及后续全部后缀、实参和下标求值。括号终止传播，外部后缀作用于括号内的完整结果。
- 中间结果为 `?U` 时，普通 `.` 可访问 [`?U` 自身的方法](02-types-and-conversions.md#type-builtin-compound)和可见扩展。访问内层 `U` 的成员、调用或下标须再次使用 `?.`。例如 `h: ?Holder` 且 `Holder.pos: ?Point` 时，`h?.pos.asPtr()` 合法，读取坐标写 `h?.pos?.x`。对 `x: ??U`，可先用 [`orelse`](#op-nullable-ops) 或 [`checkCast[?U](x)`](02-types-and-conversions.md#conv-checkcast) 取出 `?U`。

| 写法 | 求值与限制 |
| --- | --- |
| `a?.m(arg())`、`a?.b.c(arg())` | `a` 为空则跳过 `arg()`。同链可借用不可拷贝的可调用字段 |
| `(a?.m)(arg())` | 括号外不能直接调用可空值。若 `m` 是方法，禁止独立取值。若为可拷贝的函数字段，可写 `(a?.m)?.(arg())` |
| `fn?.(arg())` | `fn` 为空则跳过 `arg()`。支持可空的 `func`、`func_ptr`、闭包或实现 [`__call__`](#op-call) 的对象 |
| `a?.[idx()]` | `a` 为空则跳过 `idx()` |

**结果类型**

只对链的末步结果做以下转换。

1. 若末步为引用，先按 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy) 拷贝所指值。目标不可隐式拷贝或为裸接口时，须在链内继续访问或改用指针借用。
2. 已可空的结果保持原层数（含 `??U`），其他非 `void` 值 `U` 包装为 `?U`。
3. `void` 保持为 `void`，仅可用于 [`type-void`](02-types-and-conversions.md#type-void) 允许的上下文。禁止绑定到变量、接入 `orelse` 或追加后缀。

**地点与可变性**

整条链的结果恒为 `Rvalue`。链内各步的地点分类见 [`place-category`](03-memory-and-ownership.md#place-category)，对齐要求见 [`layout-packed`](09-layout-and-ffi.md#layout-packed)。

链内调用实例方法时，先按 [`op-deref`](#op-deref) 查找成员，以最终接收者进行[重载决议及后置校验](04-calls-and-lifecycle.md#call-overload-viable)。根据该接收者的地点和所有权按 [`call-param-class-self`](04-calls-and-lifecycle.md#call-param-class-self) 绑定 `self`。

- 仅当按值 `self` 直接取自本步解包的载荷时，才以 `?.` 左侧的可空表达式为源，按 [`mem-nullable-extract`](03-memory-and-ownership.md#mem-nullable-extract) 取值。
- 本步解包后再经自动解引用、字段或下标访问时，以该访问结果为接收者。临时宿主的部分移出见 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move)。

| 操作 | 示例与前提 | 判断 |
| :--- | :--- | :--- |
| 给链的结果赋值、传给 `&T` 或取地址 | `a?.b = v;`、`a?.[i] += 1;`、`&a?.b` | 均禁止 |
| 可空指针成员访问 | `p?.addr()`、`p?.mutPos()`、`d?.draw()` | 单槽指针的内置成员见 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)，接口指针取表见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism) |
| 通过可空切片下标访问元素 | `s?.[i].mutPos()`、`s?.[i].readX()` | 按解包后的切片类型判定[元素的地点](03-memory-and-ownership.md#place-category) |
| 在可变可空左值上原地调用 `&self` | `p?.mutPos()`、`h.pos?.mutPos()` | 若实参求值或被调方经别名[清空或重建载荷](03-memory-and-ownership.md#mem-nullable-update)导致接收者的借用失效，属 UB，见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract) |
| 末步按值读取字段、元组分量或数组元素 | `p?.x`、`t?.[0]`、`a?.[i]` | 左值须能[隐式拷贝](03-memory-and-ownership.md#mem-struct-copy)，临时宿主见 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move) |
| 显式析构 | `opt?.__deinit__()` | 限制见 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate) |

```ink
struct Point {
    public var x: f32;
    public var y: f32;
    public func mutPos(&self) -> void { self.x = 10.0; }
    public func readX(&const self) -> f32 { return self.x; }
}

class Holder {
    public var pos: ?Point = null;
    public var raw: ?*Point = null;
    public var onClick: ?func() -> void = null;
}

func optionalChainDemo(h: &Holder) -> void {
    var p: ?Point = Point(x = 1.0, y = 2.0);
    p?.mutPos();                                     // OK: MutablePlace 零拷贝原地修改
    _ = p?.readX();                                  // OK: 零拷贝只读绑定

    h.pos?.mutPos();                                 // OK: 可变字段内联解包原地调用 &self
    _ = h.pos?.readX();                              // OK: 只读调用
    h.raw?.mutPos();                                 // OK: ?*Point 单层自动解引用调用
    h.onClick?.();                                   // OK: 判空后直接借用调用可空函数值
    // p?.x = 3.0;                                   // Error: 整条可选链结果为 Rvalue，禁止赋值
}

func readOptionalPos(h: &const ?Holder) -> ?f32 {
    _ = h?.pos.asPtr();    // 在 ?Point 上查询槽位
    // _ = h?.pos.x;       // Error: ?Point 本身没有 x
    return h?.pos?.x;      // 解包 Point 后访问 x
}

#[noncopyable] struct Item {
    func consume(self) -> void {}
}

func takeItem(v: ?Item, p: ?*Item) -> void {
    // v?.consume();         // 编译错误，左值载荷不可拷贝
    move(v)?.consume();      // 非空时移出 Item
    // move(p)?.consume();   // 编译错误，自动解引用得到 Item 左值，不能拷贝
}
```

### op-builtin-eq-string

**字符串拼接、格式化和内置比较** `[DONE]`

**字符串拼接**

仅当左侧类型展开别名后为 `string` 时，`+` 才应用此规则。结果为 `string` 右值。`i + "_ITEM"` 对内置数值报错，须写 `i.toString() + "_ITEM"` 或 `"" + i + "_ITEM"`。

1. 独立检查右侧，不下推 `string` 期望类型。未定型数字按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型，孤立 `null` 和 `void` 表达式报错。
2. 右侧为 `string` 时直接拼接。其他类型须能调用 `rhs.toString()`，结果类型须为 `string`。此规则不引入隐式转换。
3. 在右侧静态类型的主定义、继承方法、接口和[可见扩展](06-oop-and-interfaces.md#extend-methods)中查找 `toString`，按选中的普通实例方法分派。普通引用按目标类型查找。原生指针和实现 `__deref__` 的智能指针均不自动解引用，拼接所指对象须写 `"v=" + (*ptr)`。
4. 只保留接收者为 `&const self` 的候选，按[零实参重载决议](04-calls-and-lifecycle.md#call-overload-viable)选出唯一可访问方法，额外形参均须有默认值。接收者须满足[只读引用绑定](04-calls-and-lifecycle.md#call-param-const-ref)和[对齐要求](09-layout-and-ffi.md#layout-packed)。模板中依赖实参的调用在实例化时检查。

按 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order) 求值两侧并完成所需的 `toString()` 调用，即使结果为空串也不省略这些操作。分配结果缓冲前，以两串的 UTF-8 字节数 `L`、`R` 和[字符串长度上限](09-layout-and-ffi.md#layout-pointer-abi) `M` 检查 `L <= M - R`。不满足时按 [`allocBuffer` 容量超限](03-memory-and-ownership.md#mem-new-delete)处理。运行期结果的存储与释放见 [`type-string`](02-types-and-conversions.md#type-string)。

`"ITEM_" + 1 + 2` 左结合得到 `"ITEM_12"`，`"ITEM_" + (1 + 2)` 得到 `"ITEM_3"`。`comptime` 可执行拼接和用户 `toString()`，结果可[物化](08-comptime-and-metaprog.md#ct-materialize)，也可构造名称，如 `$#("ITEM_" + i)`。

`s += rhs` 按[复合赋值](#op-compound-assign)对目标位置与右值各求值一次，按上述规则生成新串。真实可变地点按[普通赋值](03-memory-and-ownership.md#mem-raii-assign)写回。自定义下标按其写回协议处理。`string` 本身禁止整数下标 `s[i]`，按字节或标量访问见[字符串视图](02-types-and-conversions.md#type-string)。

**默认格式**

`std.core` 只为以下内置类型提供默认实现。运行期和编译期的结果相同，不受区域设置影响。

| 类型 | 格式 |
| --- | --- |
| 整数 | 十进制 ASCII，负数以 `-` 开头，无正号、前导零或分隔符。零写作 `"0"` |
| `bool` | `"true"` 或 `"false"` |
| `char` | 单个 Unicode 标量的 UTF-8 编码 |
| `string` | 按[字符串拷贝规则](02-types-and-conversions.md#type-string)返回副本 |
| `f32`、`f64` | 按下列规则选择十进制值和记法 |

浮点特殊值 `NaN`、正无穷、负无穷分别写作 `"NaN"`、`"inf"`、`"-inf"`。保留零的符号，输出 `"0.0"` 或 `"-0.0"`。

对非零有限值 `x`，先选取可无损往返的最短十进制表示，再选择记法。

1. 保留 `x` 的符号，将候选的绝对值写成 `m × 10^e`，其中 `m` 是不以零结尾的正整数，`e` 是整数。只保留按 [`conv-implicit-literal`](02-types-and-conversions.md#conv-implicit-literal) 从十进制直接舍入到 `x` 的原类型后能恢复相同位模式的候选。
2. 先选 `m` 的十进制位数最少的候选。若有多个，选与 `x` 的精确数学值距离最近的候选。若仍有两个等距候选，选 `m` 为偶数的一个。
3. 原值满足 `1e-4 <= |x| < 1e16` 时用定点表示，整数值保留一位小数，如 `"1.0"`。其他非零有限值用科学记数法，小数点放在首位有效数字之后，只有一位有效数字时省略小数点。指数以小写 `e` 引出，无正号和前导零，如 `"1e-5"`、`"1.5e20"`。只补记法所需的零，这些零不计入有效位数。

例如 `cast[f32](131072.125)` 的两个最短候选 `131072.12` 和 `131072.13` 都能往返，距离均为 `0.005`，因此 `toString()` 返回 `"131072.12"`。

**内置相等比较**

两侧均为非可空原生数据指针时，`==` 按 [`op-pointer-composite`](#op-pointer-composite) 统一类型。其他情形要求两侧同类型，或一侧可[隐式转换](02-types-and-conversions.md#conv-implicit)为另一侧类型，例如 `mut_slice[T]` 与 `slice[T]`、`?T` 与 `T`。有可空操作数时先按完整类型匹配，不剥去 `?` 来推导复合指针类型。`!=` 是 `==` 的逻辑非。未定型数字的比较见 [`conv-implicit-literal`](02-types-and-conversions.md#conv-implicit-literal)，浮点 `NaN` 见 [`arith-float`](02-types-and-conversions.md#arith-float)。

| 类型 | 判等条件 |
| --- | --- |
| 整数、浮点、`bool`、`char`、`enum` | 比较标量值。枚举（含内置元枚举和 [`TypeKind`](10-reflection.md#reflect-type-kind)）比较判别值 |
| `string` | UTF-8 字节内容相同 |
| 原生数据指针 | 比较数据地址。接口指针只比较 `data_ptr`。运行期跨不相关的指针类型可显式比较 `ptrAddr(p) == ptrAddr(q)`。编译期比较限制见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)，逻辑槽位判等见 [`ct-slot-addressing`](08-comptime-and-metaprog.md#ct-slot-addressing) |
| `func_ptr`、非 Ink ABI 的 `func` | 同类型函数指针比较代码地址。类型身份见 [`ffi-abi`](09-layout-and-ffi.md#ffi-abi)，编译期比较限制见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) |
| `?T` | 与 `null` 比较只判空，左右对称。两可空值均空时相等，仅一方为空时不等，均非空时比较内层值 |
| `tuple`、`array`、`slice`、`mut_slice` | 切片先比长度，再与其他序列一样从左到右逐项比较，首次不等即停止 |
| 编译期 `type` | 按 [`ffi-type-key`](09-layout-and-ffi.md#ffi-type-key) 比较规范类型身份 |
| 五种运行期反射句柄 | 同种句柄按 [`reflect-identity`](10-reflection.md#reflect-identity) 判等。不同种类的句柄之间比较报编译错误 |

- `null == null`、非可空类型与 `null` 比较均报错。`?T` 总能判空。自动提供 `?T == ?T`、`?T == T` 和 `T == ?T` 的前提是两个只读 `T` 左值能合法判等。若 `T` 显式定义精确接收 `?T` 的 `__eq__`，`t == opt` 优先使用该重载。
- 逐项比较也要求对应元素能作为两个只读左值判等。内层值和元素均按常规调用规则传参。`__eq__(&const self, rhs: &const Self)` 可直接借用，`rhs: Self` 仍须通过[拷贝检查](04-calls-and-lifecycle.md#call-overload-viable)。例如不可拷贝的 `Task` 只提供按值右参时，两个 `?Task` 不能互相比较，但仍可分别与 `null` 比较。
- 除上述内置反射句柄外，`struct`、`class`、`union` 无默认判等，可显式实现 `__eq__`。`union` 没有运行期判别位，禁止默认按位比较。
- 普通引用按目标类型判等。接口引用和默认 Ink ABI 的双槽函数值无默认判等。比较对象地址可写 `&a == &b` 或 `ptrAddr(&a) == ptrAddr(&b)`。

**内置顺序比较**

`<`、`<=`、`>`、`>=` 仅支持整数、浮点、`char`（Unicode 码点）、`string`（UTF-8 字典序）以及能按 [`op-pointer-composite`](#op-pointer-composite) 统一类型的非可空单槽原生数据指针。未定型数字的比较见 [`conv-implicit-literal`](02-types-and-conversions.md#conv-implicit-literal)，浮点 `NaN` 见 [`arith-float`](02-types-and-conversions.md#arith-float)。其他类型须有适用的[顺序比较协议](#op-protocol-table)。

运行期指针按原始地址全序比较，等价于比较 `ptrAddr` 的结果，允许跨分配比较。`comptime` 禁止比较[不同分配来源](08-comptime-and-metaprog.md#ct-materialize)的指针顺序。逻辑槽位的顺序比较见 [`ct-slot-addressing`](08-comptime-and-metaprog.md#ct-slot-addressing)。

```ink
struct ItemId {
    public const code: i32;
    public func toString(&const self) -> string {
        return "ID#" + self.code;             // OK: string + i32 经结构化 toString 脱糖
    }
}

func stringConcatDemo(i: i32, opt: ?i32) -> string {
    var s: string = "ITEM_" + i;              // OK: 脱糖为 "ITEM_" + i.toString()
    s += "_";                                 // OK: string + string 直连快路径
    s += ItemId(code = i);                    // OK: 自定义 struct 提供 toString()
    const a: string = "ITEM_" + 1 + 2;        // OK: 左结合 -> ("ITEM_" + 1) + 2 == "ITEM_12"
    const b: string = "ITEM_" + (1 + 2);      // OK: 括号内先求 comptime_int(3)，落地 i64 -> "ITEM_3"
    // const bad1: string = i + "_ITEM";      // Error: 仅单向支持 string + rhs，内置整型 + 不接受 string
    // const bad2: string = "OPT_" + opt;     // Error: ?i32 未默认提供 toString
    // const bad3: string = i;                // Error: conv-implicit 禁止 i32 隐式转换为 string
    _ = (a, b, opt);
    return s;
}
```

#### op-pointer-composite

**内置比较的复合指针类型**

两侧都是非可空原生数据指针时，`==`、`!=` 和内置顺序比较共用以下规则确定比较类型。

1. 展开别名，分别取两侧最外层 `*` 或 `*const` 所指的类型 `S`、`T`。两者相同则选该类型。若二者在任一方向上构成 [`conv-implicit-polymorphic`](02-types-and-conversions.md#conv-implicit-polymorphic) 所列的来源和目标，则选其中的目标类型。其余组合报编译错误，不搜索共同基类或共同接口。
2. 设选定的类型为 `U`。任一侧最外层只读时，比较类型为 `*const U`，否则为 `*U`。不递归合并内层指针的限定。
3. 两侧各自按 [`conv-implicit-composition`](02-types-and-conversions.md#conv-implicit-composition) 的阶段 1 转到比较类型。任一侧不能在这一步完成转换就报编译错误。该类型只用于本次比较。

下表给出运行期表达式 `p == q` 和 `p < q` 的类型检查结果。`Derived` 和 `Sibling` 是 `Base` 的两个直接派生类，`Derived` 实现接口 `I`。

| `p` 的类型 | `q` 的类型 | `p == q` | `p < q` |
| --- | --- | --- | --- |
| `*Derived` | `*Base` | 按 `*Base` 比较 | 按 `*Base` 比较 |
| `*const Derived` | `*Base` | 按 `*const Base` 比较 | 按 `*const Base` 比较 |
| `*const Derived` | `*I` | 按 `*const I` 比较 | 编译错误 |
| `*Derived` | `*Sibling` | 编译错误 | 编译错误 |
| `**Derived` | `*const *Derived` | 按 `*const *Derived` 比较 | 按 `*const *Derived` 比较 |
| `**Derived` | `**const Derived` | 编译错误 | 编译错误 |
| `?*Derived` | `?*const Base` | 按 `?*const Base` 比较 | 编译错误 |
| `?*const Derived` | `?*Base` | 编译错误 | 编译错误 |

### op-comparison-query

**比较运算查询** `[DONE]`

[`std.builtin` 的比较查询原语](01-basic-concepts.md#basic-prelude-reserved)接受一个编译期 `type` 值 `T`，返回编译期 `bool`。`hasEq(T)`、`hasLt(T)`、`hasLe(T)`、`hasGt(T)`、`hasGe(T)` 分别检查 `a == b`、`a < b`、`a <= b`、`a > b`、`a >= b`。结果可直接用于 `where`、`comptime if` 和运行期表达式。

1. 在查询所在作用域，按普通泛型函数代入 `T` 后的两个形参 `a: &const T`、`b: &const T` 检查表达式。若[引用类型](02-types-and-conversions.md#type-builtin-compound)不成立，返回 `false`。检查所用的[调用阶段](08-comptime-and-metaprog.md#ct-eval-forms)由该[实例签名](08-comptime-and-metaprog.md#ct-only-types)决定，模板内的扩展查找见 [`extend-methods`](06-oop-and-interfaces.md#extend-methods)。
2. 按[内置比较](#op-builtin-eq-string)或[运算符协议](#op-protocol-table)检查。表达式合法则返回 `true`。没有可用运算、重载歧义或[传参及拷贝检查](04-calls-and-lifecycle.md#call-overload-viable)失败均返回 `false`。
3. 查询不构造操作数，不执行比较，也不为此实例化所选比较方法的函数体。解析签名和求解约束仍须报告[硬错误](07-generics.md#gen-two-phase)。查询结果的循环依赖按[编译期常量的环检测规则](01-basic-concepts.md#basic-decl-order)处理。

例如，`hasLt(i32)` 和 `hasEq(type)` 均为 `true`。若运行期类型 `T` 只提供 `comptime func __lt__`，则 `hasLt(T)` 为 `false`。`hasLt(*i32)` 为 `true`，具体指针值在编译期能否比较仍受 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 限制。

### op-indexing-slicing

**数组 / 切片 / 元组下标、越界陷阱与 `Range` 6 族切片语义** `[DONE]`

以下规则适用于 `array[T, N]`、`slice[T]`、`mut_slice[T]` 和 `tuple[T0, ...]`。范围类型见 [`type-builtin-range`](02-types-and-conversions.md#type-builtin-range)。下标访问的对齐状态与切片限制见 [`layout-packed`](09-layout-and-ffi.md#layout-packed)。

- **元组编译期下标（`t[idx]` / `t?.[idx]`）**
  - `idx` 必须是小于元组长度的编译期 `usize` 常量表达式。未定型整数表达式（如 `t[0]`、`t[1 + 1]`）自动定型为 `usize`。可用满足条件的 `comptime for` 迭代变量（如 `t[i]`）。运行期变量、负值或越界下标均报编译错误。
  - 第 `idx` 项的类型 `T_idx` 在编译期确定。分量的地点分类见 [`place-category`](03-memory-and-ownership.md#place-category)，引用的浅绑定见 [`place-const-ref-view`](03-memory-and-ownership.md#place-const-ref-view)，临时元组的部分移出见 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move)。
  - 支持嵌套下标 `t[0][1]`。可空元组的 `t?.[idx]` 和 `t?.[0][1]` 见 [`op-optional-chain`](#op-optional-chain)。元组不支持 `Range` 切片。

- **单元素下标（`seq[idx]`）**：
  - **下标类型严格仅限 `usize`**：禁止隐式将有符号整型或其他宽度无符号整型用作下标（未定型整数表达式如 `arr[0]`、`arr[1 + 2]` 经 [`conv-implicit-literal`](02-types-and-conversions.md#conv-implicit-literal) 自动定型为 `usize`，负值或超界表达式如 `arr[-1]`、`arr[1 - 2]` 在编译期直接报范围错误）；
  - 地点与部分移出分别见 [`place-category`](03-memory-and-ownership.md#place-category) 和 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move)。
  - **确定性越界检查**：运行期校验 `idx < len`，越界触发**确定性运行期陷阱**（底层映射见 [`arch-sema-target`](architecture.md#arch-sema-target)）；显式 `comptime` 求值上下文下越界报**编译错误**；普通运行期表达式中的常量越界下标遵循 [`arith-comptime-vs-fold`](02-types-and-conversions.md#arith-comptime-vs-fold) 的 as-if 原则（允许发静态告警，保留运行期陷阱，不得阻断静态不可达分支）。显式绕过下标检查可用下述 [`getUnchecked`](#op-index-unchecked) 或[原生指针](02-types-and-conversions.md#type-builtin-compound)。
- **`Range` 6 族切片（`seq[range]`）**：
  - **范围端点类型**。范围中出现的端点必须为 `usize`。直接写在下标中的 `RangeExpr` 按 [`type-builtin-range`](02-types-and-conversions.md#type-builtin-range) 定型。例如，`arr[1..3]` 合法。先写 `const r = 1..3;` 则按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 得到 `Range[i64]`，`arr[r]` 报编译错误。
  - **结果类型**。数组按 [`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr) 的范围下标列确定结果，底层数组寿命见 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)。对 `slice[T]` 或 `mut_slice[T]` 再切片时保持原切片类型。
  - **6 族范围边界条件与越界陷阱**（设原容器长度为 `L`）：
    - `a..b`：要求 `a <= b && b <= L`（`a == L && b == L` 合法，产出空切片）；
    - `a..=b`：要求 `a <= b && b < L`（直接以 `b < L` 判定，避免 `b == usize.MAX` 时 `b + 1` 溢出）；
    - `a..`：等价于 `a..L`，要求 `a <= L`；
    - `..b`：等价于 `0..b`，要求 `b <= L`；
    - `..=b`：等价于 `0..=b`，要求 `b < L`；
    - `..`：等价于 `0..L`，恒合法；
    - 违反任一条件（含 `a > b` 倒置范围）在运行期触发**确定性运行期陷阱**，`comptime` 求值下直接报**编译错误**。

#### op-index-unchecked

**数组与切片的无检查元素借用**

`std.core` 用 Ink 扩展方法调用[内部下标操作](architecture.md#arch-sema-core-items)。`getUnchecked` 按普通方法规则绑定接收者，返回原元素的引用，不拷贝、移出或延长元素寿命。

| 扩展目标 | 方法签名 |
| --- | --- |
| `array[T, N]` | `getUnchecked(&self, i: usize) -> &T`、`getUnchecked(&const self, i: usize) -> &const T` |
| `slice[T]` | `getUnchecked(&const self, i: usize) -> &const T` |
| `mut_slice[T]` | `getUnchecked(&const self, i: usize) -> &T`，遵循[浅可变视图](03-memory-and-ownership.md#place-const-ref-view)规则 |

调用者须保证 `i` 小于当前数组或切片的长度，且元素存活、已初始化并满足[引用对齐](09-layout-and-ffi.md#layout-packed)要求。运行期省略下标边界检查，越界借用属 [UB](03-memory-and-ownership.md#escape-ub-contract)。[编译期求值](08-comptime-and-metaprog.md#ct-materialize)实际执行调用时仍检查这些前提，违反时报编译错误。静态类型和引用绑定检查不受影响。

例如 `a` 为已初始化的 `array[i32, 8]`，`const s = a[2..4];` 后，`s.getUnchecked(1)` 借用 `a[3]`。`s.getUnchecked(2)` 已越过当前视图，即使 `a[4]` 仍在底层分配内也不合法。

### op-collection-literal

**集合字面量的类型推导与构造** `[DONE]`

**目标类型**

[主文法](../Ink-grammar-Rules.bnf)的 `CollectionLiteral` 按下表选择构造方式。有期望类型时，先展开 [`using` 别名](02-types-and-conversions.md#type-alias-using)。若结果为[合法的单层可空类型](02-types-and-conversions.md#type-builtin-compound) `?U`（`U` 不可空），以 `U` 为目标类型 `T`，构造后按 [`conv-implicit-nullable`](02-types-and-conversions.md#conv-implicit-nullable) 包装一层。其余情况直接以展开结果为 `T`，不剥离 `??U`。

目标为数组或切片时只用内置规则。表中未匹配的目标类型均报编译错误。

| 形态 | 无期望类型 | 有目标类型 `T` |
| --- | --- | --- |
| 空列表 `[]` | 编译错误，无法推导元素类型 | `array[Elem, 0]` 产出空数组，其他长度报错。`slice` 和 `mut_slice` 直接产出[空切片](02-types-and-conversions.md#type-builtin-compound)。列表协议以容量 `0` 构造 |
| 空字典 `[:]` | 编译错误，无法推导键和值的类型 | 仅字典协议，以容量 `0` 构造 |
| 重复序列 `[v; N]` | 将 `v` 的[定型结果](02-types-and-conversions.md#type-literal-default)作为 `Elem`，推导 `array[Elem, N]` | 数组、只读切片或列表协议。`mut_slice` 不接受重复序列，即使 `N == 0` |
| 非空列表 `[1, 2]` | 推导定长数组 | 内置数组、只读切片或列表协议 |
| 字典 `["k": v]` | 推导标准库 `Map[K, V]` | 字典协议 |
| 纯展开 `[s1..., s2...]` | 按下述顺序判定 | `array`、`slice` 或只满足列表协议时按列表处理。`mut_slice` 不接受纯展开，即使总长度为零。只满足字典协议时按字典处理。同时满足两种协议时报歧义错误 |

协议只对具体目标类型生效，包括泛型实例化后确定的类型。不能从协议反推 `List[U]` 中未定的 `U`。

**展开与类型推导**

普通项和展开项可交错。先按 [`meta-quote-splice`](08-comptime-and-metaprog.md#meta-quote-splice) 拼入表达式片段，再检查所得集合中的展开项。若 `pat...` 的模式包含可见的形参包、模板值参数包或闭包捕获值包，优先按 [`gen-packs-and-value-params`](07-generics.md#gen-packs-and-value-params) 展开为 `packLen(...)` 个普通项。仅当模式不含参数包时才将其作为数组或可迭代容器展开。

无期望类型的纯展开按以下顺序判定。

1. 全部来源都是定长数组或编译期参数包，且不含满足字典协议的类型时，推导定长数组。元素是二元组的数组也适用。
2. 至少一个源的静态类型同时满足字典协议和按值迭代协议，且迭代元素为二元组时，若其余来源也能按值迭代出二元组或为二元组参数包，推导 `Map[K, V]`。
3. 其余情况报编译错误，如直接展开运行期变长的 `slice` 或 `List`，或混排字典与非二元组数组。

- 定长数组展开按源数组的静态元素类型参与推导和转换检查，即使数组长度为零。空参数包不提供元素类型。
- 无期望类型时，将普通元素与展开项一起按 [`branch-unify`](#branch-unify) 统一为数组元素类型。只有空参数包时无法推导，报编译错误。字典按同一规则分别推导 `K` 和 `V`，输入包括普通键值对和所有展开项的二元组。默认使用[标准库桥接](02-types-and-conversions.md#type-stdlib-bridge)指定的 `Map[K, V]`，不受局部同名声明影响，按字典协议构造。
- 有目标类型时，按目标元素类型或键值类型逐项双向检查，包括展开项的元素或二元组的键和值，允许 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 转换。

例如，设 `a: array[i32, 0]`、`b: array[bool, 0]`。无期望类型时，`[a..., a...]` 推导为 `array[i32, 0]`，`[a..., 1]` 推导为 `array[i32, 1]`。`[a..., b...]` 和 `[b..., 1]` 因元素类型无法统一而报编译错误。`const c: array[i32, 0] = [b...];` 也报编译错误，`bool` 不能隐式转换为 `i32`。

**长度、容量与内置构造**

列表、字典和纯展开按下表累加编译期 `usize` 长度或构造器容量下界 `cap`。求和溢出报[编译错误](02-types-and-conversions.md#arith-comptime-vs-fold)。

| 项 | 内置数组或只读切片的长度 | 列表或字典协议的 `cap` |
| --- | --- | --- |
| 普通元素 | `1` | `1` |
| 普通键值对 | 不适用 | `1` |
| 定长数组展开 | 数组长度 | 数组长度 |
| 参数包展开 | 包长 | 包长 |
| 其他按值可迭代源展开（含 `slice`、`mut_slice`） | 编译错误 | `0` |

**内置数组与切片**

- 指定数组长度时，总长度不符报编译错误。
- 按源码顺序求值并拼接，零长数组的展开表达式也求值一次。持久左值数组要求元素可隐式拷贝。右值数组如 `[move(arr)...]` 逐项按 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move) 处理。
- 除空列表 `[]` 外，目标为 `slice[Elem]` 时先构造数组，再按 [`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr) 转换，重复序列也适用。底层数组寿命见 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)，顶层物化时的提升见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。

**构造器协议**

目标类型 `T` 和构造器类型 `B` 通过主定义或当前可见的 `extend` 提供下列[保留方法](01-basic-concepts.md#basic-decl-context)，无需声明 `interface`。每个方法须可访问、唯一、非泛型且无重载。

| 所属类型 | 列表协议 | 字典协议 |
| --- | --- | --- |
| `T` | `static func __list_builder__(capacity: usize) -> B` | `static func __map_builder__(capacity: usize) -> B` |
| `B` | `func __list_push__(&self, value: Elem) -> void` | `func __map_insert__(&self, key: K, value: V) -> void` |
| `B` | `func __list_finish__(&self) -> T` | `func __map_finish__(&self) -> T` |

`value` 和 `key` 各自可按值或按 `&const` 接收。其底层类型确定 `Elem`、`K` 和 `V`。构造器可用 `struct` 或 `class`，包括可继承的类，实例方法均用 `&self`。

1. 按协议执行 `var __b = T.__list_builder__(cap);` 或 `var __b = T.__map_builder__(cap);`。
2. 从左到右处理各项，每项只求值一次。
   - 普通元素调用 `__b.__list_push__(e)`。普通键值对先检查并求值 `k`，再检查并求值 `v`，调用 `__b.__map_insert__(k, v)`。参数包按包序逐项处理，字典要求每项为二元组，解构后插入。
   - 容器展开项按 [`iter-for-in`](#iter-for-in) 执行按值迭代。列表用 `for (__item in s)` 逐项推入，字典用 `for ((__k, __v) in m)` 解构二元组后插入。迭代所得各项按对应形参传递，`&const` 形参只读借用，按值形参用 `move` 传入。
3. 调用 `__b.__list_finish__()` 或 `__b.__map_finish__()`，得到类型为 `T` 的 `Rvalue`。`[]` 和 `[:]` 跳过第 2 步。

标准库 `Map` 和常规字典实现按插入顺序用后出现的值覆盖重复键的旧值。可变集合可用自身作构造器，完成时可按 [`swap` 的约束](03-memory-and-ownership.md#mem-raii-move)与空容器交换。可继承的类只能交换符合条件的内部字段。不可变集合用独立的可变 `struct` 构造器，在完成时冻结并返回结果。

**重复序列 `[v; N]`**

`N` 须为编译期 `usize` 常量，指定内置数组的长度或列表协议的 `cap`。列表协议在上文第 2 步处理重复序列。

以 `Elem` 为期望类型检查 `v`。求值字面量时，`v` 只求值一次，保留其[地点分类](03-memory-and-ownership.md#place-category)。左值只定位一次，各次操作使用同一地点，不预先创建副本。列表按 `&const` 接收时，先依 [`call-param-const-ref`](04-calls-and-lifecycle.md#call-param-const-ref) 判定能否直接绑定。需要[隐式转换](02-types-and-conversions.md#conv-implicit)时只转换一次，以转换结果为来源。

`N == 0` 时仍求值 `v`，不初始化元素，也不调用 `__list_push__`。若结果是独立的临时对象，立即析构该对象。其余临时对象的寿命见 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)。

`N > 0` 时，内置数组按下标递增初始化元素，列表依次调用 `N` 次 `__list_push__`。多次拷贝或借用右值时，各次操作使用同一个临时对象。下表统计全部元素初始化或传参的操作，求值 `v`、隐式转换及协议方法体内的操作另计。

| 条件 | 操作 |
| --- | --- |
| `N == 1`，内置数组或列表按值接收 | 直接初始化唯一的元素或按值形参。左值[拷贝](03-memory-and-ownership.md#mem-struct-copy)一次，右值按 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move) 处理。若列表按值接收且 `Elem` 为 `IsNonMovable`，报编译错误 |
| `N >= 2`，内置数组或列表按值接收 | 从同一来源逐次[拷贝构造](03-memory-and-ownership.md#mem-struct-copy) `N` 次，最后一次也不移出来源 |
| `N > 0`，列表按 `&const` 接收 | 每次调用只读借用同一对象，共 `N` 次，传参不拷贝也不移动 |

例如，设 `x` 是已初始化、可移动但不可拷贝的 `Elem` 局部变量。各例独立。构造内置数组时，`[x; 0]` 保留 `x`，`[move(x); 0]` 移出 `x` 并立即析构移出的值，`[x; 1]` 因需要拷贝而报编译错误。若列表按 `&const Elem` 接收，`[x; 2]` 合法，两次调用都借用 `x`。

协议调用和循环的编译期求值与跨期物化见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)，脱糖与常量段合并见 [`arch-sema-core-items`](architecture.md#arch-sema-core-items)。

下例假设已导入 `List[T]` 和 `Map[K, V]`。`T` 可移动，`List[T]` 可整体交换，提供静态方法 `withCapacity(usize) -> List[T]` 和实例方法 `push(&self, value: T) -> void`。

```ink
// MyList 是可继承的类。完成构造时只交换内部存储。
template[T: type]
public class MyList {
    private var storage: List[T];

    public func __construct__(&self, capacity: usize) -> void {
        self.storage = List[T].withCapacity(capacity);
    }
    public static func __list_builder__(capacity: usize) -> MyList[T] {
        return MyList[T](capacity);
    }
    public func __list_push__(&self, value: T) -> void {
        self.storage.push(move(value));
    }
    public func __list_finish__(&self) -> MyList[T] {
        var out = MyList[T](0);
        std.core.swap(self.storage, out.storage);
        return out;
    }
}

// FrozenList 用独立的构造器收集元素，完成后把结果交给只读字段。
template[T: type]
public struct FrozenListBuilder {
    var buf: MyList[T];

    public func __list_push__(&self, value: T) -> void {
        self.buf.__list_push__(move(value));
    }
    public func __list_finish__(&self) -> FrozenList[T] {
        return FrozenList[T](items = self.buf.__list_finish__());
    }
}

template[T: type]
public struct FrozenList {
    private const items: MyList[T];

    public static func __list_builder__(capacity: usize) -> FrozenListBuilder[T] {
        return FrozenListBuilder[T](buf = MyList[T](capacity));
    }
}

func literalDemo(xs: slice[i32], extra: Map[string, i32]) -> void {
    const a: MyList[i32] = [1, xs..., 4];             // OK: 按 1、xs 的各元素、4 的顺序推入
    const b: FrozenList[i32] = [10, 20];              // OK: 经 FrozenListBuilder 构造并冻结
    const m1 = ["a": 1, "b": 2];                      // OK: 无期望类型默认推导为 Map[string, i64]
    const m2: Map[string, i32] = [:];                 // OK: 调用 __map_builder__(0) 后直接调用 __map_finish__()
    const m3 = ["a": 1, extra...];                    // OK: 未定型 1 按 extra 的 i32 定型，默认绑定 Map[string, i32]
    _ = (move(a), move(b), move(m1), move(m2), move(m3));
}
```

### op-type-test-is

**类型测试运算符 `is` / `!is`（运行期与编译期双模语义）** `[DONE]`

`expr is TargetType` 返回 `bool`，`!is` 对该结果取反。先区分左侧是编译期类型值还是待测试的对象。

**运行期值**

右侧不可为引用类型。左侧不能是孤立的 `null`，未定型数字先按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型。除下述可空规则外，静态可达性和非空对象的动态匹配按 [`conv-dyncast`](02-types-and-conversions.md#conv-dyncast) 判定。匹配时 `is` 返回 `true`，不匹配时返回 `false`。

| 左侧 | 判定对象与示例 |
| --- | --- |
| 按值的具体对象 | 动态类型等于静态类型 |
| 类引用或解引用类指针得到的地点 | 测试类或接口，如 `obj is Derived`、`(*p) is Derived` |
| 接口引用或解引用接口指针得到的地点 | 测试具体实现、子接口或其他接口，如 `obj is Impl`、`(*p) is OtherIface` |
| 类指针或接口指针 | 以指针类型为目标，测试所指对象，如 `p is *Derived`、`p is *const I` 或 `p is *OtherIface` |

上述类或接口的可写和只读[地点](03-memory-and-ownership.md#place-category)均直接测试原对象，不触发按值拷贝。构造期间的对象就绪要求与析构期间的虚表回退分别见 [`init-complete`](04-calls-and-lifecycle.md#init-complete) 和 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)。只读指针不能测试可写指针目标。对 `opt: ?T` 按下列顺序判定。

1. 目标恰为 `?T` 时结果恒为 `true`，包括空值。
2. 其他目标至多剥离一层。`T` 非可空时可测试 `T` 或其可达的多态目标。对 `??W` 只可额外测试 `?W`，不能直接测试 `W`。
3. 测试内层类型时，外层为空返回 `false`，非空则对所含值应用上面的规则。

**编译期类型值**

`T is U` 在下列任一条件下为真，否则为假。

- 两个类型[身份相同](09-layout-and-ffi.md#ffi-type-key)。
- `U` 是类，`T` 派生自 `U`。
- `U` 是具体接口，`T` 直接或间接实现、继承该接口。

此判定不穿透指针、引用或可空包装。例如 `Derived is Base` 为真时，`*Derived is *Base` 仍为假。结构化能力检查见 [`gen-two-phase`](07-generics.md#gen-two-phase)。

---

## 2. 循环控制流与 `for-in` 迭代协议

### iter-for-in

**结构化 `for-in` 迭代脱糖协议与循环绑定类型推导顺序** `[DONE]`

普通 `for (binding in expr)` 按绑定形式选择结构化协议，无需名义接口。`expr` 只求值一次，不对原生指针或 `__deref__` 对象自动解引用。需要迭代指向的对象时写 `for (x in *ptr)`。

**源与迭代器寿命**。求值源表达式产生的全部语句级临时对象（含 `makeList().asSlice()` 中的临时容器）活到整个循环退出。退出时先销毁迭代器，再按 [`drop-order`](04-calls-and-lifecycle.md#drop-order) 清理源临时对象。循环前按下表绑定源引用并构造迭代器，每轮调用迭代器的 `__next__(&self)`。返回 `null` 结束循环，非空时只解包一层。

| 绑定 | 源方法 | `__next__` 返回类型 | 当轮处理 |
| --- | --- | --- | --- |
| `x`、`var x`、`const x` 或元组解构 | `__iter__(&const self)` | `?Item` | 按 [`mem-nullable-extract`](03-memory-and-ownership.md#mem-nullable-extract) 从 `__next__()` 返回的右值取出 `Item`，初始化当轮独立槽位 |
| `&const x`、`x: &const T` | `__iter_ref__(&const self)` | `?*const Item` | 解引用已解包的指针，绑定只读引用 |
| `&x`、`x: &T` | `__iter_mut__(&self)`，浅可变视图也可用 `&const self` | `?*Item` | 解引用已解包的指针，绑定可写引用 |

- 源方法及迭代器方法必须可访问。`&self` 要求源为 `MutablePlace`。`&const self` 也接受只读左值和右值。容器扩容或释放导致引用悬垂时见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)。
- 按值迭代省略 `var` / `const` 等同于写 `const`，元组解构也适用。具名值绑定默认为 [`ConstPlace`](03-memory-and-ownership.md#place-category)，显式写 `var` 时为 `MutablePlace`，给它赋值只修改当轮副本。解构保留的引用分量见 [`basic-scope-shadow`](01-basic-concepts.md#basic-scope-shadow)。
- 引用迭代只接受一个绑定名（可用 `_`），禁止 `var` 或元组解构。显式类型前可写 `const`。引用迭代本身不复制元素。
- 进入循环体前清理匿名忽略位和匿名剩余项持有的值。离开当轮时先清理循环体，再销毁当轮绑定。各阶段的清理顺序见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)。

**内置迭代协议**

`std.core` 为 `array[T, N]`、`slice[T]` 和 `mut_slice[T]` 提供 `__iter_ref__`。只有 `T` 可隐式拷贝时才提供 `__iter__`。可写数组通过 `&self`、`mut_slice` 通过 `&const self` 提供 `__iter_mut__`，只读 `slice` 不提供。范围的可迭代条件见 [`type-builtin-range`](02-types-and-conversions.md#type-builtin-range)。

```ink
func addOne(x: i32) -> i32 { return x + 1; }
func twice(x: i32) -> i32 { return x * 2; }

func runSteps() -> i32 {
    const steps: array[func_ptr(i32) -> i32, 2] = [addOne, twice];
    var value: i32 = 3;
    for (step in steps) { value = step(value); }
    return value; // 先加一再乘二，返回 8
}
```

**绑定类型推导**

按值标注写在整个绑定后，如 `for ((a, b): tuple[i32, u8] in expr)`，禁止在解构内分项标注。普通 `for-in` 按所选协议中迭代器的 `__next__` 返回类型确定 `Item`。`comptime for` 共用下表的源类型推导和字面量类型下推规则，路径选择、取项和绑定检查见 [`ct-for`](08-comptime-and-metaprog.md#ct-for)。

| 绑定 | 对迭代源的处理 |
| --- | --- |
| 省略类型 | 独立推导源类型，按 `Item` 绑定。例如 `for (i in 0..10)` 的源为 `Range[i64]`，`i` 为 `i64` |
| 显式引用类型 | 独立推导源类型，解包并解引用后，按[可写引用](04-calls-and-lifecycle.md#call-param-ref)或[只读引用](04-calls-and-lifecycle.md#call-param-const-ref)检查绑定 |
| 按值标注 `ElemE` | 只对下列字面量源下推类型。其余源（含变量、切片、调用和自定义容器）独立推导，不反推泛型实参。均须检查 `Item` 能否[隐式转换](02-types-and-conversions.md#conv-implicit)为 `ElemE` |

剥离源表达式的外层括号后，按以下两种情况处理。

1. 有下界的 `a..b`、`a..=b` 或 `a..`。展开别名后，若 `ElemE` 为单层可空 `?U`，取 `U` 为目标，否则取 `ElemE`。目标为可迭代的内置整数或 `char` 时，用它定型各端点并检查常量范围。已有不同具体数值类型的端点须[显式转换](02-types-and-conversions.md#conv-numeric-explicit)。
2. 数组列表、重复字面量 `[v; N]`、纯定长数组或值参数包展开 `[s1..., s2...]`。下推 `ElemE` 并按[集合字面量](#op-collection-literal)构造 `array[ElemE, N]`。`[]` 构造零长数组，循环执行零轮。`["k": v]` 和 `[:]` 属于字典，不适用该规则。

下例假设 `Derived` 继承 `Base`，`arr` 至少有五个元素。

```ink
func forInTypingDemo(arr: mut_slice[i32], derivedPtrs: slice[*const Derived]) -> void {
    // for (x in arr) { x = 1; }                       // 编译错误，x 是只读值绑定
    for (var x in arr) { x = 1; }                      // 只修改当轮副本
    for (&x in arr) { x = 1; }                         // 写回 arr 的对应元素

    for (i: i32 in 0..10) { _ = i; }                   // OK: 下推 i32，0..10 定型为 Range[i32]
    for (i: usize in 0..5) { arr[i] = 0; }             // OK: 下推 usize，0..5 定型为 Range[usize]，可直接下标
    for (i: ?i32 in 0..4) { _ = i; }                   // OK: 剥离单层 ? 下推 i32，产出 Range[i32] 后单层包装为 ?i32
    for (i: u8 in 0..=255) { _ = i; }                  // OK: RangeInclusive[u8] 安全遍历至 u8.MAX
    for (x: i32 in [1, 2, 3]) { _ = x; }               // OK: 下推 i32 构造 array[i32, 3]
    for ((a, b): tuple[i32, u8] in [(1, 2), (3, 4)]) { _ = (a, b); } // OK: 下推 tuple[i32, u8]
    for (p: *const Base in derivedPtrs) { _ = p; }     // OK: 非字面量源正向推导 Item = *const Derived，按 conv-implicit 向上转型为 *const Base

    // for (i: u8 in 0..256) {}                        // Error: 256 超出 u8 范围（应写作 0..=255）
    // for (i: i32 in cast[i64](0)..10) {}             // Error: 端点已有具体类型 i64，禁止隐式窄化为 i32
    const r = 0..10;                                   // 无期望类型，于本语句落地为 Range[i64]
    // for (i: i32 in r) {}                            // Error: r 为变量源，正向得 Item = i64，禁止隐式窄化为 i32
    _ = r;
}
```

### flow-for-classic

**运行期循环、跳转与静态发散** `[DONE]`

**经典 `for` 的执行顺序**

1. **初始化**。进入循环头作用域，执行一次 `ForClassicInit`，允许为空。与分支头共用 [`flow-if-init`](#flow-if-init) 的初始化顺序和临时寿命规则。
2. **条件**。在循环头作用域求值 `bool` 条件，省略时为 `true`。判定结束即销毁条件临时对象。条件为假则清理循环头并退出，不执行循环体或步进。
3. **循环体**。每轮进入独立作用域。正常落出或 `continue` 到本循环时，先按 [`drop-order`](04-calls-and-lifecycle.md#drop-order) 清理至本轮循环体（含本轮），再执行本循环步进。`break`、`return` 或跳到外层时，清理范围包括被退出循环的循环头，跳过这些循环的步进。跳转边界见 [`drop-defer-control`](04-calls-and-lifecycle.md#drop-defer-control)。
4. **步进**。回到循环头作用域，从左到右执行各 `SimpleStmt`，每条结束时清理其临时对象。步进可为空，随后回到条件判定。

**循环头绑定**

- 头部声明从各自初始化项结束起可见，作用域覆盖后续初始化项、条件、循环体和步进。体内可遮蔽头部名称，条件和步进均看不到循环体内声明的绑定。
- 每个头部绑定在整个循环内共用一个槽位。`lambda[i]` 捕获构造闭包时的值，`lambda[&i]` 和 `lambda[&const i]` 借用该槽位，退出循环后引用失效。`for-in` 的逐轮绑定见 [`iter-for-in`](#iter-for-in)。
- 局部首次初始化见 [`mem-raii-assign`](03-memory-and-ownership.md#mem-raii-assign)。循环头或外层的无初值 `const` 禁止在可重复执行的循环体或步进中赋值，体内声明的 `const` 可每轮初始化一次。回边移动检查见 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move)。

**静态不可落出**

以下两类循环静态不可落出，其后的同块语句不可达。函数和闭包的返回路径检查见 [`flow-noreturn`](#flow-noreturn)。

1. 经典 `for` 省略条件，或 `for`、`while`、`do-while` 条件是字面量 `true`（允许括号），且均无靶向本循环的可达 `break`。不折叠 `while (1 == 1)` 等一般条件。
2. `do-while` 的循环体自身不可落出，且无靶向本循环的可达 `break` 或 `continue`。

无副作用的无限循环语义为确定性不终止。优化器不得删除或假设它必然终止。

- **`while`、`do-while` 与带标签语句（`LabeledStmt`）补充规则**：
  - `while (cond) Block`：每轮先求值严格为 `bool` 的 `cond`（其产生的临时右值止于该次判定结束、进入 `Block` 之前），为 `true` 时进入独立词法 `Block`；`continue` 清理本轮 `Block` 后跳回 `cond`；
  - `do Block while (cond);` 每轮先执行 `Block`。正常落出或靶向本循环的 `continue` 均先按 [`drop-order`](04-calls-and-lifecycle.md#drop-order) 清理并退出当轮 `Block`，再求值严格为 `bool` 的 `cond`。`cond` 不可引用 `Block` 内声明的局部变量，其临时右值止于该次判定结束。
  - `LabeledStmt` 的标签名称空间与重名检查见 [`basic-namespace-single`](01-basic-concepts.md#basic-namespace-single)。

```ink
func classicForOrderDemo() -> i32 {
    var trace: i32 = 0;
    outer: for (var i: i32 = 0, j: i32 = 10; i < 3; i += 1, j -= 1) {
        defer trace += i * 10;             // 每轮离开 Block 时先于步进 (i += 1, j -= 1) 按 LIFO 执行
        if (i == 1) {
            continue;                      // 先执行 defer (此时 i 仍为 1)，再执行步进 (i = 2, j = 8)
        }
        for (var k: i32 = 0; k < 2; k += 1) {
            if (i == 2 && k == 0) {
                continue outer;            // 跳过内层 k += 1，先清理外层 defer (i == 2)，再执行外层步进 (i = 3, j = 7)
            }
            trace += j;
        }
    }
    // _ = i;                              // Error: flow-for-classic（循环头变量 i 不泄漏至循环外）
    return trace;                          // i=0: 10+10+0=20；i=1: +10=30；i=2: +20=50
}

func findFirstPositive(xs: slice[i32]) -> i32 {
    for (var i: usize = 0; ; i += 1) {     // 无靶向 break，末尾无需补 return
        if (i == xs.len()) { return 0; }
        if (xs[i] > 0) {
            return xs[i];
        }
    }
}

func waitUntilReady(opt: ?i32, hasFallback: func() -> bool) -> i32 {
    if (opt != null) {
        return checkCast[i32](opt) + 1;
    }
    while (true) {                         // 无靶向 break，循环后无需补 return
        if (hasFallback()) {
            return 0;
        }
    }
}
```

---

## 3. 条件、分支与静态发散控制流

### flow-if-init

**分支头和经典循环头的初始化与寿命** `[DONE]`

`IfStmt`、`SwitchStmt` 的 `StmtInit` 和经典 `for` 的 `ForClassicInit` 共用以下规则。

- 每个头部引入独立词法作用域。进入时执行一次初始化。`VarDecl` 的绑定按 [`basic-scope-shadow`](01-basic-concepts.md#basic-scope-shadow) 从左到右生效。`SimpleStmtList` 各语句依次执行。
- 局部只读引用的临时对象延寿见 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)，忽略位和匿名剩余项的析构见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)。其余临时对象在各初始化项或简单语句结束时销毁。
- 例如 `if (const r: &const Guard = Guard(); r.ok()) { use(r); }` 中，`Guard` 活到整个条件链退出。`if (var _ = guard(), b = observe(); b) {}` 在 `observe()` 后、判定 `b` 前销毁忽略项。

**分支头的作用域**

- `if` 和 `elif` 的 `bool` 条件在初始化后求值，条件临时在判定结束时销毁。绑定在本分支和后续整个条件链中可见。仅当前序条件均为假时才进入下一个 `elif` 的嵌套头部作用域，允许遮蔽前序同名绑定。
- `switch` 的头部绑定在判别表达式及全部分支内可见。判别临时的寿命见 [`flow-switch`](#flow-switch)。
- 正常结束或提前跳出时，按 [`drop-order`](04-calls-and-lifecycle.md#drop-order) 清理激活的分支体和已进入的各头部作用域。头部绑定均不泄漏到语句之外。

下例假设 `Circle` 和 `Rect` 继承 `Shape`，公开字段 `radius` 和 `width` 以及 `readCode()` 的返回值均为 `i32`。

```ink
func ifSwitchInitDemo(shape: *const Shape) -> i32 {
    if (const c = dynCast[*const Circle](shape); c != null) {
        return checkCast[*const Circle](c).radius;     // c 仅存活于本 if/elif/else 链，显式 checkCast 解包
    } elif (const r = dynCast[*const Rect](shape); r != null) {
        return checkCast[*const Rect](r).width;        // 后续 elif 可独立声明前置绑定
    } else {
        _ = c;                                         // OK: 前序 c 在后续 elif/else 链中可见
    }

    switch (const code = readCode(); code) {
        case 0: { return 100; }
        default: { return code; }                      // OK: code 在所有分支中可见，退出 switch 时析构
    }
}
```

### flow-switch

**`switch` 常量分支、范围匹配与穷举性** `[DONE]`

运行期与编译期均适用。前置初始化见 [`flow-if-init`](#flow-if-init)。

- **判别表达式（Scrutinee）单次求值与允许类型**：
  - 若省略 `StmtInit` 或初始化正常完成，则对判别表达式 `expr` 求值一次。判别表达式的语句级临时对象活到整个 `switch` 退出，先于 `StmtInit` 绑定清理。两者各自的清理顺序见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)。
  - `expr` 经透明 `using` 别名与引用剥离后的静态类型 `T` 仅允许以下 5 类离散类型（未定型整数表达式按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型为 `i64`；禁止浮点 `f32`/`f64`、原生指针、`?T`、`struct`/`class`/`union` 与数组/切片）：
    1. 全部内置整数类型（`i8`–`i64`、`u8`–`u64`、`isize`、`usize`）；
    2. `char`；
    3. `bool`；
    4. 全部纯标量 `enum`；
    5. `string`（按 UTF-8 字节内容精确常量匹配）。
- **`case` 常量项、范围匹配与无重叠约束**：
  - `SwitchCaseItem` 的单值和范围的两个端点都必须是[展开期常量](08-comptime-and-metaprog.md#ct-expansion-constant)。每次展开 `switch` 时确定这些值，据此检查重叠和穷举性。例如，在 `comptime func` 中，形参 `x: i32` 可用于 `switch (x)`，但 `case x:` 和 `case 0..x:` 都在展开时报编译错误。
  - **单值**。以判别类型 `T` 为期望类型做双向检查。未定型整数按 `T` 定型并校验范围，例如 `T` 为 `u8` 时可写 `case 0, 255:`。
  - **允许的范围形态**。剥去外层括号后，范围项必须直接写成 `RangeExpr` 中的 `a..b`（含左端，不含右端）或 `a..=b`（含两端）。禁止缺上界的 `a..`、缺下界的 `..b` 和 `..=b`、无界的 `..`，也不能用 `Range[T]` 类型的 `comptime const` 变量代替。
  - **端点类型**。仅当 `T` 为内置整数类型或 `char` 时允许范围项。两个端点都以 `T` 为期望类型做双向检查。`bool`、`enum` 和 `string` 只能用单值。
  - **空范围诊断**。`a..b` 要求 `a < b`，`a..=b` 要求 `a <= b`。范围为空或端点倒置时报编译错误。
  - **严格禁止重复与重叠**：同一 `switch` 内任意两个 `case` 项（含单值与范围，跨同一分支或不同分支）不得覆盖相同值，违者报重复/重叠 `case` 编译错误；
  - **`default` 分支**。同一 `switch` 出现多条 `default:` 报编译错误。`default:` 可出现于任意位置（推荐置于末尾），仅在所有 `case` 均未命中时进入。若 `case` 已覆盖 `T` 的完整值域，额外的 `default` 合法但静态不可达，其中的 `break` 也不可达。编译器可对此分支发出告警。
- **无隐式贯穿、独立块作用域与 `break` / `continue` 靶向**：
  - 每个 `case` / `default` 分支体为独立词法 `Block`，**无 C 风格隐式贯穿（No Fallthrough）**。正常落出分支体时直接退出整个 `switch`。正常落出和跳转时均按 [`drop-order`](04-calls-and-lifecycle.md#drop-order) 清理退出的作用域。
  - **无标签 `break;`** 退出最内层封闭的循环或 `switch`。
  - **无标签 `continue;`**：**跳过 `switch`**，继续最内层封闭循环（若无封闭循环则报编译错误）；
  - **带标签 `break label;` / `continue label;`**：`break label;` 允许跳出外层循环或带标签的外层 `switch`（`label: switch (...)`）；`continue label;` **禁止**靶向 `switch` 标签（须靶向循环标签）；
  - 离开 `switch` 或其分支体时的跨 `LocalFuncDecl` / `LambdaExpr` / `DeferStmt` 限制同 [`drop-defer-control`](04-calls-and-lifecycle.md#drop-defer-control)，与 `comptime for` 的交互见 [`ct-for`](08-comptime-and-metaprog.md#ct-for)。
- **穷举性检查与静态发散（不可落出）**：
  - **`enum` 强制穷举**：当 `T` 为 `enum` 且未写出 `default:` 时，所有 `case` 必须覆盖该 `enum` 的**全部已声明变体**（漏列任意变体直接报非穷举编译错误；0 变体空枚举 `enum Empty {}` 的 `switch (e) {}` 天然穷举；若仅需处理部分变体，显式写出 `default: {}`）；其他类型（整数、`char`、`bool`、`string`）允许省略 `default:`（未命中任何 `case` 时跳过整个 `switch`）；
  - **静态穷举**。有 `default:` 分支，或所有 `case` 合起来覆盖了 `T` 的完整有限值域，即 `enum` 的全部变体、`bool` 的 `true` 与 `false`、内置整数的 `[T.MIN, T.MAX]` 或 `char` 的全部 Unicode 标量值。`char` 可用连续闭区间 `'\u0000'..='\U0010FFFF'` 或分段 `'\u0000'..='\uD7FF'` 与 `'\uE000'..='\U0010FFFF'` 覆盖完整值域。
  - **静态不可落出判定**。按 [`flow-noreturn`](#flow-noreturn) 和以下顺序分析控制流。即使分支选择不可达，仍须检查判别类型、`case` 合法性和 `enum` 穷举性。
    1. 若 `StmtInit` 静态不可落出，整个 `switch` 静态不可落出。
    2. 否则，若求值判别表达式时必然发散，整个 `switch` 静态不可落出。
    3. 若能到达分支选择，则当且仅当分支静态穷举、每个可达分支的 `Block` 均静态不可落出，且没有靶向本 `switch` 的可达 `break` 时，整个 `switch` 静态不可落出。例如，`return`、靶向外层的 `break` 或 `continue`、`#[noreturn]` 直接调用、静态不可落出的循环或嵌套 `switch` 均可终止分支。

设 `#[noreturn] func stop() -> void { for (;;) {} }`，`flag` 是 `bool` 形参。以下各行分别放在返回 `i32` 的函数末尾。

| 语句 | 返回路径检查 |
| --- | --- |
| `switch (stop(); false) {}` | 通过。初始化不返回，判别表达式不会求值 |
| `switch (false) {}` | 编译错误。没有匹配分支，能到达函数末尾 |
| `switch (stop() && flag) {}` | 通过。求值左操作数时必然调用 `stop()` |
| `switch (flag && stop()) {}` | 编译错误。`flag` 为假时跳过 `stop()`，能到达函数末尾 |
| `switch (flag) { case true: { return 1; } default: { break; } }` | 编译错误。`flag` 为假时经 `break` 到达函数末尾 |
| `switch (flag) { case true, false: { return 1; } default: { break; } }` | 通过。唯一可达的分支返回，`break` 不可达 |

```ink
enum Op { case Add, Sub, Mul; }

func evalOp(op: Op, a: i32, b: i32) -> i32 {
    switch (op) {                           // enum 无 default 须穷举，全分支 return -> 静态发散
        case Op.Add: { return a + b; }
        case Op.Sub: { return a - b; }
        case Op.Mul: { return a * b; }
    }
}

func classifyChar(ch: char) -> i32 {
    switch (ch) {
        case '0'..='9': { return 1; }       // OK: 闭区间范围匹配，零隐式贯穿
        case 'a'..='z', 'A'..='Z': { return 2; }
        case '_', '$': { return 3; }
        default: { return 0; }
    }
}
```

### flow-noreturn

**`#[noreturn]` 不返回函数契约与静态发散判定** `[DONE]`

`#[noreturn]` 声明被调用方不会正常返回。允许标注的目标和例外见 [`attr-model`](08-comptime-and-metaprog.md#attr-model)。

- **签名与覆写**
  - 返回类型必须为 `void`。标注该属性的 Lambda 省略返回类型时，推导为 `void`。
  - `#[noreturn]` 不改变 `FuncType` 的类型身份，见 [`ffi-abi`](09-layout-and-ffi.md#ffi-abi)。按 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable) 转为函数值时擦除该属性。间接调用按普通 `void` 调用处理，不触发静态发散。
  - 基类虚方法或接口方法标注了 `#[noreturn]` 时，派生类的覆写方法或接口实现方法也必须标注。基类或接口未标注时，具体实现仍可标注。
- **函数体静态校验与外部 UB 边界**：
  - 带函数体的 `#[noreturn]` 函数 / 方法 / `lambda` 体内**禁止出现任何可达的 `return` 语句**（含裸 `return;` 与 `return voidExpr;`），且**函数体末尾不得可达落出**（每条可达路径须终止于静态发散循环 [`flow-for-classic`](#flow-for-classic)、静态发散 `switch` [`flow-switch`](#flow-switch)、全分支发散的 `if`/`else` 语句、另一 `#[noreturn]` 直接调用或 `comptime` 中的 `compileError(...)`）；
  - 无函数体的 `#[linkImport] #[noreturn]` 外部函数（如 C `abort` / `exit`）由外部实现保证不返回；若外部函数在运行期违约返回，属未定义行为（UB，见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)）。
- **静态发散表达式、发散语句判定与纯结构化 CFG 可达性**：
  - **纯结构化控制流分析**：Ink 的控制流可达性与落出检查仅依赖语法/CFG 结构（`return`、`break`、`continue`、本条静态发散表达式/调用、[`flow-for-classic`](#flow-for-classic) 省略条件或字面量 `true` 循环、[`flow-switch`](#flow-switch) 的不可落出判定与 `if`/`else` 全分支发散），**不对一般运行期条件执行通用常量折叠**；
  - **静态发散表达式（Statically Divergent Expression）归纳定义**：满足以下任一形态的表达式判定为静态发散表达式（求值该表达式的所有可达路径必然永不正常产出值返回；该概念仅为编译器内部静态属性，不引入用户可拼写的一等底类型 `never`）：
    1. 直接调用静态已知带 `#[noreturn]` 的函数、方法、局部函数或 Lambda（含立即调用），或直接调用 `std.builtin.compileError`。类虚方法和接口方法的动态目标由上述覆写规则保证不返回。可选链调用和函数值间接调用除外。
    2. 括号分组 `(e)` 或编译期求值 `comptime(e)`，且内部 `e` 为静态发散表达式；
    3. `ComptimeIfExpr` 的唯一命中分支为静态发散表达式；
    4. 运行期 `IfExpr` 的**全部分支**（含 `else`）均为静态发散表达式；
    5. `null orelse b`（左侧为孤立 `null` 字面量），且右侧 `b` 为静态发散表达式。
  - **类型吸收**。先检查发散表达式自身，再采用所在上下文的期望类型 `E`，如 `var x: i32 = panic("err");`。无期望类型时取 `void`，仅限 [`type-void`](02-types-and-conversions.md#type-void) 允许的位置。分支合并见 [`op-nullable-ops`](#op-nullable-ops) 和 [`branch-result-type`](#branch-result-type)。
  - **无条件发散语句**：当某条完整语句本身求值静态发散表达式（含活跃 `comptime { ... }` 块中无条件执行 `compileError(...)`），或静态发散表达式在该完整语句的**所有求值路径上必然无条件执行**时，该语句判定为**静态不可落出（发散）**——非 `void` 函数与无标注 `lambda` 末尾无需补伪 `return`，其后同块语句视作静态不可达；
  - **非无条件路径不令外围语句发散**：以下位置的 `#[noreturn]` 调用因并非必然执行，**不**令外围语句静态发散（但在 `orelse` 右侧与 `IfExpr` 分支内仍正常享受局部发散分支类型吸收）：
    1. 位于 `&&` / `||` 的短路右操作数内，或位于左侧为 `?T`（非孤立 `null`）的 `a orelse b` 短路右操作数内；
    2. 经由可选链 `?.` 发起的调用（如 `handler?.fatal()`，其本身亦非静态发散表达式，静态类型为普通 `void`）；
    3. 位于 `IfExpr` 的某一分支而存在另一非发散分支（仅当 `IfExpr` 全部分支均必然发散时才整体发散）；
    4. 位于未立即调用的 `LambdaExpr` 定义体、`LocalFuncDecl` 定义体、`typeof` 未求值上下文或 `defer` 体内。

下例假定目标支持 C ABI，且外部函数 `abort` 不返回。擦除 `#[noreturn]` 后，`stop` 对应的函数值仍使用默认 Ink ABI，`cAbort` 对应的函数值仍使用 C ABI。

```ink
#[abi("C")]
#[linkImport("abort")]
#[noreturn]
func cAbort() -> void;

#[noreturn]
func stop() -> void { cAbort(); }

func indirectStop(useC: bool) -> i32 {
    const inkFn: func() -> void = stop;
    const cFn: #[abi("C")] func() -> void = cAbort;
    // const bad: func() -> void = cAbort;  // 类型检查报错，C ABI 与 Ink ABI 不匹配
    if (useC) { cFn(); } else { inkFn(); }
    return 0;                               // 删去此行会报编译错误，两个间接调用都不算静态发散
}

#[noreturn]
func panic(msg: string) -> void {
    _ = msg;
    cAbort();                               // OK: 直接调用 #[noreturn] 函数，函数体不可落出
}

func unwrapOrPanic(opt: ?i32) -> i32 {
    return opt orelse panic("unexpected null"); // OK: panic 为静态发散表达式，被 orelse 吸收并直接解包为 i32
}

func branchOrPanic(cond: bool, x: i32) -> i32 {
    if (!cond) {
        panic("bad state");                 // OK: 语句级静态发散，无需伪 return
    }
    return if (x > 0) x else panic("non-positive"); // OK: IfExpr 吸收静态发散分支，整体推导为 i32
}
```

---

## 4. 分支表达式与类型统一

### branch-result-type

**运行期 `IfExpr` 的结果类型规则** `[DONE]`

- 按顺序求值 `bool` 条件，只执行首个命中的分支，否则执行 `else`。结果恒为 `Rvalue`，不可绑定 `&T`。绑定 `&const T` 时见 [`call-param-const-ref`](04-calls-and-lifecycle.md#call-param-const-ref)。
- [`flow-noreturn`](#flow-noreturn) 规定静态发散表达式的类型吸收。全部分支发散时整体发散，否则仅用非发散分支推导结果。
- 有期望类型 `E` 时，逐个下推至非发散分支，允许 [`conv-implicit`](02-types-and-conversions.md#conv-implicit) 转换，结果为 `E`。
- 无期望类型时，按 [`branch-unify`](#branch-unify) 统一非发散分支的类型。

`ComptimeIfExpr` 的分支可异类型，只有命中分支参与结果推导，见 [`ct-eval-forms`](08-comptime-and-metaprog.md#ct-eval-forms) 和 [`gen-two-phase`](07-generics.md#gen-two-phase)。

### branch-unify

**无期望类型时的类型统一** `[DONE]`

各处先按自身规则选出参与推导的表达式，再按以下顺序统一类型。

1. **同类型**。所有表达式均已定型且类型相同时取该类型。全为 `void` 时仅可用于 [`type-void`](02-types-and-conversions.md#type-void) 允许的上下文。
2. **数字定型**。从全部参与推导的表达式收集具体数值类型。数值类型 `T` 和单层可空数值类型 `?T` 都提供候选 `T`，`null` 不提供候选。
   - 没有候选时，未定型数字按 [`type-literal-default`](02-types-and-conversions.md#type-literal-default) 定型。只有一种候选类型时，按该类型给未定型数字定型，并按 [`conv-implicit-literal`](02-types-and-conversions.md#conv-implicit-literal) 检查类别、范围和溢出。存在多种候选类型时报错，见 [`conv-numeric-explicit`](02-types-and-conversions.md#conv-numeric-explicit)。
   - 已定型表达式保留原类型。定型后所有表达式均为同一数值类型时取该类型，否则继续合并。
3. **可空合并**。单一非可空类型 `U` 与 `?U` 或 `null` 合并为 `?U`，前提是 [`?U` 可合法构造](02-types-and-conversions.md#type-builtin-compound)。同一可空类型 `Q`（含 `??U`）与 `null` 合并仍为 `Q`。全部为 `null`，或 `??U` 与 `U`、`?U` 混用时报错。
4. **其余组合**。直接报错。不同层级的类或接口指针、数组与切片、可变与只读指针、不同匿名闭包等不推导公共超类型。可用显式类型标注或 `cast[T](...)` 指定目标。

设 `c: bool`、`optI32: ?i32`，以下表达式均无外层期望类型。

| 表达式 | 结果 |
| --- | --- |
| `if (c) optI32 else 5`、`if (c) 5 else optI32` | `?i32` |
| `if (c) 5 else null` | `?i64` |
| `if (c) optI32 else cast[i64](5)` | 编译错误，具体数值类型冲突 |
| `if (c) optI32 else 2147483648` | 编译错误，超出 `i32` 范围 |
