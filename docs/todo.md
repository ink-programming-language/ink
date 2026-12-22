# TODO

1. 澄清常规字典按 [`Map.insert`](std/collections.md#映射) 覆盖重复键的约定是否适用于所有[自定义字典构造器](semantic/05-expressions-and-flow.md#op-collection-literal)。例如，`const x: MyDict = [1: 2, 1: 3];` 是否允许保留首值 `2`。
