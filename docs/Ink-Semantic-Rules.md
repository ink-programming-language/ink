# Ink 语义规范设计文档（Ink Semantic Rules）

本文档定义 Ink 语言在 Layer 2 语法分析之后、进入 MIR / 后端降低之前的静态语义规则、类型系统契约、名称解析与编译期求值边界，与 [Ink-grammar-Rules.bnf](Ink-grammar-Rules.bnf) 和 [Ink-Preprocessor-Rules.bnf](Ink-Preprocessor-Rules.bnf) 配套维护。

## 规范状态路线图

- `[DONE]` 已拍定，可直接作为 `ink::semantic` 实现依据
- `[PARTIAL]` 主方向已拍定，存在标注 `[OPEN]` 的子项待继续讨论
- `[TODO]` 属于后续阶段（P1 / P2），待进入对应 Phase 前细化

| 章节 | 主题 | 优先级 | 状态 |
| :--- | :--- | :--- | :--- |
| Part 1 | 类型系统、内置类型、字面量与类型转换 | P0 | `[DONE]` |
| Part 2 | 值/引用语义、可变性、`ref`、内存模型与生命周期 | P0 | `[DONE]` |
| Part 3 | 模块系统、命名空间、作用域、可见性与重载 | P0 | `[DONE]` |
| Part 4 | 运算符协议、`for-in`、模式匹配与控制流 | P0 | `[PARTIAL]` |
| Part 5 | 面向对象、值类型继承、`interface`、`extend` 与闭包 | P0 / P1 | `[DONE]` |
| Part 6 | `comptime` 求值、反射、`quote` 词法卫生与 `@decorator` | P2 | `[DONE]` |
| Part 7 | 泛型模板、`where` 偏序消歧与参数包 | P2 | `[DONE]` |
| Part 8 | FFI、布局、`#[init]` 初始化序与预留特性（`try` / `yield`） | P1 / P2 | `[PARTIAL]` |

---

## Part 1：类型系统、内置类型、字面量与类型转换 `[DONE]`

### 1.1 内置基础类型 `[DONE]`

- **定宽整数**：`i8`、`i16`、`i32`、`i64`、`u8`、`u16`、`u32`、`u64`。
- **目标指针等宽整数**：`isize`、`usize`，位宽由编译目标 `TargetContext::pointerWidth()` 决定（32 位目标为 32 位，64 位目标为 64 位），用于数组长度、切片长度、下标及内存大小表达。
- **浮点数**：`f32`、`f64`（IEEE 754 单/双精度）。
- **其他标量**：`bool`、`char`（32 位 Unicode 标量值）、`void`。
- **编译期元类型与语法片段类型**：`type`、`TypeInfo`、`CodeKind`、`Code[Kind]`（仅限编译期使用，受纯编译期类型传染规则约束）。

### 1.2 `void` 与 `tuple[]` 的严格区分 `[DONE]`

- `void` 与 0 元组 `tuple[]`（字面量 `()`）为**严格不同的类型**。
- `void` 仅允许作为函数/方法/Lambda 的返回类型（及编译期 `type` 值比较的操作数）；**禁止**用作变量类型、字段类型、函数形参类型、数组/切片/元组元素类型以及可空类型 `?void`。
- 需要零大小占位值类型时（例如泛型占位或无载荷结果），统一使用 `tuple[]`（`()`）。
- 在返回类型为 `void` 的函数体内，允许 `return expr;` 当且仅当 `expr` 的静态类型为 `void`（与 C++ 一致）；单表达式箭头体 `lambda(...) => expr` 当 `expr` 为 `void` 时，推导返回类型为 `-> void`。

### 1.3 内置复合类型与标准库集合类型边界 `[DONE]`

采用**“涉及原生内存布局/ABI 的归编译器内置，涉及动态数据结构算法的归标准库；内置类型的方法由标准库 `extend` 挂载”**原则：

- **编译器内置类型**：
  - `array[T, N]`（连续内联定长存储；无期望类型时 `[1, 2, 3]` / `[0; 4]` 默认推导为 `array[T, N]`）；
  - `slice[T]`（原生 `{ptr, len}` 视图，扩展方法由标准库 `extend slice[T]` 提供）；
  - `tuple[T1, ...]`、`?T`、`func(...) -> R`、`Code[Kind]`；
  - `string`（编译器内置不可变 UTF-8 底层布局，字符串字面量落在静态只读区，扩展方法由标准库 `extend string` 提供）。
- **标准库类型（字面量通过预声明/协议桥接）**：
  - `Map[K, V]`（及 `List[T]`、`Set[T]` 等动态集合）归标准库实现；字面量 `[:]` / `["k": v]` 在无期望类型时默认绑定标准库 `Map[K, V]`，有期望类型时支持按字面量协议构造目标类型；
  - `Range` 族（`a..b` / `a..=b` / `..b` / `a..` / `..`）为标准库轻量 `struct`（编译器已知预声明类型），实现 `Iterable` 与 `__contains__` 协议。

### 1.4 字面量类型推导与隐式/显式转换 `[DONE]`

- **无上下文期望类型时的默认类型**：
  - 整数字面量默认推导为 `i64`（若值超出 `i64` 范围，需上下文期望类型或显式标注/转换，否则报错）；
  - 浮点字面量默认推导为 `f64`；
  - 字符字面量为 `char`，字符串字面量为 `string`，`true`/`false` 为 `bool`。
