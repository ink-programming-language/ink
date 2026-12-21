# VM 模块链接器

`src/include/ink/backend/vm/linker/module_linker.h` 提供 `ModuleLinker::link()`，输入多个只读 `MachineModule`，输出一个独立拥有全部节点的 `MachineModule`。第一版支持强定义、Local/External 链接属性、统一符号声明、外部导入符号推导、符号种类检查和深克隆。

```cpp
std::array<const MachineModule *, 2> Inputs{&First, &Second};
auto Linked = ModuleLinker::link(Inputs, Diagnostics, OutputName);
```

返回值为 `std::unique_ptr<MachineModule>`，调用方必须传入 `const core::DiagnosticEngine &Diagnostics`。成功后可立即销毁所有输入；失败由链接器内部报告 `VMModuleLinkFailed`，返回 nullptr，不修改输入，也不返回部分模块。该诊断为普通错误，不使用异常或强制终止。输出名由调用方指定，默认匿名。空输入产生空模块。链接器保留输入顺序及函数、全局变量内部的创建顺序；只读与可写全局变量共用插入顺序，相同输入重复链接会产生相同的文本结果。

## 符号定义与声明

函数和全局变量共用一个 VM 链接名命名域，通过创建接口的 Linkage 参数指定 `MachineSymbolLinkage`：

- `Local` 是默认值，只能由原模块内的名称引用解析到。不同输入模块可以有同名 Local 定义；输出时为 Local 定义生成无冲突名称，同时重写其所属输入中的符号引用。匿名 Local 节点可保留，但无法通过名称引用。
- `External` 是跨模块可见的强定义，要求非空名称；全部输入中同名 External 定义最多一个，不按输入顺序选择胜者。
- `MachineModule::declareSymbol(Name, Kind, IsConstant)` 记录符号声明，Kind 为 `Function` 或 `GlobalVariable`。全局变量通过 IsConstant 属性区分只读和可写；全局声明与定义的常量属性必须精确一致，函数声明不能标记为常量。重复的兼容声明允许存在。声明优先绑定本模块的同名定义或其他输入中的同名 External 定义；没有适用定义的声明作为待加载解析的外部符号保留。声明本身不占用函数体或数据存储，也不能用空函数或零大小数据代替。

模块内同名定义被拒绝，函数和全局之间也不能重名。声明可与本模块的 Local 或 External 定义同名，但种类与常量属性必须匹配。本模块的 Local 定义优先于其他输入中的同名 External 定义；其他模块的 Local 定义不能满足本模块的声明。

所有输入定义会先被收集，再处理声明和指令引用，因此解析支持前向引用和模块间循环引用。引用本模块定义或跨模块 External 定义时，不要求预先建立声明；声明用于约束目标种类和常量属性。符号引用在解析阶段按原输入模块的作用域绑定；一个输入中未被 VM 定义满足的声明不会成为其他输入可见的定义，也不会覆盖其他输入的同名 Local 绑定。

指令中的符号必须绑定到可见的 VM 定义或该输入显式记录的符号声明；没有声明也没有定义的符号引用仍然报错。链接成功后，已经绑定 VM 定义的声明被移除，其余声明合并后保留在输出的 `SymbolDeclarations` 中，表示待加载绑定的外部符号。未使用的未定义声明同样保留；输出再次参与链接时仍可由新的 VM 定义满足。

直接调用的符号 `ImmediateOperand` 按原输入模块作用域解析，addend 必须为零。`Calli` 可绑定同模块 Local 函数、跨模块 External 函数或显式函数声明；数据目标被拒绝。未由本次输入定义满足的函数声明可以在加载时绑定到其他 Ink 库或 Native stub，链接器不提前选择调用方式。

数值 `Calli` 目标不参与符号绑定，保留完整 u64 地址位模式。`Callm` 的 `AddressOperand` 定位保存完整函数地址的内存，其中符号按普通地址规则绑定，不将指针槽误认成直接函数目标。链接器不检查内存中的实际指针值，也不校验完整参数和返回值 ABI。

## 外部导入符号

