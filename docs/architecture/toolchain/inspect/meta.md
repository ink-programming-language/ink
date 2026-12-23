# `ink-meta` 元数据检查、转储与 ABI 审计工具

- **源码路径**：`src/include/ink/toolchain/inspect/`（`meta_inspector.h`、`hir_printer.h`、`abi_differ.h`）、`src/lib/toolchain/inspect/`、`src/tools/ink-meta/`

---

### arch-inspect-meta

**`.inkmeta` 容器检查、HIR 文本化与跨版本 ABI Diff** `[DONE]`

`ink-meta` 直接基于 [`inkmeta::InkMetaContainerReader`](../../inkmeta/format.md#容器读写核心类)、[`inkmeta::PackageMetadataStore`](../../inkmeta/schema.md#arch-inkmeta-reuse) 与 [`inkmeta::ProgramLinkVerifier`](../../inkmeta/schema.md#arch-inkmeta-link) 提供离线元数据审计、诊断排查与发布前 ABI 破坏检测。物理文件布局、14 个分区编号与记录校验顺序以 [`inkmeta/format.md`](../../inkmeta/format.md#arch-inkmeta-format) 为唯一事实来源。

## 子命令与参数表

> 公共选项（`-h`/`--help`、`-V`/`--version`、`-v`/`--verbose`、`--error-format`、`--color`）与退出码见 [公共 CLI 契约](../diagnostics.md#arch-toolchain-cli-common)。

```text
ink-meta <info|verify|dump|diff|verify-link> [OPTIONS] <ARGS...>
```

| 子命令 | 专属参数 | 功能说明 |
| --- | --- | --- |
| `info <FILE.inkmeta>` | `--format <text\|json>` | 按[清单读取范围](#清单读取范围)打印版本、[必需特性位](../../inkmeta/format.md#必需特性登记)、各分区字节占比、目标 ABI、[表布局版本](../../../semantic/09-layout-and-ffi.md#layout-pointer-abi)、[Ink 调用 ABI 版本](../../inkmeta/schema.md#arch-inkmeta-call-abi)、[包特性表](../../inkmeta/schema.md#arch-inkmeta-feature-variant)、依赖列表与配套产物 `SHA-256` |
| `verify <FILE.inkmeta>` | `--strict`、`--with-dep <PKG=PATH>...`、`--resource-root <PKG=DIR>...` | 默认执行容器级目录与全部索引校验；`--strict` 在给定依赖闭包下对全部记录执行完整解码与 [结构校验](../../inkmeta/schema.md#arch-inkmeta-validate) |
| `dump <FILE.inkmeta>` | `--with-dep <PKG=PATH>...`、`--section <NAME\|all>`、`--module <PATH>`、`--symbol <PATTERN>`、`--layouts`、`--vtables`、`--itables`、`--startup`、`--hir`、`--deps`、`--demangle` / `--no-demangle`、`--format <text\|json>` | 按需解码并转储模块导出 API、字段偏移/对齐/填充、类虚表与接口表槽序、三阶段启动清单、`CheckedHirEvalBody` 文本及增量查询/外部文件依赖记录 |
| `diff <OLD.inkmeta> <NEW.inkmeta>` | `--old-dep <PKG=PATH>...`、`--new-dep <PKG=PATH>...`、`--abi-only`、`--fail-on-breaking`、`--format <text\|json>` | 比较两版公开 API 与 ABI，按[差异分类和筛选](#arch-inspect-diff)输出 |
| `verify-link` | `--meta <PKG=PATH>...`、`--target <TRIPLE>` 及 [CPU、特性与 ABI 选项](../driver/inkc.md#arch-driver-target-sysroot)、`--format <text\|json>` | 挂载多包注册表并直接运行 `ProgramLinkVerifier` 与启动序校验，便于定位 [`INK-G0005`](../../codegen/driver.md#arch-codegen-diagnostics) / [`INK-S0965`](../../sema/diagnostics.md#编译期求值反射与封口-ink-s0900) |

## 清单读取范围

`info` 的 `inspectHeaderAndManifest` 通过[读取器](../../inkmeta/format.md#容器读写核心类)的 `sections()` 逐项输出字节数 `Size` 与占整文件的比例 `Size / header().FileSize`。未知可选区按原始编号列出。区内索引和填充归本区，文件头、目录和各区间的空隙合计为文件长度减去各区字节数之和，单列为其余字节。按[语义包准入检查](../../inkmeta/schema.md#arch-inkmeta-reuse)确认特性后，读取 [`PackageManifest`](../../inkmeta/schema.md#arch-inkmeta-container)，沿 `DepPackageRefs` 和 `ArtifactRefs` 分别读取 `DependentPackage`、`CompanionArtifact`，按需读取 `Names` 中的 `Utf8String`。输出清单记录的摘要，无须打开配套产物或依赖包。其余引用按[校验顺序](../../inkmeta/format.md#校验顺序)检查索引和目标种类，不读取声明、模板及 HIR 正文。

验收时使用包含直接和传递依赖的包。让两区记录数相同但载荷长度不同，增加未知可选区及区间空隙，核对各项字节数合计等于文件长度。移走配套目标文件，`info` 仍能列出产物路径与摘要。将 `ArtifactRefs` 改指依赖记录或让包名字符串引用越界并重算文件校验值，均返回 [`INK-M0002`](../../inkmeta/format.md#arch-inkmeta-diagnostics)，不输出残缺清单。

## 检查所用的依赖闭包

默认 `verify` 只对容器调用 [`validateAllSectionIndices()`](../../inkmeta/format.md#校验顺序)，无须挂载依赖。访问语义正文时按下表分别创建[注册表](../../inkmeta/schema.md#核心类字段与接口)，用 `loadInspectionRoot` 固定各自的根文件，用 `loadAndRegisterPackage` 挂载配有包名的输入。本侧 `wireAndVerifyAllDependencies` 成功后才访问正文。`verify --strict` 对固定根文件的 `container()` 执行同一索引检查，再调用 `verifyAllRecords`。读取期间保留注册表和租约。

| 操作 | 依赖输入 |
| --- | --- |
| `verify --strict`、`dump` | 用 `--with-dep` 给出根文件的完整传递闭包，即使只转储部分记录也要先接线 |
| `diff` | 两侧分别用 `--old-dep`、`--new-dep`。两侧的会话、包名映射、解码缓存互相独立，不从另一侧补包 |
| `verify-link` | 无单独根文件。按[必需参数](../diagnostics.md#驱动与链接诊断码表-ink-d)检查 `--meta` 后登记全部输入，按[链接核验](../../inkmeta/schema.md#arch-inkmeta-link)检查有效目标与整组产物 |

映射选项可重复。缺包、包名或构建代不匹配按[依赖核验](../../inkmeta/schema.md#arch-inkmeta-reuse)报告，不将未解码的记录视为已删除。验收用两份 B 的 HIR 分别引用 A 的不同代，各侧仅给匹配的 A 时应可转储、比较。漏给或交换 A 时在读取 B 正文前报告 `INK-M0003`。

### arch-inspect-hir

**HIR 文本打印与调用入口** `[DONE]`

`ink::inspect::HirTextPrinter` 只借用会话和[已冻结的 HIR](../../hir/nodes.md#arch-hir-containers)，返回独立字符串。先用组件测试核对 `printModule` 中每个函数体与 `printFunctionBody` 的结果。打印器不负责加载依赖或选择输出。

| 调用方 | 取得 HIR 与交付文本的方式 |
| --- | --- |
| `ink::driver` | [发射计划](../driver/inkc.md#arch-driver-emit-plan)选中 `hir` 时，在驱动实现的 [`PackageOutputSink::onChecked`](../../codegen/driver.md#arch-codegen-outputs) 内按 `SemaCompileOutput::HirModules` 顺序调用 `printModule`，暂存本轮文本 |
| `ink::ide` | [`AnalysisSnapshot::viewHirAt`](../ide/analysis.md#arch-ide-analysis) 在当前快照内定位函数体，调用 `printFunctionBody`，由 [`ink/viewHir`](../ide/lsp.md#协议能力与自定义扩展表) 返回 |
| `InkMetaInspector` | `dump --hir` 仅对已解码的 [`CheckedHirEvalBody`](../../inkmeta/schema.md#arch-inkmeta-bodies) 调用 `printFunctionBody`，不能据此恢复完整模块 |

对[协程 HIR](../../hir/nodes.md#arch-hir-async)，区分调用签名、体内结果和元素类型，按挂起点编号打印等待或产出类别、结果地点、存活槽、附随标志、待交实参和清理动作。对无源码包按[异步元数据](../../inkmeta/schema.md#arch-inkmeta-async)区分缺少求值体与缺少声明，不能用链接入口推断函数体。

分别构建只声明链接 `ink::driver` 或 `ink::ide` 的客户端。对同一输入，驱动 `--emit=hir` 与 `--emit=hir,obj` 的 HIR 应一致，IDE 选中函数的文本应与相应函数体一致。`--emit=obj` 不应触发打印。按[依赖图](../README.md#工具链模块依赖-dag严格无环)检查两个客户端的链接闭包，分析端引入代码生成后端时须判失败。

#### arch-inspect-hir-snapshots

**跨会话 HIR 快照对照**

测试在相同源码、目标与语义输入下，选定同一待检包。两侧封口成功且取得 HIR 后，复用打印器的遍历生成可比较的结构化快照。能否取得 HIR 取决于[包驱动输出](../../codegen/driver.md#arch-codegen-outputs)。比较规则只用于测试，不规定 CLI 文本格式。比较 [`HirCoroutinePlan`](../../hir/nodes.md#arch-hir-async) 时保持各清理动作和作用域的相对次序。等待与产出共用一次编号重映射，句柄与取项构造器按解析后的实例身份比较。

1. 按[原始来源](../workspace/scheduler.md#arch-workspace-check-identity)定位转发项。以定义包和规范模块路径匹配模块，以[稳定声明键、实例键和类型键](../../sema/types.md#arch-sema-type-key)的完整字节替换会话编号与指针。函数体另区分 `WrapLayerDepth` 和 `SynthTag`。所需键在独占构建期准备，测试在会话释放前保存副本。缺失来源或必需键时报告测试失败。
2. 将[起源](../../hir/nodes.md#arch-hir-origin)展开为原包、包内相对路径、字节区间和完整展开链。按固定的结构遍历顺序给槽、清理作用域和标志分别重新编号，同一对象的所有引用共用编号。常量比较类型和实际载荷，具有身份的记录保留共享关系。
3. 仅对无序集合按稳定身份配对。保留语句和实参求值顺序、调用目标、转换、赋值路径、目标槽、清理归属、条件和动作顺序。逐项比较，报告首处差异及所在函数与节点。

验收时只改变独立依赖的挂载顺序和构建目录，确认会话编号发生变化且快照仍相同。在副本中分别将 `__setitem__` 改指另一重载、交换两个带副作用的实参求值步骤、删除一项清理，三次对照均应失败。

### arch-inspect-diff

**公开接口与 ABI 差异** `[DONE]`

`AbiSurfaceDiffer::compare` 在各自已校验的闭包内展开[声明身份](../../inkmeta/schema.md#arch-inkmeta-identity)和 [`TypeKey`](../../../semantic/09-layout-and-ffi.md#ffi-type-key)。比较完整键，不比较文件内序号或会话 ID。对源码接口按公开模块、宿主、种类、名称及重载签名匹配，优先保留相同签名。位置变化本身不判定源码接口被删。ABI 另按具体类型、槽位及平台最终符号匹配，旧项无对应项时按移除处理。两侧分别用清单中的目标布局和 ABI 信息调用 [`ProgramLinkVerifier::recoverPhysicalContract`](../../inkmeta/schema.md#arch-inkmeta-link)，无须打开配套机器码。[调用 ABI 版本](../../inkmeta/schema.md#arch-inkmeta-call-abi)或[表布局版本](../../../semantic/09-layout-and-ffi.md#layout-pointer-abi)不兼容、[容器特性](../../inkmeta/format.md#必需特性登记)不满足准入条件或输入损坏时按原错误终止，不出具比较通过的结论。

每项差异分别记录 `SourceImpact` 与 `AbiImpact`。未涉及该维度为 `None`，新增为 `Addition`，其他可观察变化为 `Changed`，符合下列条件为 `Breaking`。一个维度的判定不代替另一个维度。

| 检查范围 | 源码破坏 | ABI 破坏 |
| --- | --- | --- |
| 模块、声明与模板 | 移除公开项、收紧可见性、公开模板形参列表不兼容（含丢失[可按名绑定的形参](../../../semantic/07-generics.md#gen-deduction)或默认值）、失去跨包编译期调用能力 | 对应的既有二进制入口、数据或类型契约消失 |
| 全局变量与显式导出数据 | 公开变量的类型改变，或原先可写而现在只读 | 按[外部符号记录](../../inkmeta/schema.md#arch-inkmeta-link)匹配所有显式导出的平台最终名，含源码不可见项。符号消失、变更为其他种类或同名数据的完整类型键、只读性、尺寸、有效对齐或跨边界布局变化，均依据[库边界契约](../../../semantic/09-layout-and-ffi.md#ffi-library-boundary)判为破坏 |
| 函数与方法 | 接收者、形参数量、类型、`forward` 模式、返回类型、调用约定、C 变参或 `#[noreturn]` 改变。按 [`call-overload-viable`](../../../semantic/04-calls-and-lifecycle.md#call-overload-viable) 可命名的形参改名或匿名化、移除默认值 | 既有入口的调用契约变化，包括[物理签名](../../codegen/abi.md#目标-abi-分类结果)或公开 `#[linkExport]` 的平台最终名改变 |
| [协程入口](../../inkmeta/schema.md#arch-inkmeta-async) | 仅切换声明的异步或生成器标记时按上述编译期调用能力检查 | 按[协程参数交接](../../codegen/abi.md#arch-codegen-task-abi)比较形参的存储责任，不比较私有帧布局 |
| 具布局的公开类型 | 公开字段或枚举项移除、类型或引用方式改变、收紧读写权限 | 按[布局记录](../../inkmeta/schema.md#arch-inkmeta-container)比较尺寸、对齐、强制对齐、基类和布局标志，逐项比较字段顺序、类型键、引用、只读与可变标志、偏移、尺寸和有效对齐，比较枚举存储类型和判别值。任一变化均计入，含非公开字段 |
| 公开类与接口 | 失去原有继承关系、公开方法或适用的实现 | 按 [`layout-pointer-abi`](../../../semantic/09-layout-and-ffi.md#layout-pointer-abi) 比较表头、类虚表的继承前缀及槽、接口的有序直接父接口键和方法槽。逐槽比较入口身份和签名。接口无方法或尚无具体实现时仍比较 `NominalTypeDetail.DirectParentInterfaceRefs`，有实现时另查每份 `StaticInterfaceTable` |

`--abi-only` 仅保留 `AbiImpact != None` 的记录，并只按该维度判定破坏。默认展示两维，任一维度为 `Breaking` 即判定该项破坏。比较成功后，仅当指定 `--fail-on-breaking` 且筛选结果中存在破坏项时交付 [`INK-L0009`](../diagnostics.md#质量文档ffi-与生态工具诊断码表-ink-l)。文本与 JSON 使用同一结果。此检查覆盖已发布记录，不承诺任意调用点重新决议后仍然成功，动态库承诺范围见 [`ffi-library-boundary`](../../../semantic/09-layout-and-ffi.md#ffi-library-boundary)。

验收时固定其他输入，分别把 `f(x: i32)` 的 `x` 改成 `y`、移除 `f(x: i32 = 1)` 的默认值、改变物理签名、交换两个无方法父接口的顺序、把同偏移公开字段从 `i32` 改为 `f32`。各测两个开关的四种组合。前两例应只在完整比较中报告源码破坏，后三例经 ABI 筛选后仍报告破坏。

再让一个源码不可见的数据导出保留最终名，分别改变为同尺寸的不同类型、改为只读、提高有效对齐，核对三项在 `--abi-only` 下均可检出。对照只收紧普通公开变量的写权限且没有外部导出的情形，核对源码维度。

## 核心类与核心接口

```cpp
namespace ink::inspect
{
    enum class OutputFormat : std::uint8_t
    {
        Text,
        Json,
    };

    struct MetaDumpOptions
    {
            OutputFormat Format = OutputFormat::Text;
            std::optional<inkmeta::MetaSectionKind> OnlySection;
            std::optional<std::string> FilterModulePath;
            std::optional<std::string> FilterSymbolPattern;
            bool IncludeLayouts = false;
            bool IncludeVTables = false;
            bool IncludeInterfaceTables = false;
            bool IncludeStartupManifest = false;
            bool IncludeHirBodies = false;
            bool IncludeDependencies = false;
            bool DemangleSymbols = true;
    };

    struct AbiDiffEntry
    {
            enum class Impact : std::uint8_t
            {
                None,
                Addition,
                Changed,
                Breaking,
            };

            Impact SourceImpact = Impact::None;
            Impact AbiImpact = Impact::None;
            std::string ModulePath;
            std::string EntityName;
            std::string Description;
    };

    class HirTextPrinter final
    {
        public:
            static std::string printFunctionBody(const sema::SemaSession& Session, const hir::HirFuncBody& Body);
            static std::string printModule(const sema::SemaSession& Session, const hir::HirModule& Module);
    };

    class InkMetaInspector final
    {
        public:
            static std::expected<std::string, inkmeta::MetaError> inspectHeaderAndManifest(const inkmeta::InkMetaContainerReader& Reader, OutputFormat Format);
            static std::expected<void, inkmeta::MetaError> verifyAllRecords(inkmeta::PackageStoreRegistry& Registry, inkmeta::PackageMetadataStore& TargetStore);
            static std::expected<std::string, inkmeta::MetaError> dumpStore(inkmeta::PackageStoreRegistry& Registry, inkmeta::PackageMetadataStore& TargetStore, const MetaDumpOptions& Options);
    };

    class AbiSurfaceDiffer final
    {
        public:
            static std::expected<std::vector<AbiDiffEntry>, inkmeta::MetaError> compare(inkmeta::PackageStoreRegistry& BaselineRegistry, inkmeta::PackageMetadataStore& Baseline, inkmeta::PackageStoreRegistry& CandidateRegistry, inkmeta::PackageMetadataStore& Candidate);
    };
} // namespace ink::inspect
```