- **禁止隐式数值转换**：不同整数类型之间（如 `i32` ↔ `i64`、`i32` ↔ `u32`）、不同浮点类型之间（`f32` ↔ `f64`）以及整数与浮点之间**严格禁止隐式转换**，必须使用显式 `as`。
- **隐式转换严格白名单**（仅限以下情形）：
  1. 未定型数字字面量按期望数值类型定型（编译期执行精确范围/溢出校验）；
  2. `T` → `?T`（仅自动包装一层，不自动多层嵌套）；
  3. `null` → 任意 `?T`；
  4. 继承与接口多态转换（详见 Part 5）：
     - **引用向上转型**：派生 `class` → 基类 `class`（零拷贝，保留动态类型）；
     - **值类型基类引用绑定**：派生 `struct` 绑定至 `ref BaseStruct`（须满足 Part 2.3 可变左值要求）或 `const ref BaseStruct`（零拷贝、不切片、保留原对象 vptr，不可隐式拷贝的 `struct` 亦允许借用）；
     - **值类型按值对象切片**：派生 `struct` 按值赋值或按值传参给 `BaseStruct`（仅拷贝基类子对象前缀并将目标 vptr 重置为 `BaseStruct`，须遵守 Part 2.1 拷贝规则——若 `BaseStruct` 定义了 `__deinit__` 且未实现 `__copy__` 则禁止隐式切片拷贝）；
     - **存在类型装箱**：满足接口的具体类型 → 满足对象安全条件（Part 5.3.1）的 `interface`（`class` 零装箱，值类型按 Part 2.1 拷贝规则由 GC 堆装箱）；
  5. `array[T, N]` → `slice[T]`；
  6. 函数值与闭包转换（详见 Part 5.3.3）：
     - **任意 Ink `lambda`（含无捕获与带捕获）或默认 Ink ABI 自由函数** → 签名兼容的默认 Ink ABI `func(...) -> R`（匿名闭包类型擦除为 16 字节 `{fn_ptr, env_ptr}` 胖指针；有捕获时将闭包环境装箱至 GC 堆，无捕获与自由函数 `env_ptr` 为空、零堆分配）；
     - **无捕获 `lambda[]` 或对应 ABI 自由函数** → 签名与 ABI 兼容的非 Ink `#[abi(...)]` 函数类型（退化为 8 字节纯裸函数指针；带捕获 `lambda` 严格禁止转换至非 Ink ABI 函数类型）。
- **整数运算、溢出与失败语义**（全位宽 `i8`–`i64` / `u8`–`u64` / `isize` / `usize` 统一，与 InkVM 指令语义对齐）：
  - **运行期加、减、乘与一元取负（`+` `-` `*` 一元 `-`）**：采用目标位宽的**二进制补码回绕（wrapping）**，不触发运行期陷阱；
  - **运行期除法与取余（`/` `%`）**：
    - **除零（`rhs == 0`）**：对所有有符号与无符号整型统一触发**运行期陷阱（`VMExecutionFailed`）**；
    - **有符号最小值除以 `-1`（`T.MIN / -1` 与 `T.MIN % -1`）**：全位宽统一采用**回绕语义**（`T.MIN / -1` 结果为 `T.MIN`，`T.MIN % -1` 结果为 `0`，不触发运行期陷阱）；
  - **运行期移位（`<<` `>>`）**：
    - 有符号整型 `>>` 为算术右移（补符号位），无符号整型 `>>` 为逻辑右移（补 `0`）；右操作数允许任意整型，移位量按目标位宽掩码取模 **`rhs & (N - 1)`**（8/16/32/64 位分别 `& 7` / `& 15` / `& 31` / `& 63`），无分支、不触发陷阱；
  - **显式编译期求值 vs 运行期常量折叠**：
    - 显式编译期求值上下文（`comptime const`、`comptime(...)`、`comptime if/match/for`、数组长度、泛型值实参、属性实参、未定型字面量定型等）中，发生加减乘/一元负溢出、除零、`T.MIN / -1`、`T.MIN % -1` 或移位量 `< 0` / `>= N` 时，一律**报编译错误**；
    - 普通运行期表达式的编译器常量折叠严格遵守**运行期 as-if 语义**：常量加减乘溢出、`T.MIN / -1`、越界移位按运行期回绕/掩码规则折叠（可发静态告警，但不得把合法运行期语义变成编译错误）；常量除零保留运行期陷阱（不得按 UB 消除，且不得在静态不可达分支如 `if (false)` 中错误阻断编译）。

---

## Part 2：值/引用语义、可变性、`ref`、内存模型与生命周期 `[DONE]`

### 2.1 值类型与引用类型的内存模型 `[DONE]`

- **`class`（引用语义）**：堆分配并由 **GC（垃圾回收）** 自动管理对象生命周期；**`class` 禁止声明 `__deinit__`**（不引入非确定性 GC Finalizer），非托管资源释放统一使用 `struct` RAII 与 `defer`。
- **`struct`（值语义）**：遵循 **C++ 风格的值语义与确定性生命周期**（栈/内联存储，支持确定性 `func __deinit__(ref self) -> void` 析构）。
- **`struct` 拷贝与所有权安全规则（现代安全 C++ 模式）**：
  - 未定义 `__deinit__` 且所有字段均可拷贝的 `struct` 默认支持隐式逐字段拷贝（POD 直接按位拷贝）；
  - 定义了 `__deinit__`（或包含不可隐式拷贝字段）的 `struct` **默认禁止隐式浅拷贝**（试图按值拷贝直接报编译错误，从根源消除 Double-Free）；
  - 如需支持值拷贝，必须显式实现拷贝协议 `func __copy__(const ref self) -> Self`；否则仅允许通过 `ref` / `const ref` 传递、直接构造/返回值优化（RVO）或显式所有权转移（`move`）。

