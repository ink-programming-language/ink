#!/usr/bin/env python3
"""Verify source-level include and namespace boundaries for Core, Target, and Frontend.

Requires Python 3.10 or newer.
"""

from __future__ import annotations

import argparse
from pathlib import Path
import re
import sys

from check_stage0_coverage import strip_cpp_comments_and_strings


BASE_FORBIDDEN_MODULES = (
    "ir",
    "vm",
    "runtime",
    "backend",
    "semantic",
    "hir",
    "sema",
    "inkmeta",
    "codegen",
    "toolchain",
    "tooling",
    "driver",
    "workspace",
    "inspect",
    "quality",
    "ide",
    "ecosystem",
)

SOURCE_EXTENSIONS = frozenset({".h", ".hpp", ".hxx", ".c", ".cpp", ".cxx", ".inc", ".def"})
ALLOWED_CLANG_PRIVATE_INCLUDE_FILE = "src/lib/frontend/tokenizer/unicode.cpp"


def forbidden_modules_for(module: str) -> tuple[str, ...]:
    if module == "core":
        return (*BASE_FORBIDDEN_MODULES, "frontend", "target")
    if module == "target":
        return (*BASE_FORBIDDEN_MODULES, "frontend", "core")
    return BASE_FORBIDDEN_MODULES


def strip_comments_keep_include_strings(source: str) -> str:
    """Strip C++ comments while preserving #include <...> / \"...\" lines intact, and strip non-include literals."""
    lines = source.splitlines(keepends=True)
    masked = strip_cpp_comments_and_strings(source).splitlines(keepends=True)
    result: list[str] = []
    for raw_line, masked_line in zip(lines, masked):
        if re.match(r"^\s*#\s*include\b", masked_line):
            # Remove trailing comments on the #include line while keeping the header path.
            cleaned = re.sub(r"//.*", "", raw_line)
            cleaned = re.sub(r"/\*.*?\*/", "", cleaned)
            result.append(cleaned)
        else:
            result.append(masked_line)
    return "".join(result)


def check_source_boundaries(source_dir: Path) -> list[str]:
    violations: list[str] = []
    clang_private_re = re.compile(r'^\s*#\s*include\s*["<](?:clang/lib/|UnicodeCharSets\.h)', re.M)

    for module, header_only in (("frontend", False), ("core", False), ("target", True)):
        include_dir = source_dir / "src/include/ink" / module
        lib_dir = source_dir / "src/lib" / module
        if not include_dir.is_dir():
            violations.append(f"Missing module include directory: {include_dir}")
            continue
        search_dirs = [include_dir]
        if lib_dir.is_dir():
            search_dirs.append(lib_dir)
        elif not header_only:
            violations.append(f"Missing module implementation directory: {lib_dir}")
            continue

        module_files = sorted(
            path
            for directory in search_dirs
            for path in directory.rglob("*")
            if path.is_file() and path.suffix.lower() in SOURCE_EXTENSIONS
        )
        if not module_files:
            violations.append(f"No source or header files found for boundary-checked module: {module}")
            continue

        forbidden = forbidden_modules_for(module)
        alt = "|".join(re.escape(item) for item in forbidden)
        forbidden_include = re.compile(rf'^\s*#\s*include\s*["<]ink/(?:IR|VM|{alt})(?:/|[">])', re.M)
        forbidden_qualified = re.compile(rf"(?:^|[^A-Za-z0-9_])(?:{alt})\s*::|(?:^|[^A-Za-z0-9_])ink\s*::\s*(?:{alt})(?:[^A-Za-z0-9_]|$)")
        forbidden_namespace = re.compile(rf"\b(?:namespace|using\s+namespace)\s+(?:{alt})(?:[^A-Za-z0-9_]|$)")

        for source_file in module_files:
            rel = source_file.relative_to(source_dir).as_posix()
            text = source_file.read_text(encoding="utf-8-sig")
            cleaned = strip_comments_keep_include_strings(text)
            if forbidden_include.search(cleaned) or forbidden_qualified.search(cleaned) or forbidden_namespace.search(cleaned):
                violations.append(f"{rel}: forbidden cross-layer dependency in '{module}'")
            if rel != ALLOWED_CLANG_PRIVATE_INCLUDE_FILE and clang_private_re.search(cleaned):
                violations.append(f"{rel}: private clang/lib header include is only permitted in '{ALLOWED_CLANG_PRIVATE_INCLUDE_FILE}'")

    return violations


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-dir", type=Path, default=Path(__file__).resolve().parent.parent)
    arguments = parser.parse_args()
    violations = check_source_boundaries(arguments.source_dir.resolve())
    if violations:
        print("Frontend/Core/Target dependency boundary violated:", file=sys.stderr)
        for violation in violations:
            print(f"  {violation}", file=sys.stderr)
        return 1
    print("Frontend/Core/Target source dependency boundary passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
