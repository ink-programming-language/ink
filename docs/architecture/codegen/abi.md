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

`Form` 决定 LLVM 类型形状。`Integer`、`Float` 取 `BitWidth`，`Pointer` 取目标指针，`Storage` 取 `StorageType` 的完整存储布局。`Array` 与 `Vector` 各用唯一的 `Elements[0]` 和正的 `ElementCount`，分别生成定长数组和定长向量。`Aggregate` 依次保存各结构体成员，`IsPacked` 区分打包与自然布局。无关的数值、标志、类型引用与序列分别保持零、假、无效与空。不得从两个分量类型相同推断数组。

直接传递的 C 聚合由目标分类器同时给出[字节映射](#ink-聚合物理分类)。拆成多项时各物理参数分别相对源对象定位。保留数组、向量或结构体形状时，映射按物理成员的目标偏移定位，整个物理项只保存一份映射，子类型不重复保存。返回拆分项以 `ReturnType.Elements` 的各项承载时在各项保存映射。当返回的物理项本身是数组或向量时整体记录，不在被重复的元素类型上存逐项区间。按展平路径取原字段偏移，不将省去的填充算成前一字段的一部分。两端以同一映射装拆，对照目标数据布局核对数组步幅、成员位置、对齐与占用区间。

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

**字节映射**。每个直接分量的 `PhysicalType::ObjectBytes` 按 `ObjectOffset` 递增记录非空区间，`ObjectOffset` 和 `ComponentOffset` 分别从对象与分量在目标内存中的低地址起算，长度为 `ByteCount`。两端都相邻的区间合并。先检查偏移加法溢出和两端边界，再核对每个值字节恰好映射一次且分量内不重叠。`AbiLowering` 按分量保留映射，封送和逆向重建均遵守[实际地址对齐](emit.md#结果槽地址与对齐)，不读普通填充，不做浮点数值转换。[C 聚合的直接映射](#目标-abi-分类结果)也用此格式。无需装拆的标量、间接项与占位项留空。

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

#### arch-codegen-task-abi

**协程句柄的调用契约与任务调度表**

`TargetAbiClassifier::classifyFixed` 在[逐项聚合分类](#ink-聚合物理分类)后检查完整签名。仅当 `AbiKind::Ink` 且[规范返回类型](../hir/types.md#arch-hir-types)为 `Task`、`Generator` 或 `AsyncGenerator` 实例时，把每个 `IndirectOwnedParamPtr` 改为 `IndirectTransferParamPtr`。物理参数仍为原对齐的单个裸 `ptr`，禁止附加 `byval`、`nocapture` 或等价的不逃逸假设。`IsAsync` 和 `IsGenerator` 不参与分类。普通实现、[协程工厂](emit.md#arch-codegen-async)、虚槽、`func` 与 `func_ptr` 使用同一判据，转发桩原样传递该地址。

- **交接前**。调用方在[绑定该实参](../../semantic/04-calls-and-lifecycle.md#call-arg-syntax)时按类型大小和对齐使用[堆入口](emit.md#aot-运行时入口)取得独立拥有槽，直接以该地址承接构造、拷贝或 `sret`。若构造期间或后续实参求值时挂起，沿用[待交接记录](../hir/nodes.md#arch-hir-async)。取消时只有本角色的 `ArgumentStorage` 发射堆释放。此时已执行对应的子项或整值清理，即使尚未完成任何子项也要释放一次。
- **进入调用**。撤销调用方的值与存储清理，随参数一并交出槽的存储责任。普通实现直绑形参槽，协程工厂将指针交给帧。清理拥有形参后用原地址、大小与对齐归还存储，移出或平凡析构只影响值清理。转发桩不得另行释放。
- **返回**。按[句柄布局](../../semantic/09-layout-and-ffi.md#layout-task)提供聚合分类的值区间和存储类型。正常的[返回分类](../hir/types.md#返回槽与物理返回方式)只作用于签名结果。任务的逻辑结果和[生成器元素](#arch-codegen-generator-abi)分别使用 `poll` 与 `resume` 的输出通道。

[异步闭包工厂](emit.md#arch-codegen-async)的隐藏 `ClosureEnvPtr` 指向[具体环境槽](../hir/nodes.md#arch-hir-async)。它沿用上面的保址交接与存储释放契约，不计入普通形参映射。直接调用由调用方准备此槽，擦除调用由[分派桩](emit.md#异步闭包分派桩)准备。工厂以声明身份和拥有槽判定交接，不从返回类型推断。同步闭包的隐藏指针仍为借用。

调度表由任务的提供方发射。下列 C11 声明只描述目标平台上的物理约定，字段布局与间接调用均使用[目标 C ABI](#llvm-符号与签名降低)，不将这些类型或符号导出为 Ink 的外部接口。

```c
#include <stdint.h>

typedef struct InkPollContext
{
    void* wake_token;
    void* owner;
    uint8_t cancel;
} InkPollContext;

typedef struct InkTaskDispatch
{
    uint8_t (*poll)(void* frame, const InkPollContext* context, void* out);
    void (*destroy)(void* frame);
} InkTaskDispatch;
```

`poll` 返回 `0`、`1`、`2` 分别编码 `Pending`、`Ready`、`Cancelled`。`cancel` 取 0 或 1，`wake_token` 是[执行器](../runtime/README.md#arch-runtime-task)借出的不透明通知句柄，`owner` 指向本次驱动的[任务组登记记录](../runtime/README.md#arch-runtime-groups)。`context` 与 `out` 仅本次调用有效。只有 `Ready` 路径交付结果。`destroy` 只接收未启动或终态的任务帧。任务所有者通过句柄调用两个非空入口。

`out` 按[任务类型实参](../../semantic/11-coroutines-and-async.md#async-task)选择，非空时指向调用方提供且满足该表示对齐要求的未初始化存储。

| 结果 | 输出存储 |
| --- | --- |
| `void` | `out` 为空 |
| 按值结果 | 完整值的存储布局 |
| 引用 | [引用表示](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)的存储。普通引用写目标地址，接口引用写数据地址及接口表指针，保持静态引用的只读性。`out` 本身指向这份表示，不能用被引用对象的地址代替 |

#### arch-codegen-generator-abi

**生成器调度表**

生成器使用[上述物理约定和上下文](#arch-codegen-task-abi)，由 `std.iter` 依据句柄的具体类型选择调用路径。`resume` 与任务的 `poll` 使用不同的状态编码。禁止把两个调度表互换。

```c
typedef struct InkGeneratorDispatch
{
    uint8_t (*resume)(void* frame, const InkPollContext* context, void* out);
    void (*destroy)(void* frame);
    void (*set_active)(void* frame, uint8_t active);
} InkGeneratorDispatch;
```

- [同步生成器](../../std/generator.md#同步生成器)传空 `context`。`resume` 只返回 `1`（`Yielded`）或 `3`（`Exhausted`）。[异步生成器](../../std/generator.md#异步生成器)传本次驱动上下文，还可返回 `0`（`Pending`）或 `2`（`Cancelled`）。
- `out` 仅供本次调用，指向按元素布局对齐的空槽。仅 `Yielded` 交付一个完整元素。`next` 的适配器按状态形成 `optional[T]`，区分空结果和取消。只有异步适配器用独立任务帧将这些状态转成任务的驱动结果。
- `set_active` 由生成器提供方实现。`active` 为 1 时取得该帧的取项权，0 时归还。可访问私有帧的入口负责读写初始为 0 的活动位，跨包取项方只经表调用。重复取得取项权和活动中销毁均进入 [`ContractAssertion`](../hir/nodes.md#arch-hir-exprs) 陷阱路径。
- `destroy` 检查活动位后，按未启动、产出后空闲或已终结三种状态处理。状态切换和归还时机见[取项适配器](emit.md#生成器与执行器的连接)。

#### LLVM 符号与签名降低

1. **AOT LLVM `"\01"` 字面量前缀封装（`formatAotLlvmGlobalName`）**
   - 仅消费[发射计划](../sema/emission.md#arch-sema-emission)中的函数与全局变量，以 [`SymbolMangler`](../sema/types.md#arch-sema-mangler) 的结果为候选名。本地定义经[本地名分配](driver.md#目标文件内的本地名字)确定实际拼写。[不透明声明](../../semantic/09-layout-and-ffi.md#ffi-link-symbol)只提供类型身份。
   - 仅当 AOT 后端在 `llvm::Module` 中为显式 `#[linkImport]` / `#[linkExport]` 实体创建 `llvm::Function` 或 `llvm::GlobalVariable` 时，调用 `formatAotLlvmGlobalName(MangledName, /*IsExplicitFfiSymbol=*/true)` 前置 LLVM 字面量前缀 `"\01"`，禁止 LLVM `Mangler` 对 `TargetContext::decorateExternalSymbol` 已修饰好的外部符号二次叠加 `_` / `@N` 或篡改 Ink ABI 裸符号。
2. **调用约定、存储类型与参数封送（`AbiLowering`）**
   - `lowerFunctionSignature` 将 `classifyFunctionSignature` 的[结果](#目标-abi-分类结果)映射为 `LoweredFuncAbi`，`HasSretParam` 取决于 `ReturnRole` 是否为 `IndirectSret`。分类器的返回判定与 [`hir::usesIndirectSretReturn`](../hir/types.md#返回槽与物理返回方式) 共用同一查询，定义和调用共用本会话的签名分类结果，缓存以有效目标、完整签名、入口种类、隐藏环境、已提升尾参类型和布局为依据，布局失效时同步失效。用同一函数的源码构建与跨包恢复结果核对物理签名，覆盖纯编译期、带初始化钩子、直接传递的聚合和 C 系边界。`Win32ParamStackBytes` 取该签名的[后缀字节数](../hir/types.md#装饰参数字节数)。
     - 间接返回映射为 `LoweredReturnRole::IndirectSret`。把被调方对返回存储要求的对齐写入 `SretPointer` 的 `ExplicitAlign`，定义与调用均携带一致的 `sret(T)` 和 `align` 属性。自定义 `__copy__` 与普通调用共用[结果槽传递](emit.md#结果槽地址与对齐)，不附加隐藏的对象状态。
     - [`CopyAssign` 与 `MoveAssign`](../hir/nodes.md#arch-hir-stmts) 静态分派，接收者和源参数均传引用地址。借用参数无按值副本或形参析构。
     - Ink ABI 的按值聚合形参（含按值接收者）按[聚合分类](#ink-聚合物理分类)封送。对 `IndirectOwnedParamPtr`，调用方直接以形参拥有槽作为初始化目的地，将槽地址传给被调方。这也适用于以 `sret` 调用或自定义拷贝初始化形参。`IndirectCallerCopyPtr` 传调用方副本的裸 `ptr`。两者均由被调方负责拥有槽析构。`IndirectTransferParamPtr` 按[参数交接](#arch-codegen-task-abi)处理。
   - **隐藏首部形参确定槽序（消除槽 0 冲突）**：当函数同时需要 `sret` 返回槽与闭包环境指针时，槽位顺序固定为：**`SretPointer` 恒居槽 0（附带 LLVM `sret(T)` 属性），`ClosureEnvPtr` 紧随其后（存在 `sret` 时居槽 1，否则居槽 0）**。Ink ABI 普通函数、静态方法、局部函数、无捕获闭包及 `func_ptr` 恒满足 `HasClosureEnvParam = false`；仅匿名有捕获闭包直接入口与双槽 [`func`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi) 分派表的各桩启用 `HasClosureEnvParam = true`。
   - **精确匹配 `LayoutTable` 的存储类型降低（`lowerStorageType`）**：绝不依赖 LLVM 默认结构体对齐猜算，保证任何类型的 LLVM 分配尺寸严格等于 `hir::TypeLayout::ByteSize`。独立分配的 `alloca` 与全局变量满足 `hir::TypeLayout::ByteAlign` 和适用的显式对齐要求。各次访存使用[地址本身能保证的对齐](emit.md#结果槽地址与对齐)（构建打包结构体 `<{ ... }>` 时，凡 `PadBytes == 0` 必须省略 `[0 x i8]` 零长填充项）：
     - 基础标量与单槽指针：`i8`/`u8`→`i8`、`i16`/`u16`→`i16`、`i32`/`u32`/`char`→`i32`、`i64`/`u64`→`i64`、`isize`/`usize`→目标指针宽度整型（`i32`/`i64`）、`f32`→`float`、`f64`→`double`、所有单槽指针（`*T`/`*const T`/`&T`/`&const T`/`func_ptr`/不透明指针）→LLVM 不透明 `ptr`；
     - `bool` 以 `i8` 存取，外部 C 系标量边界用 `i1`，转换时显式截断或零扩展。参数及返回的 LLVM 属性由后端按下述分类结果映射。
     - 空 `struct`（含 `#[align(16)] struct E {}`）、空 `tuple`、无捕获闭包、`array[T, 0]` 与 `union` 的普通存储视图均映射为精确字节数组 `[Layout.ByteSize x i8]`，数组步幅按该分配尺寸计算。全局定义使用[静态初始化类型规划](emit.md#arch-codegen-globals)承载重定位。
     - 含字段的 `struct` / `class`（含 `#[packed]` 与字段级 `#[align(N)]`）、非空 `tuple` 与有捕获匿名 `Closure` 统一降低为**带显式非零填充字段的打包 LLVM 结构体 `<{ ... }>`**（派生 `class` 以直接基类存储类型为首字段，仅当 `PadBytes > 0` 时插入 `[PadBytes x i8]`）；非空 `array[T, N]`（`N >= 1`）映射为 `[N x lowerStorageType(T)]`；
     - `enum`：仅当 `!Layout.EnumStorageType.valid()`（无 `#[tag]` 且无 `#[repr("C")]` 的空枚举）时映射为 `[1 x i8]`；只要存在 `EnumStorageType`（含带 `#[tag(Int)]` 或 `#[repr("C")]` 的空枚举，见 [`layout-enum-tag`](../../semantic/09-layout-and-ffi.md#layout-enum-tag)），一律映射为 `EnumStorageType` 对应整型；
     - 五种运行期反射句柄（`RuntimeTypeInfo`/`RuntimeFieldInfo`/`RuntimeMethodInfo`/`RuntimeVariantInfo`/`RuntimeTagInfo`）统一映射为单槽结构体 `{ ptr }`；`*Interface`/`&Interface`/`string`/`slice`/`mut_slice` 映射为双槽定长结构体；双槽 `func` 严格按 [`layout-pointer-abi`](../../semantic/09-layout-and-ffi.md#layout-pointer-abi) `{ storage, vtable_ptr }` 字段序映射为 **`<{ [InlineStorageBytes x i8], [PadBytes x i8]?, ptr }>`**（内联存储 `storage` 居偏移 `0`，对齐取 `max(align(data_ptr), align(fn_ptr))`，`PadBytes == 0` 时省略填充字段，`vtable_ptr` 居末槽）。
   - **外部 ABI 分类矩阵**。[`TargetAbiClassifier`](#目标-abi-分类结果) 按 [`TargetContext`](../sema/session.md#arch-sema-target) 的 `os()`、`arch()`、`abiEnvironment()` 选择分类规则，再按 [`ffi-abi`](../../semantic/09-layout-and-ffi.md#ffi-abi) 选择约定和变参能力。优先实现以下四组目标。[RISC-V 分类器](#arch-codegen-riscv-abi)就绪前，由[目标能力查询](../sema/session.md#arch-sema-target)拒绝相应外部 ABI，不能回退到宿主或近似架构。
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
     - **RISC-V** 见[标量扩展与聚合分类](#arch-codegen-riscv-abi)。
   - **调用点封送**。`TargetAbiClassifier::classifyCallSignature` 与 `classifyFunctionSignature` 共用 `classifyFixed`。固定参数分类始终读取签名的变参标记，与本次调用的尾项数量无关。前者保留固定部分分类结束时的 `ArgumentState`（含隐藏形参、寄存器占用、参数序号和栈位置），按 [`VariadicEvalIndices`](../hir/nodes.md#arch-hir-exprs) 对应的已[提升](../../semantic/09-layout-and-ffi.md#ffi-c-variadic)类型依次延续同一目标的变参分类。`AbiLowering::lowerCallSignature` 将每项映射为一条 `VariadicMappings`，按实际 LLVM 参数数追加 `VariadicAttrs`。`FirstLlvmArgIndex` 从整个调用的第零项计，调用方拷贝由 `IndirectCallerCopyPtr` 指定，`byval` 等由对应属性给出。直接与间接调用同路，零尾项返回空列表。物理尾参不进入 `LlvmFuncType` 的固定参数。

#### arch-codegen-riscv-abi

**RISC-V 外部 C ABI 的标量扩展、聚合分类与验收**

对通过 [FFI 校验](../sema/types.md#arch-sema-layout-ffi)的类型，`RiscV32` 的 ILP32、ILP32D 取 `XLEN = 32`，`RiscV64` 的 LP64、LP64D 取 `XLEN = 64`。浮点寄存器资格由 ABI 决定，不能只看 CPU 指令集。与固定版本 [Clang 的 RISC-V 目标分类](../../../src/third_party/llvm/clang/lib/CodeGen/Targets/RISCV.cpp)对照，不链接其私有实现。

对整型标量按实际位宽和符号性分类，枚举使用存储整型，变参使用提升后的类型。小于 `XLEN` 的有符号值用 `SignExt`，无符号值和 `bool` 用 `ZeroExt`，但 RV64 的 32 位无符号值也用 `SignExt`。位宽不小于 `XLEN` 时不加这两种属性。该规则不套用于聚合拆出的整数槽。参数用所引分类器的 `classifyArgumentType` 和 `extendType` 作回归对照，返回另核对 `classifyReturnType`。开启目标能力前，用 `bool`、窄枚举、最高位为 1 的 `u32` 及同宽有符号对照，核对四种 ABI 的声明、定义、直接与间接调用及返回属性。

1. 先用独立返回配额分类返回值，整型、硬浮点各最多两项。再按签名顺序分类参数，从八个通用寄存器开始，间接返回先占用 `a0`。ILP32D、LP64D 另有八个浮点参数寄存器。记入前面各标量和聚合的实际占用。
2. 对硬浮点 ABI 的返回值和固定形参，先尝试浮点分类。按目标 C 布局展平合格结构体，保留字段偏移。单个浮点、两个浮点、一个浮点与一个整数类分量（任意顺序）分别按分量取寄存器。浮点分量至多 64 位，整数类分量至多 `XLEN` 位。两类配额都足够才整体采用该分类，即使聚合总长超过 `2 × XLEN` 位。失败不扣除试探配额。联合体不按某个活跃字段展平。
3. 其余聚合及[变参尾项](../../semantic/09-layout-and-ffi.md#ffi-c-variadic)中的聚合走整数分类。至多 `XLEN` 位用一个 `XLEN` 位整数槽。超过 `XLEN` 且至多 `2 × XLEN` 位时，按 `2 × XLEN` 位对齐的用双宽整数，否则用两个 `XLEN` 整数组成的数组。更大者形参用 `IndirectCallerCopyPtr`，返回用 `IndirectSret`。按[调用点封送](#llvm-符号与签名降低)延续参数状态，核对变参对齐寄存器对和栈传边界。

用 [RV32 对照用例](../../../src/third_party/llvm/clang/test/CodeGen/RISCV/riscv32-abi.c)验证 `typedef struct { double a, b; } P;`。ILP32D 下 `P f(P)` 直接传两个 `double` 并直接返回。前置八个 `double` 形参后，`P` 改用副本指针，返回不变。切到 ILP32 后原签名改为隐藏返回槽与副本指针。再将第二个字段换成 `int`，分别耗尽通用、浮点配额，并将同一结构放到变参尾项。结合 [RV64 用例](../../../src/third_party/llvm/clang/test/CodeGen/RISCV/riscv64-abi.c)比较四种 ABI 的声明、直接与间接调用、返回及双向执行结果。

#### arch-codegen-reflection-records

**静态反射记录的目标布局**

[句柄](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)中的指针指向下表对应的只读记录。[语义计划](../sema/reflect.md#arch-sema-reflect-runtime)决定内容与顺序。发射器、查询方法和[跨包核验](../inkmeta/schema.md#arch-inkmeta-reflection)共用位于 `src/include/ink/hir/reflection_layout.h`、无后端依赖的目标布局计算器（`computeRttiRecordLayout` / `computeRuntimeStructLayout`），按字段顺序对齐各项至其目标自然对齐，记录对齐取各项最大值，尾部补齐至该对齐。按目标端序存取，逐项校验尺寸和偏移可表示。

键切片（`RttiKeySlice`）采用 `{ data: *const u8, len: usize, hash: u64 }` 三槽紧凑布局以加速运行期等值快路径；布尔标志组分别压缩至单字节位图 `Flags: u8`（`RttiFieldFlagBit`：`IsPublic`/`IsConst`/`IsMutable`/`IsPacked`/`IsRef`；`RttiMethodFlagBit`：`IsPublic`/`IsStatic`/`IsVirtual`）；枚举存储符号性使用单字节三态 `TagStorageSignedState`（`0=None`、`1=Unsigned`、`2=Signed`）。

| 实体 | 目标字段顺序 |
| --- | --- |
| 类型（`RttiTypeMeta`） | 规范名（`string`）、种类（`i32`）、尺寸（`usize`）、对齐（`usize`）、可空直属基类（`*const RttiTypeMeta`）、直接接口列表（`ptr` + `usize`）、全部接口列表（`ptr` + `usize`）、字段列表（`ptr` + `usize`）、方法列表（`ptr` + `usize`）、枚举存储符号性三态（`u8`）、变体列表（`ptr` + `usize`）、Tag 列表（`ptr` + `usize`）、完整类型键（`RttiKeySlice`） |
| 字段（`RttiFieldMeta`） | 名称（`string`）、偏移（`usize`）、尺寸（`usize`）、有效对齐（`usize`）、可空字段类型（`*const RttiTypeMeta`）、位图标志（`u8`）、Tag 列表（`ptr` + `usize`）、查询宿主键（`RttiKeySlice`）、声明宿主键（`RttiKeySlice`）、字段类型键（`RttiKeySlice`） |
| 方法（`RttiMethodMeta`） | 可空来源接口（`*const RttiTypeMeta`）、名称（`string`）、位图标志（`u8`）、形参项数（`usize`）、Tag 列表（`ptr` + `usize`）、查询宿主键（`RttiKeySlice`）、声明身份键（`RttiKeySlice`）、来源接口键（`RttiKeySlice`） |
| 变体（`RttiVariantMeta`） | 名称（`string`）、符号性（`u8`）、`i64` 判别值、`u64` 判别值、Tag 列表（`ptr` + `usize`）、枚举类型键（`RttiKeySlice`） |
| Tag（`RttiTagMeta`） | 名称（`string`）、可空记录类型（`*const RttiTypeMeta`）、只读数据指针（`*const u8`）、目标完整身份键（`RttiKeySlice`）、挂载目标种类（`u8`）、记录类型键（`RttiKeySlice`）、同型挂载序号（`i32`） |

名称用静态 `string`，各键用 `RttiKeySlice` 保存完整字节及 64 位摘要，未指定来源接口时键为空。尺寸、偏移、对齐和形参项数与[查询签名](../../semantic/10-reflection.md#reflect-runtime)同宽。同型挂载序号取 `TypeOccurrence`，与计划同宽。可空类型用指向类型记录的数据指针，无反射记录时写空。Tag 数据按实际属性记录类型对齐并由重定位指向。

先为所有实体建立地址稳定的记录壳，再填引用。各列表另建连续的对应句柄数组，以该数组构造只读切片。禁止将可变长度的记录序列解释为句柄数组。按 [`reflect-identity`](../../semantic/10-reflection.md#reflect-identity) 比较完整身份。跨编译单元测试同一宿主的不同地址、两个同型 Tag、基类未开放反射及空列表。这些字段是编译器内部的目标投影，不向源程序开放 C++ 容器、会话编号或目标偏移。跨包读取前须通过[表 ABI 兼容检查](../inkmeta/schema.md#arch-inkmeta-reuse)。本节的记录布局与字段解释受[表头 ABI 版本](../../semantic/09-layout-and-ffi.md#layout-pointer-abi)约束。调整此投影时一并核对版本，即使句柄大小与函数调用分类不变。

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
        IndirectTransferParamPtr,    // 经调用交出保址形参的存储责任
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
                Array,
                Aggregate,
                Storage,
            };

            Kind Form = Kind::Void;
            std::uint32_t BitWidth = 0;
            std::uint64_t ElementCount = 0;
            bool IsPacked = false;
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
            std::vector<std::vector<hir::PhysicalByteRange>> ComponentBytes; // 按物理分量保存装拆映射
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