### 2.2 可变性（`var` / `const`） `[DONE]`

- `const` 采用**绑定级不可重赋值语义（方案 C）**：
  - 对值类型（标量、`struct`、`enum`、`union`、`array`、`tuple`）：`const` 绑定禁止重新赋值，且禁止修改其任意字段或元素、禁止绑定到 `ref` 参数或调用 `ref self` 方法；
  - 对引用类型（`class`）：`const c: MyClass` 禁止对变量 `c` 本身重新绑定（`c = other` 非法），但允许通过 `c` 访问和修改 `MyClass` 内部声明为 `var` 的实例字段；若需类实例内容不可变，由字段自身的 `const` 声明或 `const ref self` 方法约束表达。

### 2.3 参数传递模式（按值 / `ref` / `const ref`） `[DONE]`

- **调用点不要求显式 `ref` 标注**（消解 `Ink-grammar-Rules.bnf` L107 TODO）：调用点统一写作 `foo(x)`，由语义层依据被调函数形参签名决定传递方式。
- `ref` 形参要求实参必须是**可变左值（MutablePlace）**，禁止传入 `const` 绑定、只读字段或临时右值；且 `ref` 形参不得带默认值。
- `const ref` 形参接受可变左值、只读左值以及临时右值（如字面量或表达式结果，生命周期延续至完整调用语句结束）。
- `ref` 与 `const ref` 均统一适用于值类型与 `class`（如泛型 `swap(ref a: T, ref b: T)` 或通过 `ref` 改写调用方的 `class` 引用指向）；非泛型代码中显式对 `class` 使用 `const ref` 合法但可发出冗余告警（与 `Ink-grammar-Rules.bnf` L305 一致）。
- `class` 实例方法遵循 BNF 约束：禁止 `ref self`，允许 `self` 与 `const ref self`。

### 2.4 构造、析构与 `defer` 生命周期协议 `[DONE]`

- **构造语法**：复合类型统一使用 `TypeName(args...)` 语法构造（不设 `new` 关键字），支持位置实参、命名实参和默认实参。
- **默认构造器合成规则**：
  - 当类型未显式定义任何 `__init__` 时：
    - `struct` 自动合成**逐实例字段成员构造器**（参数顺序与字段声明顺序一致，带默认值的字段对应形参保留默认值；可见性不高于类型自身及最窄字段可见性）；
    - `class` 若所有本级实例字段均有默认值且直接基类存在可访问的无参 `__init__`，则自动合成无参 `func __init__(self) -> void`；否则必须显式定义 `__init__`。
  - 一旦用户显式定义了任意一个 `__init__`，编译器不再自动合成默认构造器。
- **初始化顺序与确定性校验**：
  - 带行内默认值的实例字段在进入 `__init__` 函数体前按声明顺序初始化；
  - 若 `__init__` 内显式调用 `super(...)` 或 `self(...)` 委托构造，该调用必须位于 `__init__` 函数体的**首条可执行语句**；
  - `__init__` 每条正常返回路径结束前，所有无默认值的实例字段（包括无初值的 `const` 实例字段）必须被静态证明已确定性初始化；在初始化完成前禁止将 `self` 传出或调用普通实例方法；
  - `self(...)` 委托完成后禁止对无初值 `const` 字段重复赋值。
- **析构与 `defer` 执行顺序**：
  - 离开词法块（正常结束、`return`、带标签 `break`/`continue`）时，按声明与注册的**严格逆序（LIFO）**执行该块内的 `defer` 与 `struct` 局部变量的 `__deinit__`；
  - 禁止 `return`/`break`/`continue` 逃逸出 `defer` 块或跨越局部函数/Lambda 边界；
  - `struct` 的 `__deinit__` 函数体执行完毕后，自动按字段声明逆序销毁所有需要析构的成员字段（若存在值基类，随后销毁基类子对象）。

---

## Part 3：模块系统、命名空间、作用域、可见性与重载 `[DONE]`

### 3.1 模块路径映射与导入规则 `[DONE]`

- **源码根树形映射**：绝对导入 `import a.b.c;` 从源码根（或配置的包根，如 `std.*`）查找 `<root>/a/b/c.ink` 或 `<root>/a/b/c/mod.ink`；若同一路径同时存在两者，直接报模块路径歧义错误。
- **相对导入锚点**：`from .x import ...`（1 个点）锚定到当前模块所在包目录；`..`（2 个点）锚定到上一级父目录，以此类推；相对层级越出包根目录直接报编译错误。
- **导入命名冲突**：同作用域内导入引入同名非重载符号（包括 `from m import *` 与本地声明或另一条 `import` 冲突）时，**直接报名称冲突错误**，要求使用 `as` 别名或限定路径消歧。
- **循环导入边界**：
  - **跨包/库（Package 级）**：严格禁止循环依赖（依赖图必须为 DAG），保证包级独立编译、`.inkmeta` 增量缓存与确定性链接顺序；
  - **同包模块之间**：允许循环 `import`，在 `SemaSession` 中将循环模块组（SCC）交由 `QueryEngine` 联合解析；若循环双方在同一 `priority` 下均含 `#[init]` 则按 Part 8.2 报编译错误。
