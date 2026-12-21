# `ink::codegen` LLVM IR 代码生成与包编译驱动

- **源码路径**：`src/include/ink/codegen/`、`src/lib/codegen/`
- **诊断域注册**：`core::DiagnosticDomain::CodeGen = 0x07`（`"INK-G"`），码表定义见 [`driver.md#arch-codegen-diagnostics`](driver.md#arch-codegen-diagnostics)（域号分配见 [`sema/diagnostics.md`](../sema/diagnostics.md#arch-sema-diagnostics)）

| 文档 | 内容与定位 |
| --- | --- |
| [`abi.md`](abi.md) | `AbiLowering` LLVM 调用约定、存储类型、参数封送与返回链降低（符号修饰器 [`SymbolMangler`](../sema/types.md#arch-sema-mangler) 归属 `ink::sema`） |
| [`emit.md`](emit.md) | `GlobalDataEmitter` 静态存储/虚表/接口表/反射元数据发射与 `FunctionEmitter` / `LexicalCleanupStack` 函数体降低 |
| [`driver.md`](driver.md) | `BackendEmitter`（AOT / InkVM）与 `PackageCompiler` 顶层包编译驱动 |

---

### arch-codegen

**从单层 HIR 到 LLVM IR 与 AOT 后端** `[DONE]`

## AOT 与 InkVM 的能力边界

本目录优先设计 AOT 发射。以下三项分别判定，不能从前一项推断后一项已经可用。

| 操作 | 本轮边界 |
| --- | --- |
| 语义导入 | 由[元数据兼容性检查](../inkmeta/schema.md#arch-inkmeta-reuse)决定能否挂载、读取声明。导入成功不授予目标文件复用资格。 |
| 跨包 `comptime` | 由 [`ComptimeEvaluator`](../sema/comptime.md#arch-sema-comptime) 执行[已检查的 HIR](../inkmeta/schema.md#arch-inkmeta-bodies)，不需要 VM 字节码。 |
| AOT 与 InkVM 混合执行、动态装载与热替换 | 本轮延期实施。在满足 [`ffi-aot-vm-boundary`](../../semantic/09-layout-and-ffi.md#ffi-aot-vm-boundary) 前，驱动不接受依赖这些能力的组合。 |

现行 [`llvm_inkvm`](../../../src/include/ink/backend/llvm_inkvm/inkvm_target.h) 的 `DataLayout` 固定为 `e-m:e-p:64:64-i64:64-f64:64-n64-S64`。64 位小端仅是必要条件。[VM 指针及 Native 桩](../../VM-Calling-Convention.md#指针)还需要调用约定适配，包括原生回调入口。[解释器扩容](../../VM-Runtime.md#已确认的方向)可能搬迁镜像，加载失败也可能使外部保存的旧地址失效。后续需补齐稳定映射、跨层调用与清理桩、重定位前的版本及共享定义校验和热替换安全点。

**现行 `llvm_inkvm` / `vm` 后端暂缓补齐的 11 项能力缺口**：① 仅支持 `CallingConv::C`，遇变参、`f32`（VM 尚无 FP32 指令）、`i128`、多值/聚合形参与返回值直接 `report_fatal_error`；② `LowerFormalArguments` 与 `LowerCall` 仅支持单槽 `i64`/`f64`，尚不支持 `sret`、`byval` 与多槽聚合传递；③ `CLI.IsTailCall = false` 强制禁用尾调用（暂不支持 `musttail`）；④ 强制覆写 `DataLayout` 与 `TargetTriple` 且未在后端强制实施 `AllowFPOpFusion = Strict`；⑤ `F64tosi64rr` 浮点转整型在越界/NaN 处与 IEEE-754 饱和截断语义尚有差异；⑥ `LinkOnceODRLinkage` / `WeakODRLinkage` / `AvailableExternallyLinkage` 均映射为强 `External`，且 `ModuleLinker` 尚不支持 ODR 去重；⑦ `llvm.global_ctors` 与 `llvm.used` 被跳过（尚未对接三阶段启动序与 `#[init]` 钩子调度）；⑧ 常量重定位要求 8 字节对齐，尚不支持 `#[packed]` 全局内嵌指针；⑨ 栈帧对齐固定 `Align(8)`，尚不支持 `#[align(16/32/64)]` 局部槽；⑩ 尚未实现 `llvm.fptosi.sat.*` / `fptoui.sat.*` 降低以及 `llvm.trap`、原子指令与 `memcpy`/`memset`/`memcmp` 运行时对接；⑪ 尚未接入 `__ink_*` 最小运行时桩（含堆分配、字符串格式化、互斥锁与全局逆序析构注册）。

## 构建系统与前序模块前置接口约定

1. **根 `CMakeLists.txt` 可配置多目标 LLVM 升级（前置条件）**：
   - 当前根 [`CMakeLists.txt`](../../../CMakeLists.txt) 仅默认编译宿主单个 `LLVM_TARGETS_TO_BUILD` 目标。落地 `ink::codegen` 多架构交叉 AOT 编译时，需在根 `CMakeLists.txt` 提供可配置的 `INK_LLVM_TARGETS` 选项（默认 `Native`，完整交叉编译模式支持 `X86;AArch64;RISCV`），并确保 `ink_codegen` 链接所需 LLVM 组件：`LLVMCore`、`LLVMPasses`、`LLVMTarget`、`LLVMTargetParser`、`LLVMAnalysis`、`LLVMMC`、`LLVMCodeGen`、`LLVMObject` 及所启用目标后端（如 `LLVMX86CodeGen`、`LLVMAArch64CodeGen`、`LLVMRISCVCodeGen` 及其 `AsmPrinter`/`Desc`/`Info`）。
2. **前序头文件计划补齐接口**：
   - `ink::codegen` 依赖的下列接口属本架构文档规划的待落地扩展（尚未存在于现行 `src/`）：[`target::TargetContext`](../sema/session.md#arch-sema-target) 的 `abiEnvironment()`、`decorateExternalSymbol`、`cIntBitWidth()`、`pointerByteWidth()`、`functionPointerByteWidth()`、`maxAlignment()`；[`frontend::preprocessor`](../frontend/preprocessor.md#arch-frontend-preprocessor) 的 `PreprocessorEnvDigest`；以及 [`core::ConfigManager`](../sema/session.md#arch-sema-config) 的运行期上限改写接口。

`ink::codegen` 接收已完成流敏感校验的单层 [`ink::hir`](../hir/README.md#arch-hir) 以及 [`SemaDriver::compilePackage`](../sema/driver.md#arch-sema-driver) 产出的 `SemaCompileOutput`（含 `ReachabilityCollector` 与 `RuntimeReflectPlan`），跳过所有 [`IsComptimeOnly`](../../semantic/08-comptime-and-metaprog.md#ct-only-types) 实体，复用 [`sema::SymbolMangler`](../sema/types.md#arch-sema-mangler) 生成目标符号名，直接按 [`TargetContext::backend()`](../sema/session.md#arch-sema-target) 选定的执行后端生成目标专属的 `llvm::Module`，再发射物理机目标文件（`.o` / `.obj`）或 InkVM 机器模块（[`ink::vm::MachineModule`](../../../src/include/ink/backend/vm/module/machine_module.h)）。

## 为什么按选定后端生成 `llvm::Module`，而不共享同一份 `llvm::Module`

- **预处理与目标特性差异**：Layer 1 [`#if (target.backend == ...)`](../../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond) 在进入语法分析前已按目标后端裁剪分支；物理机专有调用约定（`stdcall`、`fastcall`、`vectorcall`）仅在对应 AOT 目标合法（见 [`ffi-abi`](../../semantic/09-layout-and-ffi.md#ffi-abi)）。
- **LLVM IR 签名绑定目标 ABI**：C ABI 聚合体拆分、寄存器封送（Win64、SysV AMD64、AAPCS64）、32 位与 64 位指针 `DataLayout` 在构造 `llvm::FunctionType` 时即已固化。
