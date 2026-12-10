# 03. 内存模型、可变性与借用逃逸 `[DONE]`

本册定义 Ink 的双轨内存模型（GC 托管 `class` + 轻量可拷贝值类型 `struct` + POD `union`）、`unmanaged` 四象限持有契约、表达式地点分类与可变性规则，以及借用视图 / 底层指针 / 引用捕获的寿命边界与静态逃逸拦截。

- **前置参考**：[02-types-and-conversions.md](02-types-and-conversions.md)（`slice`/`mut_slice`/`ptr`/`const_ptr`/`Weak`/`GcRoot` 与隐式转换）
- **后续关联**：[04-calls-and-lifecycle.md](04-calls-and-lifecycle.md)（传参、构造、`defer` 与闭包捕获）

---

## 1. 值类型、引用类型与 `union` 的内存模型

### mem-class-gc

**`class` 引用语义与 GC 托管边界** `[DONE]`

- `class` 采用引用语义，在堆上分配并由 **GC（垃圾回收）** 自动管理对象生命周期。
- 语言**不设用户析构函数（无 `__deinit__` 与非确定性 GC Finalizer）**；`class` 可直接按值内嵌任意非 `IsStackOnly` 的 `struct` 字段（见 [`mem-stack-only`](#mem-stack-only)）。
- 非托管资源（文件、锁、原生内存、`GcRoot[T]` 等）的确定性释放统一通过显式 `close()` / `free()` 配合 `defer` 完成（见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)）。

### mem-struct-value

**`struct` 轻量值语义与零隐藏开销** `[DONE]`

- `struct` 采用轻量值语义（栈 / 内联连续存储，无 GC 堆分配、无隐藏 vptr），支持实例/静态方法、`__init__` 构造器、运算符重载、`extend` 与 `interface` 实现。
- `struct` **不设析构函数（无 `__deinit__`）**，离开作用域无隐式析构控制流；原生资源句柄型 `struct`（如 `GcRoot[T]`）通过显式 `free()` / `close()` 配合 `defer` 管理生命周期。

### mem-struct-copy

**`struct` 无条件值拷贝语义** `[DONE]`

- 所有 `struct`（以及 `array`、`tuple`、`enum`、`union`）一律支持**隐式逐字段 / 按位值拷贝**，不设 `__copy__` 或破坏性 `move` 协议：
  - `unmanaged` `struct` 直接按位拷贝；
  - 包含 `class` / `string` / `interface` / 闭包字段的 `struct` 逐字段浅拷贝其指针或双槽胖指针表示，并由 GC 按 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi) 精确追踪其中的 GC 引用槽（`class` 与 `string` 的 `obj_ptr`、`interface` 的 `data_ptr` 与闭包的 `env_ptr`，不追踪 `vtable_ptr` 与 `fn_ptr`）。
