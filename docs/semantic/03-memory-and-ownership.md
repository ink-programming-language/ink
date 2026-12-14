# 03. 内存模型、GC 清理队列、`unsafe` 安全边界与借用逃逸 `[DONE]`

本册定义非移动精确增量 GC 托管的 `class`、跨帧原生资源受限清理队列（`GcCleanup`）、按值拷贝的 `struct` 与无标签 `union` 的内存模型、`Safe` 与 `unsafe` 安全边界，以及 `unmanaged` 类型、地点分类、可变性和借用逃逸规则。

- **前置参考**：[02-types-and-conversions.md](02-types-and-conversions.md)（`slice`/`mut_slice`/`ptr`/`const_ptr`/`Weak`/`GcRoot`/`GcCleanupToken` 与隐式转换）
- **后续关联**：[04-calls-and-lifecycle.md](04-calls-and-lifecycle.md)（传参、构造、`defer` 与闭包捕获）

---

## 1. 值类型、引用类型、清理队列与 `unsafe` 安全边界

### mem-class-gc

**`class` 引用语义与非移动精确增量 GC 边界** `[DONE]`

- `class` 采用引用语义，在堆上分配并由 **非移动精确增量 GC** 自动管理对象生命周期（对象存活期内地址恒定，仅回收不搬迁，支持增量三色标记与写屏障以控制帧时间停顿）。
- 语言**不设 `struct` 用户析构函数（无 `__deinit__`），也不设允许对象复活或在 GC 扫描线程执行任意用户代码的通用 Finalizer**；`class` 可直接按值内嵌任意非 `IsStackOnly` 的 `struct` 字段（见 [`mem-stack-only`](#mem-stack-only)）。
- 栈内短期原生资源通过显式 `close()` / `free()` / `dispose()` 配合 `defer` 确定性释放（见 [`drop-order`](04-calls-and-lifecycle.md#drop-order)）；跨多帧存活的 `class` 持有 GPU / 物理 / 原生内存句柄时，通过 `std.core.Disposable` 配合 [`mem-gc-cleanup`](#mem-gc-cleanup) 受限主线程安全点清理队列实现确定性释放与 GC 兜底回收。

### mem-gc-cleanup

**跨帧原生资源受限清理队列（`GcCleanup` / `GcCleanupToken`）与 `std.core.Disposable`** `[DONE]`

为解决游戏引擎中跨帧存活的 `class`（如 `Texture`、`Mesh`、`AudioClip`、原生缓冲包装类）持有底层 GPU / OS / 原生堆句柄时既要避免泄漏、又要杜绝传统 Finalizer 导致的对象复活与跨线程图形上下文竞态问题，Ink 提供解耦的确定性释放与受限 GC 清理队列机制：

- **确定性释放协议（`std.core.Disposable`）**：`std.core` 提供标准接口 `public interface Disposable { func dispose(ref self) -> void; }`（值类型按 [`iface-class-ref-self`](06-oop-and-interfaces.md#iface-class-ref-self) 严格以 `ref self` 兑现以支持原地置空句柄，`class` 自动以 `self` 兑现）；调用方优先通过 `dispose()` 或 `defer obj.dispose();` 在明确时机释放资源。
- **受限清理登记（`std.builtin.GcCleanup`）**：
  - `GcCleanup.register[H: type](owner: OwnerClass, handle: H, cleanup: unsafe func(H) -> void) -> GcCleanupToken`（同时支持省略显式 `[H]` 推导，并允许传入 Safe 的 `func(H) -> void` 按 [`conv-implicit-callable`](02-types-and-conversions.md#conv-implicit-callable) 隐式转为 `unsafe func(H) -> void`）；
  - **严格类型约束**：
    1. `owner` 必须为具体 `class` 实例引用；
    2. 原生句柄类型 `H` 必须满足 **`isUnmanaged(H) == true`**（[`mem-unmanaged-def`](#mem-unmanaged-def)），**禁止捕获或携带 `owner` 或任何 GC 引用**；
    3. `cleanup` 必须为无捕获静态函数值（`env_ptr == null`，编译期若静态传入带捕获 `lambda` 直接报错；若经动态 `func(H) -> void` 传入非空 `env_ptr` 触发确定性运行期陷阱），防止清理回调间接保活 `owner` 导致永久无法回收。
- **主线程安全点消费与静态无复活保证**：
  - 当非移动精确增量 GC 判定 `owner` 不可达并回收其内存时，GC **不在标记/清扫线程直接执行 `cleanup`**，而是将 `(handle, cleanup)` 追加至运行时**受限清理队列**；
  - 宿主/引擎在主线程安全点（如每帧末、关卡卸载点或受控关闭前）显式调用 `GcCleanup.drain()`（或由运行时帧泵驱动），按入队顺序弹出并执行 `cleanup(handle)`（`GcCleanup.drain()` 本身为 Safe 入口；注册 `unsafe` 清理回调时须在 `unsafe` 上下文中调用 `register`）；
  - 因为 `cleanup` 仅接收 `unmanaged` 原生句柄 `H`、绝不接收已死 `owner`，**静态彻底杜绝对象复活、打破三色标记不变式以及跨线程释放图形/音频上下文的竞态问题**。
- **确定性取消（防止 Double-Free）**：
  - `GcCleanupToken` 为轻量 `unmanaged` 值句柄（禁止 `comptime` 物化），支持幂等的 `token.cancel() -> bool`（若条目尚未被 GC 推入清理队列，则将其从清理表注销并返回 `true`，此后即使 `owner` 被 GC 回收也不再入队；已取消或已入队则返回 `false`）；
  - 标准封装模式为在 `class.dispose()` 中先调用 `if (self.cleanupToken.cancel()) { releaseHandle(self.handle); }`，兼顾确定性释放与遗忘 `dispose()` 时的零泄漏兜底。

```ink
#[final]
public class GpuTexture : Disposable {
    private var handle: u64 = 0;
    private var token: ?GcCleanupToken = null;

    private static unsafe func releaseRaw(h: u64) -> void {
        if (h != 0) {
            cDestroyTexture(h);
        }
    }

    public func __init__(self, rawHandle: u64) -> void {
        self.handle = rawHandle;
        self.token = unsafe(GcCleanup.register(self, rawHandle, GpuTexture.releaseRaw));
    }

    public func dispose(self) -> void {
        if (self.token != null) {
            const tok = checkCast[GcCleanupToken](self.token);
            if (tok.cancel()) {
                unsafe(GpuTexture.releaseRaw(self.handle));
            }
            self.handle = 0;
            self.token = null;
        }
    }
}
```

### mem-unsafe-boundary

**`Safe` 与 `unsafe` 安全边界、非安全上下文与无内存 UB 保证** `[DONE]`

Ink 以显式的 `unsafe` 边界将底层引擎原语（裸指针、无标签 `union` 读取、FFI 与无检查内存访问）与常规 Safe 语言核心隔离，确保 Gameplay 逻辑与大部分引擎代码享有确定性内存安全，而底层渲染、分配器与 FFI 仍保有零开销控制力：

- **Safe 层无内存 UB 保证**：在不含 `unsafe` 且所调用外部/库接口均遵守自身安全契约的前提下，纯 Safe Ink 代码**静态保证不产生内存未定义行为（No Memory UB）**——不存在悬垂裸指针、悬垂栈切片、类型双关非法位型、`const` 只读区篡改或未校验外部 FFI 破坏（算术除零、数组/切片越界与 `checkCast` 失败均触发确定性运行期陷阱而非 UB）。
- **四类非安全上下文（`unsafe` Context）**：仅在以下词法上下文内部允许执行下表列出的非安全操作（`unsafe` 上下文向下覆盖嵌套普通块与控制流，但**不**自动穿透嵌套的普通 `LocalFuncDecl` 或普通 `LambdaExpr`——若内层局部函数或闭包需要执行非安全操作，须自身标注 `unsafe` 或在其体内显式包裹 `unsafe { ... }` / `unsafe(...)`）：
  1. **非安全语句块**：`unsafe { ... }`（`UnsafeBlock`，引入独立词法块作用域与 `defer` 边界）；
  2. **非安全表达式**：`unsafe(expr)`（`UnsafeExpr`，在表达式槽位开启非安全上下文，**完整保留 `expr` 的静态类型、地点分类 `MutablePlace` / `ConstPlace` / `Rvalue`、未对齐状态与借用来源 `Prov(expr)`**，例如 `const v = unsafe(*p);`、`unsafe(*p) = 1;`、`defer unsafe(free(p));`）；
  3. **非安全函数与方法体**：`unsafe func`、成员 `unsafe func`、静态 `static unsafe func` 与局部 `unsafe func` 的函数体（调用此类函数本身须位于 `unsafe` 上下文，见 [`closure-fn-value`](04-calls-and-lifecycle.md#closure-fn-value)）；
  4. **非安全闭包体**：`unsafe lambda(...) ...` 的函数体（直接调用或经 `unsafe func(...) -> R` 间接调用均须位于 `unsafe` 上下文）。
- **必须位于 `unsafe` 上下文的全部操作清单**（在 Safe 上下文中直接出现一律报编译错误）：
  1. **原生裸指针操作**（[`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)、[`conv-explicit-cast`](02-types-and-conversions.md#conv-explicit-cast)）：前缀 `&x` 取地址、前缀 `*p` 解引用、指针单层自动解引用成员/方法访问（`p.field`、`p.0`、`p.method(...)`、`p?.field`、`p?.0`、`p?.method(...)`）、`p.byteOffset(...)`、`ptr[T].fromAddr(...)` / `const_ptr[T].fromAddr(...)`、`constCast[T](expr)`、`ptrCast[T](expr)` 以及 `slice[T].asPtr()` / `mut_slice[T].asMutPtr()`；
  2. **无标签 `union` 字段读取与借用**（[`mem-union-pod`](#mem-union-pod)）：运行期读取或借用（`ref` / `const ref` / `&`）无标签 `union` 实例字段（构造 `U(f = v)` 与顶层字段整体覆写 `u.f = v` 在 Safe 中合法）；
  3. **非安全调用与 FFI 外部边界**（[`ffi-abi`](09-layout-and-ffi.md#ffi-abi)、[`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol)）：调用 `unsafe func`（含强制显式标注 `unsafe` 的 `#[linkImport]` 外部函数）/ `unsafe` 方法 / `unsafe lambda` / `unsafe func(...) -> R`、调用任意非 Ink `#[abi(...)]` 单槽外部裸函数指针、读写任意 `#[linkImport]` 外部全局变量，以及向 `GcCleanup.register` 传入 `unsafe` 清理回调；
  4. **标准库显式 `unsafe` 逃生方法**：如数组 / 切片无边界检查访问 `getUnchecked(i)`（[`op-indexing-slicing`](05-expressions-and-flow.md#op-indexing-slicing)）等。
- **编译期禁止任意 `unsafe` 求值**：`comptime func`、`comptime { ... }` 与 `comptime(expr)` 禁止执行 `unsafe` 块、调用 `unsafe func` 或执行 `constCast` / `ptrCast` / 指针解引用与偏移；仅允许在静态初始化器中对静态全局符号使用 `unsafe(&Global)` 取址用于静态符号重定位（不解引用，见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)）。
- **元编程卫生对齐**：`quote` 与 `@decorator` 展开不绕过 `unsafe` 检查；若展开代码包含非安全操作，模板自身须显式包含 `unsafe { ... }` / `unsafe(...)` 或生成 `unsafe func`（见 [`meta-quote-hygiene`](08-comptime-and-metaprog.md#meta-quote-hygiene)）；宿主在加载 Gameplay / Mod 脚本模块时可按策略禁止模块出现 `unsafe` 以实施沙箱隔离（见 [`ffi-aot-vm-boundary`](09-layout-and-ffi.md#ffi-aot-vm-boundary)）。

### mem-struct-value

**`struct` 的值语义与存储** `[DONE]`

- `struct` 采用轻量值语义（栈 / 内联连续存储，无 GC 堆分配、无隐藏 vptr），支持实例/静态方法、`__init__` 构造器、运算符重载、`extend` 与 `interface` 实现。
- `struct` **不设析构函数（无 `__deinit__`）**，离开作用域无隐式析构控制流；原生资源句柄型 `struct`（如 `GcRoot[T]`）通过显式 `free()` / `close()` 配合 `defer` 管理生命周期。

### mem-struct-copy

**`struct` 无条件值拷贝语义** `[DONE]`

- 所有 `struct`（以及 `array`、`tuple`、`enum`、`union`）一律支持**隐式逐字段 / 按位值拷贝**，不设 `__copy__` 或破坏性 `move` 协议：
  - `unmanaged` `struct` 直接按位拷贝；
  - 包含 `class` / `string` / `interface` / 闭包字段的 `struct` 逐字段浅拷贝其指针或双槽胖指针表示，并由 GC 按 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi) 精确追踪其中的 GC 引用槽（`class` 与 `string` 的 `obj_ptr`、`interface` 的 `data_ptr` 与闭包的 `env_ptr`，不追踪 `vtable_ptr` 与 `fn_ptr`）。
- 避免大 `struct` 拷贝或需要原地修改时，通过 `const ref` / `ref` 形参（见 [`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)、[`call-param-const-ref`](04-calls-and-lifecycle.md#call-param-const-ref)）或 `ptr[T]` / `const_ptr[T]` 借用传递。

### mem-union-pod

**无标签 `union` 的字段、重叠读写与编译期访问** `[DONE]`

无标签 `union` 用于 C FFI 互操作和重叠内存布局。全部实例字段位于偏移 `0`，没有运行期判别位。代数数据类型使用带载荷的 `enum`。

- **底层 POD 字段准入白名单（严格窄于 `unmanaged`）**：
  - **允许作为 `union` 实例字段（及递归成员）的类型**仅限：
    1. 全部内置定宽与指针等宽整型（`i8`–`i64`、`u8`–`u64`、`isize`、`usize`）及浮点数（`f32`、`f64`）；
    2. `bool`、`char`；
    3. 原生数据指针与非 Ink `#[abi(...)]` 单槽裸函数指针及其**单层可空形态**：`ptr[T]`、`const_ptr[T]`、`?ptr[T]`、`?const_ptr[T]`、`#[abi(...)] func(...) -> R`、`?#[abi(...)] func(...) -> R`（按 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi) 均采用单槽零值空指针表示）；
    4. 元素类型递归满足本白名单的定长数组 `array[T, N]`；
    5. 全部实例字段递归满足本白名单的非不透明 `struct` 与 `union`（不含无体 FFI 不透明类型，见 [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol)）。
  - **显式禁止进入 `union` 的类型（编译期直接报错）**：
    - 一切托管引用、胖指针、`IsStackOnly` 与 `IsComptimeOnly` 类型（`class`、`string`、存在类型 `interface`、默认 Ink ABI 双槽 `func(...) -> R`、`slice[T]` / `mut_slice[T]`、闭包等）；
    - **所有 `enum`**，包括无载荷、含载荷及 0 变体空枚举 `Empty`。此限制防止通过重叠写入伪造非法判别值、破坏 [`match-exhaustiveness`](05-expressions-and-flow.md#match-exhaustiveness) 或构造空类型的值。C FFI `union` 中的 C 枚举字段按底层整型（如 `i32` 或 `u32`）声明。
    - **`Weak[T]`、`GcRoot[T]` 与 `RuntimeTypeInfo`**：禁止放入 `union`，防止经重叠字节伪造 GC 句柄或反射元数据；
    - **`tuple[...]` 以及单层可空单槽裸指针 / 裸函数指针以外的一切 `?T`（含 `?bool`、`?i32`、`?Struct` 与多层 `??ptr[T]`）**：禁止穿透或伪造编译器内部判别位与 niche 压缩表示。
  - 满足上述准入的 `union` 恒属于 [`mem-unmanaged-def`](#mem-unmanaged-def) 的 `unmanaged` 子集，支持隐式按位拷贝。
- **构造清零与字段原地覆写语义**：
  - **构造表达式 `UnionName(f = expr)`（含单默认字段无参 `UnionName()`，见 [`init-syntax-scope`](04-calls-and-lifecycle.md#init-syntax-scope)）**：先将整个 `union` 存储槽的全部字节（含超出 `sizeof(TypeOf(f))` 的尾部字节与内部对齐填充字节）**确定性清零**，再于偏移 `0` 写入 `f` 的值表示（确保无未初始化脏字节泄漏且静态物化字节唯一确定）；
  - **已有实例字段赋值 `u.f = expr`（或经 `ref` / `ptr` 原地修改 `u.f`）**：仅原地改写偏移 `[0, sizeof(TypeOf(f)))` 范围内的字段字节（不隐式整块清零），超出 `sizeof(TypeOf(f))` 的尾部字节保留覆写前原字节；写入含对齐填充字节的 `struct` 字段后，其填充字节位置的取值未指明（Unspecified）。
- **运行期跨字段重叠读取（Type Punning，仅限 `unsafe` 上下文）与有效位型 UB 边界**：
  - **读与借用归入 `unsafe`**：在运行期，构造 `U(f = v)` 与对顶层字段整体覆写 `u.f = v` 在 Safe 中合法；**读取或借用（`const ref` / `ref` / `&`）无标签 `union` 的任意实例字段均要求位于 [`unsafe` 上下文](#mem-unsafe-boundary)中**；
  - **允许在 `unsafe` 中跨字段字节重解释**：运行期写入字段 `a` 后允许在 `unsafe` 中读取或借用另一重叠字段 `b`，语义为按 `TypeOf(b)` 的内存表示重解释偏移 `[0, sizeof(TypeOf(b)))` 处的底层字节（后端优化器不得假设同一 `union` 的不同字段互不别名）；
  - **布局确定性分界**：参与重叠读写的字段均为确定布局类型（基础标量、单槽指针 / 裸函数指针及其单层可空形态、定长数组，以及标注 `#[repr("C")]` 或 `#[packed]` 的 `struct` / `union`）且满足下方有效位型时，结果按目标平台字节序与 ABI 确定性定义；若涉及未标注 `#[repr("C")]` / `#[packed]` 的普通 `struct` / `union`（见 [`layout-struct-default`](09-layout-and-ffi.md#layout-struct-default)），底层字节排布属**实现定义（Implementation-Defined）**；
  - **类型有效位型不变量（Validity Invariants —— 违反即属 UB）**：
    - **全位模式有效（无位型 UB）**：全部内置整型、`f32` / `f64`，以及完全由它们递归构成的 `array`、`struct`、`union`，任意已初始化字节组合均为有效值（读取含未指明填充字节的位置产出目标类型的未指明合法位值）；
    - **受限有效位型（读出非法位模式即属未定义行为 UB，归入 [`escape-ub-contract`](#escape-ub-contract)，对嵌套 `struct` 字段与 `array` 元素递归生效）**：
      1. **`bool`**：单字节位值必须严格为 `0x00`（`false`）或 `0x01`（`true`），读出 `0x02..=0xFF` 属 UB；
      2. **`char`**：32 位无符号码点必须为合法 Unicode 标量值（`0x0000..=0xD7FF` 或 `0xE000..=0x10FFFF`），读出代理项码点或 `> 0x10FFFF` 属 UB；
      3. **非空 `ptr[T]`、`const_ptr[T]` 与非空非 Ink `#[abi(...)]` 裸函数指针**：位模式不得为零值空指针 `0`（读出 `0` 属 UB；单层可空形态允许 `0` 为 `null`），伪造地址后解引用或调用同受 [`escape-ub-contract`](#escape-ub-contract) 约束；
      - （注：`enum` 已被上方白名单禁止进入 `union`，但在 FFI 与 `ptrCast` / 裸指针读取边界同样属于受限有效位型，其封闭判别值与活跃载荷递归有效位型契约详见 [`layout-ffi-validity`](09-layout-and-ffi.md#layout-ffi-validity)。）
- **`comptime` 活跃字段追踪**
  - 在 `comptime` 求值器中，每个 `union` 值显式维护**当前活跃字段（Active Field）**：`U(f = v)`（或默认 `U()`）将活跃字段设为 `f`，对顶层字段整体赋值 `u.g = v` 将活跃字段切换为 `g`（原地修改当前活跃字段的子成员保持 `f` 活跃）；
  - **编译期禁止访问非活跃字段**：在 `comptime` 求值期间，读取非当前活跃字段、对非活跃字段绑定 `ref` / `const ref`、取 `&u.other` 解引用或直接修改非活跃字段的嵌套子成员（如活跃字段为 `a` 时执行 `u.b.x = 1`），**一律直接报编译错误**（保护编译期符号指针 Provenance 不被拆解为宿主机地址字节，并避免跨平台编译依赖宿主机字节序；编译期标量位模式互转统一使用 `std.core` 的 `toBits` / `fromBits` 等纯方法）；
  - **跨期物化**：按 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 物化至静态数据段时，按当前活跃字段编码值（含静态符号重定位），其余未覆盖尾部与填充字节确定性补零落盘。

```ink
#[repr("C")]
union FloatBits {
    public var f: f32;
    public var bits: u32;
}

// union BadEnumUnion { var raw: u8; var c: Color; }    // Error: mem-union-pod（禁止 enum 进入 union）
// union BadRootUnion { var raw: usize; var r: GcRoot[Node]; } // Error: mem-union-pod（禁止 GcRoot 进入 union）

func runtimePunDemo() -> u32 {
    const u = FloatBits(f = cast[f32](1.0));            // 构造时未覆盖字节清零，写入 f（Safe）
    return unsafe(u.bits);                              // OK（运行期 unsafe）：确定性读取 IEEE 754 位模式 0x3F800000
}
```

---

## 2. `unmanaged` 与四象限持有契约

Ink 采用**非移动精确增量 GC**（对象一旦在堆上分配，存活期内地址恒定，仅回收不搬迁，配合大小类分级分配器与增量三色标记 / 写屏障控制帧时间停顿；AOT 引擎与 InkVM 解释器共享同一 GC 堆与对象头，见 [`ffi-aot-vm-boundary`](09-layout-and-ffi.md#ffi-aot-vm-boundary)）。

### mem-unmanaged-def

**`unmanaged` 类型与编译期谓词 `isUnmanaged(T)`** `[DONE]`

`unmanaged` 专用于界定 `unsafe` 原生指针目标、[`GcCleanup`](#mem-gc-cleanup) 清理句柄、`slice.asPtr()` / `mut_slice.asMutPtr()` 以及底层原生缓冲的类型边界。不含任何 GC 强引用（`class`、`string`）、动态 `interface` 存在类型、闭包环境引用、`IsStackOnly` 视图 / 引用捕获（见 [`mem-stack-only`](#mem-stack-only)）或纯编译期类型（`IsComptimeOnly`，见 [`ct-only-types`](08-comptime-and-metaprog.md#ct-only-types)）的**运行期**纯原生值类型称为 `unmanaged`，涵盖：

- 全部运行期值标量类型：`i8`–`i64`、`u8`–`u64`、`isize`、`usize`、`f32`、`f64`、`bool`、`char`（不含 `void` 与纯编译期元类型 / 反射类型，见 [`type-builtin-scalar`](02-types-and-conversions.md#type-builtin-scalar)）；
- `ptr[T]`、`const_ptr[T]`、`?ptr[T]`、`?const_ptr[T]`（目标类型 `T` 受 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound) 硬约束为 `unmanaged` 或 FFI 不透明类型）；
- 非 Ink `#[abi(...)]` 裸函数指针及其可空形态（不含 GC 闭包环境指针，见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)）；
- `RuntimeTypeInfo`（`.rodata` 静态只读反射元数据句柄）、`Weak[T]`、`GcRoot[T]`、`GcCleanupToken`（见 [`type-builtin-runtime`](02-types-and-conversions.md#type-builtin-runtime)）；
- 非不透明 `union`（由 [`mem-union-pod`](#mem-union-pod) 保证）；
- 全部字段 / 元素 / 变体载荷均为 `unmanaged` 的 `?T`、非不透明 `struct`、`array`、`tuple`、`enum`（透明 `using` 类型别名按展开后的规范类型判定；0 字段空 `struct`、`tuple[]` 与 0 变体空 `enum` 均满足，但空 `enum` 按 [`layout-enum-tag`](09-layout-and-ffi.md#layout-enum-tag) 不属 FFI 安全；`array[T, 0]` 仍按元素类型 `T` 判定，故 `array[string, 0]` 非 `unmanaged`）。

**编译期内置谓词 `isUnmanaged(T) -> bool`（`std.builtin.isUnmanaged`）**：

- **归属与签名**：归属 `std.builtin` 的软预声明编译期原语（被遮蔽时通过 `std.builtin.isUnmanaged(T)` 消歧，见 [`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved)），接受且仅接受 1 个编译期 `type` 实参，在编译期返回 `bool`；因形参 `T: type` 属 `IsComptimeOnly`，禁止将 `isUnmanaged` 作为运行期函数值传递或取地址。
- **求值边界（全 `type` 值域闭合，不报错）**：穿透透明 `using` 别名后严格按上述 `unmanaged` 定义求值；对 `void`、FFI 不透明类型（`#[linkImport] struct Name;` / `#[repr("C")] struct Name;`）、`IsComptimeOnly` 类型（如 `type`、`Code[Kind]`、`FieldInfo`）、`IsStackOnly` 类型（`slice[T]`、`mut_slice[T]`、引用捕获闭包）、`class`、`string`、运行期存在类型 `interface`、默认 Ink ABI `func(...) -> R`、匿名闭包以及递归包含上述任一成分的复合类型，均合法求值为 `false`（注意：FFI 不透明类型本身非 `unmanaged`，但指向它的指针 `ptr[Opaque]` / `const_ptr[Opaque]` 满足 `isUnmanaged == true`）。
- **使用位置**：可用于 `where (isUnmanaged(T))` 泛型编译期断言（见 [`gen-two-phase`](07-generics.md#gen-two-phase)）、`comptime if` / `comptime match`、`comptime const`、`comptime func` 以及运行期表达式（编译期求值为常量 `bool` 并按 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize) 物化）。

> **注**：`string` 为 GC 托管的不可变单槽引用对象 `{obj_ptr}`（见 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound) 与 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)），**不属于 `unmanaged`**（`isUnmanaged(string) == false`），禁止放入 `union` 字段、构造 `ptr[string]` / `const_ptr[string]` 或对 `slice[string]` 调用 `asPtr()`。

### mem-stack-only

**`IsStackOnly` 的传播与存储限制** `[DONE]`

`IsStackOnly` 限制视图和引用捕获的存储位置，防止指向栈内存或 GC 托管 `class` 内部字段的借用进入堆对象或全局变量。该属性与 [`IsComptimeOnly`](08-comptime-and-metaprog.md#ct-only-types) 一样递归传播，无需跨函数生命周期标注。

- **基础 `IsStackOnly` 类型**：
  1. `slice[T]`、`mut_slice[T]`（只读 / 可变借用视图）；
  2. 含 `[ref]` / `[const ref]` 按引用捕获的匿名闭包类型（见 [`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref)）。
- **传播规则**适用于递归包含 `IsStackOnly` 字段、元素、载荷或按值捕获成员的复合值类型（`?T`、`struct`、`tuple`、`array`、`enum` 及匿名闭包）。这些类型也属于 `IsStackOnly`。[`mem-union-pod`](#mem-union-pod) 已排除含有这些成分的 `union`。
- **允许位置**：局部变量、函数 / 方法形参、按值返回值（受 [`escape-static-checks`](#escape-static-checks) 约束）以及同步泛型模板类型实参（含静态 `where (T is Iface)` 约束，如 `std.core` 的切片 `Iterable` / `Iterator` 实现与泛型回调 `template[F: type]`）。
- **存储限制**禁止将 `IsStackOnly` 类型用于以下位置。
  1. **`class` 实例字段**（禁止视图或引用捕获闭包进入 GC 堆对象）；
  2. **运行期全局变量与类型静态变量**（模块顶层运行期 `var` / `const` 及复合类型 `static var` / `static const`）；
  3. **擦除装箱至 GC 堆的默认 Ink ABI 函数值 `func(...) -> R`**（`IsStackOnly` 匿名闭包仅允许保留匿名值类型留在栈上直接调用或传给泛型模板，见 [`closure-fn-value`](04-calls-and-lifecycle.md#closure-fn-value)、[`closure-capture-value`](04-calls-and-lifecycle.md#closure-capture-value)、[`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref)）；
  4. **`ptr[T]` / `const_ptr[T]` 的目标类型与 `union` 字段**（与 [`mem-unmanaged-def`](#mem-unmanaged-def) 及 [`mem-quadrant`](#mem-quadrant) 一致；基于 `class` 或原生堆 `ptr[T]` 实现的动态容器如 `List[slice[T]]` 在模板实例化时自动被拒绝）；
  5. **可变切片 `mut_slice[T]` 的元素类型 `T`**（与 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound) 一致；只读 `slice[T]` 仍允许以 `IsStackOnly` 为元素类型，如 `slice[slice[u8]]`；限制 `mut_slice[T]` 的元素类型从类型层将 Safe 栈借用可变间接层数封顶为 1 层，彻底防止借用经由内嵌 `mut_slice` 的结构体、元组、只读切片或闭包跨函数偷渡写回）。
- **`.rodata` 纯编译期常量豁免**：仅限编译期求值并物化至只读数据区的 `comptime const` / `static comptime const`（含挂载期物化的 `retention = AttrRetention.Runtime` 静态表，见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)）允许包含静态只读 `slice[T]`（因其运行期只读、不可能被写入运行期借用）；运行期读取该常量时，按值产出具有静态寿命（`Static`）的栈上 `slice[T]` 视图。

### mem-quadrant

**`class` 与 `struct` 四象限持有契约** `[DONE]`

| 持有方向 | 语义与安全契约 |
| :--- | :--- |
| **`class` → `class`**（GC 全托管） | 强引用 `MyClass` 与 `Weak[MyClass]` 均由非移动 GC 自动管理；对象存活期内地址固定，`Weak[MyClass]` 在目标回收后自动置 `null`。 |
| **`class` → `struct`**（内联值或 `unsafe` 原生指针自管） | `class` 可直接按值内嵌任意非 `IsStackOnly` 的 `struct`（见 [`mem-class-gc`](#mem-class-gc) 与 [`mem-stack-only`](#mem-stack-only)，其内部的 `class` 字段随宿主一起由 GC 追踪），也可通过 `ptr[S]` / `const_ptr[S]` 持有手动分配的原生内存或外部 `struct`（构造与读写归属 [`unsafe`](#mem-unsafe-boundary)，跨帧兜底回收可配合 [`mem-gc-cleanup`](#mem-gc-cleanup) 注册清理句柄）；GC 扫描 `class` 时直接忽略 `ptr` / `const_ptr` 字段（不追踪、不释放），错用属 `unsafe` 未定义行为（UB）。 |
| **`struct` → `class`** | 适用下文三条约束。 |
| **`struct` → `struct`** | 允许按值、`ref`、`slice[T]` / `mut_slice[T]`（Safe，受 [`escape-static-checks`](#escape-static-checks) 静态保护无悬垂 UB）以及 `ptr[T]` / `const_ptr[T]`（`unsafe` 底层操作，不延长对象寿命，超期访问属 UB）。 |

**`struct` → `class` 三条强制约束**：

1. **托管区自动追踪**：`struct` 位于栈上、其他 `class` 内或 GC 托管数组内时，其 `class` 强引用字段由编译器生成的 StackMap / TypeMap 精确只读追踪（持有期间宿主 `class` 不会被回收，且存活期内地址固定不变）。
2. **非 GC 原生内存、`ptr[T]` 边界（`unsafe`）与跨界句柄**：
   - `ptr[T]` / `const_ptr[T]` 在类型构造层限定目标类型仅允许 `unmanaged`（`isUnmanaged(T) == true`）或 FFI 不透明类型（见 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)），防止托管引用逃出 GC 追踪范围或绕过写屏障；
   - 因非移动精确增量 GC 保证对象存活期内地址固定，允许在 [`unsafe` 上下文](#mem-unsafe-boundary)中对 `class` 实例字段、`ref` / `const ref` 形参、`[ref]` / `[const ref]` 闭包捕获、[`ct-for`](08-comptime-and-metaprog.md#ct-for) 引用别名以及 `slice[T]` / `mut_slice[T]` 下标元素中满足 `isUnmanaged(T)` 且非 `#[packed]` 的左值直接通过 `&` 取非托管裸指针，也允许在 `unsafe` 中对满足 `isUnmanaged(T)` 的切片调用 `s.asPtr()` / `s.asMutPtr()`（详见 [`escape-slice-raw-ptr`](#escape-slice-raw-ptr)）；
   - **裸指针不保活 GC 宿主对象**：GC 扫描时直接忽略全部 `ptr[T]` / `const_ptr[T]` 槽位。非 GC 原生内存中的 `struct` 如需持有 `class`，或跨语句 / 跨函数 / 异步 FFI 持有指向 GC 堆内部的裸指针且需确保宿主不被回收时，统一使用显式强根句柄 `GcRoot[MyClass]`（`GcRoot.alloc(obj)` / `root.free()`，同时保证宿主存活与地址稳定）或弱引用句柄 `Weak[MyClass]`（回收后自动置 `null`；内部句柄表实现见 [`arch-sema-hir-hooks`](architecture.md#arch-sema-hir-hooks)）。
3. **栈上托管内部指针**：以下视图和引用借用受 [`mem-stack-only`](#mem-stack-only) 限制，只能存于调用栈。编译器在 StackMap 中将它们登记为**托管内部指针**，物理槽位见 [`layout-pointer-abi`](09-layout-and-ffi.md#layout-pointer-abi)。
   - 借用 `class` 内部值字段或 GC `string` 的 `slice[T]` / `mut_slice[T]`，如 `const s: slice[u8] = p.header;`、`const b = str.bytes();`、`for (x in p.header)`。
   - `ref` / `const ref` 形参（如 `p.items.push(x)` 的 `ref self`）、[`ct-for`](08-comptime-and-metaprog.md#ct-for) 的 `ref` / `const ref` 循环别名和 `[ref]` / `[const ref]` 闭包捕获。

   GC 扫描栈帧为只读操作，忽略空切片（`len == 0`）及指向栈、`.rodata` 或原生堆的非 GC 地址；对于落在 GC 堆内的地址，GC 通过堆元数据反查宿主对象头并标记保活该对象，不搬迁对象、不改写栈槽中的地址。这些视图和借用可以跨语句保存在栈上、传递或按值返回；显式调用 `asPtr()` / `asMutPtr()` 降格为非托管裸指针的规则见 [`escape-slice-raw-ptr`](#escape-slice-raw-ptr)。

---

## 3. 可变性（`var` / `const`）与地点分类

### place-category

**表达式地点分类（Place Classification）** `[DONE]`

每个值表达式在静态语义上归属以下三类之一：

- **`MutablePlace`（可变左值）**：`var` 局部变量 / 全局变量 / 按值形参、`ref` 形参 / 捕获 / `comptime for` `ref` 别名、可变值类型的 `var` 字段 / 数组元素 / 元组元素（`t.0`）、`mut_slice[T]` 下标元素、`ptr[T]` 解引用目标、`class` 实例的 `var` 字段。
- **`ConstPlace`（只读左值）**：`const` 绑定、已物化 `.rodata` 的 `comptime const` 常量、`class` 实例方法的 `self`（独立不可重绑定浅绑定接收者槽位）、`const ref` 形参 / 捕获 / `comptime for` `const ref` 别名、只读字段、只读值类型的数组元素 / 元组元素、`slice[T]` 下标元素、`const_ptr[T]` 解引用目标。
- **`Rvalue`（临时右值）**：字面量、函数按值返回值、自定义下标读取 `c[k]`（`__getitem__`）、算术 / 构造表达式结果、临时值类型的成员 / 元组元素 / 数组下标结果等无持久存储槽的临时值。
- **左值投影的静态对齐属性**：除上述可变性地点分类外，每个左值表达式在静态语义上沿左值投影链维护**未对齐状态（[`layout-packed`](09-layout-and-ffi.md#layout-packed)）**——沿括号分组与内联成员投影（`.field`、`.0`、定长 `array[i]`、`.$(name)`）向下继承，并在解引用独立指针 / 引用或下标切片跳转至新存储区域时按新目标重新判定。
- **自定义下标可写回目标（`c[k]`）**：自定义下标 `c[k]` 在普通值位置（读取、`&` 取址、`ref` 形参、`[ref]` 捕获，以及作为外层值类型成员 / 嵌套下标基址如 `c[k].x = 1`）**恒归属 `Rvalue`**（无持久存储槽；若 `c[k]` 返回 `class` 引用，访问其 `var` 字段 `c[k].varField` 指向堆对象槽位，仍属 `MutablePlace`）；仅当 `c[k]` 直接作为普通赋值 `=` 或复合赋值 `op=` 的**顶层左操作数**时，作为特殊的可写回目标按 `__setitem__` / [`op-compound-assign`](05-expressions-and-flow.md#op-compound-assign) 协议脱糖写回（要求容器 `c` 满足 `__setitem__` 的接收者可变性约束：值类型容器须为 `MutablePlace`，`class` 容器按浅绑定放行）。
- **匿名忽略位 `_` 与元组解构赋值**：
  - `_` 不属于可读取的值表达式，**仅允许**作为普通赋值 `=` 的左值（如 `_ = foo();`）或元组解构左值的忽略位（如 `(_, b) = pair();`）；禁止对 `_` 执行复合赋值（如 `_ += 1;`）、取地址、绑定 `ref` / `const ref` 或在其他表达式位置求值（对应 BNF `PrimaryExpr` 约束）；
  - **元组解构赋值**：`SimpleStmt` 左侧为元组字面量形态（如 `(a, b) = rhs;`、`(_, (b, c)) = rhs;`）且运算符为普通 `=` 时，要求 `rhs` 与左侧同构元组类型，且左侧每个非 `_` 叶子项均为 `MutablePlace`（禁止在解构赋值中使用复合赋值或剩余项 `...`）；求值顺序固定为**先完整求值右侧 `rhs`，再按从左到右顺序依次定位并写入各左值项**（保证 `(a, b) = (b, a);` 交换语义确定无覆盖）。

### place-const-value

**值类型 `const` 深度不可变语义** `[DONE]`

`const` 采用**绑定级不可重赋值语义**。对值类型（标量、`struct`、`enum`、`union`、`array`、`tuple`）表现为**深度不可变**：

- 禁止对绑定本身重新赋值；
- 禁止修改其任意嵌套字段或数组 / 元组元素；
- 禁止绑定到可写 `ref` 形参（[`call-param-ref`](04-calls-and-lifecycle.md#call-param-ref)）或调用 `ref self` 方法；
- 禁止隐式转为 `mut_slice[T]`（[`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr)）或取可变 `ptr[T]`（[`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)）。

### place-const-ref-view

**引用类型与视图 / 指针的浅绑定语义** `[DONE]`

- **引用类型（`class` 与 `string`）**：`class` 的 `const`、非 `self` `const ref` 形参 / 捕获以及实例方法的 `self` 全域统一为**浅绑定不可重赋值**语义——禁止对变量、引用槽位或 `self` 本身重新绑定（`c = other` / `self = other` 非法），但允许通过其访问和修改 `MyClass` 内部声明为 `var` 的实例字段；若需防止外部修改类实例状态，通过 `private var` 字段封装或 `const` 字段表达；`string` 本身为不可变 GC 对象，无论绑定为 `var` 或 `const` 均不可原地修改字符内容（`var s: string` 仅允许重绑定指向新字符串）。
- **视图与指针类型（`slice[T]`、`mut_slice[T]`、`ptr[T]`、`const_ptr[T]`）**：同样为**浅绑定不可重赋值**——变量上的 `var` / `const` 仅决定能否对切片或指针变量自身重新赋值，元素或指向目标是否可写完全由类型本身（只读 vs 可变）决定：
  - 通过只读 `slice[T]` 下标或 `const_ptr[T]` 解引用得到的地点为 `ConstPlace`（值类型元素深度只读，`class` 元素禁止重绑定槽位但允许修改其 `var` 字段）；
  - 通过 `mut_slice[T]` 下标或 `ptr[T]` 解引用得到的地点为 `MutablePlace`。

---

## 4. 借用视图、底层指针与引用捕获的寿命边界与逃逸规则

### escape-lifetime

**真实寿命边界** `[DONE]`

借用目标的寿命以**被引用对象的实际生命周期**为准，而非所属函数栈帧的存活期：

- **临时右值**：临时右值（含临时右值数组转只读切片）寿命止于所在完整语句结束，在静态寿命序上严格短于任意局部变量槽。
- **块内局部变量（含 `for` / `while` 循环体内声明的变量）**：寿命自初始化完成起，止于**声明它的最内层词法块结束**（含单次循环迭代结束、`break` / `continue` / `return` 离开该块，即栈槽可复用点）；即使外层函数栈帧仍在运行，离开内层块后该变量寿命亦已结束。
- **同块变量相对寿命**：按声明顺序进入作用域，退出时相关 `defer` 按 [`drop-order`](04-calls-and-lifecycle.md#drop-order) LIFO 逆序执行，先声明变量在静态寿命序上严格长寿于后声明变量。
- **按值形参（含非 `class` 的按值 `self`）与调用帧**：按值形参的存储槽归属当前函数 / `lambda` 调用帧，寿命自进入函数 / 闭包体起止于本次调用返回；在静态寿命序上严格长寿于函数体块内声明的局部变量，但仍属于**局部栈寿命**（调用返回即销毁，非外部长寿存储）。
- **GC 堆对象（`class` 实例与 `string`）**：寿命由非移动 GC 动态管理，存活期内地址固定，与声明或持有其引用的局部变量及词法块解耦（即使局部新建 `const b = Box();`，其堆上字段也不绑定于当前局部栈帧）。
- **全局变量与已物化 `.rodata` `comptime const` 常量**：静态寿命（`Static`），程序运行期全程有效。
- **手动分配的原生 `ptr[T]` 内存**：由开发者自行保证从分配至释放的有效期。

### escape-ub-contract

**Safe 层无悬垂保证与 `unsafe` 借用责任边界** `[DONE]`

切片（`slice[T]`、`mut_slice[T]`）、裸指针（`ptr[T]`、`const_ptr[T]`）和[引用捕获](04-calls-and-lifecycle.md#closure-capture-ref)（`[ref y]`、`[const ref y]`）都不延长栈对象或手动分配对象的寿命。该规则递归适用于包含这些借用成分的 `?T`、`struct`、`tuple`、`array`、`enum`、`union` 及[按值捕获的闭包](04-calls-and-lifecycle.md#closure-capture-value)，即使闭包环境已擦除装箱到 GC 堆也一样。

栈上安全视图和引用借用按 [`mem-stack-only`](#mem-stack-only) 与 [`mem-quadrant`](#mem-quadrant) 第 3 条保活其指向的 `class` 字段所属对象或 `string`。GC 忽略全部非托管裸指针 `ptr[T]` / `const_ptr[T]`（其创建与解引用均限定于 [`unsafe` 上下文](#mem-unsafe-boundary)）；非移动精确增量 GC 保证宿主对象存活期内地址固定，但这些裸指针本身不保活任何 GC 对象。

- **Safe 层静态防悬垂闭环（无跨函数生命周期标注，零悬垂 UB）**：
  - 在纯 Safe 代码中，借由 [`mem-stack-only`](#mem-stack-only) 阻止视图/引用捕获逃逸入堆或全局变量，并借由 [`escape-static-checks`](#escape-static-checks) 的五项静态检查与 `ParamRef` / 调用点入参传播规则，**彻底阻断**全部经局部变量、语句期临时右值、`ref`/`const ref` 形参或跨函数写回通道产生的切片与引用捕获悬垂路径；
  - 因此，纯 Safe 代码对 `slice[T]` / `mut_slice[T]`、`ref` / `const ref` 与 `[ref]` 闭包的读写与调用**静态保证不发生悬垂未定义行为**。
- **`unsafe` 层责任契约（仅限 [`unsafe` 上下文](#mem-unsafe-boundary)引发的 UB）**：
  - 在[借用目标寿命](#escape-lifetime)结束后（包括局部栈槽销毁、手动分配原生内存释放，或宿主 GC 对象失去全部 GC 可达强根并被回收后），通过 `unsafe` 取得的裸指针（含 `&h.header[0]`、`s.asPtr()` / `s.asMutPtr()`、`fromAddr(...)` 或跨不透明 `#[linkImport]` FFI 留存的指针）执行读写、解引用或调用，均属于未定义行为（UB）；
  - 当通过 `unsafe` 跨函数、跨语句或异步 FFI 持有指向 GC 堆对象的裸指针时，调用方与被调方须共同保证存在持续有效的 GC 强根（例如栈上仍活跃的宿主引用 / 托管切片、全局根或显式持有的 `GcRoot[Host]`）。

### escape-static-checks

**过程内借用传播、Safe 跨函数防悬垂与逃逸检查** `[DONE]`

编译器为每个值表达式和局部可变绑定维护其可能携带的最短借用寿命 `Prov(e)`。寿命的严格偏序为：

`StmtTemp < Local(frame, scope, declOrder) < ParamRef < ParamSlice < Static / Heap`

| 标记 | 来源 |
| :--- | :--- |
| `StmtTemp` | 临时右值数组转成的只读切片，以及由此派生的子切片或裸指针 |
| `Local(frame, scope, declOrder)` | 当前函数或 `lambda` 调用帧内的按值形参、局部变量槽，以及通过按值捕获或引用捕获继承自外层帧的局部栈借用 |
| `ParamRef` | 在当前函数体内，从 **`ref` / `const ref` 形参**（含 `ref self` / `const ref self`）或其内联成员新派生的切片或裸指针（因调用方可能绑定局部栈槽甚至 `const ref` 临时右值，禁止通过 `return` 或外部写回逃逸） |
| `ParamSlice` | 按值传入当前函数的 **`slice[T]` / `mut_slice[T]` 形参**（或含切片的按值聚合形参）及其派生的子切片 / 裸指针（允许作为函数返回值原样或切片后返还调用方，由调用点按实参寿命追踪） |
| `Static / Heap` | 静态全局变量和 `.rodata` 常量、GC 堆 `class` 字段或 `string` 产出的 StackMap 托管视图与裸指针、形参传入的独立原生裸指针 `ptr[T]` / `const_ptr[T]`、手动分配的原生堆指针及 `null` |

同一调用帧内，`Local(...)` 寿命按词法块由内向外递增，同块内按声明顺序由晚到早递增。按值形参槽视为最外层块最先声明的绑定，寿命长于函数体局部变量，短于 `ParamRef`。

**先判断结果类型是否可能携带借用。** 只有以下类型需要传播借用标记。

- `IsStackOnly` 类型，包括 `slice[T]`、`mut_slice[T]` 和含 `[ref]` / `[const ref]` 捕获的匿名闭包。
- 原生裸指针 `ptr[T]`、`const_ptr[T]`。
- 默认 Ink ABI 函数类型 `func(...) -> R` / `unsafe func(...) -> R` 和按值捕获借用成分的匿名闭包。
- 递归包含以上任一成分的 `?T`、`struct`、`tuple`、`array`、`enum`、`union`。

其他静态结果类型的 `Prov(e)` 恒为 `Static / Heap`。这包括 `i32`、`u8`、`bool` 等标量、`string`、`class` 引用、存在类型 `interface`、`RuntimeTypeInfo`、非 Ink `#[abi(...)]` 裸函数指针和不含借用的纯值聚合。例如从局部切片读取 `s[0]` 或从含切片的结构体读取 `data.id`，若结果为 `i32`，就不继承基值的局部借用标记。

**对可携带借用的结果，按表达式传播来源。** 同一函数内有多个来源时，取所有参与成分中最短的借用寿命。该规则也适用于 `StmtTemp` 与 `ParamRef`。

| 表达式 | 参与计算 `Prov(e)` 的来源 |
| :--- | :--- |
| 局部绑定、`unsafe(e)`、可空包装（`T -> ?T`，含多层 `??T`） | 被绑定、包裹或包装的值 |
| 取地址 `&e`（`unsafe`）、数组转切片及内置范围切片 `e[range]` | 沿 `e` 的括号、`unsafe(...)` 与内联投影（`.field`、`.0`、定长 `array[i]`、`.$(name)`）回溯至最近根槽位或间接跳转：当前帧局部值槽 / 按值形参槽 / 局部 `ct-for` 引用别名 / 外层局部栈 `[ref]` 捕获取对应 `Local(...)`；临时右值数组取 `StmtTemp`；**`ref` / `const ref` 形参（含 `ref self` / `const ref self`）取 `ParamRef`**；经切片下标 `s[i]` 跳转继承 `Prov(s)`；经裸指针解引用 `*p` / `p.member` 跳转继承 `Prov(p)`；经 `class` 字段 `c.field`、`string` 或静态全局存储跳转取 `Static / Heap` |
| 聚合构造（`struct`、`tuple`、`array`、`enum`、`union`） | 所有组成值 |
| 按值捕获闭包（`lambda[p]`、`lambda[p = unsafe(&x)]`、`lambda[v]`、`lambda[inner]`） | 各捕获值 |
| 只读退化（`mut_slice[T] -> slice[T]`、`ptr[T] -> const_ptr[T]`）及[显式转换](02-types-and-conversions.md#conv-explicit-cast)（`cast`、`checkCast`、`constCast`、`ptrCast`） | 转换前的值 |
| 解包（控制流收窄、`match` 绑定）、成员或下标提取（含 `?.`）、解引用读取（`*p`） | 解包、提取或解引用前的基值 |
| 空合并 `??`、运行期 `if` / `match` 表达式 | 参与合并的值 |
| 函数或方法调用（含 `s.subslice(...)`、`s.asPtr()`、`s.asMutPtr()`） | 所有**按值或 `const ref` / `ref` 传入且自身类型可携带借用的实参及接收者**的 `Prov(arg)` 最小值（若实参类型为 `class` / 标量等不可携带借用类型，其贡献为 `Static / Heap`）；若该调用同时带有可携带借用类型的 **`ref` 形参实参 `dst`**（含值类型 `ref self` 接收者），调用点保守视为将所有可携带借用实参及接收者的最小寿命 `minProv` 写入 `dst` 并执行 [`escape-outer-slot`](#escape-outer-slot) 校验与寿命回灌（因 [`mem-stack-only`](#mem-stack-only) 禁止 `mut_slice[IsStackOnly]` 且 [`escape-outer-slot`](#escape-outer-slot) 禁止将 `ParamSlice` 写入 `mut_slice[i]`，跨函数写回借用仅可能通过显式 `ref` 形参发生） |

> **调用点保守写回传播示例**：即使存在辅助函数 `func store(ref out: slice[i32], s: slice[i32]) -> void { out = s; }`，在调用点 `store(outer, innerArr)` 处，编译器将入参 `innerArr` 的 `Local(innerArr)` 传播至 `ref` 实参 `outer` 并触发 `escape-outer-slot` 校验；由于 `Local(innerArr) < Local(outer)`，该调用在编译期直接被静态拦截，彻底杜绝经由 `ref` 输出参数偷渡短寿命切片的 Safe 悬垂通道。

**局部写入和控制流合并**遵循下表。写入必须先通过 [`escape-outer-slot`](#escape-outer-slot) 校验，状态只在当前路径更新。实现见 [`arch-sema-hir-hooks`](architecture.md#arch-sema-hir-hooks)。

| 操作 | 状态更新 |
| :--- | :--- |
| 整体覆写当前帧局部值变量 `p = rhs` | `Prov(p) = Prov(rhs)` |
| 写入局部变量的内联子成员，如 `h.p = rhs`、`arr[i] = rhs`、`t.0 = rhs`，含元组解构赋值叶子项和指向局部值变量的 `comptime for ref` 别名写入 | 对根变量 `h` 取 `Prov(h) = min(Prov(h), Prov(rhs))` |
| `if` / `else`、`match` 分支汇合或循环回边 | 对每个局部变量取所有可达前驱路径中的最短借用寿命。循环按不动点迭代至收敛 |

对受追踪的借用，编译器执行以下五项检查。

#### escape-return-local

**返回值的借用限制**

函数或 `lambda` 不得返回 `Prov(expr)` 为 **`StmtTemp`、`Local(...)` 或 `ParamRef`** 的值，无论该借用是直接取得，还是通过[表达式传播、子成员写入或分支汇合](#escape-static-checks)获得。仅当所有借用成分均来自 **`ParamSlice` 或 `Static / Heap`** 时允许返回（返回 `ParamSlice` 时，调用点自动将返回值寿命绑定至传入切片实参的最短寿命）。

#### escape-outer-slot

**写入目标的寿命限制**

对每次写入，沿左值投影链追溯根存储目标 `Dest(lhs)`。检查适用于普通赋值 `=`、[回退到槽位写回的复合赋值](05-expressions-and-flow.md#op-compound-assign) `op=`、局部 `const` 的延迟单次初始化、[元组解构赋值](#place-category)中每个非 `_` 的叶子左值，以及调用点对可携带借用 `ref` 形参（含 `ref self` 接收者）实参的保守写回传播。

1. **外部与间接存储（`Dest(lhs) = External`）** 禁止写入携带 `StmtTemp`、`Local(...)` 或 `ParamRef` 标记的值；对于 `ParamSlice`，**仅允许写入 `ref` 形参（含值类型 `ref self` 与 `struct.__init__(ref self)` 及其内联子成员投影）**——由调用点按上表执行跨参数保守传播校验，**禁止写入 `mut_slice[i]`、外层 `[ref]` 闭包捕获、裸指针解引用目标 `*dst`、静态全局或 `class` 字段**（`mut_slice[T]` 已由 [`mem-stack-only`](#mem-stack-only) 禁止以 `IsStackOnly` 为元素类型，本条同时静态拦截在 `unsafe` 中经 `s.asPtr()` / `s.asMutPtr()` 将入参切片降格裸指针写入 `mut_slice[?const_ptr[T]]` / `mut_slice[?ptr[T]]` 的跨函数写回通道；`IsStackOnly` 仍按 [`mem-stack-only`](#mem-stack-only) 禁止写入静态全局与 `class` 字段）。以下目标都属于此类。
   - **静态全局存储**：模块顶层运行期全局变量 `var`、复合类型 `static var`（及其任意内联子成员投影）；
   - **GC 堆对象字段**：任意 `class` 实例的 `var` 字段及其内联子成员投影——**无论该 `class` 引用源自函数形参、全局变量、`class` 实例方法 / `__init__` 的 `self`，还是当前函数内晚于被借用变量新建的局部 `class` 实例**（因堆对象寿命与当前词法块解耦）；
   - **引用写回通道**：任意 `ref` 形参（含值类型 `ref self` 与 `struct.__init__(ref self)`）、外层 `[ref]` 闭包捕获（即使右值携带的是通过按值捕获自外层函数帧继承的局部借用），及其任意内联子成员投影；
   - **裸指针解引用目标（`unsafe`）**：任意非托管裸指针解引用 `*dst` 或单层自动解引用成员 `dst.field` 及其后续投影；
   - **可变切片缓冲目标**：任意 `mut_slice[T]` 下标元素 `buf[i]` 及其后续投影；
   - **指向外部存储的 `comptime for` 引用别名**：[`ct-for`](08-comptime-and-metaprog.md#ct-for) 路径 B 中底层迭代源归属上述外部 / 间接存储的 `ref` 别名及其内联投影。
2. **当前帧直接局部值存储槽（`Dest(lhs) = Local(slot)`）**：
   - 涵盖当前函数 / `lambda` 帧内的局部 `var`、按值形参、延迟初始化局部 `const` 及其未穿透 `class` / 指针 / 切片的内联子成员投影（`.field`、`.0`、定长 `array[i]`、`.$(name)`），以及底层迭代源归属当前帧局部值变量的 [`ct-for`](08-comptime-and-metaprog.md#ct-for) 路径 B `ref` 别名；
   - 右值的借用寿命不得短于目标槽寿命，即 `Prov(rhs) >= Local(slot)`。禁止写入 `StmtTemp` 或指向更内层词法块（含循环体）、同块更晚声明的变量的借用。这也禁止将函数体局部借用写入按值形参槽，避免在内层块退出或同块 `defer` 逆序执行时访问悬垂借用。
   - 校验通过后，按 [`escape-static-checks`](#escape-static-checks) 更新根变量的借用寿命。后续路径仍受本条和 [`escape-return-local`](#escape-return-local) 约束。

> 若借用目标位于 GC 堆 `class` 实例内部字段或 `string` 而非局部栈槽本身，则安全视图与引用借用按 [`mem-quadrant`](#mem-quadrant) 第 3 条保活（来源属 `Static / Heap`），不受本条局部栈槽寿命限制（仍受 [`mem-stack-only`](#mem-stack-only) 约束）；在 `unsafe` 中对其取 `&` 或调用 `asPtr()` / `asMutPtr()` 所得裸指针来源同样为 `Static / Heap`，不保活宿主对象，须遵守 [`escape-ub-contract`](#escape-ub-contract)。

#### escape-temp-array-slice

**临时数组转切片的限制**

临时右值数组（如 `[1, 2, 3]`、`makeArr()`）仅可在完整调用语句的实参位置临时转为只读 `slice[T]`，也可再包装为 `?slice[T]`，见 [`conv-implicit-view-ptr`](02-types-and-conversions.md#conv-implicit-view-ptr) 与 [`conv-implicit-composition`](02-types-and-conversions.md#conv-implicit-composition)。用此切片（或由其派生的子切片、经调用返回的子切片或 `unsafe` 裸指针）初始化变量、向变量或外部 / 间接存储赋值、或通过 `return` 返回，均报编译错误。

#### escape-slice-raw-ptr

**切片裸指针的 `unsafe` 边界、类型约束、空切片规范与借用来源传播**

指向 GC 堆的栈上视图与引用借用可以跨语句持有、传递或按值返回，见 [`mem-stack-only`](#mem-stack-only) 与 [`mem-quadrant`](#mem-quadrant) 第 3 条。底层为局部栈存储时，仍受 [`escape-return-local`](#escape-return-local)、[`escape-outer-slot`](#escape-outer-slot) 与 [`escape-temp-array-slice`](#escape-temp-array-slice) 限制。显式在 [`unsafe` 上下文](#mem-unsafe-boundary)中调用 `s.asPtr()` 或 `s.asMutPtr()` 会取得 GC 不追踪的可空非托管裸指针。

1. **裸指针方法为 `unsafe` 方法且要求 [`isUnmanaged(T)`](#mem-unmanaged-def) 为 `true`**。`asMutPtr()` 还要求接收者为 `mut_slice[T]`。方法签名见[切片类型表](02-types-and-conversions.md#type-builtin-compound)。

   对 `slice[string]`、`mut_slice[User]`、`slice[slice[u8]]`、`slice[Drawable]`、`slice[FieldInfo]` 等元素类型非 `unmanaged` 的切片调用这些方法会报编译错误。这可避免产生非法裸指针、绕过 GC 追踪与写屏障或泄露 `IsStackOnly` 视图。FFI 不透明类型本身不能作为切片元素，见 [`ffi-link-symbol`](09-layout-and-ffi.md#ffi-link-symbol)。

   向 FFI 传递单个字符串的底层字节时，先在 Safe 中取只读字节切片，再于 `unsafe` 中调用 `str.bytes().asPtr()`，因为 `isUnmanaged(u8)` 为 `true`。传递托管对象集合时，须逐项转换或使用满足 `isUnmanaged` 的跨界句柄切片，如 `slice[GcRoot[User]].asPtr()` 或 `slice[Weak[User]].asPtr()`。

2. **空切片返回 `null`，非空切片无需运行期 Pin**。空切片（`len == 0`，包括 `[]`、`array[T, 0]` 转换和零长子切片）的规范表示为 `{null, 0}`，两种方法均返回 `null`，不暴露旧地址，也不向非空指针写入 `0`。因 Ink 采用非移动精确增量 GC，非空切片底层地址落在 GC 堆时无需运行期固定（Pin），在宿主对象存活期内地址恒定不变。

3. **直接继承原切片借用来源 `Prov(s)`，不保活 GC 宿主对象**。`s.asPtr()` 与 `s.asMutPtr()` 按 [`escape-static-checks`](#escape-static-checks) 直接继承接收者切片 `s` 携带的借用来源：
   - 若 `s` 借用局部栈数组、临时右值数组或 `ref` 形参，产出裸指针同样携带 `Local(...)`、`StmtTemp` 或 `ParamRef`，受 [`escape-return-local`](#escape-return-local)、[`escape-outer-slot`](#escape-outer-slot) 与 [`escape-temp-array-slice`](#escape-temp-array-slice) 静态拦截；
   - 若 `s` 来自 GC 堆 `class` 字段、`string`、原生内存或 `.rodata`（`Prov(s) == Static / Heap`），产出裸指针来源为 `Static / Heap`，允许跨语句保存在局部变量中（可通过 `if (p != null)`、`match`、`??` 或 `checkCast` 解包）、传递、存入外部存储或返回；
   - GC 不追踪 `asPtr()` / `asMutPtr()` 返回的裸指针，也不因该指针而保活任何宿主 GC 对象。`unsafe` 调用方和被调方须按 [`escape-ub-contract`](#escape-ub-contract) 共同保证底层缓冲区在裸指针读写期间持续有效；需要跨语句、跨函数或异步 FFI 长期持有指向 GC 堆对象的裸指针时，应通过存活的 GC 强引用或显式 [`GcRoot[T]`](02-types-and-conversions.md#type-builtin-runtime) 保活宿主对象，否则在宿主被 GC 回收后解引用属于 UB。

#### escape-temp-ptr-capture

**禁止对临时右值取持久指针或做引用捕获**

`[ref x = expr]`、`[const ref x = expr]` 与 `unsafe` 取指针目标 `&expr` 均禁止绑定临时右值（闭包需捕获表达式结果时统一使用按值初始化捕获 `[x = expr]`，见 [`closure-capture-value`](04-calls-and-lifecycle.md#closure-capture-value)）。

```ink
struct View {
    var data: slice[i32];
}

struct PtrPair {
    public var p: ?ptr[i32] = null;
}

class PtrBox {
    public var p: ?ptr[i32] = null;
    public var cb: ?func() -> i32 = null;
    public static var sPtr: ?ptr[i32] = null;
}

var gPtr: ?ptr[i32] = null;

func badReturn() -> slice[i32] {
    var local: array[i32, 3] = [1, 2, 3];
    return local;              // Error: escape-return-local
}

func badReturnNullable() -> ?ptr[i32] {
    var x: i32 = 0;
    const p: ?ptr[i32] = unsafe(&x);
    return p;                  // Error: escape-return-local（可空包装仍继承局部借用来源）
}

func badReturnCoalesce(fallback: ptr[i32]) -> ptr[i32] {
    var x: i32 = 0;
    const p: ?ptr[i32] = unsafe(&x);
    return p ?? fallback;      // Error: escape-return-local（?? 继承参与成分中较短寿命）
}

func badCapturePtr() -> unsafe func() -> i32 {
    var x: i32 = 1;
    const p = unsafe(&x);
    return unsafe lambda[p]() => *p; // Error: escape-return-local（按值捕获局部指针仍继承局部借用来源）
}

func badCaptureView() -> func() -> i32 {
    var local: array[i32, 3] = [1, 2, 3];
    const v = View(data = local);
    return lambda[v]() => v.data[0]; // Error: mem-stack-only & escape-return-local（View 含切片属 IsStackOnly，禁止擦除为 func(...)）
}

func badExternalStores(
    box: PtrBox,
    ref outPtr: ?ptr[i32],
    ref outSlice: slice[i32],
    dst: ptr[?ptr[i32]],
    pBuf: mut_slice[?ptr[i32]],
    paramMut: mut_slice[i32],
    cond: bool,
    ext: ptr[i32],
    h: Holder,
    ref outRaw: ?const_ptr[u8],
) -> PtrPair {
    var x: i32 = 1;
    var localArr: array[i32, 2] = [1, 2];
    const localMutSlice: mut_slice[i32] = localArr;
    const localBox = PtrBox();
    const headerSlice: slice[u8] = h.header;
    // var badMutNested: mut_slice[slice[i32]] = []; // Error: mem-stack-only / type-builtin-compound（mut_slice 禁止以 IsStackOnly 作为元素类型）
    // unsafe { gPtr = &x; }                         // Error: escape-outer-slot（写入模块全局变量）
    // unsafe { PtrBox.sPtr = &x; }                  // Error: escape-outer-slot（写入类型静态变量）
    // unsafe { box.p = &x; }                        // Error: escape-outer-slot（写入 class 堆字段）
    // unsafe { localBox.p = &x; }                   // Error: escape-outer-slot（class 字段属 GC 堆外部存储）
    // unsafe { outPtr = &x; }                       // Error: escape-outer-slot（写入 ref 形参）
    // outSlice = localArr;                          // Error: escape-outer-slot（IsStackOnly 切片写入 ref 形参）
    // unsafe { *dst = &x; }                         // Error: escape-outer-slot（经裸指针解引用写入外部/间接存储）
    // unsafe { pBuf[0] = &x; }                      // Error: escape-outer-slot（经 mut_slice 下标写入外部/间接缓冲）
    // unsafe { pBuf[0] = paramMut.asMutPtr(); }     // Error: escape-outer-slot（禁止将 ParamSlice 派生的借用写入 mut_slice[i]）
    // unsafe { outPtr = &localMutSlice[0]; }        // Error: escape-outer-slot（&localMutSlice[0] 继承局部数组借用来源）
    // unsafe { gPtr = localMutSlice.asMutPtr(); }   // Error: escape-outer-slot（localMutSlice.asMutPtr() 继承局部数组借用来源）
    outRaw = unsafe(headerSlice.asPtr());            // OK: 非移动增量 GC 下 GC 堆切片来源为 Static / Heap（调用方须保证 h 存活）

    var maybeLocal: ptr[i32] = ext;
    if (cond) {
        maybeLocal = unsafe(&x);
    }
    // gPtr = maybeLocal;                            // Error: escape-outer-slot（分支汇合保守保留局部借用寿命）

    var pair = PtrPair(p = null);
    pair.p = unsafe(&x);                             // OK（本行）: pair 声明晚于 x，且将 x 的局部借用寿命回灌至 pair
    _ = (box, outPtr, outSlice, dst, pBuf, paramMut, localBox, localMutSlice, headerSlice, maybeLocal, outRaw);
    return pair;                                     // Error: escape-return-local（pair 已因 pair.p = unsafe(&x) 回灌携带局部借用）
}

struct NativeBuf {
    var data: array[u8, 16];
}

class Holder {
    public var header: array[u8, 64] = [0; 64];
    public var raw: ptr[NativeBuf];
    public var tag: string = "";
    // public var leaked: slice[u8]; // Error: mem-stack-only（class 字段禁止存放 IsStackOnly 类型）

    public func __init__(self, raw: ptr[NativeBuf]) -> void {
        self.raw = raw;
    }
}

func id(s: slice[u8]) -> slice[u8] {
    return s;                                        // OK: ParamSlice 允许原样或切出子切片返还调用方
}

func classSliceAndRawPtr(h: Holder, paramSlice: slice[u8], dst: ptr[u8]) -> slice[u8] {
    const s: slice[u8] = h.header;                   // OK（Safe）: 栈上托管内部指针由 GC StackMap 只读保活
    const s2: slice[u8] = id(s);                     // OK（Safe）: IsStackOnly 视图始终位于栈上
    unsafe {
        const okElem: ptr[u8] = &h.header[0];        // OK（unsafe）: 非移动增量 GC 下允许对 unmanaged 的 class 字段取 &
        const okSlot: ptr[ptr[NativeBuf]] = &h.raw;  // OK（unsafe）: ptr[NativeBuf] 满足 isUnmanaged
        const okRaw: ptr[u8] = &(*h.raw).data[0];    // OK（unsafe）: 解引用独立原生指针 h.raw（等价于 &h.raw.data[0]）
        // const badManaged = &h.tag;                // Error: type-builtin-compound（string 非 unmanaged）

        const p: ?const_ptr[u8] = s.asPtr();         // OK（unsafe）: GC 堆切片来源为 Static / Heap（h / s 在栈上保活）
        const p2: ?const_ptr[u8] = paramSlice.asPtr();
        cWrite(1, okElem, 64);                       // OK（unsafe）: 非移动增量 GC 存活期地址恒定，无需运行期 Pin
        if (p2 != null) {
            cMemcpy(dst, p2, paramSlice.len());      // OK（unsafe）: 局部 const 配合 Smart Cast 直接解包非空 const_ptr[u8]
        }
        _ = (okSlot, okRaw, p);
    }
    const root = GcRoot.alloc(h);                    // OK: 若需跨函数/异步长期持有裸指针，显式使用 GcRoot 保活宿主
    defer root.free();
    return s2;                                       // OK（Safe）: 返回至调用方栈槽，继续由 StackMap 托管内部指针保活
}

class User {
    public var id: i32 = 0;
}

comptime const UnmanagedChecks: tuple[bool, bool, bool, bool, bool] = (
    isUnmanaged(i32),                                // true
    isUnmanaged(GcRoot[User]),                       // true
    isUnmanaged(string),                             // false
    isUnmanaged(void),                               // false
    std.builtin.isUnmanaged(type),                   // false
);

template[T: type]
where (isUnmanaged(T))
unsafe func inspectUnmanagedSlice(s: slice[T], sink: unsafe func(?const_ptr[T], usize) -> void) -> void {
    sink(s.asPtr(), s.len());                        // OK（unsafe）: where (isUnmanaged(T)) 保证 s.asPtr() 合法可用
}

func sliceAsPtrManagedCheck(
    names: slice[string],
    users: mut_slice[User],
    roots: slice[GcRoot[User]],
    text: string,
) -> void {
    unsafe {
        // _ = names.asPtr();                        // Error: type-builtin-compound / escape-slice-raw-ptr（isUnmanaged(string) == false）
        // _ = users.asMutPtr();                     // Error: type-builtin-compound / escape-slice-raw-ptr（isUnmanaged(User) == false）
        cWrite(1, text.bytes().asPtr(), text.bytes().len()); // OK（unsafe）: text.bytes() 为 slice[u8]，isUnmanaged(u8) == true
        inspectUnmanagedSlice[GcRoot[User]](roots, lambda(p, n) { _ = (p, n); }); // OK: Safe lambda 隐式转为 unsafe func
    }
    _ = (names, users);
}

func badOuter() -> void {
    var s: ?slice[i32] = null;
    {
        var inner: array[i32, 2] = [1, 2];
        const v: slice[i32] = inner;
        s = v;                 // Error: escape-outer-slot
    }
}

func badTemp(ref out: slice[i32]) -> void {
    var s: slice[i32] = [1, 2]; // Error: escape-temp-array-slice
    out = [1, 2];               // Error: escape-temp-array-slice（禁止临时右值数组写入 ref 形参）
    _ = s;
}

struct TaggedSlice {
    public var id: i32;
    public var buffer: slice[u8];
}

func okReturnExtractedValue() -> i32 {
    var arr: array[i32, 3] = [10, 20, 30];
    const s: slice[i32] = arr;
    var buf: array[u8, 4] = [1, 2, 3, 4];
    const data = TaggedSlice(id = 100, buffer = buf);
    return s[0] + data.id;      // OK（Safe）: s[0] 与 data.id 均为纯值 i32，不含借用成分，不继承局部借用标记
}

// func badViewConstRef(const ref arr: array[i32, 3]) -> slice[i32] {
//     return arr;              // Error: escape-return-local（禁止从 ref / const ref 形参派生 ParamRef 切片返回）
// }

func tailSlice(s: slice[i32]) -> slice[i32] {
    return s[1..];              // OK（Safe）: 从入参 ParamSlice 切出子切片返还调用方
}

func safeSliceReturnCheck() -> void {
    var arr: array[i32, 3] = [10, 20, 30];
    const okView: slice[i32] = tailSlice(arr);          // OK（Safe）: 返回值继承 Local(arr)，未超出 arr 寿命
    // const badView: slice[i32] = tailSlice([1, 2, 3]); // Error: escape-temp-array-slice（返回值继承 StmtTemp，禁止跨语句留存）
    _ = okView;
}
```
