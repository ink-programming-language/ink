# `ink-demangle` 符号反修饰器

- **源码路径**：`src/include/ink/toolchain/demangle/symbol_demangler.h`、`src/lib/toolchain/demangle/`、`src/tools/ink-demangle/`

---

### arch-inspect-demangle

**`SymbolDemangler` 解码契约与 `ink-demangle` 参数** `[DONE]`

符号修饰的编码文法、实体分类前缀、`TypeKey` 嵌入规则与短名压缩机制以 [`sema::SymbolMangler`](../../sema/types.md#arch-sema-mangler) 为唯一事实来源（SSOT）；本节仅定义对应的无异常逆向解码器、输出格式化选项与命令行接口。

## 解码约定

1. **前缀识别与平台剥离**：可按可选平台规则先剥离目标平台外部前缀（如 Mach-O / Win32 引导下划线），再识别 Ink 修饰前缀；不匹配 Ink 修饰规则的输入返回 `std::nullopt`（CLI 原样透传，不报错）。
2. `DemangledSymbol` 只填[修饰载荷](../../sema/types.md#arch-sema-mangler)或下述查表结果能够确定的字段。普通 `fn` 的声明键和实例键不足以恢复形参和返回类型，紧凑名查回原始载荷后也受同一限制。签名未知时 `SignatureSuffix` 为空，文本省略后缀，JSON 写 `null`，不输出猜测的 `()`。无法展开的紧凑名保留原种类标签和摘要。
3. **资源有界性**：解码器强制限制最大递归嵌套深度与单条输出字节上限，杜绝畸形外部符号触发栈溢出或内存放大。

## 可选的元数据查询

指定 `--with-meta` 时，`ink-demangle` 调用 `ink::inspect::buildSymbolLookup`。适配器对每份输入独立执行[格式与特性检查](../../inkmeta/schema.md#arch-inkmeta-reuse)，从[符号记录](../../inkmeta/schema.md#arch-inkmeta-link)构建只读索引。构建成功后将查询回调传给 `ink::demangle`，以去除平台前缀后的完整内部名检索。

- `CompactSymbol` 提供已核对的原始载荷，交回同一解码器。`RuntimeSymbol` 的 `SymbolTypeRef` 经[规范函数类型](../../inkmeta/schema.md#arch-inkmeta-container)提供具体签名，核对声明与实例身份后才能补全。显式 FFI 名不参与。查表时无需读取函数体。
- 只补充所给快照能唯一确定的信息。缺少关联包或没有匹配项时保留可恢复字段。多个输入为同名提供不同签名时省略签名，不按文件顺序选择。单个文件的记录损坏沿[元数据诊断](../../inkmeta/format.md#arch-inkmeta-diagnostics)报告，不视为未命中。

## 命令行语法与参数表

> 公共选项（`-h`/`--help`、`-V`/`--version`）与退出码见 [公共 CLI 契约](../diagnostics.md#arch-toolchain-cli-common)。

```text
ink-demangle [OPTIONS] [SYMBOLS...]
```

省略 `SYMBOLS` 时逐行从标准输入读取并替换行内匹配的 Ink 修饰符号后写至 stdout（适合管道过滤 `nm`/`objdump`/链接器报错）。

| 参数 | 说明 |
| --- | --- |
| `--no-types` | 隐藏已恢复的形参与返回类型后缀，保留实体身份中的泛型实参 |
| `--strip-hash` | 隐藏末尾消歧/紧凑压缩哈希后缀 |
| `--strip-leading-underscore` | 在解码前剥离单层平台引导下划线（Mach-O / Win32 符号表适用） |
| `--with-meta <PATH.inkmeta>` | 可重复传入 `.inkmeta`，用于展开紧凑名并按需补全签名 |
| `--format <text\|json>` | 输出纯文本或 JSON 结构化解码结果 |

## 核心类与核心接口

```cpp
namespace ink::toolchain::demangle
{
    using DemangledEntityKind = core::symbol::EntityKind;

    struct DemangleFormatOptions
    {
            bool IncludeModulePath = true;
            bool IncludeDeclDisambiguators = false;
            bool IncludeSynthTag = true;
            bool IncludeEntityPrefix = true;
            bool StripLeadingUnderscore = true;
            // v3 线格式不含目标指针宽度，跨目标调用方按需传入。
            std::size_t PointerByteWidth = 0U;
    };

    struct SymbolMetadata
    {
            std::vector<std::uint8_t> CanonicalPayload;
            std::string ModulePath;
            std::string SourcePath;
            std::uint32_t Line = 0;
            std::uint32_t Column = 0;
    };

    class SymbolLookup
    {
        public:
            virtual ~SymbolLookup() = default;
            virtual std::optional<SymbolMetadata> lookupByHash(std::string_view KindTag, std::string_view Sha256LowerHex) const = 0;
    };

    struct DemangledSymbol
    {
            DemangledEntityKind Kind = DemangledEntityKind::Function;
            std::string KindTag;
            bool IsHashed = false;
            bool ResolvedFromMetadata = false;
            std::string CanonicalModulePath;
            std::string QualifiedName;
            std::string SynthSuffix;
            std::uint32_t WrapLayerDepth = 0;
            std::string Formatted;
            std::optional<std::string> HashHex;
            std::optional<SymbolMetadata> Metadata;
    };

    class SymbolDemangler final
    {
        public:
            static constexpr std::size_t MaxRecursionDepth = 128U;
            static constexpr std::size_t MaxOutputBytes = 65536U;
            static constexpr std::size_t MaxDecodedTypeBytes = 1024U * 1024U;

            static std::optional<DemangledSymbol> parse(std::string_view MangledName, const SymbolLookup* Lookup = nullptr, const DemangleFormatOptions& Options = {});
            static std::string format(const DemangledSymbol& Symbol, const DemangleFormatOptions& Options = {});
            static std::string demangleLine(std::string_view Line, const SymbolLookup* Lookup = nullptr, const DemangleFormatOptions& Options = {});
    };
} // namespace ink::toolchain::demangle
```

下列适配器在 `ink::toolchain::inspect` 内实现（Stage 2+ 接入完整 `.inkmeta` 存储），返回的查找器拥有索引。反修饰器的头文件不引用 `inkmeta` 类型。

```cpp
namespace ink::toolchain::inspect
{
    std::expected<std::unique_ptr<demangle::SymbolLookup>, inkmeta::MetaError> buildSymbolLookup(std::span<const std::string> MetadataPaths);
} // namespace ink::toolchain::inspect
```

验收时固定模块、声明位置与名称，将 `f` 的参数和返回类型从 `i32` 改为 `i64`，选取两次 `fn` 载荷相同的样本。单独输入符号以及仅展开紧凑名时均无签名。分别提供对应版本元数据，才显示各自的签名。同时提供两版则省略冲突的签名。对逐行输入和单符号参数分别检查 `--no-types`。
