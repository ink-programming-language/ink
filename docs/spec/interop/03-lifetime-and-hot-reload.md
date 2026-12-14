# 03. 跨界生命周期协议与热重载清理 `[PARTIAL]`

本册属于跨界互操作层（`interop/`），集中解决 `Ink-Sys`（确定性 RAII）与 `Ink-Script`（非移动精确增量 GC）之间最核心的跨界所有权冲突，定义四种零冗余开销生命周期模式与开发期脚本热重载失效协议。

- **前置参考**：[01-type-projection-and-abi.md](01-type-projection-and-abi.md)、[02-call-and-execution-abi.md](02-call-and-execution-abi.md)、[../sys/02-memory-and-raii.md](../sys/02-memory-and-raii.md)、[../script/02-memory-and-gc.md](../script/02-memory-and-gc.md)

---

### xop-sync-borrow

**模式 1：同步非逃逸借用（0 拷贝、0 Pin、0 计数）** `[DONE]`

覆盖绝大部分 `Ink-Script` → `Ink-Sys` 常规函数调用：

- 当 `Ink-Sys` 导出函数接收托管引用类形参 `&T`（如 `&SceneNode`、`&Texture`，标量与不可变纯值类的 `&T` 形参按 [`xop-blocked-types`](01-type-projection-and-abi.md#xop-blocked-types) 屏蔽）、`StringView`、`Span[T]` 或 `MutSpan[T]` 形参时，语义契约约定该调用为**同步非逃逸借用**：`Ink-Sys` 仅在本次调用返回前使用该地址，不得将其留存至全局变量、静态表、异步任务或堆对象中；
- 因 `Ink-Script` 采用**非移动精确增量 GC**（[`scr-nonmoving-gc`](../script/02-memory-and-gc.md#scr-nonmoving-gc)），被借用的托管对象或内联对象体在调用期间地址恒定且已在调用方栈帧保活；
- **开销**：调用点直接传入首地址或 `{ptr, len}`，**无需 Pin、无需增减引用计数、无需登记 GC Root、无需拷贝**。

---

### xop-gc-inline-raii

**模式 2：所有权移交 `Ink-Script` —— GC 堆内联托管 RAII 对象** `[PARTIAL]`

适用于脚本创建并拥有生命周期的 `Ink-Sys` 原生资源类（如 `Texture`、`AudioClip`、`NativeFile`、`HttpClient`）：

- **单层内联分配（无 Proxy 包装壳）**：当 `Ink-Script` 构造该 `Ink-Sys` `class`，或接收 `Ink-Sys` 函数按值（经破坏性 `move`）返回的 RAII `class` 时，运行时直接在 `Ink-Script` GC 堆上分配一块连续对象：`[GC Header | Sys Class Raw Bytes]`，通过原生构造器或按位移动直接就地初始化；
  - 相比传统 C++/Python 的 `ScriptProxy* → unique_ptr → C++ Heap Object`，**少一次堆分配、少一次指针跳转、无需 `map<void*, ScriptObj*>` 去重表**；
  - `Ink-Script` 访问其可投影 `public` 字段时，仍直接按 `obj_ptr + HeaderSize + FieldOffset` 静态偏移直读。
- **确定性释放与 GC 兜底回收**：
  - 凡含非平凡 `__deinit__` 的 `Ink-Sys` `class`，投影至 `Ink-Script` 时由编译器自动在对象元数据中绑定其 `__deinit__` 函数指针，并自动暴露幂等 `dispose()`（兑现 `Disposable` 协议）；
  - 脚本提前调用 `obj.dispose()`（或 `defer obj.dispose();`）时，在主线程原地调用 `Sys.__deinit__` 并将对象头标记为“已释放”（后续若再经脚本访问已释放对象触发确定性运行期陷阱，绝不 Double-Free 或内存 UB）；
  - 若脚本遗忘 `dispose()`，当非移动 GC 判定该对象不可达时，将 `(inline_obj_addr, dtor_fn_ptr)` 入队至主线程安全点清理队列（[`scr-disposable-cleanup`](../script/02-memory-and-gc.md#scr-disposable-cleanup)），在主线程统一调用 `Sys.__deinit__` 后再释放 GC 内存槽位。
- 待细化：脚本将 GC 托管的 `Ink-Sys` RAII 对象再通过 `move` 交还给 `Ink-Sys`（转移所有权回系统侧并置原脚本对象为已消耗/已释放态）的可选支持边界。

---

### xop-sys-owned-handles

**模式 3：所有权留驻 `Ink-Sys` —— 未装箱 Generational Handle 模式** `[DONE]`

适用于由 `Ink-Sys` 引擎池/ECS 统一管理、随时可能被引擎侧销毁的长生命周期实体（如 `Entity`、`Component`、`PhysicsBody`）：

- **不暴露原生指针，不建 Shadow Wrapper**：`Ink-Sys` 将实体封装为轻量的无虚表、无析构纯值 Handle `class`（典型布局为 64 位 `{index: u32, generation: u32}`），对外提供基于 Handle 的操作方法；
- **零开销投影**：按 [`xop-unboxed-value-projection`](01-type-projection-and-abi.md#xop-unboxed-value-projection)，该 Handle 自动在 `Ink-Script` 侧投影为未装箱 `u64` 纯值，**零堆分配、零 GC 扫描压力**；
- **天然防悬垂与热重载安全**：即使引擎侧提前销毁该实体导致 `generation` 递增，脚本侧旧 Handle 再次调用方法时只会在 `Ink-Sys` 侧 O(1) 版本校验失败并返回空/错误，绝不产生悬垂指针崩溃。

---

### xop-script-callbacks

**模式 4：`Ink-Sys` 长期持有 `Ink-Script` 回调与对象（`ScriptCallback[Sig]`）** `[PARTIAL]`

- `Ink-Sys` 需要长期保存 `Ink-Script` 闭包或事件监听时，使用标准库跨界句柄类型 `ScriptCallback[Sig]`（`Ink-Sys` 侧的 RAII `class`，物理表示 `{fn_ptr, ctx_ptr, release_fn, module_gen}`）：
  - **注册时**：在 `Ink-Script` GC Root Table 中登记 1 次强根，绑定脚本模块版本号 `module_gen`；
  - **触发热路径**：直接校验有效性并调用 `fn_ptr(ctx_ptr, args...)`，**零哈希查表、零动态参数封送**；
  - **销毁时**：`ScriptCallback` 的 `__deinit__` 自动调用 `release_fn` 注销 GC 强根（RAII 零泄漏）。
- 待细化：`Ink-Sys` 长期持有普通 `Ink-Script` 对象引用的通用 `ScriptRef[T]` RAII 强根封装设计。

---

### xop-hot-reload-cleanup

**开发期脚本热重载（Hot Reload）与模块卸载失效协议** `[OPEN]`

- 受益于 [`charter-dependency-direction`](../00-dual-language-charter.md#charter-dependency-direction)（仅 `Script` 依赖 `Sys`），开发期可独立重新编译并热替换 `Ink-Script` 包的 InkVM 镜像：
  - **旧回调自动失效**：卸载旧版脚本模块时，运行时递增/注销对应模块世代，所有指向该已卸载模块的 `ScriptCallback` 与跨界句柄自动失效置空（或按热重载策略重绑至新模块导出符号），避免 `Ink-Sys` 宿主跳入已卸载代码段；
  - **旧内联 RAII 对象清理**：卸载前触发一轮主线程安全点清理，排空旧脚本模块持有的 `Ink-Sys` 原生资源句柄，防止热重载反复泄漏 GPU/文件句柄。
- 待细化：热重载期间脚本全局状态序列化/保留钩子与跨版本布局变更检测规则。
