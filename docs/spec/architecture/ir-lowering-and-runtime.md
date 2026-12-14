# 统一 IR 降低、RAII / GC 钩子与双态运行时 `[OPEN]`

本册属于编译器内部架构层（`architecture/`），定义 `Ink-Sys` 与 `Ink-Script` 双前端如何共同降低至同一套 `ink::ir`，以及开发期（AOT + InkVM）与发布期（全 AOT + LTO）的运行时对接契约。

- **前置参考**：[frontend-and-metadata.md](frontend-and-metadata.md)、[../interop/02-call-and-execution-abi.md](../interop/02-call-and-execution-abi.md)、[../interop/03-lifetime-and-hot-reload.md](../interop/03-lifetime-and-hot-reload.md)

---

### arch-unified-ir

**双前端共享同一套 `ink::ir` 中间表示** `[OPEN]`

- `Ink-Sys` 与 `Ink-Script` 各自完成 HIR/MIR 语义检查与模式专属转换后，**统一降低至同一套底层强类型 SSA IR（`ink::ir`）**：
  - `Ink-Sys` 的值语义 `class`、`*T`/`&T`、数组与 `union` 直接映射为 `ink::ir` 的底层结构体、指针与显式内存操作（`alloca`、`load`、`store`、`gep`、`call`）；
  - `Ink-Script` 的托管对象引用映射为带 GC 元数据标记的指针与运行时分配/屏障原语，未装箱标量与不可变纯值直接复用与 `Ink-Sys` 完全一致的底层值类型表示；
  - 统一 `ink::ir` 使开发期走 `llvm_inkvm` 发射 InkVM 镜像与发布期走标准 LLVM 后端做跨语言 LTO 共享同一条优化与代码生成流水线。
- 待细化：`ink::ir` 现有类型与指令集所需的最小增量扩展清单（如 `getelementptr`/成员偏移指令、析构/清理块表示、GC 写屏障 intrinsic）。

---

### arch-raii-and-gc-lowering

**`Ink-Sys` 破坏性移动 / RAII 降低与 `Ink-Script` GC 降低钩子** `[OPEN]`

- **`Ink-Sys` MIR → IR 降低**：
  - 确定性初始化与简化破坏性移动（[`sys-destructive-move`](../sys/02-memory-and-raii.md#sys-destructive-move)）在 MIR 控制流图上执行静态数据流分析：仅对条件分支部分移出的绑定生成布尔 `drop_flag`，所有作用域出口与 `defer` 按统一 LIFO 展开为显式 `__deinit__` 调用，零异常展开表开销。
- **`Ink-Script` MIR → IR 降低**：
  - 发射精确 StackMap / TypeMap 元数据、堆对象写屏障与安全点轮询；
  - 构造或接收 `Ink-Sys` RAII 对象时（[`xop-gc-inline-raii`](../interop/03-lifetime-and-hot-reload.md#xop-gc-inline-raii)），发射内联 GC 分配指令并在对象类型描述符中写入 `Sys.__deinit__` 清理钩子。

---

### arch-vm-aot-runtime

**开发期 AOT + InkVM 协同与发布期全 AOT 运行时** `[OPEN]`

- 共享同一 `TargetContext` 布局查询与统一的非移动精确增量 GC 堆（仅 `Ink-Script` 托管对象与内联托管 RAII 对象驻留于 GC 堆，`Ink-Sys` 原生堆/栈内存对 GC 透明）；
- 开发期 InkVM 运行时维护：
  1. 与 `Ink-Sys` AOT 导出符号对接的薄 ABI trampoline 桩；
  2. 脚本模块世代编号表（支持 [`xop-hot-reload-cleanup`](../interop/03-lifetime-and-hot-reload.md#xop-hot-reload-cleanup)）；
  3. 主线程安全点 `GcCleanup.drain()` 帧泵入口。
- 待细化：发布期全 AOT 模式下的单二进制链接与可选外部 Mod InkVM 沙箱并存架构。
