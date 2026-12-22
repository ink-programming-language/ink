# `ink::codegen` 全局数据发射与结构化函数体降低

- **源码路径**：`src/include/ink/codegen/`（`global_data_emitter.h`、`function_emitter.h`、`lexical_cleanup_stack.h`）、`src/lib/codegen/`
- **关联规范**：[`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)、[`layout-type-desc`](../../semantic/09-layout-and-ffi.md#layout-type-desc)、[`layout-packed`](../../semantic/09-layout-and-ffi.md#layout-packed)、[`drop-raii-aggregate`](../../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate)、[`place-const-value`](../../semantic/03-memory-and-ownership.md#place-const-value)、[`reflect-runtime`](../../semantic/10-reflection.md#reflect-runtime)

---

### arch-codegen-globals

**静态存储、虚表、反射元数据与 `linkonce_odr` 发射（`GlobalDataEmitter`）** `[DONE]`

`GlobalDataEmitter` 消费 [`SemaSession::constValPool`](../sema/session.md#arch-sema-session)、[`RuntimeReflectPlan`](../sema/reflect.md#arch-sema-reflect-runtime) 与 [`sema::SymbolMangler`](../sema/types.md#arch-sema-mangler)（显式 FFI 符号再经 [`formatAotLlvmGlobalName`](abi.md#arch-codegen-abi) 封装 `"\01"`）。在封口后的发射列表上分两遍处理相互引用的全局变量、静态字符串、虚表、接口表、`TypeDesc` 与反射元数据。

1. **先定初始化类型，再建符号壳**。`planInitializerType` 沿[物化常量](../sema/comptime.md#arch-sema-materialize)递归规划 LLVM 类型，只看符号引用的存储类型，不追入被引用的定义。普通节点采用 [`lowerStorageType`](abi.md#arch-codegen-abi)。含重定位的 `union` 使用活跃字段的初始化类型与显式尾部字节组成打包结构体，指针叶保留为 `ptr`。嵌套聚合递归替换相应成员，数组各项活跃字段不同时按固定步幅展开为打包结构体。逐层核对分配尺寸、字段偏移与 `LayoutTable` 一致，按目标对齐及显式对齐设置全局符号。运行期读写继续用普通存储视图。
2. **回填初始化器**。`finalizePendingGlobalInitializers` 遍历已建壳的定义，调用 `lowerMaterializedConst` 按对应初始化类型填充内容。用 LLVM 指针常量及带偏移的 `ConstantExpr::getGetElementPtr` 表达重定位，联合体未占用字节显式写零，不拆分符号地址为整数字节。无捕获闭包形成的单槽函数指针重定位到[单槽闭包转发桩](#单槽闭包转发桩)。浮点位模式沿用[物化结果](../../semantic/08-comptime-and-metaprog.md#ct-materialize)。例如 16 字节联合体的首字段为 64 位目标上的指针并处于活跃状态时，可发射 `<{ ptr @g, [8 x i8] zeroinitializer }>`。

**符号壳的链接与 DSO 可见性属性**。建壳时统一采用[本地名分配结果](driver.md#目标文件内的本地名字)。`LocalInternal`、`ExternalStrong`、`ExternalDecl`、`AvailableExternally` 依次对应 `InternalLinkage`、`ExternalLinkage` 定义、`ExternalLinkage` 声明和 `AvailableExternallyLinkage`。`LinkOnceOdr` 使用 `LinkOnceODRLinkage`，ELF 附规范组名的 COMDAT，COFF 组名取全局符号自身修饰名，Mach-O 不附 COMDAT。在 ELF / Mach-O 共享库（DSO）下，被提升为 `ExternalStrong` 的包内私有辅助符号、模块 `#[init]` 钩子与模块动态全局初始化入口均设置 `GlobalValue::HiddenVisibility`（防动态符号抢占与导出表污染），仅 `#[linkExport]` 与对外公开符号保持 `DefaultVisibility`。该可见性设置的兼容范围见[动态库的外部接口](../../semantic/09-layout-and-ffi.md#ffi-library-boundary)。Windows COFF 跨 DLL 导入导出边界按目标选项设置 `DLLImportStorageClass` / `DLLExportStorageClass`。允许链接器合并前须通过[程序级校验](driver.md#arch-codegen-driver)。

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

**跨包与启动桩所需定义的保留**。在[单包优化](driver.md#arch-codegen-driver)前，按本代待发布的[启动清单](../inkmeta/schema.md#arch-inkmeta-module-init)收集最终启动桩将引用的符号，包含独立的 `MangledActionSymbol` 和每条静态退出登记的 `StorageSymbol`、`DropSymbol`。一并收集[闭包入口计划](../sema/emission.md#闭包入口的可达性)中 `RetainForExternalUse` 为真的原调用体。将本模块中可被优化删除的对应定义去重后加入 `llvm.compiler.used`，保持既定链接属性。只有声明的外部引用不在本模块补定义。用泛型静态字段 `static var s: string = "";` 测试两个包均无本地引用时的优化产物，核对各自目标文件符号表中仍有存储及清理入口，最终合并后只登记一次。

```cpp
namespace ink::codegen
{
    class GlobalDataEmitter final
    {
        public:
            GlobalDataEmitter(llvm::Module& LlvmMod, sema::SemaSession& Session, const sema::RuntimeReflectPlan& ReflectPlan, const sema::SymbolMangler& Mangler, AbiLowering& Abi);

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
2. 完成原地析构后以保存的地址、尺寸和对齐调用 `__ink_heap_free`。平凡析构可省去清理调用，仍须释放。析构会[回退虚表指针](../hir/nodes.md#arch-hir-stmts)，禁止在析构后从对象重读表头。

**删槽评估，未采用**。在独立原型中从有效表预取 `size`、`align` 和 `drop_in_place`，直接复用上述逻辑。与保留入口的方案用相同目标、优化级别和分配器比较表及代码总字节数、删除耗时、额外加载和寄存器溢出。覆盖空指针、基类指向更大或更高对齐的派生对象、经接口删除类和具有平凡或非平凡析构的值类型。核对析构次序、分配与释放参数以及恰好一次释放。取得测量结果并安排表 ABI 版本升级前保留现有槽位。

## 内建调用的形参清理

对按普通调用规则绑定实参、由发射器内联实现的 `CompilerIntrinsic`，在实参绑定完成后建立等价于被调方 `ParamCleanupScope` 的清理边界。使用绑定后的拥有槽，按[正常退出顺序](../../semantic/04-calls-and-lifecycle.md#drop-order)生成清理。所有正常出口包括提前命中与空结果，都先完成结果写入，再经清理块将控制权交还调用方。调用方不重复清理已转交的槽。具有专用转移操作的原语按其 HIR 计划更新移出状态。

例如[反射查询](../../semantic/10-reflection.md#reflect-runtime) `findField`、`findMethod` 和 `findMethod[I]` 扫描时借用已绑定的 `name`，离开时对该形参调用一次 [`__ink_string_free`](#aot-运行时入口)。用堆字符串分别测试命中与未命中。传入 `move(s)` 时检查原缓冲在返回前仅释放一次。传入可拷贝的 `s` 时仅释放形参副本，原串仍可读取并在自身退出时释放。

## 核心降低规则

1. **入口栈帧分配、间接槽直绑与循环重入重置**：按[函数体内的源码起源](../hir/nodes.md#arch-hir-origin)分别取得槽与清理动作的调试位置。在 `entry` 基本块遍历 `HirFuncBody::LocalSlots`。
   - 对逻辑结果槽 `LocalSlotKind::SretTarget`，按[物理签名](abi.md#arch-codegen-abi)的 `HasSretParam` 决定是否直绑。为真时与 `LoweredParamRole::IndirectOwnedParamPtr` 对应的形参槽一样，将各自传入的 `llvm::Argument*` 直接写入 `CurrentSlotAllocas[Slot]`，不另建副本。直接返回时按[返回槽与对齐](#结果槽地址与对齐)在函数内准备结果。
   - 其余局部与值形参槽按 `LayoutTable` 给出的对齐建立 `alloca`。对直接传递的 Ink 聚合，按[分量字节映射](abi.md#ink-聚合物理分类)还原到同一形参槽，不逐分量构造或析构。对 `IndirectByValPtr`，入口从传入地址复制到形参槽，源按 `ExplicitAlign`，目的按形参槽分配对齐。为 `DropFlagCount` 个标志生成 `alloca i1`，按[帧入口与帧内更新](../sema/flow.md#arch-sema-move-drop)发射初始写入。拥有形参绑定完成时写入其已分配标志，包括直接绑定到调用方地址的拥有槽。
   - 每次进入 `HirBlockStmt`，执行 `FlowAnalyzer` 前插的 `HirSetDropFlagStmt(Flag, false)`，包括循环内的嵌套块。条件临时的重置和置位见[清理条件](../hir/nodes.md#临时对象的清理条件)。
2. **结构化词法清理、5 步 `return`、`void` 自然落出与 `RollbackClassVptr`**：
   - 在各自清理边界逆序遍历 `StmtTemporaries` 和 `CondTemporaries`，与下述作用域动作共用[临时对象的清理条件](../hir/nodes.md#临时对象的清理条件)。
   - `HirReturnStmt` 按 [`drop-order`](../../semantic/04-calls-and-lifecycle.md#drop-order) 和 [`TransferKind`](../hir/nodes.md#arch-hir-stmts)初始化[逻辑结果槽](#结果槽地址与对齐)。`DirectOrCopy` 按结果槽计划直接构造或执行选定的拷贝，`ImplicitMove` 转移值并清除源槽标志。随后发射语句临时清理与作用域退出链，最后按[返回分类](../hir/types.md#返回槽与物理返回方式)封送结果并执行 `ret`。
   - `void` 自然落出与显式返回共用包含 `ParamCleanupScope` 的退出链，随后发射 `ret void`。
   - `LexicalCleanupStack` 在生成 IR 时为当前词法路径上的每个作用域维护[登记前缀](../hir/nodes.md#arch-hir-stmts)。生成各分支时从同一外层前缀开始。`emitCleanupChain` 沿退出边从 `FromScope` 到 `StopBeforeScope` 之前生成清理，保留其他分支的游标。不同前缀先分别生成不同的清理动作，再共享相同的尾段和跳转目标。
   - 对槽位动作，按 [HIR 清理条件](../hir/nodes.md#临时对象的清理条件)生成可选的标志测试、清零及析构代码。若同时有标志和排除路径，把下标加载放在测试通过的基本块中。`Inactive` 不生成指令。对选中的 `DeferStmtBlock` 内联 `DeferBody`，退出时读取当前值。
   - `HirStmtKind::RollbackClassVptr` 是[独立语句](../hir/nodes.md#arch-hir-stmts)，在原语句位置生成首槽写入，不注册到 `LexicalCleanupStack`。
3. **两阶段构造、`union` 构造/赋值与 `#[packed]` 未对齐访存**：
   - `HirHeapNewExpr` 与 `HirPlacementNewExpr` 按 [`mem-new-delete`](../../semantic/03-memory-and-ownership.md#mem-new-delete) 在实参求值前取得目标槽。`HirConstructExpr::IsRepeat` 由 `emitRepeatArray` 按[重复序列节点](../hir/nodes.md#重复序列的来源与目标槽)生成相应次数的操作，清理取自节点所属的登记位置。`IsElementDefault` 按[元素初始化子树](../hir/nodes.md#arch-hir-element-init)发射定长数组循环。其他构造进入 `emitConstructPlan`。完成主体后按[构造计划](../sema/flow.md#arch-sema-construction)独立消费 `InstallTargetVptr` 和 `InitHooksToRun`，先发射要求的虚表写入，再依次调用计划内的钩子。
   - `ConstructInitKind::ActiveUnionField` 构造整个联合体时先用 `llvm.memset` 清零槽位，再写入指定字段。对已有联合体，[字段原地构造与更新](../../semantic/03-memory-and-ownership.md#mem-union-pod)分别在字段地址执行构造计划和普通赋值计划。按 [`mem-union-plain`](../../semantic/03-memory-and-ownership.md#mem-union-plain) 限定写入宽度为字段尺寸并保留尾部字节，对写入的内部填充字节发射 LLVM `freeze`。整值写入按完整尺寸复制表示，可能重叠时用 `llvm.memmove`。不生成活跃字段判别或联合体自动析构，右值转移按[联合体整值计划](../sema/types.md#arch-sema-nominal-hierarchy)处理。
   - **联合体回归检查**。在小端目标上分别关闭和开启优化，运行 [`readWord()` 与 `readMaterializedWord()`](../../semantic/03-memory-and-ownership.md#mem-union-plain)，逐一核对例中两个结果。另将未活跃字段的读取移入例中的 `comptime` 块，确认在编译期求值时报错。
   - 标量或可移动值的读取、首次写入和内置算术复合赋值均复用[结果槽地址与对齐](#结果槽地址与对齐)，包括向内嵌字段传递调用结果。
4. **结构化语句、表达式、转换、内建原语与赋值全集降低契约**：
   - **控制流与块表达式**：`HirBlockStmt::BreakTargetId != 0` 绑定独立块出口基本块承接块体 `comptime for` 的 `break`/`continue`；`HirSwitchStmt` 对整型/`char`/`bool`/`enum` 生成 LLVM `switch` + 闭区间分支链，对 `IsStringSwitch == true` 生成长度+`memcmp` 分派链；`HirShortCircuitLogicalExpr` 按短路分支求值，只在实际进入的分支发射对应的置位语句；[`HirConditionalExpr`](../hir/nodes.md#arch-hir-exprs) 按条件跳转，地点形式在合流块用 `phi` 选取地址（接口视图同时合并表指针），按该节点的对齐标记访存。值形式合并寄存器值或直接向同一目的槽构造。可写地点作为赋值目标时，在右侧求值前保存选中的地址，不重放条件或下标；`HirStmtExpr` 按序执行 `Block` → 求值 `ResultExpr` 写结果 → 再清理 `Block` 作用域。
   - **调用与分派全集**。`HirCallExpr` 按 [HIR 求值表](../hir/nodes.md#arch-hir-exprs)只执行一次各实参。已提升的尾参类型按 `VariadicEvalIndices` 传给 [`AbiLowering::lowerCallSignature`](abi.md#arch-codegen-abi)。从已绑定的值或槽取固定项与尾项，依据 `Fixed`、`VariadicMappings` 和 `VariadicAttrs` 封送并设置调用指令属性。按 `HirCallDispatchKind` 选定被调入口：① `DirectStatic` 直调目标函数；② `ClassVirtualSlot` / `InterfaceVirtualSlot` 按[有效表查找](#有效表查找)确定活虚槽或接口方法槽，接口分派使用[槽签名](abi.md#接口方法槽签名)封送接收者；③ `IndirectTwoSlotFunc` 从双槽 `func` 取 `storage` 地址（作为 `HasClosureEnvParam = true` 隐藏环境形参）与 `vtable_ptr->invoker_fn` 间接调用；④ `IndirectSingleSlotFuncPtr` 按[单槽函数指针调用](../../semantic/04-calls-and-lifecycle.md#closure-fn-value)在 `OrderedEvalArgs` 前保存 `IndirectCalleeOrReceiver` 的指针值，实参绑定后用同一值分支。空分支调用 `__ink_trap(NullFuncCall)`，非空分支通过该值间接调用（`HasClosureEnvParam = false`）；⑤ `CompilerIntrinsic` 走对应内建原语降低并处理[形参清理](#内建调用的形参清理)。
   - **所有权与地址**。`HirMoveSlotExpr` 整槽移出按[流分析计划](../sema/flow.md#arch-sema-move-drop)更新标志。部分移出保留宿主标志，使用 [`PartialMoveStep`](../hir/nodes.md#arch-hir-containers) 逐层访问。常量数组下标按 `uint64_t` 保存，动态下标从已求值槽读取。均以保留目标 `usize` 全部有效位的无符号值检查边界，成功后才生成 GEP。清理排除复用同一下标。`HirBindRefExpr` 取地点地址。`HirPtrTakeExpr` 按位读出且不改 `DropFlag`；`HirExplicitDeinitExpr` 按[显式析构规则](../../semantic/04-calls-and-lifecycle.md#drop-raii-aggregate)定位一次目标，不改 `DropFlag`。具体非类类型仅在非平凡时静态调用 `drop_in_place`，平凡类型保留定位副作用，省去资源清理指令。对 `class` 或接口视图按[有效表查找](#有效表查找)，类对象取 `live_vptr->drop_in_place`，非类视图取 `itable_ptr->drop_in_place`，禁止静态调用基类析构器；`HirMakeClosureExpr` 按捕获顺序就地构造匿名闭包槽（优先使用 `DestinationSlot` / `DestinationPlaceExpr`）；`HirArrayOrSliceIndexExpr` 对 `Unchecked` 直接计算地址，否则在[定位](../../semantic/03-memory-and-ownership.md#mem-raii-assign)处发射无符号边界比较，成功分支计算元素地址，失败分支进入 `HirTrapKind::BoundsCheck`；`HirSliceRangeExpr` 先检 `start <= end`（倒置或越界触发 `HirTrapKind::BoundsCheck` 陷阱）与无溢出闭区间上界（防止 `b == usize.MAX` 时 `b + 1` 回绕）。
   - **转换与陷阱全集**：
     - 数值与指针转换：`IntExtendOrTrunc`（按源符号性 `sext`/`zext`/`trunc`）、`IntToFloat`（`sitofp`/`uitofp`）、`FloatToIntSaturating`（目标精确宽度 `llvm.fptosi.sat.*` / `llvm.fptoui.sat.*`）、`FloatExtendOrTrunc`（`fpext`/`fptrunc`）、`BoolToInt`（`zext i1/i8`）、`CharToInt`（`zext`/`trunc`）、`U8ToChar`（`zext i8 to i32`）、`EnumToInt`（两步扩展/截断：先按 `EnumStorageType` 符号性升至 `EnumTagType`，再按 `EnumTagType` 符号性转至目标整型）、`BitCast`（同宽 `bitcast`）、`PtrBitCast`/`ExplicitConstCast`/`ImplicitAddConst`（LLVM 不透明 `ptr` 无操作或标量重解释）、`AddrToPtr`（`inttoptr`）。
     - [`PtrToAddr` 和 `ExtractPtrData`](../../semantic/02-types-and-conversions.md#type-builtin-compound) 共用数据地址提取。单槽操作数直接使用 `ptr`，接口指针用 `extractvalue` 取槽 0，两条路径都无需解引用或查表。`PtrToAddr` 对得到的 `ptr` 执行 `ptrtoint` 至目标 `usize`，`ExtractPtrData` 直接返回该 `ptr`，沿用 HIR 结果类型的只读性。
     - `ClassPtrOrRefUpcast` 复用零偏移地址。`ClassValueSliceCopy` 调用基类拷贝构造。`MakeInterfaceFatPtr`、`ParentInterfaceUpcast` 和 [`DynamicCastPtr`](../../semantic/02-types-and-conversions.md#conv-dyncast) 对指针先检查数据地址，空分支返回目标指针的 [`zeroinitializer`](../../semantic/02-types-and-conversions.md#conv-nullptr)，包括接口指针的两个槽。非空时按本节有效表查找取得当前类型及目标接口表，成功转换保留数据地址，动态匹配失败返回规范空值。
     - [`is` / `!is`](../../semantic/05-expressions-and-flow.md#op-type-test-is) 保留[静态降级](../sema/check.md#arch-sema-conversions)中的求值、清理及指针非空比较。`DynamicTypeTestIs` 的空指针分支产出 `false`，非空路径和动态转型共用匹配代码，按 `TestedTargetType` 比较完整类型键、沿 `direct_base_desc` 查基类或查目标接口。取反作用于合流后的结果。
     - [函数值](../../semantic/04-calls-and-lifecycle.md#closure-fn-value)先以 `zeroinitializer` 建立存储。`FuncNameToFuncValue` 和无捕获的 `EraseClosureToFuncValue` 仅写分派表指针，表内 `destroy_fn` 为空。`FuncPtrToFuncValue` 检查空入口并在失败时调用 `__ink_trap(NullFuncPtrToFunc)`，成功时将入口写入 `storage`，使用空销毁槽的转发分派表。有捕获擦除按尺寸与对齐选内联或堆路径并安装相应销毁入口。`ClosureToFuncPtr` 求值操作数后取得[单槽闭包转发桩](#单槽闭包转发桩)的地址。
     - 陷阱：[`HirCheckCastExpr`](../../semantic/02-types-and-conversions.md#conv-checkcast) 同型指针检查非空，多态转型检查上述匹配结果，失败调 `__ink_trap(CheckCastFailed)`，`HirTrapExpr` 直接调用 `__ink_trap(static_cast<std::uint32_t>(TrapKind))`（编码单一事实来源见 [`hir/nodes.md`](../hir/nodes.md#arch-hir-exprs)）。
   - **算术、赋值模式全集、字符串与其余 `HirIntrinsicKind`**：
     - 整数加/减/乘严格采用二补码回绕语义（**严禁发射 LLVM `nsw` / `nuw` 标志**）。
     - [整数除法与取余](../../semantic/02-types-and-conversions.md#arith-int-div-rem)及对应复合赋值先保存一次操作数。`rhs == 0` 分支调用 `__ink_trap(DivideByZero)`。有符号的 `(MIN, -1)` 分支直接产生商 `MIN` 或余数 0。其余路径才执行 `sdiv`、`srem`、`udiv` 或 `urem`，不得先执行再以 `select` 丢弃无效结果。覆盖全部定宽及指针宽度整型，比较优化前后、[编译期求值与运行期折叠](../../semantic/02-types-and-conversions.md#arith-comptime-vs-fold)的边界结果及除零处理。
     - 混合位宽移位先将右操作数按左操作数位宽掩码 `rhs & (W - 1)` 再裁剪/扩展；`HirUnaryArithExpr` 分别发射整数 `sub 0, x`（无 `nsw`）、浮点 `fneg`、按位取反 `xor x, -1` 与逻辑非 `xor b, 1`；浮点比较 `==`/`<`/`<=`/`>`/`>=` 发射有序比较 `fcmp oeq`/`olt`/`ole`/`ogt`/`oge`，`!=` 发射 `fcmp une`；
     - 按[流分析选定](../sema/flow.md#arch-sema-move-drop)的 `AssignmentPlan` 各求值一次目标和右侧。把 [HIR 的选址](../hir/nodes.md#arch-hir-assign-result)下推到实际产生结果的分支，在就地构造或传入 `sret` 前用分支或 `select` 生成一个 [`ResultAddress`](#结果槽地址与对齐)。按需在合流处传递选址结果。写入时按计划发射 `Init` 或更新树，已直接构造的路径跳过搬移。只有 `Init` 可执行 `ClassValueSliceCopy`。按[帧内规则](../sema/flow.md#2-赋值模式判定与-dropflag-按需分配)维护目标与临时清理标志。
     - `CopyAssign` / `MoveAssign` 传入目标与源的地址，派生来源保留完整对象，基类视图按布局投影。更新不插入目标的 `drop_in_place` 或 `vptr` 写入。`Elementwise` 按下标递增递归发射。`BuiltinCopy` / `BuiltinMove` 使用[内置写入](../../semantic/03-memory-and-ownership.md#mem-raii-assign)所需的资源操作，已交出的资源不得由右值再次释放。`TrivialBitwiseStore` 仅在可证明不重叠时用 `llvm.memcpy`，可能重叠时用安全的加载和存储或 `llvm.memmove`。`UnalignedPackedScalarOp` 使用 1 字节对齐。
     - **切片**。`ArrayToSliceView`、`HirSliceRangeExpr`、[`SliceFromRawParts` 与 `MutSliceFromRawParts`](../../semantic/02-types-and-conversions.md#type-builtin-compound) 在操作数求值、绑定及适用的范围检查后按结果长度分支。空分支用 `zeroinitializer` 构造[规范空切片](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)，不为尾片计算首元素地址。仅在非空分支组装 `{ptr, len}`，其中 `fromRawParts` 遇空指针调用 `__ink_trap(FromRawPartsNull)`。
     - **堆缓冲**。[`RawAlloc` / `RawFree`](../../semantic/03-memory-and-ownership.md#mem-new-delete) 和[`RawAllocArray` / `RawFreeArray`](../../std/memory.md#动态堆数组)分别承接原始缓冲和动态数组的存储操作。完成实参绑定后，零容量分配直接产生规范空切片，零长度释放直接返回，均不调用堆桥接或访问元素。两种非空分配先用目标宽度比较 `cap > isize.MAX / size(T)`，超限调用 `__ink_trap(OutOfMemory)`，否则才计算字节数并调用 `__ink_heap_alloc(bytes, align(T))`。两种非空释放用原始地址、请求字节数和对齐调用 `__ink_heap_free`。数组元素的构造和析构由 [`std.core` 的循环](../sema/session.md#arch-sema-core-items)执行，存储原语不重复处理。
     - 其余[内建原语](../hir/nodes.md#arch-hir-exprs)。`PtrAdd` 发射 `getelementptr inbounds T`、`PtrByteOffset` 发射 `getelementptr i8`、`PtrAlignUp` 发射无符号向上对齐掩码运算；`IndexUnchecked` 跳过越界检查直接 GEP；`CharFromU32` 校验 `v <= 0x10FFFF && !(v >= 0xD800 && v <= 0xDFFF)` 返回 `optional[char]`；`Swap` 执行无析构按位交换。`DefaultInitElement` 以当前元素地址为目的地发射 [`ElementInit`](../hir/nodes.md#arch-hir-element-init)，在循环体内完成本次清理。`CopyInitElement` 对当前元素执行已选的拷贝操作。内置 `string` 拼接（`+`、`+=`）、拷贝与堆串析构分别调用 `__ink_string_concat` / `__ink_string_copy` / `__ink_string_free`，`==`/`<`..`>=` 发射长度+`memcmp` UTF-8 字节比较；`FloatToString` 调用 `__ink_f32_to_string` / `__ink_f64_to_string`。
     - `AtomicOp` 按 [`HirAtomicOpKind`](../hir/nodes.md#原子操作子码) 穷举选择指令，不另编号。读写用 `load atomic` / `store atomic`，`Swap` 用 `atomicrmw xchg`，`CompareExchange` 用强 `cmpxchg` 并提取成功位，其余 `Fetch` 操作用对应的 `atomicrmw`，`Fence` 对应 `fence`。`Atomic[bool]` 的存储操作使用 `i8`。对齐与辅助调用见[目标辅助库](#目标辅助库)。内存序留待[并发内存模型](../../semantic/01-basic-concepts.md#basic-exec-order)确定。
     - `MutexOp` 降级为 `__ink_mutex_*` 运行时原语（`Mutex` 的目标平台内联存储尺寸与对齐由 `std.concurrency` 与 `src/lib/runtime/` 按目标 OS 静态匹配固定，如 Linux `pthread_mutex_t`、Windows `SRWLOCK` / `CRITICAL_SECTION`、macOS `os_unfair_lock` / `pthread_mutex_t`）。
5. **运行期反射五句柄布局与全部 51 项方法降低（[`reflect-runtime`](../../semantic/10-reflection.md#reflect-runtime)）**：
   - `RuntimeTypeInfo`、`RuntimeFieldInfo`、`RuntimeMethodInfo`、`RuntimeVariantInfo`、`RuntimeTagInfo` 统一降级为单槽只读元数据指针结构体 `{ ptr }`，指向 `GlobalDataEmitter` 发射的对应只读结构体节。
   - `HirDynamicReflectQueryExpr`（`runtimeTypeOf`/`runtimeSizeOf`/`runtimeAlignOf`）按本节有效表查找，从当前虚表或接口表头读取 `rtti_ptr` / `size` / `align`；`HirIntrinsicKind::RuntimeReflectOp` 完整覆盖 [`HirRuntimeReflectOpKind`](../hir/nodes.md#arch-hir-exprs) 全部 51 项：
     - 属性与列表查询（含 `RuntimeTypeInfo` / `RuntimeFieldInfo` / `RuntimeMethodInfo` / `RuntimeVariantInfo` / `RuntimeTagInfo` 全部 getter 与 `tags()`）直接从只读元数据指针 GEP 加载；
     - `TypeInfoFindField` 在 `fields[]` 逆序按 UTF-8 名称扫描；`TypeInfoFindMethod` 在 `methods[]` 正序按 UTF-8 名称匹配首个条目；`TypeInfoFindMethodInInterface`（`findMethod[I](name)`）按名称与 `SourceIfaceKeyBytes == I.TypeKey` 精确匹配；`FindTag` / `TagAsPtr` 按 `RecordTypeKeyBytes == T.TypeKey` 精确匹配；
     - `FieldRawPtrConst` / `FieldRawPtrMut` 按 [`reflect-runtime-field`](../../semantic/10-reflection.md#reflect-runtime-field) 生成原始取址。`FieldGetPtr` / `FieldGetMutPtr` 消费[类型化取址计划](../sema/reflect.md#arch-sema-reflect-field-access)。必不匹配的合法实例在接收者与实参正常求值后返回目标指针的 `zeroinitializer`。仅对有可比较布局且字段类别和完整 `FieldTypeKeyBytes` 匹配的路径，生成 `EffectiveAlign` 与目标对齐常量的比较，不检查运行时地址低位。
     - `HandleEqual` 比较五种句柄各自内嵌的规范身份键（不比内存指针地址）。
6. **编译器合成桩与堆对象删除**
   - `HirExprKind::HeapDelete` 复用[堆对象删除](#堆对象删除)的析构和释放逻辑。
   - **`emitGlobalAllocatorBridge`**。仅在 `DefinedInCurrentPackage == true` 时在 `FunctionEmitter` 发射强符号 `__ink_heap_alloc(size, align)` 与 `__ink_heap_free(ptr, size, align)`。两项使用同一分配器身份和[运行时契约](#aot-运行时入口)，按[实际外链计划](driver.md#arch-codegen-link-symbols)核验。桥接入口只接收[非零请求](../../semantic/03-memory-and-ownership.md#mem-new-delete)，用户 `alloc` 返回空指针时调用 `__ink_trap(OutOfMemory)`。默认运行期分配器实现必须置于运行时静态库中**独立的目标文件归档成员**（兼顾 ELF 与 Windows COFF 强符号覆写而不触发重定义冲突）。
   - **`emitModuleDynamicGlobalInit`**。对 [`HirModule::dynamicInitEntries()`](../hir/nodes.md#arch-hir-containers) 非空的模块发射 `mangleModuleDynamicGlobalInit(M)`（`ExternalLinkage` + `HiddenVisibility`）。按[模块全序](../sema/emission.md#arch-sema-init-order)遍历已排好的记录，用 `(TargetDecl, InstanceKey)` 定位并执行 `DynamicGlobalInit`。仅在本次完成构造且 `NeedsExitDestructor` 为真时立即调用 `__ink_register_global_dtor(ptr @global, ptr @drop_in_place)`。
   - **`emitInstanceStartup`**。按[实例动作列表](../hir/nodes.md#arch-hir-containers)逐项保留已发射的钩子或为需动态初始化的辅助全局及[非泛型辅助类型的静态字段](../../semantic/01-basic-concepts.md#basic-global-init)发射独立 `DynamicGlobalInit` 入口，按[修饰名规则](../sema/types.md#arch-sema-mangler)与目标定义对应。动态入口只初始化本项，构造后的析构登记同上。动作由[全程序调度](../sema/emission.md#arch-sema-init-order)统一安排，不再从模块聚合入口调用。

## AOT 运行时入口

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

- `__ink_register_global_dtor` 将[静态登记](driver.md#arch-codegen-driver)和动态构造后登记的清理项压入同一份 LIFO 栈，挂接 `atexit` / `__cxa_atexit`。`drop_fn` 是对应存储类型的完整原地清理入口，按需为内置类型和聚合生成相同签名的适配函数。
- `__ink_string_concat` 在读取两侧 `InkString` 并去掉长度标记位后，按[内置字符串拼接](../../semantic/05-expressions-and-flow.md#op-builtin-eq-string)执行目标宽度的长度检查。失败调用 `__ink_trap(OutOfMemory)`。通过后才求长度和，按 `size_t` 计入哨兵字节，空结果沿用静态哨兵。`+=` 在结果准备好后才写回。
- 字符串和浮点格式化的堆字符串以 `__ink_heap_alloc(len + 1, 1)` 申请，带 `\0` 哨兵字节且 `tagged_len` 最高位为 `0`。`__ink_string_free` 看到最高位为 `1` 时直接返回，否则通过 `__ink_heap_free(ptr, len + 1, 1)` 向同一进程堆归还存储。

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
            FunctionEmitter(llvm::Module& LlvmMod, sema::SemaSession& Session, const sema::SymbolMangler& Mangler, AbiLowering& Abi, GlobalDataEmitter& Globals);

            llvm::Function* getOrDeclareFunction(hir::DefId FuncDef, const hir::MonomorphKey* Instance, const hir::SemFuncSig& Sig, sema::MachineLinkageKind Linkage, std::uint32_t WrapLayerDepth = 0, hir::SynthLifecycleTag SynthTag = hir::SynthLifecycleTag::None, bool HasClosureEnvParam = false);
            bool emitFunctionBody(const hir::HirFuncBody& Body, sema::MachineLinkageKind Linkage);
            void emitModuleDynamicGlobalInit(const hir::HirModule& Module);
            void emitInstanceStartup(const hir::HirInstanceStartupPlan& Plan);
            void emitGlobalAllocatorBridge(const sema::ResolvedGlobalAllocator& Allocator);

            llvm::Function* getOrEmitDropInPlaceThunk(hir::TypeId Type, sema::MachineLinkageKind Linkage);
            llvm::Function* getOrEmitDeleteThunk(hir::TypeId Type, sema::MachineLinkageKind Linkage);
            llvm::Function* getOrEmitClosureEntry(const sema::EmittedClosureEntryPlan& Plan);
            llvm::Function* getOrEmitFuncInvokeThunk(sema::FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType, const hir::SemFuncSig& Sig, sema::MachineLinkageKind Linkage);
            llvm::Function* getOrEmitFuncDestroyThunk(sema::FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType, const hir::SemFuncSig& Sig, sema::MachineLinkageKind Linkage);
            llvm::Function* getOrEmitInterfaceDefaultAdapter(hir::TypeId ImplType, hir::TypeId InterfaceType, hir::TypeId DefaultOriginInterface, hir::DefId MethodDef, sema::MachineLinkageKind Linkage);
            llvm::Function* getOrEmitInterfaceSlotAdapter(hir::TypeId ImplType, hir::TypeId InterfaceType, std::uint32_t InterfaceSlotIndex, sema::MachineLinkageKind Linkage);

        private:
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
            std::vector<llvm::Value*> CurrentSlotAllocas;
            std::vector<llvm::Value*> CurrentDropFlagAllocas;
    };
} // namespace ink::codegen
```
