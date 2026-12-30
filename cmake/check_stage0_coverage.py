#!/usr/bin/env python3
"""Verify Stage 0–8 diagnostic ownership, rule coverage and CTest inventory parity.

Requires Python 3.10 or newer.
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass, field
import json
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

from check_docs import ARCHITECTURE_DIAGNOSTIC_REGISTRIES, collect_rule_headings, iter_markdown_lines, parse_architecture_diagnostic_registry, parse_diagnostic_domains


DIAG_USER_DEF = Path("src/include/ink/core/diagnostic/diagnostic_user.def")
DIAG_ICE_DEF = Path("src/include/ink/core/diagnostic/diagnostic_ice.def")
TESTCASE_CMAKELISTS = Path("src/testcase/CMakeLists.txt")

# These checks must remain required even if their add_test() calls disappear.
REQUIRED_STAGE0_CHECKS = frozenset({"DocsAndGrammarAlignmentTest", "FrontendDependencyBoundaryTest", "Stage0CoverageCheckerTest"})
STAGE0_DOMAINS = frozenset({"Core", "Tokenizer", "Preprocessor", "Parser"})
# Stages after the legacy Stage 1 diagnostic-only manifest have rule/task ownership.
STAGE_TASK_COUNTS = {2: 5, 3: 6, 4: 7, 5: 5, 6: 7, 7: 5, 8: 8}


def build_later_stage_code_pattern(repository: Path) -> re.Pattern[str]:
    prefixes = sorted({prefix for domain, (_domain_id, prefix) in parse_diagnostic_domains(repository).items() if domain not in STAGE0_DOMAINS})
    if not prefixes:
        raise ValueError("no later-stage diagnostic domains registered in diagnostic.h")
    return re.compile(rf"INK-(?:{'|'.join(re.escape(p) for p in prefixes)})\d{{4}}")


LATER_STAGE_CODE = build_later_stage_code_pattern(Path(__file__).resolve().parent.parent)


@dataclass(frozen=True)
class DiagnosticEntry:
    name: str
    hex_value: int
    domain: str
    code: str
    diag_class: str
    source_file: str


RAW_STRING_RE = re.compile(r'(?:u8|[uUL])?R"([^\s()\\]{0,16})\(')


def _is_ident_char(ch: str) -> bool:
    return ch.isalnum() or ch == "_"


def _is_char_literal_quote(source: str, index: int) -> bool:
    """Distinguish a character literal opening quote from a C++14 numeric digit separator."""
    if index == 0:
        return True
    prev = source[index - 1]
    if not _is_ident_char(prev):
        return True
    for prefix in ("u8", "u", "U", "L"):
        start = index - len(prefix)
        if start >= 0 and source[start:index] == prefix:
            return start == 0 or not _is_ident_char(source[start - 1])
    return False


def strip_cpp_comments_and_strings(source: str) -> str:
    """Replace C++ comments and string/char/raw-string literals with spaces while preserving line breaks."""
    out: list[str] = []
    index = 0
    length = len(source)
    while index < length:
        ch = source[index]
        nxt = source[index + 1] if index + 1 < length else ""
        if ch == "/" and nxt == "/":
            index += 2
            while index < length and source[index] != "\n":
                index += 1
            continue
        if ch == "/" and nxt == "*":
            index += 2
            out.append(" ")
            while index < length:
                if source[index] == "*" and index + 1 < length and source[index + 1] == "/":
                    index += 2
                    break
                if source[index] == "\n":
                    out.append("\n")
                index += 1
            continue
        # Raw string literal: optional encoding prefix (u8/u/U/L) + R"delim(...)delim", not preceded by an identifier character.
        raw_match = RAW_STRING_RE.match(source, index) if (ch in {"R", "u", "U", "L"} and (index == 0 or not _is_ident_char(source[index - 1]))) else None
        if raw_match is not None:
            delim = raw_match.group(1)
            end_marker = f'){delim}"'
            end_pos = source.find(end_marker, raw_match.end())
            chunk = source[index:] if end_pos == -1 else source[index:end_pos + len(end_marker)]
            out.append("".join("\n" if c == "\n" else " " for c in chunk))
            index = length if end_pos == -1 else end_pos + len(end_marker)
            continue
        if ch == '"' or (ch == "'" and _is_char_literal_quote(source, index)):
            quote = ch
            out.append(" ")
            index += 1
            while index < length:
                cur = source[index]
                if cur == "\\" and index + 1 < length:
                    if source[index + 1] == "\n":
                        out.append("\n")
                    index += 2
                    continue
                if cur == "\n":
                    out.append("\n")
                    index += 1
                    break
                index += 1
                if cur == quote:
                    break
            continue
        out.append(ch)
        index += 1
    return "".join(out)


def parse_diagnostic_defs(repository: Path) -> tuple[list[DiagnosticEntry], list[str]]:
    entries: list[DiagnosticEntry] = []
    errors: list[str] = []
    try:
        domain_info = parse_diagnostic_domains(repository)
    except ValueError as error:
        return entries, [str(error)]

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
            if domain not in domain_info:
                errors.append(f"{rel_path.as_posix()}: diagnostic '{name}' has unknown domain '{domain}'")
            else:
                expected_domain_id, expected_prefix = domain_info[domain]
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


def check_frontend_diagnostic_registries(repository: Path, entries: list[DiagnosticEntry]) -> list[str]:
    """The frontend documents register tokenizer rows and a parser range without hex values."""
    errors: list[str] = []
    documented: set[str] = set()
    frontend = repository / "docs/architecture/frontend"
    missing = [path for path in (frontend / "tokenizer.md", frontend / "parser.md") if not path.is_file()]
    if missing:
        return [f"{path}: missing frontend diagnostic registry" for path in missing]
    for lineno, line, fenced in iter_markdown_lines(frontend / "tokenizer.md"):
        match = re.match(r"^\s*\|\s*`(INK-T\d{4})`\s*\|", line)
        if match and not fenced:
            code = match.group(1)
            if code in documented:
                errors.append(f"tokenizer.md:{lineno}: duplicate diagnostic code '{code}'")
            documented.add(code)

    for lineno, line, fenced in iter_markdown_lines(frontend / "parser.md"):
        if fenced:
            continue
        for start, end in re.findall(r"`INK-P(\d{4})`\s*[–—-]\s*`INK-P(\d{4})`", line):
            if int(start) > int(end):
                errors.append(f"parser.md:{lineno}: inverted diagnostic range INK-P{start} to INK-P{end}")
            documented.update(f"INK-P{number:04d}" for number in range(int(start), int(end) + 1))

    # Core and Preprocessor have no separate active-code tables. Their .def entries
    # still require runtime assertions. The old adjacency diagnostic is retired.
    defined = {entry.code for entry in entries if entry.domain in {"Tokenizer", "Parser"}}
    for code in sorted(documented - defined):
        errors.append(f"DIAG_MISSING_IN_DEF: frontend diagnostic '{code}' is missing from diagnostic_*.def")
    for code in sorted(defined - documented):
        errors.append(f"DIAG_EXTRA_IN_DEF: '{code}' is missing from the frontend architecture documents")
    if any(entry.code == "INK-PP0005" for entry in entries):
        errors.append("RETIRED_DIAGNOSTIC: INK-PP0005")
    return errors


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
    return sorted([p for p in (repository / "src/testcase").rglob("*_test.cpp") if not any(part.startswith("cmake-build-") or part == "build" for part in p.parts)], key=lambda p: p.as_posix())


@dataclass(frozen=True)
class BuildInfo:
    is_windows: bool
    enable_assertions: bool
    has_llvm_x86: bool
    has_llvm_aarch64: bool
    has_clang_import: bool
    has_lld: bool
    can_run_host: bool


def read_build_info_json(build_dir: Path) -> dict[str, object] | None:
    info_path = build_dir / "ink_test_build_info.json"
    if not info_path.is_file():
        return None
    data = json.loads(info_path.read_text(encoding="utf-8-sig"))
    if not isinstance(data, dict):
        raise ValueError(f"invalid build info JSON in {info_path}")
    return data


def _read_cmake_cache_text(build_dir: Path) -> str | None:
    cache_file = build_dir / "CMakeCache.txt"
    if not cache_file.is_file():
        return None
    return cache_file.read_text(encoding="utf-8-sig", errors="replace")


def _read_cmake_cache_bool(cache_text: str | None, var_name: str, default: bool = False) -> bool:
    if cache_text is None:
        return default
    match = re.search(rf"^{re.escape(var_name)}:[^=]*=(.*)$", cache_text, re.M)
    if match:
        return match.group(1).strip().upper() in {"ON", "TRUE", "1"}
    return default


def _read_llvm_targets(build_dir: Path, info: dict[str, object] | None, cache_text: str | None) -> set[str] | None:
    if info is not None and isinstance(info.get("llvm_targets"), list):
        return {str(item) for item in info["llvm_targets"]}
    llvm_config = build_dir / "third_party/llvm/lib/cmake/llvm/LLVMConfig.cmake"
    if llvm_config.is_file():
        llvm_text = llvm_config.read_text(encoding="utf-8-sig", errors="replace")
        targets_match = re.search(r"^\s*set\(\s*LLVM_TARGETS_TO_BUILD\s+([^)]+)\)", llvm_text, re.M)
        if targets_match:
            targets = {item.strip().strip('"') for item in re.split(r"[\s;]+", targets_match.group(1)) if item.strip()}
            if targets:
                return targets
    if cache_text is not None:
        targets_match = re.search(r"^LLVM_TARGETS_TO_BUILD:[^=]*=(.*)$", cache_text, re.M)
        if targets_match:
            targets = {item.strip() for item in targets_match.group(1).split(";") if item.strip()}
            if "Native" in targets:
                native_match = re.search(r"^LLVM_NATIVE_ARCH:[^=]*=(.*)$", cache_text, re.M)
                if native_match and native_match.group(1).strip():
                    targets.add(native_match.group(1).strip())
                else:
                    machine = platform.machine().lower()
                    if machine in {"x86_64", "amd64", "i386", "i686", "x86"}:
                        targets.add("X86")
                    elif machine in {"aarch64", "arm64"}:
                        targets.add("AArch64")
            if targets:
                return targets
    return None


def _read_host_execution_flag_from(build_dir: Path, info: dict[str, object] | None, cache_text: str | None) -> bool:
    if info is not None and isinstance(info.get("can_run_host"), bool):
        return bool(info["can_run_host"])
    # Mirrors INK_TEST_CAN_RUN_HOST on ink_codegen_tests. Missing build
    # information cannot establish that the target can execute on this host.
    cache = build_dir / "CMakeCache.txt"
    text = cache_text if cache_text is not None else cache.read_text(encoding="utf-8-sig")
    parts = dict(re.findall(r"^CMAKE_CACHE_(MAJOR|MINOR|PATCH)_VERSION:[^=]*=(\d+)", text, re.M))
    if len(parts) != 3:
        raise ValueError(f"missing CMake version in {cache}")
    version = ".".join(parts[part] for part in ("MAJOR", "MINOR", "PATCH"))
    system = build_dir / "CMakeFiles" / version / "CMakeSystem.cmake"
    config = system.read_text(encoding="utf-8-sig")
    flags = re.findall(r'^\s*set\(\s*CMAKE_CROSSCOMPILING\s+([^)]*)\)', config, re.M | re.I)
    value = flags[0].strip().upper() if len(flags) == 1 else ""
    if value.startswith('"') and value.endswith('"'):
        value = value[1:-1]
    if value not in {"TRUE", "ON", "1", "FALSE", "OFF", "0"}:
        raise ValueError(f"missing or invalid CMAKE_CROSSCOMPILING in {system}")
    return value in {"FALSE", "OFF", "0"}


def read_build_info(build_dir: Path) -> BuildInfo:
    info = read_build_info_json(build_dir)
    cache_text = None if (info is not None and all(k in info for k in ("is_windows", "enable_assertions", "llvm_targets", "enable_clang_import", "enable_lld", "can_run_host"))) else _read_cmake_cache_text(build_dir)

    if info is not None and isinstance(info.get("is_windows"), bool) and isinstance(info.get("enable_assertions"), bool):
        is_windows = bool(info["is_windows"])
        enable_assertions = bool(info["enable_assertions"])
    else:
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

    targets = _read_llvm_targets(build_dir, info, cache_text)
    has_llvm_x86 = True if targets is None else ("X86" in targets or "all" in targets)
    has_llvm_aarch64 = False if targets is None else ("AArch64" in targets or "all" in targets)
    has_clang_import = bool(info["enable_clang_import"]) if (info is not None and isinstance(info.get("enable_clang_import"), bool)) else _read_cmake_cache_bool(cache_text, "INK_ENABLE_CLANG_IMPORT")
    has_lld = bool(info["enable_lld"]) if (info is not None and isinstance(info.get("enable_lld"), bool)) else _read_cmake_cache_bool(cache_text, "INK_ENABLE_LLD")
    can_run_host = _read_host_execution_flag_from(build_dir, info, cache_text)
    return BuildInfo(is_windows=is_windows, enable_assertions=enable_assertions, has_llvm_x86=has_llvm_x86, has_llvm_aarch64=has_llvm_aarch64, has_clang_import=has_clang_import, has_lld=has_lld, can_run_host=can_run_host)


def read_build_target_flags(build_dir: Path) -> tuple[bool, bool, bool]:
    info = read_build_info_json(build_dir)
    if info is not None and all(key in info for key in ("is_windows", "enable_assertions", "llvm_targets")):
        targets = info["llvm_targets"]
        if isinstance(info["is_windows"], bool) and isinstance(info["enable_assertions"], bool) and isinstance(targets, list):
            target_set = {str(item) for item in targets}
            return info["is_windows"], info["enable_assertions"], ("X86" in target_set or "all" in target_set)
    cache_text = _read_cmake_cache_text(build_dir)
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
    targets = _read_llvm_targets(build_dir, info, cache_text)
    has_llvm_x86 = True if targets is None else ("X86" in targets or "all" in targets)
    return is_windows, enable_assertions, has_llvm_x86


@dataclass
class PreprocFrame:
    # Current branch state: True (active), False (inactive), None (unknown macro -> treated conservatively as active).
    active: bool | None
    # True once any branch in this #if/#elif chain was known True.
    branch_taken: bool


def read_host_execution_flag(build_dir: Path) -> bool:
    info = read_build_info_json(build_dir)
    return _read_host_execution_flag_from(build_dir, info, None)


def read_clang_import_flag(build_dir: Path) -> bool:
    info = read_build_info_json(build_dir)
    if info is not None and isinstance(info.get("enable_clang_import"), bool):
        return bool(info["enable_clang_import"])
    return _read_cmake_cache_bool(_read_cmake_cache_text(build_dir), "INK_ENABLE_CLANG_IMPORT")


def read_lld_flag(build_dir: Path) -> bool:
    info = read_build_info_json(build_dir)
    if info is not None and isinstance(info.get("enable_lld"), bool):
        return bool(info["enable_lld"])
    return _read_cmake_cache_bool(_read_cmake_cache_text(build_dir), "INK_ENABLE_LLD")


def read_llvm_aarch64_flag(build_dir: Path) -> bool:
    info = read_build_info_json(build_dir)
    targets = _read_llvm_targets(build_dir, info, _read_cmake_cache_text(build_dir) if info is None else None)
    return False if targets is None else ("AArch64" in targets or "all" in targets)


_PREPROC_TOKEN_RE = re.compile(r"\s*(?:(&&|\|\||==|!=|[!()])|([A-Za-z_][A-Za-z0-9_]*)|([0-9]+))")


def _build_preproc_env(
    is_windows: bool,
    enable_assertions: bool,
    has_llvm_x86: bool,
    can_run_host: bool,
    has_clang_import: bool,
    has_lld: bool,
    has_llvm_aarch64: bool,
) -> dict[str, bool]:
    return {
        "_WIN32": is_windows,
        "INK_ENABLE_ASSERTIONS": enable_assertions,
        "INK_LLVM_HAS_X86": has_llvm_x86,
        "INK_LLVM_HAS_AARCH64": has_llvm_aarch64,
        "INK_TEST_CAN_RUN_HOST": can_run_host,
        "INK_TEST_CLANG_IMPORT_ENABLED": has_clang_import,
        "INK_TEST_LLD_ENABLED": has_lld,
    }


def evaluate_preproc_condition(
    expr: str,
    is_windows: bool,
    enable_assertions: bool,
    has_llvm_x86: bool = True,
    can_run_host: bool = True,
    has_clang_import: bool = True,
    has_lld: bool = False,
    has_llvm_aarch64: bool = False,
) -> bool | None:
    env = _build_preproc_env(is_windows, enable_assertions, has_llvm_x86, can_run_host, has_clang_import, has_lld, has_llvm_aarch64)
    tokens: list[str] = []
    pos = 0
    length = len(expr)
    while pos < length:
        if expr[pos].isspace():
            pos += 1
            continue
        match = _PREPROC_TOKEN_RE.match(expr, pos)
        if match is None:
            return None
        tokens.append(match.group(1) or match.group(2) or match.group(3))
        pos = match.end()
    if not tokens:
        return None
    cursor = 0

    def peek() -> str | None:
        return tokens[cursor] if cursor < len(tokens) else None

    def take() -> str:
        nonlocal cursor
        tok = tokens[cursor]
        cursor += 1
        return tok

    def parse_or() -> bool | None:
        left = parse_and()
        while peek() == "||":
            take()
            right = parse_and()
            if left is True or right is True:
                left = True
            elif left is False and right is False:
                left = False
            else:
                left = None
        return left

    def parse_and() -> bool | None:
        left = parse_eq()
        while peek() == "&&":
            take()
            right = parse_eq()
            if left is False or right is False:
                left = False
            elif left is True and right is True:
                left = True
            else:
                left = None
        return left

    def parse_eq() -> bool | None:
        left = parse_unary()
        while peek() in {"==", "!="}:
            op = take()
            right = parse_unary()
            if left is None or right is None:
                left = None
            elif op == "==":
                left = left == right
            else:
                left = left != right
        return left

    def parse_unary() -> bool | None:
        tok = peek()
        if tok == "!":
            take()
            inner = parse_unary()
            return None if inner is None else (not inner)
        if tok == "(":
            take()
            inner = parse_or()
            if peek() != ")":
                return None
            take()
            return inner
        if tok == "defined":
            take()
            if peek() == "(":
                take()
                name = peek()
                if name is None or not (name[0].isalpha() or name[0] == "_"):
                    return None
                take()
                if peek() != ")":
                    return None
                take()
                return env.get(name)
            name = peek()
            if name is None or not (name[0].isalpha() or name[0] == "_"):
                return None
            take()
            return env.get(name)
        if tok is None:
            return None
        take()
        if tok in {"1", "true"}:
            return True
        if tok in {"0", "false"}:
            return False
        if tok.isdigit():
            return int(tok) != 0
        return env.get(tok)

    result = parse_or()
    if cursor != len(tokens):
        return None
    return result


def collect_declared_tests_from_text(source_text: str, rel_label: str, is_windows: bool, enable_assertions: bool, has_llvm_x86: bool = True, can_run_host: bool = True, *, rule_markers: dict[str, str] | None = None, has_clang_import: bool = True, has_lld: bool = False, has_llvm_aarch64: bool = False) -> tuple[set[str], set[str], list[str]]:
    declared: set[str] = set()
    conditionally_excluded: set[str] = set()
    errors: list[str] = []
    raw_lines = source_text.splitlines()
    stripped_lines = strip_cpp_comments_and_strings(source_text).splitlines()
    test_macro_re = re.compile(r"^\s*TEST(?:_F)?\(\s*([A-Za-z0-9_]+)\s*,\s*([A-Za-z0-9_]+)\s*\)")
    env = _build_preproc_env(is_windows, enable_assertions, has_llvm_x86, can_run_host, has_clang_import, has_lld, has_llvm_aarch64)

    frames: list[PreprocFrame] = []
    for idx, line in enumerate(stripped_lines):
        stripped = line.strip()
        if stripped.startswith("#"):
            directive_match = re.match(r"^#\s*([A-Za-z_]+)(?:\s+(.*))?$", stripped)
            if directive_match:
                directive = directive_match.group(1)
                arg = (directive_match.group(2) or "").strip()
                if directive == "ifdef":
                    val: bool | None = env.get(arg)
                    frames.append(PreprocFrame(active=val, branch_taken=(val is True)))
                    continue
                if directive == "ifndef":
                    known = env.get(arg)
                    val = None if known is None else (not known)
                    frames.append(PreprocFrame(active=val, branch_taken=(val is True)))
                    continue
                if directive == "if":
                    val = evaluate_preproc_condition(arg, is_windows, enable_assertions, has_llvm_x86, can_run_host, has_clang_import, has_lld, has_llvm_aarch64)
                    frames.append(PreprocFrame(active=val, branch_taken=(val is True)))
                    continue
                if directive == "elif":
                    if frames:
                        top = frames[-1]
                        if top.branch_taken:
                            top.active = False
                        else:
                            val = evaluate_preproc_condition(arg, is_windows, enable_assertions, has_llvm_x86, can_run_host, has_clang_import, has_lld, has_llvm_aarch64)
                            top.active = val
                            if val is True:
                                top.branch_taken = True
                    continue
                if directive == "else":
                    if frames:
                        top = frames[-1]
                        if top.branch_taken:
                            top.active = False
                        elif top.active is False:
                            top.active = True
                            top.branch_taken = True
                        else:
                            # Unknown #if/#ifdef: leave #else unknown rather than flipping True -> False.
                            top.active = None
                    continue
                if directive == "endif":
                    if frames:
                        frames.pop()
                    continue

        match = test_macro_re.match(line)
        if not match:
            continue
        suite_name = match.group(1)
        case_name = match.group(2)
        full_name = f"{suite_name}.{case_name}"
        is_excluded = any(frame.active is False for frame in frames)

        # Verify AGENTS.md rule: every TEST/TEST_F must have a preceding comment.
        prev_idx = idx - 1
        while prev_idx >= 0 and not raw_lines[prev_idx].strip():
            prev_idx -= 1
        if prev_idx < 0 or not raw_lines[prev_idx].lstrip().startswith(("//", "/*", "*")):
            errors.append(f"{rel_label}:{idx + 1}: missing descriptive comment above '{full_name}'")
        elif rule_markers is not None:
            # Only an explicit leading rule labels a test. Prose mentioning a
            # rule, a code sample in a raw string and unrelated comments do not.
            while prev_idx > 0 and raw_lines[prev_idx - 1].lstrip().startswith("//"):
                prev_idx -= 1
            marker = re.match(r"^\s*//\s*`?([a-z][a-z0-9]*(?:-[a-z0-9]+)+)`?(?=[\s:.,;/]|$)", raw_lines[prev_idx])
            if marker:
                rule_markers[full_name] = marker[1]

        if is_excluded:
            conditionally_excluded.add(full_name)
            continue
        if full_name in declared:
            errors.append(f"{rel_label}:{idx + 1}: duplicate declared GoogleTest case '{full_name}'")
        declared.add(full_name)

    return declared, conditionally_excluded, errors


def collect_declared_tests(repository: Path, test_files: list[Path], is_windows: bool, enable_assertions: bool, has_llvm_x86: bool = True, can_run_host: bool = True, *, rule_markers: dict[str, str] | None = None, has_clang_import: bool = True, has_lld: bool = False, has_llvm_aarch64: bool = False) -> tuple[set[str], set[str], list[str]]:
    declared = set(REQUIRED_STAGE0_CHECKS)
    conditionally_excluded: set[str] = set()
    comment_errors: list[str] = []

    for path in test_files:
        text = path.read_text(encoding="utf-8-sig")
        rel = path.relative_to(repository).as_posix()
        file_declared, file_excluded, file_errors = collect_declared_tests_from_text(text, rel, is_windows, enable_assertions, has_llvm_x86, can_run_host, rule_markers=rule_markers, has_clang_import=has_clang_import, has_lld=has_lld, has_llvm_aarch64=has_llvm_aarch64)
        comment_errors.extend(file_errors)
        conditionally_excluded.update(file_excluded)
        for name in file_declared:
            if name in declared:
                comment_errors.append(f"{rel}: duplicate declared GoogleTest case '{name}'")
            declared.add(name)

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
    layers: dict[str, set[str]] = field(default_factory=dict)


def parse_ctest_junit(junit_path: Path) -> TestRun:
    run = TestRun(set(), set(), set(), {})
    for case in ET.parse(junit_path).iter("testcase"):
        name = case.get("name", "").strip()
        if not name or name in run.passed or name in run.failed or name in run.skipped:
            raise ValueError(f"empty or duplicate JUnit test name {name!r}")
        status = case.get("status", "run").strip().lower()
        output = case.findtext("system-out") or ""
        gtest_skipped = any(line.lstrip().startswith("[  SKIPPED ]") for line in output.splitlines())
        if case.find("skipped") is not None or status in {"notrun", "skipped", "disabled"} or gtest_skipped:
            run.skipped.add(name)
        elif case.find("failure") is not None or case.find("error") is not None or status not in {"run", "passed", "completed"}:
            run.failed.add(name)
        else:
            run.passed.add(name)
            if "[This part of the test output was removed" in output:
                raise ValueError(f"truncated CTest output for {name!r}, cannot verify assertions")
            for line in output.splitlines():
                match = re.fullmatch(r"INK_CHECKED_DIAGNOSTIC (INK-[A-Z]+\d{4})", line)
                if match:
                    run.checks.setdefault(match[1], set()).add(name)
                    run.layers.setdefault(name, set()).add("diagnostic")
                if layer := re.fullmatch(r"INK_CHECKED_LAYER (source|hir|classifier|ir|object|native)", line):
                    run.layers.setdefault(name, set()).add(layer[1])
    return run


def check_inventory(declared: set[str], registered: set[str], run: TestRun, required: set[str], all_defined: set[str] | None = None) -> list[str]:
    observed = run.passed | run.failed | run.skipped
    verified = {code for code, tests in run.checks.items() if tests & run.passed & registered & declared}
    known = required if all_defined is None else (all_defined | required)
    differences = {
        "MISSING_REGISTRATION": declared - registered,
        "UNEXPECTED_REGISTRATION": registered - declared,
        "UNEXECUTED_TEST": registered - observed,
        "UNEXPECTED_EXECUTION": observed - registered,
        "SKIPPED_TEST": run.skipped,
        "FAILED_TEST": run.failed,
        "UNCOVERED_STAGE0_DIAGNOSTIC": required - verified,
        "UNREGISTERED_DIAGNOSTIC": verified - known,
    }
    return [f"{category}: {item}" for category, items in differences.items() for item in sorted(items)]


def parse_coverage_manifest(text: str) -> dict:
    """Keep a duplicate test or field from silently replacing an earlier assertion."""
    def unique_fields(pairs: list[tuple[str, object]]) -> dict:
        result = {}
        for key, value in pairs:
            if key in result:
                raise ValueError(f"duplicate coverage manifest key {key!r}")
            result[key] = value
        return result

    data = json.loads(text, object_pairs_hook=unique_fields)
    if not isinstance(data, dict):
        raise ValueError("expected a coverage manifest keyed by test name")
    return data


def check_stage_assertions(
    stage: int, checks: dict[str, list[str]], declared: set[str], registered: set[str], run: TestRun, defined: set[str]
) -> list[str]:
    errors = []
    eligible = declared & registered & run.passed
    for owner, codes in checks.items():
        if owner not in eligible:
            errors.append(f"STAGE{stage}_OWNER_NOT_PASSED: {owner}")
        for code in codes:
            if code not in defined or not LATER_STAGE_CODE.fullmatch(code):
                errors.append(f"INVALID_STAGE{stage}_DIAGNOSTIC: {owner} {code}")
            elif owner not in run.checks.get(code, set()):
                errors.append(f"UNCOVERED_STAGE{stage}_DIAGNOSTIC: {code} in {owner}")
    return errors


def check_stage1_assertions(
    checks: dict[str, list[str]], declared: set[str], registered: set[str], run: TestRun, defined: set[str]
) -> list[str]:
    return check_stage_assertions(1, checks, declared, registered, run, defined)


def semantic_rules(repository: Path) -> set[str]:
    rules: set[str] = set()
    for document in (repository / "docs/semantic").glob("*.md"):
        rules.update(collect_rule_headings(document))
    return rules


def all_documented_rules(repository: Path) -> set[str]:
    rules = semantic_rules(repository)
    for rel_dir in ("docs/std", "docs/architecture"):
        base = repository / rel_dir
        if not base.is_dir():
            continue
        for document in base.rglob("*.md"):
            rules.update(collect_rule_headings(document))
    return rules


def check_unowned_rule_markers(rule_markers: dict[str, str], all_owners: set[str], all_rules: set[str]) -> list[str]:
    errors: list[str] = []
    for owner, marker in sorted(rule_markers.items()):
        if owner not in all_owners and (marker in all_rules or marker.startswith("arch-")):
            errors.append(f"MISSING_STAGE_OWNER: {owner} ({marker})")
    return errors


def expected_layer(entry: dict, can_run_host: bool) -> str | None:
    if entry["layer"] == "native" and not can_run_host:
        return entry.get("without_host")
    return entry["layer"]


def stage_evidence(entry: dict, passed: bool, can_run_host: bool, observed: set[str]) -> str | None:
    """A passing component test is direct evidence. Higher layers require a runtime observation."""
    expected = expected_layer(entry, can_run_host)
    if passed and (expected == "component" or expected in observed):
        return expected
    return None


def check_stage_manifest_assertions(
    stage: int, manifest: dict[str, dict], declared: set[str], excluded: set[str],
    registered: set[str], run: TestRun, defined: set[str], rules: set[str], *, can_run_host: bool = True,
    rule_markers: dict[str, str] | None = None, other_owners: set[str] | None = None,
    check_missing_owners: bool = True,
) -> list[str]:
    allowed_tasks = {f"{stage}.{task}" for task in range(1, STAGE_TASK_COUNTS[stage] + 1)}
    checks = {}
    errors = []
    if check_missing_owners:
        for owner, marker in sorted((rule_markers or {}).items()):
            if owner not in manifest and owner not in (other_owners or ()) and (marker in rules or marker.startswith("arch-")):
                errors.append(f"MISSING_STAGE{stage}_OWNER: {owner} ({marker})")
    for owner, entry in manifest.items():
        if not isinstance(entry, dict):
            errors.append(f"INVALID_STAGE{stage}_ENTRY: {owner}")
            continue
        if not isinstance(entry.get("rule"), str) or entry["rule"] not in rules:
            errors.append(f"INVALID_STAGE{stage}_RULE: {owner} {entry.get('rule')}")
        marker = (rule_markers or {}).get(owner)
        if stage >= 3 and marker is not None and marker != entry.get("rule"):
            errors.append(f"STAGE{stage}_RULE_MISMATCH: {owner} {marker} != {entry.get('rule')}")
        if entry.get("task") not in allowed_tasks:
            errors.append(f"INVALID_STAGE{stage}_TASK: {owner}")
        if entry.get("layer") not in ("component", "source", "diagnostic", "hir", "classifier", "ir", "object", "native"):
            errors.append(f"INVALID_STAGE{stage}_LAYER: {owner}")
            continue
        if "without_host" in entry and (entry["layer"] != "native" or entry["without_host"] not in ("ir", "object")):
            errors.append(f"INVALID_STAGE{stage}_WITHOUT_HOST: {owner}")
        codes = entry.get("diagnostics", [])
        if not isinstance(codes, list) or not all(isinstance(code, str) for code in codes) or (entry.get("layer") == "diagnostic" and not codes):
            errors.append(f"INVALID_STAGE{stage}_CHECKS: {owner}")
            continue
        # A conditional native test is reported as unverified. It cannot be
        # the sole evidence for a diagnostic or excuse a missing registration.
        if owner in excluded and owner not in declared and (not codes or stage >= 6):
            continue
        if stage >= 3 and owner in run.passed and expected_layer(entry, can_run_host) is not None:
            if stage_evidence(entry, True, can_run_host, run.layers.get(owner, set())) is None:
                errors.append(f"MISSING_STAGE{stage}_LAYER_EVIDENCE: {owner} {expected_layer(entry, can_run_host)}")
        if codes and owner in run.passed and expected_layer(entry, can_run_host) is None:
            errors.append(f"UNVERIFIED_STAGE{stage}_DIAGNOSTIC_OWNER: {owner}")
        checks[owner] = codes
    errors.extend(check_stage_assertions(stage, checks, declared, registered, run, defined))
    return errors


def report_stage_manifest(stage: int, manifest: dict[str, dict], run: TestRun, can_run_host: bool, diagnostic_count: int) -> None:
    verified = 0
    lower_layer = 0
    for owner, entry in manifest.items():
        actual = stage_evidence(entry, owner in run.passed, can_run_host, run.layers.get(owner, set()))
        expected = entry["layer"]
        if owner not in run.passed:
            state = f"{expected} unverified (excluded by configuration)"
        elif actual == expected:
            verified += 1
            state = "passed"
        elif actual is None:
            state = f"{expected} unverified (no runtime evidence)"
        else:
            lower_layer += 1
            state = "passed (native unverified, no native execution)"
        print(f"  {entry['task']} {entry['rule']} [{actual or 'unverified'}] {owner} {state} {' '.join(entry.get('diagnostics', []))}".rstrip())
    print(f"OK: {diagnostic_count} Stage {stage} diagnostics, {len(manifest.keys() & run.passed)} CTest passes, "
          f"{verified} expected layers verified, {len(manifest) - verified} unverified "
          f"({lower_layer} lower-layer passes, {len(manifest.keys() - run.passed)} excluded)")


def stage1_emission_sites(repository: Path, entries: list[DiagnosticEntry]) -> set[str]:
    # Follow both direct template emissions and indirect DiagnosticKind value references
    # (runtime calls, tables, returns, assignments), excluding pure switch/comparison classifiers
    # and the lint policy table.
    kind_pattern = re.compile(r"\b(?:(?:ink::)?core::)?DiagnosticKind::(\w+)")
    names = set()
    for root in ("src/include/ink", "src/lib", "src/tools"):
        for path in (repository / root).rglob("*"):
            if path.suffix.lower() not in {".h", ".hpp", ".hxx", ".hh", ".inc", ".def", ".inl", ".ipp", ".cc", ".cpp", ".cxx"}:
                continue
            if path.name in {"diagnostic_policy.def", "lint_registry.cpp"}:
                continue
            stripped = strip_cpp_comments_and_strings(path.read_text(encoding="utf-8-sig"))
            for match in kind_pattern.finditer(stripped):
                prefix = stripped[: match.start()].rstrip()
                if prefix.endswith(("==", "!=")) or re.search(r"\bcase$", prefix):
                    continue
                names.add(match.group(1))
    return {entry.code for entry in entries if entry.name in names and LATER_STAGE_CODE.fullmatch(entry.code)}


def check_stage1_gaps(emitted: set[str], checked: set[str]) -> list[str]:
    return [f"UNOWNED_STAGE1_DIAGNOSTIC: {code}" for code in sorted(emitted - checked)]


def check_registered_emissions(entries: list[DiagnosticEntry], emitted: set[str]) -> list[str]:
    """Stage 0 has its own registry audit. All later user diagnostics need a production emission site."""
    return sorted(
        f"MISSING_DIAGNOSTIC_EMISSION: {entry.code} {entry.name}"
        for entry in entries
        if entry.diag_class == "User" and entry.domain not in STAGE0_DOMAINS and entry.code not in emitted
    )


def parse_arguments() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, default=Path(__file__).resolve().parent.parent)
    parser.add_argument("--build-dir", type=Path, default=Path("build"))
    parser.add_argument("--config", default="")
    parser.add_argument("--ctest", default="ctest")
    parser.add_argument("--ctest-list-file", type=Path, help="Captured ctest --show-only=json-v1 inventory.")
    parser.add_argument("--junit-file", type=Path, help="Verify a captured CTest JUnit run with diagnostic assertions instead of executing tests.")
    return parser.parse_args()


def collect_run(arguments: argparse.Namespace, build_dir: Path) -> tuple[set[str], TestRun]:
    command = [arguments.ctest, "--test-dir", str(build_dir)]
    if arguments.config:
        command.extend(["-C", arguments.config])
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
            config_suffix = re.sub(r"[^A-Za-z0-9_.-]", "_", arguments.config) if arguments.config else "default"
            junit = report.replace(build_dir / f"stage0-{config_suffix}.xml")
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
    errors.extend(check_frontend_diagnostic_registries(repository, def_entries))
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
    all_defined = set(def_by_code)
    try:
        build_info = read_build_info(build_dir)
        can_run_host = build_info.can_run_host
        rule_markers = {}
        declared, excluded, comment_errors = collect_declared_tests(repository, test_files, build_info.is_windows, build_info.enable_assertions, build_info.has_llvm_x86, can_run_host, rule_markers=rule_markers, has_clang_import=build_info.has_clang_import, has_lld=build_info.has_lld, has_llvm_aarch64=build_info.has_llvm_aarch64)
        errors.extend(comment_errors)
        manifests = {
            stage: parse_coverage_manifest((repository / f"cmake/stage{stage}_diagnostic_checks.json").read_text(encoding="utf-8"))
            for stage in (1, *STAGE_TASK_COUNTS)
        }
        registered, run = collect_run(arguments, build_dir)
    except (OSError, ValueError, KeyError, ET.ParseError, subprocess.CalledProcessError) as error:
        print(f"ERROR: could not verify CTest run: {error}", file=sys.stderr)
        return 1
    errors.extend(check_inventory(declared, registered, run, required, all_defined))
    stage1 = manifests[1]
    errors.extend(check_stage1_assertions(stage1, declared, registered, run, all_defined))
    checked = {1: {code for codes in stage1.values() for code in codes}}
    rules = semantic_rules(repository)
    all_rules = all_documented_rules(repository)
    owners = set().union(*(manifest.keys() for manifest in manifests.values()))
    errors.extend(check_unowned_rule_markers(rule_markers, owners, all_rules))
    for stage in STAGE_TASK_COUNTS:
        manifest = manifests[stage]
        stage_rules = rules if stage < 6 else all_rules
        errors.extend(check_stage_manifest_assertions(stage, manifest, declared, excluded, registered, run, all_defined, stage_rules, can_run_host=can_run_host, rule_markers=rule_markers, other_owners=owners - manifest.keys(), check_missing_owners=False))
        checked[stage] = {
            code
            for entry in manifest.values()
            if isinstance(entry, dict) and isinstance(entry.get("diagnostics"), list)
            for code in entry["diagnostics"]
            if isinstance(code, str)
        }

    emitted = stage1_emission_sites(repository, def_entries)
    errors.extend(check_registered_emissions(def_entries, emitted))
    errors.extend(check_stage1_gaps(emitted, set().union(*checked.values())))
    if errors:
        for error in errors:
            print(f"ERROR: {error}", file=sys.stderr)
        return 1

    print(f"OK: {len(def_entries)} registered diagnostics, {len(arch_codes)} architecture codes with hex values matched, tokenizer and parser registrations matched, retired domain 0x04 empty")
    print(f"OK: {len(declared)} declared, {len(registered)} registered, {len(run.passed)} passed, {len(excluded)} conditionally excluded")
    for entry in def_entries:
        if entry.code in required:
            layer = "source"
            if entry.diag_class == "InternalCompilerError":
                layer = "invariant/death"
            print(f"  {entry.code} [{layer}] {', '.join(sorted(run.checks[entry.code]))}")
    print(f"OK: {len(required)} Stage 0 diagnostics checked by passing tests")
    for owner, codes in stage1.items():
        print(f"  {owner} [{' '.join(codes)}]")
    print(f"OK: {len(checked[1])} Stage 1 diagnostics checked by {len(stage1)} passing tests")
    for stage in STAGE_TASK_COUNTS:
        report_stage_manifest(stage, manifests[stage], run, can_run_host, len(checked[stage]))
    print(f"OK: all {len(emitted)} literal Stage 1 through Stage 8 emission codes have verified owners")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
