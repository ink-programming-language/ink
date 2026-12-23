#!/usr/bin/env python3
"""Verify Stage 0 diagnostic registry parity, test coverage, and 3-way CTest inventory diff.

Requires Python 3.10 or newer.
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import xml.etree.ElementTree as ET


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

ARCH_REGISTRIES = (
    ("S", 0x03, Path("docs/architecture/sema/diagnostics.md")),
    ("M", 0x06, Path("docs/architecture/inkmeta/format.md")),
    ("G", 0x07, Path("docs/architecture/codegen/driver.md")),
    ("D", 0x09, Path("docs/architecture/toolchain/diagnostics.md")),
    ("W", 0x0A, Path("docs/architecture/toolchain/diagnostics.md")),
    ("L", 0x0B, Path("docs/architecture/toolchain/diagnostics.md")),
)


@dataclass(frozen=True)
class DiagnosticEntry:
    name: str
    hex_value: int
    domain: str
    code: str
    diag_class: str
    source_file: str


def assign_target_stage(entry: DiagnosticEntry) -> str:
    if entry.domain in STAGE0_DOMAINS:
        return "Stage 0"
    if entry.domain == "Semantic":
        number = int(entry.code.split("S", 1)[1])
        if number < 100 or number >= 9900:
            return "Stage 1-4 (Sema Bootstrap/Core/ICE)"
        if number < 200:
            return "Stage 3 (Module Graph & Imports)"
        if number < 400:
            return "Stage 1-5 (Resolve, Attrs & Metaprog)"
        if number < 600:
            return "Stage 2-3 (Types, Layout & Polymorphism)"
        if number < 700:
            return "Stage 4 (Generics & Comptime)"
        if number < 900:
            return "Stage 1-4 (Typecheck, Flow & Ownership)"
        return "Stage 3-5 (Emission & Expansion)"
    if entry.domain == "InkMeta":
        return "Stage 6 (InkMeta Format & Validation)"
    if entry.domain == "CodeGen":
        return "Stage 1-6 (LLVM CodeGen & Driver)"
    if entry.domain == "Driver":
        return "Stage 1/6 (inkc & ink-link Driver)"
    if entry.domain == "Workspace":
        return "Stage 5/7 (Workspace & Package Manager)"
    if entry.domain == "Tooling":
        return "Stage 7-8 (LSP, Fmt, Lint, Test & FFI)"
    return "Unassigned"


def parse_diagnostic_defs(repository: Path) -> tuple[list[DiagnosticEntry], list[str]]:
    entries: list[DiagnosticEntry] = []
    errors: list[str] = []
    pattern = re.compile(r'INK_DIAGNOSTIC\(\s*([A-Za-z0-9_]+)\s*,\s*(0x[0-9A-Fa-f]{8})U\s*,\s*([A-Za-z0-9_]+)\s*,\s*"([^"]+)"\s*,\s*([A-Za-z0-9_]+)')
    seen_names: set[str] = set()
    seen_codes: set[str] = set()
    seen_hex: set[int] = set()

    for rel_path in (DIAG_USER_DEF, DIAG_ICE_DEF):
        full_path = repository / rel_path
        text = full_path.read_text(encoding="utf-8-sig")
        for match in pattern.finditer(text):
            name = match.group(1)
            hex_val = int(match.group(2), 16)
            domain = match.group(3)
            code = match.group(4)
            diag_class = match.group(5)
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
    for prefix, domain_id, rel_path in ARCH_REGISTRIES:
        full_path = repository / rel_path
        row_pattern = re.compile(rf"^\|\s*`(INK-{prefix}\d{{4}})`\s*\|\s*`(0x[0-9A-Fa-f]{{8}})U`\s*\|")
        in_code_fence = False
        fence_marker = ""
        for lineno, line in enumerate(full_path.read_text(encoding="utf-8-sig").splitlines(), start=1):
            stripped = line.lstrip()
            fence_match = re.match(r"^(`{3,}|~{3,})", stripped)
            if fence_match:
                marker = fence_match.group(1)
                if not in_code_fence:
                    in_code_fence = True
                    fence_marker = marker[0] * len(marker)
                elif stripped.startswith(fence_marker):
                    in_code_fence = False
                    fence_marker = ""
                continue
            if in_code_fence:
                continue
            match = row_pattern.match(line.strip())
            if not match:
                continue
            code = match.group(1)
            hex_val = int(match.group(2), 16)
            if (hex_val >> 24) != domain_id:
                errors.append(f"{rel_path.as_posix()}:{lineno}: unexpected domain byte for '{code}'")
            if code in codes:
                errors.append(f"{rel_path.as_posix()}:{lineno}: duplicate architecture code '{code}'")
            codes[code] = hex_val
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
    for match in re.finditer(r"\badd_test\(\s*NAME\s+([A-Za-z0-9_.-]+)", cmake_text):
        declared.add(match.group(1))

    return declared, conditionally_excluded, comment_errors


def check_stage0_diagnostic_coverage(entries: list[DiagnosticEntry], test_files: list[Path]) -> tuple[int, dict[str, int], list[str]]:
    errors: list[str] = []
    corpus = [(path.as_posix(), path.read_text(encoding="utf-8-sig")) for path in test_files]
    stage0_covered = 0
    deferred_by_stage: dict[str, int] = {}

    for entry in entries:
        stage = assign_target_stage(entry)
        if entry.domain in STAGE0_DOMAINS:
            name_re = re.compile(rf"\b{re.escape(entry.name)}\b")
            found = any(name_re.search(content) or entry.code in content for _, content in corpus)
            if found:
                stage0_covered += 1
            else:
                errors.append(f"UNCOVERED_STAGE0_DIAGNOSTIC: {entry.code} ({entry.name}, {entry.domain}/{entry.diag_class}) has no test reference in src/testcase/")
        else:
            deferred_by_stage[stage] = deferred_by_stage.get(stage, 0) + 1

    return stage0_covered, deferred_by_stage, errors


def parse_ctest_registered_list(text: str) -> set[str]:
    registered: set[str] = set()
    for line in text.splitlines():
        match = re.match(r"^\s*Test\s+#\d+:\s+(\S+)\s*$", line)
        if match:
            registered.add(match.group(1))
    return registered


def parse_ctest_junit(junit_path: Path) -> tuple[set[str], set[str]]:
    tree = ET.parse(junit_path)
    root = tree.getroot()
    executed: set[str] = set()
    failed: set[str] = set()
    for testcase in root.iter("testcase"):
        name = testcase.attrib.get("name", "").strip()
        if not name:
            continue
        status = testcase.attrib.get("status", "run").strip().lower()
        if status in {"notrun", "skipped"}:
            continue
        executed.add(name)
        has_failure = testcase.find("failure") is not None or testcase.find("error") is not None or status == "fail"
        if has_failure:
            failed.add(name)
    return executed, failed


def parse_ctest_log(log_text: str) -> tuple[set[str], set[str]]:
    executed: set[str] = set()
    failed: set[str] = set()
    pattern = re.compile(r"^\s*\d+/\d+\s+Test\s+#\d+:\s+(\S+)\s+\.+\s*(Passed|Failed|\*\*\*[^\r\n]+)", re.M)
    for match in pattern.finditer(log_text):
        name = match.group(1)
        outcome = match.group(2).strip()
        executed.add(name)
        if outcome != "Passed":
            failed.add(name)
    return executed, failed


def parse_arguments() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, default=Path(__file__).resolve().parent.parent, help="Repository root directory.")
    parser.add_argument("--build-dir", type=Path, default=Path("build"), help="CMake build directory containing CTest registration.")
    parser.add_argument("--config", default="Release", help="CTest build configuration (default: Release).")
    parser.add_argument("--ctest-list-file", type=Path, help="Optional file containing captured 'ctest -N' output (overrides invoking ctest -N).")
    parser.add_argument("--junit-file", type=Path, help="Optional JUnit XML output from a CTest execution.")
    parser.add_argument("--ctest-log-file", type=Path, help="Optional stdout log file from a CTest execution.")
    parser.add_argument("--skip-ctest-exec", action="store_true", help="Skip live CTest execution (only valid when --junit-file or --ctest-log-file is provided).")
    return parser.parse_args()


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
    stage0_covered, deferred_by_stage, cov_errors = check_stage0_diagnostic_coverage(def_entries, test_files)
    errors.extend(cov_errors)

    # 2. Declared tests vs CTest registered vs CTest executed 3-way diff.
    is_windows, enable_assertions = read_build_target_flags(build_dir)
    declared_tests, conditionally_excluded, comment_errors = collect_declared_tests(repository, test_files, is_windows, enable_assertions)
    errors.extend(comment_errors)

    if arguments.ctest_list_file is not None:
        ctest_list_text = arguments.ctest_list_file.read_text(encoding="utf-8-sig")
    else:
        ctest_exe = shutil.which("ctest")
        if ctest_exe is None:
            print("ERROR: ctest executable not found on PATH", file=sys.stderr)
            return 2
        list_proc = subprocess.run([ctest_exe, "--test-dir", str(build_dir), "-C", arguments.config, "-N"], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, check=False)
        if list_proc.returncode != 0:
            print(f"ERROR: ctest -N failed: {list_proc.stderr or list_proc.stdout}", file=sys.stderr)
            return 2
        ctest_list_text = list_proc.stdout

    registered_tests = parse_ctest_registered_list(ctest_list_text)

    if arguments.junit_file is not None:
        executed_tests, failed_tests = parse_ctest_junit(arguments.junit_file)
    elif arguments.ctest_log_file is not None:
        executed_tests, failed_tests = parse_ctest_log(arguments.ctest_log_file.read_text(encoding="utf-8-sig"))
    elif arguments.skip_ctest_exec:
        executed_tests, failed_tests = set(), set()
    else:
        ctest_exe = shutil.which("ctest")
        if ctest_exe is None:
            print("ERROR: ctest executable not found on PATH", file=sys.stderr)
            return 2
        run_proc = subprocess.run([ctest_exe, "--test-dir", str(build_dir), "-C", arguments.config, "--output-on-failure"], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, check=False)
        executed_tests, failed_tests = parse_ctest_log(run_proc.stdout)
        if run_proc.returncode != 0 and not failed_tests:
            errors.append(f"CTEST_RUN_FAILED: ctest exited with status {run_proc.returncode}")

    missing_registration = sorted(declared_tests - registered_tests)
    unexpected_registration = sorted(registered_tests - declared_tests)
    unexecuted_tests = sorted(registered_tests - executed_tests)
    sorted_failed = sorted(failed_tests)

    for test_name in missing_registration:
        errors.append(f"MISSING_REGISTRATION: declared test '{test_name}' is not registered in CTest")
    for test_name in unexpected_registration:
        errors.append(f"UNEXPECTED_REGISTRATION: CTest test '{test_name}' has no matching source/CMake declaration")
    for test_name in unexecuted_tests:
        errors.append(f"UNEXECUTED_TEST: registered CTest test '{test_name}' was not executed in this run")
    for test_name in sorted_failed:
        errors.append(f"FAILED_TEST: test '{test_name}' failed execution")

    if errors:
        for err in errors:
            print(f"ERROR: {err}", file=sys.stderr)
        print(f"Stage 0 coverage and inventory diff check FAILED with {len(errors)} error(s).", file=sys.stderr)
        return 1

    stage0_total = sum(1 for entry in def_entries if entry.domain in STAGE0_DOMAINS)
    print(f"OK: diagnostic registry parity ({len(def_entries)} total in .def, {len(arch_codes)} architecture codes matched 1:1, retired domain 0x04 empty)")
    print(f"OK: Stage 0 diagnostic coverage ({stage0_covered}/{stage0_total} active Stage 0 codes covered in src/testcase/)")
    for stage_label, count in sorted(deferred_by_stage.items()):
        print(f"INFO: deferred diagnostics [{stage_label}]: {count}")
    print(f"OK: test inventory 3-way diff (declared={len(declared_tests)}, registered={len(registered_tests)}, executed_passed={len(executed_tests)}, conditionally_excluded={len(conditionally_excluded)})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
