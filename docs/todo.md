# TODO

## 独占拥有指针

后续为标准库设计可移动的 `Box[T]`，在稳定地址拥有一个对象。确定构造、借用、释放与[分配器](semantic/03-memory-and-ownership.md#mem-new-delete)的契约后，再提供接口。首个验收用例是通过[任务按值交付](semantic/11-coroutines-and-async.md#async-result-storage)转交 `Box[Mutex]`，核对移动句柄没有改变所持对象地址。
