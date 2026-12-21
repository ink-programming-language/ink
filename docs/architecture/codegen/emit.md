# `ink::codegen` 全局数据发射与结构化函数体降低

- **源码路径**：`src/include/ink/codegen/`（`global_data_emitter.h`、`function_emitter.h`、`lexical_cleanup_stack.h`）、`src/lib/codegen/`
- **关联规范**：[`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)、[`layout-type-desc`](../../semantic/09-layout-and-ffi.md#layout-type-desc)、[`layout-packed`](../../semantic/09-layout-and-ffi.md#layout-packed)、[`drop-raii-aggregate`](../../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate)、[`place-const-value`](../../semantic/03-memory-and-ownership.md#place-const-value)、[`reflect-runtime`](../../semantic/10-reflection.md#reflect-runtime)

---

### arch-codegen-globals

**静态存储、虚表、反射元数据与 `linkonce_odr` 发射（`GlobalDataEmitter`）** `[DONE]`

`GlobalDataEmitter` 消费 [`SemaSession::constValPool`](../sema/session.md#arch-sema-session)、[`RuntimeReflectPlan`](../sema/reflect.md#arch-sema-reflect-runtime) 与 [`sema::SymbolMangler`](../sema/types.md#arch-sema-mangler)（显式 FFI 符号再经 [`formatAotLlvmGlobalName`](abi.md#arch-codegen-abi) 封装 `"\01"`）。在封口后的发射列表上分两遍处理相互引用的全局变量、静态字符串、虚表、接口表、`TypeDesc` 与反射元数据。

1. **先定初始化类型，再建符号壳**。`planInitializerType` 沿[物化常量](../sema/comptime.md#arch-sema-materialize)递归规划 LLVM 类型，只看符号引用的存储类型，不追入被引用的定义。普通节点采用 [`lowerStorageType`](abi.md#arch-codegen-abi)。含重定位的 `union` 使用活跃字段的初始化类型与显式尾部字节组成打包结构体，指针叶保留为 `ptr`。嵌套聚合递归替换相应成员，数组各项活跃字段不同时按固定步幅展开为打包结构体。逐层核对分配尺寸、字段偏移与 `LayoutTable` 一致，按目标对齐及显式对齐设置全局符号。运行期读写继续用普通存储视图。
2. **回填初始化器**。`finalizePendingGlobalInitializers` 遍历已建壳的定义，调用 `lowerMaterializedConst` 按对应初始化类型填充内容。用 LLVM 指针常量及带偏移的 `ConstantExpr::getGetElementPtr` 表达重定位，联合体未占用字节显式写零，不拆分符号地址为整数字节。浮点位模式沿用[物化结果](../../semantic/08-comptime-and-metaprog.md#ct-materialize)。例如 16 字节联合体的首字段为 64 位目标上的指针并处于活跃状态时，可发射 `<{ ptr @g, [8 x i8] zeroinitializer }>`。

**符号壳的链接与 DSO 可见性属性**。`LocalInternal`、`ExternalStrong`、`ExternalDecl`、`AvailableExternally` 依次对应 `InternalLinkage`、`ExternalLinkage` 定义、`ExternalLinkage` 声明和 `AvailableExternallyLinkage`。`LinkOnceOdr` 使用 `LinkOnceODRLinkage`，ELF 附规范组名的 COMDAT，COFF 组名取全局符号自身修饰名，Mach-O 不附 COMDAT。在 ELF / Mach-O 共享库（DSO）下，被提升为 `ExternalStrong` 的包内私有辅助符号、模块 `#[init]` 钩子与模块动态全局初始化入口均设置 `GlobalValue::HiddenVisibility`（防动态符号抢占与导出表污染），仅 `#[linkExport]` 与对外公开符号保持 `DefaultVisibility`；Windows COFF 跨 DLL 导入导出边界按目标选项设置 `DLLImportStorageClass` / `DLLExportStorageClass`。允许链接器合并前须通过[程序级校验](driver.md#arch-codegen-driver)。

[外部导入](../sema/emission.md#arch-sema-emission)按最终符号名共享地址，但每个来源模块的完整签名独立保留给[链接核对](../inkmeta/schema.md#arch-inkmeta-link)。同包模块声明不一致时，同一 LLVM 模块只为该名字预建一个外部地址，访问点按各自声明对不透明 `ptr` 发射带显式类型的调用或访存。禁止让 LLVM 自动追加 `.1` 改名、用首条声明覆盖后续签名，或将跨模块冲突报为内部错误。

| 发射对象 | LLVM 段与链接策略 | 关键约束 |
| --- | --- | --- |
| 静态初始化纯只读全局变量 / `static const`（`InitKind == StaticMaterialized`） | `isConstant = true`（`.rodata`） | 仅当满足静态初始化且类型无 [`#[mutable]`](../../semantic/03-memory-and-ownership.md#place-const-value) 字段时启用 `constant`；单态化泛型静态常量使用 `LinkOnceODRLinkage`；凡 `HirGlobalVar::ExplicitAlign != 0` 显式调用 `GlobalVariable::setAlignment` |
| 静态初始化含 `#[mutable]` 的 `const` 及 `var` / `static var` | `isConstant = false`（`.data` / `.bss`） | 禁止标为 LLVM `constant`，防止优化器折叠内部可变字段；单态化泛型静态字段使用 `LinkOnceODRLinkage`，保证跨包同址；同样施加 `ExplicitAlign` |
| 运行期动态初始化全局变量 / 静态字段（`InitKind == DynamicRuntime`） | `isConstant = false`（`.data` / `.bss`，零初始化 `zeroinitializer`） | 即使声明为 `const` 亦**不得**设 `isConstant = true`（启动第 2 阶段需向该槽写入初始化结果，完成后按语言规则逻辑只读）；单态化泛型动态静态字段（`NeedsInitGuard == true`）使用 `LinkOnceODRLinkage` 并配套发射同链接属性的 1 字节 `i8` 守卫全局（[`mangleStaticFieldInitGuard`](../sema/types.md#arch-sema-mangler)，初值 `0`），确保跨 TU 至多构造并登记退出析构一次；同样施加 `ExplicitAlign` |
| 静态字符串字面量与物化串 | 具名 `PrivateLinkage`，`isConstant = true`，末尾含 `\0` 哨兵字节 | 对应 [`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)，物化 `{ptr, tagged_len}` 时置 `tagged_len` 最高位为 `1`，零长串指向非空末尾哨兵字节；固定使用具名 `PrivateLinkage`（本仓库 LLVM 无 `LinkerPrivate`） |
| `TypeDesc`、`InterfaceIndex`、虚表、接口表、`func` 分派表、反射元数据 | `isConstant = true`，链接属性取自[类型发射计划](../sema/emission.md#arch-sema-emission) | 依据 [`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi) 与 [`layout-type-desc`](../../semantic/09-layout-and-ffi.md#layout-type-desc) 写入表头、键、父表与方法槽。类虚方法入口取自 [`VTableLayout::MethodSlots`](../hir/types.md#arch-hir-types)。类接口方法槽填入 `ClassInterfaceForwardThunk`，使用时按[有效表查找](#arch-codegen-functions)分派 |
| 模块 `#[init]` 钩子与模块动态全局初始化聚合入口 | 包内全部 `#[init]` 钩子与各模块 `mangleModuleDynamicGlobalInit(M)` 聚合入口以 `sema::SymbolMangler` 产出的唯一修饰名发射为 `ExternalLinkage` + `HiddenVisibility` 强符号（不设 `linkonce_odr`） | 同步将 `StartupInitHook` 与 `ModuleDynamicGlobalInit`（纯修饰名，不含 `\01`）及模块导入边写入 `.inkmeta`；AOT 最终链接阶段由 [`AotProgramInitSynthesizer`](driver.md#arch-codegen-driver) 按三阶段启动序合成 `__ink_run_all_init_hooks()` |

```cpp
namespace ink::codegen
{
    class GlobalDataEmitter final
    {
        public:
            GlobalDataEmitter(llvm::Module& LlvmMod, sema::SemaSession& Session, const sema::RuntimeReflectPlan& ReflectPlan, const sema::SymbolMangler& Mangler, AbiLowering& Abi);

            llvm::GlobalVariable* getOrDeclareGlobalVar(const hir::HirGlobalVar& Global, sema::MachineLinkageKind Linkage);
            llvm::GlobalVariable* getOrDeclareStaticFieldInitGuard(const hir::HirGlobalVar& Global);
            llvm::GlobalVariable* getOrEmitClassVTable(hir::TypeId ClassType, sema::MachineLinkageKind Linkage);
            llvm::GlobalVariable* getOrEmitInterfaceTable(hir::TypeId ImplType, hir::TypeId InterfaceType, sema::MachineLinkageKind Linkage);
            llvm::GlobalVariable* getOrEmitInterfaceIndex(hir::TypeId ImplType, sema::MachineLinkageKind Linkage);
            llvm::GlobalVariable* getOrEmitTypeDescriptor(hir::TypeId ConcreteType, sema::MachineLinkageKind Linkage);
            llvm::GlobalVariable* getOrEmitReflectionMetadata(hir::TypeId ConcreteType, sema::MachineLinkageKind Linkage);
            llvm::GlobalVariable* getOrEmitFuncDispatchTable(sema::FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType, const hir::SemFuncSig& Sig, sema::MachineLinkageKind Linkage);
            llvm::GlobalVariable* getOrEmitStaticStringLiteral(std::string_view Utf8Bytes);

            llvm::Type* planInitializerType(hir::ConstValId ValueId, hir::TypeId TargetType);
            llvm::Constant* lowerMaterializedConst(hir::ConstValId ValueId, hir::TypeId TargetType, llvm::Type* InitializerType);
            void finalizePendingGlobalInitializers();

        private:
            // 仅对 ELF/COFF 的 LinkOnceOdr 符号附加 COMDAT（COFF 组名必须等于符号自身名）；Mach-O 严禁附加 COMDAT。
            void attachComdatIfSupported(llvm::GlobalObject* Obj, sema::MachineLinkageKind Linkage, std::string_view ComdatGroupKey);

            llvm::Module& LlvmMod;
            sema::SemaSession& Session;
            const sema::RuntimeReflectPlan& ReflectPlan;
            const sema::SymbolMangler& Mangler;
            AbiLowering& Abi;
            // EmittedGlobals 仅用于 O(1) 符号去重查找，实际发射顺序严格遵循有序规划列表。
            std::unordered_map<std::string, llvm::GlobalVariable*> EmittedGlobals;
    };
} // namespace ink::codegen
```

---

### arch-codegen-functions

**无异常结构化函数降低、词法清理栈与运行期反射降低（`FunctionEmitter` 与 `LexicalCleanupStack`）** `[DONE]`

所有自有目标与生成代码均**不生成任何 C++ 异常展开指令**（无 `invoke`、`landingpad`、`cleanuppad` 或 `_Unwind_Resume`），并强制遵守以下 AOT LLVM 优化护栏：
- 按 `HirFuncBody::InlineHint`（[`hir::InlineHintKind`](../hir/nodes.md#arch-hir-containers)）、`HirFuncBody::IsCold` 与 `HirFuncBody::IsNoReturn` 为 `llvm::Function` 映射 `AlwaysInline`/`InlineHint`/`NoInline`、`Cold` 与 `NoReturn`；
- **严禁发射 `mustprogress` 属性**（保证无副作用无限循环不被 LLVM 优化器删除，见 [`flow-for-classic`](../../semantic/05-expressions-and-flow.md#flow-for-classic)）；
- **严禁对 Ink 函数标注 `unnamed_addr`**（保证跨编译单元函数指针判等同一性，见 [`ffi-shared-definition`](../../semantic/09-layout-and-ffi.md#ffi-shared-definition)）；
- 浮点运算在 IR 与 `llvm::TargetOptions` 双侧禁用 FMA 收缩：IR 侧保证全部浮点指令维持 `FastMathFlags::AllowContract == false` 且绝不发射 `llvm.fmuladd.*`，后端 `llvm::TargetOptions` 侧固定 `AllowFPOpFusion = llvm::FPOpFusion::Strict`（见 [`arith-float`](../../semantic/02-types-and-conversions.md#arith-float)）。

## 有效表查找

`FunctionEmitter` 以同一套 IR 构造逻辑实现[接口视图的有效表](../../semantic/06-oop-and-interfaces.md#iface-polymorphism)。先保存一次源操作数。可空指针在下述转换分支判空后才进入查找，不能用会提前执行加载的 `select`。

1. 具体非类对象按静态实现类型取得 `StaticITable(Impl, I)`。已有接口视图先读 `itable_ptr->type_desc_ptr->type_kind`，非类视图直接用静态表，父接口上转沿父表槽，跨接口查表使用表头的 `iface_table_ptr`。这些路径不从 `data_ptr` 加载虚表指针。
2. 直接的类对象或实现种类为 `Class` 的视图，每次分派、反射、测试、转换、析构与释放均从对象首槽取 `live_vptr`。需要接口表时在 `live_vptr->iface_table_ptr` 的有序索引中二分查找，以 `(hash64, 完整键字节)` 确认身份。[虚表回退](../hir/nodes.md#arch-hir-stmts)后不得重用原来的派生类表。
3. `ClassInterfaceForwardThunk` 在 `live_vptr == &StaticVTable(ClassType)` 时直调本类已选实现，避免默认体重新进入同一桩。否则按 `ClassVirtualSlotIndex` 取活虚槽或从当前有效表取方法槽。仅当 LLVM 签名完全一致且满足尾调用约束时用 `musttail`，协变返回等情形改用普通调用和返回。

## 核心降低规则

1. **入口栈帧分配、间接槽直绑与循环重入重置**：在 `entry` 基本块遍历 `HirFuncBody::LocalSlots`：
   - **`LocalSlotKind::SretTarget` 与 `LoweredParamRole::IndirectNonMovableParamPtr` 对应形参槽直接将传入的 `llvm::Argument*` 写入 `CurrentSlotAllocas[Slot]`**（绝不新建本地 `alloca` 拷贝，严格保持零移动地址同一性）；
   - 其余局部与值形参槽按 `LayoutTable` 给出的对齐建立 `alloca`。为 `DropFlagCount` 个标志与每个 `defer` 激活位生成 `alloca i1`，按[帧入口与帧内更新](../sema/flow.md#arch-sema-move-drop)发射初始写入。拥有形参绑定完成时写入其已分配标志，包括直接绑定到调用方地址的拥有槽。
   - 进入**每一个** `HirBlockStmt` 时，均先执行 `FlowAnalyzer` 前插的 `HirSetDropFlagStmt(Flag, false)` 并调用 `Cleanups.resetScopeDeferFlags(Block->Scope, Builder)` 重置归属该块的 `defer` 激活标记（不限于 `IsLoopBodyScope == true`，杜绝循环内嵌套块泄漏上轮激活位）；并在执行每条带条件语句临时的语句前同步清零该语句对应的 `ConditionFlag` 槽。
2. **结构化词法清理、5 步 `return`、`void` 自然落出与 `RollbackClassVptr`**：
   - 所有求值表达式的语句均在语句末尾按逆序清理各自的 `StmtTemporaries`（支持短路 `ConditionFlag` 检查清零与临时宿主多路径 `PartialMoveExclusions`）。
   - `HirReturnStmt` 按 [`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order) 和 [`TransferKind`](../hir/nodes.md#arch-hir-stmts) 写入返回寄存器或 `sret` 槽，发射语句临时清理与作用域退出链，最后执行 `ret`。
   - `void` 自然落出与显式返回共用包含 `ParamCleanupScope` 的退出链，随后发射 `ret void`。
   - `emitCleanupChain(Emitter, IrBuilder, FromScope, StopBeforeScope)` 沿父链到 `StopBeforeScope` 前停止，块退出、`break` 和 `continue` 均使用 [HIR 的动作顺序及稳定编号](../hir/nodes.md#arch-hir-stmts)内联清理，`Inactive` 不生成指令。
   - `DropSlotUnconditional` 直接析构。`DropSlotIfFlagged` 仅在标志为真时清零并析构。`DropSlotWithPartialExclusion` 跳过 `PartialMoveExclusions`。`DeferStmtBlock` 按原编号取激活位，已激活时清零并内联 `DeferBody`。
   - `HirStmtKind::RollbackClassVptr` 是[独立语句](../hir/nodes.md#arch-hir-stmts)，在原语句位置生成首槽写入，不注册到 `LexicalCleanupStack`。
3. **两阶段构造、`union` 构造/赋值与 `#[packed]` 未对齐访存**：
   - `HirHeapNewExpr` 与 `HirPlacementNewExpr` 按 [`mem-new-delete`](../../semantic/03-memory-and-ownership.md#mem-new-delete) 在实参求值前取得目标槽。`HirConstructExpr::IsRepeat` 由 `emitRepeatArray` 消费[重复序列节点](../hir/nodes.md#arch-hir-exprs)：当 `N == 1` 时直接就地构造目标元素；当 `N >= 2` 时，**严格只求值一次元素来源 `v` 到单一来源地址**（已有左值地址或单次求值临时槽），随后循环 `0 .. N - 1` 从该**同一来源地址**执行 `N` 次拷贝构造写入各数组槽（绝不每轮重求值 `v`，也不在第 0 项移空 `v`），循环结束后再清理临时来源槽；其他构造进入 `emitConstructPlan`。完成主体后按[构造计划](../sema/flow.md#arch-sema-construction)独立消费 `InstallTargetVptr` 和 `InitHooksToRun`，先发射要求的虚表写入，再依次调用计划内的钩子。
   - 构造 `ActiveUnionField` 先 `llvm.memset` 0 清零整个 `union` 槽再写入活跃字段；`AssignmentMode::UnionFieldInit` 仅覆写活跃字段区间 `[0, size(active_field))`（保留其后的联合体尾部既有字节不额外覆盖），写入含内部填充字节的聚合字段时对内部填充字节发射 LLVM `freeze`（满足 [`mem-union-plain`](../../semantic/03-memory-and-ownership.md#mem-union-plain) 防 `poison` 传播）；整值 `union` 拷贝降级为全尺寸 `llvm.memcpy`。
   - 凡 `HirExpr::isUnalignedPacked() == true` 的标量或可移动值读取、首次写入与内置算术复合赋值，`LoadInst` / `StoreInst` / `llvm.memcpy` 对齐参数强制设为 `llvm::Align(1)`。
4. **结构化语句、表达式、转换、内建原语与赋值全集降低契约**：
   - **控制流与块表达式**：`HirBlockStmt::BreakTargetId != 0` 绑定独立块出口基本块承接块体 `comptime for` 的 `break`/`continue`；`HirSwitchStmt` 对整型/`char`/`bool`/`enum` 生成 LLVM `switch` + 闭区间分支链，对 `IsStringSwitch == true` 生成长度+`memcmp` 分派链；`HirShortCircuitLogicalExpr` 按短路分支求值（右侧条件临时的 `ConditionFlag` 置位已由 `TypeChecker` 降级为右侧 `HirStmtExpr` 中的 `HirSetDropFlagStmt`，`FunctionEmitter` 顺序发射即可兼容任意嵌套短路）；[`HirConditionalExpr`](../hir/nodes.md#arch-hir-exprs) 按条件跳转，地点形式在合流块用 `phi` 选取地址（接口视图同时合并表指针），按该节点的对齐标记访存。值形式合并寄存器值或直接向同一目的槽构造。可写地点作为赋值目标时，在右侧求值前保存选中的地址，不重放条件或下标；`HirStmtExpr` 按序执行 `Block` → 求值 `ResultExpr` 写结果 → 再清理 `Block` 作用域。
   - **调用与分派全集**。`HirCallExpr` 按 [HIR 求值表](../hir/nodes.md#arch-hir-exprs)只执行一次各实参。已提升的尾参类型按 `VariadicEvalIndices` 传给 [`AbiLowering::lowerCallSignature`](abi.md#arch-codegen-abi)。从已绑定的值或槽取固定项与尾项，依据 `Fixed`、`VariadicMappings` 和 `VariadicAttrs` 封送并设置调用指令属性。按 `HirCallDispatchKind` 选定被调入口：① `DirectStatic` 直调目标函数；② `ClassVirtualSlot` / `InterfaceVirtualSlot` 经本节有效表查找取活虚槽或接口方法槽；③ `IndirectTwoSlotFunc` 从双槽 `func` 取 `storage` 地址（作为 `HasClosureEnvParam = true` 隐藏环境形参）与 `vtable_ptr->invoker_fn` 间接调用；④ `IndirectSingleSlotFuncPtr` 先判函数指针为 `nullptr` 时调用 `__ink_trap(NullFuncCall)`，非空时直调单槽函数指针（`HasClosureEnvParam = false`）；⑤ `CompilerIntrinsic` 走对应内建原语降低。
   - **所有权与地址**。`HirMoveSlotExpr` 整槽移出按[流分析计划](../sema/flow.md#arch-sema-move-drop)更新标志。部分移出保留宿主标志，使用 [`PartialMoveStep`](../hir/nodes.md#arch-hir-containers) 逐层访问。常量数组下标按 `uint64_t` 保存，动态下标从已求值槽读取。均以保留目标 `usize` 全部有效位的无符号值检查边界，成功后才生成 GEP。清理排除复用同一下标。`HirBindRefExpr` 取地点地址。`HirPtrTakeExpr` 按位读出且不改 `DropFlag`；`HirExplicitDeinitExpr` 就地调析构且不改 `DropFlag`（对具体非类类型静态调 `drop_in_place`；对多态 `class` 或 `*Interface`/`&Interface` 视图按本节有效表查找——`type_kind == TypeKind.Class` 取 `live_vptr->drop_in_place`，非类视图取 `itable_ptr->drop_in_place`——严禁对多态视图静态调用基类析构器）；`HirMakeClosureExpr` 按捕获顺序就地构造匿名闭包槽（优先使用 `DestinationSlot` / `DestinationPlaceExpr`）；`HirArrayOrSliceIndexExpr` 执行无符号越界检查（在 `HirAssignStmt::DeferTopLevelIndexBoundsCheck == true` 时延后至 RHS 求值完毕后检查）；`HirSliceRangeExpr` 先检 `start <= end`（倒置或越界触发 `HirTrapKind::BoundsCheck` 陷阱）与无溢出闭区间上界（防止 `b == usize.MAX` 时 `b + 1` 回绕）。
   - **转换与陷阱全集**：
     - 数值与指针转换：`IntExtendOrTrunc`（按源符号性 `sext`/`zext`/`trunc`）、`IntToFloat`（`sitofp`/`uitofp`）、`FloatToIntSaturating`（目标精确宽度 `llvm.fptosi.sat.*` / `llvm.fptoui.sat.*`）、`FloatExtendOrTrunc`（`fpext`/`fptrunc`）、`BoolToInt`（`zext i1/i8`）、`CharToInt`（`zext`/`trunc`）、`U8ToChar`（`zext i8 to i32`）、`EnumToInt`（两步扩展/截断：先按 `EnumStorageType` 符号性升至 `EnumTagType`，再按 `EnumTagType` 符号性转至目标整型）、`BitCast`（同宽 `bitcast`）、`PtrBitCast`/`ExplicitConstCast`/`ImplicitAddConst`（LLVM 不透明 `ptr` 无操作或标量重解释）、`PtrToAddr`（`ptrtoint`）、`AddrToPtr`（`inttoptr`）、`ExtractPtrData`（取胖指针槽 0 `data_ptr`）。
     - `ClassPtrOrRefUpcast` 复用零偏移地址。`ClassValueSliceCopy` 调用基类拷贝构造。`MakeInterfaceFatPtr`、`ParentInterfaceUpcast` 和 [`DynamicCastPtr`](../../semantic/02-types-and-conversions.md#conv-dyncast) 对指针先检查数据地址，空分支返回目标指针的 [`zeroinitializer`](../../semantic/02-types-and-conversions.md#conv-nullptr)，包括接口指针的两个槽。非空时按本节有效表查找取得当前类型及目标接口表，成功转换保留数据地址，动态匹配失败返回规范空值。
     - [`is` / `!is`](../../semantic/05-expressions-and-flow.md#op-type-test-is) 保留[静态降级](../sema/check.md#arch-sema-conversions)中的求值、清理及指针非空比较。`DynamicTypeTestIs` 的空指针分支产出 `false`，非空路径和动态转型共用匹配代码，按 `TestedTargetType` 比较完整类型键、沿 `direct_base_desc` 查基类或查目标接口。取反作用于合流后的结果。
     - [函数值](../../semantic/04-calls-and-lifecycle.md#closure-fn-value)先以 `zeroinitializer` 建立存储。`FuncNameToFuncValue` 和无捕获的 `EraseClosureToFuncValue` 仅写分派表指针，表内 `destroy_fn` 为空。`FuncPtrToFuncValue` 检查空入口并在失败时调用 `__ink_trap(NullFuncPtrToFunc)`，成功时将入口写入 `storage`，使用空销毁槽的转发分派表。有捕获擦除按尺寸与对齐选内联或堆路径并安装相应销毁入口。`ClosureToFuncPtr` 直接取无捕获静态入口。
     - 陷阱：[`HirCheckCastExpr`](../../semantic/02-types-and-conversions.md#conv-checkcast) 同型指针检查非空，多态转型检查上述匹配结果，失败调 `__ink_trap(CheckCastFailed)`，`HirTrapExpr` 直接调用 `__ink_trap(static_cast<std::uint32_t>(TrapKind))`（编码单一事实来源见 [`hir/nodes.md`](../hir/nodes.md#arch-hir-exprs)）。
   - **算术、赋值模式全集、字符串与其余 `HirIntrinsicKind`**：
     - 整数加/减/乘严格采用二补码回绕语义（**严禁发射 LLVM `nsw` / `nuw` 标志**）；整数 `/` `%` 保护除零（`rhs == 0` 触发 `__ink_trap(DivideByZero)`）与有符号 `MIN / -1` 回绕；混合位宽移位先将右操作数按左操作数位宽掩码 `rhs & (W - 1)` 再裁剪/扩展；`HirUnaryArithExpr` 分别发射整数 `sub 0, x`（无 `nsw`）、浮点 `fneg`、按位取反 `xor x, -1` 与逻辑非 `xor b, 1`；浮点比较 `==`/`<`/`<=`/`>`/`>=` 发射有序比较 `fcmp oeq`/`olt`/`ole`/`ogt`/`oge`，`!=` 发射 `fcmp une`；
     - 按[赋值计划](../sema/flow.md#arch-sema-move-drop)发射 `FirstOrRebuildInit` 的就地初始化、`CustomCopyAssign` 的方法调用、`TrivialBitwiseStore` 的存储或拷贝及 `UnalignedPackedScalarOp` 的未对齐操作。`DropThenMoveReplace` 先暂存右值再销毁旧值并移入。两种条件模式在右侧求值后加载 `TargetDropFlag`。`ConditionalInitOrCopyAssign` 即使平凡析构也生成赋值与构造两个分支。`ConditionalDropThenMoveReplace` 仅在标志为真且需析构时清理旧值，随后移入。两者均按该计划更新标志。
     - **切片**。`ArrayToSliceView`、`HirSliceRangeExpr`、[`SliceFromRawParts` 与 `MutSliceFromRawParts`](../../semantic/02-types-and-conversions.md#type-builtin-compound) 在操作数求值、绑定及适用的范围检查后按结果长度分支。空分支用 `zeroinitializer` 构造[规范空切片](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)，不为尾片计算首元素地址。仅在非空分支组装 `{ptr, len}`，其中 `fromRawParts` 遇空指针调用 `__ink_trap(FromRawPartsNull)`。
     - **堆缓冲**。[`RawAlloc` / `RawFree`](../../semantic/03-memory-and-ownership.md#mem-new-delete) 和[`RawAllocArray` / `RawFreeArray`](../../std/memory.md#动态堆数组)分别承接原始缓冲和动态数组的存储操作。完成实参绑定后，零容量分配直接产生规范空切片，零长度释放直接返回，均不调用堆桥接或访问元素。两种非空分配先用目标宽度比较 `cap > isize.MAX / size(T)`，超限调用 `__ink_trap(OutOfMemory)`，否则才计算字节数并调用 `__ink_heap_alloc(bytes, align(T))`。两种非空释放用原始地址、请求字节数和对齐调用 `__ink_heap_free`。数组元素的构造和析构由 [`std.core` 的循环](../sema/session.md#arch-sema-core-items)执行，存储原语不重复处理。
     - 其余[内建原语](../hir/nodes.md#arch-hir-exprs)。`PtrAdd` 发射 `getelementptr inbounds T`、`PtrByteOffset` 发射 `getelementptr i8`、`PtrAlignUp` 发射无符号向上对齐掩码运算；`IndexUnchecked` 跳过越界检查直接 GEP；`CharFromU32` 校验 `v <= 0x10FFFF && !(v >= 0xD800 && v <= 0xDFFF)` 返回 `optional[char]`；`Swap` 执行无析构按位交换；`DefaultInitElement` / `CopyInitElement` 就地默认/拷贝构造目标指针槽；内置 `string` `+`、拷贝与堆串析构分别调用 `__ink_string_concat` / `__ink_string_copy` / `__ink_string_free`，`==`/`<`..`>=` 发射长度+`memcmp` UTF-8 字节比较；`FloatToString` 调用 `__ink_f32_to_string` / `__ink_f64_to_string`；`AtomicOp` 完整覆盖 [`HirAtomicOpKind`](../hir/nodes.md#arch-hir-exprs) 全部 10 项（`Load`、`Store`、`Exchange`、`CompareExchangeStrong`、`CompareExchangeWeak`、`FetchAdd`、`FetchSub`、`FetchAnd`、`FetchOr`、`FetchXor`，其中 `Atomic[bool]` 按 `i8` 发射 LLVM `load atomic`/`store atomic`/`cmpxchg`/`atomicrmw`，内存序属 `[OPEN]`）；`MutexOp` 降级为 `__ink_mutex_*` 运行时原语（`Mutex` 的目标平台内联存储尺寸与对齐由 `std.concurrency` 与 `src/lib/runtime/` 按目标 OS 静态匹配固定，如 Linux `pthread_mutex_t`、Windows `SRWLOCK` / `CRITICAL_SECTION`、macOS `os_unfair_lock` / `pthread_mutex_t`）。
5. **运行期反射五句柄布局与全部 51 项方法降低（[`reflect-runtime`](../../semantic/10-reflection.md#reflect-runtime)）**：
   - `RuntimeTypeInfo`、`RuntimeFieldInfo`、`RuntimeMethodInfo`、`RuntimeVariantInfo`、`RuntimeTagInfo` 统一降级为单槽只读元数据指针结构体 `{ ptr }`，指向 `GlobalDataEmitter` 发射的对应只读结构体节。
   - `HirDynamicReflectQueryExpr`（`runtimeTypeOf`/`runtimeSizeOf`/`runtimeAlignOf`）按本节有效表查找，从当前虚表或接口表头读取 `rtti_ptr` / `size` / `align`；`HirIntrinsicKind::RuntimeReflectOp` 完整覆盖 [`HirRuntimeReflectOpKind`](../hir/nodes.md#arch-hir-exprs) 全部 51 项：
     - 属性与列表查询（含 `RuntimeTypeInfo` / `RuntimeFieldInfo` / `RuntimeMethodInfo` / `RuntimeVariantInfo` / `RuntimeTagInfo` 全部 getter 与 `tags()`）直接从只读元数据指针 GEP 加载；
     - `TypeInfoFindField` 在 `fields[]` 逆序按 UTF-8 名称扫描；`TypeInfoFindMethod` 在 `methods[]` 正序按 UTF-8 名称匹配首个条目；`TypeInfoFindMethodInInterface`（`findMethod[I](name)`）按名称与 `SourceIfaceKeyBytes == I.TypeKey` 精确匹配；`FindTag` / `TagAsPtr` 按 `RecordTypeKeyBytes == T.TypeKey` 精确匹配；
     - `FieldRawPtrConst` / `FieldRawPtrMut` 按字节偏移直接计算指针（`FieldRawPtrMut` 仅当 `IsConst == true` 时返回 `nullptr`）；`FieldGetPtr` / `FieldGetMutPtr` 校验 `FieldTypeKeyBytes == T.TypeKey` 且拒绝 `IsPacked || IsRef`（`FieldGetMutPtr` 额外在 `IsConst == true` 时返回 `nullptr`）；
     - `HandleEqual` 比较五种句柄各自内嵌的规范身份键（不比内存指针地址）。
6. **编译器合成桩、`HeapDelete` 三路分派与 AOT 最小运行时 C ABI 契约**：
   - **`HirExprKind::HeapDelete` 三路分派**：先判 `ptr == nullptr` 短路返回；非空时按指针静态目标类型分三路：① `*Interface` 按本节有效表查找获取 `delete_thunk` 并传入原数据地址；② `*Class` 读取活 `vptr` 并调用 `(*(void**)ptr)->delete_thunk(ptr)`；③ 其余具体非类 `*T`（`struct`/`enum`/`union`/`array`/`tuple`/标量）静态调用 `T` 的 `drop_in_place`（若 `!HasTrivialDrop`）后再调用 `__ink_heap_free(ptr, sizeof(T), alignof(T))`。
   - **`emitGlobalAllocatorBridge`**：仅在 `DefinedInCurrentPackage == true` 时在 `FunctionEmitter` 发射强符号 `__ink_heap_alloc(size, align)` 与 `__ink_heap_free(ptr, size, align)`。两个桥接入口只接收[非零请求](../../semantic/03-memory-and-ownership.md#mem-new-delete)，用户 `alloc` 返回空指针时调用 `__ink_trap(OutOfMemory)`。默认运行期分配器实现必须置于运行时静态库中**独立的目标文件归档成员**（兼顾 ELF 与 Windows COFF 强符号覆写而不触发重定义冲突）。
   - **`emitModuleDynamicGlobalInit`**：为包含至少一个运行期动态初始化全局或静态字段的模块发射 `mangleModuleDynamicGlobalInit(M)`（`ExternalLinkage` + `HiddenVisibility`），按 `ExpandedOrder` 升序依次执行各 `InitKind == DynamicRuntime` 全局/静态字段的 `DynamicGlobalInit` 函数体（`NeedsInitGuard == true` 的泛型静态字段先检查并置位 `InitGuard` 字节，确保跨 TU 仅构造一次）；凡 `NeedsExitDestructor == true` 的全局/静态对象在构造完成后立即调用 `__ink_register_global_dtor(ptr @global, ptr @drop_in_place)` 登记逆序退出析构。
   - **AOT 最小运行时 C11 ABI 符号契约**（规划落地于 `src/lib/runtime/`，C11 头文件固定包含 `<stdbool.h>`、`<stddef.h>`、`<stdint.h>`，使用 C11 `_Noreturn`；现行 [`src/lib/runtime/builtin.c`](../../../src/lib/runtime/builtin.c) 仅含 `identity` 占位桩，其中 `InkString` 为与 [`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi) 等价的双槽 C 结构体 `struct InkString { const uint8_t* ptr; size_t tagged_len; }`；为彻底规避各平台 C ABI 16 字节双槽结构体传参/返回差异，`InkString` 全部采用显式指针与输出参数传递）：
     - 内存、陷阱与全局逆序析构注册：`void* __ink_heap_alloc(size_t size, size_t align);`、`void __ink_heap_free(void* ptr, size_t size, size_t align);`、`_Noreturn void __ink_trap(uint32_t kind_code);`、`void __ink_register_global_dtor(void* obj, void (*drop_fn)(void*));`（AOT 运行时内部维护 LIFO 析构栈并挂接 `atexit` / `__cxa_atexit`，程序正常退出时严格按初始化完成逆序调用 `drop_fn(obj)`）；
     - 字符串与浮点格式化（堆分配字符串统一经 `__ink_heap_alloc(len + 1, 1)` 申请带 `\0` 哨兵字节且 `tagged_len` 最高位为 `0`，释放经 `__ink_heap_free(ptr, len + 1, 1)` 与用户 `#[globalAllocator]` 严格配对；空串拼接直接写入静态空串哨兵且最高位为 `1`，`__ink_string_free` 见最高位为 `1` 时空操作返回）：`void __ink_string_concat(InkString* out, const InkString* lhs, const InkString* rhs);`、`void __ink_string_copy(InkString* out, const InkString* src);`、`void __ink_string_free(const InkString* s);`、`void __ink_f32_to_string(InkString* out, float value);`、`void __ink_f64_to_string(InkString* out, double value);`；
     - 平台互斥锁：`void __ink_mutex_init(void* raw_mutex);`、`void __ink_mutex_destroy(void* raw_mutex);`、`void __ink_mutex_lock(void* raw_mutex);`、`bool __ink_mutex_try_lock(void* raw_mutex);`、`void __ink_mutex_unlock(void* raw_mutex);`。

```cpp
namespace ink::codegen
{
    class LexicalCleanupStack final
    {
        public:
            explicit LexicalCleanupStack(const hir::HirFuncBody& Body);

            // 键为 (CleanupScopeId, ActionIndex)，与 HirBuilder::buildDeferReg 与 ComptimeFrame::ActivatedDefers 严格一致。
            void registerDeferFlagAlloca(hir::CleanupScopeId Scope, std::uint32_t ActionIndex, llvm::Value* FlagAlloca);
            void markDeferActivated(hir::CleanupScopeId Scope, std::uint32_t ActionIndex, llvm::IRBuilder<>& IrBuilder);
            void resetScopeDeferFlags(hir::CleanupScopeId Scope, llvm::IRBuilder<>& IrBuilder);
            void emitCleanupChain(class FunctionEmitter& Emitter, llvm::IRBuilder<>& IrBuilder, hir::CleanupScopeId FromScope, hir::CleanupScopeId StopBeforeScope);

        private:
            static std::uint64_t packDeferKey(hir::CleanupScopeId Scope, std::uint32_t ActionIndex) noexcept;

            const hir::HirFuncBody& Body;
            std::unordered_map<std::uint64_t, llvm::Value*> DeferActiveFlags;
    };

    class FunctionEmitter final
    {
        public:
            FunctionEmitter(llvm::Module& LlvmMod, sema::SemaSession& Session, const sema::SymbolMangler& Mangler, AbiLowering& Abi, GlobalDataEmitter& Globals);

            llvm::Function* getOrDeclareFunction(hir::DefId FuncDef, const hir::MonomorphKey* Instance, const hir::SemFuncSig& Sig, sema::MachineLinkageKind Linkage, std::uint32_t WrapLayerDepth = 0, hir::SynthLifecycleTag SynthTag = hir::SynthLifecycleTag::None, bool HasClosureEnvParam = false);
            bool emitFunctionBody(const hir::HirFuncBody& Body, sema::MachineLinkageKind Linkage);
            void emitModuleDynamicGlobalInit(const hir::HirModule& Module);
            void emitGlobalAllocatorBridge(const sema::ResolvedGlobalAllocator& Allocator);

            llvm::Function* getOrEmitDropInPlaceThunk(hir::TypeId Type, sema::MachineLinkageKind Linkage);
            llvm::Function* getOrEmitDeleteThunk(hir::TypeId Type, sema::MachineLinkageKind Linkage);
            llvm::Function* getOrEmitFuncInvokeThunk(sema::FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType, const hir::SemFuncSig& Sig, sema::MachineLinkageKind Linkage);
            llvm::Function* getOrEmitFuncDestroyThunk(sema::FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType, const hir::SemFuncSig& Sig, sema::MachineLinkageKind Linkage);
            llvm::Function* getOrEmitInterfaceDefaultAdapter(hir::TypeId ImplType, hir::TypeId InterfaceType, hir::TypeId DefaultOriginInterface, hir::DefId MethodDef, sema::MachineLinkageKind Linkage);
            llvm::Function* getOrEmitClassInterfaceForwardThunk(hir::TypeId ClassType, hir::TypeId InterfaceType, std::uint32_t InterfaceSlotIndex, sema::MachineLinkageKind Linkage);

        private:
            void allocateEntryFrameSlots(const hir::HirFuncBody& Body, llvm::IRBuilder<>& EntryBuilder);
            void emitBlock(const hir::HirBlockStmt* Block, llvm::IRBuilder<>& Builder, LexicalCleanupStack& Cleanups);
            void emitStmt(const hir::HirStmt* Stmt, llvm::IRBuilder<>& Builder, LexicalCleanupStack& Cleanups);
            void emitStmtTemporariesCleanup(std::span<const hir::StmtTemporaryCleanup> Temps, llvm::IRBuilder<>& Builder);
            llvm::Value* emitPlaceAddr(const hir::HirExpr* PlaceExpr, llvm::IRBuilder<>& Builder);
            llvm::Value* emitRvalue(const hir::HirExpr* Expr, llvm::Value* OptionalDestSlot, llvm::IRBuilder<>& Builder);
            void emitConstructPlan(const hir::ConstructPlan& Plan, std::span<const hir::HirExpr* const> OrderedArgs, std::span<const std::uint32_t> ParamMap, llvm::Value* DestAddr, llvm::IRBuilder<>& Builder);
            void emitRepeatArray(const hir::HirConstructExpr& Expr, llvm::Value* DestAddr, llvm::IRBuilder<>& Builder);

            llvm::Module& LlvmMod;
            sema::SemaSession& Session;
            const sema::SymbolMangler& Mangler;
            AbiLowering& Abi;
            GlobalDataEmitter& Globals;
            std::vector<llvm::Value*> CurrentSlotAllocas;
            std::vector<llvm::Value*> CurrentDropFlagAllocas;
    };
} // namespace ink::codegen
```
