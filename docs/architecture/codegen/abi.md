# `ink::codegen` AOT 符号名封装与 ABI 降低

- **源码路径**：`src/include/ink/codegen/abi_lowering.h`、`src/lib/codegen/`
- **关联规范**：[`ffi-abi`](../../semantic/09-layout-and-ffi.md#ffi-abi)、[`ffi-c-variadic`](../../semantic/09-layout-and-ffi.md#ffi-c-variadic)、[`ffi-link-symbol`](../../semantic/09-layout-and-ffi.md#ffi-link-symbol)、[`ffi-type-key`](../../semantic/09-layout-and-ffi.md#ffi-type-key)、[`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)

---

### arch-codegen-abi

**AOT LLVM 符号封装与调用约定降低（`AbiLowering`）** `[DONE]`

> [!NOTE]
> 跨单元符号修饰器 `SymbolMangler` 与合成生命周期标签 `SynthLifecycleTag` 的**唯一事实来源（SSOT）**已归属 [`sema/types.md#arch-sema-mangler`](../sema/types.md#arch-sema-mangler) 与 [`hir/nodes.md#arch-hir-containers`](../hir/nodes.md#arch-hir-containers)，间接 `sret` 返回判定 [`hir::usesIndirectSretReturn`](../hir/types.md#arch-hir-types) 与 Win32 参数栈字节计算 [`hir::computeWin32ParamStackBytes`](../hir/types.md#arch-hir-types) 归属 `ink::hir`。本节仅规约 AOT 后端的 LLVM 字面量符号封装与调用约定/存储类型降低（InkVM 现状记录见 [`codegen/README.md`](README.md#arch-codegen)）。

1. **AOT LLVM `"\01"` 字面量前缀封装（`formatAotLlvmGlobalName`）**
   - 仅消费[发射计划](../sema/emission.md#arch-sema-emission)中的函数与全局变量，符号名直接取自 [`SymbolMangler`](../sema/types.md#arch-sema-mangler)。[不透明声明](../../semantic/09-layout-and-ffi.md#ffi-link-symbol)只提供类型身份。
   - 仅当 AOT 后端在 `llvm::Module` 中为显式 `#[linkImport]` / `#[linkExport]` 实体创建 `llvm::Function` 或 `llvm::GlobalVariable` 时，调用 `formatAotLlvmGlobalName(MangledName, /*IsExplicitFfiSymbol=*/true)` 前置 LLVM 字面量前缀 `"\01"`，禁止 LLVM `Mangler` 对 `TargetContext::decorateExternalSymbol` 已修饰好的外部符号二次叠加 `_` / `@N` 或篡改 Ink ABI 裸符号。
2. **调用约定、存储类型与参数封送（`AbiLowering`）**
   - `lowerFunctionSignature` 接受[具体物理签名](../hir/types.md#arch-hir-types)，按同一处定义的 `hir::usesIndirectSretReturn(Target, Types, Layouts, Sig)` 决定 `HasSretParam` 与 `ReturnRole`，发射定义时断言与 `HirFuncBody::UsesSretSlot` 一致。
     - 间接返回映射为 `LoweredReturnRole::IndirectSret`，返回链透传目标地址。自定义 `__copy__` 使用相同的返回分类，不附加隐藏的对象状态。
     - 凡按值形参的类型满足 `TypeFlags::IsNonMovable`（如 `take(Mutex())`），强制采用 `LoweredParamRole::IndirectNonMovableParamPtr`：调用方在自身槽位原地构造后向被调方传入指向该拥有槽的隐藏指针，全程零按位搬移。
     - **Ink ABI 可移动聚合形参封送**：Ink ABI（`AbiKind::Ink`）对可移动小聚合（尺寸 `<= 2 * Target.pointerByteWidth()` 且对齐不超过平台自然栈槽对齐，无 `IsNonMovable`）按目标整型/浮点寄存器对拆分为 `CoercedRegisterAggregate`，超过阈值或带高对齐的可移动聚合采用 `IndirectCallerCopyPtr`（传指向调用方副本的裸 `ptr`，由被调方负责拥有槽析构），返回值遵循 `hir::usesIndirectSretReturn` 阈值判定。
   - **隐藏首部形参确定槽序（消除槽 0 冲突）**：当函数同时需要 `sret` 返回槽与闭包环境指针时，槽位顺序固定为：**`SretPointer` 恒居槽 0（附带 LLVM `sret(T)` 属性），`ClosureEnvPtr` 紧随其后（存在 `sret` 时居槽 1，否则居槽 0）**。Ink ABI 普通函数、静态方法、局部函数、无捕获闭包及 `func_ptr` 恒满足 `HasClosureEnvParam = false`；仅匿名有捕获闭包直接入口与双槽 [`func`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi) 的 `invoker_fn` / `destroy_fn` 启用 `HasClosureEnvParam = true`。
   - **精确匹配 `LayoutTable` 的存储类型降低（`lowerStorageType`）**：绝不依赖 LLVM 默认结构体对齐猜算，保证任何类型的 LLVM 分配尺寸严格等于 `hir::TypeLayout::ByteSize`，且在所有 `alloca`、全局变量与读写指令上显式施加 `hir::TypeLayout::ByteAlign`（构建打包结构体 `<{ ... }>` 时，凡 `PadBytes == 0` 必须省略 `[0 x i8]` 零长填充项）：
     - 基础标量与单槽指针：`i8`/`u8`→`i8`、`i16`/`u16`→`i16`、`i32`/`u32`/`char`→`i32`、`i64`/`u64`→`i64`、`isize`/`usize`→目标指针宽度整型（`i32`/`i64`）、`f32`→`float`、`f64`→`double`、所有单槽指针（`*T`/`*const T`/`&T`/`&const T`/`func_ptr`/不透明指针）→LLVM 不透明 `ptr`；
     - `bool` 以 `i8` 存取，外部 C 系标量边界用 `i1`，转换时显式截断或零扩展。参数及返回的 LLVM 属性由下述目标分类器产生。
     - 空 `struct`（含 `#[align(16)] struct E {}`）、空 `tuple`、无捕获闭包、`array[T, 0]` 与 `union` 的普通存储视图均映射为精确字节数组 `[Layout.ByteSize x i8]`（并由所有分配/访存显式携带 `llvm::Align(Layout.ByteAlign)`，杜绝 16 字节对齐空结构体步幅退化为 1 或 `array[T, 0]` 对齐丢失）。全局定义使用[静态初始化类型规划](emit.md#arch-codegen-globals)承载重定位。
     - 含字段的 `struct` / `class`（含 `#[packed]` 与字段级 `#[align(N)]`）、非空 `tuple` 与有捕获匿名 `Closure` 统一降低为**带显式非零填充字段的打包 LLVM 结构体 `<{ ... }>`**（派生 `class` 以直接基类存储类型为首字段，仅当 `PadBytes > 0` 时插入 `[PadBytes x i8]`）；非空 `array[T, N]`（`N >= 1`）映射为 `[N x lowerStorageType(T)]`；
     - `enum`：仅当 `!Layout.EnumStorageType.valid()`（无 `#[tag]` 且无 `#[repr("C")]` 的空枚举）时映射为 `[1 x i8]`；只要存在 `EnumStorageType`（含带 `#[tag(Int)]` 或 `#[repr("C")]` 的空枚举，见 [`layout-enum-tag`](../../semantic/09-layout-and-ffi.md#layout-enum-tag)），一律映射为 `EnumStorageType` 对应整型；
     - 五种运行期反射句柄（`RuntimeTypeInfo`/`RuntimeFieldInfo`/`RuntimeMethodInfo`/`RuntimeVariantInfo`/`RuntimeTagInfo`）统一映射为单槽结构体 `{ ptr }`；`*Interface`/`&Interface`/`string`/`slice`/`mut_slice` 映射为双槽定长结构体；双槽 `func` 严格按 [`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi) `{ storage, vtable_ptr }` 字段序映射为 **`<{ [InlineStorageBytes x i8], [PadBytes x i8]?, ptr }>`**（内联存储 `storage` 居偏移 `0`，对齐取 `max(align(data_ptr), align(fn_ptr))`，`PadBytes == 0` 时省略填充字段，`vtable_ptr` 居末槽）。
   - **AOT 外部 ABI 分类器**。按 [`TargetContext`](../sema/session.md#arch-sema-target) 的 `os()`、`arch()`、`abiEnvironment()` 定位唯一分类器，再按 [`ffi-abi`](../../semantic/09-layout-and-ffi.md#ffi-abi) 选择约定和变参能力。下列四组目标为本轮优先落地的外部 C 系分类器；`RiscV32`（ILP32/ILP32D）与 `RiscV64`（LP64/LP64D）规划规则为 ≤ `2 * XLEN` 聚合按整型/双浮点寄存器对传递与返回（硬件浮点 ABI 对 ≤2 成员浮点聚合走 `fa0..fa7`）、超界聚合走 `IndirectCallerCopyPtr` 与 `IndirectSret`（`a0`），在其分类器实际实现前由[语义阶段的目标能力查询](../sema/session.md#arch-sema-target)拒绝相应外部 ABI，不回退到宿主或近似架构：
     - **Windows MSVC x86-64**：1/2/4/8 字节 2 的幂聚合按整型寄存器传递与返回；其余聚合形参采用 `LoweredParamRole::IndirectCallerCopyPtr`（传指向调用方拷贝的裸 `ptr`，**不**标注 SysV `byval(T)`）、返回值采用 `IndirectSret`；Win64 `vectorcall` 额外支持 HFA/HVA（最多 4 元素同类浮点/向量）经 `XMM0..5` 传参与 `XMM0..3` 返回——**在 LLVM 22.1.8 `SelectionDAGBuilder` 上必须使用 `LoweredParamRole::DirectInRegHvaAggregate` 保留未展平的 `llvm::StructType` 并标注 `inreg` 以正确触发 `x86_vectorcallcc` 两趟寄存器分配**（严禁展平为多个独立标量形参），并按 `hir::computeWin32ParamStackBytes` 生成 `@@N` 修饰；
     - **Linux GNU / musl 与 macOS Darwin 的 x86-64（SysV AMD64）**：≤16 字节且不含实际未对齐字段的聚合按 eightbyte 分类为 `INTEGER`/`SSE`/`NO_CLASS`/`MEMORY` 拆分至最多 2 个寄存器（`CoercedRegisterAggregate`，各目标寄存器 LLVM 类型写入 `LoweredArgMapping::CoercedTypes` / `LoweredFuncAbi::ReturnCoercedType`）；`MEMORY` 类聚合栈传 `IndirectByValPtr`（`byval(<{ ... }>)`，显式对齐夹紧为 `max(ByteAlign, 8)`）或间接返回 `IndirectSret`。当 `HasSretParam == true` 时，隐藏 `sret` 占用 `%rdi`，剩余 GP 寄存器配额由 6 扣减为 **5**；分类为寄存器传参但剩余配额（可用 GP / 8 XMM）不足时，回滚该参数对两类寄存器的占用，整个参数改用栈传；
     - **Linux GNU / musl、macOS Darwin 与 Windows MSVC 的 AArch64**：支持 HFA/HVA（最多 4 个同类浮点元素）与 ≤16 字节复合类型寄存器传递/返回，超界形参采用 `IndirectCallerCopyPtr`，间接返回使用 `sret`（`x8`）；按目标环境区分 Linux ELF AAPCS64、Darwin ARM64（小于 32 位栈参数紧凑对齐与变参全栈传递）及 Windows ARM64（固定非变参 C POD 遵循标准 AAPCS64，实际 C ABI 差异为 **C 变参尾部禁用 HFA 浮点寄存器传递**，变参聚合改走通用寄存器或栈槽）；
     - **Windows MSVC 与 Linux GNU / musl 的 x86-32**：Win32 `fastcall` 为前 2 个符合条件的标量/指针形参标注 `InReg = true`（`ECX`/`EDX`）；Win32 `vectorcall` 同步支持前 2 个符合条件的整型/指针形参走 `ECX`/`EDX`（`InReg = true`）以及两趟分配经 `XMM0..5` 传递 HFA/HVA（同样使用 `DirectInRegHvaAggregate` + `inreg`）；Win32 MSVC 对 1/2/4/8 字节 POD 聚合通过 `EAX`/`EDX:EAX` 寄存器返回（而 Linux i386 SysV 对全部聚合使用隐藏 `sret`）；x86-32 `byval(<{ ... }>)` 显式对齐夹紧为 `max(ByteAlign, 4)`；Win32 MSVC 非变参对对齐 `> 4` 字节的过对齐聚合须按目标规则拒绝或走显式对齐间接传递（对应语义校验 [`INK-S0465`](../sema/diagnostics.md#类型布局与-ffi-ink-s0400)）。
   - **扩展属性（`SignExt` / `ZeroExt` 目标矩阵）**。按约定分别生成固定参数 `ParamAttrs`、返回值 `ReturnAttrs` 和变参尾部的物理参数属性。`SignExt` 和 `ZeroExt` 互斥，允许两者都不设置。声明与定义使用同一结果，调用指令同步应用返回和每一物理参数的属性：
     - **SysV AMD64 / Linux x86-32 / Win32 x86-32**：窄有符号整型（`i8`/`i16` 及有符号窄枚举）标 `SignExt`，窄无符号整型（`u8`/`u16` 及无符号窄枚举）与 `bool`（`i1`）标 `ZeroExt`；
     - **Win64 MSVC x86-64**：形参与返回值均不设 `SignExt`/`ZeroExt`（调用方按值宽度传递，`bool` `i1` 零扩展至 `i8` 语义由 IR 截断/扩展保证）；
     - **Linux ELF AAPCS64 / Windows ARM64**：默认均不设 `SignExt`/`ZeroExt`（按 AAPCS64 规则高位未定义，被调方自行截断）；
     - **macOS Darwin ARM64**：`bool`（`i1`）与窄无符号整型（`u8`/`u16`）形参与返回值标 `ZeroExt`，窄有符号整型（`i8`/`i16`）标 `SignExt`（以 `_Bool test(_Bool)` 验证三环境：仅 Darwin 带 `zeroext`，Linux 与 Windows 不带）。
   - **调用点封送**。`lowerCallSignature` 与 `lowerFunctionSignature` 共用 `classifyFixed`。前者保留固定部分分类结束时的 `ArgumentState`（含隐藏形参、寄存器占用、参数序号和栈位置），按 [`VariadicEvalIndices`](../hir/nodes.md#arch-hir-exprs) 对应的已[提升](../../semantic/09-layout-and-ffi.md#ffi-c-variadic)类型依次延续同一目标的变参分类。每项生成一条 `VariadicMappings`，按实际 LLVM 参数数追加 `VariadicAttrs`。`FirstLlvmArgIndex` 从整个调用的第零项计，调用方拷贝由 `IndirectCallerCopyPtr` 指定，`byval` 等由对应属性给出。直接与间接调用同路，零尾项返回空列表。物理尾参不进入 `LlvmFuncType` 的固定参数。例如 Win64 的 24 字节结构体以指向调用方副本的指针传递；Windows ARM64 变参中的 HFA 改走通用寄存器/栈槽；Darwin ARM64 变参全部落栈。

```cpp
namespace ink::codegen
{
    // 仅对 AOT 显式 #[linkImport] / #[linkExport] 符号前置 LLVM '\x01' 字面量前缀；内部符号原样返回。
    std::string formatAotLlvmGlobalName(std::string_view MangledName, bool IsExplicitFfiSymbol);

    enum class LoweredParamRole : std::uint8_t
    {
        SretPointer,
        ClosureEnvPtr,
        DirectScalarOrPtr,
        IndirectByValPtr,            // SysV AMD64 / x86-32 栈传聚合，附带 LLVM byval(T)
        IndirectCallerCopyPtr,       // Win64 / AAPCS64 调用方拷贝聚合，传裸 ptr 不带 byval
        IndirectNonMovableParamPtr,  // 按值 IsNonMovable 形参，调用方原地构造后传隐藏指针
        CoercedRegisterAggregate,
        DirectInRegHvaAggregate,     // x86_vectorcallcc HFA/HVA 聚合：保留未展平 llvm::StructType 并附带 inreg 以触发 LLVM 两趟寄存器分配
    };

    enum class LoweredReturnRole : std::uint8_t
    {
        Void,
        DirectScalarOrPtr,
        CoercedRegisterAggregate,
        IndirectSret,
    };

    struct LoweredReturnAttr
    {
            bool SignExt = false;
            bool ZeroExt = false;
    };

    struct LoweredParamAttr
    {
            LoweredParamRole Role = LoweredParamRole::DirectScalarOrPtr;
            llvm::Type* PointeeType = nullptr; // 供 sret(T) / byval(T) 属性使用
            std::uint64_t ExplicitAlign = 0;
            bool SignExt = false;
            bool ZeroExt = false;
            bool InReg = false;
    };

    // 将单个 Ink 语义参数（接收者或 Sig.Params[i]）映射到对应 LLVM 形参下标区间（支持寄存器对/HFA 拆分与强制类型封送）。
    struct LoweredArgMapping
    {
            std::uint32_t FirstLlvmArgIndex = 0;
            std::uint32_t LlvmArgCount = 1;
            LoweredParamRole Role = LoweredParamRole::DirectScalarOrPtr;
            std::vector<llvm::Type*> CoercedTypes; // CoercedRegisterAggregate 时记录每个 LLVM 寄存器形参的目标类型
    };

    struct LoweredFuncAbi
    {
            llvm::FunctionType* LlvmFuncType = nullptr;
            llvm::CallingConv::ID CallingConv = llvm::CallingConv::C;
            LoweredReturnRole ReturnRole = LoweredReturnRole::Void;
            LoweredReturnAttr ReturnAttrs;
            llvm::Type* ReturnCoercedType = nullptr; // ReturnRole == CoercedRegisterAggregate 时记录返回寄存器打包类型
            bool HasSretParam = false;
            bool HasClosureEnvParam = false;
            std::uint32_t Win32ParamStackBytes = 0;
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
            LoweredCallAbi lowerCallSignature(const hir::SemFuncSig& Sig, bool HasClosureEnvParam, std::span<const hir::TypeId> PromotedVariadicTypes);

        private:
            struct ArgumentState;
            LoweredFuncAbi classifyFixed(const hir::SemFuncSig& Sig, bool HasClosureEnvParam, ArgumentState& State);

            llvm::LLVMContext& LlvmCtx;
            const target::TargetContext& Target;
            const hir::TypeTable& Types;
            const hir::LayoutTable& Layouts;
            std::unordered_map<std::uint32_t, llvm::Type*> CachedStorageTypes;
    };
} // namespace ink::codegen
```
