# Fibonacci 执行性能基准

各实现使用无记忆化的递归算法 `fib(n) = n if n < 2 else fib(n - 1) + fib(n - 2)`。本目录包含 C++、C#、Python、Lua、JavaScript 和 Daslang 实现，以及构建和对比脚本。`fib(32)` 的结果为 `2178309`。

## 计时口径

- 只计时递归 `fib(n)` 调用。
- 不计入脚本解析、代码生成、显式预热、结果校验、进程启动和输出。Daslang 显式 LLVM JIT 编译在计时前完成；V8 自行管理分层编译，不能保证后续或后台 JIT 活动全部发生在计时之外。
- 每个进程先预热 3 次，再记录 11 次；运行 3 轮，每项共 33 个样本，报告合并样本的中位数。
- Windows 子进程绑定逻辑 CPU 2，使用 High 优先级；每轮轮换运行顺序，所有结果在计时区间之后校验。
- 源码算法一致，原生编译器和 JIT 可以优化递归，因此机器级调用次数不保证相同。

## Windows 构建与运行

先初始化仓库子模块。准备 MSYS2 UCRT64 GCC、Ninja、Python 和 Node.js。将 Lua 5.5.1 源码、Daslang 0.6.5 Windows x64 wheel 和 Mono 6.12.0.206 x64 解包到以下命令使用的目录。[Lua 源码](https://www.lua.org/ftp/) · [Daslang 发布文件](https://github.com/GaijinEntertainment/daScript/releases/expanded_assets/v0.6.5) · [Mono 下载](https://www.mono-project.com/download/stable/)

在仓库根目录按本机安装位置调整以下 PowerShell 命令。每条运行命令采集一轮，参数依次为 `n`、采样次数和预热次数。下方历史结果采用三轮轮换、固定 CPU 和优先级的计时口径。

```powershell
git submodule update --init --recursive

$GccBin = "C:/msys64/ucrt64/bin"
$Ninja = "$env:LOCALAPPDATA/Programs/CLion/bin/ninja/win/x64/ninja.exe"
$Python = (Get-Command python.exe).Source
$Node = (Get-Command node.exe).Source
$env:Path = "$GccBin;$env:Path"
$Build = "build/benchmark/gcc-o3-shipping"
$LuaBuild = "build/benchmark/tools/lua-o3"
$LuaSource = (Resolve-Path "build/benchmark/tools/lua-5.5.1/src").Path
$Daslang = "build/benchmark/tools/daslang-0.6.5/daslang/_sdk/bin/daslang.exe"
$MonoRoot = "build/benchmark/tools/mono-6.12.0.206/Mono"
$Mono = "$MonoRoot/bin/mono.exe"
$Mcs = "$MonoRoot/lib/mono/4.5/mcs.exe"
$CsharpBuild = "build/benchmark/tools/csharp"

cmake -S . -B $Build -G Ninja "-DCMAKE_MAKE_PROGRAM=$Ninja" "-DCMAKE_C_COMPILER=$GccBin/gcc.exe" "-DCMAKE_CXX_COMPILER=$GccBin/g++.exe" -DCMAKE_BUILD_TYPE=Release -DINK_BUILD_MODE=shipping -DINK_BUILD_VM_BENCHMARKS=ON -DBUILD_TESTING=OFF "-DCMAKE_C_FLAGS_RELEASE=-O3 -DNDEBUG" "-DCMAKE_CXX_FLAGS_RELEASE=-O3 -DNDEBUG"
cmake --build $Build --target cpp_fib_benchmark --parallel 8

cmake -S benchmark/fib/lua -B $LuaBuild -G Ninja "-DCMAKE_MAKE_PROGRAM=$Ninja" "-DCMAKE_C_COMPILER=$GccBin/gcc.exe" -DCMAKE_BUILD_TYPE=Release "-DCMAKE_C_FLAGS_RELEASE=-O3 -DNDEBUG" "-DLUA_SOURCE_DIR=$LuaSource"
cmake --build $LuaBuild --target lua benchmark_clock --parallel 8

New-Item -ItemType Directory -Force -Path $CsharpBuild | Out-Null
& $Mono $Mcs -optimize+ "-out:$CsharpBuild/fib.exe" benchmark/csharp/Benchmark.cs benchmark/fib/fib.cs

$env:PYTHON_JIT = "0"
$env:FIB_BENCHMARK_CLOCK = (Resolve-Path "$LuaBuild/bin/benchmark_clock.dll").Path
& "$Build/benchmark/fib/cpp_fib_benchmark.exe" 32 11 3
& $Python benchmark/fib/fib.py 32 11 3
& "$LuaBuild/bin/lua.exe" benchmark/fib/fib.lua 32 11 3
& $Node benchmark/fib/fib.js 32 11 3
& $Node --jitless benchmark/fib/fib.js 32 11 3
& $Mono --interp "$CsharpBuild/fib.exe" 32 11 3
& $Mono "$CsharpBuild/fib.exe" 32 11 3
& $Daslang benchmark/fib/fib.das -no-module-cache -- 32 11 3
& $Daslang benchmark/fib/fib.das -no-module-cache -jit -jit-no-cache -- 32 11 3
```

C++ 和 Lua 均显式使用 `-O3 -DNDEBUG`。Lua 的 `benchmark_clock` 模块在 Windows 上通过 `QueryPerformanceCounter` 测量经过时间。

C# 的两种模式使用同一个由 `mcs -optimize+` 生成的程序集。Mono 的 `--interp` 选择 IL 解释器，默认模式使用 JIT。两者都通过 `Stopwatch.GetTimestamp()` 计时。

两条 JavaScript 命令使用同一份 `fib.js` 和相同参数。默认模式允许 V8 JIT 优化；`--jitless` 用于测量禁用 JIT 的解释执行路径。

Daslang 的两条命令分别运行解释器与 LLVM JIT。JIT 模式使用 `-jit -jit-no-cache`，编译在计时前完成。

## 测量结果（2026-11-18）

- AMD Ryzen 9 9950X3D，Windows 11 26200，逻辑 CPU 2，High 优先级。
- 工作量为 `n=32`。每轮预热 3 次、采样 11 次，共 3 轮，各项报告 33 个样本的中位数。
- C++ 和 Lua 5.5.1 使用 GCC 16.1.0 和 `-O3 -DNDEBUG`。
- CPython 3.13.2 设置 `PYTHON_JIT=0`。JavaScript 使用 Node.js 24.13.0 / V8 13.6.233.17-node.37。
- C# 使用 Mono 6.12.0.206 x64。Daslang 使用官方 0.6.5 Windows x64 wheel。

| 实现 | 执行模式 | 中位耗时（ms） |
| --- | --- | ---: |
| C++ | 原生编译，O3 | 1.4670 |
| C# | Mono IL 解释器 | 77.3476 |
| C# | Mono JIT | 7.6611 |
| Python | CPython 解释器，JIT 未启用 | 145.6409 |
| Lua | 解释器，宿主 O3 构建 | 69.9332 |
| JavaScript 默认模式 | V8，允许 JIT 优化 | 11.9036 |
| JavaScript `--jitless` | V8，禁用 JIT | 85.9807 |
| Daslang | 解释器 | 29.5980 |
| Daslang | LLVM JIT | 3.5071 |

表中各项的测量样本均通过校验，`fib(32)` 为 `2178309`。

原始样本、完整命令、运行时版本和汇总统计保存于 `build/benchmark/fib/results.json`。原始数据和构建产物不纳入源码提交。
