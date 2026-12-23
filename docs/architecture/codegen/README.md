# `ink::codegen` LLVM IR 代码生成与包编译驱动

- **源码路径**：`src/include/ink/codegen/`、`src/lib/codegen/`
- **诊断域注册**：`core::DiagnosticDomain::CodeGen = 0x07`（`"INK-G"`），码表定义见 [`driver.md#arch-codegen-diagnostics`](driver.md#arch-codegen-diagnostics)（域号分配见 [`sema/diagnostics.md`](../sema/diagnostics.md#arch-sema-diagnostics)）

| 文档 | 内容与定位 |
| --- | --- |
| [`abi.md`](abi.md) | [Ink 聚合分类](abi.md#ink-聚合物理分类)、[协程调用与任务调度表](abi.md#arch-codegen-task-abi)、[生成器调度表](abi.md#arch-codegen-generator-abi)、`AbiLowering` LLVM 调用约定、存储类型、参数封送与返回链降低（符号修饰器 [`SymbolMangler`](../sema/types.md#arch-sema-mangler) 归属 `ink::sema`） |
| [`emit.md`](emit.md) | `GlobalDataEmitter` 静态存储/虚表/接口表/反射元数据发射与 `FunctionEmitter` / `LexicalCleanupStack` 函数体降低、[协程状态机](emit.md#arch-codegen-async) |
| [`driver.md`](driver.md) | `BackendEmitter` 的 AOT 目标文件发射与 `PackageCompiler` 的包编译流程 |

---

### arch-codegen

**从单层 HIR 到 LLVM IR 与 AOT 后端** `[DONE]`

## 跨包语义与代码复用

| 操作 | 判定依据 |
| --- | --- |
| 语义导入 | 由[元数据兼容性检查](../inkmeta/schema.md#arch-inkmeta-reuse)决定能否挂载、读取声明。导入成功不授予目标文件复用资格。 |
| 跨包 `comptime` | 由 [`ComptimeEvaluator`](../sema/comptime.md#arch-sema-comptime) 执行[已检查的 HIR](../inkmeta/schema.md#arch-inkmeta-bodies)。 |
| 配套产物 | 同包增量按[代码复验](../inkmeta/schema.md#arch-inkmeta-reuse)判定。程序链接另核对[机器特性](../inkmeta/schema.md#arch-inkmeta-machine-compat)。 |

## 构建系统与前序模块前置接口约定

1. **根 `CMakeLists.txt` 可配置多目标 LLVM 升级（前置条件）**：
   - 当前根 [`CMakeLists.txt`](../../../CMakeLists.txt) 仅默认编译宿主单个 `LLVM_TARGETS_TO_BUILD` 目标。落地 `ink::codegen` 多架构交叉 AOT 编译时，需在根 `CMakeLists.txt` 提供可配置的 `INK_LLVM_TARGETS` 选项（默认 `Native`，完整交叉编译模式支持 `X86;AArch64;RISCV`），并确保 `ink_codegen` 链接所需 LLVM 组件：`LLVMCore`、`LLVMPasses`、`LLVMTarget`、`LLVMTargetParser`、`LLVMAnalysis`、`LLVMMC`、`LLVMCodeGen`、`LLVMObject` 及所启用目标后端（如 `LLVMX86CodeGen`、`LLVMAArch64CodeGen`、`LLVMRISCVCodeGen` 及其 `AsmPrinter`/`Desc`/`Info`）。
2. **前序接口依赖**
   - 目标接口的现状、需扩展的调用约定与新增的环境、符号修饰及对齐查询见 [`TargetContext` 对照表](../sema/session.md#arch-sema-target)。[当前头文件](../../../src/include/ink/target/target_context.h)已提供整数和指针宽度查询。
   - 增量复用与资源预算分别依赖计划中的 [预处理环境摘要](../frontend/preprocessor.md#arch-frontend-preprocessor)与 [请求级资源上限](../sema/session.md#arch-sema-config)。

`ink::codegen` 接收已完成流敏感校验的单层 [`ink::hir`](../hir/README.md#arch-hir) 以及 [`SemaDriver::compilePackage`](../sema/driver.md#arch-sema-driver) 产出的 `SemaCompileOutput`（含 `ReachabilityCollector` 与 `RuntimeReflectPlan`），跳过所有 [`IsComptimeOnly`](../../semantic/08-comptime-and-metaprog.md#ct-only-types) 实体，复用 [`sema::SymbolMangler`](../sema/types.md#arch-sema-mangler) 生成目标符号名，按 [`TargetContext`](../sema/session.md#arch-sema-target) 生成目标专属的 `llvm::Module`，再发射目标文件（`.o` / `.obj`）。

## 按目标平台生成 `llvm::Module`

- Layer 1 [条件预处理](../../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond)在语法分析前按目标平台裁剪分支。`stdcall`、`fastcall`、`vectorcall` 的适用目标见 [`ffi-abi`](../../semantic/09-layout-and-ffi.md#ffi-abi)。
- 为模块设置目标 `DataLayout`，由 `AbiLowering` 将[目标 ABI 分类结果](abi.md#目标-abi-分类结果)映射为 LLVM 函数类型、调用约定和属性。
