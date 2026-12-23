# Ink 语义规范（Ink Semantic Specification）

每条规则只在一处定义。其他分册通过链接引用，只补充所在上下文特有的条件或例外。索引、示例和实现说明不增加语言限制。

| 需要判定的问题 | 规范出处 |
| --- | --- |
| 源码如何切成 Token，哪些符号要求相邻 | [词法规则](../Ink-Lexical-Rules.md) |
| 哪些条件指令和语言结构能被解析 | [预处理文法](../Ink-Preprocessor-Rules.bnf)与[主语言文法](../Ink-grammar-Rules.bnf) |
| 哪些分支参与检查，何时报告错误 | [条件裁剪](08-comptime-and-metaprog.md#ct-preprocess-cond)、[模板与分支检查](07-generics.md#gen-two-phase)、[声明展开顺序](08-comptime-and-metaprog.md#meta-expand-order) |
| 声明是否合法、表达式如何求值 | 下表各分册的稳定规则编号 |
| 标准库提供哪些类型、方法与扩展 | [标准库索引](../std/README.md) |
| 前端和编译器如何实现这些规则 | [架构总览](../architecture/README.md)、[前端（词法/预处理/语法）](../architecture/frontend/README.md)、[语义分析](../architecture/sema/README.md)、[高层语义 IR](../architecture/hir/README.md)、[包级语义元数据](../architecture/inkmeta/README.md)、[代码生成](../architecture/codegen/README.md)、[工具链](../architecture/toolchain/README.md) |

## 状态标记约定

状态只说明语言规则或架构设计的确定程度。编译器当前支持的功能见[项目说明](../../README.md)。

| 标记 | 含义 |
| --- | --- |
| `[DONE]` | 规则已确定，可据此实现并编写测试 |
| `[PARTIAL]` | 主体规则已确定，仍含标为 `[OPEN]` 的子项 |
| `[OPEN]` | 规则待确定 |

## 文档目录与路线图

| 分册 | 规则前缀 | 主要内容 | 优先级 | 状态 |
| --- | --- | --- | --- | --- |
| [01 基础概念](01-basic-concepts.md) | `basic-` | [入口与终止](01-basic-concepts.md#basic-program-entry)、模块路径、循环导入、[运行环境与装载](01-basic-concepts.md#basic-runtime-loading)、`#[init]`、作用域、Prelude、[公开签名](01-basic-concepts.md#basic-vis-consistency)、求值顺序与[并发内存模型](01-basic-concepts.md#basic-memory-model) | P0 / P1 | `[DONE]` |
| [02 类型与转换](02-types-and-conversions.md) | `type-` `conv-` `arith-` | 内置类型、标准库类型的语言绑定、别名、字面量推导、转换、算术与常量折叠 | P0 | `[DONE]` |
| [03 内存、所有权与对象寿命](03-memory-and-ownership.md) | `mem-` `place-` `escape-` | 所有权、地点、拷贝构造与赋值、移动、借用、堆管理与未定义行为 | P0 | `[DONE]` |
| [04 调用、构造与析构](04-calls-and-lifecycle.md) | `call-` `init-` `drop-` `closure-` | 传参与转发、重载、两阶段构造、析构、`defer` 和闭包 | P0 / P1 | `[DONE]` |
| [05 表达式与控制流](05-expressions-and-flow.md) | `op-` `iter-` `branch-` `flow-` | 运算符、指针判空链、集合、迭代、分支和发散 | P0 | `[DONE]` |
| [06 对象与接口](06-oop-and-interfaces.md) | `class-` `value-` `iface-` `extend-` | 继承、虚分派、接口视图、显式接口实现与 `extend` | P0 / P1 | `[DONE]` |
| [07 泛型](07-generics.md) | `gen-` | 两阶段检查、`where` 布尔断言、实参推导、参数包与值泛型 | P2 | `[DONE]` |
| [08 编译期求值、元编程与属性声明](08-comptime-and-metaprog.md) | `ct-` `meta-`（`meta-reflect-` 除外） `attr-` | 物化、编译期控制流、[预处理条件](08-comptime-and-metaprog.md#ct-preprocess-cond)、资源上限、展开、`quote`、装饰器、属性声明、[测试](08-comptime-and-metaprog.md#attr-test)与[告警名称](08-comptime-and-metaprog.md#attr-lint-names) | P2 | `[DONE]` |
| [09 布局与 FFI](09-layout-and-ffi.md) | `layout-` `ffi-` | 内存布局、ABI、外部链接、[动态库接口](09-layout-and-ffi.md#ffi-library-boundary)、跨单元类型身份与共享定义 | P1 | `[DONE]` |
| [10 反射与运行期类型系统](10-reflection.md) | `meta-reflect-` `reflect-` | 编译期与运行期反射、属性查询、句柄身份、[动态类型议题](10-reflection.md#reflect-dynamic-type) | P2 | `[PARTIAL]` |
| [11 协程与异步执行](11-coroutines-and-async.md) | `async-` | [异步声明](11-coroutines-and-async.md#async-declaration)、[任务绑定](11-coroutines-and-async.md#async-task)、[等待](11-coroutines-and-async.md#async-await)、[帧与借用](11-coroutines-and-async.md#async-frame)、[驱动](11-coroutines-and-async.md#async-execution)、[取消清理](11-coroutines-and-async.md#async-cleanup)、[生成器](11-coroutines-and-async.md#async-generators)与[异步迭代](11-coroutines-and-async.md#async-for-await) | P2 | `[DONE]` |

## 稳定规则编号约定

每条规则使用全局唯一的 Rule ID。编号格式为 `<domain>-<topic>[-<sub>…]`，至少两段，可追加任意多个子项。各段只含小写 ASCII 字母和数字，以单个连字符分隔。首段取自分册的规则前缀，预留特性使用 `reserved-`。编译器架构使用 `arch-`。跨目录迁移的规则仍沿用原编号。

- Markdown 标题只写编号，下一段首行写中文标题与状态。**三级规则**（`### <rule-id>`）必须标注状态。**四级子规则**（`#### <rule-id>`）省略状态时继承所属三级规则的状态。没有上级规则，或与上级状态不同时，必须显式标注。
- **规则编号与章节位置无关**，不含文件序号或章节号，重排章节、修改中文标题或状态时保持不变。跨文件移动规则时保留编号，更新链接路径。已废弃编号禁止复用。
- 语义规则使用**编号链接**，如 [`mem-struct-copy`](03-memory-and-ownership.md#mem-struct-copy)。语法规则使用**产生式名**，如 `ArgumentList`、`Param` 和 `UnaryExpr`。引用时禁止用章节序号或 BNF 行号代替规则名。实现、诊断和测试可用同一编号追踪规则。

## 预留特性

当前无预留特性。已移除的预留规则见[已废弃规则编号](#已废弃规则编号禁止复用)。

## 核心术语索引

| 主题 | 定义 |
| --- | --- |
| `MutablePlace`、`ConstPlace`、`Rvalue` | [`place-category`](03-memory-and-ownership.md#place-category) |
| `func`、`func_ptr` 与匿名闭包 | [转换来源](02-types-and-conversions.md#conv-implicit-callable)、[所有权](04-calls-and-lifecycle.md#closure-fn-value)、[类型身份](09-layout-and-ffi.md#ffi-abi)、[布局](09-layout-and-ffi.md#layout-pointer-abi) |
| `generator`、`yield` 与 `for await` | [生成器声明](11-coroutines-and-async.md#async-generators)、[元素交付](11-coroutines-and-async.md#async-yield)、[异步迭代](11-coroutines-and-async.md#async-for-await)和[生成器库](../std/generator.md) |
| `async`、`await` 与 `Task[T]` | [调用与参数](11-coroutines-and-async.md#async-call)、[任务句柄](../std/task.md#任务)、[布局](09-layout-and-ffi.md#layout-task)、[本地执行器](../std/task.md#本地执行器)与[并发等待](../std/task.md#并发等待) |
| `__construct__` 与 `__init__` | [签名与构造入口](04-calls-and-lifecycle.md#init-syntax-scope)、[默认合成](04-calls-and-lifecycle.md#init-default-synth)、[字段构造](04-calls-and-lifecycle.md#init-definite)、[对象就绪与钩子](04-calls-and-lifecycle.md#init-complete) |
| `__copy__`、`__assign__`、`__move_assign__`、`#[noncopyable]` | [协议与能力查询](03-memory-and-ownership.md#mem-copy-protocol)、[拷贝构造](03-memory-and-ownership.md#mem-struct-copy)、[拷贝赋值](03-memory-and-ownership.md#mem-copy-assign)、[移动赋值](03-memory-and-ownership.md#mem-move-assign)、[赋值与重建](03-memory-and-ownership.md#mem-raii-assign) |
| `.`、`->`、`__deref__` | [解引用与成员访问](05-expressions-and-flow.md#op-deref)、[扩展查找](06-oop-and-interfaces.md#extend-methods) |
| `nullptr`、`?.`、`orelse` | [空指针转换](02-types-and-conversions.md#conv-nullptr)、[判空链](05-expressions-and-flow.md#op-optional-chain)、[回退](05-expressions-and-flow.md#op-nullable-ops) |
| `optional[T]` 和 `union` | [语言绑定](02-types-and-conversions.md#type-optional)、[可选值操作](../std/optional.md#可选值)、[联合体成员寿命](03-memory-and-ownership.md#mem-union-pod) |
| `in`、`!in` | [协议与脱糖](05-expressions-and-flow.md#op-protocol-table)、[查找](05-expressions-and-flow.md#op-contains)、[内置序列](../std/core.md#成员包含)、[字符串](../std/string.md#字符串扩展)、[范围](../std/range.md#范围包含)、[标准库集合](../std/collections.md#成员查询)、[循环绑定](05-expressions-and-flow.md#iter-for-in)、[预处理条件](08-comptime-and-metaprog.md#ct-preprocess-cond) |
| `unmanaged`、`move` 与 `swap` | [`mem-unmanaged-def`](03-memory-and-ownership.md#mem-unmanaged-def)、[绑定移出、手动移出与临时宿主的部分移出](03-memory-and-ownership.md#mem-raii-move)、[槽位恢复](04-calls-and-lifecycle.md#drop-rebuild)、[`swap`](../std/memory.md#槽位交换) |
| RAII、`__deinit__`、平凡可析构与清理顺序 | [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)、[`drop-trivial`](04-calls-and-lifecycle.md#drop-trivial)、[`drop-order`](04-calls-and-lifecycle.md#drop-order) |
| `new`、`delete`、缓冲区与堆数组 | [`mem-new-delete`](03-memory-and-ownership.md#mem-new-delete)、[集合内部的元素搬出](03-memory-and-ownership.md#mem-buffer-take)、[动态数组](../std/memory.md#动态堆数组) |
| 纯编译期类型 `IsComptimeOnly` | [`ct-only-types`](08-comptime-and-metaprog.md#ct-only-types) |
| 类型种类、身份与多态 | [`TypeKind`](10-reflection.md#reflect-type-kind)、[`TypeKey`](09-layout-and-ffi.md#ffi-type-key)、[`TypeDesc` 与接口索引](09-layout-and-ffi.md#layout-type-desc)、[动态匹配](02-types-and-conversions.md#conv-dyncast) |
| 反射 | [`typeInfo(T)`](10-reflection.md#meta-reflect-comptime)、[`runtimeTypeInfo(T)` 与 `runtimeTypeOf(obj)`](10-reflection.md#reflect-runtime) |
| `interface`、`&Interface`、`*Interface` | [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism) |
| 数据竞争、原子访问与栅栏 | [`basic-memory-model`](01-basic-concepts.md#basic-memory-model)、[`basic-atomic-order`](01-basic-concepts.md#basic-atomic-order)、[`basic-atomic-fence`](01-basic-concepts.md#basic-atomic-fence)、[`basic-atomic-sc`](01-basic-concepts.md#basic-atomic-sc) |
| `std.builtin`、`std.core` 与隐式 Prelude | [`basic-prelude-builtin`](01-basic-concepts.md#basic-prelude-builtin)、[`basic-prelude-reserved`](01-basic-concepts.md#basic-prelude-reserved) |

---

## 已废弃规则编号（禁止复用）

| 废弃编号 | 原所属文档 | 废弃原因 |
| :--- | :--- | :--- |
| `reserved-yield` | [预留特性](#预留特性) | 终止预留期间的统一拒绝，正式语句见 [`async-yield`](11-coroutines-and-async.md#async-yield) |
| `reserved-try` | [预留特性](#预留特性) | 移除 `try` 前缀表达式，见[主文法](../Ink-grammar-Rules.bnf)的 `UnaryExpr` |
| `type-stdlib-bridge` | [02-types-and-conversions.md](02-types-and-conversions.md) | 取消默认字典类型，见 [`op-collection-literal`](05-expressions-and-flow.md#op-collection-literal) |
| `conv-implicit-nullable` | [02-types-and-conversions.md](02-types-and-conversions.md) | 移除内置可空包装，见 [`type-optional`](02-types-and-conversions.md#type-optional) |
| `mem-nullable-extract` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 载荷取出改由 [`optional`](../std/optional.md#可选值) 实现 |
| `mem-nullable-update` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 载荷更新改由 [`optional`](../std/optional.md#可选值) 实现 |
| `mem-move-destructive` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 改由 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move) 规定 |
| `mem-move-places` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 同上 |
| `mem-assign-overwrite` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 见 [`mem-raii-assign`](03-memory-and-ownership.md#mem-raii-assign) |
| `drop-aggregate` | [04-calls-and-lifecycle.md](04-calls-and-lifecycle.md) | 见 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate) |
| `escape-class-field-slice` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 取消字段切片的语句级留存限制 |
| `extend-specialization` | [06-oop-and-interfaces.md](06-oop-and-interfaces.md) | 取消包级扩展偏序，见 [`extend-methods`](06-oop-and-interfaces.md#extend-methods) |
| `gen-where-subsumption` | [07-generics.md](07-generics.md) | 取消约束蕴含偏序，见 [`gen-two-phase`](07-generics.md#gen-two-phase) |
| `mem-class-gc` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 移除 GC，见 [`mem-class-raii`](03-memory-and-ownership.md#mem-class-raii) |
| `mem-gc-cleanup` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 清理顺序见 [`drop-order`](04-calls-and-lifecycle.md#drop-order) |
| `match-exhaustiveness` | [05-expressions-and-flow.md](05-expressions-and-flow.md) | 移除 `match`，多路分支见 [`flow-switch`](05-expressions-and-flow.md#flow-switch) |
| `match-guard-or-reach` | [05-expressions-and-flow.md](05-expressions-and-flow.md) | 同上 |
| `match-eval-snapshot` | [05-expressions-and-flow.md](05-expressions-and-flow.md) | 同上 |
| `match-pattern-semantics` | [05-expressions-and-flow.md](05-expressions-and-flow.md) | 同上 |
| `ct-match` | [08-comptime-and-metaprog.md](08-comptime-and-metaprog.md) | 以 `comptime if` 代替 `comptime match` |
| `mem-unsafe-boundary` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 移除 `unsafe`，见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract) |
| `mem-stack-only` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 取消静态逃逸限制，见 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime) |
| `escape-static-checks` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 同上 |
| `escape-return-local` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 同上 |
| `escape-outer-slot` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 同上 |
| `escape-temp-array-slice` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 同上 |
| `escape-slice-raw-ptr` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 切片取址见 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound) |
| `escape-temp-ptr-capture` | [03-memory-and-ownership.md](03-memory-and-ownership.md) | 临时值取址和捕获见 [`type-builtin-compound`](02-types-and-conversions.md#type-builtin-compound)、[`closure-capture-ref`](04-calls-and-lifecycle.md#closure-capture-ref) |
| `flow-smart-cast` | [05-expressions-and-flow.md](05-expressions-and-flow.md) | 取消隐式类型收窄 |
| `iface-object-safety` | [06-oop-and-interfaces.md](06-oop-and-interfaces.md) | 接口视图见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism) |
| `iface-self-inheritance` | [06-oop-and-interfaces.md](06-oop-and-interfaces.md) | 接口不注入 `Self`，见 [`basic-contextual-self`](01-basic-concepts.md#basic-contextual-self) |
| `extend-orphan` | [06-oop-and-interfaces.md](06-oop-and-interfaces.md) | 接口实现归属主定义，见 [`iface-polymorphism`](06-oop-and-interfaces.md#iface-polymorphism) |

原标准库条目改用[接口标题](../README.md#单一事实来源ssot)。

| 废弃编号 | 现行接口 |
| --- | --- |
| `builtin-representation` | [builtin.md · 切片](../std/builtin.md#切片)、[string.md · 字节视图](../std/string.md#字节视图) |
| `builtin-slice` | [builtin.md · 切片](../std/builtin.md#切片) |
| `builtin-optional` | [optional.md · 可选值](../std/optional.md#可选值) |
| `core-numeric` | [numeric.md · 数值与字符](../std/numeric.md#数值与字符) |
| `builtin-string` | [string.md · 字节视图](../std/string.md#字节视图) |
| `core-string` | [string.md · 字符串扩展](../std/string.md#字符串扩展) |
| `core-array-len` | [core.md · 数组长度](../std/core.md#数组长度) |
| `core-pointer` | [core.md · 指针运算](../std/core.md#指针运算) |
| `op-index-unchecked` | [core.md · 无检查借用](../std/core.md#无检查借用) |
| `core-iteration` | [core.md · 数组与切片迭代](../std/core.md#数组与切片迭代) |
| `core-contains` | [core.md · 成员包含](../std/core.md#成员包含)、[string.md · 字符串扩展](../std/string.md#字符串扩展) |
| `core-array` | [memory.md · 动态堆数组](../std/memory.md#动态堆数组) |
| `core-swap` | [memory.md · 槽位交换](../std/memory.md#槽位交换) |
| `core-range-contains` | [range.md · 范围包含](../std/range.md#范围包含) |
| `core-range-iter` | [range.md · 范围迭代](../std/range.md#范围迭代) |
| `core-format` | [formatting.md · 文本格式化](../std/formatting.md#文本格式化) |
| `stdlib-contains` | [collections.md · 成员查询](../std/collections.md#成员查询) |
| `stdlib-builder` | [collections.md · 字面量构造](../std/collections.md#字面量构造) |
