#!/usr/bin/env python3
"""Verify Stage 0 diagnostic registry parity, test coverage, and 3-way CTest inventory diff.

Requires Python 3.10 or newer.
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

from check_docs import ARCHITECTURE_DIAGNOSTIC_REGISTRIES, parse_architecture_diagnostic_registry


DIAG_USER_DEF = Path("src/include/ink/core/diagnostic/diagnostic_user.def")
DIAG_ICE_DEF = Path("src/include/ink/core/diagnostic/diagnostic_ice.def")
TESTCASE_CMAKELISTS = Path("src/testcase/CMakeLists.txt")

DOMAIN_INFO: dict[str, tuple[int, str]] = {
    "Tokenizer": (0x01, "T"),
    "Parser": (0x02, "P"),
    "Semantic": (0x03, "S"),
    "Preprocessor": (0x05, "PP"),
    "InkMeta": (0x06, "M"),
    "CodeGen": (0x07, "G"),
    "Core": (0x08, "C"),
    "Driver": (0x09, "D"),
    "Workspace": (0x0A, "W"),
    "Tooling": (0x0B, "L"),
}

STAGE0_DOMAINS = frozenset({"Core", "Tokenizer", "Preprocessor", "Parser"})


@dataclass(frozen=True)
class DiagnosticEntry:
    name: str
    hex_value: int
    domain: str
    code: str
    diag_class: str
    source_file: str


def parse_diagnostic_defs(repository: Path) -> tuple[list[DiagnosticEntry], list[str]]:
    entries: list[DiagnosticEntry] = []
    errors: list[str] = []
    pattern = re.compile(r'^INK_DIAGNOSTIC\(\s*([A-Za-z0-9_]+)\s*,\s*(0x[0-9A-Fa-f]{8})U\s*,\s*([A-Za-z0-9_]+)\s*,\s*"([^"]+)"\s*,\s*([A-Za-z0-9_]+)', re.M)
    seen_names: set[str] = set()
    seen_codes: set[str] = set()
    seen_hex: set[int] = set()

    for rel_path in (DIAG_USER_DEF, DIAG_ICE_DEF):
        full_path = repository / rel_path
        text = full_path.read_text(encoding="utf-8-sig")
        if len(pattern.findall(text)) != len(re.findall(r"^\s*INK_DIAGNOSTIC\(", text, re.M)):
            errors.append(f"{rel_path}: unrecognized diagnostic definition")
        for match in pattern.finditer(text):
            name = match.group(1)
            hex_val = int(match.group(2), 16)
            domain = match.group(3)
            code = match.group(4)
            diag_class = match.group(5)
            expected_class = "User" if rel_path == DIAG_USER_DEF else "InternalCompilerError"
            if diag_class != expected_class:
                errors.append(f"{rel_path}: {code} must be classified as {expected_class}")
            top_byte = (hex_val >> 24) & 0xFF

            if top_byte == 0x04:
                errors.append(f"{rel_path.as_posix()}: diagnostic '{name}' ({code}) illegally uses retired VM domain 0x04")
            if domain not in DOMAIN_INFO:
                errors.append(f"{rel_path.as_posix()}: diagnostic '{name}' has unknown domain '{domain}'")
            else:
                expected_domain_id, expected_prefix = DOMAIN_INFO[domain]
                if top_byte != expected_domain_id:
                    errors.append(f"{rel_path.as_posix()}: diagnostic '{name}' hex 0x{hex_val:08X} top byte does not match domain '{domain}' (0x{expected_domain_id:02X})")
                code_match = re.fullmatch(rf"INK-{re.escape(expected_prefix)}(\d{{4}})", code)
                if not code_match:
                    errors.append(f"{rel_path.as_posix()}: diagnostic '{name}' code '{code}' does not match prefix 'INK-{expected_prefix}'")
                else:
                    expected_hex = (expected_domain_id << 24) | int(code_match.group(1))
                    if hex_val != expected_hex:
                        errors.append(f"{rel_path.as_posix()}: diagnostic '{name}' hex 0x{hex_val:08X} does not match code '{code}' (expected 0x{expected_hex:08X})")

            if name in seen_names:
                errors.append(f"{rel_path.as_posix()}: duplicate diagnostic enum '{name}'")
            seen_names.add(name)
            if code in seen_codes:
                errors.append(f"{rel_path.as_posix()}: duplicate diagnostic code '{code}'")
            seen_codes.add(code)
            if hex_val in seen_hex:
                errors.append(f"{rel_path.as_posix()}: duplicate diagnostic hex value 0x{hex_val:08X}")
            seen_hex.add(hex_val)

            entries.append(DiagnosticEntry(name=name, hex_value=hex_val, domain=domain, code=code, diag_class=diag_class, source_file=rel_path.as_posix()))

    return entries, errors


def parse_architecture_registries(repository: Path) -> tuple[dict[str, int], list[str]]:
    codes: dict[str, int] = {}
    errors: list[str] = []
    for prefix, domain_id, rel_path in ARCHITECTURE_DIAGNOSTIC_REGISTRIES:
        numbers, issues = parse_architecture_diagnostic_registry(repository / rel_path, prefix, domain_id, repository)
        errors.extend(issues)
        for number in numbers:
            codes[f"INK-{prefix}{number:04d}"] = (domain_id << 24) | number
    return codes, errors


def collect_owned_test_files(repository: Path) -> list[Path]:
    git = shutil.which("git")
    if git is not None:
        result = subprocess.run([git, "-C", str(repository), "ls-files", "--cached", "--others", "--exclude-standard", "-z", "--", "src/testcase"], stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
        if result.returncode == 0:
            files: list[Path] = []
            for raw in result.stdout.split(b"\0"):
                if not raw:
                    continue
                rel = Path(os.fsdecode(raw))
                if any(part.startswith("cmake-build-") or part == "build" for part in rel.parts):
                    continue
                if rel.name.endswith("_test.cpp"):
                    candidate = repository / rel
                    if candidate.is_file():
                        files.append(candidate)
            return sorted(files, key=lambda p: p.as_posix())
    return sorted([p for p in (repository / "src/testcase").rglob("*_test.cpp") if not any(part.startswith("cmake-build-") for part in p.parts)], key=lambda p: p.as_posix())


def read_build_target_flags(build_dir: Path) -> tuple[bool, bool]:
    is_windows = os.name == "nt"
    enable_assertions = True
    config_header = build_dir / "include/ink/core/config.h"
    if config_header.is_file():
        text = config_header.read_text(encoding="utf-8-sig")
        win_match = re.search(r"^\s*#define\s+INK_PLATFORM_WINDOWS\s+(\d+)", text, re.M)
        if win_match:
            is_windows = int(win_match.group(1)) != 0
        ship_match = re.search(r"^\s*#define\s+INK_BUILD_SHIPPING\s+(\d+)", text, re.M)
        if ship_match:
            enable_assertions = int(ship_match.group(1)) == 0
    return is_windows, enable_assertions


def collect_declared_tests(repository: Path, test_files: list[Path], is_windows: bool, enable_assertions: bool) -> tuple[set[str], set[str], list[str]]:
    declared: set[str] = set()
    conditionally_excluded: set[str] = set()
    comment_errors: list[str] = []
    test_macro_re = re.compile(r"^\s*TEST(?:_F)?\(\s*([A-Za-z0-9_]+)\s*,\s*([A-Za-z0-9_]+)\s*\)")

    for path in test_files:
        lines = path.read_text(encoding="utf-8-sig").splitlines()
        rel = path.relative_to(repository).as_posix()
        active_stack: list[bool] = []
        for idx, line in enumerate(lines):
            stripped = line.strip()
            if stripped.startswith("#ifndef "):
                macro = stripped[len("#ifndef "):].strip()
                if macro == "_WIN32":
                    active_stack.append(not is_windows)
                else:
                    active_stack.append(True)
                continue
            if stripped.startswith("#ifdef "):
                macro = stripped[len("#ifdef "):].strip()
                if macro == "_WIN32":
                    active_stack.append(is_windows)
                else:
                    active_stack.append(True)
                continue
            if stripped.startswith("#if "):
                expr = stripped[len("#if "):].strip()
                if expr == "INK_ENABLE_ASSERTIONS":
                    active_stack.append(enable_assertions)
                elif expr == "!INK_ENABLE_ASSERTIONS":
                    active_stack.append(not enable_assertions)
                elif expr == "defined(_WIN32)":
                    active_stack.append(is_windows)
                elif expr == "!defined(_WIN32)":
                    active_stack.append(not is_windows)
                else:
                    active_stack.append(True)
                continue
            if stripped.startswith("#else"):
                if active_stack:
                    active_stack[-1] = not active_stack[-1]
                continue
            if stripped.startswith("#endif"):
                if active_stack:
                    active_stack.pop()
                continue

            match = test_macro_re.match(line)
            if not match:
                continue
            suite_name = match.group(1)
            case_name = match.group(2)
            full_name = f"{suite_name}.{case_name}"
            is_active = all(active_stack)

            # Verify AGENTS.md rule: every TEST/TEST_F must have a preceding comment.
            prev_idx = idx - 1
            while prev_idx >= 0 and not lines[prev_idx].strip():
                prev_idx -= 1
            if prev_idx < 0 or not lines[prev_idx].lstrip().startswith(("//", "/*", "*")):
                comment_errors.append(f"{rel}:{idx + 1}: missing descriptive comment above '{full_name}'")

            if not is_active:
                conditionally_excluded.add(full_name)
                continue
            if full_name in declared:
                comment_errors.append(f"{rel}:{idx + 1}: duplicate declared GoogleTest case '{full_name}'")
            declared.add(full_name)

    cmake_text = (repository / TESTCASE_CMAKELISTS).read_text(encoding="utf-8-sig")
    for match in re.finditer(r"^\s*add_test\(\s*NAME\s+([A-Za-z0-9_.-]+)", cmake_text, re.M):
        declared.add(match.group(1))

    return declared, conditionally_excluded, comment_errors


@dataclass
class TestRun:
    passed: set[str]
    failed: set[str]
    skipped: set[str]
    checks: dict[str, set[str]]


def parse_ctest_junit(junit_path: Path) -> TestRun:
    run = TestRun(set(), set(), set(), {})
    for case in ET.parse(junit_path).iter("testcase"):
        name = case.get("name", "").strip()
        if not name or name in run.passed or name in run.failed or name in run.skipped:
            raise ValueError(f"empty or duplicate JUnit test name {name!r}")
        status = case.get("status", "run").strip().lower()
        if case.find("skipped") is not None or status in {"notrun", "skipped", "disabled"}:
            run.skipped.add(name)
        elif case.find("failure") is not None or case.find("error") is not None or status not in {"run", "passed", "completed"}:
            run.failed.add(name)
        else:
            run.passed.add(name)
            output = case.findtext("system-out") or ""
            if "[This part of the test output was removed" in output:
                raise ValueError(f"truncated CTest output for {name!r}, cannot verify assertions")
            for line in output.splitlines():
                match = re.fullmatch(r"INK_CHECKED_DIAGNOSTIC (INK-[A-Z]+\d{4})", line)
                if match:
                    run.checks.setdefault(match[1], set()).add(name)
    return run


def check_inventory(declared: set[str], registered: set[str], run: TestRun, required: set[str]) -> list[str]:
    observed = run.passed | run.failed | run.skipped
    verified = {code for code, tests in run.checks.items() if tests & run.passed & registered & declared}
    differences = {
        "MISSING_REGISTRATION": declared - registered,
        "UNEXPECTED_REGISTRATION": registered - declared,
        "UNEXECUTED_TEST": registered - observed,
        "UNEXPECTED_EXECUTION": observed - registered,
        "SKIPPED_TEST": run.skipped,
        "FAILED_TEST": run.failed,
        "UNCOVERED_STAGE0_DIAGNOSTIC": required - verified,
        "UNEXPECTED_STAGE0_DIAGNOSTIC": verified - required,
    }
    return [f"{category}: {item}" for category, items in differences.items() for item in sorted(items)]


def parse_arguments() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, default=Path(__file__).resolve().parent.parent)
    parser.add_argument("--build-dir", type=Path, default=Path("build"))
    parser.add_argument("--config", default="Release")
    parser.add_argument("--ctest", default="ctest")
    parser.add_argument("--ctest-list-file", type=Path, help="Captured ctest --show-only=json-v1 inventory.")
    parser.add_argument("--junit-file", type=Path, help="Verify a captured CTest JUnit run with diagnostic assertions instead of executing tests.")
    return parser.parse_args()


def collect_run(arguments: argparse.Namespace, build_dir: Path) -> tuple[set[str], TestRun]:
    command = [arguments.ctest, "--test-dir", str(build_dir), "-C", arguments.config]
    if arguments.ctest_list_file:
        inventory = json.loads(arguments.ctest_list_file.read_text(encoding="utf-8-sig"))
    else:
        inventory = json.loads(subprocess.check_output([*command, "--show-only=json-v1"]))
    tests = inventory["tests"]
    registered = {test["name"] for test in tests}
    if not registered or len(registered) != len(tests):
        raise ValueError("empty or duplicate CTest registration")

    junit = arguments.junit_file
    if junit is None:
        env = dict(os.environ, INK_TEST_DIAGNOSTIC_COVERAGE="1")
        # Publish only output from this invocation. A stale report must not mask a failed run.
        with tempfile.TemporaryDirectory(dir=build_dir) as directory:
            report = Path(directory) / "results.xml"
            result = subprocess.run([*command, "--output-on-failure", "--test-output-size-passed", "1048576", "--output-junit", str(report)], env=env, check=False)
            if not report.is_file():
                result.check_returncode()
                raise ValueError("CTest did not produce a JUnit report")
            config = re.sub(r"[^A-Za-z0-9_.-]", "_", arguments.config)
            junit = report.replace(build_dir / f"stage0-{config}.xml")
        run = parse_ctest_junit(junit)
        if not run.failed and not run.skipped:
            result.check_returncode()
        return registered, run

    for test in tests:
        if test.get("command"):
            binary = Path(test["command"][0])
            if binary.is_file() and binary.stat().st_mtime_ns > junit.stat().st_mtime_ns:
                raise ValueError(f"stale JUnit report predates {binary}")
    return registered, parse_ctest_junit(junit)


def main() -> int:
    arguments = parse_arguments()
    repository = arguments.repo.resolve()
    build_dir = arguments.build_dir if arguments.build_dir.is_absolute() else (repository / arguments.build_dir)

    errors: list[str] = []

    # 1. Diagnostic registry vs .def parity and Stage 0 test coverage.
    def_entries, def_errors = parse_diagnostic_defs(repository)
    errors.extend(def_errors)
    arch_codes, arch_errors = parse_architecture_registries(repository)
    errors.extend(arch_errors)

    def_by_code = {entry.code: entry for entry in def_entries}
    for code, expected_hex in sorted(arch_codes.items()):
        if code not in def_by_code:
            errors.append(f"DIAG_MISSING_IN_DEF: architecture diagnostic '{code}' (0x{expected_hex:08X}) is missing from diagnostic_*.def")
        elif def_by_code[code].hex_value != expected_hex:
            errors.append(f"DIAG_HEX_MISMATCH: '{code}' has 0x{def_by_code[code].hex_value:08X} in .def vs 0x{expected_hex:08X} in docs")

    for entry in def_entries:
        if entry.domain not in STAGE0_DOMAINS and entry.code not in arch_codes:
            errors.append(f"DIAG_EXTRA_IN_DEF: non-Stage-0 diagnostic '{entry.code}' ({entry.name}) is not present in architecture registries")

    test_files = collect_owned_test_files(repository)
    required = {entry.code for entry in def_entries if entry.domain in STAGE0_DOMAINS}
    is_windows, enable_assertions = read_build_target_flags(build_dir)
    declared, excluded, comment_errors = collect_declared_tests(repository, test_files, is_windows, enable_assertions)
    errors.extend(comment_errors)
    try:
        registered, run = collect_run(arguments, build_dir)
    except (OSError, ValueError, KeyError, ET.ParseError, subprocess.CalledProcessError) as error:
        print(f"ERROR: could not verify CTest run: {error}", file=sys.stderr)
        return 1
    errors.extend(check_inventory(declared, registered, run, required))
    if errors:
        for error in errors:
            print(f"ERROR: {error}", file=sys.stderr)
        return 1

    print(f"OK: {len(def_entries)} registered diagnostics, {len(arch_codes)} architecture codes matched, retired domain 0x04 empty")
    print(f"OK: {len(declared)} declared, {len(registered)} registered, {len(run.passed)} passed, {len(excluded)} conditionally excluded")
    for entry in def_entries:
        if entry.code in required:
            layer = "source"
            if entry.diag_class == "InternalCompilerError":
                layer = "reserved ICE" if entry.name == "TokenizerInvalidNumericToken" else "invariant/death"
            print(f"  {entry.code} [{layer}] {', '.join(sorted(run.checks[entry.code]))}")
    print(f"OK: {len(required)} Stage 0 diagnostics checked by passing tests")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
