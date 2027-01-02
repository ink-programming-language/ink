# 第 15 章：内存布局、ABI 与 C/C++ 互操作（FFI）

**学习目标**：
- 掌握 Ink 所有内置与复合类型的内存布局（尺寸、对齐、字段顺序、胖指针、`vptr` 与最小尺寸规则）。
- 精通四大布局控制属性：`#[repr("C")]`、`#[align(N)]`、`#[tag(IntType)]` 与 `#[packed]`（及未对齐地点限制）。
- 熟练声明调用约定 `#[abi(...)]`、`#[linkImport]`、`#[linkExport]`、C 变参 `...` 与不透明 FFI 类型。
- 清晰把握 FFI 安全白名单、C ABI 按值传递边界与位有效性 UB 陷阱。
- 熟练使用 `std.ffi`（`CString`/`CStr`/`CInt`/`DynamicLibrary`）、`ink.toml` 的 `[native]` 配置与 `ink ffi` 双向头文件生成工具。

**前置知识**：[第 06 章：内存模型、所有权、RAII 与生命周期](06-ownership-memory-and-lifecycle.md)、[第 14 章：编译期与运行期反射](14-reflection.md)。

---

## 15.1 内存布局基础：尺寸、对齐与胖指针

Ink **没有 C 风格的 `sizeof`/`alignof`/`offsetof` 关键字**，查询布局使用编译期反射或 `std.core` 的 `comptime func` 便捷函数（**在运行期表达式中使用时必须显式包裹 `comptime(...)`**，例如 `comptime(std.core.sizeOf[T]())`）：
- `typeInfo(T).size.value()` / `std.core.sizeOf[T]()`
- `typeInfo(T).align.value()` / `std.core.alignOf[T]()`
- `typeInfo(T).fields[i].offset.value()`

