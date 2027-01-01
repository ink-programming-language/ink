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
SOURCE_EXTENSIONS = frozenset({".h", ".hpp", ".hxx", ".hh", ".ipp", ".inl", ".c", ".cc", ".cpp", ".cxx", ".inc", ".def"})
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


# Public headers may depend only on their own layer and lower layers.
STAGE1_IMPORTS = {
    "lexical": set(),
    "toolchain/cli": set(),
    "toolchain/formats": set(),
    "hir": set(),
    "sema/session": {"hir"},
    "sema/diagnostics": {"hir"},
    # Session owns the value pool. Keep its data contract independent of
    # materialization and evaluation, which consume session queries.
    "sema/comptime/comptime_value.h": {"core", "hir"},
    "sema/comptime": {"hir", "sema/comptime/comptime_value.h", "sema/session"},
    "sema/resolve": {"hir", "sema/session"},
    "sema/query": {"hir", "sema/session", "sema/diagnostics"},
    "sema/expand": {"hir", "sema/session", "sema/resolve"},
    "sema/types": {"hir", "sema/session"},
    "sema/generics": {"hir", "sema/comptime/comptime_value.h", "sema/session"},
    "sema/check": {"hir", "sema/session", "sema/resolve", "sema/comptime/comptime_value.h"},
    "sema/flow": {"hir", "sema/session"},
    "sema/reflect": {"hir", "sema/comptime/comptime_value.h", "sema/session"},
    "sema/emission": {"hir", "sema/session"},
    "sema/driver": {"hir", "sema/session"},
    "llvm_target": {"target"},
    "codegen/codegen_options.h": {"target"},
    "inkmeta/build_types.h": {"codegen/codegen_options.h", "core", "target"},
    "inkmeta_container": {"codegen/codegen_options.h", "inkmeta/build_types.h"},
    "inkmeta": {"codegen/codegen_options.h", "frontend", "hir", "inkmeta/build_types.h", "inkmeta_container", "sema/driver", "sema/emission", "sema/session", "sema/types"},
    "codegen": {"frontend", "hir", "inkmeta", "inkmeta/build_types.h", "inkmeta_container", "sema/diagnostics", "sema/driver", "sema/emission", "sema/session", "sema/reflect", "sema/types", "codegen/codegen_options.h"},
    "toolchain/demangle": set(),
    "toolchain/fmt": {"frontend"},
    "toolchain/docgen": {"frontend", "hir", "inkmeta", "inkmeta/build_types.h", "inkmeta_container", "sema/session"},
    "toolchain/ide": {"codegen/codegen_options.h", "frontend", "hir", "inkmeta", "inkmeta/build_types.h", "inkmeta_container", "sema/check", "sema/comptime", "sema/session", "toolchain/docgen", "toolchain/driver_options", "toolchain/fmt", "toolchain/inspect", "toolchain/workspace_check", "toolchain/workspace_model"},
    "toolchain/lsp": {"codegen/codegen_options.h", "toolchain/driver_options", "toolchain/ide", "toolchain/workspace_check", "toolchain/workspace_model"},
    "toolchain/lint": {"hir", "sema/check", "sema/session"},
    "toolchain/ffigen": {"codegen/codegen_options.h", "hir", "inkmeta", "inkmeta/build_types.h", "inkmeta_container", "sema/session", "toolchain/driver_options"},
    "toolchain/manager": set(),
    "toolchain/loader": {"codegen/codegen_options.h", "inkmeta", "inkmeta/build_types.h", "inkmeta_container"},
    "toolchain/testing": {"codegen", "codegen/codegen_options.h", "frontend", "hir", "inkmeta", "inkmeta/build_types.h", "inkmeta_container", "sema/session", "toolchain/docgen", "toolchain/driver", "toolchain/driver_options", "toolchain/workspace", "toolchain/workspace_check", "toolchain/workspace_model"},
    "toolchain/inspect": {"hir", "sema/session", "inkmeta", "inkmeta/build_types.h", "inkmeta_container", "toolchain/demangle"},
    "toolchain/driver_options": {"codegen/codegen_options.h", "toolchain/cli"},
    "toolchain/workspace_model": {"codegen/codegen_options.h", "toolchain/cli", "toolchain/driver_options"},
    "toolchain/workspace_check": {"hir", "sema/session", "codegen/codegen_options.h", "toolchain/driver_options", "toolchain/workspace_model"},
    "toolchain/workspace": {"codegen", "codegen/codegen_options.h", "hir", "inkmeta", "inkmeta/build_types.h", "inkmeta_container", "sema/session", "toolchain/driver", "toolchain/driver_options", "toolchain/workspace_check", "toolchain/workspace_model"},
    "toolchain/driver": {"hir", "sema/session", "codegen/codegen_options.h", "inkmeta/build_types.h", "toolchain/driver_options"},
    "runtime": set(),
    "tools/ink": {"codegen", "codegen/codegen_options.h", "toolchain/driver", "toolchain/driver_options", "toolchain/workspace", "toolchain/workspace_check", "toolchain/workspace_model"},
    "tools/ink-fmt": {"toolchain/fmt"},
    "tools/ink-doc": {"frontend", "inkmeta", "inkmeta/build_types.h", "inkmeta_container", "sema/session", "toolchain/docgen", "toolchain/driver_options", "toolchain/workspace_check", "toolchain/workspace_model"},
    "tools/ink-test": {"toolchain/driver_options", "toolchain/testing", "toolchain/workspace", "toolchain/workspace_model"},
    "tools/ink-lsp": {"sema/diagnostics", "toolchain/driver_options", "toolchain/ide", "toolchain/lint", "toolchain/lsp", "toolchain/workspace_check", "toolchain/workspace_model"},
    "tools/ink-lint": {"hir", "sema/diagnostics", "sema/session", "toolchain/driver_options", "toolchain/lint", "toolchain/workspace_check", "toolchain/workspace_model"},
    "tools/ink-ffi": {"codegen/codegen_options.h", "inkmeta", "inkmeta/build_types.h", "inkmeta_container", "toolchain/driver_options", "toolchain/ffigen"},
    "tools/inkup": {"toolchain/manager"},
    "tools/inkc": {"codegen/codegen_options.h", "inkmeta", "inkmeta/build_types.h", "inkmeta_container", "toolchain/driver_options", "toolchain/driver"},
    "tools/ink-meta": {"codegen/codegen_options.h", "inkmeta", "inkmeta/build_types.h", "inkmeta_container", "sema/emission", "toolchain/demangle", "toolchain/driver_options", "toolchain/inspect"},
    "tools/ink-demangle": {"inkmeta", "inkmeta/build_types.h", "inkmeta_container", "toolchain/demangle", "toolchain/inspect"},
    "tools/ink-link": {"codegen/codegen_options.h", "inkmeta", "inkmeta/build_types.h", "inkmeta_container", "toolchain/driver_options", "toolchain/driver"},
    "tools/ink-std-build": {"codegen/codegen_options.h", "inkmeta", "inkmeta/build_types.h", "inkmeta_container", "toolchain/driver_options", "toolchain/driver"},
    "tools/ink-lld-worker": set(),
}

