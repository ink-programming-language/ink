# `ink::frontend::preprocessor` Layer 1 条件预处理器

### arch-frontend-preprocessor

**预处理环境、条件裁剪输出与增量摘要契约** `[DONE]`

[`preprocess`](../../../src/include/ink/frontend/preprocessor/preprocessor.h) 在词法分析之后、主文法解析之前执行 [预处理文法](../../Ink-Preprocessor-Rules.bnf) 与 [`ct-preprocess-cond`](../../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond)，消费 `TokenizedBuffer` 并产出 `PreprocessedBuffer`。

## 核心类与既有接口

- **`PreprocessorEnvironment`**：只读 Stage 0 环境表，由 [`PackageCompiler`](../codegen/driver.md#arch-codegen-driver) 通过 `createStandard(const PreprocessorStandardOptions&)` 构造，读取目标、构建模式、Ink 版本、`feature.*` 与 `config.*` 键值。`defineTarget` 从 [`TargetContext`](../sema/session.md#arch-sema-target) 读取目标属性及 `enabledFeatures()`，所有构造入口共用该路径。
- **`preprocess`** 在调用期间借用环境，校验条件指令配对和条件表达式语法。按 [`ct-preprocess-cond`](../../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond) 决定是否求值及输出 Token。
- **嵌套预算**。指令和条件表达式共用 `FrontendContext::limits().PreprocessorMaxNestingDepth`。每层条件段、一元运算、表达式分组、调用和列表各占一层。条件头必需的圆括号和字面量、名称等叶子不增加深度。未选中的分支和短路操作数同样检查嵌套。预算为 1 时 `#if (true)` 可通过，预算为 2 时 `#if (+1 == -1)` 可通过深度检查。
- **超限恢复**。报告超限并标记本次预处理失败。迭代跳过超限条件段的剩余部分直至配对的 `#endif`，不对跳过的内容求值。保留外层分支状态并继续检查后续独立条件段。
- **`PreprocessedBuffer`**：保留选中分支 Token 的原始 `core::SourceRange` 与条件裁剪前的 `PrePruneOrdinal`；不合并被裁剪段隔开的两侧源码位置，从而自然保持[词法相邻性阻断](../../Ink-Lexical-Rules.md#12-与预处理器及主文法的词法接口契约)。

### arch-frontend-preproc-keys

**外部键的校验与归一化** `[DONE]`

[`PreprocessorStandardOptions`](../../../src/include/ink/frontend/preprocessor/preprocessor.h) 通过 `FeatureEntries`、`ConfigEntries` 接收有序条目。`normalizePreprocessorKey` 调用词法层的完整标识符识别和分类，执行 [`ct-preprocess-cond`](../../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond) 的键检查。保留输入位置及原拼写，在每一层先检查原始条目序列，再建映射，防止覆盖后无法诊断冲突。`createStandard` 和直接的 `defineFeature`、`defineConfig` 入口也须验证交付的表或单项，向配置调用者返回失败，禁止注入部分失败的批次。环境查询和[环境摘要](#面向-inkmeta-的环境摘要接口目标补充)都使用最终规范键。`TargetFeatures` 和 `target.hasFeature` 属于目标平台接口，不经过此入口。

## 面向 `.inkmeta` 的环境摘要接口（目标补充）

为支持[`.inkmeta` 的 `PreprocEnvDigest`](../inkmeta/schema.md#arch-inkmeta-reuse) 增量复用复验，`PreprocessorEnvironment` 与 `target.hasFeature` 回调共享有序且去重的只读特性快照。`computeDigest()` 采用无歧义定界编码计算 `llvm::SHA256`——先写内置目标特性查询可用标志 `HasTargetFeatureQuery(u8)`（`0x00`/`0x01`，由 `defineTarget` 置位，防止未注册 `target.hasFeature` 与注册了空特性集的环境摘要碰撞），再写 `Values.size()`（`u32` 小端），再对 `Values` 按键 UTF-8 字节序逐项写入 `Len(Key)(u32 小端) || Key || ValueTypeTag(u8) || CanonicalValueBytes`（`ValueTypeTag` 固定编码为 `0x01=Bool`、`0x02=Int64`、`0x03=String`、`0x04=Version`、`0x05=Enum`、`0x06=List`；`Bool` 编码为单字节 `0x00`/`0x01`，`Int64` 编码为 8 字节小端补码，字符串与枚举 `{TypeName, MemberName}` 各段带 `u32` 小端长度前缀，`Version` 按固定小端 `{Major: u32, Minor: u32, Patch: u32}` 编码，列表带 `u32` 小端项数且**每项均带独立 `ValueTypeTag(u8) || CanonicalValueBytes` 编码**），随后写 `TargetFeatures.size()`（`u32` 小端）及逐项 `Len(Feature)(u32 小端) || Feature`。构造函数与 `defineTarget` 注册内置 `version`/`target.hasFeature` 时调用私有 `registerBuiltinFunction(...)`。`defineFunction` 校验并按 NFC 规范化点分路径，拒绝非法路径或空回调并返回 `false`，不改变环境；若覆盖 `target.hasFeature` 则同步清除 `HasTargetFeatureQuery` 与 `TargetFeatures`。仅当外部调用方经公开 `defineFunction(...)` 注入或覆盖不可序列化的自定义宿主回调时，粘性置位 `HasOpaqueCustomFunction = true`（后续再次调用 `defineTarget` 亦不清零该粘性位）并使 `computeDigest()` 返回 `std::nullopt`（拒绝缓存复用）。

返回类型及成员签名见 [`PreprocessorEnvDigest` 和 `PreprocessorEnvironment`](../../../src/include/ink/frontend/preprocessor/preprocessor.h)。

## 诊断与回归

[诊断注册表](../../../src/include/ink/core/diagnostic/diagnostic_user.def)保留预处理错误的稳定编号。旧的双 Token 邻接诊断 `INK-PP0005` 已停用。

[预处理测试](../../../src/testcase/preprocessor/preprocessor_test.cpp)对照[预处理文法](../../Ink-Preprocessor-Rules.bnf)和 [`ct-preprocess-cond`](../../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond) 检查以下边界。

1. `Target` 默认取 `TargetContext::native()`。校验 RISC-V 架构、`target.backend`、不同环境构造入口的特性查询及摘要。省略版本参数的行为见[项目说明](../../../README.md)，CLI 管线须显式传入当前生效版本。
2. 对照[词法回归](tokenizer.md#词法回归)区分 `1 !in []` 与 `1 ! in []`，并验证一元正负号的深度边界。
3. 以 `true || ([([1])] == [])`、`true in [1 in [1]]` 和活跃的 `[1, "a"]` 检查语法消费与求值隔离。列表比较覆盖空表、同型与异型非空表。用列表左值和未定义右值检查 `in`、`!in` 的诊断顺序。
4. 核对选中 Token 的[裁剪前序号](tokenizer.md#token-的表示)和原始区间。按[键校验入口](#arch-frontend-preproc-keys)覆盖未引用的非法键、规范等价冲突、等价值和摘要一致性。
