# `ink::codegen` 全局数据发射与结构化函数体降低

- **源码路径**：`src/include/ink/codegen/`（`global_data_emitter.h`、`function_emitter.h`、`lexical_cleanup_stack.h`）、`src/lib/codegen/`
- **关联规范**：[`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)、[`layout-type-desc`](../../semantic/09-layout-and-ffi.md#layout-type-desc)、[`layout-packed`](../../semantic/09-layout-and-ffi.md#layout-packed)、[`drop-raii-aggregate`](../../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate)、[`place-const-value`](../../semantic/03-memory-and-ownership.md#place-const-value)、[`reflect-runtime`](../../semantic/10-reflection.md#reflect-runtime)

---

### arch-codegen-globals

**静态存储、虚表、反射元数据与 `linkonce_odr` 发射（`GlobalDataEmitter`）** `[DONE]`

`GlobalDataEmitter` 消费 [`SemaSession::constValPool`](../sema/session.md#arch-sema-session)、[`RuntimeReflectPlan`](../sema/reflect.md#arch-sema-reflect-runtime) 与 [`sema::SymbolMangler`](../sema/types.md#arch-sema-mangler)（显式 FFI 符号再经 [`formatAotLlvmGlobalName`](abi.md#arch-codegen-abi) 封装 `"\01"`）。在封口后的发射列表上分两遍处理相互引用的全局变量、静态字符串、虚表、接口表、`TypeDesc` 与反射元数据。

1. **先定初始化类型，再建符号壳**。`planInitializerType` 沿[物化常量](../sema/comptime.md#arch-sema-materialize)递归规划 LLVM 类型，只看符号引用的存储类型，不追入被引用的定义。普通节点采用 [`lowerStorageType`](abi.md#arch-codegen-abi)。含重定位的 `union` 使用活跃字段的初始化类型与显式尾部字节组成打包结构体，指针叶保留为 `ptr`。嵌套聚合递归替换相应成员，数组各项活跃字段不同时按固定步幅展开为打包结构体。逐层核对分配尺寸、字段偏移与 `LayoutTable` 一致，按目标对齐及显式对齐设置全局符号。运行期读写继续用普通存储视图。
2. **回填初始化器**。`finalizePendingGlobalInitializers` 遍历已建壳的定义，调用 `lowerMaterializedConst` 按对应初始化类型填充内容。用 LLVM 指针常量及带偏移的 `ConstantExpr::getGetElementPtr` 表达重定位，联合体未占用字节显式写零，不拆分符号地址为整数字节。无捕获闭包形成的单槽函数指针重定位到[单槽闭包转发桩](#单槽闭包转发桩)。浮点位模式沿用[物化结果](../../semantic/08-comptime-and-metaprog.md#ct-materialize)。例如 16 字节联合体的首字段为 64 位目标上的指针并处于活跃状态时，可发射 `<{ ptr @g, [8 x i8] zeroinitializer }>`。

**符号壳的链接与 DSO 可见性属性**。建壳时统一采用[本地名分配结果](driver.md#目标文件内的本地名字)。`LocalInternal`、`ExternalStrong`、`ExternalDecl`、`AvailableExternally` 依次对应 `InternalLinkage`、`ExternalLinkage` 定义、`ExternalLinkage` 声明和 `AvailableExternallyLinkage`。`LinkOnceOdr` 使用 `LinkOnceODRLinkage`，ELF 附规范组名的 COMDAT，COFF 组名取全局符号自身修饰名，Mach-O 不附 COMDAT。对可供最终共享库（DSO）复用的全部 ELF / Mach-O 包目标，定义及同一链接单元内的引用使用一致的可见性。被提升为 `ExternalStrong` 的包内私有辅助符号、模块 `#[init]` 钩子与模块动态全局初始化入口均设置 `GlobalValue::HiddenVisibility`（防动态符号抢占与导出表污染），仅 `#[linkExport]` 与对外公开符号保持 `DefaultVisibility`。该可见性设置的兼容范围见[动态库的外部接口](../../semantic/09-layout-and-ffi.md#ffi-library-boundary)。Windows COFF 的存储类见[跨 DLL 边界](#arch-codegen-coff-dll)。允许链接器合并前须通过[程序级校验](driver.md#arch-codegen-driver)。

验收用同一包目标分别链接可执行文件与动态库，核对已提升的辅助项在目标中可解析、在动态导出表中不可见。无源码配套目标也执行[兼容性检查](../inkmeta/schema.md#arch-inkmeta-machine-compat)。

只有通过[包内检查](../sema/emission.md#arch-sema-link-symbols)的同名外部导入才共享一个 LLVM 声明。按最终符号名复用，禁止 LLVM 自动追加 `.1`。供[链接核对](../inkmeta/schema.md#arch-inkmeta-link)的各份来源记录独立保留。

| 发射对象 | LLVM 段与链接策略 | 关键约束 |
| --- | --- | --- |
| [外部全局变量](../hir/nodes.md#arch-hir-containers)（`InitKind == ExternImport`） | `ExternalDecl` | 只建外部符号声明，跳过两遍初始化器处理 |
| 静态初始化纯只读全局变量 / `static const`（`InitKind == StaticMaterialized`） | `isConstant = true`（`.rodata`） | 仅当满足静态初始化且类型无 [`#[mutable]`](../../semantic/03-memory-and-ownership.md#place-const-value) 字段时启用 `constant`；单态化泛型静态常量使用 `LinkOnceODRLinkage`；凡 `HirGlobalVar::ExplicitAlign != 0` 显式调用 `GlobalVariable::setAlignment` |
| 静态初始化含 `#[mutable]` 的 `const` 及 `var` / `static var` | `isConstant = false`（`.data` / `.bss`） | 禁止标为 LLVM `constant`，防止优化器折叠内部可变字段；单态化泛型静态字段使用 `LinkOnceODRLinkage`，保证跨包同址；同样施加 `ExplicitAlign` |
| 运行期动态初始化全局变量 / 静态字段（`InitKind == DynamicRuntime`） | `isConstant = false`（`.data` / `.bss`，零初始化 `zeroinitializer`） | 即使声明为 `const` 亦**不得**设 `isConstant = true`（启动第 2 阶段需向该槽写入初始化结果，完成后按语言规则逻辑只读）；同样施加 `ExplicitAlign` |
| 静态字符串字面量与物化串 | 具名 `PrivateLinkage`，`isConstant = true`，末尾含 `\0` 哨兵字节 | 对应 [`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)，物化 `{ptr, tagged_len}` 时置 `tagged_len` 最高位为 `1`，零长串指向非空末尾哨兵字节；固定使用具名 `PrivateLinkage`（本仓库 LLVM 无 `LinkerPrivate`） |
| `TypeDesc`、`InterfaceIndex`、虚表、接口表、`func` 分派表、反射元数据 | `isConstant = true`，链接属性取自[类型发射计划](../sema/emission.md#arch-sema-emission) | 依据 [`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi) 与 [`layout-type-desc`](../../semantic/09-layout-and-ffi.md#layout-type-desc) 写入表头、键、父表与方法槽。类虚方法入口取自 [`VTableLayout::MethodSlots`](../hir/types.md#arch-hir-types)。接口表方法槽填入[与槽签名匹配的入口](#有效表查找) |
| 模块 `#[init]` 钩子与模块动态全局初始化聚合入口 | 普通模块 `#[init]` 钩子与各模块 `mangleModuleDynamicGlobalInit(M)` 聚合入口以 `sema::SymbolMangler` 产出的唯一修饰名发射为 `ExternalLinkage` + `HiddenVisibility` 强符号（不设 `linkonce_odr`） | 同步将 `StartupInitHook` 与 `ModuleDynamicGlobalInit`（纯修饰名，不含 `\01`）及模块导入边写入 `.inkmeta`；AOT 最终链接阶段由 [`AotProgramInitSynthesizer`](driver.md#arch-codegen-driver) 按三阶段启动序合成 `__ink_run_all_init_hooks()` |
| [实例私有产物](../sema/expand.md#arch-sema-decorators)的共享定义与独立启动入口 | 按[发射计划](../sema/emission.md#arch-sema-emission)使用 `LinkOnceODRLinkage`，DSO 内隐藏 | `MangledActionSymbol` 取自[宿主计划](../hir/nodes.md#arch-hir-containers) |

**跨包与启动桩所需定义的保留**。在[单包优化](driver.md#arch-codegen-driver)前，按本代待发布的[启动清单](../inkmeta/schema.md#arch-inkmeta-module-init)收集最终启动桩将引用的符号，包含独立的 `MangledActionSymbol` 和每条静态退出登记的 `StorageSymbol`、`DropSymbol`。遍历 `ReachabilityCollector::symbolPlans()`，收集所有 `EmittedSymbolPlan::RetainForExternalUse` 为真的定义，覆盖[闭包原调用体](../sema/emission.md#闭包入口的可达性)与[单测分派入口](../sema/emission.md#单测函数的可达性)。将本模块中可被优化删除的对应定义去重后加入 `llvm.compiler.used`，保持既定链接属性。只有声明的外部引用不在本模块补定义。用泛型静态字段 `static var s: string = "";` 测试两个包均无本地引用时的优化产物，核对各自目标文件符号表中仍有存储及清理入口，最终合并后只登记一次。

```cpp
namespace ink::codegen
{
    class GlobalDataEmitter final
    {
        public:
            GlobalDataEmitter(llvm::Module& LlvmMod, sema::SemaSession& Session, const sema::RuntimeReflectPlan& ReflectPlan, const sema::SymbolMangler& Mangler, AbiLowering& Abi, std::span<const inkmeta::NativeProviderBinding> NativeImports);

            llvm::GlobalVariable* getOrDeclareGlobalVar(const hir::HirGlobalVar& Global, sema::MachineLinkageKind Linkage);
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
            std::span<const inkmeta::NativeProviderBinding> NativeImports;
            // EmittedGlobals 仅用于 O(1) 符号去重查找，实际发射顺序严格遵循有序规划列表。
            std::unordered_map<std::string, llvm::GlobalVariable*> EmittedGlobals;
    };
} // namespace ink::codegen
```

#### arch-codegen-coff-dll

**Windows COFF 的导入来源与 DLL 导出表** `[DONE]`

[工程清单](../toolchain/workspace/manifest.md#清单节与字段定义)中的 `[[native.providers]]` 通过[构建图](../toolchain/workspace/scheduler.md#arch-workspace-native-inputs)传入 [`PackageBuildOptions::NativeProviders`](driver.md#arch-codegen-driver)。共享输入类型 `target::NativeProviderSpec` 放在 `ink::target` 的轻量头文件中。`Target`、`Library` 为目标三元组和库名字符串，`Kind` 按清单取 `target::NativeProviderKind::Static` 或 `Dylib`，`Symbols` 为平台修饰后的外部符号名列表。解析和匹配只使用本次[生效目标](../toolchain/driver/inkc.md#arch-driver-target-sysroot)。

1. 按目标筛选配置，用[外部声明](../../semantic/09-layout-and-ffi.md#ffi-link-symbol)的最终名字节作键。合并完全相同的指定，同一键指定不同库或方式时拒绝构建。无指定时按普通外链处理。配置只选择已有 `#[linkImport]` 的提供方式，不能创造新声明或改变链接身份。将规范化配置纳入[产物键](../inkmeta/schema.md#arch-inkmeta-native-imports)。
2. 发射前为本包每个导入名选定绑定，含仅供下游实例化的声明。使用依赖声明时从固定代取得其绑定，消费端的显式指定必须相容。对照[程序范围的同名组](driver.md#arch-codegen-link-symbols)合并，不能在下游把旧目标中的直接访问改解释成间接访问。`GlobalDataEmitter` 和 `FunctionEmitter` 建壳时共用同一份绑定。DLL 导入的函数和全局变量用 `DLLImportStorageClass`，静态和未指定来源的普通声明不加 DLL 属性。按[物理引用核验](driver.md#arch-codegen-link-symbols)处理实际的导入地址符号，不回写为语言符号名。
3. `#[linkExport]` 定义在包内保持外链，不对可复用的目标无条件设置 `DLLExportStorageClass`。仅[最终链接](../toolchain/driver/linker.md#严格链接执行时序)独立 `dylib` 时，从已核验闭包中全部 `RuntimeSymbol.FfiDirection = Export` 生成 `.def` 或等效参数。按最终名去重并按字节排序，数据项标记 `DATA`，不重复修饰。不凭普通 `public` 增加导出。跨版本承诺见 [`ffi-library-boundary`](../../semantic/09-layout-and-ffi.md#ffi-library-boundary)。

在 Windows x64 MSVC 上，对照 Clang 检查同一 C 全局变量的 `count` 与 `__imp_count` 重定位，另测函数调用与取址。只切换提供方式，比较增量与干净构建的机器码、宿主读写结果和函数返回值。用同一批目标做静态归档和 DLL 链接，核对宿主只能从约定的导出表找到指定接口。加入跨包冲突及无源码依赖中首次实例化的用例。

---

### arch-codegen-functions

**无异常结构化函数降低、词法清理栈与运行期反射降低（`FunctionEmitter` 与 `LexicalCleanupStack`）** `[DONE]`

所有自有目标与生成代码均**不生成任何 C++ 异常展开指令**（无 `invoke`、`landingpad`、`cleanuppad` 或 `_Unwind_Resume`），并强制遵守以下 AOT LLVM 优化护栏：
- 按 `HirFuncBody::InlineHint`（[`hir::InlineHintKind`](../hir/nodes.md#arch-hir-containers)）、`HirFuncBody::IsCold` 与 `HirFuncBody::IsNoReturn` 为 `llvm::Function` 映射 `AlwaysInline`/`InlineHint`/`NoInline`、`Cold` 与 `NoReturn`；
- **严禁发射 `mustprogress` 属性**（保证无副作用无限循环不被 LLVM 优化器删除，见 [`flow-for-classic`](../../semantic/05-expressions-and-flow.md#flow-for-classic)）；
- **严禁对 Ink 函数标注 `unnamed_addr`**（保证跨编译单元函数指针判等同一性，见 [`ffi-shared-definition`](../../semantic/09-layout-and-ffi.md#ffi-shared-definition)）；
- 浮点运算在 IR 与 `llvm::TargetOptions` 双侧禁用 FMA 收缩。IR 侧保证全部浮点指令维持 `FastMathFlags::AllowContract == false` 且绝不发射 `llvm.fmuladd.*`，后端 `llvm::TargetOptions` 侧固定 `AllowFPOpFusion = llvm::FPOpFusion::Strict`（见 [`arith-float`](../../semantic/02-types-and-conversions.md#arith-float)）。

## 浮点精度

[`BackendEmitter`](driver.md#arch-codegen-driver) 按生效的 CPU、特性和 ABI 分别为 `f32`、`f64` 校验[浮点运算](../../semantic/02-types-and-conversions.md#arith-float)的指令选择。保留各步的定型结果，不开启重结合、忽略 NaN 或冲零等改变结果的选项。对 x86，具备相应能力时分别选 SSE、SSE2 标量运算。不能用连续 x87 扩展精度运算或只在链尾落栈替代。逐次截断扩展结果也必须排除二次舍入。

缺少合规指令时只能使用已验证的同精度[目标辅助库](#目标辅助库)实现。两条路径都无法保证时，目标配置检查报 [`INK-G0001`](driver.md#arch-codegen-diagnostics)，不得静默开启未请求的特性。用运行期输入 `x` 计算 `(x + 1) - x`，对 `f32` 的 `16777216`、`f64` 的 `9007199254740992` 在各优化等级下核对结果均与编译期的 0 一致。另测禁用 SSE 的 i686 配置，核对软件调用或能力诊断。

## 有效表查找

`FunctionEmitter` 以同一套 IR 构造逻辑实现[接口视图的有效表](../../semantic/06-oop-and-interfaces.md#iface-polymorphism)。先保存一次源操作数。可空指针在下述转换分支判空后才进入查找，不能用会提前执行加载的 `select`。

1. 具体非类对象按静态实现类型取得 `StaticITable(Impl, I)`。已有接口视图先读 `itable_ptr->type_desc_ptr->kind`，非类视图复用静态表，父接口上转沿父表槽，跨接口查表使用表头的 `iface_table_ptr`。这些路径不从 `data_ptr` 加载虚表指针。
2. 直接的类对象或实现种类为 `Class` 的视图，从对象首槽取本次操作的 `live_vptr`。方法调用先保存接收者，完成[调用实参求值](../hir/nodes.md#arch-hir-exprs)，到实际分派时才读取。若所需接口已有视图且 `itable_ptr->type_desc_ptr == live_vptr->type_desc_ptr`，复用该表。没有对应视图或描述符异址时，按[接口索引](../../semantic/09-layout-and-ffi.md#layout-type-desc)从 `live_vptr` 查表。[异址不能判定类型不同](../../semantic/09-layout-and-ffi.md#ffi-type-key)。[虚表回退](../hir/nodes.md#arch-hir-stmts)后的下一次操作重新选择有效表。
3. `GlobalDataEmitter` 按 `(T, I)` 的 [`InterfaceMethodSlotEntry::ImplMethod`](../hir/types.md#arch-hir-types) 取得已解析的最终实现及其实例键。与[接口方法槽签名](abi.md#接口方法槽签名)相容的具体实现直接填槽。`InterfaceVirtualSlot` 从第 1 或 2 步选出的表取入口，以已保存的 `data_ptr` 调用。
4. 默认实现使用 `InterfaceDefaultAdapter`，将数据地址与已知的 `(T, DefaultOriginInterface)` 表组装为[默认体的接收者](../../semantic/06-oop-and-interfaces.md#iface-class-ref-self)，直调默认体。需要返回值或其他 ABI 调整时才生成 `InterfaceSlotAdapter`。这些适配器均绑定建表时选定的目标，无需再次读取对象的 `vptr`。
5. 适配时透传已有返回槽及已绑定实参。仅当 LLVM 函数类型、约定和属性相容且符合尾调用限制时用 `musttail`。协变返回需调整时按[覆写规则](../../semantic/06-oop-and-interfaces.md#class-inherit-vdispatch)转换后返回。

用[析构期间保留接口视图的例子](../../semantic/06-oop-and-interfaces.md#iface-polymorphism)核对入口从 `Derived.tag` 变为 `Base.tag`。同一类型在两个模块中各有描述符时，另测异址查表仍能命中。

## 单槽闭包转发桩

`FunctionEmitter::getOrEmitClosureEntry` 按[入口计划](../sema/emission.md#闭包入口的可达性)为每个[单槽入口键](../sema/types.md#闭包的单槽入口)建立函数壳。先建壳供常量重定位和取址使用，再按计划的链接属性发射转发桩。所有目标类型共享具体闭包原有的调用体，桩通过计划中的 `CallTarget` 和 `CallInstance` 定位该实现，不按目标 ABI 复制函数体。

入口按 `TargetFuncType` 接收实参，不带隐藏环境指针。按[两端各自的物理签名](abi.md#目标-abi-分类结果)从入口实参还原已绑定的值或槽，重新封送后直调原实现。按[结果槽与对齐](#结果槽地址与对齐)透传可用的返回槽，两端的直接分量或返回方式不一致时在桩内完成转换。转发不重复执行实参求值、构造或析构，不能把调用约定不兼容的函数地址强转成目标入口。

## 异步闭包分派桩

双槽间接调用读取[函数值分派表](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)后，若 [`IsExplicitCalleeMove`](../hir/nodes.md#arch-hir-exprs) 为真且接管入口非空，则调用 `take_invoker_fn` 并在交接时清零本次函数值临时的[清理标志](../hir/nodes.md#临时对象的清理条件)。其他情况均调用 `invoker_fn`，保留原有的函数值清理。两个入口均接收本次 `storage` 的地址。不得仅凭返回类型或临时值类别选择接管桩。

按[擦除点的计划](../sema/check.md#arch-sema-conversions)生成异步有捕获目标的两条路径。普通桩从内联槽或堆对象执行已选的捕获拷贝。接管桩由 `getOrEmitFuncTakeInvokeThunk` 生成，内联环境整体移入新槽，堆环境直接交出原分配及其释放责任，不再调用原 `destroy_fn`。两者都将具体环境及已绑定实参交给[同一个工厂](abi.md#arch-codegen-task-abi)。禁止将 `storage` 的借用地址存入任务。

## 结果槽地址与对齐

`FunctionEmitter` 用 `ResultAddress` 传递一次定位后的地址及可证明的对齐，接口地点同时保留表指针。独立槽按实际分配对齐，传入的返回槽按[签名属性](abi.md#arch-codegen-abi)。投影依据基址保证、字段偏移或元素步幅收窄对齐，合流取各正常入边的共同保证。标有 [`isUnalignedPacked()`](../../semantic/09-layout-and-ffi.md#layout-packed) 的地点按 1 字节处理。加载、存储与内存复制各自使用对应地址的保证。

- 对 [`sret` 调用](../hir/types.md#返回槽与物理返回方式)先比较目的地址对齐和被调方要求。满足要求时将目的地址直接传入，Ink ABI 同型返回链及自定义拷贝逐层转交同一地址。
- 对直接返回，带体函数在自身的结果槽完成构造和返回清理，再按[物理签名](abi.md#目标-abi-分类结果)封送返回值。调用方从物理返回值写入自己的目的地。Ink 聚合使用[分量字节映射](abi.md#ink-聚合物理分类)，跨 [C 系边界](../../semantic/09-layout-and-ffi.md#ffi-abi)时使用[外部分类结果](abi.md#llvm-符号与签名降低)。
- 对齐不足的合法打包字段，只有在能证明无需保留最终地址、可按位转交时，才建立满足被调方要求的独立返回槽。调用正常返回后按目的地址对齐复制完整表示一次，不重复执行拷贝构造或析构。例如三个 `i64` 的普通纯值结构写入打包宿主偏移 1 处时，`llvm.memcpy` 的目的对齐是 1，源对齐取临时返回槽的分配对齐。
- 要求保留地址的值必须由上游提供满足要求的目的槽。合法性见 [`layout-packed`](../../semantic/09-layout-and-ffi.md#layout-packed)。若降低时丢失这一保证，应在发射前发现计划错误，禁止提高指令对齐或用中转槽改变对象地址。

## 堆对象删除

`HirExprKind::HeapDelete` 按 [`mem-new-delete`](../../semantic/03-memory-and-ownership.md#mem-new-delete) 只求值一次指针。数据地址为空时跳过查表、析构和释放。非空 `*Class` 取活虚表，`*Interface` 按[有效表查找](#有效表查找)取得接口表，均将原数据地址传给所选表的 `delete_thunk`。保持[表头槽位](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)及[每类型入口名](../sema/types.md#arch-sema-mangler)。

每个删除入口和具体非类 `*T` 的静态删除共用以下发射逻辑。

1. 在析构前确定原数据地址、分配尺寸、对齐及完整 `drop_in_place` 入口。已分派到具体类型的桩直接使用建表时该类型的常量，静态删除使用 `T` 的布局。不能用基类或接口指针自身的尺寸。
   - 这里使用具体类型布局的前提是[单对象分配的删除条件](../../semantic/03-memory-and-ownership.md#mem-new-delete)成立。原始字节区中的就地对象用其自身的清理入口，回收仍沿原存储的分配路径。指针改型或在原址构造较小的值不改变释放参数。验收时记录整个分配与释放序列，覆盖同型重建后经基类删除和原始缓冲内异型就地构造后按原容量回收。
2. 完成原地析构后以保存的地址、尺寸和对齐调用 `__ink_heap_free`。平凡析构可省去清理调用，仍须释放。析构会[回退虚表指针](../hir/nodes.md#arch-hir-stmts)，禁止在析构后从对象重读表头。

**删槽评估，未采用**。在独立原型中从有效表预取 `size`、`align` 和 `drop_in_place`，直接复用上述逻辑。与保留入口的方案用相同目标、优化级别和分配器比较表及代码总字节数、删除耗时、额外加载和寄存器溢出。覆盖空指针、基类指向更大或更高对齐的派生对象、经接口删除类和具有平凡或非平凡析构的值类型。核对析构次序、分配与释放参数以及恰好一次释放。取得测量结果并安排表 ABI 版本升级前保留现有槽位。

## 内建调用的形参清理

对按普通调用规则绑定实参、由发射器内联实现的 `CompilerIntrinsic`，在实参绑定完成后建立等价于被调方 `ParamCleanupScope` 的清理边界。使用绑定后的拥有槽，按[正常退出顺序](../../semantic/04-calls-and-lifecycle.md#drop-order)生成清理。所有正常出口包括提前命中与空结果，都先完成结果写入，再经清理块将控制权交还调用方。调用方不重复清理已转交的槽。具有专用转移操作的原语按其 HIR 计划更新移出状态。

[反射查询](../../semantic/10-reflection.md#reflect-runtime)的 `findField`、`findMethod` 和 `findMethod[I]` 沿用只读引用绑定。扫描期间访问 `name` 所指字符串，任一出口都不拷贝或释放该形参。堆串左值在命中、未命中后均可继续读取。对右值，核对调用方只在其临时清理点释放一次。此处内联 `RuntimeReflectOp`，没有独立的外部方法入口。重建受签名变化影响的语义包和调用点，沿用既有的[引用封送](abi.md#arch-codegen-abi)。

### arch-codegen-async

**无栈协程的分段与发射** `[DONE]`

`FunctionEmitter::emitFunctionBody` 在 [`CoroutinePlan`](../hir/nodes.md#arch-hir-async) 非空时调用 `emitCoroutineBody`。下文[普通函数降低](#核心降低规则)中的入口分配、返回封送与词法清理出口在这条路径上分别由工厂、轮询和取消分支接管。普通函数返回任务或生成器句柄仍走普通路径。

1. **规划**。在只读 HIR 上按实际求值顺序在每个 `HirAwaitExpr` 和 `HirYieldStmt` 处分段，建立发射私有的 `CoroutineLoweringPlan`。每个可达的 `SuspendId` 关联各自的续接块和清理块。保留短路分支、循环与跳转的原目标。再次轮询从已有的 `TaskSlot` 继续，不重新进入外围语句或运行循环入口的重置操作。
2. **布局**。按[帧存储要求](../../semantic/11-coroutines-and-async.md#async-frame)为状态字、形参、活槽与标志、已求值但待消费的中间值和待恢复的 [`ResultAddress`](#结果槽地址与对齐)分配稳定位置。需要跨段保址的对象从首次构造起即使用最终位置。按 `LayoutTable` 核对大小、偏移和对齐，按目标宽度检查补齐和累加溢出。只有不跨段且不会被帧内地址引用的临时量可留在单次轮询的栈上。调试位置沿用[节点起源](../hir/nodes.md#arch-hir-origin)，跨段变量用当前帧基址和槽偏移定位。
3. **工厂**。原声明符号按[协程调用 ABI](abi.md#arch-codegen-task-abi)建壳，使用[堆入口](#aot-运行时入口)分配帧。将直接分量和调用方副本中的值一次转交到帧，分别记录保址形参及[拥有环境](abi.md#arch-codegen-task-abi)的存储指针和借用形参的地址。闭包工厂直接绑定已取得的环境槽，不再拷贝。按[入口计划](../sema/flow.md#arch-sema-move-drop)初始化形参标志，写入初始状态，以帧指针和只读调度表指针为实参，在[签名结果槽](#结果槽地址与对齐)调用 `CoroutinePlan->HandleCtor` 构造[句柄](../../semantic/09-layout-and-ffi.md#layout-task)。用户体入口置于首次驱动分支。`InlineHint` 和 `IsCold` 作用于原符号。调度表和各私有入口使用[目标文件内的本地名字](driver.md#目标文件内的本地名字)，以工厂完整身份和合成角色区分，沿工厂到表、表到函数的引用保留。调用、取址、反射、虚槽和转发桩只引用工厂。
4. **等待**。任务的 `poll` 与异步生成器的 `resume` 按帧状态和本次 `context->cancel` 分派。进入新等待点时把操作数交给等待槽，完成绑定后置位。首次轮询和恢复均以本层 `context->owner`、同一槽的帧与调度表、取消位 0 和本次[输出地址](abi.md#arch-codegen-task-abi)调用 [`__ink_task_poll_child`](../runtime/README.md#arch-runtime-groups)，由运行库建立或恢复子项驱动记录。`Pending` 边保存编号与活值，调用 `__ink_groups_pending` 后返回，不发射退出链。立即就绪和恢复后就绪共用续接块。`Ready` 边取得子结果后执行等待槽清理。子任务返回 `Cancelled` 时标记该项已终结，转入本层取消清理块。
5. **任务完成**。按[返回计划](#核心降低规则)初始化逻辑结果槽，经正常退出链和[终态检查 `__ink_groups_check_exit`](../runtime/README.md#arch-runtime-groups)后，按[输出通道](abi.md#arch-codegen-task-abi)交付结果并返回 `Ready`。对按值结果移出逻辑结果槽。引用结果只转交引用表示，保持接口表指针，无须对所指对象执行拷贝或析构。`emitPlaceAddr` 用该表示恢复等待表达式的地点，后续求值再次挂起时将完整地点保存到帧。仅在使用点需要值时才按地点读取。
6. **生成器产出**。`resume` 为 [`HirYieldStmt`](../hir/nodes.md#arch-hir-async) 建立本次交付槽。先完成元素初始化，再清理 `StmtTemporaries`。对异步生成器，在交付前调用[`__ink_groups_check_exit`](../runtime/README.md#arch-runtime-groups)。记录对应 `SuspendId`，按[生成器调度表](abi.md#arch-codegen-generator-abi)交付元素并返回 `Yielded`。下次进入从该语句之后继续。裸返回和自然落出经正常退出链、异步生成器的终态检查后返回 `Exhausted`，后续取项直接报告耗尽。同步生成器路径不读取上下文。
7. **输出地址**。若构造任务结果或生成器元素的部分步骤跨越等待点，使用帧内目标保存构造进度，完成后才向本次 `out` 转交。禁止在帧中保存上次轮询借入的输出地址或上下文。一次 `yield await ...;` 的等待恢复块和产出后续接块必须分开。

#### 取消与销毁

- 在[取消分支](../../semantic/11-coroutines-and-async.md#async-cleanup)开始时，以本层 `owner` 调用 [`__ink_groups_cancel`](../runtime/README.md#arch-runtime-groups)。同一轮对在途的子项调用 `__ink_task_poll_child`，传入取消位 1，保留接收竞争结果所需的输出槽。对已终结的子项不再轮询，竞争到达的拥有结果保存在帧内并置初始化位。用 `__ink_groups_drained` 检查组的进度，分别记录两路完成状态。若仍有一路未确认，保存收尾进度和被借用存储，调用 `__ink_groups_pending` 后返回 `Pending`。收尾轮询只驱动未完成的部分，不返回普通续接块。
- 全部确认后处理竞争到达的未交付结果，执行等待槽清理并按[挂起点计划](../hir/nodes.md#arch-hir-async)发射本层动作。从 `Reservations` 取得当前调用或构造所用槽，`InitializedPart` 定位已就绪的子对象，原始分配按 `Allocation` 或[参数存储动作](abi.md#arch-codegen-task-abi)归还。清理合法性取自[恢复义务与取消出口检查](../sema/flow.md#arch-sema-suspend)，后端不为手动移出的槽隐式重建对象。调用 `__ink_groups_check_exit` 后返回 `Cancelled`。
- 初始态的取消与未启动帧的直接销毁共用 `ParamCleanupScope`。对拥有环境按[交接契约](abi.md#arch-codegen-task-abi)归还存储，值清理被省去时仍须执行。产出后空闲的生成器按当前编号的清理计划同步退出，没有等待槽或已交出元素的清理。`destroy` 对终态帧不重复执行退出链，按分配时的尺寸和对齐释放帧。等待槽清理先清空拥有标志，再调用任务类型的 `drop_in_place`，由析构入口调用对应的 `destroy`。

#### 生成器与执行器的连接

- [同步取项](../../std/generator.md#同步生成器)由库方法经运行时包装调用 [`set_active(frame, 1)` 和 `resume`](abi.md#arch-codegen-generator-abi)。`resume` 返回后调用 `set_active(frame, 0)`。构造可选结果时仅在 `Yielded` 路径读取元素。
- [异步取项](../../std/generator.md#异步生成器)由[绑定的 `AsyncGeneratorNext`](../sema/session.md#arch-sema-task-items)适配器完成。发射 [`HirGeneratorNextExpr`](../hir/nodes.md#arch-hir-async) 时从 `SelfSlot` 读取 `frame` 和 `dispatch`，立即调用 `set_active(frame, 1)`。独立的一次性任务帧保存两个指针的非拥有副本，不保存接收者槽地址。通过 `TaskCtor` 和该任务自己的调度表构造返回值。
- 任务帧用一位记录尚未归还的取项权。**未启动**时直接销毁只归还取项权并释放任务帧。首轮即取消则归还取项权、报告 `Cancelled`，任务帧留待后续 `destroy` 释放。两条路径均不调用 `resume`。**启动后**由 `poll` 驱动同一生成器。`Pending` 继续保有取项权，取消时传递请求直至收尾确认。
- 收到 `Yielded` 时向 `ValueCtor` 转交元素，收到 `Exhausted` 时调用 `EmptyCtor`，均报告 `Ready`。收到 `Cancelled` 时不构造结果，报告 `Cancelled`，生成器记为已耗尽。每条终态路径都在确认本次等待源登记已关闭后、报告状态前经 `set_active(frame, 0)` 归还一次并清位。此后任务帧的销毁不再访问生成器。

[`for await`](../../semantic/11-coroutines-and-async.md#async-for-await) 的[循环降低](../sema/check.md#arch-sema-generators)使用外层源槽和当轮临时槽。等待期间退出时先完成取项撤销，再退出源作用域。循环体内的 `break` 和 `return` 经正常词法清理销毁已空闲的生成器，不再取项。

[`std.task`](../../std/task.md#任务) 的等待源和组合操作沿用[任务调度表](abi.md#arch-codegen-task-abi)。通知、撤销确认和[本地执行器](../../std/task.md#本地执行器)的驱动由[运行时](../runtime/README.md#arch-runtime-task)负责。

回调适配器进入 `complete` 后按[实参交接](../../semantic/04-calls-and-lifecycle.md#call-arg-syntax)维护按值槽。只在[等待源](../runtime/README.md#arch-runtime-sources)接管结果时撤销形参清理。未接收的重复提交仍在通知线程正常退出该入口，不能连同槽一起丢弃。组合器与根取消的传播、裁决交给[执行器](../runtime/README.md#arch-runtime-task)和等待源，生成的轮询体只按当前驱动的取消状态进入对应清理路径，不能由通知顺序自行改写已选终态。

#### 协程发射验收

- 分别强制立即就绪、连续两次挂起、取消后延迟确认及注销后通知。用帧内数组的 `a[nextIndex()] = await read();` 验证定位次数与结果写回。替换成可写引用结果的左侧，覆盖两次等待之间的保存与写回。对只读接口引用核对表指针和调用目标。
- 用 `consume(makeGuard(), await read())` 覆盖调用前取消及成功交接，统计构造、析构和归还存储次数。另测循环内的 `defer`、短路未命中的等待点、无等待点的异步体、部分构造后取消、`void` 结果与 `join` 部分完成。逐次比对有无优化时的事件顺序、活槽和堆余额。
- 对有析构计数的捕获，分别执行 `f(await read())` 和 `move(f)(await read())`，在等待期间取消和成功交接后未启动即销毁。另测子任务首次挂起后取消及正常完成，核对值清理、原地址释放和 `defer` 登记。让默认引用实参绑定到捕获槽，比较绑定时与恢复后的地址。
- 取得异步取项任务后移动生成器所有者并复用原槽，检查驱动、归还和再次取项。另测重复取项和活动中销毁的陷阱路径。
- 对照首个产出前销毁、产出后退出、取项期间取消、首轮取消、取项任务未启动即丢弃、耗尽后再次取项。分别延迟当前等待源和任务组最后一个子项的撤销确认，检查先完成的一侧不会被重复驱动，后完成的一侧能访问仍存活的父槽。核对产出临时清理与交付顺序、循环提前跳出时的销毁次数。

## 核心降低规则

1. **入口栈帧分配、间接槽直绑与循环重入重置**：按[函数体内的源码起源](../hir/nodes.md#arch-hir-origin)分别取得槽与清理动作的调试位置。在 `entry` 基本块遍历 `HirFuncBody::LocalSlots`。
   - 对逻辑结果槽 `LocalSlotKind::SretTarget`，按[物理签名](abi.md#arch-codegen-abi)的 `HasSretParam` 决定是否直绑。为真时与 `IndirectOwnedParamPtr`、[`IndirectTransferParamPtr`](abi.md#arch-codegen-task-abi) 对应的形参槽一样，将各自传入的 `llvm::Argument*` 直接写入 `CurrentSlotAllocas[Slot]`，不另建副本。直接返回时按[返回槽与对齐](#结果槽地址与对齐)在函数内准备结果。
   - 其余局部与值形参槽按 `LayoutTable` 给出的对齐建立 `alloca`。对直接传递的 Ink 聚合，按[分量字节映射](abi.md#ink-聚合物理分类)还原到同一形参槽，不逐分量构造或析构。对 `IndirectByValPtr`，入口从传入地址复制到形参槽，源按 `ExplicitAlign`，目的按形参槽分配对齐。为 `DropFlagCount` 个标志生成 `alloca i1`，按[帧入口与帧内更新](../sema/flow.md#arch-sema-move-drop)发射初始写入。拥有形参绑定完成时写入其已分配标志，包括直接绑定到调用方地址的拥有槽。
   - 每次进入 `HirBlockStmt`，执行 `FlowAnalyzer` 前插的 `HirSetDropFlagStmt(Flag, false)`，包括循环内的嵌套块。条件临时的重置和置位见[清理条件](../hir/nodes.md#临时对象的清理条件)。
2. **结构化词法清理、5 步 `return`、`void` 自然落出与 `RollbackClassVptr`**：
   - 在各自清理边界逆序遍历 `StmtTemporaries` 和 `CondTemporaries`，与下述作用域动作共用[临时对象的清理条件](../hir/nodes.md#临时对象的清理条件)。
   - `HirReturnStmt` 按 [`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order) 和 [`TransferKind`](../hir/nodes.md#arch-hir-stmts)初始化[逻辑结果槽](#结果槽地址与对齐)。`DirectOrCopy` 按结果槽计划直接构造或执行选定的拷贝，`ImplicitMove` 转移值并清除源槽标志。随后发射语句临时清理与作用域退出链，最后按[返回分类](../hir/types.md#返回槽与物理返回方式)封送结果并执行 `ret`。
   - `void` 自然落出与显式返回共用包含 `ParamCleanupScope` 的退出链，随后发射 `ret void`。
   - `LexicalCleanupStack` 在生成 IR 时为当前词法路径上的每个作用域维护[登记前缀](../hir/nodes.md#arch-hir-stmts)。生成各分支时从同一外层前缀开始。`emitCleanupChain` 沿退出边从 `FromScope` 到 `StopBeforeScope` 之前生成清理，保留其他分支的游标。不同前缀先分别生成不同的清理动作，再共享相同的尾段和跳转目标。
   - 对槽位动作，按 [HIR 清理条件](../hir/nodes.md#临时对象的清理条件)生成可选的标志测试、清零及析构代码。若同时有标志和排除路径，把下标加载放在测试通过的基本块中。`Inactive` 不生成指令。对选中的 `DeferStmtBlock` 内联 `DeferBody`，退出时读取当前值。
   - `HirStmtKind::RollbackClassVptr` 是[独立语句](../hir/nodes.md#arch-hir-stmts)，在原语句位置生成首槽写入，不注册到 `LexicalCleanupStack`。
   - 按[析构层次边界](../../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate)结束旧派生视图的访问资格。基类清理内的有效分派须重新取表，不跨回退复用缓存的最派生表或接口入口。分别用类与接口形态在合法的基类析构路径核对实际分派。
3. **两阶段构造、`union` 构造/赋值与 `#[packed]` 未对齐访存**：
   - `HirHeapNewExpr` 与 `HirPlacementNewExpr` 按 [`mem-new-delete`](../../semantic/03-memory-and-ownership.md#mem-new-delete) 在实参求值前取得目标槽。`HirConstructExpr::IsRepeat` 由 `emitRepeatArray` 按[重复序列节点](../hir/nodes.md#重复序列的来源与目标槽)生成相应次数的操作，清理取自节点所属的登记位置。`IsElementDefault` 按[元素初始化子树](../hir/nodes.md#arch-hir-element-init)发射定长数组循环。其他构造进入 `emitConstructPlan`。完成主体后按[构造计划](../sema/flow.md#arch-sema-construction)独立消费 `InstallTargetVptr` 和 `InitHooksToRun`，先发射要求的虚表写入，再依次调用计划内的钩子。
   - 用户基类拷贝复用最终槽时按[两个完成点](../hir/nodes.md#两阶段构造计划constructplan)发射。不得为填补交接期间的访问空档提前写派生虚表。核对后续字段复制、最派生就绪和钩子入口的写表顺序。
   - 显式析构或手动移出后，按[槽位恢复](../../semantic/04-calls-and-lifecycle.md#drop-rebuild)和[借用有效期](../../semantic/03-memory-and-ownership.md#escape-lifetime)生成重建地址。仅定位时保留地址计算与转存，不对待建槽插入值加载、读表或初始化检查。
   - `ConstructInitKind::ActiveUnionField` 构造整个联合体时先用 `llvm.memset` 清零槽位，再写入指定字段。对已有联合体，[字段原地构造与更新](../../semantic/03-memory-and-ownership.md#mem-union-pod)分别在字段地址执行构造计划和普通赋值计划。按 [`mem-union-plain`](../../semantic/03-memory-and-ownership.md#mem-union-plain) 限定写入宽度为字段尺寸并保留尾部字节，对写入的内部填充字节发射 LLVM `freeze`。整值写入按完整尺寸复制表示，可能重叠时用 `llvm.memmove`。不生成活跃字段判别或联合体自动析构，右值转移按[联合体整值计划](../sema/types.md#arch-sema-nominal-hierarchy)处理。
   - **联合体回归检查**。在小端目标上分别关闭和开启优化，运行 [`readWord()` 与 `readMaterializedWord()`](../../semantic/03-memory-and-ownership.md#mem-union-plain)，逐一核对例中两个结果。另将未活跃字段的读取移入例中的 `comptime` 块，确认在编译期求值时报错。
   - 标量或可移动值的读取、首次写入和内置算术复合赋值均复用[结果槽地址与对齐](#结果槽地址与对齐)，包括向内嵌字段传递调用结果。
4. **结构化语句、表达式、转换、内建原语与赋值全集降低契约**：
   - **控制流与块表达式**：`HirBlockStmt::BreakTargetId != 0` 绑定独立块出口基本块承接块体 `comptime for` 的 `break`/`continue`；`HirSwitchStmt` 对整型/`char`/`bool`/`enum` 生成 LLVM `switch` + 闭区间分支链，对 `IsStringSwitch == true` 生成长度+`memcmp` 分派链；`HirShortCircuitLogicalExpr` 按短路分支求值，只在实际进入的分支发射对应的置位语句；[`HirConditionalExpr`](../hir/nodes.md#arch-hir-exprs) 按条件跳转，地点形式在合流块用 `phi` 选取地址（接口视图同时合并表指针），按该节点的对齐标记访存。值形式合并寄存器值或直接向同一目的槽构造。可写地点作为赋值目标时，在右侧求值前保存选中的地址，不重放条件或下标；按 [`HirStmtExpr` 节点契约](../hir/nodes.md#arch-hir-exprs)将结果目的槽传给 `ResultExpr` 的发射器，用 `LexicalCleanupStack` 管理块退出。
   - [条件结果的借用来源](../../semantic/03-memory-and-ownership.md#escape-lifetime)在形成 `phi` 前已逐分支检查。生成时保留对应的条件清理标志，只延续实际路径中仍需保留的宿主。不得用合流后的单一地址或零长度代替前端的来源核验。
   - **调用与分派全集**。`HirCallExpr` 按 [HIR 求值表](../hir/nodes.md#arch-hir-exprs)只执行一次各实参。已提升的尾参类型按 `VariadicEvalIndices` 传给 [`AbiLowering::lowerCallSignature`](abi.md#arch-codegen-abi)。从已绑定的值或槽取固定项与尾项，依据 `Fixed`、`VariadicMappings` 和 `VariadicAttrs` 封送并设置调用指令属性。按 `HirCallDispatchKind` 选定被调入口：① `DirectStatic` 直调目标函数；② `ClassVirtualSlot` / `InterfaceVirtualSlot` 按[有效表查找](#有效表查找)确定活虚槽或接口方法槽，接口分派使用[槽签名](abi.md#接口方法槽签名)封送接收者；③ `IndirectTwoSlotFunc` 在实参前求值并保留[被调槽](../hir/nodes.md#arch-hir-async)，最后一项绑定完成后再从[同一版函数值](../../semantic/04-calls-and-lifecycle.md#closure-fn-value)成对取 `storage` 地址（作为 `HasClosureEnvParam = true` 隐藏环境形参）与分派表指针，按[分派桩选择](#异步闭包分派桩)间接调用；④ `IndirectSingleSlotFuncPtr` 按[单槽函数指针调用](../../semantic/04-calls-and-lifecycle.md#closure-fn-value)在 `OrderedEvalArgs` 前保存 `IndirectCalleeOrReceiver` 的指针值，实参绑定后用同一值分支。空分支调用 `__ink_trap(NullFuncCall)`，非空分支通过该值间接调用（`HasClosureEnvParam = false`）；⑤ `CompilerIntrinsic` 走对应内建原语降低并处理[形参清理](#内建调用的形参清理)。
   - **所有权与地址**。`HirMoveSlotExpr` 按[移出路径与清理标志](../hir/nodes.md#临时对象的清理条件)更新状态。部分移出时使用 [`PartialMoveStep`](../hir/nodes.md#arch-hir-containers) 逐层访问。常量数组下标按 `uint64_t` 保存，动态下标从已求值槽读取。均以保留目标 `usize` 全部有效位的无符号值检查边界，成功后才生成 GEP。清理排除复用同一下标。
   - 发射 [`HirMovePlaceExpr`](../hir/nodes.md#arch-hir-exprs) 时，对 `PlaceExpr` 调用一次 `emitPlaceAddr`，按[源与目的地址的对齐](#结果槽地址与对齐)将完整表示按位转入结果，不改源槽 `DropFlag`。用局部数组的 `move(a[next()])` 核对下标只求值一次，越界检查先于搬移。原地重建该元素后正常退出，核对数组清理仍析构该项一次。
   - `HirBindRefExpr` 取地点地址。`HirExplicitDeinitExpr` 按[显式析构规则](../../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate)定位一次目标，不改 `DropFlag`。具体非类类型仅在非平凡时静态调用 `drop_in_place`，平凡类型保留定位副作用，省去资源清理指令。对 `class` 或接口视图按[有效表查找](#有效表查找)，类对象取 `live_vptr->drop_in_place`，非类视图取 `itable_ptr->drop_in_place`，禁止静态调用基类析构器；`HirMakeClosureExpr` 按捕获顺序就地构造匿名闭包槽（优先使用 `DestinationSlot` / `DestinationPlaceExpr`）；`HirArrayOrSliceIndexExpr` 对 `Unchecked` 直接计算地址，否则在[定位](../../semantic/03-memory-and-ownership.md#mem-raii-assign)处发射无符号边界比较，成功分支计算元素地址，失败分支进入 `HirTrapKind::BoundsCheck`；`HirSliceRangeExpr` 先检 `start <= end`（倒置或越界触发 `HirTrapKind::BoundsCheck` 陷阱）与无溢出闭区间上界（防止 `b == usize.MAX` 时 `b + 1` 回绕）。
   - 用 `f(replace(f))` 验证，令 `replace` 把堆捕获函数值换成无捕获函数值。关闭和开启优化时均只调用新入口，不读取已释放的旧环境。另将参数改为会挂起的表达式，恢复后仍读取当下的整对。分别将最后写入的目标换成同步任务工厂和异步闭包，核对只由实际目标准备环境。
   - **转换与陷阱全集**：
     - 数值与指针转换：`IntExtendOrTrunc`（按源符号性 `sext`/`zext`/`trunc`）、`IntToFloat`（`sitofp`/`uitofp`）、`FloatToIntSaturating`（目标精确宽度 `llvm.fptosi.sat.*` / `llvm.fptoui.sat.*`）、`FloatExtendOrTrunc`（`fpext`/`fptrunc`）、`BoolToInt`（`zext i1/i8`）、`CharToInt`（`zext`/`trunc`）、`U8ToChar`（`zext i8 to i32`）、`EnumToInt`（两步扩展/截断：先按 `EnumStorageType` 符号性升至 `EnumTagType`，再按 `EnumTagType` 符号性转至目标整型）、`BitCast`（同宽 `bitcast`）、`PtrBitCast`/`ExplicitConstCast`/`ImplicitAddConst`（LLVM 不透明 `ptr` 无操作或标量重解释）、`AddrToPtr`（`inttoptr`）。
     - [`PtrToAddr` 和 `ExtractPtrData`](../../semantic/02-types-and-conversions.md#type-builtin-compound) 共用数据地址提取。单槽操作数直接使用 `ptr`，接口指针用 `extractvalue` 取槽 0，两条路径都无需解引用或查表。`PtrToAddr` 对得到的 `ptr` 执行 `ptrtoint` 至目标 `usize`，`ExtractPtrData` 直接返回该 `ptr`，沿用 HIR 结果类型的只读性。
     - `ClassPtrOrRefUpcast` 复用零偏移地址。`ClassValueSliceCopy` 调用基类拷贝构造。`MakeInterfaceFatPtr`、`ParentInterfaceUpcast` 和 [`DynamicCastPtr`](../../semantic/02-types-and-conversions.md#conv-dyncast) 对指针先检查数据地址，空分支返回目标指针的 [`zeroinitializer`](../../semantic/02-types-and-conversions.md#conv-nullptr)，包括接口指针的两个槽。非空时按本节有效表查找取得当前类型及目标接口表，成功转换保留数据地址，动态匹配失败返回规范空值。
     - [`is` / `!is`](../../semantic/05-expressions-and-flow.md#op-type-test-is) 保留[静态降级](../sema/check.md#arch-sema-conversions)中的求值、清理及指针非空比较。`DynamicTypeTestIs` 的空指针分支产出 `false`，非空路径和动态转型共用匹配代码，按 `TestedTargetType` 比较完整类型键、沿 `direct_base_desc` 查基类或查目标接口。取反作用于合流后的结果。
     - [函数值](../../semantic/04-calls-and-lifecycle.md#closure-fn-value)先以 `zeroinitializer` 建立存储。`FuncNameToFuncValue` 和无捕获的 `EraseClosureToFuncValue` 仅写分派表指针，表内 `destroy_fn` 为空。`FuncPtrToFuncValue` 检查空入口并在失败时调用 `__ink_trap(NullFuncPtrToFunc)`，成功时将入口写入 `storage`，使用空销毁槽的转发分派表。有捕获的擦除按同一规则一次确定存储方式和可空销毁入口。用已经检查并取得的闭包环境初始化选定槽，不因擦除隐式移出来源左值。分派表按[函数值布局](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)填写，接管入口的生成见[异步闭包分派桩](#异步闭包分派桩)，仅在需要销毁入口时调用 `getOrEmitFuncDestroyThunk`。分别检查平凡内联、非平凡内联与堆环境的空槽、原址清理和释放次数。`ClosureToFuncPtr` 求值操作数后取得[单槽闭包转发桩](#单槽闭包转发桩)的地址。
     - 陷阱：[`HirCheckCastExpr`](../../semantic/02-types-and-conversions.md#conv-checkcast) 同型指针检查非空，多态转型检查上述匹配结果，失败调 `__ink_trap(CheckCastFailed)`，`HirTrapExpr` 直接调用 `__ink_trap(static_cast<std::uint32_t>(TrapKind))`（编码单一事实来源见 [`hir/nodes.md`](../hir/nodes.md#arch-hir-exprs)）。
   - **算术、赋值模式全集、字符串与其余 `HirIntrinsicKind`**：
     - 整数加/减/乘严格采用二补码回绕语义（**严禁发射 LLVM `nsw` / `nuw` 标志**）。
     - [整数除法与取余](../../semantic/02-types-and-conversions.md#arith-int-div-rem)及对应复合赋值先保存一次操作数。`rhs == 0` 分支调用 `__ink_trap(DivideByZero)`。有符号的 `(MIN, -1)` 分支直接产生商 `MIN` 或余数 0。其余路径才执行 `sdiv`、`srem`、`udiv` 或 `urem`，不得先执行再以 `select` 丢弃无效结果。覆盖全部定宽及指针宽度整型，比较优化前后、[编译期求值与运行期折叠](../../semantic/02-types-and-conversions.md#arith-comptime-vs-fold)的边界结果及除零处理。
     - [整数移位](../../semantic/02-types-and-conversions.md#arith-int-shift)及对应[复合赋值](../../semantic/05-expressions-and-flow.md#op-compound-assign)复用已求值的操作数。右操作数为有符号类型时，负值分支调用 [`__ink_trap(NegativeShift)`](../hir/nodes.md#arch-hir-exprs)。其余路径在右操作数原位宽上以 `icmp uge` 与左操作数位宽 `W` 比较。达到或超过 `W` 时，算术右移用 `ashr lhs, W - 1` 生成符号填充值，其余直接取零。仅在范围内的分支将移位量零扩展或截断至 `W` 位并执行 `shl`、`lshr` 或 `ashr`，不附加 `nsw`、`nuw` 或 `exact`。写回只在成功路径发生。对照编译期结果测试移位量 `W - 1`、`W` 和混合位宽表达式 `cast[u8](1) << cast[u64](256)`，另测动态负值的陷阱路径。
     - `HirUnaryArithExpr` 分别发射整数 `sub 0, x`（无 `nsw`）、浮点 `fneg`、按位取反 `xor x, -1` 与逻辑非 `xor b, 1`；浮点比较 `==`/`<`/`<=`/`>`/`>=` 发射有序比较 `fcmp oeq`/`olt`/`ole`/`ogt`/`oge`，`!=` 发射 `fcmp une`；
     - 按[流分析选定](../sema/flow.md#arch-sema-move-drop)的 `AssignmentPlan` 依次定位目标、求值右侧，每项仅在控制流到达时执行一次。把 [HIR 的选址](../hir/nodes.md#arch-hir-assign-result)下推到实际产生结果的分支，在就地构造或传入 `sret` 前用分支或 `select` 生成一个 [`ResultAddress`](#结果槽地址与对齐)。按需在合流处传递选址结果。按[赋值模式](../hir/nodes.md#arch-hir-assignment-plan)仅在可达写入点发射 `Init` 或更新树，已直接构造的路径跳过搬移。只有 `Init` 可执行 `ClassValueSliceCopy`。按[帧内规则](../sema/flow.md#2-赋值模式判定与-dropflag-按需分配)维护目标与临时清理标志。
     - `CopyAssign` / `MoveAssign` 传入目标与源的地址，派生来源保留完整对象，基类视图按布局投影。更新不插入目标的 `drop_in_place` 或 `vptr` 写入。`Elementwise` 按下标递增递归发射。`BuiltinCopy` / `BuiltinMove` 使用[内置写入](../../semantic/03-memory-and-ownership.md#mem-raii-assign)所需的资源操作，已交出的资源不得由右值再次释放。`TrivialBitwiseStore` 仅在可证明不重叠时用 `llvm.memcpy`，可能重叠时用安全的加载和存储或 `llvm.memmove`。`UnalignedPackedScalarOp` 使用 1 字节对齐。
     - [赋值协议](../../semantic/03-memory-and-ownership.md#mem-raii-assign)调用期间保持完整目标和受保护基类的存储及对象身份。不得以重新构造目标代替更新，也不能因完整对象存活就跨用户调用复用已被替换的子对象或资源。按[寿命检查边界](../../semantic/03-memory-and-ownership.md#escape-ub-contract)消费已通过检查的 HIR，不因后端推断了更多别名关系改变源程序诊断。
     - [匿名闭包](../../semantic/04-calls-and-lifecycle.md#closure-type-anon)的内置更新先在独立位置取得完整新环境。`BuiltinCopy` 依次拷贝值捕获并保留引用绑定，`BuiltinMove` 接管已取得的右值。随后按逆序清理旧捕获，交付整个新环境，撤销已交出槽的清理。禁止向旧引用的目标逐项赋值。以两个引用不同变量的同型闭包检查替换后的调用目标，并核对值捕获拷贝与析构计数。
     - **切片**。`ArrayToSliceView`、`HirSliceRangeExpr`、[`SliceFromRawParts` 与 `MutSliceFromRawParts`](../../semantic/02-types-and-conversions.md#type-builtin-compound) 在操作数求值、绑定及适用的范围检查后按结果长度分支。空分支用 `zeroinitializer` 构造[规范空切片](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)，不为尾片计算首元素地址。仅在非空分支组装 `{ptr, len}`，其中 `fromRawParts` 遇空指针调用 `__ink_trap(FromRawPartsNull)`。
     - **堆缓冲**。[`RawAlloc` / `RawFree`](../../semantic/03-memory-and-ownership.md#mem-new-delete) 和[`RawAllocArray` / `RawFreeArray`](../../std/memory.md#动态堆数组)分别承接原始缓冲和动态数组的存储操作。完成实参绑定后，零容量分配直接产生规范空切片，零长度释放直接返回，均不调用堆桥接或访问元素。两种非空分配先用目标宽度比较 `cap > isize.MAX / size(T)`，超限调用 `__ink_trap(OutOfMemory)`，否则才计算字节数并调用 `__ink_heap_alloc(bytes, align(T))`。两种非空释放用原始地址、请求字节数和对齐调用 `__ink_heap_free`。数组元素的构造和析构由 [`std.core` 的循环](../sema/session.md#arch-sema-core-items)执行，存储原语不重复处理。
     - [`TakeBufferElement`](../hir/nodes.md#arch-hir-exprs) 使用已证明的分配元素类型和原切片基址，按元素步幅计算下标对应的完整槽。定位后与 `HirMovePlaceExpr` 共用按位转移逻辑，不释放分配，也不读取基类大小作为步幅。由集合更新已初始化范围。以不可拷贝、可移动的非终类列表做删除与扩容，核对搬出前后相邻元素、存活数和最终析构次数。
     - 其余[内建原语](../hir/nodes.md#arch-hir-exprs)。`PtrAdd` 发射 `getelementptr inbounds T`、`PtrByteOffset` 发射 `getelementptr i8`、`PtrAlignUp` 按当前地址的低位求最小非负对齐增量，再从原指针按字节偏移，避免中间地址加 `align - 1` 回绕。两种[字节操作](../../std/core.md#指针运算)均保留分配来源与合法尾后位置，不能假设结果可解引用；`IndexUnchecked` 跳过越界检查直接 GEP；`CharFromU32` 校验 `v <= 0x10FFFF && !(v >= 0xD800 && v <= 0xDFFF)` 返回 `optional[char]`；[`Swap`](../../std/memory.md#槽位交换) 对同槽直接跳过，对不同槽无析构地交换完整表示，不对完整对象发出寿命终止标记或跨交换复用内联子对象的旧借用。`DefaultInitElement` 以当前元素地址为目的地发射 [`ElementInit`](../hir/nodes.md#arch-hir-element-init)，在循环体内完成本次清理。`CopyInitElement` 对当前元素执行已选的拷贝操作。内置 `string` 拼接（`+`、`+=`）、拷贝与堆串析构分别调用 `__ink_string_concat` / `__ink_string_copy` / `__ink_string_free`，`==`/`<`..`>=` 发射长度+`memcmp` UTF-8 字节比较；`FloatToString` 调用 `__ink_f32_to_string` / `__ink_f64_to_string`。
     - 按[内置拼接与比较](../../semantic/05-expressions-and-flow.md#op-builtin-eq-string)先保存左地点或右值宿主。右侧求值结束后才加载当前字符串或切片描述符，聚合比较仅在该项实际参与比较时读取。不得在右侧可能替换资源时提前缓存数据指针。以修改左串的右侧调用、首个分量已有差异的元组及右侧挂起后恢复三例验证读值时序。
     - `AtomicOp` 和 `MutexOp` 见 [`arch-codegen-atomics`](#arch-codegen-atomics)。
5. **运行期反射五句柄布局与全部 51 项方法降低（[`reflect-runtime`](../../semantic/10-reflection.md#reflect-runtime)）**：
   - `GlobalDataEmitter` 按[静态反射记录布局](abi.md#arch-codegen-reflection-records)创建只读记录和列表。句柄存储见[签名降低](abi.md#llvm-符号与签名降低)。
   - 类型名称只消费[统一名称格式化](../../semantic/10-reflection.md#reflect-type-name)已检查长度的结果。发射器不从符号名、类型键或别名重拼字符串。跨编译单元核对函数类型与扩展内局部类型的显示名，深层共享类型图超限时不得进入静态串发射。
   - `HirDynamicReflectQueryExpr`（`runtimeTypeOf`/`runtimeSizeOf`/`runtimeAlignOf`）按本节有效表查找，从当前虚表或接口表头读取 `rtti_ptr` / `size` / `align`；`HirIntrinsicKind::RuntimeReflectOp` 完整覆盖 [`HirRuntimeReflectOpKind`](../hir/nodes.md#arch-hir-exprs) 全部 51 项：
     - 属性与列表查询（含 `RuntimeTypeInfo` / `RuntimeFieldInfo` / `RuntimeMethodInfo` / `RuntimeVariantInfo` / `RuntimeTagInfo` 全部 getter 与 `tags()`）按同一布局计算器的字段偏移生成 GEP，列表加载句柄数组切片；
     - `TagName` 与 `TagRawData` 按[运行期查询](../../semantic/10-reflection.md#reflect-runtime-lookup)取声明短名和物化记录首址。无公开反射记录时仍须生成数据重定位。以别名挂载的泛型 Tag 核对原声明名，并核对匹配时地址与 `asPtr[T]()` 所指的记录一致，不能返回 `.inkmeta` 载荷地址。
     - `TypeInfoFindField` 在 `fields[]` 逆序按 UTF-8 名称扫描；`TypeInfoFindMethod` 在 `methods[]` 正序按 UTF-8 名称匹配首个条目；`TypeInfoFindMethodInInterface`（`findMethod[I](name)`）按名称与 `SourceIfaceKeyBytes == I.TypeKey` 精确匹配；`FindTag` / `TagAsPtr` 按 `RecordTypeKeyBytes == T.TypeKey` 精确匹配；
     - `FieldRawPtrConst` / `FieldRawPtrMut` 按 [`reflect-runtime-field`](../../semantic/10-reflection.md#reflect-runtime-field) 生成原始取址。`FieldGetPtr` / `FieldGetMutPtr` 消费[类型化取址计划](../sema/reflect.md#arch-sema-reflect-field-access)。必不匹配的合法实例在接收者与实参正常求值后返回目标指针的 `zeroinitializer`。仅对有可比较布局且字段类别和完整 `FieldTypeKeyBytes` 匹配的路径，生成 `EffectiveAlign` 与目标对齐常量的比较，不检查运行时地址低位。
     - 原始取址仅作字节偏移，不对传入基址或结果声明超出[原始访问前提](../../semantic/10-reflection.md#reflect-runtime-field)的对齐。类型化访问才使用查询宿主的对齐保证。嵌入打包外层的未对齐宿主地址不能作为合法类型化调用的空结果用例，声明对齐不足的字段在合法宿主上另测。
     - `HandleEqual` 按 [`reflect-identity`](../../semantic/10-reflection.md#reflect-identity) 生成比较。
6. **编译器合成桩与堆对象删除**
   - `HirExprKind::HeapDelete` 复用[堆对象删除](#堆对象删除)的析构和释放逻辑。
   - **`emitGlobalAllocatorBridge`**。仅在 `DefinedInCurrentPackage == true` 时在 `FunctionEmitter` 发射强符号 `__ink_heap_alloc(size, align)` 与 `__ink_heap_free(ptr, size, align)`。两项使用同一分配器身份和[运行时契约](#aot-运行时入口)，按[实际外链计划](driver.md#arch-codegen-link-symbols)核验。桥接入口只接收[非零请求](../../semantic/03-memory-and-ownership.md#mem-new-delete)，用户 `alloc` 返回空指针时调用 `__ink_trap(OutOfMemory)`。默认运行期分配器实现必须置于运行时静态库中**独立的目标文件归档成员**（兼顾 ELF 与 Windows COFF 强符号覆写而不触发重定义冲突）。
   - **`emitModuleDynamicGlobalInit`**。对 [`HirModule::dynamicInitEntries()`](../hir/nodes.md#arch-hir-containers) 非空的模块发射 `mangleModuleDynamicGlobalInit(M)`（`ExternalLinkage` + `HiddenVisibility`）。按[模块全序](../sema/emission.md#arch-sema-init-order)遍历已排好的记录，用 `(TargetDecl, InstanceKey)` 定位并执行 `DynamicGlobalInit`。仅在本次完成构造且 `NeedsExitDestructor` 为真时立即调用 `__ink_register_global_dtor(ptr @global, ptr @drop_in_place)`。
   - **`emitInstanceStartup`**。按[实例动作列表](../hir/nodes.md#arch-hir-containers)逐项保留已发射的钩子或为需动态初始化的辅助全局及[非泛型辅助类型的静态字段](../../semantic/01-basic-concepts.md#basic-global-init)发射独立 `DynamicGlobalInit` 入口，按[修饰名规则](../sema/types.md#arch-sema-mangler)与目标定义对应。动态入口只初始化本项，构造后的析构登记同上。动作由[全程序调度](../sema/emission.md#arch-sema-init-order)统一安排，不再从模块聚合入口调用。

### arch-codegen-atomics

**原子与锁的降低及验收** `[DONE]`

按 [HIR 子码和实参映射](../hir/nodes.md#原子操作子码)取出实参已求得的值。`AtomicOp` 使用 LLVM 的系统同步范围。`Load`、`Store` 发射 `load atomic`、`store atomic`，`Swap` 发射 `atomicrmw xchg`，`CompareExchange` 发射一次强 `cmpxchg`，把同一条指令结果中的成功位（索引 1）和旧值（索引 0）按 [HIR 结果类型](../hir/nodes.md#原子操作子码)构造元组，禁止再发射一次加载，`Fetch` 族发射对应的 `atomicrmw`。`Atomic[bool]` 的存储操作使用 `i8`，组装结果前把旧值还原为 Ink `bool`。原子访问的对齐和辅助调用见[目标辅助库](#目标辅助库)。

按 [`MemoryOrder`](../../std/memory.md#内存序与线程栅栏) 的变体身份选择 IR 序，不把枚举判别值直接强转为 LLVM 编号。`Relaxed` 对应 `monotonic`，`Consume` 和 `Acquire` 对应 `acquire`，`Release`、`AcqRel`、`SeqCst` 分别对应 `release`、`acq_rel`、`seq_cst`。`Fence` 在 `Relaxed` 时省去指令，保留实参求值与清理，其余发射相应的 `fence`。

常量序直接选择指令。动态序用 `switch` 分派到具有常量序的基本块，再合并结果和清理路径。比较交换按成功序和失败序分别分派，支持 `release acquire` 等组合。仅为[合法输入](../../std/memory.md#内存序与线程栅栏)构造原子指令，其余路径用 `unreachable` 终止。调用目标辅助库时同样要传递所选的序，不能退化为普通访存。

按[内存模型](../../semantic/01-basic-concepts.md#basic-memory-model)核对优化前后的读值来源，不凭推测值插入可被其他线程观察的写入。以两线程相互读取再写回的用例检查，禁止凭循环自身生成两边都未独立产生的值，单独保留有独立写值的对照。

`MutexOp` 由 `__ink_mutex_*` 目标适配器实现。内联存储同时容纳平台锁与[互斥契约](../../std/memory.md#互斥锁)所需的状态。按目标静态核对标准库声明和运行库实现的尺寸、对齐，不能仅核对原生锁对象。锁调用的同步属性须保留[内存模型](../../semantic/01-basic-concepts.md#basic-memory-model)要求的边。

- 初始化为空闲。适配器同步维护持有线程身份和已登记的阻塞等待者，持有标记使用持锁期间不被其他线程复用的身份。在尝试进入原生锁前检查同线程重入。`tryLock` 对已持有的锁立即返回假，不能依赖平台递归行为。阻塞式重入进入下述陷阱。
- 在可能阻塞前登记等待者，阻塞期间不持有保护记录的内部锁。取得原生锁后在同一状态更新中撤销等待并登记所有者，不能留出可被判为空闲的间隙。释放时先核对持有身份，原生解锁与清除所有者对其他状态操作表现为一次交接。移动守卫不改持有线程。
- 非持有线程释放、持有中或仍有等待者时销毁以及阻塞式重入，在执行违规的原生操作前调用 [`__ink_trap(ContractAssertion)`](#aot-运行时入口)。销毁仍要求调用方满足无并发访问的前提。验收使用独立进程覆盖上述违约，用受控的等待登记与交接测试验证内部状态，并验证同线程 `tryLock` 无值且不改变原守卫责任。

**回归**。枚举每个子码的合法序组合，对常量和带副作用的动态实参分别生成 IR 并运行 LLVM verifier，核对指令、双序位置及辅助调用。在执行测试中用计数器检查实参求值次数。单独检查无指令的栅栏分支。用宿主线程驱动编译出的 Ink 函数，覆盖锁交接、[发布序列](../../semantic/01-basic-concepts.md#basic-atomic-order)、[栅栏传值](../../semantic/01-basic-concepts.md#basic-atomic-fence)及[双写后读](../../semantic/01-basic-concepts.md#basic-atomic-sc)。只对禁止的结果断言失败，不要求特定硬件复现所有允许结果。

## AOT 运行时入口

[子项轮询和任务组的运行库钩子](../runtime/README.md#arch-runtime-groups)同样纳入本节的目标 ABI 分类与符号核验。[任务](abi.md#arch-codegen-task-abi)与[生成器](abi.md#arch-codegen-generator-abi)调度表的私有间接入口使用各自的物理签名，不查找同名外部符号。

下列 C11 声明定义 Ink 运行时的固定入口，按目标 C ABI 修饰名称并降低签名。目标相关的附加入口见[目标辅助库](#目标辅助库)。调用、桥接与[符号核验](driver.md#arch-codegen-link-symbols)共用相应名称和契约。`InkString` 对应 [`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi) 的双槽结构，通过指针和输出参数传递。以下是目标设计，现行 [`builtin.c`](../../../src/lib/runtime/builtin.c) 仅含 `identity` 占位桩。

```c
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct InkString
{
    const uint8_t* ptr;
    size_t tagged_len;
} InkString;

void* __ink_heap_alloc(size_t size, size_t align);
void __ink_heap_free(void* ptr, size_t size, size_t align);
_Noreturn void __ink_trap(uint32_t kind_code);
void __ink_register_global_dtor(void* obj, void (*drop_fn)(void*));

void __ink_string_concat(InkString* out, const InkString* lhs, const InkString* rhs);
void __ink_string_copy(InkString* out, const InkString* src);
void __ink_string_free(const InkString* s);
void __ink_f32_to_string(InkString* out, float value);
void __ink_f64_to_string(InkString* out, double value);

void __ink_mutex_init(void* raw_mutex);
void __ink_mutex_destroy(void* raw_mutex);
void __ink_mutex_lock(void* raw_mutex);
bool __ink_mutex_try_lock(void* raw_mutex);
void __ink_mutex_unlock(void* raw_mutex);
```

- `__ink_register_global_dtor` 将[静态登记](driver.md#arch-codegen-driver)和动态构造后登记的清理项提交到下述进程退出服务。`drop_fn` 是对应存储类型的完整原地清理入口，按需为内置类型和聚合生成相同签名的适配函数。
- `__ink_trap` 在受测进程按[测试进程事件](../toolchain/quality/testing.md#测试进程事件)报告实际原因码，再沿不可恢复路径终止。没有测试通道时不生成测试事件。事件发送失败也不得返回或转入正常退出。
- `__ink_string_concat` 在读取两侧 `InkString` 并去掉长度标记位后，按[内置字符串拼接](../../semantic/05-expressions-and-flow.md#op-builtin-eq-string)执行目标宽度的长度检查。失败调用 `__ink_trap(OutOfMemory)`。通过后才求长度和，按 `size_t` 计入哨兵字节，空结果沿用静态哨兵。`+=` 在结果准备好后才写回。
- 字符串和浮点格式化的堆字符串以 `__ink_heap_alloc(len + 1, 1)` 申请，带 `\0` 哨兵字节且 `tagged_len` 最高位为 `0`。`__ink_string_free` 看到最高位为 `1` 时直接返回，否则通过 `__ink_heap_free(ptr, len + 1, 1)` 向同一进程堆归还存储。

**进程退出服务**。每个进程运行环境只有一份清理栈和一个可同步访问的状态单元。普通 AOT 用既有登记入口接入，在首次需要时经 `atexit` 或 `__cxa_atexit` 挂接一次稳定回调。[受控装载](../toolchain/driver/linker.md#arch-driver-managed-loader)在首批启动前由宿主提供相同服务，登记入口、回调代码与状态单元均存活到宿主退出。追加批次只导入该服务，不能让可解除映射的运行库、包或各装载器分别注册回调。

1. 开放期间按[实际登记顺序](../../semantic/01-basic-concepts.md#basic-global-init)压栈，每项保存对象地址和清理入口。稳定回调与显式 `shutdown` 进入同一退出协调路径，受控环境先按装载协议停止新请求并等待静止。
2. 在同步边界内将开放态切换为排空中，冻结登记并由唯一执行者逐项弹出。每项先从栈中移除，再在锁外调用清理入口。排空期间拒绝装载变更，重入不得再启动一次排空或等待自身。其他退出请求须等待同一排空完成才能释放资源。保活执行所需的对象、映射、分配器和运行库。
3. 栈空且最后一次清理返回后，清除指向映射的引用并发布已排空状态，通知等待方。受控环境此时才可解除映射关联。晚到的宿主回调先检查稳定状态，已排空即返回，不再读取装载器或已释放的运行库。异常终止不启动本流程。
4. 分别以普通 AOT 正常返回、受控追加多批后自然退出、显式关闭两次再由原生入口返回验收。记录跨批登记及实际清理序列，核对每项一次。显式关闭后解除映射，再触发稳定回调，验证无间接跳入旧映射。

## 目标辅助库

`ink::hir` 的目标辅助入口表按平台和 ABI 提供原子操作与软件浮点等编译器辅助调用的全名、[物理契约](abi.md#目标-abi-分类结果)及提供库种类。表不依赖 LLVM。建立后端时，将表项与当前目标启用的 [LLVM 运行库调用](../../../src/third_party/llvm/llvm/include/llvm/IR/RuntimeLibcalls.td)和显式软件降低逐项核对。表中候选名不预留为外链名。只有实际保留的辅助引用按[固定入口](#aot-运行时入口)纳入核验。

1. 后端按生效目标、操作种类、位宽和地址实际保证的对齐选择指令或辅助调用。`AtomicOp` 将已知对齐写入 IR，由[目标合法化](../../../src/third_party/llvm/llvm/lib/CodeGen/AtomicExpandPass.cpp)选择内联指令、定宽调用或通用调用，不得为避免调用而抬高对齐。
2. 为每个发射单元单独跟踪辅助引用的来源。在 IR 层区分合法化插入的库函数与带[字面量前缀](abi.md#llvm-符号与签名降低)的显式声明。指令选择直接引入的辅助符号按目标库调用记录。在最终机器指令或重定位降为汇编符号前，根据仍被引用的 `GlobalValue` 或目标引入的外部符号操作数取得契约。对已消去的调用不记需求，禁止从目标文件的未定义名字反推来源。无法识别所需辅助调用或核实其 ABI 时，报 [`INK-G0001`](driver.md#arch-codegen-diagnostics) 并停止发射。
3. `BackendEmitter` 和启动桩发射器将实际引用作为 [`CompilerSupportRef`](../inkmeta/schema.md#arch-inkmeta-link) 交给[同名组核验](driver.md#arch-codegen-link-symbols)。[最终链接](../toolchain/driver/linker.md#严格链接执行时序)从已核验的引用取得提供库并去重，不假定宿主库或 Ink 堆运行时提供入口。

以缺少原生 64 位原子加载的 i386 为例，在后端输入中分别给 `i64` 加载标注 8 和 4 字节对齐，核对 `__atomic_load_8` 与 `__atomic_load` 的不同引用。用提供这两个入口的目标 `libatomic` 验证独立目标与归档成员都可在未手写 `-l` 时链接。再测缺库、缺单个入口及已内联且无其他辅助引用的输入。仅有同名显式导入时不产生辅助库需求。另加真正的辅助调用，检查兼容导入、错误签名及普通导出三种同名组。

## 函数发射接口

```cpp
namespace ink::codegen
{
    class LexicalCleanupStack final
    {
        public:
            explicit LexicalCleanupStack(const hir::HirFuncBody& Body);

            // 仅在构造 IR 时跟踪当前词法路径。
            void enterScope(hir::CleanupScopeId Scope);
            void recordDefer(hir::CleanupScopeId Scope, std::uint32_t ActionIndex);
            void leaveScope(hir::CleanupScopeId Scope);
            void emitCleanupChain(class FunctionEmitter& Emitter, llvm::IRBuilder<>& IrBuilder, hir::CleanupScopeId FromScope, hir::CleanupScopeId StopBeforeScope);

        private:
            const hir::HirFuncBody& Body;
            std::vector<std::size_t> DeferPrefixEnds; // 以作用域编号索引，表示词法清理前缀的终点
    };

    struct ResultAddress
    {
            llvm::Value* Address;
            llvm::Align GuaranteedAlign;
            llvm::Value* InterfaceTable = nullptr;
    };

    class FunctionEmitter final
    {
        public:
            FunctionEmitter(llvm::Module& LlvmMod, sema::SemaSession& Session, const sema::SymbolMangler& Mangler, AbiLowering& Abi, GlobalDataEmitter& Globals, std::span<const inkmeta::NativeProviderBinding> NativeImports);

            llvm::Function* getOrDeclareFunction(hir::DefId FuncDef, const hir::MonomorphKey* Instance, const hir::SemFuncSig& Sig, sema::MachineLinkageKind Linkage, std::uint32_t WrapLayerDepth = 0, hir::SynthLifecycleTag SynthTag = hir::SynthLifecycleTag::None, bool HasClosureEnvParam = false);
            bool emitFunctionBody(const hir::HirFuncBody& Body, sema::MachineLinkageKind Linkage);
            void emitModuleDynamicGlobalInit(const hir::HirModule& Module);
            void emitInstanceStartup(const hir::HirInstanceStartupPlan& Plan);
            void emitGlobalAllocatorBridge(const sema::ResolvedGlobalAllocator& Allocator);

            llvm::Function* getOrEmitDropInPlaceThunk(hir::TypeId Type, sema::MachineLinkageKind Linkage);
            llvm::Function* getOrEmitDeleteThunk(hir::TypeId Type, sema::MachineLinkageKind Linkage);
            llvm::Function* getOrEmitClosureEntry(const sema::EmittedClosureEntryPlan& Plan);
            llvm::Function* getOrEmitFuncInvokeThunk(sema::FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType, const hir::SemFuncSig& Sig, sema::MachineLinkageKind Linkage);
            llvm::Function* getOrEmitFuncTakeInvokeThunk(sema::FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType, const hir::SemFuncSig& Sig, sema::MachineLinkageKind Linkage);
            llvm::Function* getOrEmitFuncDestroyThunk(sema::FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType, const hir::SemFuncSig& Sig, sema::MachineLinkageKind Linkage);
            llvm::Function* getOrEmitInterfaceDefaultAdapter(hir::TypeId ImplType, hir::TypeId InterfaceType, hir::TypeId DefaultOriginInterface, hir::DefId MethodDef, sema::MachineLinkageKind Linkage);
            llvm::Function* getOrEmitInterfaceSlotAdapter(hir::TypeId ImplType, hir::TypeId InterfaceType, std::uint32_t InterfaceSlotIndex, sema::MachineLinkageKind Linkage);

        private:
            bool emitCoroutineBody(const hir::HirFuncBody& Body, sema::MachineLinkageKind Linkage);
            void allocateEntryFrameSlots(const hir::HirFuncBody& Body, llvm::IRBuilder<>& EntryBuilder);
            void emitBlock(const hir::HirBlockStmt* Block, llvm::IRBuilder<>& Builder, LexicalCleanupStack& Cleanups);
            void emitStmt(const hir::HirStmt* Stmt, llvm::IRBuilder<>& Builder, LexicalCleanupStack& Cleanups);
            void emitStmtTemporariesCleanup(std::span<const hir::StmtTemporaryCleanup> Temps, llvm::IRBuilder<>& Builder);
            ResultAddress emitPlaceAddr(const hir::HirExpr* PlaceExpr, llvm::IRBuilder<>& Builder);
            llvm::Value* emitRvalue(const hir::HirExpr* Expr, std::optional<ResultAddress> OptionalDestSlot, llvm::IRBuilder<>& Builder);
            void emitConstructPlan(const hir::ConstructPlan& Plan, std::span<const hir::HirExpr* const> OrderedArgs, std::span<const std::uint32_t> ParamMap, ResultAddress DestAddr, llvm::IRBuilder<>& Builder);
            void emitRepeatArray(const hir::HirConstructExpr& Expr, ResultAddress DestAddr, llvm::IRBuilder<>& Builder);

            llvm::Module& LlvmMod;
            sema::SemaSession& Session;
            const sema::SymbolMangler& Mangler;
            AbiLowering& Abi;
            GlobalDataEmitter& Globals;
            std::span<const inkmeta::NativeProviderBinding> NativeImports;
            std::vector<llvm::Value*> CurrentSlotAllocas;
            std::vector<llvm::Value*> CurrentDropFlagAllocas;
    };
} // namespace ink::codegen
```
