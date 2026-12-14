# 02. Ink-Script 内存模型、非移动精确增量 GC 与安全沙箱 `[OPEN]`

本册属于 `Ink-Script` 脚本语言专属层（`script/`），定义非移动精确增量 GC 契约、确定性释放 `Disposable` 与受限清理队列 `GcCleanup`、弱引用 `Weak[T]`，以及 100% 内存安全沙箱保证。

- **顶层约束**：[00-dual-language-charter.md](../00-dual-language-charter.md)（[`charter-positioning`](../00-dual-language-charter.md#charter-positioning)）
- **前置参考**：[01-types-and-references.md](01-types-and-references.md)

---

### scr-nonmoving-gc

**非移动精确增量 GC（Non-Moving Precise Incremental GC）契约** `[OPEN]`

- `Ink-Script` 全部堆对象（`class` 实例、`string`、擦除闭包环境、装箱 `Any` 及动态集合底层缓冲）均由**非移动精确增量 GC** 自动管理：
  - **对象存活期内地址恒定**：只回收、不搬迁，无需运行期对象 Pin 或派生指针重定位；
  - **精确增量三色标记 + 写屏障**：由编译器生成的 StackMap / TypeMap 精确扫描强引用槽位，配合写屏障将帧内 GC 停顿控制在可预测预算内；
  - **无用户通用 Finalizer**：语言不设允许对象复活或在 GC 线程执行任意脚本代码的通用析构函数。
- 待细化：GC 安全点分布、`.rodata` 静态不朽对象头（`Immortal/Static`）以及多线程并发模型预留边界。

---

### scr-disposable-cleanup

**确定性资源释放（`Disposable`）与受限主线程清理队列（`GcCleanup`）** `[OPEN]`

- 沿用“确定性释放 + 主线程安全点兜底”的双轨模型：
  - **`std.core.Disposable`**：`public interface Disposable { func dispose(self) -> void; }`，配合 `defer obj.dispose();` 在明确时机释放跨帧原生资源；
  - **`GcCleanup` 兜底队列**：当托管原生资源的对象被 GC 判定不可达时，GC 不在标记/清扫线程直接执行清理，而是将无复活风险的底层清理条目推入主线程安全点队列，由引擎/宿主每帧显式排空，防止遗忘 `dispose()` 导致的资源泄漏与跨线程图形/音频上下文竞态。
- 待细化：幂等 `dispose()` 语义与重复释放防护契约。

---

### scr-weak-references

**弱引用句柄 `Weak[T]`** `[OPEN]`

- `Weak[T]`（要求 `T` 为托管引用 `class`）基于运行时 Weak Handle Table 实现，不阻止目标被 GC 回收；目标回收后访问自动返回 `null`，用于打破观察者模式、缓存表或父子节点间的循环强引用。
- 待细化：`Weak[T]` 与 `?.` / `??` 的配合写法及不可作为 `comptime` 物化常量的约束。

---

### scr-sandbox-safety

**100% 内存安全沙箱与确定性运行期陷阱** `[OPEN]`

- `Ink-Script` 在语法与类型层静态排除一切裸指针、`union`、手动内存释放、越界无检查访存、直接 C FFI 导入以及 `quote`/`$(...)`/`comptime`/`@decorator` 编译期代码生成（不存在展开代码绕过脚本模式检查的通道），**纯 `Ink-Script` 代码静态保证不产生内存未定义行为（No Memory UB）**，天然适合 Gameplay 逻辑与第三方 Mod 脚本沙箱运行。
- 空引用解引用、数组/列表越界、整型除零与失败的强制类型转换均触发确定性运行期陷阱（在 InkVM 中映射为可捕获/可隔离的 VM 执行错误，不破坏宿主进程内存）。
- 待细化：作用域视图（含跨界 `Scoped View` 与 [`scr-variadic-span`](01-types-and-references.md#scr-variadic-span) 变参形参 `Span[T]`，仅限栈上使用、禁止逃逸入 GC 堆或返回）的极简静态防悬垂检查规则。
