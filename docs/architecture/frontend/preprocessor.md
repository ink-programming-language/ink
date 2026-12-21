# `ink::frontend::preprocessor` Layer 1 条件预处理器

### arch-frontend-preprocessor

**预处理环境、条件裁剪输出与增量摘要契约** `[DONE]`

[`Preprocessor`](../../../src/include/ink/frontend/preprocessor/preprocessor.h) 在词法分析之后、主文法解析之前执行 [预处理文法](../../Ink-Preprocessor-Rules.bnf) 与 [`ct-preprocess-cond`](../../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond)，消费 `TokenizedBuffer` 并产出 `PreprocessedBuffer`。

## 核心类与既有接口

- **`PreprocessorEnvironment`**：只读 Stage 0 环境表，由 [`PackageCompiler`](../codegen/driver.md#arch-codegen-driver) 通过 `createStandard(const PreprocessorStandardOptions&)` 构造，读取 [`TargetContext`](../sema/session.md#arch-sema-target)（含 `Target.backend()`）、构建模式、Ink 版本、目标特性、`feature.*` 与 `config.*` 键值。
- **`Preprocessor`**：校验所有 `#if` / `#elif` / `#else` / `#endif` 嵌套结构与全部条件表达式语法（指令嵌套与 `CondExpr` 递归共用 `config.def` 中的 `PreprocessorMaxNestingDepth = 256` 计数器，含未选中分支内的嵌套指令结构），仅求值活跃且未短路的 `CondExpr`，裁剪未选中分支中的 `RAW_TOKEN`。
- **`PreprocessedBuffer`**：保留选中分支 Token 的原始 `core::SourceRange` 与条件裁剪前的 `PrePruneOrdinal`；不合并被裁剪段隔开的两侧源码位置，从而自然保持[词法相邻性阻断](../../Ink-Lexical-Rules.md#12-与预处理器及主文法的词法接口契约)。

## 面向 `.inkmeta` 的环境摘要接口（目标补充）

为支持[`.inkmeta` 的 `PreprocEnvDigest`](../inkmeta/schema.md#arch-inkmeta-reuse) 增量复用复验，`PreprocessorEnvironment` 须将 `TargetFeatures` 显式保存为排序去重的 `std::vector<std::string>`（而非仅捕获在 `Functions["target.hasFeature"]` 的 `std::function` 闭包中），并提供确定性摘要方法：采用无歧义定界编码计算 `llvm::SHA256`——先写内置目标特性查询可用标志 `HasTargetFeatureQuery(u8)`（`0x00`/`0x01`，由 `defineTarget` 置位，防止未注册 `target.hasFeature` 与注册了空特性集的环境摘要碰撞），再写 `Values.size()`（`u32` 小端），再对 `Values` 按键 UTF-8 字节序逐项写入 `Len(Key)(u32 小端) || Key || ValueTypeTag(u8) || CanonicalValueBytes`（`ValueTypeTag` 固定编码为 `0x01=Bool`、`0x02=Int64`、`0x03=String`、`0x04=Version`、`0x05=Enum`、`0x06=List`；`Bool` 编码为单字节 `0x00`/`0x01`，`Int64` 编码为 8 字节小端补码，字符串与枚举 `{TypeName, MemberName}` 各段带 `u32` 小端长度前缀，`Version` 按固定小端 `{Major: u32, Minor: u32, Patch: u32}` 编码，列表带 `u32` 小端项数且**每项均带独立 `ValueTypeTag(u8) || CanonicalValueBytes` 编码**），随后写 `TargetFeatures.size()`（`u32` 小端）及逐项 `Len(Feature)(u32 小端) || Feature`。构造函数与 `defineTarget` 注册内置 `version`/`target.hasFeature` 时改为调用私有 `registerBuiltinFunction(...)`；仅当外部调用方经公开 `defineFunction(...)` 注入或覆盖不可序列化的自定义宿主回调时，粘性置位 `HasOpaqueCustomFunction = true`（后续再次调用 `defineTarget` 亦不清零该粘性位）并使 `computeDigest()` 返回 `std::nullopt`（拒绝缓存复用）：

```cpp
namespace ink::frontend::preprocessor
{
    // 执行后端统一复用 ink::target::TargetBackend（内嵌于 TargetContext::backend()，见 sema/session.md#arch-sema-target）。
    struct PreprocessorEnvDigest
    {
            std::array<std::uint8_t, 32> Sha256{};

            bool operator==(const PreprocessorEnvDigest& Other) const noexcept = default;
    };

    // 补充至 PreprocessorEnvironment 的成员：
    // std::optional<PreprocessorEnvDigest> computeDigest() const;
} // namespace ink::frontend::preprocessor
```

## 诊断与当前实现差异

既有诊断码 `INK-PP0001`–`INK-PP0005` 登记在 [`diagnostic_user.def`](../../../src/include/ink/core/diagnostic/diagnostic_user.def)（其中 `INK-PP0005` `PreprocessorAdjacencyRequired` 仅用于现行双 Token `!` + `in` 临时解析，在 [`token.def`](tokenizer.md) 补齐独立 `BANG_IN` 后废弃）。

当前 [`preprocessor.h`](../../../src/include/ink/frontend/preprocessor/preprocessor.h) 与 [`preprocessor.cpp`](../../../src/lib/frontend/preprocessor/preprocessor.cpp) 相对 [`Ink-Preprocessor-Rules.bnf`](../../Ink-Preprocessor-Rules.bnf) 和 [`ct-preprocess-cond`](../../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond) 存在以下待对齐项：

1. **后端解耦、架构枚举与默认配置对齐**：`defineTarget` 须按 [`ct-preprocess-cond`](../../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond) 与 [`arch-sema-target`](../sema/session.md#arch-sema-target) 同步完成四项更新：① 从 `targetArchName` 与 `AllArch` 移除历史 `TargetArch.InkVM`；② 补入 `TargetArch.RiscV32` 与 `TargetArch.RiscV64`；③ 调用 `defineEnum("TargetBackend", ...)` 注册 `TargetBackend.AOT` / `TargetBackend.InkVM`；④ 从 `TargetContext::backend()` 注入 `target.backend` 与 `targetBackendName(...)`。`TargetContext::inkVM(...)` 重构为显式接收 `(TargetOS, TargetArch)` 后，`PreprocessorStandardOptions::Target` 默认值同步调整为 `TargetContext::native()`（不再调用零参 `inkVM()`）。`PreprocessorStandardOptions::InkVersion` 与 3 参 `createStandard` 重载按[项目说明](../../../README.md)默认取 `0.1.0`（不隐式读取 `config.def`），CLI 构建管线须显式传入当前生效版本。
2. **`!in` 单 Token 迁移**：待 [`token.def`](tokenizer.md) 补齐 `BANG_IN` 后，移除现行 `Bang` + `KwIn` + `areAdjacent` 临时分支及 `INK-PP0005` 调用，直接匹配 `TokenKind::BangIn`。
3. **条件表达式规则补齐（5 项）**：① 补齐一元 `+` 运算符（`CondUnaryExpr`）；② `parseCondList` **仅在活跃求值（`Evaluate == true`）时**依据元素求值结果类型拒绝嵌套列表元素（保障短路表达式如 `true || ([([1])] == [])` 与 `true in [1 in [1]]` 合法）；③ `parseCondList` **仅在活跃求值（`Evaluate == true`）时**拒绝异构非空列表（如 `[1, "a"]`）；④ 列表 `==` / `!=` 校验非空两侧元素类型一致；⑤ `parseCondComparisonExpr` 处理 `in` / `!in` 时先检查左操作数不得为列表（`Left->isList()`），再检查右操作数必须为列表（遵循 [`ct-preprocess-cond`](../../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond)“先检查左侧的名称和类型”）。
4. **条件裁剪前序号**：`PreprocessedBuffer` 需在输出 Token 中透传其在原始 `TokenizedBuffer` 中的 `PrePruneOrdinal`。
5. **环境摘要与显式特性存储**：`PreprocessorEnvironment` 需显式存储 `TargetFeatures` 并实现 `computeDigest()`。
