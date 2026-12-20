# `.inkmeta` 二进制容器

### arch-inkmeta-format

**分区目录、记录索引与读取校验** `[OPEN]`

建议每个包使用一个文件，按[分区用途](inkmeta.md#arch-inkmeta-container)组织变长记录。下列结构只描述定位和校验所需的逻辑字段。魔数取值、字段宽度与字节序、分区和记录种类编号、版本兼容矩阵待定。

```text
Header   { Magic, FormatVersion, RequiredFeatures, FileSize, DirectoryOffset, SectionCount }
Section  { Kind, Required, Offset, Size, RecordCount, IndexOffset }
Record   { RecordKind, OffsetInSection, Size }
LocalRef { SectionKind, RecordIndex }
```

目录和索引分别由连续的 `Section` 和 `Record` 项组成。`DirectoryOffset`、`Section.Offset` 和 `IndexOffset` 相对文件起点，`OffsetInSection` 相对所属分区起点。分区的物理顺序不表示声明顺序。`LocalRef` 可以跨区引用，同一条字符串、类型或片段记录可由多处共享。空引用与第 0 条记录分开编码。

**校验顺序**

所有区间均为半开区间。读取或分配前检查偏移、长度和项数，确保加法、乘法与整数转换均不溢出。

1. **打开文件时检查目录。** 核对魔数、格式版本和必需特性，确认 `FileSize` 等于实际文件长度。从 `DirectoryOffset` 开始的 `SectionCount` 项构成目录。文件头、目录及所有分区均须在文件内且互不重叠。拒绝重复的分区种类及缺少必需分区的文件。遇到未知分区时，若标为 `Required` 则加载失败，否则可跳过。可跳过的分区不能是必需记录的唯一来源。
2. **首次使用分区时检查整张索引。** 从 `IndexOffset` 开始的 `RecordCount` 项须全部落在该区的 `Size` 范围内。逐项核对 `RecordKind` 是否适用于本区，并检查所有记录的数据范围均在区内、互不重叠且不覆盖索引。此步无需读取记录正文。
3. **按引用解码记录。** 仅可选字段允许空引用。对非空 `LocalRef`，确认目标分区存在且可读、序号满足 `0 ≤ RecordIndex < RecordCount`，再将索引中的 `RecordKind` 与引用字段要求的种类比对。即使命中解码缓存也要检查种类。解码不得越过本条记录的边界。按[记录引用与身份恢复](inkmeta.md#arch-inkmeta-identity)核对外部引用，校验通过后才缓存结果。

文件截断、读取失败或任一步校验失败时，停止本次读取，向[加载与失效流程](inkmeta.md#arch-inkmeta-reuse)返回原因及已知的文件、分区和记录位置，不返回部分解码结果。

**建议的验收场景**

| 输入 | 预期结果 |
| --- | --- |
| 同一合法文件分别增加未知可选分区和未知必需分区，已有记录均不引用它 | 前者可跳过新增分区，后者在打开文件时失败 |
| 索引起点位于区内，但最后一项越过区尾，或两条记录的数据范围重叠 | 首次使用分区时失败，无需解码正文 |
| `SignatureRef` 误指同区已缓存的 `Parameter` 记录 | 即使序号有效，也因目标种类不符而失败 |
