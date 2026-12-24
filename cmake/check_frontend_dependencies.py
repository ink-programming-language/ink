#!/usr/bin/env python3
"""Verify source-level include and namespace boundaries for Core, Target, and Frontend.

Requires Python 3.10 or newer.
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import posixpath
import re
import sys

from check_stage0_coverage import strip_cpp_comments_and_strings


BOUNDARIES_CONFIG_PATH = Path(__file__).resolve().parent / "frontend_boundaries.json"
SOURCE_EXTENSIONS = frozenset({".h", ".hpp", ".hxx", ".c", ".cpp", ".cxx", ".inc", ".def"})
INCLUDE_RE = re.compile(r'^\s*#\s*include\s*["<]([^">\n]+)[">]', re.M)
CLANG_PRIVATE = "src/third_party/llvm/clang/lib/"
CLANG_UNICODE = CLANG_PRIVATE + "Lex/UnicodeCharSets.h"


def load_boundary_config(config_path: Path = BOUNDARIES_CONFIG_PATH) -> dict[str, object]:
    return json.loads(config_path.read_text(encoding="utf-8-sig"))


def forbidden_modules_for(module: str, config: dict[str, object]) -> tuple[str, ...]:
    base = tuple(config["base_forbidden_modules"])  # type: ignore[arg-type]
    extra = tuple(config["module_extra_forbidden"].get(module, ()))  # type: ignore[union-attr]
    return (*base, *extra)


def strip_comments_keep_include_strings(source: str) -> str:
    """Strip C++ comments while preserving #include <...> / \"...\" lines intact, and strip non-include literals."""
    lines = source.splitlines(keepends=True)
    masked = strip_cpp_comments_and_strings(source).splitlines(keepends=True)
    result: list[str] = []
    for raw_line, masked_line in zip(lines, masked):
        if re.match(r"^\s*#\s*include\b", masked_line):
            # Keep repeated separators inside the header, drop trailing comments.
            header = INCLUDE_RE.match(re.sub(r"/\*.*?\*/", "", raw_line))
            if header:
                result.append(header.group() + "\n")
                continue
        result.append(masked_line)
    return "".join(result)


def resolve_include(source_dir: Path, source_file: Path, target: str, has_clang_lex_dir: bool) -> str | None:
    """Canonicalize literal header names before applying the same rules to both include forms."""
    name = posixpath.normpath(target.replace("\\", "/"))
    if name.startswith("ink/"):
        return "src/include/" + name
    if name.startswith("clang/lib/"):
        return "src/third_party/llvm/" + name
    if name == "UnicodeCharSets.h":
        return CLANG_UNICODE
    if has_clang_lex_dir:
        # unicode.cpp can also reach private Lex headers by basename.
        private = source_dir / CLANG_PRIVATE
        lex_header = (private / "Lex" / name).resolve()
        if lex_header.is_relative_to(private) and lex_header.is_file():
            return lex_header.relative_to(source_dir).as_posix()
    if name.startswith("src/"):
        return name
    if not name.startswith("../") and not Path(name).is_absolute():
        return None
    local = (source_file.parent / name).resolve()
    public = (source_dir / "src/include" / name).resolve()
    path = public if not local.is_file() and public.is_file() else local
    return path.relative_to(source_dir).as_posix() if path.is_relative_to(source_dir) else None


def frontend_sublayer_of(relative_posix: str) -> str | None:
    for prefix in ("src/include/ink/frontend/", "src/lib/frontend/"):
        if relative_posix.startswith(prefix):
            rest = relative_posix[len(prefix) :]
            if "/" in rest:
                return rest.split("/", 1)[0]
    return None


def check_source_boundaries(source_dir: Path, config: dict[str, object] | None = None) -> list[str]:
    if config is None:
        config = load_boundary_config()

    source_dir = source_dir.resolve()
    violations: list[str] = []
    allowed_clang_file = str(config["allowed_clang_private_include_file"])
    sublayer_rules: dict[str, list[str]] = config["frontend_sublayer_forbidden"]  # type: ignore[assignment]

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

        forbidden = forbidden_modules_for(module, config)
        forbidden_set = set(forbidden) | {"IR", "VM"}
        alt = "|".join(re.escape(item) for item in forbidden)
        forbidden_qualified = re.compile(rf"(?:^|[^A-Za-z0-9_])(?:{alt})\s*::|(?:^|[^A-Za-z0-9_])ink\s*::\s*(?:{alt})(?:[^A-Za-z0-9_]|$)")
        forbidden_namespace = re.compile(rf"\b(?:namespace|using\s+namespace)\s+(?:{alt})(?:[^A-Za-z0-9_]|$)")

        for source_file in module_files:
            rel = source_file.relative_to(source_dir).as_posix()
            text = source_file.read_text(encoding="utf-8-sig")
            cleaned = strip_comments_keep_include_strings(text)
            if forbidden_qualified.search(cleaned) or forbidden_namespace.search(cleaned):
                violations.append(f"{rel}: forbidden cross-layer dependency in '{module}'")

            sublayer = frontend_sublayer_of(rel) if module == "frontend" else None
            forbidden_sublayers = set(sublayer_rules.get(sublayer, ())) if sublayer else set()
            if forbidden_sublayers:
                sub_alt = "|".join(re.escape(item) for item in sorted(forbidden_sublayers))
                sub_qualified_re = re.compile(rf"(?:^|[^A-Za-z0-9_])(?:ink\s*::\s*)?(?:frontend\s*::\s*)?(?:{sub_alt})\s*::|\b(?:namespace|using\s+namespace)\s+(?:(?:ink\s*::\s*)?frontend\s*::\s*)?(?:{sub_alt})(?:[^A-Za-z0-9_]|$)")
                if sub_qualified_re.search(cleaned):
                    violations.append(f"{rel}: forbidden intra-frontend dependency from '{sublayer}'")

            for target in INCLUDE_RE.findall(cleaned):
                resolved_rel = resolve_include(source_dir, source_file, target, rel == allowed_clang_file)
                if resolved_rel is None:
                    continue
                if resolved_rel.startswith(CLANG_PRIVATE) and (rel != allowed_clang_file or resolved_rel != CLANG_UNICODE):
                    violations.append(f"{rel}: forbidden private Clang header '{target}'")
                for root_prefix in ("src/include/ink/", "src/lib/"):
                    if resolved_rel.startswith(root_prefix):
                        target_module = resolved_rel[len(root_prefix) :].split("/", 1)[0]
                        if target_module in forbidden_set:
                            violations.append(f"{rel}: forbidden cross-layer include '{target}' -> '{resolved_rel}'")
                if forbidden_sublayers:
                    target_sublayer = frontend_sublayer_of(resolved_rel)
                    if target_sublayer in forbidden_sublayers:
                        violations.append(f"{rel}: forbidden intra-frontend include '{target}' -> '{resolved_rel}'")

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