几条必须牢记的基础布局事实（详见 [`layout-struct-default`](../semantic/09-layout-and-ffi.md#layout-struct-default) 与 [`layout-pointer-abi`](../semantic/09-layout-and-ffi.md#layout-pointer-abi)）：
1. **字段严格按声明顺序排布**：编译器与后端**绝不会自动重排** `struct` 或 `class` 字段。
2. **最小对象尺寸 >= 1 字节**：空结构体 `struct Empty {}`、`tuple[]`、无捕获闭包都占 1 字节（对齐 1）；零长数组 `array[T, 0]` 占 `align(T)` 字节（例如 `array[u64, 0]` 占 8 字节！）。
3. **常见类型槽位宽度**（设 1 指针槽为 `P`，64 位目标 `P = 8`）：
   - 单槽（`1P`）：`*T`、`*const T`、具体类型/`class` 的 `&T` 与 `&const T`、`func_ptr(...) -> R`、非 Ink `#[abi("C")] func(...) -> R`、运行期反射句柄。
   - 双槽（`2P`）：`slice[T]` / `mut_slice[T]`（`{ptr, len}`）、`string`（`{ptr, tagged_len}`）、`*Interface` / `&Interface`（`{data_ptr, vtable_ptr}`）、Ink ABI `func(...) -> R`（`{storage, vtable_ptr}`）、`Task[T]` / `Generator[T]` / `AsyncGenerator[T]`（`{frame, dispatch}`）。
4. **`class` 布局**：偏移 `0` 处为隐藏 `vptr`，派生类字段从 `size(Base)` 之后开始（绝不复用基类尾部填充）。

---

## 15.2 布局控制属性：`#[repr("C")]`、`#[align]`、`#[tag]` 与 `#[packed]`

| 属性 | 目标 | 效果与关键约束 |
| --- | --- | --- |
| `#[repr("C")]` | `struct`、`union`、`enum` | 固定按目标 C ABI 规则布局（[`layout-repr-c`](../semantic/09-layout-and-ffi.md#layout-repr-c)）。单独 `#[repr("C")]` 的 `enum` 对齐 C `int` 宽度 |
| `#[align(N)]` | `class`、未标 `#[packed]` 的带体 `struct`/`union`、非导入运行期全局/静态变量、非 `comptime` 字段（`#[packed]` 类型仅允许静态字段） | `N` 须为 2 的幂；有效对齐取 `max(自然对齐, N)`，且类型大小向上取整至对齐倍数（[`layout-align`](../semantic/09-layout-and-ffi.md#layout-align)） |
| `#[tag(IntType)]` | `enum` | 固定枚举底层存储整型（如 `u8`/`i32`/`usize`），使非空枚举具备 FFI 安全资格（[`layout-enum-tag`](../semantic/09-layout-and-ffi.md#layout-enum-tag)） |
| `#[packed]` | 带体 `struct`、`union` | 取消全部字段间与尾部填充（宿主与字段对齐均降为 `1`），与 `#[align(N)]` 互斥，禁止按值含 `class`/`IsNonMovable`/自定义构造或拷贝/非平凡可析构字段（[`layout-packed`](../semantic/09-layout-and-ffi.md#layout-packed)） |

### 重点小心：`#[packed]` 的未对齐地点规则

在 `#[packed]` 结构体中，任何自身自然对齐 `> 1` 的字段（例如 `u16`、`u32`、`i64`）可能位于奇数地址上。为了避免硬件未对齐陷阱或 UB，编译器对这类字段实施严格的**静态未对齐保护**（[`layout-packed`](../semantic/09-layout-and-ffi.md#layout-packed)）：
- **允许**：直接按值读取（生成未对齐加载指令）、标量复合赋值（`pkt.len += 1;`），以及对自然对齐为 `1` 的 `u8`/`i8`/`bool` 字段正常取址。
- **禁止（编译错误）**：取址 `&pkt.port`、绑定 `&u16` 或 `&const u16`、传给 `forward`、数组转切片、以及调用任何 `&self`/`&const self` 方法（包括 `pkt.port.toString()`！）。
- **正确做法**：先按值拷贝到对齐的局部变量再借用或调用方法：

```ink
#[repr("C"), packed]
public struct NetHeader {
    public var version: u8;   // 对齐为 1，允许取址 &hdr.version
    public var port: u16;     // 偏移 1，未对齐！
    public var seq: u32;      // 偏移 3，未对齐！
}

func readPort(hdr: &const NetHeader) -> string {
    // return hdr.port.toString();  // 编译错误：未对齐地点禁止调用 &const self 方法！
    const portCopy: u16 = hdr.port; // 先按值读入栈上对齐变量
    return portCopy.toString();     // OK!
}
```

---

## 15.3 调用 Ink 与 C 互操作：`#[abi]`、`#[linkImport]`、`#[linkExport]`

### 1. 调用约定 `#[abi(...)]`（[`ffi-abi`](../semantic/09-layout-and-ffi.md#ffi-abi)）

- 最常用的是 **`#[abi("C")]`**（全平台默认 C ABI）；此外按目标平台支持 `"cdecl"`、`"stdcall"`、`"fastcall"`、`"vectorcall"`。
- **C 回调函数指针**：`func_ptr` 专属于 Ink ABI（禁止加 `#[abi]`）；要声明一个 C ABI 回调参数，请写 **`#[abi("C")] func(i32) -> i32`**（单槽裸函数指针，接受同 ABI 函数和无捕获 `lambda`！）。

### 2. FFI 安全类型白名单与 C ABI 按值边界（[`layout-repr-c`](../semantic/09-layout-and-ffi.md#layout-repr-c)）

- **FFI 安全类型**：定宽整型、`isize`/`usize`、`f32`/`f64`、`bool`（C `_Bool`）、`char`（C `uint32_t`）、非空 `array[T, N]`、单槽 `*T`/`*const T`（指向 FFI 安全类型或不透明类型）、非 Ink 单槽裸函数指针、非空无自定义拷贝/析构的 `#[repr("C")] struct`/`union`、以及带 `#[tag]` 或 `#[repr("C")]` 的非空 `enum`。
- **绝不 FFI 安全**：`class`、`string`、`&T`/`&const T`、`*Interface`、`slice`/`mut_slice`、`tuple`、`optional[T]`、`Task[T]`、Ink `func`/`func_ptr`、空结构体/空枚举、`array[T, 0]`。
- **重要边界**：Ink **不会**像 C 那样把按值数组参数自动退化为指针，因此跨 C ABI 函数签名禁止直接按值传/返 `array[T, N]` 或 `IsNonMovable` 类型——请传 `*const T`（或把数组包装在 `#[repr("C")] struct` 中）。

### 3. 从 Ink 调用 C & 把 Ink 导出给 C（[`ffi-link-symbol`](../semantic/09-layout-and-ffi.md#ffi-link-symbol)）

```ink
from std.ffi import CInt, CSize, CString;
from std.io import printlnFmt;

// 1. 声明不透明 C 句柄类型（无体 struct;，只能以指针 *CFile / *const CFile 持有，不可解引用或构造）
#[linkImport]
public struct CFile;

// 2. 导入 C 函数（无函数体，可选指定精确导出符号名）
#[abi("C"), linkImport("strlen")]
func cStrlen(s: *const u8) -> CSize;

// 3. 导入 C 变参函数（仅限无体 #[linkImport] 的 "C"/"cdecl" 函数）
#[abi("C"), linkImport("snprintf")]
func cSnprintf(buf: *u8, size: CSize, fmt: *const u8, ...) -> CInt;

// 4. 导出 Ink 函数供 C/C++ 调用
#[abi("C"), linkExport("ink_add_pair")]
public func addPair(a: CInt, b: CInt) -> CInt {
    return a + b;
}

func demoFfi() -> void {
    // Ink 的 string 不保证 NUL 结尾！传给 C API 必须用 std.ffi.CString
    var cs = CString.fromString("hello ffi");
    if (cs.isOk()) {
        const owned = cs.take();
        const len = cStrlen(owned.asPtr());
        printlnFmt("C strlen = {}", len);
    }

    // 调用 C 变参：未定型整数与裸 nullptr 会报编译错误，必须显式 cast！
    var outBuf: array[u8, 64] = [0; 64];
    var fmtRes = CString.fromString("v=%d");
    if (fmtRes.isOk()) {
        const fmt = fmtRes.take();
        const outSlice: mut_slice[u8] = outBuf;
        _ = cSnprintf(outSlice.asMutPtr(), cast[CSize](64), fmt.asPtr(), cast[CInt](42));
    }
}
```

> [!CAUTION]
> **跨 FFI 的位有效性契约（UB 高发区！）**（[`layout-ffi-validity`](../semantic/09-layout-and-ffi.md#layout-ffi-validity)）：
> Ink 不会在 FFI 边界插入隐式校验陷阱。如果 C 函数返回了 `7` 给一个只定义了 `0, 1` 的 Ink `enum`，或返回了非 `0`/`1` 字节给 `bool`，或返回了代理码点给 `char`，立即构成**未定义行为（UB）**！面对不可信的外部 C 状态码，务必在 `#[linkImport]` 签名中用原始整型（如 `CInt` / `u8`）接收，再在 Ink 中用 `switch` 校验转换为安全的 `enum` 或 `optional`。

---

## 15.4 `std.ffi`、链接原生库与 `ink ffi` 双向工具

### 1. `std.ffi` 常用工具（[`std.ffi`](../std/system.md#外部函数接口支持stdffi)）

- **跨平台 C 别名**：`CChar`、`CInt`、`CUInt`、`CLong`（自动区分 Windows LLP64 的 32 位与 Linux/macOS LP64 的 64 位！）、`CSize`、`CWChar`、`CVoidPtr`（`*u8`）、`CConstVoidPtr`（`*const u8`）。
- **`CString` / `CStr`**：`CString.fromString` 严格拒绝内部 NUL 字节并返回 `Result[CString, NulError]`；`CStr.fromPtr(rawPtr).toString()`（`fromPtr` 遇 `nullptr` 触发陷阱，可空指针请用 `CStr.fromPtrChecked(rawPtr)`）严格校验 UTF-8 并返回 `Result[string, IoError]`，有损直返 `string` 可用 `toStringLossy()`。
- **UTF-16 转换**（Windows Win32 API 必备）：`toUtf16Z`、`fromUtf16`。
- **运行期动态加载库**：`DynamicLibrary.open("mylib.dll")` + `symbolRaw("func_name")`。

### 2. 在 `ink.toml` 中链接 C 静态库 / 动态库

```toml
[native]
search-dirs = ["native/lib"]
libs = ["sqlite3"]
link-args = []

# Windows COFF 区分静态导入与 DLL 动态导入符号时可补充：
[[native.providers]]
target = "x86_64-pc-windows-msvc"
library = "mylib"
kind = "dylib"
symbols = ["my_c_func"]
```

### 3. 双向头文件生成工具：`ink ffi`（[`ink-ffi`](../architecture/toolchain/ecosystem/ffigen.md#arch-ecosystem-ffigen)）

再也不用手工对照写容易出错的 C 声明了！

```powershell
# 1. 从已编译的 Ink 包 .inkmeta 自动导出 C11 / C++17 头文件（附带 sizeof/alignof/offsetof 静态断言！）
ink ffi export-header --meta target/.../mylib.inkmeta -o include/mylib.h --lang c11

# 2. 基于内置 Clang 22.1.8 直接解析 C 头文件并生成 Ink FFI 绑定文件
ink ffi import-header third_party/zlib.h -o src/zlib_ffi.ink --allowlist-func "^inflate.*" -- -I third_party
```

发布跨版本稳定的原生动态库（`kind = "dylib"`）时，应仅通过 `#[abi("C")]` + `#[linkExport]` + `#[repr("C")]` 暴露稳定边界，并配合 `ink meta diff --abi-only --fail-on-breaking` 守卫二进制兼容性（详见 [`ffi-library-boundary`](../semantic/09-layout-and-ffi.md#ffi-library-boundary) 与 [`ink-meta diff`](../architecture/toolchain/inspect/meta.md#arch-inspect-diff)）。

---

## 15.5 常见陷阱速查

| 误区 | 阶段与原因 | 正确做法 |
| --- | --- | --- |
| 直接把 `s.bytes().asPtr()` 传给要求 NUL 结尾的 C 函数 | 运行期 UB：堆分配的 `string` 不保证末尾有 `'\0'` | 用 `std.ffi.CString.fromString(s)` 转换后再传 `.asPtr()` |
| 对 `#[abi("C")]` 函数传 `func_ptr(i32) -> i32` | 语义编译错误：`func_ptr` 是 Ink ABI | 写成 `#[abi("C")] func(i32) -> i32` |
| 调用 C 变参 `cPrintf(fmt, 42)` 未转型 `42` | 语义编译错误：C 变参禁止未定型整数与裸 `nullptr` | 显式写 `cast[CInt](42)` 或 `cast[*u8](nullptr)` |
| 对 `#[packed]` 中 `u32` 字段写 `&pkt.field` | 语义编译错误：禁止对自然对齐 `> 1` 的未对齐字段取址或借用 | 先按值拷贝到对齐局部变量再操作 |
| 给不透明类型写 `#[linkImport("FILE")] struct CFile;` | 语义编译错误：无体不透明类型禁止传符号名参数 | 写无参 `#[linkImport] struct CFile;` |
| 直接用 C `int` 对应 Ink `i64` 或用 `CLong` 假定恒为 64 位 | 跨平台 ABI 错误：Windows 64 位上 C `long` 是 32 位 | 始终使用 `std.ffi` 的 `CInt`、`CLong`、`CSize` 等目标感知别名 |

---

## 15.6 动手练习

1. 定义一个带 `#[repr("C")]` 的结构体和一个相同字段但带 `#[repr("C"), packed]` 的结构体，用声明级 `comptime { ... }` 配合 `compileError` 断言两者的 `size`、`align` 以及每个字段的 `offset`（如需在运行期打印，可在 `main` 中通过 `printlnFmt(..., comptime(...))` 输出）。
2. 编写一个 `kind = "dylib"` 的小型 Ink 库，导出两个 `#[abi("C"), linkExport]` 函数（一个接收 `#[repr("C")] struct`，一个接收 `#[abi("C")] func(i32) -> i32` 回调），构建后运行 `ink ffi export-header` 检查生成的 `.h` 头文件和 `static_assert`。
3. 在一个二进制包中使用 `#[abi("C"), linkImport]` 调用标准 C 库的 `abs` 或 `strlen`（搭配 `std.ffi.CString`），验证端到端编译与运行。

---

## 规范参考

- [指针/胖指针/虚表 ABI `layout-pointer-abi`](../semantic/09-layout-and-ffi.md#layout-pointer-abi)、[默认布局 `layout-struct-default`](../semantic/09-layout-and-ffi.md#layout-struct-default)
- [`#[repr("C")]` 与 FFI 白名单 `layout-repr-c`](../semantic/09-layout-and-ffi.md#layout-repr-c)、[`#[packed]`](../semantic/09-layout-and-ffi.md#layout-packed)、[`#[align]`](../semantic/09-layout-and-ffi.md#layout-align)、[`#[tag]`](../semantic/09-layout-and-ffi.md#layout-enum-tag) 与 [位有效性 `layout-ffi-validity`](../semantic/09-layout-and-ffi.md#layout-ffi-validity)
- [调用约定 `ffi-abi`](../semantic/09-layout-and-ffi.md#ffi-abi)、[C 变参 `ffi-c-variadic`](../semantic/09-layout-and-ffi.md#ffi-c-variadic)、[外部符号 `ffi-link-symbol`](../semantic/09-layout-and-ffi.md#ffi-link-symbol) 与 [动态库边界 `ffi-library-boundary`](../semantic/09-layout-and-ffi.md#ffi-library-boundary)
- [`std.ffi` 模块](../std/system.md#外部函数接口支持stdffi) 与 [`ink-ffi` 工具](../architecture/toolchain/ecosystem/ffigen.md#arch-ecosystem-ffigen)

---

上一章：[第 14 章：编译期与运行期反射](14-reflection.md) ｜ 下一章：[第 16 章：多线程并发、异步协程与生成器](16-concurrency-async-and-generators.md)