_BOUNDARY_CONFIG = load_boundary_config()
DRIVER_OPTIONS_FILES = frozenset(_BOUNDARY_CONFIG["driver_options_files"])  # type: ignore[arg-type]
INKMETA_CONTAINER_FILES = frozenset(_BOUNDARY_CONFIG["inkmeta_container_files"])  # type: ignore[arg-type]
WORKSPACE_MODEL_FILES = frozenset(_BOUNDARY_CONFIG["workspace_model_files"])  # type: ignore[arg-type]
WORKSPACE_CHECK_FILES = frozenset(_BOUNDARY_CONFIG["workspace_check_files"])  # type: ignore[arg-type]


def header_layer(path: str) -> str:
    if path in DRIVER_OPTIONS_FILES:
        return "toolchain/driver_options"
    if path in INKMETA_CONTAINER_FILES:
        return "inkmeta_container"
    if path in WORKSPACE_MODEL_FILES:
        return "toolchain/workspace_model"
    if path in WORKSPACE_CHECK_FILES:
        return "toolchain/workspace_check"
    if path.startswith("toolchain/workspace/"):
        return "toolchain/workspace"
    # A standalone contract and its generated definition list share a policy.
    contract = path.removesuffix(".def") + ".h" if path.endswith(".def") else path
    if contract in STAGE1_IMPORTS:
        return contract
    parts = path.split("/")
    return "/".join(parts[:2]) if parts[0] in {"sema", "toolchain", "tools"} else parts[0]


