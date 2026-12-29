# Ink 实现重构路线图

本页负责 1973c710 审查项的迁移步骤、依赖关系和回归用例。编号沿用审查记录，表内按建议实施顺序排列。前置列为直接依赖，无依赖的工作可并行。批次收口前复跑前序用例。语言、库和工具行为以各行链接为准，未决事项按[文档协作规范](../README.md)处理。实际进度看[项目说明](../../README.md)，计划本身不作为完成证据。

## 第一批　验收基线与高风险路径

| 编号及依据 | 前置 | 迁移步骤 | 验收用例 |
| --- | --- | --- | --- |
| 18 [集合入口](../semantic/03-memory-and-ownership.md#mem-buffer-take) | — | 用合法 HIR 输出复验外部访问，分开可见性和库内来源检查 | 同参数普通索引通过，外部私有调用命中相应位置的可见性错误，库内子切片单独触发来源诊断 |
| 01 [格式化](toolchain/quality/fmt.md#arch-quality-fmt) | — | 抽取同目录暂存、关闭检查、原文复验与替换，接入格式化 | 正常写回后再次格式化无变化，模拟短写、关闭失败、并发编辑均保留原件并报告失败 |
| 02 [工作区命令](toolchain/workspace/scheduler.md#arch-workspace-cli) | 01 | 预检 vendor 输入输出与归属，暂存复制后切换，检查 init、clean 的 I/O | 已有忽略文件和无关目录保持原样，第二项复制失败无部分提交，清理失败可见 |
| 03 [任务运行库](runtime/README.md#arch-runtime-task) | — | 通知记录与执行器分离，关闭时解除目标，最后引用释放同步资源 | 持有引用跨过执行器销毁后通知并归还，重复交错无旧代唤醒、无重复释放 |
| 04 [装载](toolchain/driver/linker.md#arch-driver-managed-loader) | — | 分开目标校验和本机装载，启动前完成入口解析，移除合成地址 | 异构对象可校验但查不到地址，缺失钩子不提交，本机追加后函数可调用且初始化仅一次 |
| 05 [复用](inkmeta/schema.md#arch-inkmeta-reuse) | — | 补齐源文件身份，复用会话内的外部读取重放，旧证据不足即重建 | 同内容 x.ink 改为 x/mod.ink，两处同名资源不同，热构建与干净构建结果一致 |
| 06 [代际发布](inkmeta/schema.md#arch-inkmeta-publication) | 01 | 包发布器独占清单提交，驱动固定产物代，副产物纳入冲突检查和失败恢复 | 双写者交错不回写旧代，导入库或 PDB 复制失败不登记成功，旧读者可读 |

## 第二批　命令行和宿主适配

| 编号及依据 | 前置 | 迁移步骤 | 验收用例 |
| --- | --- | --- | --- |
| 25 [路径接口](../../src/include/ink/core/support/native_path.h) | — | 分开显示名和文件身份，消除窄字符串兜底，为可恢复文件系统操作传播错误码 | 非法 UTF-8、内含 NUL、不可读当前目录均有显式错误，合法中文路径往返 |
| 24 [实参](toolchain/diagnostics.md#arch-toolchain-cli-common) | 25 | 提取平台参数采集和进程参数编码，保留测试工具的捕获、超时与内部 worker 协议 | 子进程回显空串、空格、引号、尾反斜杠和中文，逐项相等 |
| 07 [选项](toolchain/diagnostics.md#arch-toolchain-cli-common) | 24 | 复用已有选项表和公用枚举解析，分发时继承顶层结果，删除重复判定 | 直接和分发调用对合法值、缺值、非法色彩与 short 同判，检查 help 和 version |
| 08 [响应文件](toolchain/diagnostics.md#响应文件与参数透传) | 07 | 由单一入口展开，分发链携带已展开状态，透传边界交当前命令识别 | 核对嵌套相对路径、引号内字面 @、分隔符后的空串，独立 FFI 对缺少文件发出读取诊断 |
| 09 [诊断通道](toolchain/diagnostics.md#arch-toolchain-cli-common) | 07、08 | 公用选项错误转诊断，先校验通道，再由各工具独立配置 logger 和 sink | 顶层或子命令指定 JSON 得到同一可解析错误，SARIF 批次能完整解析，计时不混入产物 |

## 第三批　词法、语义身份和 ABI

| 编号及依据 | 前置 | 迁移步骤 | 验收用例 |
| --- | --- | --- | --- |
| 10 [外部键](frontend/preprocessor.md#arch-frontend-preproc-keys) | — | 抽轻量标识符判定，共用 token.def、Clang XID 和 NFC，接入清单、FFI 和元数据 | 枚举全部关键字，测试下划线、组合字符和 é 特性发布回读，轻量目标不引入完整前端 |
| 11 [配置](../../src/include/ink/core/config/config.def) | 05 | 由登记表投影影响复用的限制，向检查、构建、依赖回退与打包传同份快照 | 嵌套两层条件在上限 1 下各入口同判，先宽后严不命中旧包 |
| 16 [展开](../semantic/08-comptime-and-metaprog.md) | — | 将方法分类改为接收已解析名，静态和展开路径共享实现 | 动态及静态生成构造、初始化、析构时比较分类、错误签名和清理次数 |
| 17 [自举](sema/session.md#arch-sema-core-items) | 16 | 以签名和字段描述核对绑定，求值器只识别已绑定的方法身份 | 修改 slice 字段类型或可见性会失败，同名不同签名重载仍执行自己的函数体 |
| 29 [原子降低](codegen/emit.md#arch-codegen-atomics) | 03 | 对齐陷阱、原子与互斥操作编号，绑定类型化子码，按已知操作裁剪分支 | C 与 HIR 全量编号比对，核对固定 load 的初始 IR、动态内存序和 CAS 正反例 |
| 30 [反射](sema/reflect.md#arch-sema-reflect-comptime) | — | 让计数与输出共享 ABI 前后缀，保留图长度预检 | 非默认 ABI 类型名精确预算通过，少一字节失败 |

## 第四批　检查请求、编译与复验

| 编号及依据 | 前置 | 迁移步骤 | 验收用例 |
| --- | --- | --- | --- |
| 12 [单包检查](toolchain/workspace/scheduler.md#arch-workspace-check) | 10、11 | 集中图到请求的投影，VFS、测试和文件授权按入口显式注入 | 开启默认特性、添加预编译依赖、缺失 main，逐一对照 check、lint、doc、test、IDE |
| 13 [产物计划](toolchain/driver/inkc.md#arch-driver-emit-plan) | 06、11 | 以 crate 描述选择默认输出，统一后端包编译与中间结果收集 | 五类 crate 各测默认和显式输出，冷、热构建及 hir,obj 组合逐一核对 |
| 20 [目标发行](toolchain/ecosystem/debug.md#arch-ecosystem-sysroot-delivery) | 25 | 定位器取得代际租约并传至链接，隔离非托管目录读取分支 | 旧读者保留 A 代，B 代删除的包不再被新请求发现，释放前 GC 不回收 |
| 31 [依赖回退](codegen/driver.md#arch-codegen-dependency-fallback) | 05 | 分离是否重试与诊断提交，清除被撤销尝试 | 无回退错误一次，回退成功无旧错误，取消可识别 |
| 32 [容器](inkmeta/format.md) | — | 区分格式容量与连续分配预算，删除不可能执行的拼装，按块校验 | 边界长度、错误分块和连续读取超预算分别判定，用虚拟字节源避免实际大分配 |
| 34 [后端](codegen/driver.md#arch-codegen-driver) | 05、13、31 | 按需构造探测键，同一候选代复用输入解码，隔离未实现的查询复验 | 禁用缓存不建探测目标机，同一候选的输入只解码一次，缺证据拒绝复用 |
| 21 [快照](toolchain/ide/analysis.md#arch-ide-snapshot-inputs) | 12 | 快照只存稳定输入，试改时重绑目标和请求令牌 | 两包工程仅改下游，再 rename 上游，取消与不合法改名结果可区分 |
| 22 [请求取消](toolchain/ide/lsp.md#arch-ide-lsp) | 21 | 分离读帧和查询，按请求 id 传播取消，保证关闭时回收任务 | 同时发 A、B 只取消 A，B 完成，退出后无工作线程残留 |
| 23 [修复批次](toolchain/quality/lint.md#arch-quality-lint) | 01、12 | 从分析快照取原文摘要，核对未编辑依赖、配置和 VCS 状态，接入条件回滚 | 分析后正文或依赖变化拒写，第二次替换失败恢复旧件，Windows 和 POSIX 各验脏工作区 |

## 第五批　标准库与诊断

| 编号及依据 | 前置 | 迁移步骤 | 验收用例 |
| --- | --- | --- | --- |
| 15 [任务结果](../std/task.md) | 03、17 | 合并结果布局、移动及析构适配，分开 void 和拥有资源的结果 | 分别取出、弃用、超时和取消，拥有值恰好析构一次 |
| 14 [任务 API](../std/task.md) | 15 | 逐项接通 join、race、take、fromCallback、submit 的库入口与运行库 | 从源码构建发行包，消费者新进程逐项验证返回值、取消、竞争和清理 |
| 19 [诊断覆盖](implementation-roadmap.md#诊断与语言覆盖) | 18、29 | 倒查已登记用户诊断，在现有绑定和流分析阶段补证据，区分保留项 | 裸接口、集合转移、守卫寿命、丢锁、CAS 重试各含正反例，删掉发射点时检查失败 |

## 第六批　维护成本与交付

| 编号及依据 | 前置 | 迁移步骤 | 验收用例 |
| --- | --- | --- | --- |
| 26 [协议](toolchain/ide/lsp.md#arch-ide-lsp) | 22 | 统一 JSON 字符串、数字和节点解析，业务层独立验证 schema | 代理对、非法转义、指数、溢出在三处一致处理，RPC 参数无二次解析 |
| 27 [清单](toolchain/workspace/manifest.md) | 25 | 提取 TOML 语法层，配置消费者保留字段校验，解析失败停止覆盖 | 含等号、井号和转义的目录键连续写入再读取，损坏旧文件原样保留 |
| 28 [坐标](toolchain/ide/lsp.md#arch-ide-lsp) | 21 | 共用 Core 解码、行索引，按版本缓存映射或顺序扫描 | 三种换行和非 BMP 字符双向往返，大文件 token 映射不逐次扫描文件前缀 |
| 33 [组件](toolchain/ecosystem/debug.md#arch-ecosystem-inkup) | 27 | 单一组件表驱动枚举和安装，文件可解析后提交状态 | 每项安装后能定位程序，缺失文件或只有标记不算安装成功 |
| 35 [集合](../std/README.md) | 18、19 | 复用私有缓冲搬移与前缀析构，保留集合独有的比较和配对 | 对不可复制元素检查扩容、搬移、逆序析构和 NaN 键 |
| 36 [包格式](inkmeta/format.md) | 05、12、32 | 按记录族拆分读写器，隔离跨会话身份映射，保留格式登记表 | 对旧样本、往返、截断输入和多包检查比较前后结果及诊断 |
| 37 [测试接入](implementation-roadmap.md#测试接入) | 19 | 以阶段表和测试目标属性派生运行、依赖和覆盖集合 | 漏注册、漏归属或缺少执行证据分别失败，配置开关组合无虚假缺口 |
| 38 [交付](implementation-roadmap.md#跨目标交付) | 04、14、20、33、37 | 补安装清单，检查编辑器依赖来源和干净环境恢复，按实际证据更新项目说明 | 在空目录安装并运行消费包，核对可选 worker 与编辑器依赖，分别记录异构检查及本机执行 |

## 批次收口

每一步保留改动前的反例、同参数正例、改动后诊断或可观察结果。共用入口迁移后删除旧分支并反查调用点。每批执行仓库[构建和测试](../../README.md)中的相关目标及依赖检查，文档调整按[完成前检查](../README.md#完成前检查)核对。最终从干净目录复跑完整测试和[分阶段验收](implementation-roadmap.md#验证与覆盖追踪)。未运行的环境或仅有组件证据的项目单列。
