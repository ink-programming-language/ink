# n-body 执行性能基准

本用例测量五天体的初始动量抵消、能量计算和时间步进。算法与初始条件参照 Christoph Bauer 为 [Computer Language Benchmarks Game 编写的标量 n-body 程序](https://benchmarksgame-team.pages.debian.net/benchmarksgame/program/nbody-gcc-1.html)，时间步长固定为 `0.01`。

上游采用 Revised BSD 许可，保留的版权与分发条款见 [LICENSE.benchmarksgame](LICENSE.benchmarksgame)。

所有位置、速度、质量和中间值均采用双精度。

## 构建与运行

本目录提供 C++、C#、Python、Lua、JavaScript 和 Daslang 的标量双精度实现。JavaScript 分别运行默认模式和 `--jitless`。C# 和 Daslang 分别运行解释器及 JIT。

先按 [Fibonacci 构建说明](../fib/README.md#windows-构建与运行) 配置 `$Build`、构建 Lua、准备 Mono 和其余运行时。在同一 PowerShell 会话中从仓库根目录构建并运行 n-body。每条运行命令采集一轮。

```powershell
cmake --build $Build --target cpp_nbody_benchmark --parallel 8

& $Mono $Mcs -optimize+ "-out:$CsharpBuild/nbody.exe" benchmark/csharp/Benchmark.cs benchmark/nbody/nbody.cs

$env:PYTHON_JIT = "0"
$env:NBODY_BENCHMARK_CLOCK = (Resolve-Path "$LuaBuild/bin/benchmark_clock.dll").Path
& "$Build/benchmark/nbody/cpp_nbody_benchmark.exe" 100000 11 3
& $Python benchmark/nbody/nbody.py 100000 11 3
& "$LuaBuild/bin/lua.exe" benchmark/nbody/nbody.lua 100000 11 3
& $Node benchmark/nbody/nbody.js 100000 11 3
& $Node --jitless benchmark/nbody/nbody.js 100000 11 3
& $Mono --interp "$CsharpBuild/nbody.exe" 100000 11 3
& $Mono "$CsharpBuild/nbody.exe" 100000 11 3
& $Daslang benchmark/nbody/nbody.das -no-module-cache -- 100000 11 3
& $Daslang benchmark/nbody/nbody.das -no-module-cache -jit -jit-no-cache -- 100000 11 3
```

外部运行时不随 CMake 自动下载。Lua 需要现有 `benchmark/fib/lua_clock.c` 构建的模块。通过环境变量 `NBODY_BENCHMARK_CLOCK` 指定其位置，Windows 下使用 `QueryPerformanceCounter`。

各实现接受 `STEPS SAMPLES WARMUP`，Daslang 在 `--` 之后接受这些参数。步数范围为 `0` 至 `100000000`。所有运行器输出包含初末能量、35 个天体状态值和全部执行耗时的单行 JSON。

## 计时与校验口径

- 每次计时都包含相同的完整模拟：恢复五天体初始状态、抵消动量、计算初始能量、执行指定时间步、计算最终能量。
- 解析、进程启动、参考计算、显式预热、结果校验和输出均不计时。Daslang 显式 LLVM JIT 启动编译在计时开始前完成；V8 自行管理分层编译，不能保证所有后续或后台 JIT 活动都发生在计时之外。
- 每个进程显式预热 3 次，再采样 11 次；运行 3 轮，每项共 33 个样本，汇总其中位数。Windows 子进程绑定逻辑 CPU 2，使用 High 优先级；进程顺序逐轮轮换，各项串行运行。
- 显式预热前，各实现还计算一次不计时的参考结果。历史测量另启动一次 C++ 参考进程，为所有运行时提供共同的校验基准。
- 每次预热和采样均在计时后校验两项能量及全部 35 个状态值；跨运行时也比较这些值，要求有限并满足 `abs(actual - expected) <= 1e-12 * max(1, abs(expected))`。任意不匹配都会终止运行，不能只凭能量接近判断状态正确。
- 数据结构和分配采用各语言的自然实现；运行时 GC、边界检查和编译器自动优化属于各实现的成本。这是同一算法的实现比较，并不保证相同的机器指令流。

C++ 和 Lua 使用 GCC `-O3 -DNDEBUG`。C# 的 Mono 解释器和 JIT 运行同一个程序集，用 `Stopwatch.GetTimestamp()` 计时。Daslang 使用官方预编译运行时。

## 测量结果（2026-11-18）

- AMD Ryzen 9 9950X3D，Windows 11 26200，逻辑 CPU 2，High 优先级。
- 工作量为 100,000 步，`dt=0.01`。每轮预热 3 次、采样 11 次，共 3 轮，各项报告 33 个样本的中位数。
- C++ 和 Lua 5.5.1 使用 GCC 16.1.0 和 `-O3 -DNDEBUG`。
- CPython 3.13.2 设置 `PYTHON_JIT=0`。JavaScript 使用 Node.js 24.13.0 / V8 13.6.233.17-node.37。
- C# 使用 Mono 6.12.0.206 x64。Daslang 使用官方 0.6.5 Windows x64 wheel。

| 实现 | 执行模式 | 中位耗时（ms） |
| --- | --- | ---: |
| C++ | 原生编译，O3 | 3.3144 |
| C# | Mono IL 解释器 | 93.2336 |
| C# | Mono JIT | 7.2492 |
| Python | CPython 解释器，JIT 关闭 | 354.2849 |
| Lua | 解释器，宿主 O3 构建 | 95.5465 |
| JavaScript 默认模式 | V8，允许 JIT 优化 | 4.5277 |
| JavaScript `--jitless` | V8，禁用 JIT | 239.6431 |
| Daslang | 解释器 | 91.4571 |
| Daslang | LLVM JIT | 4.0825 |

表中各项的测量样本均通过校验。初始能量为 `-0.16907516382852447`，最终能量为 `-0.1690798593916664`。

原始样本、完整命令、运行时版本、机器信息、源码哈希、数值参考结果和汇总统计保存于 `build/benchmark/nbody/results.json`。原始数据与构建产物不纳入源码提交。