# Implementation-only dependencies never leak through a public header.
STAGE1_IMPLEMENTATION_IMPORTS = {
    "sema/check": {"sema/comptime", "sema/diagnostics", "sema/expand", "sema/flow", "sema/generics", "sema/query", "sema/reflect", "sema/types"},
    "sema/comptime": {"sema/diagnostics", "sema/query", "sema/resolve", "sema/session", "sema/types"},
    "sema/driver": {"sema/check", "sema/comptime", "sema/diagnostics", "sema/emission", "sema/expand", "sema/generics", "sema/query", "sema/reflect", "sema/resolve", "sema/types"},
    "sema/emission": {"sema/comptime/comptime_value.h", "sema/diagnostics", "sema/resolve", "sema/types"},
    "sema/expand": {"sema/comptime/comptime_value.h", "sema/diagnostics", "sema/query"},
    "sema/flow": {"sema/diagnostics"},
    "sema/generics": {"sema/comptime", "sema/diagnostics", "sema/query", "sema/resolve", "sema/types"},
    "sema/reflect": {"sema/comptime/comptime_value.h", "sema/diagnostics", "sema/query", "sema/resolve", "sema/types"},
    "sema/resolve": {"sema/diagnostics", "sema/query"},
    "sema/session": {"sema/comptime/comptime_value.h", "sema/diagnostics"},
    "sema/types": {"sema/comptime/comptime_value.h", "sema/diagnostics", "sema/query", "sema/resolve"},
    "inkmeta": {"sema/comptime", "sema/comptime/comptime_value.h", "sema/emission", "sema/query", "sema/reflect", "sema/resolve"},
    "codegen": {"llvm_target", "runtime", "sema/comptime/comptime_value.h", "sema/driver"},
    "toolchain/inspect": {"frontend", "sema/comptime/comptime_value.h", "sema/emission", "sema/types"},
    "toolchain/docgen": {"sema/diagnostics", "sema/resolve", "sema/types"},
    "toolchain/ide": {"sema/comptime/comptime_value.h", "sema/diagnostics", "sema/resolve", "sema/types"},
    "toolchain/lsp": set(),
    "toolchain/lint": set(),
    "toolchain/ffigen": {"frontend"},
    "toolchain/manager": set(),
    "toolchain/loader": {"hir", "runtime", "sema/emission", "sema/session"},
    "toolchain/testing": {"runtime", "sema/comptime/comptime_value.h", "sema/diagnostics", "sema/driver", "sema/emission", "sema/reflect", "sema/resolve", "sema/types"},
    "toolchain/driver_options": {"llvm_target"},
    "toolchain/workspace_model": {"inkmeta/build_types.h", "inkmeta_container"},
    "toolchain/workspace_check": {"inkmeta", "inkmeta/build_types.h", "inkmeta_container", "sema/comptime/comptime_value.h", "sema/driver", "sema/resolve"},
    "toolchain/workspace": {"frontend", "inkmeta", "inkmeta/build_types.h", "inkmeta_container", "sema/diagnostics", "sema/session"},
    "toolchain/driver": {"codegen", "inkmeta", "inkmeta_container", "llvm_target", "sema/comptime", "sema/driver", "sema/emission", "toolchain/demangle", "toolchain/inspect"},
    "runtime": set(),
    "tools/ink-lld-worker": set(),
    "tools/ink-std-build": {"toolchain/formats"},
}

LLVM_HEADER_PREFIXES = {
    "codegen": ("llvm/",),
    "llvm_target": ("llvm/TargetParser/",),
}
LLVM_IMPLEMENTATION_PREFIXES = {
    "sema/comptime": ("llvm/ADT/",),
    "toolchain/driver_options": ("llvm/ADT/", "llvm/TargetParser/"),
    "toolchain/driver": ("llvm/ADT/", "llvm/Object/", "llvm/Support/", "llvm/TargetParser/"),
    "toolchain/ffigen": ("clang-c/",),
    "toolchain/loader": ("llvm/ExecutionEngine/JITLink/", "llvm/ExecutionEngine/Orc/", "llvm/Object/", "llvm/Support/", "llvm/TargetParser/"),
    "tools/ink-lld-worker": ("lld/", "llvm/"),
}


