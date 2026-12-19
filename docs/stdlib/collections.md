# 标准库集合

### stdlib-contains

**`Map` 和 `Set` 的成员包含** `[DONE]`

[上层标准库](../semantic/01-basic-concepts.md#basic-prelude-builtin)的集合按各自的查找约束提供[成员包含协议](../semantic/05-expressions-and-flow.md#op-protocol-table)。

| 集合类型 | 查询形参 | 命中条件 |
| --- | --- | --- |
| `Map[K, V]` | `key: &const K` | 仅按该映射的键查找规则匹配 `key`，即使 `K` 和 `V` 相同 |
| `Set[T]` | `item: &const T` | 按该集合的元素查找规则找到 `item` |

查询 `Map` 中是否存在某个值可用普通方法 `containsValue`。

下例假设已导入这两种集合，且 `i32` 满足各自的查找约束。

```ink
func lookupDemo(ids: &const Set[i32]) -> bool {
    const m: Map[i32, i32] = [1: 2];
    _ = 1 in m;                // true
    _ = 2 in m;                // false
    _ = m.containsValue(2);    // true
    return 1 in ids;
}
```
