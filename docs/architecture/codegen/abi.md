# `ink::codegen` AOT 符号名封装与 ABI 降低

- **源码路径**：`src/include/ink/hir/target_abi.h`、`src/lib/hir/`、`src/include/ink/codegen/abi_lowering.h`、`src/lib/codegen/`
- **关联规范**：[`ffi-abi`](../../semantic/09-layout-and-ffi.md#ffi-abi)、[`ffi-c-variadic`](../../semantic/09-layout-and-ffi.md#ffi-c-variadic)、[`ffi-link-symbol`](../../semantic/09-layout-and-ffi.md#ffi-link-symbol)、[`ffi-type-key`](../../semantic/09-layout-and-ffi.md#ffi-type-key)、[`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)

---

### arch-codegen-abi

**AOT LLVM 符号封装与调用约定降低（`AbiLowering`）** `[DONE]`

> [!NOTE]
> 跨单元符号修饰器 `SymbolMangler` 与合成生命周期标签 `SynthLifecycleTag` 的**唯一事实来源（SSOT）**已归属 [`sema/types.md#arch-sema-mangler`](../sema/types.md#arch-sema-mangler) 与 [`hir/nodes.md#arch-hir-containers`](../hir/nodes.md#arch-hir-containers)，间接 `sret` 返回判定 [`hir::usesIndirectSretReturn`](../hir/types.md#返回槽与物理返回方式) 与 Windows 符号后缀字节数计算 [`hir::computeWin32ParamStackBytes`](../hir/types.md#装饰参数字节数) 归属 `ink::hir`。本节定义目标物理分类及其到 LLVM 的映射。

#### 目标 ABI 分类结果

`ink::hir` 中的 `TargetAbiClassifier` 按 [Ink 聚合分类](#ink-聚合物理分类)或[外部 ABI 矩阵](#llvm-符号与签名降低)分类。`PhysicalFuncAbi` 描述固定部分，`PhysicalCallAbi` 在此基础上附加提升后的变参分类。两者均不含 LLVM 对象，包含调用约定、变参边界、返回方式与物理类型、各参数的物理类型与顺序、角色、对齐、寄存器标记及扩展属性，保留隐藏项、占位项与源参数到物理参数的映射。对同一目标、完整签名与布局，[HIR 返回判定](../hir/types.md#返回槽与物理返回方式)、[链接核验](../inkmeta/schema.md#arch-inkmeta-link)和 `AbiLowering` 使用同一结果。前两者不得依赖 `ink::codegen` 或创建 LLVM 对象。`LoweredFuncAbi`、`LoweredCallAbi` 是后端将结果映射为 LLVM 类型和属性后的视图。

分类器通过 `TypeTable::target()` 读取有效目标。`PhysicalType` 用标量类别和位宽、指针、聚合分量或已有存储类型描述传递形态。`StorageType` 在会话内用 `hir::TypeId` 关联存储布局，跨包比较见[物理契约](../inkmeta/schema.md#arch-inkmeta-link)。`PhysicalArgMapping` 的下标按完整物理参数序列计，后端逐项映射到同一下标的 LLVM 参数。

**分工**。Ink ABI 的物理签名描述 IR 中的类型、参数顺序、属性与字节映射。[调用 ABI 版本](../inkmeta/schema.md#arch-inkmeta-call-abi)相同的声明、定义、转发桩和调用点使用同一分类器。`AbiKind::Ink` 映射到 LLVM 默认调用约定 `llvm::CallingConv::C`（`ccc`），不新增 `inkcc`。寄存器分配、栈位置和机器级返回方式由目标后端决定。直接分量不保证占用寄存器，`HasSretParam` 仅表示 IR 签名中显式的 `sret`。

C 系签名独立按[外部 ABI 矩阵](#llvm-符号与签名降低)分类。仅把存储结构体交给 `ccc` 不能代替源语言的参数与返回分类。用同一目标的 Clang 输出核对 IR 签名、属性和双向调用，不依赖 `clang/lib` 私有实现。例如 `struct Mixed { double x; long long y; };` 的 C 函数 `struct Mixed f(struct Mixed);` 在 Windows x64 上使用 `sret` 和副本指针，在 Linux AArch64 上参数和返回值均为 `[2 x i64]`。

验收时，分别用无后端的核验工具和 AOT 核对同一外部声明与运行时入口，覆盖 [C 系调用约定](../../semantic/09-layout-and-ffi.md#ffi-abi)的聚合间接返回、窄标量和寄存器占位。

#### Ink 聚合物理分类

`TargetAbiClassifier::classifyInkAggregate` 对每个按值聚合形参（含按值接收者）和聚合返回值分别分类。它只使用[有效目标](../sema/session.md#arch-sema-target)、具体类型及已完成的布局。令 `W = Target.pointerByteWidth()`，`S = TypeLayout::ByteSize`，`A = TypeLayout::ByteAlign`，均以字节计。以下步骤按顺序执行，前一步已确定传递方式时即停止。

1. **保留地址与大小限制**。先查 [`requiresInPlaceStorage`](../hir/types.md#返回槽与物理返回方式)。命中时形参用 `IndirectOwnedParamPtr`。否则仅 `S <= 2 * W` 且 `A <= W` 的聚合继续尝试直接传递。超限或下述封装不安全时，形参用 `IndirectCallerCopyPtr`。同一类型用作返回值时，以上三种情况均用 `IndirectSret`。
2. **按布局收集值区间**。按[对象内偏移](../hir/types.md#arch-hir-types)递增展开字段、元组分量、闭包捕获和数组元素。数组按步幅定位，内建类型按[槽布局](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)展开，指针不追入目标。双槽 `func` 的 [`storage`](../../semantic/04-calls-and-lifecycle.md#closure-fn-value) 视为原始存储，不假设其中一定有指针。普通间隙、尾部填充及[空对象](../../semantic/09-layout-and-ffi.md#layout-struct-default)的存储不产生值区间。`union` 保留整个对象表示作为一个原始字节区间，包括[联合体内部与尾部字节](../../semantic/03-memory-and-ownership.md#mem-union-plain)，不展开重叠字段。
3. **优先自然展开**。若全部值区间恰为一个或两个互不重叠的完整标量槽，且 `A` 和每个槽在对象内的偏移均为该槽自然对齐的倍数，按偏移顺序各取一个分量。分量沿用[存储类型](#llvm-符号与签名降低)的整数或浮点位宽、枚举底层类型或单槽指针类型，每项映射整个标量到分量偏移 0。不把相邻的窄标量合成一项。
4. **按字封装**。其余情况从对象偏移 0 起每 `W` 字节取一个 `8 * W` 位整数，共 `ceil(S / W)` 个。分量 `j` 仅映射值区间与 `[j * W, min(S, (j + 1) * W))` 的交集，交集起点 `p` 对应分量偏移 `p - j * W`。跨界区间在字边界拆分。先将每个分量置零，再按目标字节序写入映射字节。空对象传零，末字不足处保持零。若无法为该类型的所有合法值确定相同的可读范围（如原始存储可能有未初始化部分），或无法经整数无损往返（如指针带有额外状态），使用第 1 步的间接路径。不得按当前值、活跃字段或优化结果改变签名。

直接聚合的角色为 `DirectAggregate`。形参分量连续写入 `Params`，由同一 `PhysicalArgMapping` 覆盖。单分量返回直接用该类型，双分量返回令 `ReturnType.Form` 为 `Aggregate`，在 `ReturnType.Elements` 中依次记录两项，映射为 LLVM 非打包字面结构体 `{ T0, T1 }`。直接分量不附 `inreg`、`byval`、`signext` 或 `zeroext`。间接返回的 LLVM 形参和属性见[签名降低](#llvm-符号与签名降低)。

**字节映射**。每个直接分量的 `PhysicalType::ObjectBytes` 按 `ObjectOffset` 递增记录非空区间，`ObjectOffset` 和 `ComponentOffset` 分别从对象与分量在目标内存中的低地址起算，长度为 `ByteCount`。两端都相邻的区间合并。先检查偏移加法溢出和两端边界，再核对每个值字节恰好映射一次且分量内不重叠。`AbiLowering` 按分量保留映射，封送和逆向重建均遵守[实际地址对齐](emit.md#结果槽地址与对齐)，不读普通填充，不做浮点数值转换。其他分类的 `ObjectBytes` 为空。

以下测试输入均无保址要求，未特别标注的结构按列出的自然对齐槽紧邻排列。表中列出直接分量或间接路径。

| 聚合 | `W = 4` | `W = 8` |
| --- | --- | --- |
| 两个自然对齐的 `f32` 或两个 `i32` | `float, float` 或 `i32, i32` | `float, float` 或 `i32, i32` |
| 自然对齐的 `f64, i64` | 间接 | `double, i64` |
| 两个数据指针槽 | `ptr, ptr` | `ptr, ptr` |
| `array[u8, 3]` | 一个 `i32` | 一个 `i64` |
| `#[align(8)]` 的空结构 | 间接 | 一个值为零的 `i64` |
| `#[align(16)]` 的空结构 | 间接 | 间接 |

对上述输入及带初始化钩子的同尺寸结构、实际未对齐的打包字段和联合体，在定义、跨包恢复、直接与间接调用四处比较[物理契约](../inkmeta/schema.md#arch-inkmeta-link)的规范字节，并检查封送往返后的值区间。覆盖大小端和跨字字段，单独篡改分量偏移，验证核验器能检出。

#### LLVM 符号与签名降低

1. **AOT LLVM `"\01"` 字面量前缀封装（`formatAotLlvmGlobalName`）**
   - 仅消费[发射计划](../sema/emission.md#arch-sema-emission)中的函数与全局变量，以 [`SymbolMangler`](../sema/types.md#arch-sema-mangler) 的结果为候选名。本地定义经[本地名分配](driver.md#目标文件内的本地名字)确定实际拼写。[不透明声明](../../semantic/09-layout-and-ffi.md#ffi-link-symbol)只提供类型身份。
   - 仅当 AOT 后端在 `llvm::Module` 中为显式 `#[linkImport]` / `#[linkExport]` 实体创建 `llvm::Function` 或 `llvm::GlobalVariable` 时，调用 `formatAotLlvmGlobalName(MangledName, /*IsExplicitFfiSymbol=*/true)` 前置 LLVM 字面量前缀 `"\01"`，禁止 LLVM `Mangler` 对 `TargetContext::decorateExternalSymbol` 已修饰好的外部符号二次叠加 `_` / `@N` 或篡改 Ink ABI 裸符号。
2. **调用约定、存储类型与参数封送（`AbiLowering`）**
   - `lowerFunctionSignature` 将 `classifyFunctionSignature` 的[结果](#目标-abi-分类结果)映射为 `LoweredFuncAbi`，`HasSretParam` 取决于 `ReturnRole` 是否为 `IndirectSret`。分类器的返回判定与 [`hir::usesIndirectSretReturn`](../hir/types.md#返回槽与物理返回方式) 共用同一查询，定义和调用共用本会话的签名分类结果，缓存以有效目标、完整签名、入口种类、隐藏环境、已提升尾参类型和布局为依据，布局失效时同步失效。用同一函数的源码构建与跨包恢复结果核对物理签名，覆盖纯编译期、带初始化钩子、直接传递的聚合和 C 系边界。`Win32ParamStackBytes` 取该签名的[后缀字节数](../hir/types.md#装饰参数字节数)。
     - 间接返回映射为 `LoweredReturnRole::IndirectSret`。把被调方对返回存储要求的对齐写入 `SretPointer` 的 `ExplicitAlign`，定义与调用均携带一致的 `sret(T)` 和 `align` 属性。自定义 `__copy__` 与普通调用共用[结果槽传递](emit.md#结果槽地址与对齐)，不附加隐藏的对象状态。
     - [`CopyAssign` 与 `MoveAssign`](../hir/nodes.md#arch-hir-stmts) 静态分派，接收者和源参数均传引用地址。借用参数无按值副本或形参析构。
     - Ink ABI 的按值聚合形参（含按值接收者）按[聚合分类](#ink-聚合物理分类)封送。对 `IndirectOwnedParamPtr`，调用方直接以形参拥有槽作为初始化目的地，将槽地址传给被调方。这也适用于以 `sret` 调用或自定义拷贝初始化形参。`IndirectCallerCopyPtr` 传调用方副本的裸 `ptr`。两者均由被调方负责拥有槽析构。
   - **隐藏首部形参确定槽序（消除槽 0 冲突）**：当函数同时需要 `sret` 返回槽与闭包环境指针时，槽位顺序固定为：**`SretPointer` 恒居槽 0（附带 LLVM `sret(T)` 属性），`ClosureEnvPtr` 紧随其后（存在 `sret` 时居槽 1，否则居槽 0）**。Ink ABI 普通函数、静态方法、局部函数、无捕获闭包及 `func_ptr` 恒满足 `HasClosureEnvParam = false`；仅匿名有捕获闭包直接入口与双槽 [`func`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi) 的 `invoker_fn` / `destroy_fn` 启用 `HasClosureEnvParam = true`。
   - **精确匹配 `LayoutTable` 的存储类型降低（`lowerStorageType`）**：绝不依赖 LLVM 默认结构体对齐猜算，保证任何类型的 LLVM 分配尺寸严格等于 `hir::TypeLayout::ByteSize`。独立分配的 `alloca` 与全局变量满足 `hir::TypeLayout::ByteAlign` 和适用的显式对齐要求。各次访存使用[地址本身能保证的对齐](emit.md#结果槽地址与对齐)（构建打包结构体 `<{ ... }>` 时，凡 `PadBytes == 0` 必须省略 `[0 x i8]` 零长填充项）：
     - 基础标量与单槽指针：`i8`/`u8`→`i8`、`i16`/`u16`→`i16`、`i32`/`u32`/`char`→`i32`、`i64`/`u64`→`i64`、`isize`/`usize`→目标指针宽度整型（`i32`/`i64`）、`f32`→`float`、`f64`→`double`、所有单槽指针（`*T`/`*const T`/`&T`/`&const T`/`func_ptr`/不透明指针）→LLVM 不透明 `ptr`；
     - `bool` 以 `i8` 存取，外部 C 系标量边界用 `i1`，转换时显式截断或零扩展。参数及返回的 LLVM 属性由后端按下述分类结果映射。
     - 空 `struct`（含 `#[align(16)] struct E {}`）、空 `tuple`、无捕获闭包、`array[T, 0]` 与 `union` 的普通存储视图均映射为精确字节数组 `[Layout.ByteSize x i8]`，数组步幅按该分配尺寸计算。全局定义使用[静态初始化类型规划](emit.md#arch-codegen-globals)承载重定位。
     - 含字段的 `struct` / `class`（含 `#[packed]` 与字段级 `#[align(N)]`）、非空 `tuple` 与有捕获匿名 `Closure` 统一降低为**带显式非零填充字段的打包 LLVM 结构体 `<{ ... }>`**（派生 `class` 以直接基类存储类型为首字段，仅当 `PadBytes > 0` 时插入 `[PadBytes x i8]`）；非空 `array[T, N]`（`N >= 1`）映射为 `[N x lowerStorageType(T)]`；
     - `enum`：仅当 `!Layout.EnumStorageType.valid()`（无 `#[tag]` 且无 `#[repr("C")]` 的空枚举）时映射为 `[1 x i8]`；只要存在 `EnumStorageType`（含带 `#[tag(Int)]` 或 `#[repr("C")]` 的空枚举，见 [`layout-enum-tag`](../../semantic/09-layout-and-ffi.md#layout-enum-tag)），一律映射为 `EnumStorageType` 对应整型；
     - 五种运行期反射句柄（`RuntimeTypeInfo`/`RuntimeFieldInfo`/`RuntimeMethodInfo`/`RuntimeVariantInfo`/`RuntimeTagInfo`）统一映射为单槽结构体 `{ ptr }`；`*Interface`/`&Interface`/`string`/`slice`/`mut_slice` 映射为双槽定长结构体；双槽 `func` 严格按 [`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi) `{ storage, vtable_ptr }` 字段序映射为 **`<{ [InlineStorageBytes x i8], [PadBytes x i8]?, ptr }>`**（内联存储 `storage` 居偏移 `0`，对齐取 `max(align(data_ptr), align(fn_ptr))`，`PadBytes == 0` 时省略填充字段，`vtable_ptr` 居末槽）。
   - **外部 ABI 分类矩阵**。[`TargetAbiClassifier`](#目标-abi-分类结果) 按 [`TargetContext`](../sema/session.md#arch-sema-target) 的 `os()`、`arch()`、`abiEnvironment()` 选择分类规则，再按 [`ffi-abi`](../../semantic/09-layout-and-ffi.md#ffi-abi) 选择约定和变参能力。下列四组目标为本轮优先落地的外部 C 系分类器；`RiscV32`（ILP32/ILP32D）与 `RiscV64`（LP64/LP64D）规划规则为 ≤ `2 * XLEN` 聚合按整型/双浮点寄存器对传递与返回（硬件浮点 ABI 对 ≤2 成员浮点聚合走 `fa0..fa7`）、超界聚合走 `IndirectCallerCopyPtr` 与 `IndirectSret`（`a0`），在其分类器实际实现前由[语义阶段的目标能力查询](../sema/session.md#arch-sema-target)拒绝相应外部 ABI，不回退到宿主或近似架构：
     - **Windows MSVC x86-64**：1/2/4/8 字节 2 的幂聚合按整型寄存器传递与返回；其余聚合形参采用 `LoweredParamRole::IndirectCallerCopyPtr`（传指向调用方拷贝的裸 `ptr`，**不**标注 SysV `byval(T)`）、返回值采用 `IndirectSret`；Win64 `vectorcall` 额外支持 HFA/HVA（最多 4 元素同类浮点/向量）经 `XMM0..5` 传参与 `XMM0..3` 返回——**在 LLVM 22.1.8 `SelectionDAGBuilder` 上必须使用 `LoweredParamRole::DirectInRegHvaAggregate` 保留未展平的 `llvm::StructType` 并标注 `inreg` 以正确触发 `x86_vectorcallcc` 两趟寄存器分配**（严禁展平为多个独立标量形参）。
     - **Linux GNU / musl 与 macOS Darwin 的 x86-64（SysV AMD64）**：≤16 字节且不含实际未对齐字段的聚合按 eightbyte 分类为 `INTEGER`/`SSE`/`NO_CLASS`/`MEMORY` 拆分至最多 2 个寄存器（`DirectAggregate`，各目标寄存器 LLVM 类型写入 `LoweredArgMapping::CoercedTypes` / `LoweredFuncAbi::ReturnCoercedType`）；`MEMORY` 类聚合栈传 `IndirectByValPtr`（`byval(<{ ... }>)`，显式对齐夹紧为 `max(ByteAlign, 8)`）或间接返回 `IndirectSret`。当 `HasSretParam == true` 时，隐藏 `sret` 占用 `%rdi`，剩余 GP 寄存器配额由 6 扣减为 **5**；分类为寄存器传参但剩余配额（可用 GP / 8 XMM）不足时，回滚该参数对两类寄存器的占用，整个参数改用栈传；
     - **Linux GNU / musl、macOS Darwin 与 Windows MSVC 的 AArch64**。HFA/HVA（最多 4 个同类浮点或向量元素）可直接传递和返回。其他聚合在 16 字节以内按普通聚合分类，超过时参数用 `IndirectCallerCopyPtr`，返回用 `sret`（`x8`）。Linux ELF 采用 AAPCS64。Darwin ARM64 对小于 32 位的栈参数紧凑对齐，变参尾项全部落栈。Windows ARM64 按整个 `SemFuncSig::IsCVariadic` 选择参数规则。非变参按标准 AAPCS64 分类。变参函数的固定项和尾项均关闭 HFA/HVA 特例，按普通聚合分类，返回值仍独立使用返回分类。例如三个 `f64` 组成的同质结构在 `one(H)` 中直接传递，在 `many(H, ...)` 中即使尾项为空也传副本指针。
     - **Windows MSVC 与 Linux GNU / musl 的 x86-32**：Win32 `vectorcall` 支持前 2 个符合条件的整型/指针形参走 `ECX`/`EDX`（`InReg = true`）以及两趟分配经 `XMM0..5` 传递 HFA/HVA（同样使用 `DirectInRegHvaAggregate` + `inreg`）；Linux i386 SysV 对全部聚合使用隐藏 `sret`。
       - Win32 MSVC 的返回分类先按[目标 Clang 的 `X86_32ABIInfo::classifyReturnType`](../../../src/third_party/llvm/clang/lib/CodeGen/Targets/X86.cpp)检查 `vectorcall` 的 HFA/HVA。命中时 `DirectAggregate` 保留同质聚合的直接返回类型，由 `x86_vectorcallcc` 经 `XMM0..3` 返回，不消耗参数配额。其余 POD 聚合按普通尺寸分支处理，1/2/4/8 字节经 `EAX` 或 `EDX:EAX` 返回，其他尺寸用 `sret`。用 2、3、4 个 `f32` 的同质结构和普通整数结构对照 C 与 Ink 的双向直调及间接调用，两个 `f32` 的结构在 `vectorcall` 下直接返回浮点聚合，在 `cdecl` 下返回 `i64`。
       - `fastcall` 按形参顺序分配 `ECX`、`EDX`。隐藏 `sret` 不扣减这两项。尚有配额时，至多 32 位的整数类标量（含枚举、`bool`、`char`）和指针各用一项并标 `InReg`，其他普通标量不占用。Win32 的栈传聚合不扣减配额，对强制间接传递的固定参数，其副本地址按指针处理。
       - Linux i386 GNU / musl 的 `fastcall` 按[目标 Clang 的 `X86_32ABIInfo`](../../../src/third_party/llvm/clang/lib/CodeGen/Targets/X86.cpp)处理聚合。除归为浮点类的单元素聚合外，按 `ceil(ByteSize / 4)` 扣减剩余配额，最低减至零。至多 16 字节且各字段均为 32 或 64 位标量、字段尺寸之和等于对象尺寸的聚合用 `ExpandedStackAggregate` 按字段展开栈传。仅当该聚合已扣一项且仍有配额时，在展开项前插入一个 `InRegPadding`。其余聚合走下述 `byval` 路径，不插入占位。
       - 占位在 `LlvmFuncType` 与 `ParamAttrs` 中各占一项，类型为 `i32`，`InReg = true`。它不属于任何 `ParamMappings` 区间，后续 `FirstLlvmArgIndex` 计入该项。被调方不为它绑定源形参，调用方传 `undef`，不求值额外的实参。对 `struct B { int x; };` 的 `void __fastcall q(struct B a, int b)`，直接和间接调用均应在 Linux i386 生成 `(i32 inreg undef, i32 %a_x, i32 inreg %b)`，在 Win32 省去首项，分别用 `EDX` 和 `ECX` 传 `b`。
       - 目标支持按值传递的前提按[FFI 校验](../sema/types.md#arch-sema-layout-ffi)处理。Win32 MSVC 对未由寄存器规则处理的固定聚合形参检查 [`RequiredAlign`](../hir/types.md#arch-hir-types)。大于 4 时使用 `IndirectCallerCopyPtr`，传对齐副本地址。变参尾项不套用此固定形参规则。
       - 两种目标的普通非向量聚合需 `byval(T)` 栈传时，`ExplicitAlign` 为 4。`ByteAlign` 更高时在被调方入口按[形参槽绑定](emit.md#arch-codegen-functions)重新对齐。例如 Win32 普通三 `f64` 结构的 `ByteAlign` 为 8，入栈仅保证 4。
   - **扩展属性（`SignExt` / `ZeroExt` 目标矩阵）**。按约定分别生成固定参数 `ParamAttrs`、返回值 `ReturnAttrs` 和变参尾部的物理参数属性。`SignExt` 和 `ZeroExt` 互斥，允许两者都不设置。声明与定义使用同一结果，调用指令同步应用返回和每一物理参数的属性：
     - **SysV AMD64 / Linux x86-32 / Win32 x86-32**：窄有符号整型（`i8`/`i16` 及有符号窄枚举）标 `SignExt`，窄无符号整型（`u8`/`u16` 及无符号窄枚举）与 `bool`（`i1`）标 `ZeroExt`；
     - **Win64 MSVC x86-64** 的 `bool` 参数和返回值在 `i1` 上标 `ZeroExt`，其余标量均不设 `SignExt` / `ZeroExt`。双向联调时以 `x & 1` 的结果为布尔值，令整数输入依次为 0、1、2，核对直接与间接调用都读回 0、1、0。
     - **Linux ELF AAPCS64 / Windows ARM64**：默认均不设 `SignExt`/`ZeroExt`（按 AAPCS64 规则高位未定义，被调方自行截断）；
     - **macOS Darwin ARM64**：`bool`（`i1`）与窄无符号整型（`u8`/`u16`）形参与返回值标 `ZeroExt`，窄有符号整型（`i8`/`i16`）标 `SignExt`（以 `_Bool test(_Bool)` 验证三环境：仅 Darwin 带 `zeroext`，Linux 与 Windows 不带）。
   - **调用点封送**。`TargetAbiClassifier::classifyCallSignature` 与 `classifyFunctionSignature` 共用 `classifyFixed`。固定参数分类始终读取签名的变参标记，与本次调用的尾项数量无关。前者保留固定部分分类结束时的 `ArgumentState`（含隐藏形参、寄存器占用、参数序号和栈位置），按 [`VariadicEvalIndices`](../hir/nodes.md#arch-hir-exprs) 对应的已[提升](../../semantic/09-layout-and-ffi.md#ffi-c-variadic)类型依次延续同一目标的变参分类。`AbiLowering::lowerCallSignature` 将每项映射为一条 `VariadicMappings`，按实际 LLVM 参数数追加 `VariadicAttrs`。`FirstLlvmArgIndex` 从整个调用的第零项计，调用方拷贝由 `IndirectCallerCopyPtr` 指定，`byval` 等由对应属性给出。直接与间接调用同路，零尾项返回空列表。物理尾参不进入 `LlvmFuncType` 的固定参数。

#### 接口方法槽签名

`TargetAbiClassifier::classifyInterfaceSlotSignature` 按[接口方法清单](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)中该槽的静态声明分类，由 `lowerInterfaceSlotSignature` 映射到 `LoweredFuncAbi`。保留返回分类与非接收者形参的分类。`ReceiverMapping` 仅含一个 `DirectScalarOrPtr` 数据指针，放在可选 `sret` 之后、普通形参之前，无闭包环境。调用点、表项入口和按需生成的适配器共用该签名。此约定只用于接口方法槽，普通接口引用及默认体的 `self` 仍按双槽表示。[发射器](emit.md#有效表查找)在进出方法槽时转换接收者。

```cpp
namespace ink::hir
{
    enum class LoweredParamRole : std::uint8_t
    {
        SretPointer,
        ClosureEnvPtr,
        DirectScalarOrPtr,
        InRegPadding,                // 仅占物理形参位置，无语义形参
        IndirectByValPtr,            // SysV AMD64 / x86-32 栈传聚合，附带 LLVM byval(T)
        IndirectCallerCopyPtr,       // 调用方拷贝聚合，传裸 ptr 不带 byval
        IndirectOwnedParamPtr,       // 被调方直接绑定调用方提供的拥有槽
        DirectAggregate,
        DirectInRegHvaAggregate,
        ExpandedStackAggregate,
    };

    enum class LoweredReturnRole : std::uint8_t
    {
        Void,
        DirectScalarOrPtr,
        DirectAggregate,
        IndirectSret,
    };

    struct LoweredReturnAttr
    {
            bool SignExt = false;
            bool ZeroExt = false;
    };

    struct PhysicalByteRange
    {
            std::uint64_t ObjectOffset = 0;
            std::uint64_t ComponentOffset = 0;
            std::uint64_t ByteCount = 0;
    };

    struct PhysicalType
    {
            enum class Kind : std::uint8_t
            {
                Void,
                Integer,
                Float,
                Pointer,
                Vector,
                Aggregate,
                Storage,
            };

            Kind Form = Kind::Void;
            std::uint32_t BitWidth = 0;
            TypeId StorageType;
            std::vector<PhysicalType> Elements;
            std::vector<PhysicalByteRange> ObjectBytes;
    };

    struct PhysicalParam
    {
            PhysicalType Type;
            LoweredParamRole Role = LoweredParamRole::DirectScalarOrPtr;
            TypeId StorageType; // 间接传递的对象
            std::uint64_t ExplicitAlign = 0;
            bool SignExt = false;
            bool ZeroExt = false;
            bool InReg = false;
    };

    struct PhysicalArgMapping
    {
            std::uint32_t FirstPhysicalArgIndex = 0;
            std::uint32_t PhysicalArgCount = 1;
    };

    struct PhysicalFuncAbi
    {
            AbiKind CallingConv = AbiKind::Ink;
            bool IsCVariadic = false;
            LoweredReturnRole ReturnRole = LoweredReturnRole::Void;
            PhysicalType ReturnType;
            LoweredReturnAttr ReturnAttrs;
            std::uint64_t Win32ParamStackBytes = 0;
            std::vector<PhysicalParam> Params;
            std::optional<PhysicalArgMapping> ReceiverMapping;
            std::vector<PhysicalArgMapping> ParamMappings;
    };

    struct PhysicalCallAbi
    {
            PhysicalFuncAbi Fixed;
            std::vector<PhysicalParam> VariadicParams;
            std::vector<PhysicalArgMapping> VariadicMappings;
    };

    class TargetAbiClassifier final
    {
        public:
            TargetAbiClassifier(const TypeTable& Types, const LayoutTable& Layouts);

            PhysicalFuncAbi classifyFunctionSignature(const SemFuncSig& Sig, bool HasClosureEnvParam) const;
            PhysicalFuncAbi classifyInterfaceSlotSignature(const SemFuncSig& StaticMethodSig) const;
            PhysicalCallAbi classifyCallSignature(const SemFuncSig& Sig, bool HasClosureEnvParam, std::span<const TypeId> PromotedVariadicTypes) const;

        private:
            struct ArgumentState;
            friend bool usesIndirectSretReturn(const target::TargetContext&, const TypeTable&, const LayoutTable&, const SemFuncSig&) noexcept;
            struct InkAggregateClassification;
            InkAggregateClassification classifyInkAggregate(TypeId Type, bool IsReturn) const;
            PhysicalFuncAbi classifyFixed(const SemFuncSig& Sig, bool HasClosureEnvParam, ArgumentState& State) const;

            const TypeTable& Types;
            const LayoutTable& Layouts;
    };
} // namespace ink::hir

namespace ink::codegen
{
    using hir::LoweredParamRole;
    using hir::LoweredReturnAttr;
    using hir::LoweredReturnRole;

    std::string formatAotLlvmGlobalName(std::string_view MangledName, bool IsExplicitFfiSymbol);

    struct LoweredParamAttr
    {
            LoweredParamRole Role = LoweredParamRole::DirectScalarOrPtr;
            llvm::Type* PointeeType = nullptr; // 供 sret(T) / byval(T) 属性使用
            std::uint64_t ExplicitAlign = 0;
            bool SignExt = false;
            bool ZeroExt = false;
            bool InReg = false;
    };

    // 将单个 Ink 语义参数（接收者或 Sig.Params[i]）映射到对应 LLVM 形参下标区间（包含聚合分量与强制类型封送）。
    struct LoweredArgMapping
    {
            std::uint32_t FirstLlvmArgIndex = 0;
            std::uint32_t LlvmArgCount = 1;
            LoweredParamRole Role = LoweredParamRole::DirectScalarOrPtr;
            std::vector<llvm::Type*> CoercedTypes; // DirectAggregate 时记录各分量的 LLVM 类型
            std::vector<std::vector<hir::PhysicalByteRange>> ComponentBytes; // 直接传递的 Ink 聚合按分量保存
    };

    struct LoweredFuncAbi
    {
            llvm::FunctionType* LlvmFuncType = nullptr;
            llvm::CallingConv::ID CallingConv = llvm::CallingConv::C;
            LoweredReturnRole ReturnRole = LoweredReturnRole::Void;
            LoweredReturnAttr ReturnAttrs;
            llvm::Type* ReturnCoercedType = nullptr; // ReturnRole == DirectAggregate 时记录 LLVM 返回类型
            std::vector<std::vector<hir::PhysicalByteRange>> ReturnComponentBytes;
            bool HasSretParam = false;
            bool HasClosureEnvParam = false;
            std::uint64_t Win32ParamStackBytes = 0;
            std::vector<LoweredParamAttr> ParamAttrs;
            std::optional<LoweredArgMapping> ReceiverMapping;
            std::vector<LoweredArgMapping> ParamMappings; // 与 SemFuncSig::Params 一一对应
    };

    struct LoweredCallAbi
    {
            LoweredFuncAbi Fixed;
            std::vector<LoweredArgMapping> VariadicMappings;
            std::vector<LoweredParamAttr> VariadicAttrs;
    };

    class AbiLowering final
    {
        public:
            AbiLowering(llvm::LLVMContext& LlvmCtx, const hir::TypeTable& Types, const hir::LayoutTable& Layouts);

            llvm::Type* lowerStorageType(hir::TypeId Type);
            LoweredFuncAbi lowerFunctionSignature(const hir::SemFuncSig& Sig, bool HasClosureEnvParam);
            LoweredFuncAbi lowerInterfaceSlotSignature(const hir::SemFuncSig& StaticMethodSig);
            LoweredCallAbi lowerCallSignature(const hir::SemFuncSig& Sig, bool HasClosureEnvParam, std::span<const hir::TypeId> PromotedVariadicTypes);

        private:
            hir::TargetAbiClassifier Classifier;

            llvm::LLVMContext& LlvmCtx;
            const target::TargetContext& Target;
            const hir::TypeTable& Types;
            const hir::LayoutTable& Layouts;
            std::unordered_map<std::uint32_t, llvm::Type*> CachedStorageTypes;
    };
} // namespace ink::codegen
```