- **跨模块复用契约**：模块导出以 `DefId{ModuleId, LocalIndex}` 为稳定跨模块身份，支持通过 `ModuleInterface` 直接导入语义元数据（无需重跑被导入模块的词法与语法阶段）。

### 3.2 命名空间、前向引用与遮蔽 `[DONE]`

- **单一命名空间**：因 `type` 在 Ink 中为一等编译期值，类型名、变量名、函数名、模块别名在同一作用域内共享**单一命名空间**（除合法函数/方法重载外，不允许同类作用域下类型与变量重名）。
- **声明顺序规则**：
  - 模块顶层声明与复合类型/接口成员**顺序无关**，支持任意前向引用与互相引用；
  - 函数体与局部块内的声明按**源码先后顺序生效**（先声明后使用）；
  - 编译期值/类型定义的循环依赖由 Query 引擎环检测报编译错误。
- **局部同名遮蔽（Shadowing）**：允许内层词法块及同块后续局部声明遮蔽外层或先前的局部同名绑定。

### 3.3 可见性与访问边界 `[DONE]`

- **默认可见性**：顶层声明与复合类型成员省略 `public` / `private` 时，默认均为 **`private`**。
- **模块级私有边界**：`private` 的封装边界为**所属模块**——同一模块内的任意函数、嵌套类型、同模块 `extend` 块与同模块展开代码均可访问该模块的 `private` 声明与成员；跨模块严格不可见（无需 `friend` 机制）。
- `interface` 成员默认对外遵循所属 `interface` 的可见性；`enum` 变体继承所属 `enum` 的可见性。

### 3.4 函数与方法重载规则 `[DONE]`

- **参与重载区分的维度**：参数个数、参数静态类型、命名参数标签、`where` 约束条件（支持偏序消歧 Subsumption）。
- **不参与重载区分的维度**：
  - **返回类型不参与重载区分**；
  - **禁止仅靠参数传递修饰符（按值 / `ref` / `const ref`）区分两个重载**（避免调用点无 `ref` 标注时产生不可解二义性）。

---

## Part 4：运算符协议、`for-in`、模式匹配与控制流 `[PARTIAL]`

### 4.1 运算符重载协议（`__*__` 双下划线保留协议） `[DONE]`

内置标量类型（整数、浮点、布尔等）的运算由编译器原生处理；用户自定义类型（含经由 `extend` 扩展的类型）通过实现双下划线保留协议方法支持运算符重载，Sema 阶段将其脱糖为常规方法调用：

| 运算符分类 | 语法形式 | 协议方法名 | 约定说明 |
| :--- | :--- | :--- | :--- |
| 二元算术 | `+` `-` `*` `/` `%` | `__add__` `__sub__` `__mul__` `__div__` `__mod__` | 首参 `const ref self`（`class` 可用 `const ref self` 或 `self`） |
| 二元位运算 | `&` `\|` `^` `<<` `>>` | `__bitand__` `__bitor__` `__bitxor__` `__shl__` `__shr__` | 同上 |
| 一元运算 | `+a` `-a` `~a` | `__pos__` `__neg__` `__bitnot__` | 单参 `const ref self` |
| 复合赋值 | `+=` `-=` `*=` `/=` `%=` `&=` `\|=` `^=` `<<=` `>>=` | `__iadd__` `__isub__` `__imul__` ... | 优先查找原地修改版本（`ref self` / `class` 的 `self`）；未定义时自动回退为 `a = a.__op__(b)` |
| 相等比较 | `==` `!=` | `__eq__` | `!=` 自动脱糖为 `!a.__eq__(b)`；与 `null` 比较为内置规则，不调用 `__eq__` |
| 顺序比较 | `<` `<=` `>` `>=` | `__lt__` `__le__` `__gt__` `__ge__` | 四个独立协议方法，各自返回 `bool` |
| 成员包含 | `x in c` / `x !in c` | `__contains__` | `!in` 自动脱糖为 `!c.__contains__(x)` |
| 下标访问 | `a[k]` / `a[k] = v` | `__getitem__` / `__setitem__` | 读走 `__getitem__`，写走 `__setitem__` |

### 4.2 `for-in` 迭代协议 `[DONE]`

- `for (binding in expr)` 统一基于**迭代器接口协议**脱糖：
  - 被迭代对象实现 `Iterable` 协议：`assoc Iter : Iterator; func __iter__(const ref self) -> Self.Iter;`；
  - 迭代器对象实现 `Iterator` 协议：`assoc Item; func __next__(ref self) -> ?Self.Item;`；
  - 循环每轮调用 `__next__()`，返回 `null` 时正常结束循环，非空时解包并绑定至循环变量。
- 内置 `array[T, N]`、`slice[T]` 及范围类型通过标准库 `extend` 实现上述协议（优化阶段可将已知内置类型循环内联为计数循环）。

### 4.3 模式匹配穷尽性 `[DONE]`

