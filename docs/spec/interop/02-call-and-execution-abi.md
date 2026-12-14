# 02. 跨界调用约定、AOT / InkVM 穿层与发布期 LTO `[PARTIAL]`

本册属于跨界互操作层（`interop/`），定义 `Ink-Sys` 与 `Ink-Script` 之间的**零封送二进制调用约定**、**开发期 AOT ↔ InkVM 穿层桥接**、**发布期同 IR LTO 合体**，以及无 C++ 异常约束下的**跨界错误处理边界**。

- **前置参考**：[00-dual-language-charter.md](../00-dual-language-charter.md)、[01-type-projection-and-abi.md](01-type-projection-and-abi.md)

---

### xop-call-abi

**统一零封送二进制调用约定（Zero-Marshaling Call ABI）** `[PARTIAL]`

- `Ink-Sys` 与 `Ink-Script` 的跨界调用**不做任何运行期参数打包（无 `args[]` 数组）、不做运行期类型标签检查、不做运行期重载解析**：
  - 函数重载决议、默认实参补全与泛型单态化全部在 `Ink-Script` **编译期**依据 `.inkmeta` 签名完成；
  - 跨界调用按 Ink 统一二进制 ABI 直接通过寄存器 / 栈槽传递未装箱标量、小值、对象指针或 `{ptr, len}` 视图。
- 待细化：大纯值（超过寄存器直传阈值）按值传参时的隐藏只读指针/栈槽约定与隐藏 sret 返回槽约定、带虚表 `Ink-Sys` `class` 经 GC 内联托管对象发起虚分派时的 vptr 偏移寻址细节。

---

### xop-aot-vm-bridge

**开发期 AOT（`Ink-Sys`）↔ InkVM（`Ink-Script`）穿层桥接** `[PARTIAL]`

- 开发期 `Ink-Sys` 包编译为原生 AOT 代码（引擎宿主），`Ink-Script` 包编译为 InkVM 字节码模块以支持快速增量编译与热重载：
  - **共享内存与布局**：AOT 与 InkVM 运行于同一进程地址空间、遵循同一 `TargetContext` 结构体/字段布局与同一非移动 GC 堆；
  - **极薄调用适配桩（Trampoline）**：InkVM 调用 `Ink-Sys` 导出函数，或 `Ink-Sys` 通过 `ScriptCallback` 回调 InkVM 函数时，经由按 ABI 自动生成的轻量适配桩完成 VM 栈帧与宿主原生调用约定之间的直接映射，零对象分配、零动态反射查表。
- 待细化：InkVM 调用原生函数期间的 GC 安全点协作与栈扫描边界。

---

### xop-shipping-lto

**发布期同 IR 编译与跨语言 LTO 内联** `[PARTIAL]`

- 因为 `Ink-Sys` 与 `Ink-Script` 双前端统一降低至同一套 `ink::ir`（见 [`arch-unified-ir`](../architecture/ir-lowering-and-runtime.md#arch-unified-ir)）：
  - 发布构建（Shipping）模式下，可将 `Ink-Script` 包同样经由 `ink::ir` → LLVM 编译为原生机器码；
  - 两门语言的编译产物在 LLVM IR / 链接层执行 **跨语言 LTO（Link-Time Optimization）**，高频短小的 `Ink-Sys` 函数可直接内联进入 `Ink-Script` 热循环中，使跨界调用开销趋近于零；
  - **语义一致性不变量**：同一份合法程序在开发期（Sys AOT + Script InkVM）与发布期（全 AOT + LTO）下的可观测语言行为必须严格一致。
- 待细化：发布期仍需支持动态加载 Mod 脚本时的混合模式（核心脚本 AOT + 外部 Mod 走 InkVM 沙箱）。

---

### xop-error-boundary

**跨界错误处理与陷阱隔离边界** `[OPEN]`

- 全语言遵循无 C++ 异常原则，可恢复错误统一通过显式返回值（如 `Optional[T]` / `Result[T, E]`）跨界传递，零栈展开开销；
- 不可恢复的脚本运行期陷阱（空引用解引用、越界、除零）在开发期 InkVM 模式下由 VM 拦截并报告错误，不破坏 `Ink-Sys` 宿主内存；
- 待细化：统一错误返回值约定与跨界传播协议（`try` 关键字暂不纳入当前文法基线）。