导入候选由 `ImportSymbols = SymbolDeclarations - (Functions + Globals)` 推导，这里的定义包含本模块定义和全部输入中可见的 External 定义。未满足的声明既可能来自其他 Ink 库，也可能来自 Native；函数和数据共用声明集合。

`MachineSymbolDeclaration` 统一保存 `Name`、`Kind` 和 `IsConstant`。同一个 `Name` 同时用于指令引用和宿主查找，不提供独立的宿主名称或别名映射。Kind 保留函数与数据的区别，供逻辑链接检查调用目标；IsConstant 保留全局数据的只读属性。

各输入通过 `declareSymbol` 记录自己引用的未定义符号。兼容的同名声明会合并为一个外部符号；同名声明的种类或常量属性不一致时会报错。若本次链接存在可见的同名 VM 定义，则检查声明与定义的一致性并绑定定义，不再生成对应外部导入。不同名称表示不同外部符号，不因其他信息合并。

输出保留合并后的未定义声明及逻辑符号引用。发射器从声明与定义的差集构建 `ImportSymbols`，被使用的外部符号按名称进入 `DynamicImportSymbols`，未使用声明不占导入项。链接器不解析运行时地址，也不生成地址重定位或导出表。

## 深克隆与执行镜像边界

链接分为 `resolveLinkSymbols → cloneLinkedModule` 两个阶段。符号解析器先检查输入、收集全部定义，再绑定统一声明并合并尚未定义的外部符号，随后按原模块作用域绑定指令引用，最后分配 Local 输出名称，避免生成名称捕获原本未定义的引用。`LinkBindings` 只保存输入作用域到 SymbolId 的绑定及唯一符号记录，不保存输入模块列表，也不承担节点复制；其内部存储仅由解析器修改，消费者只读查询输出名称和唯一符号记录。定义目标借用输入节点，未定义声明按值保存；绑定记录仅在本次 link 调用内部使用。只有绑定完整有效后才创建输出模块，克隆阶段不再执行符号解析。

克隆阶段创建新函数和全部新基本块，再通过旧基本块对象到新基本块对象的映射重建指令。前向、后向和自跳转均保留目标身份；匿名或重名的基本块不依靠名称匹配。输出的 parent 指针和跳转目标只指向输出对象。

全局变量保留声明大小、初始化字节、重定位列表、对齐、常量属性和插入顺序，未初始化尾部不展开为宿主缓冲区。全局变量中的 `MachineGlobalRelocation` 按原输入模块作用域绑定可见的 VM 定义（函数或全局）或显式声明，并在克隆时随 Local 重命名改写目标符号名称、完整保留 `i64` addend。各函数保留栈槽顺序、大小、对齐以及已布局或未布局状态。符号内存地址和符号立即数都会改写名称，包括直接调用目标与间接调用的指针槽地址。普通地址和立即数的 `i64` addend 完整保留，不因指令位宽截断；直接调用符号的 addend 必须为零。

函数结构校验由内部 `visitFunctionReferences` 遍历负责，检查基本块和指令归属、寄存器和分支目标；遇到符号操作数时，在该操作数的语义位置调用符号解析器。结构校验与名字绑定在同一遍历中按语义顺序处理。指令遍历和重建通过统一的指令 visitor 与 `tryCloneInstruction` 操作数改写接口分发，避免链接器再次维护一套 opcode switch。操作数按目标、来源等语义顺序处理；一旦某个操作数失败，就停止处理该指令剩余操作数，链接调用只报告首个错误。

局部名称改写先在 LinkBindings 中记录原模块的符号绑定，再为 Local 符号生成无冲突输出名称。克隆阶段的操作数改写重载从绑定结果查询目标输出名称，构造新的 AddressOperand 或符号 ImmediateOperand；基本块操作数通过块映射重建，最后由 MachineInstructionBuilder 插入输出指令。调用复用同一套操作数改写接口，数值目标保持原始位模式。源节点及源操作数保持原值，没有通过原位修改输入实现链接。

链接器不决定最终代码或数据地址，不计算基本块跳转的 PC 相对位移，也不选择镜像入口。这些工作由后续发射器完成，链接流水线为：

```text
MachineModule × N → ModuleLinker → MachineModule
```