- **`MatchExpr` 与 `MatchStmt` 统一强制要求穷尽（Exhaustive）**：若静态分析发现存在未覆盖的可能值，均报编译错误（不关心的分支须显式写出 `_ => {}`）。
- 带有 `MatchGuard`（`if (cond)`）的分支在穷尽性分析中视为**不保证命中**，不可单独承担覆盖证明。
- Or-pattern（`P1 | P2`）要求所有备选子模式引入**完全相同的绑定变量名集合、可变性与一致的静态类型**。
- 不可达分支（已被前置无守卫模式完全覆盖的分支）产生静态诊断（警告或错误，默认告警）。

### 4.4 控制流类型收窄（Smart Cast） `[OPEN]`

> **暂缓细化**：待进入 Phase 2 时再敲定完整触发条件（`!= null`、`== null`、`is`、`!is` 及其逻辑组合）、允许收窄的表达式范围（局部变量 vs 只读路径）及失效条件；Sema 接口层从 Phase 0 起通过 `FlowState` 预留通道。

---

## Part 5：面向对象、值类型继承、`interface`、`extend` 与闭包 `[DONE]`

### 5.1 `class` 继承与虚分派 `[DONE]`

- `class` 支持**单基类继承 + 多接口实现**。
- `class` 主定义内声明的非 `private`、非 `static` 普通实例方法**默认采用虚分派（动态绑定）**。
- `private` 方法、`static` 方法、`__init__` 及通过 `extend` 为 `class` 追加的方法一律采用**静态派发**，不改变原有 `class` 的虚表布局。

### 5.2 值类型（`struct`）继承 `[DONE]`

- **继承结构**：`struct` 支持**单基类 `struct` 继承 + 多 `interface` 实现**；禁止 `struct` 与 `class` 互相继承；`enum` / `union` 仅允许实现 `interface`。
- **虚方法开启机制（内置 Attribute `#[virtual]`）**：
  - 普通 `struct` 默认**无隐藏虚表指针（无 vptr）**，保持零开销值布局并完全兼容 `#[repr("C")]`；
  - 仅当 `struct`（或其基类）声明了内置属性 **`#[virtual]`** 标记的实例方法时，才为该继承体系生成 vptr 与虚表（配套支持可选内置属性 `#[override]` 覆写校验与 `#[final]` 禁止继续覆写，且可通用于 `class`）；
  - 语义层禁止在 `#[repr("C")]` / `#[packed]` 的 `struct`、`static` 方法、`__init__` 或 `extend` 方法上使用 `#[virtual]`；多态 `struct` 的 `__deinit__` 自动参与虚析构分派。
- **动态派发与对象切片**（对应 Part 1.4 隐式转换白名单第 4 条）：
  - 派生 `struct` 绑定至 `ref BaseStruct`（要求可变左值）或 `const ref BaseStruct` 时，直接借用基类子对象（零拷贝、不切片、保留原对象 vptr，不可隐式拷贝的 `struct` 亦允许借用），通过该引用调用 `#[virtual]` 方法采用动态虚分派（C++ 风格）；
  - 派生 `struct` 按值赋值给 `BaseStruct` 或按值传参给 `BaseStruct` 时，遵循 C++ 对象切片（Object Slicing）语义：仅拷贝基类子对象前缀，并将目标对象的 vptr 重置为 `BaseStruct`；按值切片须遵守 Part 2.1 拷贝规则（若 `BaseStruct` 定义了 `__deinit__` 且未实现 `__copy__`，则禁止隐式切片拷贝）。

### 5.3 `interface` 运行期形态、`extend` 相干性与闭包捕获 `[DONE]`

#### 5.3.1 `interface` 静态约束与运行期动态多态 `[DONE]`

- `interface` **同时支持静态泛型约束与运行期动态类型（存在类型）**：
  - 用于泛型约束（`where (T is Drawable)`）时走零开销单态化静态派发；
  - 直接用作变量、形参、字段或容器元素类型（如 `var s: Drawable = Circle();`、`array[Drawable, 4]`）时，运行期表示为胖指针 `{data_ptr, vtable_ptr}`：
    - `class` 实例转换至 `interface` 直接取其对象指针，零额外装箱分配；
    - `struct` / `enum` / 内置值类型转换至 `interface` 时由 GC 堆装箱（按值拷贝/遵循 Part 2.1 拷贝规则）；
  - 运行期存在类型支持通过 `is` / `!is` 及 `match` 类型模式进行动态类型检查与向下转型。
- **对象安全规则（Object Safety）**：
  - 仅满足以下全部条件的 `interface` 才允许直接作为运行期类型使用，否则仅允许用作静态泛型 `where` 约束：
    1. 不包含未绑定的关联类型 `assoc`（若所有关联类型已在类型实参中绑定，或接口无关联类型，则满足）；
    2. 不包含泛型方法（带 `template[...]` 的接口方法）；
    3. 不包含 `static` 方法（或运行期存在类型屏蔽静态方法，仅暴露实例方法）；
    4. 实例方法的参数与返回值不依赖未擦除的 `Self` 值类型大小。

#### 5.3.2 `extend` 孤儿规则与冲突处理 `[DONE]`

- **孤儿规则（Orphan Rule）**：声明实现接口的扩展块 `extend T : Iface`（含条件 `extend`）要求目标类型 `T` 或接口 `Iface` **至少有一个定义在当前模块**，防止无关外部模块对同一 `(T, Iface)` 对提供冲突实现。
- **纯方法扩展**：不声明 `: Iface` 的辅助方法扩展 `extend T { ... }` 允许任意模块定义，仅在导入了该模块的作用域内可见；同一作用域内若多个可见 `extend` 为同一类型定义了同名且无法消歧的重载方法，调用处直接报歧义错误。

