#!/usr/bin/env python3
"""Build, cross-verify, and benchmark Ink against C, C++, Rust, Go, D, and Zig.

All 7 industry-standard benchmarks share an identical CLI contract:
    <exe> [N] [SAMPLES] [WARMUP]
and output a single-line JSON object containing verification outputs and
nanosecond-precision per-sample timings.

Build artifacts and raw benchmark results are written under `build/benchmark/`
so the source tree under `docs/benchmark/` stays clean.
"""

from __future__ import annotations

import argparse
from contextlib import contextmanager
import ctypes
from datetime import datetime, timezone
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import shutil
import statistics
import subprocess
import sys
import time
from typing import Any


REPO_ROOT = Path(__file__).resolve().parent.parent.parent
BENCH_ROOT = Path(__file__).resolve().parent
DEFAULT_BUILD_OUT = REPO_ROOT / "build" / "benchmark" / "out"
DEFAULT_TOOLS_DIR = REPO_ROOT / "build" / "benchmark" / "tools"
DEFAULT_SYSROOT = REPO_ROOT / "build" / "benchmark" / "sysroot"
DEFAULT_RESULTS_JSON = REPO_ROOT / "build" / "benchmark" / "results.json"

BENCHMARKS: dict[str, dict[str, Any]] = {
    "nbody": {
        "default_n": 2000000,
        "quick_n": 200000,
        "ink_deps": ["std.io", "std.time", "std.math", "std.fmt"],
        "verify_floats": ["e0", "e1"],
        "verify_ints": [],
    },
    "spectral_norm": {
        "default_n": 2000,
        "quick_n": 500,
        "ink_deps": ["std.io", "std.time", "std.math", "std.fmt"],
        "verify_floats": ["value"],
        "verify_ints": [],
    },
    "mandelbrot": {
        "default_n": 2000,
        "quick_n": 500,
        "ink_deps": ["std.io", "std.time", "std.fmt"],
        "verify_floats": [],
        "verify_ints": ["checksum"],
    },
    "fannkuch_redux": {
        "default_n": 10,
        "quick_n": 9,
        "ink_deps": ["std.io", "std.time", "std.fmt"],
        "verify_floats": [],
        "verify_ints": ["checksum", "max_flips"],
    },
    "binary_trees": {
        "default_n": 15,
        "quick_n": 12,
        "ink_deps": ["std.io", "std.time", "std.fmt"],
        "verify_floats": [],
        "verify_ints": ["checksum"],
    },
    "matmul": {
        "default_n": 768,
        "quick_n": 128,
        "ink_deps": ["std.io", "std.time", "std.fmt"],
        "verify_floats": ["value"],
        "verify_ints": [],
    },
    "sieve": {
        "default_n": 50000000,
        "quick_n": 2000000,
        "ink_deps": ["std.io", "std.time", "std.fmt"],
        "verify_floats": [],
        "verify_ints": ["count", "checksum"],
    },
}

TARGETS_ORDER = [
    "ink",
    "c_clang",
    "c_gcc",
    "cpp_clang",
    "cpp_gcc",
    "rust",
    "go",
    "d_ldc",
    "zig",
]

TARGET_DISPLAY = {
    "ink": "Ink (inkc -O3)",
    "c_clang": "C (Clang -O3)",
    "c_gcc": "C (GCC -O3)",
    "cpp_clang": "C++ (Clang -O3)",
    "cpp_gcc": "C++ (GCC -O3)",
    "rust": "Rust (rustc -O3)",
    "go": "Go (gc)",
    "d_ldc": "D (LDC2 -O3 -release)",
    "zig": "Zig (-OReleaseFast)",
}

TARGET_EXTENSION = {
    "ink": ".ink",
    "c_clang": ".c",
    "c_gcc": ".c",
    "cpp_clang": ".cpp",
    "cpp_gcc": ".cpp",
    "rust": ".rs",
    "go": ".go",
    "d_ldc": ".d",
    "zig": ".zig",
}