- 避免大 `struct` 拷贝或需要原地修改时，通过 `const ref` / `ref` 形参（见 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)、[`call-param-const-ref`](04-calls-and-lifecycle.md#call-param-const-ref)）或 `ptr[T]` / `const_ptr[T]` 借用传递。

### mem-union-pod

**无标签 `union` 的 POD / `unmanaged` 约束** `[DONE]`

- 无标签 `union` 的全部字段重叠于偏移 `0` 且无运行期判别位。
- 为保证精确 / 移动 GC 安全，**`union` 的全部实例字段必须为 `unmanaged`**（见 [`mem-unmanaged-def`](#mem-unmanaged-def)，禁止包含 `class`、`string`、动态 `interface` 或闭包字段）。
- `union` 因此恒属于 `unmanaged` 且可按位拷贝的值类型。

---

## 2. `unmanaged` 与四象限持有契约

本节规则同时兼容初期非移动 GC 与未来分代 / 移动压缩 GC。

### mem-unmanaged-def

**`unmanaged`（纯原生值类型）定义** `[DONE]`

不含任何 GC 强引用（`class`、`string`）、动态 `interface` 存在类型、闭包环境引用或 `IsStackOnly` 视图 / 引用捕获（见 [`mem-stack-only`](#mem-stack-only)）的值类型称为 `unmanaged`，涵盖：

- 全部基础标量类型（见 [`type-builtin-scalar`](02-types-and-conversions.md#type-builtin-scalar)）；
- `ptr[T]`、`const_ptr[T]`、`?ptr[T]`、`?const_ptr[T]`；
- 非 Ink `#[abi(...)]` 裸函数指针及其可空形态（不含 GC 闭包环境指针，见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)）；
- `RuntimeTypeInfo`（`.rodata` 静态只读反射元数据，不含可搬迁 GC 堆引用）、`Weak[T]`、`GcRoot[T]`（见 [`type-builtin-runtime`](02-types-and-conversions.md#type-builtin-runtime)）；
- `union`（由 [`mem-union-pod`](#mem-union-pod) 保证）；
- 全部字段 / 元素 / 变体载荷均为 `unmanaged` 的 `?T`、`struct`、`array`、`tuple`、`enum`。

> **注**：`string` 为 GC 托管的不可变单槽引用对象 `{obj_ptr}`（见 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound) 与 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)），**不属于 `unmanaged`**，禁止放入 `union` 字段或手动非 GC 原生指针 `ptr[T]`。

### mem-stack-only

**`IsStackOnly`（仅限栈上非逃逸视图）定义、传染与存储边界** `[DONE]`

为在不引入跨函数生命周期标注的前提下，从静态类型层面彻底封堵指向栈内存或 GC 托管 `class` 内部字段的视图 / 引用捕获逃逸至堆对象或全局变量（对标 C# `Span<T>` / `ref struct`），Ink 定义可传染类型属性 **`IsStackOnly`**（与纯编译期属性 [`ct-only-types`](08-comptime-and-metaprog.md#ct-only-types) 同构）：

- **基础 `IsStackOnly` 类型**：
  1. `slice[T]`、`mut_slice[T]`（只读 / 可变借用视图）；
  2. 含 `[ref]` / `[const ref]` 按引用捕获的匿名闭包类型（见 [`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref)）。
- **传染规则**：任意递归包含 `IsStackOnly` 字段、元素、载荷或按值捕获成员的复合值类型（`?T`、`struct`、`tuple`、`array`、`enum` 及匿名闭包类型）自动标记为 `IsStackOnly`（`union` 受 [`mem-union-pod`](#mem-union-pod) 约束仅允许 `unmanaged`，天然不包含 `IsStackOnly`）。
- **允许位置**：局部变量、函数 / 方法形参、按值返回值（受 [`escape-static-checks`](#escape-static-checks) 约束）以及同步泛型模板类型实参（含静态 `where (T is Iface)` 约束，如 `std.core` 的切片 `Iterable` / `Iterator` 实现与泛型回调 `template[F: type]`）。
- **静态存储与堆逃逸禁令**：**严格禁止**将任意 `IsStackOnly` 类型用于以下位置：
  1. **`class` 实例字段**（禁止视图或引用捕获闭包进入 GC 堆对象）；
  2. **运行期全局变量与类型静态变量**（模块顶层运行期 `var` / `const` 及复合类型 `static var` / `static const`）；
  3. **擦除装箱至 GC 堆的默认 Ink ABI 函数值 `func(...) -> R`**（`IsStackOnly` 匿名闭包仅允许保留匿名值类型留在栈上直接调用或传给泛型模板，见 [`closure-fn-value`](04-calls-and-lifecycle.md#closure-fn-value)、[`closure-capture-value`](04-calls-and-lifecycle.md#closure-capture-value)、[`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref)）；
  4. **`ptr[T]` / `const_ptr[T]` 的目标类型与 `union` 字段**（与 [`mem-unmanaged-def`](#mem-unmanaged-def) 及 [`mem-quadrant`](#mem-quadrant) 一致；基于 `class` 或原生堆 `ptr[T]` 实现的动态容器如 `List[slice[T]]` 在模板实例化时自动被拒绝）。
- **`.rodata` 纯编译期常量豁免**：仅限编译期求值并物化至只读数据区的 `comptime const` / `static comptime const`（含挂载期物化的 `retention = AttrRetention.Runtime` 静态表，见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)）允许包含静态只读 `slice[T]`（因其运行期只读、不可能被写入运行期借用）；运行期读取该常量时，按值产出具有静态寿命（`Static`）的栈上 `slice[T]` 视图。

### mem-quadrant

**`class` 与 `struct` 四象限持有契约** `[DONE]`

| 持有方向 | 语义与安全契约 |
| :--- | :--- |
| **`class` → `class`**（GC 全托管） | 强引用 `MyClass` 与 `Weak[MyClass]` 均由 GC 自动管理；对象迁移时自动更新地址，`Weak[MyClass]` 在目标回收后自动置 `null`。 |
| **`class` → `struct`**（内联值或原生指针自管） | `class` 可直接按值内嵌任意非 `IsStackOnly` 的 `struct`（见 [`mem-class-gc`](#mem-class-gc) 与 [`mem-stack-only`](#mem-stack-only)，其内部的 `class` 字段随宿主一起由 GC 追踪），也可通过 `ptr[S]` / `const_ptr[S]` 持有手动分配的原生内存或外部 `struct`；GC 扫描 `class` 时直接忽略 `ptr` / `const_ptr` 字段（不追踪、不释放），生命周期完全由开发者管理，错用属未定义行为（UB）。 |
| **`struct` → `class`**（严禁裸指针穿透 GC 堆） | 遵守下列 4 条强制约束（见下文）。 |
| **`struct` → `struct`**（C++ 性能侧） | 允许自由使用按值、`ref`、`ptr[T]` / `const_ptr[T]`、`slice[T]` / `mut_slice[T]`；原生指针与切片不保活底层栈或手动分配对象，超期访问属 UB，编译期明显必悬垂模式按 [`escape-static-checks`](#escape-static-checks) 静态拦截。 |

**`struct` → `class` 四条强制约束**：

1. **托管区自动追踪**：`struct` 位于栈上、其他 `class` 内或 GC 托管数组内时，其 `class` 强引用字段由编译器生成的 StackMap / TypeMap 精确追踪（持有期间宿主 `class` 绝不回收，移动式 GC 迁移时自动更新槽位地址）。
2. **非 GC 原生内存限制**：手动非 GC 内存与 `ptr[T]` 仅允许存放 `unmanaged` 类型；非 GC 原生内存中的 `struct` 如需持有 `class`，统一使用基于运行时 Handle / Root Table 的 `Weak[MyClass]`（迁移自动更新、回收自动置 `null`）或显式 `GcRoot.alloc(obj)` / `root.free()` 管理的 `GcRoot[MyClass]`。
3. **禁止穿透取裸指针**：**禁止**对 `class` 实例字段或来源未知的 `ref` / `const ref` 形参直接取裸 `ptr[T]` / `const_ptr[T]`。
4. **短时栈内借用自动 Pin**：短时栈内借用 `class` 内部值字段（如 `p.items.push(x)` 的 `ref self`、完整语句内的 `parse(p.header)` 或 `for (x in p.header)` 非逃逸切片）受 [`mem-stack-only`](#mem-stack-only)（禁止进入全局 / `class` 字段 / 动态容器 / 擦除闭包）与 [`escape-class-field-slice`](#escape-class-field-slice)（禁止跨越所在完整语句逃逸）双重静态保护；运行时在所在完整语句执行期间通过**自动 Pin 宿主 `class`**（或移动式 GC 的栈上托管内部指针）保证对象存活与地址稳定。

---

## 3. 可变性（`var` / `const`）与地点分类

### place-category

**表达式地点分类（Place Classification）** `[DONE]`

每个值表达式在静态语义上归属以下三类之一：

- **`MutablePlace`（可变左值）**：`var` 局部变量 / 全局变量 / 按值形参、`ref` 形参 / 捕获、可变值类型的 `var` 字段或数组元素、`mut_slice[T]` 下标元素、`ptr[T]` 解引用目标、`class` 实例的 `var` 字段。
- **`ConstPlace`（只读左值）**：`const` 绑定、已物化 `.rodata` 的 `comptime const` 常量、`const ref` 形参 / 捕获、只读字段、`slice[T]` 下标元素、`const_ptr[T]` 解引用目标。
- **`Rvalue`（临时右值）**：字面量、函数按值返回值、算术 / 构造表达式结果等无持久存储槽的临时值。
- **匿名忽略位 `_`**：`_` 不属于可读取的值表达式，**仅允许**作为普通赋值 `=` 的左值（如 `_ = foo();`）或元组解构左值的忽略位（如 `(_, b) = pair();`）；禁止对 `_` 执行复合赋值（如 `_ += 1;`）、取地址、绑定 `ref` / `const ref` 或在其他表达式位置求值（对应 BNF `PrimaryExpr` 约束）。

### place-const-value

**值类型 `const` 深度不可变语义** `[DONE]`

`const` 采用**绑定级不可重赋值语义**。对值类型（标量、`struct`、`enum`、`union`、`array`、`tuple`）表现为**深度不可变**：

- 禁止对绑定本身重新赋值；
- 禁止修改其任意嵌套字段或数组 / 元组元素；
- 禁止绑定到可写 `ref` 形参（[`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)）或调用 `ref self` 方法；
- 禁止隐式转为 `mut_slice[T]`（[`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr)）或取可变 `ptr[T]`（[`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)）。

### place-const-ref-view

**引用类型与视图 / 指针的浅绑定语义** `[DONE]`

- **引用类型（`class` 与 `string`）**：`const c: MyClass` 为**浅绑定不可重赋值**——禁止对变量 `c` 本身重新绑定（`c = other` 非法），但允许通过 `c` 访问和修改 `MyClass` 内部声明为 `var` 的实例字段；若需类实例内容不可变，由字段自身的 `const` 声明或 `const ref self` 方法约束表达；`string` 本身为不可变 GC 对象，无论绑定为 `var` 或 `const` 均不可原地修改字符内容（`var s: string` 仅允许重绑定指向新字符串）。
- **视图与指针类型（`slice[T]`、`mut_slice[T]`、`ptr[T]`、`const_ptr[T]`）**：同样为**浅绑定不可重赋值**——变量上的 `var` / `const` 仅决定能否对切片或指针变量自身重新赋值，元素或指向目标是否可写完全由类型本身（只读 vs 可变）决定：
  - 通过只读 `slice[T]` 下标或 `const_ptr[T]` 解引用得到的地点为 `ConstPlace`（值类型元素深度只读，`class` 元素禁止重绑定槽位但允许修改其 `var` 字段）；
  - 通过 `mut_slice[T]` 下标或 `ptr[T]` 解引用得到的地点为 `MutablePlace`。

---

## 4. 借用视图、底层指针与引用捕获的寿命边界与逃逸规则

### escape-lifetime

**真实寿命边界** `[DONE]`

借用目标的寿命以**被引用对象的实际生命周期**为准，而非所属函数栈帧的存活期：

- **块内局部变量（含 `for` / `while` 循环体内声明的变量）**：寿命自初始化完成起，止于**声明它的最内层词法块结束**（含单次循环迭代结束、`break` / `continue` / `return` 离开该块，即栈槽可复用点）；即使外层函数栈帧仍在运行，离开内层块后该变量寿命亦已结束。
- **同块变量相对寿命**：按声明顺序进入作用域，退出时相关 `defer` 按 [`drop-order`](04-calls-and-lifecycle.md#drop-order) LIFO 逆序执行，先声明变量在静态寿命序上严格长寿于后声明变量。
- **临时右值**：寿命止于所在完整语句结束。
- **全局变量与已物化 `.rodata` `comptime const` 常量**：静态寿命（`Static`），程序运行期全程有效。
- **手动分配的原生 `ptr[T]` 内存**：由开发者自行保证从分配至释放的有效期。

### escape-ub-contract

**非拥有契约、静态拦截与 UB 责任边界** `[DONE]`

- `slice[T]`、`mut_slice[T]`、`ptr[T]`、`const_ptr[T]`、闭包的按引用捕获 `[ref y]` / `[const ref y]`（见 [`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref)），以及**递归包含上述借用成分的复合值类型（`?T` / `struct` / `tuple` / `array` / `enum` / `union`）与按值捕获闭包（[`closure-capture-value`](04-calls-and-lifecycle.md#closure-capture-value)）**，均**不保活**底层栈对象或手动分配对象（即使闭包环境本身擦除装箱至 GC 堆，GC 亦不保活其中的底层借用目标）。
- 在目标真实寿命（[`escape-lifetime`](#escape-lifetime)）结束后读写或调用上述借用句柄（含经由可空值、聚合或闭包间接访问），均属未定义行为（UB）。
- **静态硬拦截与调用者责任分界**：Ink 不引入跨函数生命周期参数标注；编译器通过 [`mem-stack-only`](#mem-stack-only) 阻止非拥有视图与引用捕获进入堆 / 全局存储，并通过过程内借用来源追踪静态硬拦截 [`escape-static-checks`](#escape-static-checks) 规定的五类必悬垂逃逸（含经由局部变量、可空包装、聚合构造与按值捕获闭包透传的借用）；超出过程内追踪边界的借用（如形参传入的指针 / 切片、手动原生堆 `ptr[T]` 或经由不透明调用封装进聚合的借用）允许在各自类型边界（含 [`mem-stack-only`](#mem-stack-only) 约束）内传递与返回，其底层目标在后续读写或闭包调用期间的存活期完全由调用方负责保证。

### escape-static-checks

**编译期必悬垂模式的静态硬拦截** `[DONE]`

**过程内借用来源传播（Provenance Propagation）**：局部存储来源的 `slice[T]` / `mut_slice[T]`、`ptr[T]` / `const_ptr[T]`、`[ref]` / `[const ref]` 闭包，以及源自 `class` 实例内联 `array` 字段或 GC `string` 的切片，在同函数内经由局部变量绑定、**可空包装（`T -> ?T` 及多层 `??T`）**、聚合构造（`struct` / `tuple` / `array` / `enum` / `union`）或**按值捕获闭包**（如 `lambda[p]`、`lambda[p = &x]`、`lambda[v]`、`lambda[inner]`）包装传递后，其结果整体继承全部组成成分中**最短的局部借用寿命 / GC 对象（`class` 字段或 `string`）借用来源标记**；同理，上述值的只读退化（`mut_slice[T] -> slice[T]`、`ptr[T] -> const_ptr[T]`）、解包（控制流收窄、`match` 绑定）、成员 / 下标提取（含可选链 `?.`）以及合并表达式（空合并 `??`、运行期 `if` / `match` 分支）均同样继承全部参与成分中最短的局部借用寿命 / GC 对象借用来源标记（`null` 本身不携带局部借用来源），并持续受以下五条规则硬拦截：

#### escape-return-local

**禁止直接或透传 `return` 指向局部存储的借用**

禁止函数返回由局部 `array` / 局部变量直接取得，或经由可空包装、聚合构造与按值捕获闭包透传携带的 `slice[T]` / `mut_slice[T]`、`ptr[T]` / `const_ptr[T]` 或含 `[ref]` / `[const ref]` 捕获的局部闭包（除非全部借用成分的来源均为静态全局变量 / `.rodata` 常量、形参传入的有效切片 / 指针或手动原生堆分配）。

#### escape-outer-slot

**禁止内层块或同块后声明变量的借用向外逃逸**

禁止将内层词法块（含循环体）局部变量直接取得，或经由可空包装、聚合构造与按值捕获闭包透传携带的借用值（切片、指针、含引用捕获闭包或携带上述成分的可空值 / 聚合 / 闭包）赋值给声明在**更外层词法块**或同块**更早声明**的变量（正面拦截内层块结束与同块逆序 `defer` 清理悬垂）。

#### escape-temp-array-slice

**禁止临时右值数组初始化跨语句切片变量**

临时右值数组（如 `[1, 2, 3]`、`makeArr()`）仅可在完整调用语句实参位置临时转为只读 `slice[T]`（见 [`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr)），用于初始化或赋值给变量时直接报错。

#### escape-class-field-slice

**禁止 `class` 内部值字段与 GC `string` 的切片和借用跨越语句或函数边界逃逸**

为同时兼容初期简单自动 Pin GC 与未来移动压缩 GC，从 `class` 实例内部值字段或 GC 托管 `string` 产生的切片（如 `s.bytes()` / `s.subslice(...)` 产出的 `slice[u8]`）与 `ref` / `const ref` 借用严格限定在**所在完整语句**内消费（如完整调用语句 `parse(h.header)`、`parse(s.bytes())`、`process(sub(h.header))`、`h.items.push(x)`、语句内读写 `h.header[0]` 或 `for (x in h.header)` 循环语句），在 [`mem-stack-only`](#mem-stack-only) 禁止所有 `IsStackOnly` 类型进入全局 / `class` 字段 / 动态容器 / 擦除闭包的基础上，追加以下三条静态硬拦截：

1. **禁止跨语句留存或返回**：源自 `class` 实例内联 `array` 字段或 GC `string` 的切片（含携带该来源标记的可空值、聚合与栈上匿名闭包）**禁止**用于初始化或赋值给跨语句变量（即使该变量位于栈上），亦禁止 `return`（仅当 `string` 来源静态可证明为 `.rodata` 静态字面量 / `comptime const` 时豁免，与 [`mem-stack-only`](#mem-stack-only) 的 `.rodata` 静态寿命视图一致）；
2. **调用返回值保守继承**：若一次函数或方法调用的任意实参（含 `ref self` / `const ref self`）直接借用了 `class` 实例值字段或 GC `string`，或携带对应的 GC 对象借用来源标记，且该调用的返回类型为 `IsStackOnly`（例如 `id(h.header)`、`h.buf.view()`、`s.bytes()`），则其返回值自动继承该 GC 对象借用来源标记，同样仅限当前完整语句内消费（禁止赋值跨语句变量或 `return`）；
3. **禁止同调用输出实参暗渡**：当一次调用存在上述 GC 对象借用实参时，**禁止**同次调用传入可写 `IsStackOnly` 输出实参（即类型为 `IsStackOnly` 的 `ref` 形参，或元素递归包含 `IsStackOnly` 的 `mut_slice` 形参），防止被调函数经输出参数将 `class` 或 `string` 内部切片写回调用方外层栈槽（例如 `sneak(h.header, outSlice)`）。

> **演进注记**：上述语句级限制保证运行时仅靠语句期自动 Pin 即可 100% 守住 `class` GC 安全不变量；若未来运行时引入全栈托管内部指针 GC，可向后兼容地放宽“跨语句局部栈变量”限制，而不改变 [`mem-stack-only`](#mem-stack-only) 堆逃逸禁令。

#### escape-temp-ptr-capture

**禁止对临时右值取持久指针或做引用捕获**

`[ref x = expr]`、`[const ref x = expr]` 与取指针目标 `&expr` 均禁止绑定临时右值（闭包需捕获表达式结果时统一使用按值初始化捕获 `[x = expr]`，见 [`closure-capture-value`](04-calls-and-lifecycle.md#closure-capture-value)）。

```ink
struct View {
    var data: slice[i32];
}

func badReturn() -> slice[i32] {
    var local = [1, 2, 3];
    return local;              // Error: escape-return-local
}

func badReturnNullable() -> ?ptr[i32] {
    var x: i32 = 0;
    const p: ?ptr[i32] = &x;
    return p;                  // Error: escape-return-local（可空包装仍继承局部借用来源）
}

func badReturnCoalesce(fallback: ptr[i32]) -> ptr[i32] {
    var x: i32 = 0;
    const p: ?ptr[i32] = &x;
    return p ?? fallback;      // Error: escape-return-local（?? 继承参与成分中较短寿命）
}

func badCapturePtr() -> func() -> i32 {
    var x: i32 = 1;
    const p = &x;
    return lambda[p]() => *p;  // Error: escape-return-local（按值捕获局部指针仍继承局部借用来源）
}

func badCaptureView() -> func() -> i32 {
    var local = [1, 2, 3];
    const v = View(data = local);
    return lambda[v]() => v.data[0]; // Error: mem-stack-only & escape-return-local（View 含切片属 IsStackOnly，禁止擦除为 func(...)）
}

class Holder {
    public var header: array[u8, 64];
    // public var leaked: slice[u8]; // Error: mem-stack-only（class 字段禁止存放 IsStackOnly 类型）
}

func id(s: slice[u8]) -> slice[u8] {
    return s;
}

func badClassSlice(h: Holder) -> void {
    // const s: slice[u8] = h.header;      // Error: escape-class-field-slice（禁止跨语句留存）
    // const s2: slice[u8] = id(h.header); // Error: escape-class-field-slice（返回值继承 class 字段借用来源）
    const n = id(h.header).len();          // OK: 整条语句内自动 Pin h 并完成消费
}

func badOuter() -> void {
    var s: ?slice[i32] = null;
    {
        var inner = [1, 2];
        s = inner;             // Error: escape-outer-slot
    }
}

func badTemp() -> void {
    var s: slice[i32] = [1, 2]; // Error: escape-temp-array-slice
}
```