#### 5.3.3 闭包（`lambda`）静态类型、函数值表示与捕获规则 `[DONE]`

- **匿名闭包静态类型（C++ / Rust 风格，泛型零开销）**：
  - 源码中每处 `lambda` 表达式均生成唯一、不可拼写的匿名闭包值类型，其内存布局仅包含被捕获变量槽（无捕获时为零大小）；
  - 作为实参传给泛型模板（如 `template[F] func apply(f: F)`）或由 `var f = lambda...` 直接推导时，保留该匿名闭包类型并按值留在栈上，调用处采用直接静态派发（零 GC 堆分配、完全可内联；因不同 `lambda` 类型互异，如需对同一变量重赋不同闭包须显式标注 `func(...) -> R` 类型）。
- **函数值表示与隐式类型擦除（对应 Part 1.4 白名单第 6 条）**：
  - 默认 Ink ABI 的 `func(...) -> R` 运行期表示为 16 字节胖指针 `{fn_ptr, env_ptr}`（兼作可存储的通用运行期回调类型）；任意带捕获或无捕获 Ink `lambda`（及默认 Ink ABI 自由函数）均可通过 Part 1.4 白名单隐式擦除转换赋给签名兼容的 Ink ABI `func(...) -> R`：有捕获时将匿名闭包对象装箱到 GC 堆形成 `env_ptr` 并绑定适配桩 `fn_ptr`，无捕获 `lambda` 与自由函数的 `env_ptr` 为空（零堆分配）；
  - 带非 Ink `#[abi(...)]`（如 `#[abi("C")]`）的函数类型为 8 字节纯裸函数指针 `fn_ptr`，仅接受签名与 ABI 兼容的自由函数或无捕获 `lambda[]` 退化转换，严格禁止任何外部变量捕获。
- **按值捕获与按引用捕获（统一 C++ 风格，不做外层变量堆提升）**：
  - **按值捕获 `[x]`**（含初始化捕获 `[x = expr]`）：拷贝变量本身存入匿名闭包对象中（值类型按值拷贝、`class` 拷贝 8 字节对象引用并由 GC 保活；带 `__deinit__` 的 `struct` 遵循 Part 2.1 拷贝规则，未实现 `__copy__` 时报编译错误）；当擦除转换为 Ink `func(...) -> R` 时随闭包对象一同由 GC 堆托管，均可安全逃逸；
  - **按引用捕获 `[ref y]` / `[const ref y]`**：无论 `y` 为值类型还是 `class`，均**不做外层变量的 GC 堆提升**，仅在匿名闭包对象中保存外层变量槽的内存地址（行为同 C++ `[&y]`，保证泛型零特例、同步泛型回调零堆分配且不侵入外层栈帧）；调用方须保证闭包（含擦除为 `func(...) -> R` 后）不在被捕获局部变量的栈帧销毁后调用（超期访问属未定义行为）；编译器对明显直接 `return` 逃逸的按引用捕获发出静态告警，对非泛型处显式以 `[const ref c]` 捕获 `class` 发出冗余告警。

---

## Part 6：`comptime` 求值、反射、`quote` 词法卫生与 `@decorator` `[DONE]`

### 6.1 纯编译期类型清单与跨期物化边界 `[DONE]`

- **纯编译期类型清单**：`type`、`Code[Kind]`、编译期反射元信息族（`TypeInfo`、`FieldInfo`、`MethodInfo`、`VariantInfo`、`ParamInfo`、`AttrInfo` 等）、**`retention = comptime`（默认）的 `AttributeDecl` 自动生成的元数据记录类型**，以及未定型编译期数字（`comptime_int`、`comptime_float`）。
- **纯编译期类型传染**：包含任意纯编译期类型字段或元素类型的复合类型（包括包含 `retention = comptime` 属性记录的外层复合类型）自动标记为 `IsComptimeOnly`，仅限编译期使用，严禁逃逸至运行期变量、运行期函数签名或运行期全局存储。
- **`retention = runtime` 属性记录类型豁免**：`retention = runtime` 的 `AttributeDecl` 生成的同名记录类型为**普通只读值类型 `struct`（`IsComptimeOnly = false`）**，不归属纯编译期类型，亦不触发 `IsComptimeOnly` 传染（详见 Part 8.3）。
- **跨期物化边界**：
  - 在编译期解释执行任意普通 `func` 时，**允许**创建和操作 GC `class` 实例；
  - 当 `comptime const` 或 `comptime(expr)` 的求值结果**物化到运行期**时，仅允许物化纯值类型（标量、定长数组、`tuple`、`struct`、`enum`）与不可变 `string`；**禁止**将可变 GC `class` 实例直接物化为运行期跨处复用的静态常量（避免运行期修改破坏常量不变式）。

### 6.2 `comptime` 资源上限与外部 IO 依赖追踪 `[DONE]`

- **防死循环硬上限**：在 `src/include/ink/core/config/config.def` 中统一配置编译期解释器的最大执行步数（`ComptimeMaxSteps`）与最大调用深度（`ComptimeMaxCallDepth`）；超限时直接报语义错误，不挂死编译器。
- **外部 IO 与增量缓存边界**：
  - 编译期只读文件操作（如 `readFile(path)`）自动将读取路径登记到所属模块的外部文件依赖表（供未来 `.inkmeta` 增量缓存比对文件哈希并触发重编）；
  - 写文件、网络访问等具外部副作用的编译期 IO 需由显式编译选项开启（如 `--allow-comptime-io`），且触发此类 IO 的模块默认标记为不可直接复用纯编译缓存。