def stage1_imports(layer: str, public: bool) -> set[str]:
    allowed = STAGE1_IMPORTS[layer] | {layer}
    if layer == "runtime" or layer.endswith(".h") or layer == "llvm_target":
        return allowed
    allowed.add("core")
    if layer in {"lexical", "toolchain/cli", "toolchain/formats", "toolchain/demangle"}:
        return allowed
    allowed.add("target")
    if layer.startswith("sema/") or layer in {"toolchain/driver", "toolchain/workspace_check"}:
        allowed.add("frontend")
    if not public:
        if layer.startswith("tools/"):
            allowed.add("toolchain/cli")
        if layer in {"toolchain/manager", "toolchain/workspace_model", "toolchain/workspace", "toolchain/driver_options", "toolchain/driver", "toolchain/fmt", "toolchain/docgen", "toolchain/testing", "toolchain/inspect", "toolchain/lsp", "toolchain/lint"}:
            allowed.add("toolchain/formats")
        if layer in {"toolchain/driver", "toolchain/driver_options", "toolchain/testing"}:
            allowed.add("toolchain/cli")
        if layer in {"toolchain/workspace_model", "inkmeta_container", "toolchain/ffigen", "toolchain/docgen", "toolchain/fmt", "toolchain/ide"}:
            allowed.add("lexical")
        allowed.update(STAGE1_IMPLEMENTATION_IMPORTS.get(layer, ()))
    return allowed


def check_stage1_headers(root: Path) -> list[str]:
    errors = []
    edges: dict[str, set[str]] = {}
    layer_edges: dict[str, set[str]] = {}
    root = root.resolve()
    scan_groups: list[tuple[bool, Path, tuple[str, ...]]] = [
        (True, root / "src/include/ink", ("lexical", "runtime", "hir", "sema", "codegen", "inkmeta", "llvm_target", "toolchain")),
        (False, root / "src/lib", ("lexical", "runtime", "hir", "sema", "codegen", "inkmeta", "llvm_target", "toolchain")),
    ]
    tools_root = root / "src/tools"
    if tools_root.is_dir():
        tool_subdirs = tuple(sorted(p.name for p in tools_root.iterdir() if p.is_dir()))
        if tool_subdirs:
            scan_groups.append((False, root / "src", tuple(f"tools/{name}" for name in tool_subdirs)))

    config = load_boundary_config()
    allowed_clang_file = str(config["allowed_clang_private_include_file"])
    for public, base, modules in scan_groups:
        files = (p for module in modules for p in (base / module).rglob("*"))
        for path in sorted(p for p in files if p.is_file() and p.suffix.lower() in SOURCE_EXTENSIONS):
            name = path.relative_to(base).as_posix()
            origin = path.relative_to(root).as_posix()
            layer = header_layer(name)
            if layer not in STAGE1_IMPORTS:
                errors.append(f"{origin}: missing header layer policy")
                continue
            allowed = stage1_imports(layer, public)
            llvm_prefixes = LLVM_HEADER_PREFIXES.get(layer, ())
            if not public:
                llvm_prefixes += LLVM_IMPLEMENTATION_PREFIXES.get(layer, ())
            edges[origin] = set()
            layer_edges.setdefault(layer, set())
            text = strip_comments_keep_include_strings(path.read_text(encoding="utf-8-sig"))
            for raw in INCLUDE_RE.findall(text):
                target = resolve_include(root, path, raw, origin == allowed_clang_file)
                local = (path.parent / raw).resolve()
                if target is None and local.is_file() and local.is_relative_to(root):
                    target = local.relative_to(root).as_posix()
                external = posixpath.normpath(raw.replace("\\", "/"))
                if external.startswith(("llvm/", "clang/", "clang-c/", "lld/")) or (target and target.startswith("src/third_party/llvm/")):
                    if not (origin == allowed_clang_file and target == CLANG_UNICODE) and not external.startswith(llvm_prefixes):
                        errors.append(f"{origin}: forbidden LLVM header {raw}")
                if not target:
                    continue
                if target.startswith(CLANG_PRIVATE) and not (origin == allowed_clang_file and target == CLANG_UNICODE):
                    errors.append(f"{origin}: private Clang header {raw}")
                if target.startswith("src/lib/"):
                    private = target.removeprefix("src/lib/")
                    target_layer = header_layer(private)
                    if public or layer.startswith("tools/") or target_layer != layer:
                        errors.append(f"{origin}: private header {raw}")
                    elif target_layer not in allowed:
                        errors.append(f"{origin}: reverse private dependency on {private}")
                    edges[origin].add(target)
                    if target_layer != layer:
                        layer_edges[layer].add(target_layer)
                if target.startswith("src/include/ink/"):
                    included = target.removeprefix("src/include/ink/")
                    target_layer = header_layer(included)
                    if not (layer == "runtime" and included == "core/support/trap_codes.def") and target_layer not in allowed:
                        errors.append(f"{origin}: reverse header dependency on {included}")
                    edges[origin].add(target)
                    if target_layer != layer and not (layer == "runtime" and included == "core/support/trap_codes.def"):
                        layer_edges[layer].add(target_layer)

    done: set[str] = set()
    active: set[str] = set()

    def visit(node: str) -> None:
        if node in active:
            errors.append(f"cyclic header dependency at {node}")
        elif node not in done:
            active.add(node)
            for target in sorted(edges.get(node, set())):
                visit(target)
            active.remove(node)
            done.add(node)

    for node in edges:
        visit(node)

    # Enforce strict acyclicity across all Stage 1 submodules (including sema/session).
    layer_done: set[str] = set()
    layer_active: set[str] = set()

    def visit_layer(node: str) -> None:
        if node in layer_active:
            errors.append(f"cyclic submodule dependency at {node}")
        elif node not in layer_done:
            layer_active.add(node)
            for target in sorted(layer_edges.get(node, set())):
                if target in STAGE1_IMPORTS:
                    visit_layer(target)
            layer_active.remove(node)
            layer_done.add(node)

    for node in sorted(layer_edges):
        visit_layer(node)
    return errors