当前支持直接调用的函数种类检查、间接调用指针槽的符号绑定以及全局数据中的显式 `MachineGlobalRelocation` 符号重定位。发射器实现布局、代码与数据地址重定位、导出选择和指令编码，解释器支持地址型 `Calli`、内存间接 `Callm`、寄存器间接 `Callr` 和普通 CALL/RET。公共解码、机器级函数签名及完整 ABI 校验仍待补充。链接器不会猜测原始数据字节是否表示地址，仅处理显式重定位记录，输入须采用兼容的 VM 和 ABI 配置。weak、COMDAT、归档提取和不可达代码剔除不在当前范围内。

## 文本格式

[VM 汇编文本格式](VM-Text-Format.md) 保留链接属性和全部声明，默认省略 `local` 链接属性。例如一个输入声明并引用另一个输入定义的数据：

```text
.module "consumer"
.declare global @counter
.section .text
.function @update external
entry:
    add64mmi [@counter], [@counter], 1
    ret
.endfunction
```

```text
.module "provider"
.section .data
.global @counter size 8 align 8 external
.endglobal
```

外部函数和数据使用同一套声明语法；没有可见 VM 定义时，声明保留到加载阶段解析：

```text
.declare function @host_log
.declare function @host_api
.declare global @host_buffer
.declare global @host_message readonly
```

文本读写只保留结构和元数据，不代替链接器的冲突、依赖与引用检查。

直接 VM 跳转 `Jmpi` 的符号目标必须是 VM 函数定义，addend 为零；与可延迟绑定的 `Calli` 不同，其目标在发射时编码为 PC 相对位移。`Jmpr` 不含符号，`Jmpm` 的符号定位保存目标地址的内存槽。

## LinkOnceODR

**目标设计，尚未实现。** `LinkOnceODR` 用于[跨模块发射](architecture/sema/emission.md#arch-sema-emission)的共享定义。当前 VM 接口、文本和镜像格式均未提供这一链接属性及配套的定义校验信息。

1. **收集候选。** 按完整符号身份分组，在丢弃任何副本前依照 [`ffi-shared-definition`](semantic/09-layout-and-ffi.md#ffi-shared-definition) 核对组内全部定义。校验通过后，每组保留一个定义。定义不一致、同一链接名对应不同的跨模块身份，或同时出现同名的 `External` 强定义和 `LinkOnceODR` 定义，均报链接错误，指出冲突的输入和符号。不得仅凭散列相同合并定义，也不得按输入顺序覆盖冲突定义。
2. **绑定引用。** 保留原输入的 [`Local` 绑定](#符号定义与声明)。跨输入的同名 `Local` 不参与合并。兼容声明可由保留的共享定义满足，绑定后不再产生外部导入。按原作用域解析输入引用。克隆时，所有引用该组副本的调用、取址和 `MachineGlobalRelocation` 都指向保留的定义，沿用[操作数和重定位的加数规则](#深克隆与执行镜像边界)。
3. **输出与再链接。** 输出模块保留 `LinkOnceODR` 属性、完整身份和一致性校验信息。与新输入再次链接时仍可合并同一符号，也须拒绝不一致的副本。

**装载边界。** 模块链接器只合并本次输入。发射镜像时须保留[跨镜像绑定](architecture/sema/emission.md#arch-sema-emission)需要的身份、校验信息和可重定向的引用，供加载器在重定位前处理。仅在装载时发现的冲突报加载错误。

**缺少入口。** 按[符号绑定规则](#符号定义与声明)必须在本次链接中解析的引用缺少目标时报链接错误。允许延迟解析的声明若已生成动态导入，且[加载时](VM-Runtime.md#已确认的方向)仍找不到入口，报加载错误。

**验收。** B、C 各自发射同一实例的可写静态字段 `x`、`y`，C 另有一个初值指向 `x` 的全局指针。合并后每个字段只有一份存储。B 写入 `x` 后，C 通过该指针读到新值，`y` 不变。交换输入顺序或将输出与第三份等价副本再链接，结果相同。只改变一个副本中 `x` 的静态初值，链接应失败。