@contextmanager
def pin_cpu(cpu: int):
    """Pin this process and inherited child processes to a single logical CPU."""
    if cpu < 0:
        yield
        return
    if os.name == "nt":
        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel.GetCurrentProcess.restype = ctypes.c_void_p
        kernel.GetProcessAffinityMask.argtypes = [
            ctypes.c_void_p,
            ctypes.POINTER(ctypes.c_size_t),
            ctypes.POINTER(ctypes.c_size_t),
        ]
        kernel.SetProcessAffinityMask.argtypes = [ctypes.c_void_p, ctypes.c_size_t]
        process = kernel.GetCurrentProcess()
        old_mask = ctypes.c_size_t()
        system_mask = ctypes.c_size_t()
        if not kernel.GetProcessAffinityMask(process, ctypes.byref(old_mask), ctypes.byref(system_mask)):
            raise ctypes.WinError(ctypes.get_last_error())
        target_mask = 1 << cpu
        if not (old_mask.value & target_mask):
            raise ValueError(f"CPU {cpu} is outside available affinity mask {old_mask.value:#x}")
        if not kernel.SetProcessAffinityMask(process, target_mask):
            raise ctypes.WinError(ctypes.get_last_error())
        try:
            yield
        finally:
            kernel.SetProcessAffinityMask(process, old_mask.value)
    else:
        old_affinity = os.sched_getaffinity(0)
        os.sched_setaffinity(0, {cpu})
        try:
            yield
        finally:
            os.sched_setaffinity(0, old_affinity)


def load_msvc_env() -> dict[str, str]:
    """Import Visual Studio x64 environment variables once for MSVC-linking toolchains."""
    env = dict(os.environ)
    if os.name != "nt":
        return env
    candidates = [
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"),
    ]
    vcvars = next((p for p in candidates if p.is_file()), None)
    if vcvars is None:
        return env
    proc = subprocess.run(
        f'cmd.exe /d /c ""{vcvars}" >nul && set"',
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=True,
    )
    loaded: dict[str, str] = {}
    for line in proc.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            loaded[k] = v
    return loaded if loaded else env


def resolve_tool(explicit: str | None, candidates: list[Path], path_name: str) -> Path | None:
    if explicit:
        p = Path(explicit)
        return p if p.is_file() else None
    for c in candidates:
        if c.is_file():
            return c
    found = shutil.which(path_name)
    return Path(found) if found else None


def capture_version(cmd: list[str], env: dict[str, str] | None = None) -> str:
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace", env=env, check=False)
        text = (r.stdout or r.stderr).strip()
        lines = [ln.strip() for ln in text.splitlines() if ln.strip()]
        return " | ".join(lines[:3])
    except OSError as exc:
        return f"error: {exc}"


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def load_ink_dep_graph(sysroot: Path) -> tuple[Path, dict[str, list[str]]]:
    triple_dirs = [p for p in sysroot.iterdir() if p.is_dir() and (p / "delivery_manifest.json").is_file()]
    if not triple_dirs:
        raise FileNotFoundError(f"No delivery_manifest.json found under Ink sysroot: {sysroot}")
    triple_dir = triple_dirs[0]
    manifest = json.loads((triple_dir / "delivery_manifest.json").read_text(encoding="utf-8"))
    deps_map = {p["name"]: p["directDependencies"] for p in manifest["packages"]}
    return triple_dir / "meta", deps_map


def build_ink_extern_args(meta_dir: Path, deps_map: dict[str, list[str]], direct: list[str]) -> list[str]:
    trans: set[str] = set()
    stack = list(direct)
    while stack:
        pkg = stack.pop()
        for dep in deps_map.get(pkg, []):
            if dep not in ("std.builtin", "std.core") and dep not in direct and dep not in trans:
                trans.add(dep)
                stack.append(dep)
    args: list[str] = []
    for pkg in direct:
        args.extend(["--extern", f"{pkg}={meta_dir / (pkg + '.inkmeta')}"])
    for pkg in sorted(trans):
        args.extend(["--extern-transitive", f"{pkg}={meta_dir / (pkg + '.inkmeta')}"])
    return args


