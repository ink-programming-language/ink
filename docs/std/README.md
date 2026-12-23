# Ink 标准库

各页用 Ink 源码列出核心数据结构和接口，`{ /* ... */ }` 表示省略函数体。片段可以省略私有字段和私有构造器。文件名不指定 Ink 模块路径。已有实现见 [`src/std`](../../src/std)。

## std.builtin

- [`slice[T]` 与 `mut_slice[T]`](builtin.md#切片) 的长度和首地址
- [`string`](string.md#字节视图) 的字节长度和只读视图
- [`optional[T]`](optional.md#可选值) 的构造、取值、更新、拷贝与赋值

## std.core

- [整数上下界](numeric.md#整数上下界)、[浮点常量与位模式](numeric.md#浮点常量与位模式)、[字符构造](numeric.md#字符构造)
- [字符串扩展](string.md#字符串扩展)、[`CharIterator`](string.md#字符迭代器)、[C 字符串 `CString` 与 `tryCString`](string.md#c-字符串)
- [数组长度](core.md#数组长度)、[指针运算](core.md#指针运算)、[无检查借用](core.md#无检查借用)
- [数组与切片迭代](core.md#数组与切片迭代)、[数组与切片的成员包含](core.md#成员包含)
- [动态堆数组](memory.md#动态堆数组)、[槽位交换](memory.md#槽位交换)
- [范围类型](range.md#范围类型)、[范围包含](range.md#范围包含)、[范围迭代](range.md#范围迭代)
- [内置类型的 `toString()`](formatting.md#文本格式化)

## 上层标准库

以下各行用 `import` 后的规范包名标识根模块。包内查找见 [`basic-module-path`](../semantic/01-basic-concepts.md#basic-module-path)，构建输入见[标准库依赖](../architecture/toolchain/driver/inkc.md#arch-driver-bootstrap-identity)。

| 包与根模块 | 公开接口 |
| --- | --- |
| `std.task` | [任务](task.md#任务)、[本地执行器](task.md#本地执行器)、[让出与定时等待](task.md#让出与定时等待)、[并发等待](task.md#并发等待)、[任务组](task.md#任务组)、[竞争等待](task.md#竞争等待)、[超时](task.md#超时)、[回调适配](task.md#回调适配)和[后台工作](task.md#后台工作) |
| `std.iter` | [同步生成器](generator.md#同步生成器)、[同步迭代适配器](generator.md#同步迭代适配器)和[异步生成器](generator.md#异步生成器) |
| `std.collections` | [集合](collections.md#集合类型)包括 [`List`](collections.md#列表)、[`Map`](collections.md#映射) 和 [`Set`](collections.md#元素集合)，另见[通用接口](collections.md#通用接口)、[成员查询](collections.md#成员查询)、[迭代](collections.md#迭代)与[字面量构造](collections.md#字面量构造) |
| `std.memory` | [区域分配器 `Arena`](memory.md#区域分配器) |
| `std.concurrency` | [互斥锁与守卫](memory.md#互斥锁)、[内存序与线程栅栏](memory.md#内存序与线程栅栏)、[原子值](memory.md#原子值) |
| `std.math` | [数学库的浮点取余 `fmod`](numeric.md#浮点取余) |

## 语言文档

名称查找见[隐式 Prelude](../semantic/01-basic-concepts.md#basic-prelude-builtin)，内置原语和保留名称见[预声明清单](../semantic/01-basic-concepts.md#basic-prelude-reserved)。反射接口见[编译期反射](../semantic/10-reflection.md#meta-reflect-comptime)与[运行期反射](../semantic/10-reflection.md#reflect-runtime)。
