# 03. 内存模型、可变性与借用逃逸 `[DONE]`

本册定义 Ink 的双轨内存模型（GC 托管 `class` + 确定性值语义 `struct` + POD `union`）、破坏性移动所有权、`unmanaged` 四象限持有契约、表达式地点分类与可变性规则，以及借用视图 / 底层指针 / 引用捕获的寿命边界与静态逃逸拦截。

- **前置参考**：[02-types-and-conversions.md](02-types-and-conversions.md)（`slice`/`mut_slice`/`ptr`/`const_ptr`/`Weak`/`GcRoot` 与隐式转换）
- **后续关联**：[04-calls-and-lifecycle.md](04-calls-and-lifecycle.md)（传参、构造析构与闭包捕获）

---

## 1. 值类型、引用类型与 `union` 的内存模型

### mem-class-gc

**`class` 引用语义与 GC 托管边界** `[DONE]`

- `class` 采用引用语义，在堆上分配并由 **GC（垃圾回收）** 自动管理对象生命周期。
- **`class` 禁止声明 `__deinit__`**（语言不引入非确定性 GC Finalizer）。
- **`class` 禁止直接按值内嵌定义有 `__deinit__`（或递归包含需析构字段）的 `struct` 字段**。
- 非托管资源的确定性释放统一使用 `struct` RAII + `defer`（见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)），或 `class` 显式 `close()` 配合 `defer`。

### mem-struct-value

**`struct` 值语义与确定性生命周期** `[DONE]`