def run_process(cmd: list[str], env: dict[str, str], priority: str = "normal") -> subprocess.CompletedProcess[str]:
    kwargs: dict[str, Any] = {}
    if os.name == "nt" and priority != "normal":
        priority_map = {
            "above-normal": subprocess.ABOVE_NORMAL_PRIORITY_CLASS,
            "high": subprocess.HIGH_PRIORITY_CLASS,
        }
        kwargs["creationflags"] = priority_map[priority]
    return subprocess.run(
        cmd,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        env=env,
        check=False,
        **kwargs,
    )


def summarize_samples(samples_ns: list[int]) -> dict[str, float]:
    ms = [x / 1_000_000.0 for x in samples_ns]
    ms_sorted = sorted(ms)
    n = len(ms_sorted)
    q1 = statistics.median(ms_sorted[: n // 2]) if n >= 2 else ms_sorted[0]
    q3 = statistics.median(ms_sorted[(n + 1) // 2 :]) if n >= 2 else ms_sorted[-1]
    return {
        "count": n,
        "median_ms": statistics.median(ms_sorted),
        "mean_ms": statistics.fmean(ms_sorted),
        "min_ms": ms_sorted[0],
        "max_ms": ms_sorted[-1],
        "iqr_ms": q3 - q1,
        "stdev_ms": statistics.stdev(ms_sorted) if n >= 2 else 0.0,
    }


def verify_output(bench: str, target: str, payload: dict[str, Any], reference: dict[str, Any]) -> None:
    spec = BENCHMARKS[bench]
    if payload.get("benchmark") != bench:
        raise RuntimeError(f"[{bench}/{target}] benchmark field mismatch: {payload.get('benchmark')!r}")
    for key in spec["verify_ints"]:
        actual = int(payload[key])
        expected = int(reference[key])
        if actual != expected:
            raise RuntimeError(f"[{bench}/{target}] integer mismatch for '{key}': got {actual}, expected {expected}")
    for key in spec["verify_floats"]:
        actual = float(payload[key])
        expected = float(reference[key])
        if not math.isfinite(actual):
            raise RuntimeError(f"[{bench}/{target}] non-finite float for '{key}': {actual}")
        tol = 1e-9 * max(1.0, abs(expected))
        if abs(actual - expected) > tol:
            raise RuntimeError(f"[{bench}/{target}] float mismatch for '{key}': got {actual:.12f}, expected {expected:.12f} (tol {tol:.3e})")


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--benchmarks", nargs="*", default=list(BENCHMARKS.keys()), choices=list(BENCHMARKS.keys()))
    parser.add_argument("--targets", nargs="*", default=list(TARGETS_ORDER), choices=list(TARGETS_ORDER))
    parser.add_argument("--rounds", type=int, default=3, help="Number of rotated process rounds per benchmark.")
    parser.add_argument("--samples", type=int, default=7, help="Measured samples per round.")
    parser.add_argument("--warmup", type=int, default=2, help="Warmup iterations per process.")
    parser.add_argument("--cpu", type=int, default=2, help="Logical CPU index to pin (-1 disables pinning).")
    parser.add_argument("--priority", choices=["normal", "above-normal", "high"], default="high")
    parser.add_argument("--quick", action="store_true", help="Run smaller workloads (1 round, 3 samples, 1 warmup) for fast verification.")
    parser.add_argument("--out-dir", type=Path, default=DEFAULT_BUILD_OUT)
    parser.add_argument("--results-json", type=Path, default=DEFAULT_RESULTS_JSON)
    parser.add_argument("--inkc", type=str, default=None)
    parser.add_argument("--ink-sysroot", type=Path, default=DEFAULT_SYSROOT)
    parser.add_argument("--gcc", type=str, default=None)
    parser.add_argument("--gxx", type=str, default=None)
    parser.add_argument("--rustc", type=str, default=None)
    parser.add_argument("--go", type=str, default=None)
    parser.add_argument("--ldc2", type=str, default=None)
    parser.add_argument("--zig", type=str, default=None)
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    if args.quick:
        args.rounds = 1
        args.samples = 3
        args.warmup = 1

    args.out_dir.mkdir(parents=True, exist_ok=True)
    args.results_json.parent.mkdir(parents=True, exist_ok=True)

    msvc_env = load_msvc_env()
    gcc_env = dict(os.environ)
    if os.name == "nt":
        ucrt_bin = Path(r"C:\msys64\ucrt64\bin")
        if ucrt_bin.is_dir():
            gcc_env["PATH"] = f"{ucrt_bin};{gcc_env.get('PATH', '')}"

    inkc = resolve_tool(args.inkc, [REPO_ROOT / "build" / "src" / "tools" / "Release" / "inkc.exe"], "inkc")
    gcc = resolve_tool(args.gcc, [Path(r"C:\msys64\ucrt64\bin\gcc.exe")], "gcc")
    gxx = resolve_tool(args.gxx, [Path(r"C:\msys64\ucrt64\bin\g++.exe")], "g++")
    rustc = resolve_tool(args.rustc, [DEFAULT_TOOLS_DIR / "rust" / "bin" / "rustc.exe"], "rustc")
    go_bin = resolve_tool(args.go, [DEFAULT_TOOLS_DIR / "go" / "bin" / "go.exe"], "go")
    ldc2 = resolve_tool(args.ldc2, [DEFAULT_TOOLS_DIR / "ldc2-1.43.0-windows-x64" / "bin" / "ldc2.exe"], "ldc2")
    zig = resolve_tool(args.zig, [DEFAULT_TOOLS_DIR / "zig-x86_64-windows-0.16.0" / "zig.exe"], "zig")

    tool_check = {
        "ink": inkc,
        "c_clang": zig,
        "c_gcc": gcc,
        "cpp_clang": zig,
        "cpp_gcc": gxx,
        "rust": rustc,
        "go": go_bin,
        "d_ldc": ldc2,
        "zig": zig,
    }
    for t in args.targets:
        if tool_check[t] is None:
            print(f"ERROR: required compiler for target '{t}' not found.", file=sys.stderr)
            return 2

    ink_meta_dir: Path | None = None
    ink_deps_map: dict[str, list[str]] = {}
    if "ink" in args.targets:
        ink_meta_dir, ink_deps_map = load_ink_dep_graph(args.ink_sysroot)

    go_env = dict(os.environ)
    go_env["GOAMD64"] = "v1"
    if go_bin is not None:
        go_env["GOROOT"] = str(go_bin.parent.parent)
        go_env["PATH"] = f"{go_bin.parent};{go_env.get('PATH', '')}"

    compiler_versions = {
        "ink": capture_version([str(inkc), "--version"], msvc_env) if inkc else "",
        "c_clang": capture_version([str(zig), "cc", "--version"]) if zig else "",
        "c_gcc": capture_version([str(gcc), "--version"], gcc_env) if gcc else "",
        "cpp_clang": capture_version([str(zig), "c++", "--version"]) if zig else "",
        "cpp_gcc": capture_version([str(gxx), "--version"], gcc_env) if gxx else "",
        "rust": capture_version([str(rustc), "-vV"], msvc_env) if rustc else "",
        "go": capture_version([str(go_bin), "version"], go_env) if go_bin else "",
        "d_ldc": capture_version([str(ldc2), "--version"], msvc_env) if ldc2 else "",
        "zig": capture_version([str(zig), "version"]) if zig else "",
    }

    print("=== Toolchains ===")
    for t in args.targets:
        print(f"  {t:10s}: {compiler_versions[t]}")

    suffix = ".exe" if os.name == "nt" else ""
    built_bins: dict[str, dict[str, Path]] = {b: {} for b in args.benchmarks}
    build_meta: dict[str, dict[str, dict[str, Any]]] = {b: {} for b in args.benchmarks}

    print("\n=== Building Benchmarks ===")
    for bench in args.benchmarks:
        spec = BENCHMARKS[bench]
        for target in args.targets:
            src = BENCH_ROOT / bench / f"{bench}{TARGET_EXTENSION[target]}"
            exe = args.out_dir / f"{bench}_{target}{suffix}"
            if exe.exists():
                exe.unlink()

            if target == "ink":
                assert inkc is not None and ink_meta_dir is not None
                ink_aux_dir = args.out_dir / "ink_artifacts" / bench
                ink_aux_dir.mkdir(parents=True, exist_ok=True)
                cmd = [
                    str(inkc),
                    "--sysroot", str(args.ink_sysroot),
                    "--crate-type=bin",
                    "-O", "3",
                    "--target-cpu", "x86-64",
                    "--build-mode", "release",
                    "--out-dir", str(ink_aux_dir),
                    *build_ink_extern_args(ink_meta_dir, ink_deps_map, spec["ink_deps"]),
                    str(src),
                    "-o", str(exe),
                ]
                env = msvc_env
            elif target == "c_clang":
                assert zig is not None
                cmd = [str(zig), "cc", "-target", "x86_64-windows-gnu", "-mcpu=x86_64", "-O3", "-DNDEBUG", str(src), "-o", str(exe), "-lm"]
                env = dict(os.environ)
            elif target == "c_gcc":
                assert gcc is not None
                cmd = [str(gcc), "-march=x86-64", "-O3", "-DNDEBUG", str(src), "-o", str(exe), "-lm"]
                env = gcc_env
            elif target == "cpp_clang":
                assert zig is not None
                cmd = [str(zig), "c++", "-target", "x86_64-windows-gnu", "-mcpu=x86_64", "-std=c++23", "-O3", "-DNDEBUG", "-fno-exceptions", "-Wno-nullability-completeness", str(src), "-o", str(exe)]
                env = dict(os.environ)
            elif target == "cpp_gcc":
                assert gxx is not None
                cmd = [str(gxx), "-march=x86-64", "-std=c++23", "-O3", "-DNDEBUG", "-fno-exceptions", str(src), "-o", str(exe)]
                env = gcc_env
            elif target == "rust":
                assert rustc is not None
                cmd = [str(rustc), "-C", "opt-level=3", "-C", "target-cpu=x86-64", str(src), "-o", str(exe)]
                env = msvc_env
            elif target == "go":
                assert go_bin is not None
                cmd = [str(go_bin), "build", "-trimpath", "-o", str(exe), str(src)]
                env = go_env
            elif target == "d_ldc":
                assert ldc2 is not None
                obj = args.out_dir / f"{bench}_{target}.obj"
                if obj.exists():
                    obj.unlink()
                cmd = [str(ldc2), "-O3", "-release", "-mcpu=x86-64", f"-of={exe}", str(src)]
                env = msvc_env
            elif target == "zig":
                assert zig is not None
                cmd = [str(zig), "build-exe", "-mcpu=x86_64", "-OReleaseFast", f"-femit-bin={exe}", str(src)]
                env = dict(os.environ)
            else:
                raise ValueError(f"Unknown target {target}")

            t0 = time.perf_counter()
            res = run_process(cmd, env=env, priority="normal")
            compile_ms = (time.perf_counter() - t0) * 1000.0
            if res.returncode != 0 or not exe.is_file():
                print(f"BUILD FAILED [{bench}/{target}] (exit={res.returncode}):\nSTDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}", file=sys.stderr)
                return 1

            size_bytes = exe.stat().st_size
            built_bins[bench][target] = exe
            build_meta[bench][target] = {
                "source": src.relative_to(REPO_ROOT).as_posix(),
                "source_sha256": sha256_file(src),
                "compile_ms": round(compile_ms, 2),
                "binary_bytes": size_bytes,
                "command": cmd,
            }
            print(f"  [OK] {bench:15s} {target:10s}  compile={compile_ms:7.1f} ms  size={size_bytes / 1024.0:8.1f} KiB", flush=True)

    print(f"\n=== Running Benchmarks (rounds={args.rounds}, samples={args.samples}, warmup={args.warmup}, cpu={args.cpu}, priority={args.priority}) ===")
    results: dict[str, Any] = {
        "timestamp_utc": datetime.now(timezone.utc).isoformat(),
        "host": {
            "platform": platform.platform(),
            "machine": platform.machine(),
            "processor": platform.processor(),
            "python": platform.python_version(),
        },
        "protocol": {
            "rounds": args.rounds,
            "samples_per_round": args.samples,
            "warmup_per_round": args.warmup,
            "total_samples": args.rounds * args.samples,
            "cpu_pin": args.cpu,
            "priority": args.priority,
            "quick": args.quick,
        },
        "compilers": compiler_versions,
        "benchmarks": {},
    }

    with pin_cpu(args.cpu):
        for bench in args.benchmarks:
            spec = BENCHMARKS[bench]
            n_val = spec["quick_n"] if args.quick else spec["default_n"]
            print(f"\n--- {bench} (N={n_val}) ---", flush=True)

            all_samples: dict[str, list[int]] = {t: [] for t in args.targets}
            reference_payload: dict[str, Any] | None = None
            verified_payloads: dict[str, dict[str, Any]] = {}

            for round_idx in range(args.rounds):
                rotated = args.targets[round_idx % len(args.targets) :] + args.targets[: round_idx % len(args.targets)]
                for target in rotated:
                    exe = built_bins[bench][target]
                    run_env = gcc_env if target in ("c_gcc", "cpp_gcc") else dict(os.environ)
                    run_cmd = [str(exe)]
                    if args.cpu >= 0:
                        if target == "go":
                            run_env["GOMAXPROCS"] = "1"
                        elif target == "d_ldc":
                            run_cmd.append("--DRT-gcopt=parallel:0")
                    run_cmd.extend([str(n_val), str(args.samples), str(args.warmup)])
                    res = run_process(run_cmd, env=run_env, priority=args.priority)
                    if res.returncode != 0:
                        print(f"RUN FAILED [{bench}/{target}] round {round_idx + 1} (exit={res.returncode}):\n{res.stderr}", file=sys.stderr)
                        return 1
                    line = res.stdout.strip().splitlines()[-1]
                    payload = json.loads(line)
                    if reference_payload is None:
                        reference_payload = payload
                    verify_output(bench, target, payload, reference_payload)
                    verified_payloads[target] = payload
                    all_samples[target].extend(int(x) for x in payload["samples_ns"])

            bench_summary: dict[str, Any] = {
                "n": n_val,
                "reference_output": {k: reference_payload[k] for k in [*spec["verify_floats"], *spec["verify_ints"]]} if reference_payload else {},
                "targets": {},
            }
            baseline_target = "c_clang" if "c_clang" in args.targets else args.targets[0]
            baseline_median = summarize_samples(all_samples[baseline_target])["median_ms"]

            for target in args.targets:
                stats = summarize_samples(all_samples[target])
                ratio = stats["median_ms"] / baseline_median if baseline_median > 0 else 0.0
                bench_summary["targets"][target] = {
                    "display": TARGET_DISPLAY[target],
                    "build": build_meta[bench][target],
                    "stats": stats,
                    "ratio_vs_baseline": ratio,
                    "samples_ns": all_samples[target],
                }
                print(
                    f"  {target:10s}: median={stats['median_ms']:8.3f} ms  (min={stats['min_ms']:8.3f}, iqr={stats['iqr_ms']:6.3f})  vs {baseline_target}={ratio:5.2f}x",
                    flush=True,
                )

            results["benchmarks"][bench] = bench_summary

    # Compute geometric mean of median ratios vs baseline across all executed benchmarks.
    geomean: dict[str, float] = {}
    for target in args.targets:
        ratios = [results["benchmarks"][b]["targets"][target]["ratio_vs_baseline"] for b in args.benchmarks]
        geomean[target] = math.exp(sum(math.log(r) for r in ratios) / len(ratios)) if ratios else 0.0
    results["geomean_vs_baseline"] = geomean

    print("\n=== Geometric Mean (vs baseline) ===")
    for target in sorted(args.targets, key=lambda t: geomean[t]):
        print(f"  {TARGET_DISPLAY[target]:24s}: {geomean[target]:.3f}x")

    args.results_json.write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")
    print(f"\nSaved full results to: {args.results_json}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