### 6.3 同作用域展开顺序与循环检测 `[DONE]`

- 单声明叠放多个 `@decorator` 遵循 BNF 规定的由内向外（自底向上）依次展开；
- 同一模块、复合类型或接口作用域内的多条声明采用**“静态名字预登记 + 动态/元编程项按源码序 Query 展开 + `InProgress` 环检测”**：
  1. 先扫描作用域内所有静态声明名进入初始符号表；
  2. 对 `comptime if/match/for`、`$(Expr);`、动态 `DeclName` 和 `@decorator`，按源码出现顺序通过 `QueryEngine` 求值展开并将产出声明并入当前作用域；
  3. 若展开过程反向查询了尚处于展开中（`InProgress`）的类型完整成员表（如自指 `typeInfo(Self)`），`QueryEngine` 直接报编译期循环展开错误。

### 6.4 反射 `typeInfo(T)` 与跨模块可见性 `[DONE]`

- `typeInfo(T)` 始终返回目标类型的完整结构元数据（包含字段/方法的 `isPublic` 标志与附着的元数据属性），以便序列化等元编程工具检查完整布局或按需过滤私有成员；
- 动态成员访问 `obj.$(f)` 在静态语义检查时**依然严格遵守模块级 `private` 可见性边界**；
- 当跨模块装饰器（如 `@ModB.derive[Json]`）贴在 `ModA.User` 声明上时，依 BNF 跨模块卫生规则其展开产物落入 `ModA` 作用域，因此生成的方法天然拥有 `ModA` 的模块级 `private` 访问权限，无需破坏跨模块封装。

---

## Part 7：泛型模板、`where` 偏序消歧与参数包 `[DONE]`

### 7.1 模板检查时机 `[DONE]`

采用 Zig / C++ `if constexpr` 风格的两阶段检查：
- **定义点检查**：校验文法合法性、模板参数头约束（至多 1 个参数包且位于末尾、参数包无默认值、无重名参数）以及不依赖模板参数的非依赖名与声明上下文合法性；
- **实例化点检查**：代入具体实参 `ConstValId`（类型、编译期值与参数包统一表示），求值 `where` 约束，按具体实参展开 `comptime if/match/for` 与参数包，仅对命中分支执行完整双向类型检查并产出独立 `HirBody`。

### 7.2 `where` 约束偏序消歧（Subsumption）边界 `[DONE]`

采用对标 C++20 Concepts 的可判定规范化模型：
- 将 `where (P1, P2, ...)` 规范化为逻辑合取，仅展开顶层逻辑 `&&`、`||` 与具名 `comptime` 布尔谓词，化为原子约束的合取/析取范式；
- 原子约束蕴含关系（`A => B`）支持两条确定性规则：
  1. **同源原子等价**：引用同一原子谓词且归一化实参相同；
  2. **继承与接口蕴含**：若 `Sub : Base`（接口继承链或类/结构体单继承链），则 `T is Sub` 自动蕴含 `T is Base`；
- 不对任意算术/值表达式执行通用 SMT 求解（例如不自动推导 `N > 5` 蕴含 `N > 0`），保证重载决议与条件 `extend` 偏序消歧的可判定性与可预测性。

### 7.3 泛型实参自动推导边界 `[DONE]`

- 调用泛型函数、方法或构造器省略 `[...]` 时，从实参静态类型自动推导类型参数、参数包以及直接出现在形参类型结构中的值泛型参数（如从 `array[T, N]` 推导出 `T` 与 `N`）；
- 仅出现在返回类型、`where` 子句或函数体内部（且无默认值）的模板参数不做反向推导，要求调用点通过 `[...]` 显式指定。

---

## Part 8：FFI、布局、`#[init]` 初始化序与预留特性（`try` / `yield`） `[PARTIAL]`

### 8.1 FFI、内存布局与外部链接属性 `[DONE]`

- 默认 `struct` 内存布局保留编译器优化自由（可按声明序或重排减少填充）；标注 `#[repr("C")]` 时严格按声明顺序与 `TargetContext` C ABI 标量对齐及尾部填充排布，且禁止包含 `#[virtual]` 方法或非 FFI 安全类型（如 GC `class`、动态 `interface`、`slice` 等）；
- `#[packed]` 将字段对齐压至 1 字节，且禁止对 `#[packed]` 结构体字段取 `ref` / `const ref`（防止硬件未对齐访存未定义行为）；
- `#[LinkImport]` / `#[LinkExport]` 省略字符串实参时，默认使用声明本身的非修饰标识符作为外部链接符号名；显式给出字符串实参（如 `#[LinkImport("GetStdHandle")]`）时以该字符串作为外部链接符号名。

### 8.2 `#[init]` / `#[init(priority = N)]` 模块初始化钩子 `[DONE]`