- `struct` 遵循 C++ 风格的值语义与确定性生命周期（栈 / 内联存储）。
- `struct` 支持确定性析构方法 `func __deinit__(ref self) -> void`（销毁顺序见 [`drop-order`](04-calls-and-lifecycle.md#drop-order) 与 [`drop-aggregate`](04-calls-and-lifecycle.md#drop-aggregate)）。

### mem-struct-copy

**`struct` 拷贝协议** `[DONE]`

- 未定义 `__deinit__` 且全部字段均可隐式拷贝的 `struct`，默认支持隐式逐字段拷贝（POD 直接按位拷贝）。
- 定义了 `__deinit__`（或递归包含不可隐式拷贝字段）的 `struct`，**默认禁止隐式浅拷贝**；试图按值拷贝直接报编译错误，从根源消除 Double-Free。
- 若需析构的 `struct` 需要支持值拷贝，必须显式实现拷贝协议 `func __copy__(const ref self) -> Self`；否则仅允许通过 `ref` / `const ref` 借用传递、直接构造 / 返回值优化（RVO）或显式破坏性移动 [`mem-move-destructive`](#mem-move-destructive) 传递。

### mem-move-destructive

**破坏性移动语义 `move(expr)`** `[DONE]`

- `move(expr)` 是归属 `std.builtin` 的编译器内建原语（见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)），不新增语言关键字，**不引入 `__move__` 协议与右值引用**。
- 执行 `move(x)` 时，按位搬移 `x` 的所有权至目标位置，并在控制流分析中将原局部绑定 `x` 静态标记为**已移出（Moved-From）**：
  - 移出后禁止读取或使用 `x`；
  - 若 `x` 为 `var` 绑定，在对其整体重新赋值后恢复为有效状态；
  - 离开词法块时跳过已移出槽位的 `__deinit__`；若仅在部分控制流分支中移出，编译器自动在栈上生成布尔 `DropFlag` 决定离开作用域时是否调用 `__deinit__`。

```ink
var a = File.open("a.txt");
var b = move(a);   // OK: a 标记为已移出，离开作用域时不析构 a
// a.read();       // Error: 读取已移出绑定
a = File.open("c.txt"); // OK: var 绑定整体重新赋值后恢复有效
```

### mem-move-places

**`move(expr)` 的合法地点边界** `[DONE]`

- **允许**：对局部拥有绑定（含 `var` 与 `const` 局部绑定以及按值形参）整体执行 `move(x)`。
- **禁止**：直接对 `ref` / `const ref` 形参、全局变量、`slice` / `mut_slice` / `ptr` / `const_ptr` 元素或 `class` 实例字段执行 `move`。
- 需要从可变地点换出所有权时，统一使用标准库 `swap(ref a, ref b)`。

### mem-assign-overwrite

**覆盖赋值与自赋值安全** `[DONE]`

- 对已初始化左值执行 `a = b;`（拷贝）或 `a = move(b);`（移动）时，求值顺序固定为：
  1. 完成右侧求值、拷贝或搬移，得到新值；
  2. 对 `a` 原值执行 `__deinit__`（若需析构）；
  3. 将新值写入 `a`。
- 该顺序天然保证 `a = a;` 自赋值不会提前破坏原对象。

### mem-union-pod

**无标签 `union` 的 POD / `unmanaged` 约束** `[DONE]`

- 无标签 `union` 的全部字段重叠于偏移 `0` 且无运行期判别位。
- 为保证精确 / 移动 GC 安全及确定性析构语义，**`union` 的全部实例字段必须为 `unmanaged`（见 [`mem-unmanaged-def`](#mem-unmanaged-def)）且平凡可析构、平凡可拷贝**（禁止包含 `class`、动态 `interface`、闭包或任何需析构的 `struct` / 复合类型字段）。
- `union` 因此恒属于 `unmanaged` 且可隐式按位拷贝的值类型。

---

## 2. `unmanaged` 与四象限持有契约

本节规则同时兼容初期非移动 GC 与未来分代 / 移动压缩 GC。

### mem-unmanaged-def

**`unmanaged`（纯原生值类型）定义** `[DONE]`

不含任何 GC `class` 强引用、动态 `interface` 存在类型或闭包环境引用的值类型称为 `unmanaged`，涵盖：

- 全部基础标量类型（见 [`type-builtin-scalar`](02-types-and-conversions.md#type-builtin-scalar)）；
- `ptr[T]`、`const_ptr[T]`、`?ptr[T]`、`?const_ptr[T]`；
- `Weak[T]`、`GcRoot[T]`（见 [`type-stdlib-bridge`](02-types-and-conversions.md#type-stdlib-bridge)）；
- `union`（由 [`mem-union-pod`](#mem-union-pod) 保证）；
- 全部字段 / 元素 / 变体载荷均为 `unmanaged` 的 `struct`、`array`、`tuple`、`enum`。

### mem-quadrant

**`class` 与 `struct` 四象限持有契约** `[DONE]`

| 持有方向 | 语义与安全契约 |
| :--- | :--- |
| **`class` → `class`**（GC 全托管） | 强引用 `MyClass` 与 `Weak[MyClass]` 均由 GC 自动管理；对象迁移时自动更新地址，`Weak[MyClass]` 在目标回收后自动置 `null`。 |
| **`class` → `struct`**（原生指针自管） | `class` 可按值内嵌不含 `__deinit__` 的 `struct`（见 [`mem-class-gc`](#mem-class-gc)），也可通过 `ptr[S]` / `const_ptr[S]` 持有手动分配的原生内存或外部 `struct`；GC 扫描 `class` 时直接忽略 `ptr` / `const_ptr` 字段（不追踪、不释放），生命周期完全由开发者管理，错用属未定义行为（UB）。 |
| **`struct` → `class`**（严禁裸指针穿透 GC 堆） | 遵守下列 4 条强制约束（见下文）。 |
| **`struct` → `struct`**（C++ 性能侧） | 允许自由使用按值、`ref`、`ptr[T]` / `const_ptr[T]`、`slice[T]` / `mut_slice[T]`；原生指针与切片不保活底层栈或手动分配对象，超期访问属 UB，编译期明显必悬垂模式按 [`escape-static-checks`](#escape-static-checks) 静态拦截。 |

**`struct` → `class` 四条强制约束**：

1. **托管区自动追踪**：`struct` 位于栈上、其他 `class` 内或 GC 托管数组内时，其 `class` 强引用字段由编译器生成的 StackMap / TypeMap 精确追踪（持有期间宿主 `class` 绝不回收，移动式 GC 迁移时自动更新槽位地址）。
2. **非 GC 原生内存限制**：手动非 GC 内存与 `ptr[T]` 仅允许存放 `unmanaged` 类型；非 GC 原生内存中的 `struct` 如需持有 `class`，统一使用基于运行时 Handle Table 的 `Weak[MyClass]`（迁移自动更新、回收自动置 `null`）或带 `__deinit__` 自动注销的 `GcRoot[MyClass]`。
3. **禁止穿透取裸指针**：**禁止**对 `class` 实例字段或来源未知的 `ref` / `const ref` 形参直接取裸 `ptr[T]` / `const_ptr[T]`。
4. **短时栈内借用自动 Pin**：短时栈内借用 `class` 内部值字段（如 `p.items.push(x)` 的 `ref self`、调用实参位 `parse(p.header)` 的非逃逸切片）严禁逃逸到堆对象、全局变量或跨出宿主存活期（见 [`escape-class-field-slice`](#escape-class-field-slice)），运行时在调用期通过**自动 Pin 宿主 `class`**（或移动式 GC 的栈上托管内部指针）保证对象存活与地址稳定。

---

## 3. 可变性（`var` / `const`）与地点分类

### place-category

**表达式地点分类（Place Classification）** `[DONE]`

每个值表达式在静态语义上归属以下三类之一：

- **`MutablePlace`（可变左值）**：`var` 局部变量 / 全局变量 / 按值形参、`ref` 形参 / 捕获、可变值类型的 `var` 字段或数组元素、`mut_slice[T]` 下标元素、`ptr[T]` 解引用目标、`class` 实例的 `var` 字段。
- **`ConstPlace`（只读左值）**：`const` 绑定、已物化 `.rodata` 的 `comptime const` 常量、`const ref` 形参 / 捕获、只读字段、`slice[T]` 下标元素、`const_ptr[T]` 解引用目标。
- **`Rvalue`（临时右值）**：字面量、函数按值返回值、算术 / 构造表达式结果等无持久存储槽的临时值。

### place-const-value

**值类型 `const` 深度不可变语义** `[DONE]`

`const` 采用**绑定级不可重赋值语义**。对值类型（标量、`struct`、`enum`、`union`、`array`、`tuple`）表现为**深度不可变**：

- 禁止对绑定本身重新赋值；
- 禁止修改其任意嵌套字段或数组 / 元组元素；
- 禁止绑定到可写 `ref` 形参（[`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)）或调用 `ref self` 方法；
- 禁止隐式转为 `mut_slice[T]`（[`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr)）或取可变 `ptr[T]`（[`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)）。

### place-const-ref-view

**引用类型与视图 / 指针的浅绑定语义** `[DONE]`

- **引用类型（`class`）**：`const c: MyClass` 为**浅绑定不可重赋值**——禁止对变量 `c` 本身重新绑定（`c = other` 非法），但允许通过 `c` 访问和修改 `MyClass` 内部声明为 `var` 的实例字段；若需类实例内容不可变，由字段自身的 `const` 声明或 `const ref self` 方法约束表达。
- **视图与指针类型（`slice[T]`、`mut_slice[T]`、`ptr[T]`、`const_ptr[T]`）**：同样为**浅绑定不可重赋值**——变量上的 `var` / `const` 仅决定能否对切片或指针变量自身重新赋值，元素或指向目标是否可写完全由类型本身（只读 vs 可变）决定：
  - 通过只读 `slice[T]` 下标或 `const_ptr[T]` 解引用得到的地点为 `ConstPlace`（值类型元素深度只读，`class` 元素禁止重绑定槽位但允许修改其 `var` 字段）；
  - 通过 `mut_slice[T]` 下标或 `ptr[T]` 解引用得到的地点为 `MutablePlace`。

---

## 4. 借用视图、底层指针与引用捕获的寿命边界与逃逸规则

### escape-lifetime

**真实寿命边界** `[DONE]`

借用目标的寿命以**被引用对象的实际生命周期**为准，而非所属函数栈帧的存活期：

- **块内局部变量（含 `for` / `while` 循环体内声明的变量）**：寿命自初始化完成起，止于**声明它的最内层词法块结束**（含单次循环迭代结束、`break` / `continue` / `return` 离开该块，即 `__deinit__` 执行或栈槽可复用点）；即使外层函数栈帧仍在运行，离开内层块后该变量寿命亦已结束。
- **同块变量相对寿命**：按 [`drop-order`](04-calls-and-lifecycle.md#drop-order) LIFO 逆序销毁，先声明变量严格长寿于后声明变量。
- **临时右值**：寿命止于所在完整语句结束。
- **全局变量与已物化 `.rodata` `comptime const` 常量**：静态寿命（`Static`），程序运行期全程有效。
- **手动分配的原生 `ptr[T]` 内存**：由开发者自行保证从分配至释放的有效期。

### escape-ub-contract

**非拥有契约与 UB 边界** `[DONE]`

- `slice[T]`、`mut_slice[T]`、`ptr[T]`、`const_ptr[T]` 以及闭包的按引用捕获 `[ref y]` / `[const ref y]`（见 [`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref)）均**不保活**底层栈对象或手动分配对象。
- 在目标真实寿命（[`escape-lifetime`](#escape-lifetime)）结束后读写或调用上述借用句柄，均属未定义行为（UB）。

### escape-static-checks

**编译期必悬垂模式的静态硬拦截** `[DONE]`

编译器必须对以下五类明显必悬垂模式直接**报编译错误**：

#### escape-return-local

**禁止直接 `return` 指向局部存储的借用**

禁止函数返回由局部 `array` / 局部变量转换或取得的 `slice[T]` / `mut_slice[T]`、`ptr[T]` / `const_ptr[T]` 或含 `[ref]` / `[const ref]` 捕获的局部闭包（除非来源为静态全局变量 / `.rodata` 常量或形参传入的有效切片 / 指针）。

#### escape-outer-slot

**禁止内层块或同块后声明变量的借用向外逃逸**

禁止将内层词法块（含循环体）局部变量产生的切片、指针或含引用捕获闭包直接赋值给声明在**更外层词法块**或同块**更早声明**的变量（正面拦截内层块结束与同块逆序析构悬垂）。

#### escape-temp-array-slice

**禁止临时右值数组初始化跨语句切片变量**

临时右值数组（如 `[1, 2, 3]`、`makeArr()`）仅可在完整调用语句实参位置临时转为只读 `slice[T]`（见 [`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr)），用于初始化或赋值给变量时直接报错。

#### escape-class-field-slice

**禁止 `class` 内部数组字段的切片逃逸**

源自 `class` 实例内联 `array` 字段的切片仅限在宿主存活的借用作用域内使用，禁止返回或存入 `class` 字段、普通 `struct` 字段、全局变量及动态容器。

#### escape-temp-ptr-capture

**禁止对临时右值取持久指针或做引用捕获**

`[ref x = expr]`、`[const ref x = expr]` 与取指针目标 `&expr` 均禁止绑定临时右值（闭包需捕获表达式结果时统一使用按值初始化捕获 `[x = expr]`，见 [`closure-capture-value`](04-calls-and-lifecycle.md#closure-capture-value)）。

```ink
func badReturn() -> slice[i32] {
    var local = [1, 2, 3];
    return local;              // Error: escape-return-local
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
