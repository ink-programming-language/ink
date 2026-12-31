# `ink.toml` 工程清单、`ink.lock` 锁文件与包源解析

- **源码路径**：`src/include/ink/toolchain/workspace/`（`manifest.h`、`lockfile.h`、`source_discovery.h`）、`src/lib/toolchain/workspace/`

---

### arch-workspace-manifest

**`ink.toml` 清单模式与 `ManifestLoader`** `[DONE]`

本节是 `ink.toml` 结构与字段语义的**唯一事实来源（SSOT）**。清单编码必须为严格 UTF-8（无 BOM），语法或必填字段错误报 [`INK-W0002`](../diagnostics.md#工程与工作区诊断码表-ink-w)。

## 清单节与字段定义

| 节 | 关键字段 | 约束与编译器映射 |
| --- | --- | --- |
| `[package]` | `name`、`version`、[`ink-version`](#最低语言版本)、`kind`（`lib`\|`bin`\|`staticlib`\|`dylib`）、`src-root`（默认 `"src"`）、[`unit-tests`、`integration-tests` 与 `ui-tests`](#arch-workspace-test-roots)、`no-core`（默认 `false`） | `name` 须为合法 NFC 标识符段且不得占用[标准库保留包名](../driver/inkc.md#arch-driver-bootstrap-identity)（冲突报 [`INK-W0006`](../diagnostics.md#工程与工作区诊断码表-ink-w)）；`version` 为 `Major.Minor.Patch` |
| `[workspace]` | `members`、`exclude`、`default-members`、[`dependencies`（共享依赖表）](#arch-workspace-shared-dependencies) | 工作区根可为虚拟工作区（无 `[package]`）或含根包的工作区；所有成员共享同一 `ink.lock` 与 `target/` 缓存根 |
| `[dependencies]` / `[dev-dependencies]` | 依赖名映射到来源字段（`path`、`git` 与 `rev`、`meta`、`index`、`sysroot`）、`version`、`resource-root`、`features`、`default-features` 或[共享条目](#arch-workspace-shared-dependencies) | 见[依赖输入](#依赖声明与求解输入)、[无源码发行物](#arch-workspace-variant-discovery)与[标准库依赖](#arch-workspace-std-dependencies)。特性字段交给[工作区特性求值](#arch-workspace-features)。跨包依赖图必须无环（[`INK-W0004`](../diagnostics.md#工程与工作区诊断码表-ink-w)） |
| `[features]` | `<feat> = ["other_feat", "dep_pkg/feat"]`、`default = [...]` | 声明本包合法特性名及传递激活关系，见[工作区特性求值](#arch-workspace-features) |
| `[config]` | `<dotted.key> = <bool \| int \| string>` | 声明本包 Layer 1 `config.<path>` 默认值；CLI `--config` 可覆写 |
| `[comptime]` | `allow-abs-io`、`allow-outside-io`、`max-steps`、`max-call-depth`、`max-heap-bytes`、`max-heap-slots`、`max-template-depth` | 前两项为布尔值，按[读取授权](#arch-workspace-comptime-access)合成权限。五项上限为 TOML 整数，保留各自输入，按[请求级配置](../../sema/session.md#arch-sema-config)选择并解析 |
| `[profile.<name>]` | `inherits`、`build-mode`（`debug`\|`release`）、`opt-level`（`0`–`3`）、`debug-info`（`none`\|`line-tables`\|`full`）、`reloc-model`、`code-model`、`strip` | 内置 `debug` 与 `release` 两套[默认档案](#arch-workspace-profile-defaults)，可自定义扩展档案；未知档案名报 [`INK-W0007`](../diagnostics.md#工程与工作区诊断码表-ink-w) |
| `[native]` | `search-dirs`、`libs`、`link-args` | 由[原生输入合并](scheduler.md#arch-workspace-native-inputs)交给链接驱动 |
| `[[native.providers]]` | `target`、`library`、`kind`、`symbols` | `kind` 取 `static` 或 `dylib`。字段映射和符号匹配见[COFF 提供方式](../../codegen/emit.md#arch-codegen-coff-dll) |
| `[test.cases."<规范用例键>"]` | 由[测试用例配置](../quality/testing.md#测试用例配置)定义 | 只提供本包的测试策略 |

> [!NOTE]
> 当前实现已支持本地路径（`path`）、本地或远程预编译产物（`meta`/`index`）、本地源码目录索引以及标准库（`sysroot`）依赖；`git` 仓库依赖拉取与远程源码归档（`source.archive`）自动解包尚未实现，遇到时会显式报 [`INK-W0005`](../diagnostics.md#工程与工作区诊断码表-ink-w) 中止。

```toml
[[native.providers]]
target = "x86_64-pc-windows-msvc"
library = "counter"
kind = "dylib"
symbols = ["count", "read_count"]
```

## 最低语言版本

`[package].ink-version` 是可选的三段数值版本字符串，写入 `PackageManifestSpec::RequiredInkVersion`。它给出源码包要求的最低 Ink 语言版本，省略时不附加下限。`WorkspaceResolver` 对每个参与求解的源码节点，将当前工具实际支持的语言版本集合与该下限及以上版本取交集。由 `WorkspaceResolver::supportedLanguageVersions()` 返回当前工具内置的只读能力表，不能用工具自身发行号或 [`--ink-version` 的预处理值](../driver/inkc.md#arch-driver-inkc)代替。交集为空的候选不可用。无解时报 [`INK-W0005`](../diagnostics.md#工程与工作区诊断码表-ink-w)，注明依赖路径、要求和可用版本。无源码产物走[包兼容核验](../../inkmeta/schema.md#arch-inkmeta-reuse)。

用下限 `1.2.0` 的依赖测试。工具支持 `1.2.0` 或仅支持 `1.3.0` 时可通过此项，最高仅支持 `1.1.0` 时即使注入 `1.2.0` 也不能通过。另用格式错误与缺省字段分别核对清单解析和无额外限制。

### arch-workspace-comptime-access

**编译期读取的请求与授权** `[DONE]`

对[工程图](scheduler.md#arch-workspace-scheduler)中每个规范包名分别合成绝对路径和包外读取两项权限。每项由本包 `[comptime]` 请求与本次构建显式批准上限取交集，IDE 请求再与[本地授权](../ide/lsp.md#命令行语法与参数表)相交。未请求或未获批准均关闭。同一包名在不同图中用各图实际选中的包重新计算。普通清单、依赖、缓存和已发布包都不能授予权限。无源码输入只从[`PackageManifest.ComptimeFileRequest`](../../inkmeta/schema.md#arch-inkmeta-reuse)取其声明请求。

构建侧通过[共享参数](scheduler.md#arch-workspace-cli)传入 `BuildPlanOptions::FileAccessGrants`，独立请求的输入见 [`inkc`](../driver/inkc.md#arch-driver-inkc)。`PackageManifestSpec::ComptimeFileRequest` 保存原请求，分别来自 `allow-abs-io` 与 `allow-outside-io`。将合成结果写入各执行会话的 `SemaSessionOptions::PackageFileAccess`，覆盖所需来源包和执行包。[实际访问](../../../semantic/08-comptime-and-metaprog.md#ct-limits-io)和[来源追踪](../../sema/comptime.md#arch-sema-file-reads)使用同一份冻结输入。改变批准后，按[构建输入](../../inkmeta/schema.md#arch-inkmeta-reuse)和[快照复验](../ide/analysis.md#arch-ide-snapshot-inputs)重查，不能用历史许可重新打开文件。

令 A 消费 B，二者都请求包外读取。分别只批准 A、只批准 B、全部批准、都不批准。在 B 本包直接读、A 中实例化 B 的模板和拼接 B 生成的 `quote` 三处测试同一包外相对路径。分别核对所需许可、原始调用位置及拒绝诊断。保持批准再关闭 B 的请求，以及热缓存中只撤销 B 的批准，核对两次都不能沿用原读值。单独用包内绝对路径交换测试另一项权限。

### arch-workspace-profile-defaults

**构建档案的默认值与覆盖顺序** `[DONE]`

| 内置档案 | `build-mode` | `opt-level` | `debug-info` | `reloc-model` | `code-model` | `strip` |
| --- | --- | --- | --- | --- | --- | --- |
| `debug` | `debug` | `0` | `full` | `default` | `small` | `false` |
| `release` | `release` | `2` | `line-tables` | `default` | `small` | `false` |

同次构建使用工作区根清单的档案。独立包以自身为根。非根成员声明 `[profile.*]` 报 [`INK-W0002`](../diagnostics.md#工程与工作区诊断码表-ink-w)，外部依赖的档案不覆盖消费工程。`ManifestLoader` 先用根清单显式设置的字段覆盖内置档案的相应默认值。自定义档案从 `inherits` 指定的父档案取得已展开的值，再用自己的显式设置覆盖相应字段。自定义档案省略 `inherits` 时以 `debug` 为基础。继承环或清单引用不存在的父档案报 `INK-W0002`。完成展开后把完整的 `ProfileSpec` 写入 `WorkspaceManifestSpec::Profiles`。

[命令行选择](scheduler.md#arch-workspace-cli)取得档案后，最后应用本次显式传入的对应选项。只覆盖传入的字段，显式 `false` 也生效。`reloc-model` 的实际取值见[目标与产物用途](../../codegen/driver.md#arch-codegen-reloc-model)。调试和剥离选项的组合见[最终调试产物](../ecosystem/debug.md#arch-ecosystem-debug-delivery)。

```toml
[profile.shipping]
inherits = "release"
opt-level = 3
debug-info = "none"
strip = true
```

对无其他档案设置的工程分别跑默认构建、`--release` 和 `--profile shipping`。第三组沿用 `release` 的构建模式、重定位和代码模型。再将根档案中的优化等级与命令行设为不同值，按生效配置核对预处理环境、[构建指纹](scheduler.md#构建指纹与代际缓存布局)、[后端复用](../../inkmeta/schema.md#arch-inkmeta-reuse)与[链接参数](../driver/linker.md#arch-driver-linker)。

## 工作区成员选择

`ManifestLoader` 将成员目录规范化为相对于工作区根的唯一路径。有根包时纳入根目录，先展开 `members` 并应用 `exclude`，再校验 `default-members` 是有效成员子集。按确定顺序保存完整列表与默认列表。未指定默认列表时使用全部有效成员，显式空列表保留为空。无效条目报 [`INK-W0002`](../diagnostics.md#工程与工作区诊断码表-ink-w)。

`WorkspaceResolver` 先选构建根，再补传递依赖。`--workspace` 选全部有效成员，显式 `-p` 只选指定的有效成员，两者互斥。都未给定时选默认列表。被排除的目录不能通过默认列表或 `-p` 重新成为成员。验证 `members = ["A", "B", "C"]`、`exclude = ["C"]`、`default-members = ["A"]` 的虚拟工作区，分别得到默认 A、指定 B、全部 A 和 B。

## 依赖声明与求解输入

`ManifestLoader` 将普通和开发依赖分别写入 `Dependencies` 和 `DevDependencies`，用 `DependencyDecl::VersionReq` 保存约束原文。`WorkspaceResolver` 按[请求范围](#arch-workspace-dev-dependencies)确定参与求解的边，按[依赖版本约束](#arch-workspace-version-req)与[锁文件](#arch-workspace-lockfile)选定来源和版本。构建、检查、测试和 IDE 消费对应的[工程图](scheduler.md#arch-workspace-scheduler)，不在下游重新解释原始声明。

`path`、`git`、`meta`、`index` 和 `sysroot` 标明不同来源。字符串简写 `A = "^1.2.3"` 等价于 `A = { version = "^1.2.3" }`。只给出 `version` 的依赖从[配置的仓库](scheduler.md#arch-workspace-remote-registry)求解。无源码消费时可用 `resource-root` 指定[资源根](../../inkmeta/schema.md#arch-inkmeta-reuse)。

### arch-workspace-std-dependencies

**工程显式依赖上层标准库** `[DONE]`

```toml
[dependencies]
"std.collections" = { sysroot = true }
```

用带引号的完整包名作为一个 TOML 键。`sysroot = true` 选择[目标 Sysroot](../driver/inkc.md#arch-driver-target-sysroot) 中的[上层标准库发行物](../ecosystem/debug.md#arch-ecosystem-std-delivery)。按[保留名与自举依赖](../driver/inkc.md#arch-driver-bootstrap-identity)识别规范包名，读取所选清单与固定依赖闭包。工作区将显式选择的包加入消费节点的直接边，源码访问仍依[模块导入](../../../semantic/01-basic-concepts.md#basic-module-path)处理。普通工程不能用本地同名包冒充标准库。

用上例核对 `std.collections` 的[依赖记录](../../inkmeta/schema.md#arch-inkmeta-dependency-edges)和显式导入。保持清单不变，移走对应目标的发行物，检查 [Sysroot 定位诊断](../driver/inkc.md#arch-driver-target-sysroot)。

### arch-workspace-shared-dependencies

**工作区共享依赖的继承** `[DONE]`

`[workspace.dependencies]` 仅提供可引用的条目。成员在普通或开发依赖中以同名的 `workspace = true` 显式引用时才产生相应的边。继承时只允许追加 `features`，与共享条目取并集。来源、版本和 `default-features` 原样保留。引用不存在的条目或同时另设来源、版本、默认特性等字段报 [`INK-W0002`](../diagnostics.md#工程与工作区诊断码表-ink-w)。

`ManifestLoader` 按声明所在清单的目录解析相对路径。加载工作区成员时传入根清单的共享表，在生成 `PackageManifestSpec` 前展开条目，保留声明与引用位置。未引用共享表的成员仍可独立声明同名依赖，最终按[同名包求解](#arch-workspace-version-req)核对来源。

例如根清单给 A 指定 `path = "libs/A"` 和 `features = ["trace"]`。成员 B 省略 A 时无此边，写 `A = { workspace = true, features = ["log"] }` 时从工作区根的 `libs/A` 取得包并请求两项特性。给这条引用再写 `path = "../other/A"` 应在清单加载时失败。

### arch-workspace-dev-dependencies

**开发依赖的启用范围** `[DONE]`

普通构建、检查、运行、发布和 IDE 普通分析使用普通依赖图。测试仅为[选中根](#工作区成员选择)启用它自己的开发依赖，传递依赖只沿普通边展开。即使 A 和依赖 A 的 B 都被选中，A 的开发依赖也只在 A 自己的测试图中启用。IDE 分析测试时选择相应测试图。

| [测试类别](../quality/testing.md#arch-quality-testing) | 开发依赖所连的节点 |
| --- | --- |
| 包内单元测试 | 同名被测包的独立单测版本，保留普通依赖并增加开发依赖。单测版本的输入见[测试文件归属](#arch-workspace-test-roots)及[声明筛选](../../sema/expand.md#arch-sema-test-selection) |
| 集成、文档、UI 测试 | 独立下游测试包，直接依赖普通被测包和该根的开发依赖。UI 每例独立组装[驱动请求](../quality/testing.md#arch-quality-ui-cases) |

各图分别进行[特性求值](#arch-workspace-features)、[构建指纹计算](scheduler.md#构建指纹与代际缓存布局)和[依赖记录](../../inkmeta/schema.md#arch-inkmeta-dependency-edges)生成。单测版本与普通版本使用独立产物，测试边不写入普通包的发布清单。测试输入的选择见[调度器测试图](scheduler.md#arch-workspace-test-graphs)，锁定范围见[共享锁文件](#arch-workspace-lockfile)。

例如 A 只通过开发依赖请求 D 的 `trace`，B 普通依赖 A。检查 A 和测试 B 都不会通过 A 引入 D。测试 A 时分别检查单测版本和集成测试包对 D 的直接边，普通 A 的清单仍无 D。普通源码中的无条件 `import D;` 不能靠测试请求通过普通编译。

### arch-workspace-features

**工作区特性求值** `[DONE]`

[`WorkspaceResolver`](scheduler.md#arch-workspace-scheduler) 按[成员选择](#工作区成员选择)确定请求根。无源码包的[候选来源与锁定](#arch-workspace-variant-discovery)单独处理。在同一构建闭包内，每个包只有一份 `PackageNode::FeatureInputs`。各包使用自己的 `[features]` 名称空间。`default` 保存默认激活列表，不额外产生同名开关。

`ManifestLoader` 对 `[config]`、特性声明及引用共用[外部键校验](../../frontend/preprocessor.md#arch-frontend-preproc-keys)。先解析 `default` 列表和 `dep_pkg/feat` 的结构，只将特性部分交给键校验。用规范名建图，声明同名时核对规范化后的激活关系集合，冲突或无效清单报 [`INK-W0002`](../diagnostics.md#工程与工作区诊断码表-ink-w)。命令行特性请求先经同一入口再查表，非法拼写报 [`INK-D0008`](../diagnostics.md#驱动与链接诊断码表-ink-d)。这一步先于各依赖边请求的合并。

1. **收集请求**。按[工作区选项](scheduler.md#arch-workspace-cli)收集选中根的 `--features`，`--all-features` 请求该根的全部声明项。根主动请求默认列表，除非指定 `--no-default-features`。本次图中每条依赖边的 `features` 请求目标包的对应项，`default-features` 指示该边是否请求目标包的默认列表。保留请求来自哪个选项、包和依赖路径。未知命令行特性报 [`INK-W0007`](../diagnostics.md#工程与工作区诊断码表-ink-w)，清单中的无效引用报 [`INK-W0002`](../diagnostics.md#工程与工作区诊断码表-ink-w)。
2. **区分缺省与显式选择**。`DependencyDecl::DefaultFeatures` 保留未填写、`true` 和 `false` 三种输入。对源码包，每条缺省边都请求默认列表。对无源码包，只有收到具名请求（含经该边传递激活的名称）或显式指定 `default-features` 的边才要求重新选择，具名请求所在边缺省时请求默认列表。其余边不追加请求。全部边都未提出选择时，[沿用已选发行包的配置](../../inkmeta/schema.md#arch-inkmeta-feature-variant)。重新选择时使用该节提供的发行清单声明、默认列表和激活关系，按下述步骤求值后交回该节核验。
3. **合并并展开**。同一包取所有正向请求的并集。`--no-default-features` 和 `default-features = false` 分别只撤去本次根请求或本边的默认列表请求，不能撤去其他来源的请求。以包和名称为键，每个新激活项只展开一次。同包引用加入当前包，`dep_pkg/feat` 加入对应依赖，直到没有新增项。依赖边的处理顺序不影响结果。
4. **冻结输入**。对源码包和要求重新选择的无源码包，为全部已声明的特性名写入布尔值，已激活为 `true`，其余为 `false`。未声明的键保持缺失，读取时按 [`ct-preprocess-cond`](../../../semantic/08-comptime-and-metaprog.md#ct-preprocess-cond) 处理。若调用方用 `BuildPlanOptions::RequiredDisabledFeatures` 要求选中根的某项保持关闭，仅在合并后核对该约束。若无法满足，报 [`INK-W0002`](../diagnostics.md#工程与工作区诊断码表-ink-w) 并列出要求和激活来源，不改写依赖。互斥取值建议用 `[config]` 表达。
5. **交付**。构建、检查、测试和 IDE 处理源码时，将本包的冻结表交给 `PreprocessorStandardOptions::FeatureEntries`。按名称排序后的完整布尔表进入[包指纹](scheduler.md#构建指纹与代际缓存布局)，[预处理摘要](../../frontend/preprocessor.md#arch-frontend-preprocessor)取实际注入值。源码包按此配置构建或[复验](../../inkmeta/schema.md#arch-inkmeta-reuse)。独立 [`inkc --feature`](../driver/inkc.md#arch-driver-inkc) 沿用显式注入。

**回归检查**。源码包 A 声明 `trace = []`、`log = ["trace"]`、`default = ["log"]`。B 和 C 都依赖 A，B 关闭该边的默认列表，C 未填写任何特性选项。只构建 B 时 A 的两项均为假，同时构建 B、C 时 A 的两项均为真，交换两条边的顺序结果不变。再让 B 的特性显式激活 `A/log`，单独构建 B 时即使不请求 A 的默认列表也会激活 `trace`。

将 A 换成无源码包，恢复 B 仅指定 `default-features = false`、C 未填写。单独构建 C 沿用已选变体，同时构建 B、C 要求两项均为假。C 改为显式 `default-features = true` 或只请求 `trace` 时，两项均为真。交换 B 和 C 的配置应得到对称结果。

另取源码含 `#if (feature.trace)` 的独立工作区根包，依次测试声明但关闭、声明并启用、清单未声明，核对裁剪结果、缺键诊断和缓存失效。

### arch-workspace-test-roots

**单元、集成与 UI 测试文件归属** `[DONE]`

所有目录相对于清单所在的 `RootDir`。`WorkspaceResolver` 先按构建图确定源码归属，之后才收集模块导入。`ManifestLoader::discoverPackageSources` 按[节点选择](scheduler.md#arch-workspace-test-graphs)生成当前包版本的 `SourceFiles`。

**包内单测**。`[package]` 可用 `unit-tests` 显式指定[语言包根](../driver/inkc.md#arch-driver-package-roots)之下的一个子目录，如 `src/unit`。该子树内的文件是 [`attr-test`](../../../semantic/08-comptime-and-metaprog.md#attr-test) 所称的测试专用模块。省略时没有专用子树，仍可在普通模块声明测试函数。单测版本沿用原包根，将这些文件和普通源码一并排序、核验，保留原模块路径。其他版本不扫描这棵子树。非法目录或与显式集成、UI 子树交叠时报 [`INK-W0008`](../diagnostics.md#工程与工作区诊断码表-ink-w)。

**独立集成与 UI 测试**。下表中的发现方法只在对应请求开启时对本次选中的被测包调用。

| `[package]` 字段 | 默认目录 | `BuildPlanOptions` 请求 | `ManifestLoader` 方法 | `PackageNode` 输出 |
| --- | --- | --- | --- | --- |
| `integration-tests` | `tests/` | `DiscoverIntegrationTests` | `discoverIntegrationSources` | `IntegrationRootDir`、`IntegrationSourceFiles` |
| `ui-tests` | `ui/` | `DiscoverUiTests` | `discoverUiSources` | `UiRootDir`、`UiSourceFiles`、`UiGroups` |

对上述两个字段独立应用下表，两种包版本的 `SourceFiles` 均排除这两项显式指定子树的并集。未请求或已关闭发现的类别不填测试根，列表为空。

| 清单输入 | 对普通源码范围的影响 | 请求该类别时 |
| --- | --- | --- |
| 省略 | 不排除子树 | 查找默认目录。无候选文件时返回空集 |
| 显式目录路径 | 每次发现都排除指定子树 | 只从该目录收集 |
| `false` | 不排除子树 | 关闭发现，返回空集 |

按规范化后的目录段判断子树，避免将 `tests_extra` 当作 `tests` 的子目录。按[确定性源码发现](#确定性源码发现packagesourcediscovery)生成文件列表。当前包版本的 `SourceFiles` 与本次发现的独立测试集之间、两个独立测试集之间出现相同路径时，报 [`INK-W0008`](../diagnostics.md#工程与工作区诊断码表-ink-w)，列出冲突文件和所属根。`ink::workspace_model` 按 [UI 用例分组](../quality/testing.md#arch-quality-ui-discovery)构造 `UiGroups`，再对普通包、[各集成根](../quality/testing.md#独立测试包)和各 UI 组一起执行[物理身份核验](#arch-workspace-source-identity)。`UiSourceFiles` 是分组前的文件列表，不重复登记。各工具直接消费工程图。

**回归检查**。默认包根下配置 `unit-tests = "src/unit"`，让 `src/unit/smoke.ink` 导入只在开发依赖中声明的 `mock`。核对普通构建的文件集、模块图和包依赖均不含相应测试输入。单测版本中该模块路径为 `包名.unit.smoke`，可正常解析 `mock`。将导入移到普通模块后复验[无条件导入反例](#arch-workspace-dev-dependencies)。

另设目录含 `tests/api.ink` 和 `ui/bad.ink`。分别使用默认源码根和 `src-root = "lib"`，两种布局应发现相同的测试文件。改为 `src-root = "."` 时，省略两个选项的普通构建仍收录这两份源码，请求对应测试时才报重叠。显式写 `integration-tests = "tests"` 与 `ui-tests = "ui"` 后，普通构建和仅单元测试都不含这两份源码。分别单选和同时请求两类测试，核对各自的列表。

将集成目录改为 `"qa"`，检查 `tests/` 恢复为普通源码，UI 归属不变。改为 `false` 后检查 `qa/` 也恢复且无集成测试。再让两类测试显式指向同一非空目录并同时发现，检查路径冲突。用硬链接把显式测试子树内的文件引到普通源码路径，验证排除子树未掩盖物理冲突。

## 确定性源码发现（`PackageSourceDiscovery`）

依据 [`basic-module-path`](../../../semantic/01-basic-concepts.md#basic-module-path) 与 [`basic-init-order`](../../../semantic/01-basic-concepts.md#basic-init-order)，源文件枚举结果严禁依赖宿主文件系统遍历顺序：

1. 在[文件归属](#arch-workspace-test-roots)指定的各根内按对应范围递归扫描 `.ink` 文件，拒绝穿越包根的符号链接环（报 [`INK-W0008`](../diagnostics.md#工程与工作区诊断码表-ink-w)）。
2. 将每个相对路径按 UTF-8 字节序排序，在[图级核验](#arch-workspace-source-identity)后把各包完整路径列表交给 [`PackageBuildOptions::SourceFilePaths`](../../codegen/driver.md#arch-codegen-driver)，包内路径检查由 [Sema Phase 0](../../sema/driver.md#各阶段输入与输出)执行。

### arch-workspace-source-identity

**跨包物理身份核验** `[DONE]`

`WorkspaceResolver` 在拆分并行任务、复用缓存或交付 IDE 工程图前，将所选闭包内各源码包和本次发现的独立测试包的文件按包名和包内相对路径排序。按 [`registerSourceModule` 的物理键](../../sema/session.md#arch-sema-session)建图级索引，以打开文件的卷及文件标识（或设备与 inode）归并硬链接、符号链接和重叠根，保留各自的规范模块路径。跨包冲突沿用 [`INK-S0104`](../../sema/diagnostics.md#模块导入与查询环-ink-s0100)，关联两个来源。输入被替换时重新发现并核验，不能让旧键证明新文件的身份。

核验只覆盖能取得实际源码文件的节点。无源码包只参与[元数据依赖复验](../../inkmeta/schema.md#arch-inkmeta-reuse)，文件名和内容摘要不能还原物理身份。用 P 的 `src/sub/mod.ink` 同时作为 Q 的根模块、目录链接及硬链接验证冲突。复制成独立文件后即使内容相同也不触发别名诊断。

---

### arch-workspace-lockfile

**`ink.lock` 确定性锁文件与包源解析** `[DONE]`

工作区共享一份 `ink.lock`。版本和记录字段由[锁文件数据结构](#核心类与核心接口)定义。`LockedPackageEntry` 按普通或[测试图范围](#arch-workspace-dev-dependencies)记录包的精确版本与来源，分别保存普通边与开发边。测试范围由被测包和类别标识，开发边挂接位置沿用该图的规则。锁定记录本身不启用依赖或特性。

- 源码或发行包内容的校验值采用 `SHA-256`。源码记录填写 `SourceSha256`。无源码产物的定位、摘要和所需代随每份[锁定变体](#arch-workspace-variant-discovery)保存。[远程获取](scheduler.md#arch-workspace-remote-registry)的归档字节校验与[构建输入复验](../../inkmeta/schema.md#arch-inkmeta-reuse)分别执行。前者不能代替对外部文件读取的检查。
- `LockfileManager` 统一读写版本、来源及完整依赖关系。往返验收覆盖同包的普通与测试记录、同一目标的两份特性变体和不同依赖代，核对规范排序和无修改时的稳定输出。

**磁盘格式**

`ink.lock` 使用与[清单](#arch-workspace-manifest)相同的 TOML 编码，版本独立。顶层按 `LockfileDocument` 写 `FormatVersion` 和 `Packages`，版本值取该结构的当前格式号。以下映射递归应用于[锁记录字段](#核心类与核心接口)。

- 字段名采用结构体成员名，按声明顺序输出。包与变体分别写为 `[[Packages]]` 与其所属包下的 `[[Packages.Variants]]`，子表接在该包的全部标量、内联表与数组后。空列表写 `[]`。未提供的可选项省略，`Scope` 用内联表。字符串用 TOML 双引号基本字符串，包版本为三段十进制字符串，`FormatVersion` 为整数，枚举用枚举项名，字节数组按原序写为定长小写十六进制字符串。键值对写为二元数组，值保持相应类型。
- 包记录键为 `(Scope, Name)`，同一包记录内的变体键为 `(TargetKey, EffectiveFeatures)`。`TargetKey` 取[包清单](../../inkmeta/schema.md#arch-inkmeta-container)中 `TargetArch` 至 `ByteOrder` 的目标布局字段（不含 `TargetBackend`），按字段序列写为下述规范 TOML 数组，再将数组文本作为一个字符串保存。枚举和列表沿用本节映射，ABI 标志按[有效目标](../../inkmeta/schema.md#arch-inkmeta-reuse)规范化。锁键不能代替兼容性检查。
- `SourceLocator` 按 `Origin` 分别记录本地包目录、Git 仓库 URL 和完整修订号组成的规范 TOML 二元数组文本、仓库包名索引 URL、固定清单、发行索引或 Sysroot 中的规范包名。`ArtifactLocator` 记录实际清单或归档位置。URL 使用不含凭据的完整地址。普通本地路径先按[声明与继承来源](#arch-workspace-shared-dependencies)或[索引基准](#arch-workspace-variant-discovery)解析，再写相对于锁文件所在目录的规范路径，无法跨卷相对表示时用规范绝对路径，分隔符统一为 `/`。Sysroot 产物位置相对该[目标发行目录](../ecosystem/debug.md#arch-ecosystem-sysroot-delivery)，不记录临时缓存或租约路径。
- 所有名称和路径按无符号 UTF-8 字节序比较。先普通后测试，测试按被测包、类别声明序排序，同范围按包名和数值版本排序。变体按 `TargetKey` 和排序后的 `EffectiveFeatures` 逐项比较，布尔量假在真前。依赖名列表及各键值对列表各自按名称排序。重复记录键、重复名称键、错误类型或长度、缺少必需字段、无法识别的字段或格式版本按 [`INK-W0003`](../diagnostics.md#工程与工作区诊断码表-ink-w) 报告，禁止按空锁覆盖。规范写出用 LF 行尾，整份文件以一个换行结束。每个表头及赋值各占一行，表间不插空行。键、`=` 和值间各写一个空格，列表和内联表的元素以逗号加一个空格分隔，不留尾逗号或括号内侧空格。字符串只转义引号、反斜线和要求转义的控制字符，前两者各前置一个反斜线，控制字符用 `\u` 加四位小写十六进制。数值用无前导零的十进制。

**内容摘要**

归档取未解包的原始归档字节。对路径源，以包清单目录为根，收集 `ink.toml`、该锁定范围按[文件归属](#arch-workspace-test-roots)发现的源文件和清单显式声明的包内输入文件。Git 工作树使用锁定修订中的同类输入。[测试图](scheduler.md#arch-workspace-test-graphs)中独立集成根及 UI 分组的源文件计入被测包对应测试范围的摘要，不能因普通节点负责发现而加入普通范围。文档片段取其来源文件，合成外壳不另算文件。工作区继承的声明仍按[原清单](#arch-workspace-shared-dependencies)复验，不能因成员清单未变就跳过求解。一个相对路径列一次。目录配置按实际输入展开，不遍历未声明的附属文件，不纳入锁文件、构建输出或缓存。外部输入、动态读取及其缺失状态按[原读取记录](../../inkmeta/schema.md#arch-inkmeta-reuse)另行复验。固定 `meta` 的清单按原始字节校验，其配套文件仍按[配套记录](../../inkmeta/schema.md#arch-inkmeta-reuse)核对。

对上述路径集合，以 `/` 分隔的规范相对路径按 UTF-8 字节序排列。编码文件数，再对每项依次编码路径字节数、路径字节、内容字节数和原始内容。计数与长度统一用无符号 64 位小端，不含终止符。对这个字节串求摘要。例如仅有 `ink.toml`（内容为 `[package]\nname="P"\nversion="1.0.0"\n`，`\n` 表示一个 LF）与空的 `src/mod.ink` 时，编码共 94 字节。以该输入构造仅含本地包 P、无依赖的普通图锁记录，核对以下写出结果与 `SourceSha256`。

```toml
FormatVersion = 1
[[Packages]]
Name = "P"
Version = "1.0.0"
Origin = "LocalPath"
SourceLocator = "."
SourceSha256 = "599db66cd1d56e51f9d7cca045919846d3788f3f837b55f1e07be1cd4be27948"
Variants = []
DirectDependencyNames = []
DevDependencyNames = []
```

新增未声明且未读取的 `README` 不改变结果，改变模块路径或新增声明输入则重新计算。再只修改动态读取的资源，核对锁摘要未变但消费结果失效。

**锁定模式**

- **默认模式**。清单未变且本范围的锁完整有效时直接复用。新增或变更依赖时，保留仍能满足整图约束的锁定版本，对新增或不相容的部分按[版本约束](#arch-workspace-version-req)求解。主动刷新有效版本走 [`ink pkg update`](scheduler.md#arch-workspace-cli)。首次测试按需补入测试范围。原子写回时保留其他有效范围的条目，切换命令不删除仍有引用的记录。
- **`--locked` / `--frozen` 模式**：禁止修改 `ink.lock`（`--frozen` 同时等价开启 `--offline`）；若锁文件或当前范围所需条目缺失、版本约束不满足或内容哈希不匹配，立即报 [`INK-W0003`](../diagnostics.md#工程与工作区诊断码表-ink-w)。
- **离线与 Vendor 模式**：`--offline` 禁止任何网络访问，仅使用本地缓存或 `ink pkg vendor` 产出的本地依赖目录；缺失依赖报 [`INK-W0005`](../diagnostics.md#工程与工作区诊断码表-ink-w)。

**并发写回**

所有需要更新共享锁的命令经 `LockfileManager::commit` 提交。求解时保留读取基线，包括文件不存在的状态、参与求解的工程清单修订及完整锁记录。提交时取得同一工作区的跨进程写锁，复读当前清单与锁。对比基线时区分本次实际读写的范围、依赖和[变体](#arch-workspace-variant-discovery)。只在无关范围发生变化时，将本次差量并入最新文件，保留其他命令新增或修改的记录。按合并后的全部引用判断能否移除孤立项。

若清单或本次依赖的记录已变化，释放锁并以最新输入重新求解。`pkg add/remove` 经 `ManifestUpdates` 传入拟写入的清单路径与内容，在同一写保护下复核原修订后写回。使用同目录临时文件、关闭和原子替换提交锁文件。只读与预演请求不进入写回。验收并发补入两类测试图、普通构建与 `pkg update` 交错、删除依赖时另一范围仍引用它三种情况。

### arch-workspace-version-req

**依赖版本约束** `[DONE]`

依赖的 `version` 使用[三段数值版本](../../../../src/include/ink/core/support/version.h)，按主、次、补丁号逐项比较。首版接受下表写法。缺段、通配符、预发布标记及其他不支持的表达式报 [`INK-W0002`](../diagnostics.md#工程与工作区诊断码表-ink-w)。对路径、Git 和固定清单来源，给出约束时校验来源实际提供的版本。

| 写法 | 接受范围 |
| --- | --- |
| `1.2.3`、`=1.2.3` | 仅 `1.2.3` |
| `~1.2.3` | 从 `1.2.3` 起，保持主、次号相同 |
| `^1.2.3`、`^0.2.3`、`^0.0.3` | 从指定值起，保持从左至首个非零段的各段相同。三例的上界分别为 `2.0.0`、`0.3.0`、`0.0.4`，均不含上界。全零时固定为 `0.0.0` |

同一依赖闭包内，同名包只选一个来源和版本。来源冲突报 [`INK-W0006`](../diagnostics.md#工程与工作区诊断码表-ink-w)。[锁文件](#arch-workspace-lockfile)要求求解时，`WorkspaceResolver` 联立版本、[最低语言版本](#最低语言版本)、目标、特性和所需构建代。固定 `meta` 或只读锁定项只能按指定输入核验，不得换代。

1. 在尚未决定的包中按规范包名字节序选择，遵循锁定模式的保留要求，对待选版本从高到低尝试。读取[版本清单](scheduler.md#arch-workspace-remote-registry)，展开当前候选的传递边，按[特性求值](#arch-workspace-features)更新各节点请求，传播[变体](#arch-workspace-variant-discovery)要求的精确依赖代。同一依赖收到不同代或已选项不再满足约束时，撤销本次试探产生的边、特性、代需求与临时诊断并回溯，直至找到完整可行闭包或用尽候选。
2. 无可行版本闭包报 [`INK-W0005`](../diagnostics.md#工程与工作区诊断码表-ink-w)，列出所冲突的入边路径、版本及所需代。固定产物的核验错误按[变体规则](#arch-workspace-variant-discovery)处理，缺失或失配的只读锁按[锁定模式](#arch-workspace-lockfile)处理。只在候选约束不可满足时回溯。确定的产物仍须按[加载与依赖复验](../../inkmeta/schema.md#加载与依赖复验)检查，实际下载、损坏、摘要或挂载失败不得伪装成约束冲突而另选版本。

只有 `1.2.3` 和 `1.2.4` 时，裸 `1.2.3` 选前者，`~1.2.3` 首次选后者。锁定后新增 `1.2.10`，普通构建沿用原锁，显式更新才选 `1.2.10`。另测两条边分别要求 `^0.2.3` 和 `=0.3.0` 时求解失败，以及在 `--locked` 下改成与锁不符的约束。

### arch-workspace-variant-discovery

**无源码发行变体的候选来源与锁定** `[DONE]`

- `meta = "libs/A/A.inkmeta"` 固定这一份清单。即使请求重新选择，也只在该候选上进行[变体核验](../../inkmeta/schema.md#arch-inkmeta-feature-variant)，不搜索相邻文件。
- `index = "libs/A/index.json"` 指定本地发行索引。索引按包名和版本列出每个候选的清单与配套产物位置、内容摘要，与[远程仓库](scheduler.md#arch-workspace-remote-registry)共用版本清单中的特性声明、变体记录与依赖信息。本地文件引用相对于列出它的文件解析。候选范围限于索引列出的产物。 也可将 `index` 指向已配置仓库的包名索引 URL，按该服务的两级索引取得候选。例如 `A = { index = "https://example.org/v1/packages/A/index.json", version = "^1.2.3" }` 从版本清单选择 A 的预编译产物。离线时仅从锁定信息及本地缓存或 Vendor 目录解析。

先按[工作区特性求值](#arch-workspace-features)确定是否提出选择请求。未请求时沿用固定清单或锁中 `SelectedWithoutRequest` 标记的变体。索引来源首次无请求且无相应锁定项时，须能确定适用目标的唯一默认变体。提出请求时使用[有效特性表匹配](../../inkmeta/schema.md#arch-inkmeta-feature-variant)，不得以默认项兜底。核对[目标、依赖代和配套产物](../../inkmeta/schema.md#arch-inkmeta-reuse)与[机器兼容性](../../inkmeta/schema.md#arch-inkmeta-machine-compat)，不按索引顺序猜选。在[联合求解](#arch-workspace-version-req)的试探中，完备候选与请求不匹配只排除该候选。索引未提供必需声明、同配置的记录有歧义或固定输入无法匹配时按 [`INK-M0003`](../../inkmeta/format.md#arch-inkmeta-diagnostics) 处理。

[锁文件](#arch-workspace-lockfile)在该包版本和来源下按目标（含 ABI）及完整有效特性表分开保存各配置的产物定位、摘要和 `BuildUuid`，用 `SelectedWithoutRequest` 标记该目标无显式请求时的选择。显式切换特性不覆盖这个标记。`RequiredDependencyBuilds` 按规范包名记录该变体要求的依赖构建代，在同范围的包记录中定位整个固定闭包。追加其他变体不改变已有项。再次挂载时核对选中记录和实际文件。`--locked` 下不得补项或换代，锁不匹配走 `INK-W0003`。已有匹配锁但离线缺文件走 `INK-W0005`。

例如 A 同版本的两份产物分别开启和关闭 `trace`，默认变体为开启版，声明与目标均匹配。B 固定到开启版并指定 `default-features = false` 应报 `INK-M0003`。改用含两份产物的索引后先无请求构建，再显式关闭默认特性，分别选中开启版和关闭版。检查两份锁定记录共存。离线复跑两组输入，再单独替换关闭版构建代，验证 `--locked` 对该项的拒绝。

另令 B 固定 D 的 Y 代，D 仅该代可用。A 按 `~1.2.3` 取自索引，`1.2.4` 与 `1.2.3` 分别需要同版 D 的 X、Y 代。首次求解应选 `1.2.3`。颠倒索引顺序及用完整缓存离线重放均取相同结果。把 A 固定到 `1.2.4`，再分别改作不匹配的只读锁或损坏选中产物，核对三条失败路径均不静默换代。

## 核心类与核心接口

```cpp
namespace ink::workspace
{
    enum class PackageOriginKind : std::uint8_t
    {
        LocalPath,
        GitRepository,
        RegistryPackage,
        PrebuiltMetadata,
        PrebuiltIndex,
        Sysroot,
    };

    struct DependencyDecl
    {
            std::string Name;
            std::string VersionReq;
            std::string DeclaringManifest;
            std::optional<std::string> InheritedFromManifest;
            PackageOriginKind Origin = PackageOriginKind::RegistryPackage;
            std::optional<std::string> LocalPath;
            std::optional<std::string> GitUrl;
            std::optional<std::string> GitRev;
            std::optional<std::string> PrebuiltInkMetaPath;
            std::optional<std::string> PrebuiltIndexLocation; // 声明清单相对路径或仓库索引 URL
            std::optional<std::string> ExplicitResourceRoot;
            std::vector<std::string> Features;
            std::optional<bool> DefaultFeatures;
    };

    struct ProfileOverrides
    {
            std::optional<frontend::preprocessor::BuildMode> BuildModeValue;
            std::optional<codegen::CodeGenOptLevel> OptLevel;
            std::optional<codegen::DebugInfoLevel> DebugInfo;
            std::optional<codegen::RelocModelKind> RelocModel;
            std::optional<codegen::CodeModelKind> CodeModel;
            std::optional<bool> StripSymbols;
    };

    struct ProfileSpec
    {
            std::string Name;
            frontend::preprocessor::BuildMode BuildModeValue = frontend::preprocessor::BuildMode::Debug;
            codegen::CodeGenOptLevel OptLevel = codegen::CodeGenOptLevel::None;
            codegen::DebugInfoLevel DebugInfo = codegen::DebugInfoLevel::Full;
            codegen::RelocModelKind RelocModel = codegen::RelocModelKind::Default;
            codegen::CodeModelKind CodeModel = codegen::CodeModelKind::Small;
            bool StripSymbols = false;
    };

    struct DisabledTestRoot
    {
    };

    struct TestCasePolicy
    {
            bool Ignored = false;
            bool ExpectTrap = false;
    };

    struct PackageManifestSpec
    {
            std::string Name;
            core::Version Version = core::Version(0, 1, 0);
            std::optional<core::Version> RequiredInkVersion;
            driver::CrateType Kind = driver::CrateType::Library;
            std::string RootDir;
            std::string SourceRootRelPath = "src";
            std::optional<std::string> UnitTests;
            std::variant<std::monostate, std::string, DisabledTestRoot> IntegrationTests;
            std::variant<std::monostate, std::string, DisabledTestRoot> UiTests;
            bool NoCore = false;
            sema::PackageFilePermission ComptimeFileRequest;
            driver::ConfigLimitOverrides LimitOverrides;
            std::unordered_map<std::string, TestCasePolicy> TestCasePolicies;
            std::unordered_map<std::string, std::vector<std::string>> Features;
            std::unordered_map<std::string, frontend::preprocessor::PreprocessorConfigValue> ConfigDefaults;
            std::vector<DependencyDecl> Dependencies;
            std::vector<DependencyDecl> DevDependencies;
            std::vector<std::string> NativeSearchDirs;
            std::vector<std::string> NativeLibraries;
            std::vector<std::string> NativeLinkArgs;
            std::vector<target::NativeProviderSpec> NativeProviders;
    };

    struct WorkspaceManifestSpec
    {
            std::string WorkspaceRootDir;
            std::optional<PackageManifestSpec> RootPackage;
            std::vector<std::string> MemberRelativeDirs;
            std::vector<std::string> DefaultMemberRelativeDirs;
            std::unordered_map<std::string, DependencyDecl> SharedDependencies;
            std::unordered_map<std::string, ProfileSpec> Profiles;
    };

    enum class TestGraphKind : std::uint8_t
    {
        Unit,
        Integration,
        DocTest,
        CompileFailUi,
    };

    struct TestScope
    {
            std::string OwnerPackageName;
            TestGraphKind Kind = TestGraphKind::Unit;
    };

    struct LockedVariant
    {
            std::string TargetKey;
            std::vector<std::pair<std::string, bool>> EffectiveFeatures;
            std::string ArtifactLocator;
            std::array<std::uint8_t, 32> ContentSha256{};
            std::array<std::uint8_t, 16> BuildUuid{};
            std::vector<std::pair<std::string, std::array<std::uint8_t, 16>>> RequiredDependencyBuilds;
            bool SelectedWithoutRequest = false;
    };

    struct LockedPackageEntry
    {
            std::optional<TestScope> Scope;
            std::string Name;
            core::Version Version = core::Version(0, 1, 0);
            PackageOriginKind Origin = PackageOriginKind::LocalPath;
            std::string SourceLocator;
            std::optional<std::array<std::uint8_t, 32>> SourceSha256;
            std::vector<LockedVariant> Variants;
            std::vector<std::string> DirectDependencyNames;
            std::vector<std::string> DevDependencyNames;
    };

    struct LockfileDocument
    {
            std::uint32_t FormatVersion = 1;
            std::vector<LockedPackageEntry> Packages;
    };

    class ManifestLoader final
    {
        public:
            static std::expected<std::string, core::Diagnostic> discoverWorkspaceRoot(std::string_view StartDir);
            static std::expected<WorkspaceManifestSpec, core::Diagnostic> loadWorkspaceManifest(std::string_view ManifestPath);
            static std::expected<PackageManifestSpec, core::Diagnostic> loadPackageManifest(std::string_view ManifestPath, const WorkspaceManifestSpec* Workspace = nullptr);
            static std::expected<std::vector<std::string>, core::Diagnostic> discoverPackageSources(const PackageManifestSpec& Package, bool IsUnitTestBuild);
            static std::expected<std::vector<std::string>, core::Diagnostic> discoverIntegrationSources(const PackageManifestSpec& Package);
            static std::expected<std::vector<std::string>, core::Diagnostic> discoverUiSources(const PackageManifestSpec& Package);
    };

    struct LockfileBaseline
    {
            std::optional<LockfileDocument> Lockfile;
            std::unordered_map<std::string, std::array<std::uint8_t, 32>> ManifestRevisions;
    };

    enum class LockfileCommit
    {
        Committed,
        ResolveAgain,
    };

    class LockfileManager final
    {
        public:
            static std::expected<LockfileDocument, core::Diagnostic> readFile(std::string_view LockfilePath);
            static std::expected<LockfileCommit, core::Diagnostic> commit(std::string_view LockfilePath, const LockfileBaseline& Base, const LockfileDocument& Proposed, std::span<const std::optional<TestScope>> ReadScopes, const std::unordered_map<std::string, std::string>& ManifestUpdates = {});
    };
} // namespace ink::workspace
```
