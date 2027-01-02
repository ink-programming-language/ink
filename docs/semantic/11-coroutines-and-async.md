# 11. 协程与异步执行 `[DONE]`

本册定义任务和生成器的语言绑定、可挂起的函数体与运行期控制流。库接口见 [`std.task`](../std/task.md) 和 [`std.iter`](../std/generator.md)，对象的一般生存期见 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime)。

### async-declaration

**异步声明与函数体结果** `[DONE]`

本节规定[主文法](../Ink-grammar-Rules.bnf)中不带 [`generator`](#async-generators) 的异步声明。`async` 修饰有体的运行期函数、方法或 `lambda`，包括局部函数、接口默认方法、扩展和模板。不得与 `comptime` 同修饰一个声明，不得用于无体声明。违反时在语义检查阶段报编译错误。运行期资格按 [`ct-only-types`](08-comptime-and-metaprog.md#ct-only-types) 判定。

- 展开[透明别名](02-types-and-conversions.md#type-alias-using)后，声明的调用返回类型必须是 [`Task[T]`](#async-task)。对外使用这个返回类型做[函数值转换](02-types-and-conversions.md#conv-implicit-callable)、[方法匹配](06-oop-and-interfaces.md#class-inherit-vdispatch)和[接口兑现](06-oop-and-interfaces.md#iface-class-ref-self)。`async` 只标记函数体转换，不加入 [`FuncType` 身份](09-layout-and-ffi.md#ffi-abi)。[重载登记](01-basic-concepts.md#basic-overload-excluded)独立判定。
- 仅在检查该函数体的箭头表达式、`return`、自然落出及[返回值初始化](04-calls-and-lifecycle.md#drop-order)时，以 **`T`** 作为返回类型，适用 [`type-void`](02-types-and-conversions.md#type-void) 和 [`flow-noreturn`](05-expressions-and-flow.md#flow-noreturn) 的路径检查。声明属性和协议签名仍检查对外类型。没有 `await` 也执行[冷启动](#async-call)。普通函数直接返回任务时没有这层转换。
- `async lambda` 沿用 [`closure-type-inference`](04-calls-and-lifecycle.md#closure-type-inference) 的形参推导。显式返回标注和具体期望返回类型均指对外类型。省略标注且有具体期望时，先匹配 `Task[T]` 再向体内下推 `T`。二者均无时，按该规则从体内推导 `T`，只在最外层形成一次 `Task[T]`。若当前依赖中没有绑定[任务语言项](#async-task)，此处推导失败，不自动导入包。返回任务值不自动等待或展平。
- [包装](08-comptime-and-metaprog.md#meta-decorator-slots)保留原体和替换体各自的异步边界。对异步原体，`$(wrap.originalCall)` 具有对外返回类型，替换体可用 `return await $(wrap.originalCall);` 交付结果。内外层的形参透传仍受包装规则约束。
- 依赖模板参数的签名检查和实例体检查分别按 [`gen-two-phase`](07-generics.md#gen-two-phase) 执行。签名定型不运行函数体。编译期实际求值的限制见 [`ct-materialize`](08-comptime-and-metaprog.md#ct-materialize)。

```ink
from std.task import Task, run, yieldNow;

async func twice(x: i32) -> Task[i32] {
    await yieldNow();
    return x * 2;
}

func relay(x: i32) -> Task[i32] { return twice(x); }

async func work() -> Task[i32] {
    const f: func_ptr(i32) -> Task[i32] = relay; // 换成 twice 也可
    var t = f(21);
    // return t;        // 体内期望 i32
    return await move(t);
}

func main() -> i32 { return run(work()); } // 42
```

### async-task

**任务类型与丢弃检查** `[DONE]`

语言项按工具链提供的 [`std.task.Task` 声明](../std/task.md#任务)的身份识别。按[模块导入与名称查找](01-basic-concepts.md#basic-prelude-builtin)取得名字，不加入 Prelude。别名保留身份，用户声明的同名类型、相同字段布局或同名方法均不能替代它。可由已定型的调用获得任务而不在源码中拼写其类型。

`Task[T]` 是一个名义泛型结构体实例。`T` 允许 `void`、满足 [`isMovable(T)`](03-memory-and-ownership.md#mem-raii-move) 的具体值类型，以及合法的[引用](02-types-and-conversions.md#type-builtin-compound) `&U`、`&const U`。值和引用均须可在[运行期](08-comptime-and-metaprog.md#ct-only-types)使用。其他实参在形成类型时即报编译错误，依赖代入的情形见 [`gen-two-phase`](07-generics.md#gen-two-phase)。句柄的[布局](09-layout-and-ffi.md#layout-task)与帧的私有布局分开。无隐式 `T` 到 `Task[T]` 的包装。

[独立表达式语句](03-memory-and-ownership.md#place-category)直接丢弃定型为任务的右值时，产生 `unused_task` 告警。显式 `_ = expr;`、匿名绑定和只读取已有左值不触发该项。告警不改变求值和析构。例如上例的 `twice(1);` 产生告警，`_ = twice(1);` 不产生该告警。两者都不执行 `twice` 的函数体。

#### async-result-storage

**结果存储与借用来源** `[DONE]`

| `T` | 函数体交付的内容 |
| --- | --- |
| `void` | 只有完成状态，不构造值、字段或指向 `void` 的指针 |
| 按值结果 | [最终返回槽](04-calls-and-lifecycle.md#drop-order)为本次协程的逻辑结果槽。同型纯右值的就地构造保证到此为止。向接收者交付时按[移动语义](03-memory-and-ownership.md#mem-raii-move)转移，不保证接收槽的地址与逻辑结果槽相同 |
| 引用结果 | 按[普通引用返回](03-memory-and-ownership.md#escape-lifetime)检查绑定及直接来源。保留可写性和完整的[引用表示](09-layout-and-ffi.md#layout-pointer-abi)，含接口视图。传递绑定不移动目标，不延长目标寿命，不把目标的清理责任交给任务或接收者 |

例如 [`RawMutex`](../std/memory.md#互斥锁) 可以在帧内构造，但 `Task[RawMutex]` 在类型形成时即不合法，即使调用者只等待一次也一样。可改为传入已有对象的借用，或返回持有稳定地址的可移动拥有值。遵守结果约束的普通函数转交句柄时不重复执行本节的函数体检查。

### async-call

**协程调用、参数交接与冷启动** `[DONE]`

调用[异步声明](#async-declaration)或[生成器声明](#async-generators)时，按 [`basic-exec-order`](01-basic-concepts.md#basic-exec-order) 完成被调对象、接收者、显式实参、默认实参的求值，按 [`call-arg-syntax`](04-calls-and-lifecycle.md#call-arg-syntax) 进行绑定和交接。调用成功即返回尚未启动的句柄。只有首次[驱动](#async-execution)才进入函数体。调用阶段发生的副作用不因句柄未启动而撤回。

1. 进入协程入口时，帧接管按值形参、按值 `self` 和 [`OwnedRvalue`](04-calls-and-lifecycle.md#call-param-forward) 的拥有责任。交付句柄本身不结束[这些对象的寿命](03-memory-and-ownership.md#escape-lifetime)。需要[就地构造](03-memory-and-ownership.md#mem-raii-move)的参数从一开始使用可交给帧的最终存储，包含从普通函数指针或虚入口调用的情形。不得把调用方即将回收的栈槽当成帧的拥有槽。
2. 引用形参、引用接收者、其余转发模式按 [`async-frame`](#async-frame) 借用。直接调用期间的[移出冲突检查](03-memory-and-ownership.md#mem-raii-move)到本次调用交付句柄为止。交付后借用是否仍有效由所借对象的寿命决定。

例如 `var t = upload(move(file));` 在本条声明完成时已移出 `file`。若 `upload` 为异步声明，函数体内的 `defer` 此时尚未登记。

#### async-closure-env

**异步闭包的环境交接**

有捕获的 [`async lambda`](#async-declaration) 每次调用都为任务取得独立的闭包环境。该环境作为隐藏的按值接收者，沿用 [`async-call`](#async-call) 的交接点和 [`async-cleanup`](#async-cleanup) 的清理规则。函数体通过本次环境访问捕获项，捕获槽的[读写权限](03-memory-and-ownership.md#place-category)不变。无捕获时不需要环境。同步闭包即使返回 `Task` 也遵循[同步调用规则](04-calls-and-lifecycle.md#closure-type-anon)。

| 调用形式 | 如何取得本次环境 |
| --- | --- |
| 普通调用 `f(args)` | 按[匿名闭包的拷贝资格](04-calls-and-lifecycle.md#closure-type-anon)及[拷贝规则](03-memory-and-ownership.md#mem-struct-copy)从当前环境拷贝一次。调用本身不消耗原闭包。不可拷贝时在调用处报编译错误 |
| 显式移动调用 `move(f)(args)` | 按 [`mem-raii-move`](03-memory-and-ownership.md#mem-raii-move) 取得整个闭包，直接交付该环境，不调用拷贝构造。移出不合法时按相应限制报错 |

按被调表达式最外层是否为内置 `move` 判定，忽略分组括号。[转发](04-calls-and-lifecycle.md#call-param-forward)按展开后的表达式判定。临时闭包在调用处省略 `move` 也按普通调用处理。例如，`[t = move(ticket)]` 在[构造闭包](04-calls-and-lifecycle.md#closure-capture-value)时移入 `ticket`，`var g = move(f);` 在初始化时移入 `f`。这两种移入都不能替代调用处的显式移动。

- **保留匿名类型**。在[求值被调表达式](01-basic-concepts.md#basic-exec-order)时取得本次环境，随后才绑定实参。[默认表达式](04-calls-and-lifecycle.md#call-overload-viable)中的捕获名访问该环境，若默认实参直接借用其中的槽，交接前后指向同一槽。实参求值期间的挂起按[拥有实参](04-calls-and-lifecycle.md#call-arg-syntax)处理。
- **已擦除为双槽 `func`**。按[函数槽读取时点](04-calls-and-lifecycle.md#closure-fn-value)取得实际目标。实际目标为有捕获的异步闭包时，才在此时按上表取得环境。普通调用不拷贝 `func` 本身。显式移动调用在求值被调表达式时先移出函数值，进入调用时从该值交出环境。[擦除资格](02-types-and-conversions.md#conv-implicit-callable)在转换处检查。
- **借用边界**。交接环境不延长[引用捕获](04-calls-and-lifecycle.md#closure-capture-ref)、指针或切片所指对象的寿命。按[结果借用来源](#async-result-storage)检查返回值。例如，返回对本次按值捕获的 `n` 的直接引用会借用即将清理的环境，报编译错误。返回引用捕获所借的外部对象时按该对象的寿命判断。

下例沿用本册的导入。`run(make(5))` 得到 `5`。把 `make` 中的 `return f();` 改为 `return move(f)();` 也得到 `5`。`run(takeTicket(Ticket(7)))` 得到 `7`。

```ink
func make(n: i32) -> Task[i32] {
    const f = async lambda[n]() -> Task[i32] { return n; };
    return f();
}

#[noncopyable]
struct Ticket {
    public var id: i32;
}

func takeTicket(ticket: Ticket) -> Task[i32] {
    const f = async lambda[t = move(ticket)]() -> Task[i32] { return t.id; };
    // return f();              // 编译错误，捕获的 Ticket 不可拷贝
    // const g: func() -> Task[i32] = move(f);  // 编译错误，擦除后无法保证普通调用可用
    return move(f)();           // 本次任务接管 f，原绑定已移出
}
```

设 `f` 是按值捕获一个可拷贝资源的异步闭包。依次执行 `var a = f(); var b = f(); var c = move(f)();`，创建任务时总共拷贝资源两次。`c` 接管原资源。即使三个任务都未启动，每份资源也各自清理一次。

若改用 `[m = Mutex()]` [就地构造捕获项](04-calls-and-lifecycle.md#closure-capture-value)，因 [`Mutex`](../std/memory.md#互斥锁) 不可移动，该闭包既不能隐式拷贝也不能移动，`f()` 和 `move(f)()` 均报编译错误。

### async-await

**等待表达式与恢复位置** `[DONE]`

`UnaryExpr` 中的 `await` 只可出现在直接所属的[异步声明](#async-declaration)或[异步生成器](#async-generators)体内。普通嵌套函数或闭包不继承外层权限。默认实参、字段初值、声明签名及 [`defer`](04-calls-and-lifecycle.md#drop-defer-control) 的清理体不提供挂起上下文。构造、初始化钩子和析构的签名要求见 [`init-syntax-scope`](04-calls-and-lifecycle.md#init-syntax-scope)、[`init-complete`](04-calls-and-lifecycle.md#init-complete) 与 [`drop-raii-aggregate`](04-calls-and-lifecycle.md#drop-raii-aggregate)。独立的[编译期求值上下文](08-comptime-and-metaprog.md#ct-eval-forms)也不继承这项权限。`comptime if` 选出的运行期代码仍在原位置检查。嵌套的函数体按自身声明重新判定。片段按[实际展开位置](08-comptime-and-metaprog.md#meta-quote-splice)检查。

- 操作数必须定型为 [`Task[T]`](#async-task) 的 [`Rvalue`](03-memory-and-ownership.md#place-category)，否则报编译错误。不为操作数查找 `__await__` 或自动调用转换方法。先按普通规则定型操作数，不从等待结果反推被调函数重载。具名拥有绑定 `t` 写 `await move(t)`，`await t` 不隐式移出。按[不求值上下文](08-comptime-and-metaprog.md#ct-typeof)检查时仍须合法，但不实际移出、建帧或挂起。
- 执行时只求值一次操作数，将任务交给当前等待点。若已能完成则直接继续，无须让出执行权。未完成时按 [`async-execution`](#async-execution) 暂停。恢复时继续驱动同一个子任务。成功后的表达式与返回 `T` 的普通调用采用相同的[地点分类](03-memory-and-ownership.md#place-category)。[按值结果](#async-result-storage)为 `Rvalue`，引用结果直接形成所借用的地点，`void` 产生 [`void` 表达式](02-types-and-conversions.md#type-void)。取消路径见 [`async-cleanup`](#async-cleanup)。
- 挂起本身不结束完整语句、作用域或对象寿命，不重新求值已完成的子表达式。保持[短路](01-basic-concepts.md#basic-exec-order)、[写入选址](03-memory-and-ownership.md#mem-raii-assign)及[临时对象的清理边界](04-calls-and-lifecycle.md#drop-order)。静态控制流按可恢复路径判断，不能仅因可能一直等待就把表达式视为[发散](05-expressions-and-flow.md#flow-noreturn)。

例如 `a[nextIndex()] = await read();` 中，若 `a` 是定长数组，挂起前已完成一次下标求值和越界检查，恢复后仍写到原位置。`await f().size()` 等待 `f().size()`，要访问等待结果的成员写 `(await f()).size()`。

### async-frame

**堆帧、借用与地址稳定性** `[DONE]`

每次[协程调用](#async-call)均从[进程堆](03-memory-and-ownership.md#mem-new-delete)为本次执行取得独立的帧，分配与失败处理遵循该节的分配器契约。帧在[清理完成](#async-cleanup)前不释放或搬迁。跨挂起点仍需使用、被借用或有待清理的局部对象、临时对象和中间结果具有稳定的存储。可能跨挂起点观察到地址的对象从首次取得该地址时就须位于稳定的槽，不能在挂起时另行搬移。帧中可以直接构造[不可移动](03-memory-and-ownership.md#mem-raii-move)的局部对象。句柄的移动不改变所指帧或帧内存活对象的地址。帧的存储期不延长已经退出的词法块中对象的寿命。

允许 `&T`、`&const T`、引用接收者、[转发借用](04-calls-and-lifecycle.md#call-param-forward)、切片、指针、接口视图和[引用捕获](04-calls-and-lifecycle.md#closure-capture-ref)跨越挂起点，也允许携带这些借用的协程句柄被保存或返回。上述借用均不使外部对象自动延寿或提升到堆。异步闭包的环境归属见 [`async-closure-env`](#async-closure-env)。

- 由程序员保证每次访问时目标仍然有效，含恢复路径和取消期间的 `defer`、析构、子操作收尾。按 [`escape-lifetime`](03-memory-and-ownership.md#escape-lifetime) 判断失效和槽位恢复。仅保存、转交或销毁未使用该借用的句柄不因目标寿命结束而触发 UB。实际经失效借用访问的后果和已有的静态诊断见 [`escape-ub-contract`](03-memory-and-ownership.md#escape-ub-contract)。不新增跨函数的借用证明要求。
- 对每个可达的运行期挂起点（`await`、[`for await`](#async-for-await) 的隐式等待和 [`yield`](#async-yield)），若仍可能有已初始化且未移出的直接 [`MutexGuard`](../std/memory.md#互斥锁) 拥有槽跨越挂起，产生 `suspend_with_lock` 告警，包括匿名绑定和临时槽。只借用守卫或通过其他聚合间接持有不触发此项。线程未变也可能因其他任务等待同一把同步锁而阻塞执行器。

下例沿用本册的导入。

```ink
async func readLater(x: &const i32) -> Task[i32] {
    await yieldNow();
    return x;
}

async func kept() -> Task[i32] {
    var x: i32 = 42;
    const r: &const i32 = x;
    var t = readLater(r);
    return await move(t);  // 父帧的 x 仍存活
}

func escaped() -> Task[i32] {
    var x: i32 = 42;
    return readLater(x);   // 只交付任务，随后销毁 x
}

async func temporary() -> Task[i32] {
    return await readLater(7); // 临时实参活到返回表达式求值完成
}
```

`run(escaped())` 在执行 `readLater` 的 `return x;` 时经失效引用读取，属 UB。若将 `temporary` 的函数体改为 `var t = readLater(7); return await move(t);`，临时实参在第一个分号处已销毁。按值传入借用临时数组的切片也须检查底层存储的实际寿命。

异步调用返回的任务可以交付借用，取回引用后仍须遵守原目标的寿命。下例仍沿用本册的导入。

```ink
async func borrow(x: &i32) -> Task[&i32] {
    await yieldNow();
    return x;
}

async func useBorrow() -> Task[i32] {
    var n: i32 = 10;
    const r: &i32 = await borrow(n);
    r += 5;
    return n;  // 15
}

async func identity(x: &const i32) -> Task[&const i32] {
    await yieldNow();
    // var local: i32 = 0;
    // return local;  // 编译错误，直接返回本层退出时销毁的对象
    return x;
}
```

在异步体内执行 `const r: &const i32 = await identity(7);` 时，实参临时值存活到本条语句结束。后续通过 `r` 读取该临时值是 UB。

### async-execution

**驱动、通知与线程** `[DONE]`

[本地执行器](../std/task.md#本地执行器)驱动根任务。嵌套任务由等待点、[并发组合](../std/task.md#并发等待)或执行器中的[任务组](../std/task.md#任务组)驱动。生成器的驱动入口见[同步取项](../std/generator.md#同步生成器)和[异步取项](../std/generator.md#异步生成器)。每个协程同一时刻只有一个驱动者，禁止并发或递归重入同一帧。在创建线程上执行、恢复和清理，含未启动句柄的销毁。调用者跨线程驱动或清理的行为未定义。移动句柄不授予跨线程迁移能力。[后台工作](../std/task.md#后台工作)的提交与回传不改变协程所属线程。

每次驱动执行到下一次需要暂停、[交付元素](#async-yield)、正常完成或取消完成。等待源在返回未完成前安排进展通知。通知允许合并，只使任务可再次调度，不能从通知回调直接重入正在执行的帧。外部线程只可通过[同步的通知通道](01-basic-concepts.md#basic-memory-model)发布进展。晚到通知不得使已终结的任务再次执行。无新进展时不要求执行器反复试探未就绪的任务。

### async-cleanup

**任务终结与取消清理** `[DONE]`

任务只能终结一次。正常完成遵循 [`drop-order`](04-calls-and-lifecycle.md#drop-order) 的函数正常退出步骤。本层清理结束后，才按 [`async-result-storage`](#async-result-storage) 向等待者、根驱动者或组合器交付结果。已交付的拥有值不随帧析构，后续清理由接收者负责。业务错误可作为普通结果值返回，等待不会引入隐式异常。

**未启动即销毁**只执行函数退出中已交接的形参和接收者清理（含 [`async-closure-env`](#async-closure-env) 的隐藏接收者），不进入函数体，也不执行其中的 `defer`。正在驱动或挂起的任务由驱动者保持所有权，只有终结后才可销毁帧。

**协作式取消**只在尚未开始执行或已暂停的边界生效，不抢占正在运行的代码。[本地执行器](../std/task.md#本地执行器)另规定同一批就绪项之间的取消传播时点。请求本身不表示取消完成。若正常完成先于取消生效，保留完成结果。取消生效后跳过剩余的普通执行路径，不产生 `T`，不以陷阱替代清理。按以下顺序处理。

1. 停止发起新的子操作，撤销本次等待的登记，向尚未终结的子操作和[登记的任务组](../std/task.md#任务组)传递取消。继续驱动收尾，直至所有可能访问本帧的操作停止访问。撤销不能立即完成时允许保持挂起。直接 `await` 的任务取消完成时，等待它的父任务沿取消路径退出。组合器内部的撤销与结果由[并发等待](../std/task.md#并发等待)、[竞争等待](../std/task.md#竞争等待)或[超时](../std/task.md#超时)分别判定。
2. 放弃当前表达式。按实际完成初始化的逆序清理仍有活值的语句或条件临时、尚未交付的[拥有实参](04-calls-and-lifecycle.md#call-arg-syntax)及未完成构造中的已就绪子项。未就绪的整体不执行完整析构。一个子项随已就绪的宿主清理后不再单独清理。已取得但未完成对象构造的 [`new`](03-memory-and-ownership.md#mem-new-delete) 归还其分配，`new[ptr]` 不释放外部存储。已经完成的普通副作用不回滚。
3. 按 [`drop-order`](04-calls-and-lifecycle.md#drop-order) 的块退出及形参、接收者清理步骤，从当前作用域向外清理。只执行本次路径已登记的动作，遵守移出状态和部分移出排除。自动清理仍要求按 [`drop-rebuild`](04-calls-and-lifecycle.md#drop-rebuild) 恢复槽位，不能依赖恢复路径上尚未执行的重建。
4. 清理结束后报告取消完成，释放不再被使用的帧。不可恢复的陷阱仍按 [`basic-program-entry`](01-basic-concepts.md#basic-program-entry) 处理。

设 `send` 是同步函数，首参按值接收 `File` 并在退出时析构，`getPort()` 返回 `Task[i32]`，`finish()` 和 `mark()` 只记录调用。

```ink
async func upload(file: File) -> Task[void] {
    defer finish();
    send(move(file), await getPort());
    defer mark();
}
```

等待端口时，原形参已移出，首个实参由等待中的调用方拥有。此时取消，子操作停止后清理该实参，再执行 `finish()`。若正常恢复，则将该实参交给 `send` 一次，随后退出 `upload` 时执行 `mark()`、`finish()`。两条路径均只关闭一次文件。

### async-generators

**生成器声明与元素类型** `[DONE]`

在[主文法](../Ink-grammar-Rules.bnf)的 `CoroutineModifiers` 中显式写出 `generator` 才声明生成器。下表的句柄按 [`std.iter`](../std/generator.md) 中对应声明的身份识别，别名与同名声明的处理沿用[任务语言项](#async-task)。两类生成器的 `T` 均须为[可移动](03-memory-and-ownership.md#mem-raii-move)的运行期具体值类型。`void`、顶层引用和不可移动类型在形成实例时即报编译错误。声明上的 [`comptime`](08-comptime-and-metaprog.md#ct-eval-forms)、无体声明和与修饰符不匹配的返回类型在语义检查时报错。依赖实参的检查时机见 [`gen-two-phase`](07-generics.md#gen-two-phase)。

| 声明修饰 | 规范调用返回类型 | 取项入口 |
| --- | --- | --- |
| `generator func` | `Generator[T]` | [同步生成器](../std/generator.md#同步生成器) |
| `async generator func` | `AsyncGenerator[T]` | [异步生成器](../std/generator.md#异步生成器) |

`T` 来自签名，与体内是否存在可达的 [`yield`](#async-yield) 无关。生成器体只允许裸 `return;` 或自然落出表示正常结束，`return expr;` 即使表达式为 `void` 也报编译错误。对外的[函数类型与协议匹配](#async-declaration)沿用异步声明的签名规则。普通函数可以转交同型句柄。包装原体按 [`meta-decorator-slots`](08-comptime-and-metaprog.md#meta-decorator-slots) 处理。

[参数交接与冷启动](#async-call)、[帧与借用](#async-frame)和[线程归属](#async-execution)对两种声明均适用。未启动销毁和正常退出分别沿用 [`async-cleanup`](#async-cleanup) 的形参清理和正常退出步骤，不交付函数结果。已结束的生成器保留耗尽状态，不再进入用户体。

### async-yield

**逐项交付与恢复** `[DONE]`

`YieldStmt` 必须为 `yield expr;`，且直接属于[生成器体](#async-generators)。空 `yield;`、嵌套的普通函数或闭包内的 `yield`、清理体或独立编译期执行上下文中的 `yield` 均报编译错误。嵌套生成器重新判定，片段按[展开位置](08-comptime-and-metaprog.md#meta-quote-splice)判断。实际参与检查的分支见 [`gen-two-phase`](07-generics.md#gen-two-phase)。

1. 每次请求至多取得一项。以元素类型 `T` 为期望，按[普通按值实参](04-calls-and-lifecycle.md#call-arg-syntax)的初始化规则求值一次并形成独立的元素。移出具名拥有绑定须显式写 `yield move(x);`。表达式中的等待仍须满足 [`async-await`](#async-await)。
2. 完成该语句的[临时清理](04-calls-and-lifecycle.md#drop-order)后交付元素并暂停。已交付元素的清理由接收方负责。生成器的局部对象、已登记的 `defer` 和控制位置保留。再次取项从该语句之后恢复。`yield` 自身不构成[静态发散](05-expressions-and-flow.md#flow-noreturn)。
3. 在两次请求之间销毁生成器，按 [`async-cleanup`](#async-cleanup) 的块与形参退出顺序同步清理当前路径，跳过余下普通代码。若[异步取项](../std/generator.md#异步生成器)在等待中取消，先按同一规则撤销并收尾在途操作，再结束生成器。跨交付点的[任务组](../std/task.md#任务组)必须满足其退出条件。

```ink
from std.iter import Generator, AsyncGenerator, consume;
from std.task import Task, yieldNow;

generator func numbers() -> Generator[i32] {
    yield 1;
    yield 2;
}

async generator func paced() -> AsyncGenerator[i32] {
    for (x in consume(numbers())) {
        await yieldNow();
        yield x;
    }
}
```

### async-for-await

**异步逐项迭代** `[DONE]`

`ForStmt` 的 `for await (binding in expr)` 分支要求当前位置具有 [`await` 权限](#async-await)。源独立定型为 [`AsyncGenerator[T]`](#async-generators) 的拥有右值。具名源须显式移出。只接受 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in) 的按值绑定和元组解构，以 `T` 为 `Item`。源类型、地点、引用绑定或上下文不符均报编译错误。普通 `for` 不隐式等待，异步循环也不对产生源的 `Task` 自动解包。

1. 对源求值一次，交给循环私有的可写生成器槽。源临时的保留和退出清理顺序沿用 [`iter-for-in`](05-expressions-and-flow.md#iter-for-in) 的迭代器与源规则。
2. 每轮直接调用[异步生成器](../std/generator.md#异步生成器)的 `next()` 并[等待](#async-await)一次，按普通按值迭代处理可选结果、当轮绑定、解构和清理。无值时退出。正常落出或 `continue` 到本循环，在当轮清理后才发起下一次请求，循环体挂起期间不预取。
3. `break`、`return` 及跳至外层按[退出范围](04-calls-and-lifecycle.md#drop-order)清理，离开循环时销毁生成器。取消时先完成在途等待的[收尾](#async-cleanup)，再清理持有生成器的循环作用域。提前退出无需额外请求一项。

沿用上例声明，`sum()` 交付 `3`。若在累加后加 `break;`，只取到 `1`，随后销毁停在第一次 `yield` 处的生成器。

```ink
async func sum() -> Task[i32] {
    var total: i32 = 0;
    for await (n in paced()) {
        total += n;
    }
    return total;
}
```

### async-extensions

**库操作与同步清理的边界** `[DONE]`

[任务组](../std/task.md#任务组)、[竞争等待](../std/task.md#竞争等待)、[超时](../std/task.md#超时)、[回调适配](../std/task.md#回调适配)和[后台工作](../std/task.md#后台工作)通过普通库接口接入。调用这些接口不增加隐式等待点。[析构链](04-calls-and-lifecycle.md#drop-raii-aggregate)和 [`defer`](04-calls-and-lifecycle.md#drop-defer-control) 同步执行。需要等待的正常关闭步骤在普通执行路径显式发起，例如 `await connection.close();`。提前返回或取消不会补执行该语句，也不保证远端已提交数据。已发起操作的停止确认见 [`async-cleanup`](#async-cleanup)。