- 仅允许标注在顶层非泛型、非 `comptime`、带函数体且**严格零形参返回 `void`**（`func() -> void`，即使形参全有默认值亦禁止）的函数上，禁止与 `#[LinkImport]` 共存；
- `priority` 为 `#[init]` 属性自身的编译期整数配置参数，未显式写出时默认 `priority = 0`，整数值**越小越先执行**（负数早于默认初始化，正数晚于默认初始化）；
- 全局初始化顺序先按 `priority` 升序分桶；同一 `priority` 桶内按跨模块 `import` 依赖拓扑序执行（被导入模块先于导入者），同一模块内按源码声明顺序执行；若循环 `import` 双方在同一 `priority` 桶内均含 `#[init]` 则报编译错误。

### 8.3 `Attribute`（内置属性与自定义属性）统一机制与运行时反射 `[DONE]`

- **统一数据模型与两阶段处理**（均位于 `ink::semantic` 内部）：
  1. **统一注册（`AttributeDef`）**：编译器内置属性（`abi`、`repr`、`packed`、`LinkImport`、`LinkExport`、`virtual`、`override`、`final`、`reflect`、`inline`、`cold`、`deprecated`、`allow`、`init`）在 `SemaContext` 启动时注册到内置 Prelude 作用域，与用户通过 `AttributeDecl` 定义的属性共享同构的 `AttributeDef` Schema（`BuiltinAttrKind`、`AttrTargetMask`、`Repeatable`、`AttrRetention`、`RawIdentifierArgs`、`Params`、`MetaRecordType`）；
  2. **Stage 1 通用校验与求值（`AttributeResolver`）**：内建与自定义属性统一走路径解析、`target` 掩码检查、`repeatable` 检查、复用函数实参匹配器做位置/命名实参绑定与默认值补全（当所有形参均有默认值或无参时，挂载点统一允许省略空括号 `#[Name]`）、由 `ComptimeEvaluator` 将全部实参求值为 `ConstValId` 并产出 `AppliedAttribute`（仅内置 `#[allow(...)]` 等 Lint 属性开启 `RawIdentifierArgs` 走专用 Lint 名称解析，不污染全局命名空间）；
  3. **Stage 2 内建语义解码（`BuiltinAttrDecoder`）**：仅对 `BuiltinKind != None` 执行互斥与上下文特例校验，并解码写入紧凑强类型结构体 `DeclAttrSummary`，供下游 TypeChecker / Layout / MIR / Codegen 直接 O(1) 读取。
- **求值时机与命名保留**：
  - `evalDeclAttributes` 必须**早于 `@decorator` 执行**，保证装饰器运行时已可查询目标及其字段上求值完毕的 `AppliedAttribute` 元数据；
  - 禁止用户顶层 `AttributeDecl` 使用与编译器内置属性相同的非限定名称，防止劫持内建属性语义。
- **基于 `Attribute` 的运行期 Tag 与按需零膨胀运行时反射**：
  - `AttributeDecl` 方括号 `MetaOptionList` 支持可选配置 **`retention = comptime | runtime`**（默认 `comptime`）：
    - `retention = comptime`（默认）：生成的元数据记录类型为纯编译期类型（`IsComptimeOnly = true`，受 Part 6.1 传染规则约束），允许 `type`/`Code[Kind]` 等编译期专属形参，绝不进入运行期二进制；
    - `retention = runtime`：作为通用的**运行期 Tag 只读值类型**，声明点（泛型属性则在实例化点；模板类型参数本身不占运行期字段）强制要求所有形参类型为 Part 6.1 允许物化的纯值类型或不可变 `string`（禁止 `IsComptimeOnly` 类型与 GC `class`）；其生成的同名记录类型为**普通只读值类型 `struct`（`IsComptimeOnly = false`，所有字段自动为 `const`）**，不触发纯编译期传染，自动复用 Part 2.4 默认成员构造器（允许用户代码在运行期按可见性手动构造、拷贝、作为参数/返回值或外层结构体/容器字段传递，以及配合 `??` 提供默认 Tag），挂载点求值后的 `ConstValId` 可直接物化为 `.rodata` 静态常量；
  - **`retention = runtime` Tag 与 `#[reflect]` 解耦**：
    - 挂载在声明上的 `retention = runtime` Tag 不依赖 `#[reflect]` 即可被 `@decorator` 或 `comptime` 代码收集并物化至任意用户自定义运行期静态表（如命令表、路由表、校验规则表等）；
    - 编译器内置 **`#[reflect]`** 属性用于显式开启目标类型的完整运行期反射：未标注 `#[reflect]` 且未被用户物化引用的普通类型与默认 `retention = comptime` 属性**零运行期体积开销**；标注 `#[reflect]` 的类型在 HIR → MIR Lowering 阶段自动在 `.rodata` 生成静态常量 `RuntimeTypeInfo`（含类型名、布局、字段/方法表、读写/调用 thunk 及挂接的 `retention = runtime` 属性 Tag 常量表），`class` 与 `#[virtual] struct` 的 vtable 头部预留指向自身 `RuntimeTypeInfo` 的指针槽，以支持多态对象的运行期动态反射与 Tag 查询。

### 8.4 预留特性：`try` 与 `yield` `[OPEN]`

- **`try` 错误处理模型**（`Ink-grammar-Rules.bnf` L904 TODO）：暂留空，待 Phase 8 专题拍板；Phase 1–7 在 Sema 中仅保留独立占位钩子。
- **`yield` 协程/生成器**：暂留空，Phase 1–7 在 Sema 中统一报 `NotYetImplemented`，待 MIR 层就绪后再设计状态机切分规范。