def check_source_boundaries(source_dir: Path, config: dict[str, object] | None = None) -> list[str]:
    if config is None:
        config = load_boundary_config()

    source_dir = source_dir.resolve()
    violations: list[str] = []
    allowed_clang_file = str(config["allowed_clang_private_include_file"])
    sublayer_rules: dict[str, list[str]] = config["frontend_sublayer_forbidden"]  # type: ignore[assignment]

    for module, header_only in (("frontend", False), ("core", False), ("target", False)):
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

        module_edges: dict[str, set[str]] = {}
        for source_file in module_files:
            rel = source_file.relative_to(source_dir).as_posix()
            module_edges[rel] = set()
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
                external = posixpath.normpath(target.replace("\\", "/"))
                resolved_rel = resolve_include(source_dir, source_file, target, rel == allowed_clang_file)
                if external.startswith(("llvm/", "clang/", "clang-c/", "lld/")) or (resolved_rel and resolved_rel.startswith("src/third_party/llvm/")):
                    allowed_frontend_unicode_lookup = rel == "src/lib/frontend/tokenizer/unicode_names.cpp" and external in {"llvm/ADT/StringRef.h", "llvm/Support/Unicode.h"}
                    if not (rel == allowed_clang_file and resolved_rel == CLANG_UNICODE) and not allowed_frontend_unicode_lookup:
                        violations.append(f"{rel}: forbidden LLVM/Clang header '{target}'")
                if resolved_rel is None:
                    continue
                module_edges[rel].add(resolved_rel)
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

        base_done: set[str] = set()
        base_active: set[str] = set()

        def visit_base(node: str) -> None:
            if node in base_active:
                violations.append(f"cyclic header dependency in '{module}' at {node}")
            elif node not in base_done:
                base_active.add(node)
                for target_node in sorted(module_edges.get(node, set())):
                    if target_node in module_edges:
                        visit_base(target_node)
                base_active.remove(node)
                base_done.add(node)

        for node in sorted(module_edges):
            visit_base(node)

    violations.extend(check_stage1_headers(source_dir))
    return violations


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-dir", type=Path, default=Path(__file__).resolve().parent.parent)
    arguments = parser.parse_args()
    violations = check_source_boundaries(arguments.source_dir.resolve())
    if violations:
        print("Base or Stage 1 dependency boundary violated:", file=sys.stderr)
        for violation in violations:
            print(f"  {violation}", file=sys.stderr)
        return 1
    print("Base and Stage 1 source dependency boundaries passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
