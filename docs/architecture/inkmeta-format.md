# `.inkmeta` 二进制容器

### arch-inkmeta-format

**分区目录、记录索引、二进制编码与读写器接口** `[DONE]`

每个包产出一个 `.inkmeta` 二进制文件，按[分区用途](inkmeta.md#arch-inkmeta-container)将变长语义记录组织为可随机寻址的只读区段。文件固定采用**小端字节序（Little-Endian）**，与宿主及目标平台字节序无关。文件头、分区目录和各分区内的记录索引使用定长结构体实现 `O(1)` 随机定位；记录正文内部使用紧凑变长整数（无符号 `ULEB128` 与有符号 ZigZag `SLEB128`）编码计数、语法树节点和 HIR 序列。

**物理文件布局与定长表结构**

```text
┌──────────────────────────────────────────────────────────┐ 0
│ FileHeader (64 字节定长)                                 │
├──────────────────────────────────────────────────────────┤ Section[0].Offset
│ 分区 0: 记录正文区 [0, IndexOffset - Offset)             │
│         记录索引表 RecordEntry[RecordCount] (16B × N)   │
├──────────────────────────────────────────────────────────┤ Section[1].Offset
│ 分区 1 ... 分区 K-1                                      │
├──────────────────────────────────────────────────────────┤ DirectoryOffset
│ 分区目录表 SectionEntry[SectionCount] (32B × K)          │
└──────────────────────────────────────────────────────────┘ FileSize
```

| 结构 | 字节大小 | 字段与固定布局（小端） |
| --- | --- | --- |
| `FileHeader` | 64 B | `Magic[8] = "INKMETA\0"`、`FormatMajor: u16 = 1`、`FormatMinor: u16 = 0`、`HeaderSize: u16 = 64`、`SectionCount: u16`、`RequiredFeatures: u64`、`OptionalFeatures: u64`、`FileSize: u64`、`DirectoryOffset: u64`、`PayloadHash64: u64`（覆盖 `[64, FileSize)` 的 64 位完整性校验值）、`Reserved: u64 = 0` |
| `SectionEntry` | 32 B | `Kind: u16`（`MetaSectionKind`）、`Flags: u16`（Bit 0 为 `Required`）、`RecordCount: u32`、`Offset: u64`（相对文件起点）、`Size: u64`（含正文与本区索引表）、`IndexOffset: u64`（相对文件起点） |
| `RecordEntry` | 16 B | `RecordKind: u16`（`MetaRecordKind`）、`RecordFlags: u16`、`Size: u32`（记录正文字节数）、`OffsetInSection: u64`（相对所属分区 `Offset` 的字节偏移） |
| `LocalRef` | 5 B（落盘）/ 8 B（内存） | `SectionKind: u8` + `RecordIndex: u32`。`SectionKind == 0 && RecordIndex == 0` 专用于空引用 `LocalRef::null()`，与任意有效分区的第 `0` 号记录严格区分 |

目录和索引分别由连续的 `SectionEntry` 和 `RecordEntry` 项组成。分区的物理顺序不表示声明顺序。`LocalRef` 可以跨区引用，同一条字符串、类型或片段记录可由多处共享。

**14 个标准分区编号（`MetaSectionKind`）**

| 编号 | 枚举项 | 必需性 | 允许存放的主要 `MetaRecordKind` |
| --- | --- | --- | --- |
| `1` | `Manifest` | `Required` | `PackageManifest`、`DependentPackage`、`CompanionArtifact` |
| `2` | `Modules` | `Required` | `ModuleHeader`、`ModuleImportEdge`、`LexicalScope` |
| `3` | `Names` | `Required` | `Utf8String`、`RawByteBlob`、`NameBucket`、`ModuleExtensionIndex` |
| `4` | `Decls` | `Required` | `DeclHeader`、`FunctionDetail`、`SignatureDetail`、`ParamDetail`、`VarDetail`、`ExtendDetail` |
| `5` | `Types` | `Required` | `CanonicalType`、`NominalTypeDetail`、`InstanceTypeRef`、`ClosureCaptureDetail` |
| `6` | `Layouts` | `Required` | `ConcreteTypeLayout`、`ClassVTable`、`StaticInterfaceTable`、`InterfaceIndex` |
| `7` | `Symbols` | `Required` | `RuntimeSymbol`、`OdrVerificationDigest`、`StartupInitHook` |
| `8` | `Templates` | `Required` | `TemplateHeaderRecord`、`TemplateShape`、`Phase1BindingTable`、`PendingExpansion` |
| `9` | `Bodies` | `Required` | `TemplateAstBody`、`CheckedHirEvalBody`、`StandaloneSyntaxExpr` |
| `10` | `Fragments` | `Required` | `QuoteTemplate`、`ConstructedCodeFragment`、`FragmentSubstitution` |
| `11` | `Origins` | `Required` | `SourceFileLineTable`、`TokenOrigin`、`HygieneContext` |
| `12` | `Attributes` | `Required` | `AttributeDefRecord`、`AppliedAttrRecord` |
| `13` | `Values` | `Required` | `ConstScalarOrString`、`ConstAggregateOrUnion`、`ConstMetaHandle`、`ConstSymbolicPtrOrSlice`、`ComptimeReadonlySlot` |
| `14` | `Dependencies` | `Optional` | `ItemContentVersion`、`QueryResultDepRecord`、`ExternalFileDepRecord`、`ArtifactSymbolDepRecord` |

**校验顺序**

所有区间均为半开区间。读取或分配前检查偏移、长度和项数，确保加法、乘法与整数转换均不溢出。

1. **打开文件时检查目录。** 核对魔数、格式版本、完整性哈希和 `RequiredFeatures`，确认 `FileSize` 等于实际文件长度。从 `DirectoryOffset` 开始的 `SectionCount` 项构成目录。文件头、目录及所有分区均须在文件内且互不重叠。拒绝重复的分区种类及缺少必需分区的文件。遇到未知分区时，若标为 `Required` 则加载失败，否则可跳过。可跳过的分区不能是必需记录的唯一来源。
2. **首次使用分区时检查整张索引。** 从 `IndexOffset` 开始的 `RecordCount` 项须全部落在该区的 `Size` 范围内。逐项核对 `RecordKind` 是否适用于本区，并检查所有记录的数据范围均在区内、互不重叠且不覆盖索引。此步无需读取记录正文。
3. **按引用解码记录。** 仅可选字段允许空引用。对非空 `LocalRef`，确认目标分区存在且可读、序号满足 `0 ≤ RecordIndex < RecordCount`，再将索引中的 `RecordKind` 与引用字段要求的种类比对。即使命中解码缓存也要检查种类。解码不得越过本条记录的边界。按[记录引用与身份恢复](inkmeta.md#arch-inkmeta-identity)核对外部引用，校验通过后才缓存结果。

文件截断、读取失败或任一步校验失败时，停止本次读取，向[加载与失效流程](inkmeta.md#arch-inkmeta-reuse)返回原因及已知的文件、分区和记录位置，不返回部分解码结果。

**容器读写核心类**

```cpp
namespace ink::inkmeta
{
    enum class MetaSectionKind : std::uint16_t
    {
        None = 0,
        Manifest = 1,
        Modules = 2,
        Names = 3,
        Decls = 4,
        Types = 5,
        Layouts = 6,
        Symbols = 7,
        Templates = 8,
        Bodies = 9,
        Fragments = 10,
        Origins = 11,
        Attributes = 12,
        Values = 13,
        Dependencies = 14,
    };

    enum class MetaRecordKind : std::uint16_t
    {
        Invalid = 0,
        PackageManifest = 1,
        DependentPackage = 2,
        CompanionArtifact = 3,
        ModuleHeader = 10,
        ModuleImportEdge = 11,
        LexicalScope = 12,
        Utf8String = 20,
        RawByteBlob = 21,
        NameBucket = 22,
        ModuleExtensionIndex = 23,
        DeclHeader = 30,
        FunctionDetail = 31,
        SignatureDetail = 32,
        ParamDetail = 33,
        VarDetail = 34,
        ExtendDetail = 35,
        CanonicalType = 40,
        NominalTypeDetail = 41,
        InstanceTypeRef = 42,
        ClosureCaptureDetail = 43,
        ConcreteTypeLayout = 50,
        ClassVTable = 51,
        StaticInterfaceTable = 52,
        InterfaceIndex = 53,
        RuntimeSymbol = 60,
        OdrVerificationDigest = 61,
        StartupInitHook = 62,
        TemplateHeaderRecord = 70,
        TemplateShape = 71,
        Phase1BindingTable = 72,
        PendingExpansion = 73,
        TemplateAstBody = 80,
        CheckedHirEvalBody = 81,
        StandaloneSyntaxExpr = 82,
        QuoteTemplate = 90,
        ConstructedCodeFragment = 91,
        FragmentSubstitution = 92,
        SourceFileLineTable = 100,
        TokenOrigin = 101,
        HygieneContext = 102,
        AttributeDefRecord = 110,
        AppliedAttrRecord = 111,
        ConstScalarOrString = 120,
        ConstAggregateOrUnion = 121,
        ConstMetaHandle = 122,
        ConstSymbolicPtrOrSlice = 123,
        ComptimeReadonlySlot = 124,
        ItemContentVersion = 130,
        QueryResultDepRecord = 131,
        ExternalFileDepRecord = 132,
        ArtifactSymbolDepRecord = 133,
    };

    struct LocalRef
    {
            MetaSectionKind SectionKind = MetaSectionKind::None;
            std::uint32_t RecordIndex = 0;

            static constexpr LocalRef null() noexcept
            {
                return {MetaSectionKind::None, 0};
            }

            constexpr bool isNull() const noexcept
            {
                return SectionKind == MetaSectionKind::None;
            }
    };

    struct MetaError
    {
            std::string Message;
            MetaSectionKind Section = MetaSectionKind::None;
            std::uint32_t RecordIndex = 0xFFFF'FFFFU;
            std::uint64_t ByteOffset = 0;
    };

    class RecordPayloadWriter final
    {
        public:
            RecordPayloadWriter() = default;

            void writeU8(std::uint8_t Value);
            void writeU16LE(std::uint16_t Value);
            void writeU32LE(std::uint32_t Value);
            void writeU64LE(std::uint64_t Value);
            void writeULEB128(std::uint64_t Value);
            void writeSLEB128(std::int64_t Value);
            void writeLocalRef(LocalRef Ref);
            void writeBytes(std::span<const std::uint8_t> Data);

            std::span<const std::uint8_t> bytes() const noexcept;
            void clear() noexcept;

        private:
            std::vector<std::uint8_t> Buffer;
    };

    class RecordPayloadReader final
    {
        public:
            explicit RecordPayloadReader(std::span<const std::uint8_t> Slice) noexcept;

            bool readU8(std::uint8_t& OutValue) noexcept;
            bool readU16LE(std::uint16_t& OutValue) noexcept;
            bool readU32LE(std::uint32_t& OutValue) noexcept;
            bool readU64LE(std::uint64_t& OutValue) noexcept;
            bool readULEB128(std::uint64_t& OutValue) noexcept;
            bool readSLEB128(std::int64_t& OutValue) noexcept;
            bool readLocalRef(LocalRef& OutRef) noexcept;
            bool readBytes(std::size_t Count, std::span<const std::uint8_t>& OutSlice) noexcept;
            bool atEnd() const noexcept;

        private:
            std::span<const std::uint8_t> Data;
            std::size_t Cursor = 0;
    };

    class InkMetaContainerWriter final
    {
        public:
            InkMetaContainerWriter() = default;

            LocalRef reserveRecordSlot(MetaSectionKind Section, MetaRecordKind Kind);
            bool fillReservedRecord(LocalRef Slot, MetaRecordKind Kind, std::span<const std::uint8_t> Payload);
            LocalRef appendRecord(MetaSectionKind Section, MetaRecordKind Kind, std::span<const std::uint8_t> Payload);

            std::expected<void, MetaError> writeAtomicallyToFile(std::string_view FinalPath, std::uint64_t RequiredFeatures, std::uint64_t OptionalFeatures);

        private:
            struct SectionBuffer
            {
                    bool Required = true;
                    std::vector<std::uint8_t> PayloadBytes;
                    std::vector<struct RecordEntry> Records;
            };

            std::array<SectionBuffer, 15> Sections{};
    };

    class InkMetaContainerReader final
    {
        public:
            static std::expected<std::unique_ptr<InkMetaContainerReader>, MetaError> openFile(std::string_view FilePath);
            static std::expected<std::unique_ptr<InkMetaContainerReader>, MetaError> openMemory(std::shared_ptr<const std::vector<std::uint8_t>> Buffer);

            std::uint64_t payloadHash64() const noexcept;
            bool hasSection(MetaSectionKind Section) const noexcept;
            std::uint32_t recordCount(MetaSectionKind Section) const noexcept;
            std::expected<RecordPayloadReader, MetaError> readRecord(LocalRef Ref, MetaRecordKind ExpectedKind);

        private:
            std::optional<MetaError> validateDirectory();
            std::optional<MetaError> ensureSectionIndexValidated(MetaSectionKind Section);

            std::shared_ptr<const std::vector<std::uint8_t>> Storage;
            std::uint64_t PayloadHash = 0;
            std::array<bool, 15> SectionPresent{};
            std::array<bool, 15> SectionValidated{};
            std::array<struct SectionEntry, 15> Directory{};
    };
} // namespace ink::inkmeta
```

**建议的验收场景**

| 输入 | 预期结果 |
| --- | --- |
| 同一合法文件分别增加未知可选分区和未知必需分区，已有记录均不引用它 | 前者可跳过新增分区，后者在打开文件时失败 |
| 索引起点位于区内，但最后一项越过区尾，或两条记录的数据范围重叠 | 首次使用分区时失败，无需解码正文 |
| `SignatureRef` 误指同区已缓存的 `ParamDetail` 记录 | 即使序号有效，也因目标种类不符而失败 |
