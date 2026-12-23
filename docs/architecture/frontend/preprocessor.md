# `ink::frontend::preprocessor` Layer 1 条件预处理器

### arch-frontend-preprocessor

**预处理环境、条件裁剪输出与增量摘要契约** `[DONE]`

[`Preprocessor`](../../../src/include/ink/frontend/preprocessor/preprocessor.h) 在词法分析之后、主文法解析之前执行 [预处理文法](../../Ink-Preprocessor-Rules.bnf) 与 [`ct-preprocess-cond`](../../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond)，消费 `TokenizedBuffer` 并产出 `PreprocessedBuffer`。

## 核心类与既有接口

- **`PreprocessorEnvironment`**：只读 Stage 0 环境表，由 [`PackageCompiler`](../codegen/driver.md#arch-codegen-driver) 通过 `createStandard(const PreprocessorStandardOptions&)` 构造，读取 [`TargetContext`](../sema/session.md#arch-sema-target)（含 `Target.backend()`）、构建模式、Ink 版本、目标特性、`feature.*` 与 `config.*` 键值。 `TargetFeatures` 取[目标接口](../sema/session.md#arch-sema-target)的 `enabledFeatures()`。
- **`Preprocessor`**：校验所有 `#if` / `#elif` / `#else` / `#endif` 嵌套结构与全部条件表达式语法（指令嵌套与 `CondExpr` 递归共用 `FrontendContext::limits().PreprocessorMaxNestingDepth` 计数器，含未选中分支内的嵌套指令结构），仅求值活跃且未短路的 `CondExpr`，裁剪未选中分支中的 `RAW_TOKEN`。
- **`PreprocessedBuffer`**：保留选中分支 Token 的原始 `core::SourceRange` 与条件裁剪前的 `PrePruneOrdinal`；不合并被裁剪段隔开的两侧源码位置，从而自然保持[词法相邻性阻断](../../Ink-Lexical-Rules.md#12-与预处理器及主文法的词法接口契约)。

### arch-frontend-preproc-keys

**外部键的校验与归一化** `[DONE]`

在向 [`PreprocessorStandardOptions`](../../../src/include/ink/frontend/preprocessor/preprocessor.h) 的 `Features`、`Configs` 写入前，经 `normalizePreprocessorKey` 调用词法层的完整标识符识别和分类，执行 [`ct-preprocess-cond`](../../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond) 的键检查。保留输入位置及原拼写，在每一层先检查原始条目序列，再建映射，防止覆盖后无法诊断冲突。`createStandard` 和直接的 `defineFeature`、`defineConfig` 入口也须验证交付的表或单项，向配置调用者返回失败，禁止注入部分失败的批次。环境查询和[环境摘要](#面向-inkmeta-的环境摘要接口目标补充)都使用最终规范键。`TargetFeatures` 和 `target.hasFeature` 属于目标平台接口，不经过此入口。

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

已有诊断登记见 [`diagnostic_user.def`](../../../src/include/ink/core/diagnostic/diagnostic_user.def)。

当前 [`preprocessor.h`](../../../src/include/ink/frontend/preprocessor/preprocessor.h) 与 [`preprocessor.cpp`](../../../src/lib/frontend/preprocessor/preprocessor.cpp) 相对 [`Ink-Preprocessor-Rules.bnf`](../../Ink-Preprocessor-Rules.bnf) 和 [`ct-preprocess-cond`](../../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond) 存在以下待对齐项：

1. **目标枚举与默认配置**。`defineTarget` 按 [`ct-preprocess-cond`](../../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond) 和 [`arch-sema-target`](../sema/session.md#arch-sema-target) 更新 `targetArchName` 与 `AllArch`，补入 `RiscV32` 和 `RiscV64`。用 `defineEnum("TargetBackend", ...)` 注册后端枚举，通过 `targetBackendName(...)` 将 `TargetContext::backend()` 映射到 `target.backend`。`PreprocessorStandardOptions::Target` 的默认值改为 `TargetContext::native()`。`PreprocessorStandardOptions::InkVersion` 与 3 参 `createStandard` 重载按[项目说明](../../../README.md)默认取 `0.1.0`（不隐式读取 `config.def`），CLI 构建管线须显式传入当前生效版本。
2. **`!in` 单 Token 迁移**。按[词法差异](tokenizer.md#当前实现与目标规则的差异)接入 `TokenKind::BangIn`，删除 `Bang` + `KwIn` + `areAdjacent` 临时分支，停用仅由该分支使用的 `INK-PP0005`（`PreprocessorAdjacencyRequired`）。同步迁移[预处理用例](../../../src/testcase/preprocessor/preprocessor_test.cpp)，对照[预处理文法](../../Ink-Preprocessor-Rules.bnf)验证 `1 !in []` 与 `1 ! in []`，保留后者的语法错误检查，移除对旧编号的断言。
3. **条件表达式迁移**。对照 `CondUnaryExpr` 补一元 `+`。`parseCondList` 用 `Evaluate` 隔离语法消费与元素类型检查，测试 `true || ([([1])] == [])`、`true in [1 in [1]]` 和活跃的 `[1, "a"]`。列表相等与不等覆盖空表、同型与异型非空表。`parseCondComparisonExpr` 在 `in`、`!in` 已取得左值后先按 [`ct-preprocess-cond`](../../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond) 完成左侧检查，再决定是否求值右侧。用左侧列表、右侧未定义名复验诊断顺序。
4. **条件裁剪前序号**：`PreprocessedBuffer` 需在输出 Token 中透传其在原始 `TokenizedBuffer` 中的 `PrePruneOrdinal`。
5. **环境摘要与显式特性存储**：`PreprocessorEnvironment` 需显式存储 `TargetFeatures` 并实现 `computeDigest()`。
6. **外部输入**。按[键校验入口](#arch-frontend-preproc-keys)补齐现有直接写表接口的错误返回与调用方检查。覆盖未引用的非法键、规范等价冲突、规范等价同值及摘要相等。
